#!/usr/bin/env python3
"""Build one RM006 lifecycle receipt from captured guest sidecars and logs.

Only explicit owner lifecycle records and guest-written launch sidecars are
accepted. The collector does not infer GPU success from an application exit,
and it does not authenticate that supplied files came from hardware.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] /
	"src/tests/add-ons/kernel/drivers/graphics"))
from validate_n100_lifecycle_receipt import parse_kernel_reclaim_line

MAX_LOG_BYTES = 64 * 1024 * 1024
MAX_SIDECAR_BYTES = 16 * 1024
MAX_CAPTURE_MANIFEST_BYTES = 64 * 1024
MAX_RECEIPT_BYTES = 4 * 1024 * 1024
MAX_LOG_LINES = 1_000_000
MAX_U64 = (1 << 64) - 1
MAX_U32 = (1 << 32) - 1
MAX_I32 = (1 << 31) - 1
HEX = re.compile(r"[0-9a-f]{64}\Z")
SAFE_ID = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.+-]{0,127}\Z")
EVENT_PREFIX = "intel_memory_owner: lifecycle event="
EVENT_PATTERNS = {
	"session_open": re.compile(
		r"time_us=([0-9]{1,20}) session=([0-9]{1,20}) team=([0-9]{1,11})\Z"),
	"queue_create": re.compile(
		r"time_us=([0-9]{1,20}) session=([0-9]{1,20}) team=([0-9]{1,11}) queue=([0-9]{1,20})\Z"),
	"transaction_submit": re.compile(
		r"time_us=([0-9]{1,20}) session=([0-9]{1,20}) team=([0-9]{1,11}) "
		r"queue=([0-9]{1,20}) transaction=([0-9]{1,20}) root_lease=([0-9]{1,20}) "
		r"sequence=([0-9]{1,10}) ticket=([0-9]{1,20})\Z"),
	"gpu_complete": re.compile(
		r"time_us=([0-9]{1,20}) session=([0-9]{1,20}) team=([0-9]{1,11}) "
		r"queue=([0-9]{1,20}) transaction=([0-9]{1,20}) root_lease=([0-9]{1,20}) "
		r"cookie=([0-9]{1,10}) cookie_complement=([0-9]{1,10}) "
		r"cookie_sequence=([0-9]{1,10}) cookie_match=1 idle_clear=1 "
		r"tlb_invalidated=1\Z"),
	"root_release": re.compile(
		r"time_us=([0-9]{1,20}) session=([0-9]{1,20}) team=([0-9]{1,11}) "
		r"queue=([0-9]{1,20}) transaction=([0-9]{1,20}) root_lease=([0-9]{1,20})\Z"),
	"transaction_retire": re.compile(
		r"time_us=([0-9]{1,20}) session=([0-9]{1,20}) team=([0-9]{1,11}) "
		r"queue=([0-9]{1,20}) transaction=([0-9]{1,20}) "
		r"cookie=([0-9]{1,10}) ticket=([0-9]{1,20})\Z"),
	"ticket_release": re.compile(
		r"time_us=([0-9]{1,20}) session=([0-9]{1,20}) team=([0-9]{1,11}) "
		r"queue=([0-9]{1,20}) transaction=([0-9]{1,20}) ticket=([0-9]{1,20})\Z"),
}
CLOSE = re.compile(
	r"intel_memory_owner: device-used buffer session close requested "
	r"id=([0-9]{1,20}) team=([0-9]{1,11}) status=0 time_us=([0-9]{1,20})\Z")
EXPECTED = {
	"RM006-frame0": 0,
	"RM006-frame30": 30,
	"RM006-restart": 30,
}


class CollectionError(ValueError):
	pass


def need(condition, message):
	if not condition:
		raise CollectionError(message)


def limited_bytes(path, maximum, label):
	path = Path(path)
	try:
		info = path.lstat()
	except OSError as error:
		raise CollectionError(f"{label} cannot be read: {error}") from error
	need(stat.S_ISREG(info.st_mode), f"{label} must be a regular file")
	need(info.st_size <= maximum, f"{label} exceeds {maximum} byte limit")
	try:
		flags = os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0)
		fd = os.open(path, flags)
		with os.fdopen(fd, "rb") as stream:
			opened = os.fstat(stream.fileno())
			need(stat.S_ISREG(opened.st_mode), f"{label} must be a regular file")
			need((opened.st_dev, opened.st_ino) == (info.st_dev, info.st_ino),
				f"{label} changed while opening")
			need(opened.st_size <= maximum, f"{label} exceeds {maximum} byte limit")
			data = stream.read(maximum + 1)
	except OSError as error:
		raise CollectionError(f"{label} cannot be read: {error}") from error
	need(len(data) == opened.st_size and len(data) <= maximum,
		f"{label} changed while read")
	return data


def sidecar(results, label, suffix):
	return limited_bytes(Path(results) / f"{label}.{suffix}",
		MAX_SIDECAR_BYTES, f"{label}.{suffix}")


def text_sidecar(results, label, suffix):
	data = sidecar(results, label, suffix)
	try:
		return data, data.decode("utf-8")
	except UnicodeDecodeError as error:
		raise CollectionError(f"{label}.{suffix} must be UTF-8") from error


def sha(data):
	return hashlib.sha256(data).hexdigest()


def _parse_owner_events(log_lines, team):
	events = []
	reclaims = []
	closes = []
	for line_number, line in enumerate(log_lines, 1):
		if EVENT_PREFIX in line:
			marker_count = line.count(EVENT_PREFIX)
			need(marker_count == 1, f"kernel log line {line_number} has duplicate event markers")
			record = line[line.index(EVENT_PREFIX) + len(EVENT_PREFIX):]
			kind, separator, fields = record.partition(" ")
			need(separator and kind in EVENT_PATTERNS,
				f"kernel log line {line_number} has unknown lifecycle event")
			match = EVENT_PATTERNS[kind].fullmatch(fields)
			need(match is not None, f"kernel log line {line_number} has malformed {kind} event")
			values = [int(value) for value in match.groups()]
			time_us, event_session, event_team = values[:3]
			need(time_us <= MAX_U64 and 0 < event_session <= MAX_U64
				and 0 < event_team <= MAX_I32,
				f"kernel log line {line_number} lifecycle identity exceeds owner bounds")
			for value in values[3:]:
				need(value <= MAX_U64,
					f"kernel log line {line_number} lifecycle value exceeds uint64")
			if kind == "gpu_complete":
				cookie_values = values[6:9]
			elif kind == "transaction_retire":
				cookie_values = values[5:6]
			else:
				cookie_values = []
			need(all(value <= MAX_U32 for value in cookie_values),
				f"kernel log line {line_number} cookie exceeds uint32")
			if event_team == team:
				events.append((line_number, kind, time_us, event_session, values[3:]))
		if "intel_memory_owner: device-used buffer session close requested " in line:
			tail = line[line.index("intel_memory_owner: device-used buffer session close requested "):]
			match = CLOSE.fullmatch(tail)
			need(match is not None,
				f"kernel log line {line_number} has malformed device-used close record")
			session, event_team, time_us = map(int, match.groups())
			if event_team == team:
				closes.append((line_number, session, time_us))
		if "intel_memory_owner: buffer session reclaimed " in line:
			tail = line[line.index("intel_memory_owner: buffer session reclaimed "):]
			reclaims.append((line_number, parse_kernel_reclaim_line(tail)))
	return events, closes, reclaims


def _argv_identity(argv_bytes, label):
	try:
		argv = argv_bytes.decode("utf-8").splitlines()
	except UnicodeDecodeError as error:
		raise CollectionError("captured argv must be UTF-8") from error
	frame = EXPECTED[label]
	expected = ["./renkumark", "--test", "RM006", "--capture-frame",
		str(frame), "--output", f"/boot/home/v91-results/{label}"]
	need(argv == expected, f"{label} captured argv differs from the suite invocation")
	return frame


def collect(results, label, kernel_log_inputs, candidate_id, candidate_sha256,
	run_id, boot_id, runtime_manifest_sha256):
	need(label in EXPECTED, "unsupported lifecycle launch label")
	for value, name in ((candidate_id, "candidate_id"), (run_id, "run_id"),
			(boot_id, "boot_id")):
		need(type(value) is str and SAFE_ID.fullmatch(value),
			f"{name} must be a safe identity")
	for value, name in ((candidate_sha256, "candidate_sha256"),
			(runtime_manifest_sha256, "runtime_manifest_sha256")):
		need(type(value) is str and HEX.fullmatch(value),
			f"{name} must be lowercase SHA-256")

	team_bytes, team_text = text_sidecar(results, label, "team")
	launch_bytes, launch_text = text_sidecar(results, label, "launch")
	status_bytes, status_text = text_sidecar(results, label, "status")
	argv_bytes, _ = text_sidecar(results, label, "argv")
	team_text, launch_text, status_text = (v.strip() for v in
		(team_text, launch_text, status_text))
	need(re.fullmatch(r"[1-9][0-9]{0,10}", team_text) is not None,
		"guest team sidecar is invalid")
	team = int(team_text)
	need(team <= (1 << 31) - 1, "guest team id exceeds owner bounds")
	need(re.fullmatch(re.escape(label) + r"-\d{8}T\d{6}Z-" + str(team),
		launch_text) is not None, "guest launch token does not match team/label")
	need(status_text == "0", "guest wait sidecar reports nonzero process exit")
	frame = _argv_identity(argv_bytes, label)
	process_id = team

	joined = bytearray()
	source_manifest = []
	seen_lifecycle_lines = set()
	deduplicated_lifecycle_lines = 0
	for index, path in enumerate(kernel_log_inputs):
		data = limited_bytes(path, MAX_LOG_BYTES, f"kernel log input {index + 1}")
		try:
			source_name = Path(path).resolve(strict=True).relative_to(
				Path(results).resolve(strict=True)).as_posix()
		except ValueError:
			# The standalone CLI accepts a separate raw log. Record a label,
			# never an external path for later readers to follow.
			need(len(kernel_log_inputs) == 1,
				"multi-file evidence must be inside the guest results tree")
			source_name = Path(path).name
		source_manifest.append({"name": source_name, "sha256": sha(data),
			"bytes": len(data)})
		if joined and not joined.endswith(b"\n"):
			joined.extend(b"\n")
		local_lines = set()
		for raw_line in data.splitlines(keepends=True):
			line = raw_line.rstrip(b"\r\n")
			is_lifecycle = (b"renkumark workload start token=" in line
				or b"intel_memory_owner: lifecycle event=" in line
				or b"intel_memory_owner: device-used buffer session close requested " in line
				or b"intel_memory_owner: buffer session reclaimed " in line)
			if is_lifecycle and line in seen_lifecycle_lines and line not in local_lines:
				deduplicated_lifecycle_lines += 1
				local_lines.add(line)
				continue
			if is_lifecycle:
				seen_lifecycle_lines.add(line)
				local_lines.add(line)
			if len(joined) + len(raw_line) <= MAX_LOG_BYTES:
				joined.extend(raw_line)
			else:
				need(False, "combined kernel logs exceed size limit")
	need(bool(joined), "kernel log inputs are empty")
	try:
		lines = bytes(joined).decode("ascii").splitlines()
	except UnicodeDecodeError as error:
		raise CollectionError("kernel log inputs must be ASCII") from error
	need(len(lines) <= MAX_LOG_LINES, "kernel log exceeds one million lines")
	launch_marker = f"renkumark workload start token={launch_text}"
	launch_markers = [number for number, line in enumerate(lines, 1)
		if line.endswith(launch_marker)]
	need(len(launch_markers) == 1,
		"kernel log capture must contain exactly one matching launch marker")
	launch_marker_line = launch_markers[0]
	owner_events, closes, reclaim_lines = _parse_owner_events(lines, team)
	# Numeric team IDs can be reused. Only owner events after this exact
	# process-start marker can identify the launch being collected.
	owner_events = [event for event in owner_events
		if event[0] > launch_marker_line]
	closes = [event for event in closes if event[0] > launch_marker_line]
	reclaim_lines = [event for event in reclaim_lines
		if event[0] > launch_marker_line]
	opened = [event for event in owner_events if event[1] == "session_open"]
	need(len(opened) in (1, 2) and len({event[3] for event in opened}) == len(opened),
		"expected one active session open after launch marker, optionally with one unused probe session")
	opened_sessions = {event[3] for event in opened}
	sessions = {}
	for candidate_session in opened_sessions:
		candidate_events = [event for event in owner_events if event[3] == candidate_session]
		queues = [event for event in candidate_events if event[1] == "queue_create"]
		submissions = [event for event in candidate_events if event[1] == "transaction_submit"]
		sessions[candidate_session] = (candidate_events, queues, submissions)
	device_sessions = [sid for sid, (_, queues, submissions) in sessions.items()
		if len(queues) == 1 and len(submissions) == 1]
	probe_sessions = [sid for sid, (_, queues, submissions) in sessions.items()
		if not queues and not submissions]
	need(len(device_sessions) == 1 and len(probe_sessions) == len(opened) - 1,
		"launch has ambiguous active sessions or an unknown extra session")
	session = device_sessions[0]
	session_events, queue_creates, submits = sessions[session]
	probe_session = probe_sessions[0] if probe_sessions else None
	need(all(event[3] in opened_sessions for event in owner_events),
		"unopened session in owner lifecycle")
	need(all(event[1] == "session_open" or event[3] == session for event in owner_events),
		"unused probe contains active events")
	queue = queue_creates[0][4][0]
	submit = submits[0]
	_, _, _, _, submit_fields = submit
	queue_id, transaction_id, root_lease, submission_sequence, ticket = submit_fields
	queue_sequence = transaction_id
	need(queue_id == queue == queue_creates[0][4][0], "submit queue differs from created queue")
	need(transaction_id > 0 and 0 < submission_sequence <= MAX_U32
		and ticket > 0 and root_lease > 0,
		"submission identity fields are invalid")
	selected = [event for event in session_events if event[1] in (
		"gpu_complete", "root_release", "transaction_retire", "ticket_release")]
	need(len(selected) == 4, "launch lacks unique completion/release/retirement events")
	selected.sort(key=lambda event: event[0])
	need([event[1] for event in selected] == ["gpu_complete", "root_release",
		"transaction_retire", "ticket_release"],
		"completion and resource release events are missing, duplicated, or reordered")
	need(all(event[3] == session for event in selected),
		"transaction lifecycle event session mismatch")
	complete = selected[0][4]
	need(complete[:3] == [queue_id, transaction_id, root_lease],
		"completion queue/transaction/root identity mismatch")
	cookie, cookie_complement, cookie_sequence = complete[3:]
	need(cookie_complement == (~cookie & 0xffffffff)
		and cookie_sequence == submission_sequence,
		"completion cookie triple does not match transaction")
	root = selected[1][4]
	need(root == [queue_id, transaction_id, root_lease], "root release identity mismatch")
	retired = selected[2][4]
	need(retired == [queue_id, transaction_id, cookie, ticket],
		"retirement event identity mismatch")
	need(selected[3][4] == [queue_id, transaction_id, ticket],
		"ticket release event identity mismatch")
	need(selected[0][2] <= selected[1][2] <= selected[2][2] <= selected[3][2],
		"owner lifecycle event times are out of order")
	close_matches = [row for row in closes if row[1] == session]
	need(len(close_matches) == 1, "expected exactly one successful session close request")
	close_line, _, close_time = close_matches[0]
	need(close_time >= selected[3][2], "session close predates ticket release")
	reclaims = [(number, data) for number, data in reclaim_lines
		if data["session"] == session and data["team"] == team]
	need(len(reclaims) == 1, "expected exactly one same-team session reclaim event")
	reclaim_line, reclaimed = reclaims[0]
	need("time_us" in reclaimed and reclaimed["time_us"] >= close_time,
		"reclaim record lacks ordered monotonic time")
	need(reclaimed["queue"] == queue_id
		and reclaimed["sequence"] == queue_sequence
		and reclaimed["device_used"] == 1,
		"reclaim does not identify admitted transaction")
	for field in ("queue_handles", "queue_instances", "tickets", "roots",
			"bindings", "pins", "pages", "objects"):
		need(reclaimed[field] == 0, f"reclaim retained resource count: {field}")
	need(reclaim_line > close_line, "reclaim log precedes session close log")
	if probe_session is not None:
		probe_reclaims = [(number, data) for number, data in reclaim_lines
			if data["session"] == probe_session and data["team"] == team]
		need(len(probe_reclaims) == 1 and probe_reclaims[0][1]["device_used"] == 0,
			"unused probe session must have one zero-resource reclaim record")
		for field in ("queue_handles", "queue_instances", "tickets", "roots",
				"bindings", "pins", "pages", "objects"):
			need(probe_reclaims[0][1][field] == 0,
				f"unused probe reclaim retained resource count: {field}")
	reset_marker = "intel_memory_owner: private RCS reset and TLB invalidation confirmed"
	need(not any(reset_marker in line for line in
		lines[submit[0] - 1:reclaim_line]),
		"reset occurred in this transaction interval; reset proof telemetry is unavailable")
	by_line = [
		(next(event[0] for event in opened if event[3] == session),
			"session_open", {"type": "session_open"}),
		(queue_creates[0][0], "queue_create", {"type": "queue_create",
			"queue_id": queue_id}),
		(submit[0], "transaction_submit", {"type": "transaction_submit",
			"queue_id": queue_id, "transaction_id": transaction_id,
			"root_lease_id": root_lease, "queue_sequence": queue_sequence,
			"submission_sequence": submission_sequence,
			"ticket_ids": [ticket]}),
		(selected[0][0], "gpu_complete", {"type": "gpu_complete",
			"queue_id": queue_id, "transaction_id": transaction_id,
			"cookie": cookie, "cookie_complement": cookie_complement,
			"cookie_sequence": cookie_sequence, "cookie_match": True,
			"idle_clear": True, "tlb_invalidated": True}),
		(selected[1][0], "root_release", {"type": "root_release",
			"transaction_id": transaction_id, "root_lease_id": root_lease}),
		(selected[2][0], "transaction_retire", {"type": "transaction_retire",
			"queue_id": queue_id, "transaction_id": transaction_id,
			"cookie": cookie, "ticket_ids": [ticket]}),
		(selected[3][0], "ticket_release", {"type": "ticket_release",
			"transaction_id": transaction_id, "ticket_id": ticket}),
		(close_line, "session_close", {"type": "session_close", "close_status": 0}),
		(reclaim_line, "session_reclaim", {"type": "session_reclaim",
			"last_admitted_queue": queue_id,
			"last_admitted_sequence": queue_sequence, "device_used": 1,
			"queue_handles": 0, "queue_instances": 0,
			"outstanding_tickets": 0, "root_leases": 0, "bindings": 0,
			"vm_pins": 0, "table_pages": 0, "objects": 0}),
	]
	by_line.sort(key=lambda event: event[0])
	events = []
	previous_time = -1
	for seq, (line_number, kind, fields) in enumerate(by_line, 1):
		if kind == "transaction_submit":
			time_us = submit[2]
		elif kind == "session_open":
			time_us = opened[0][2]
		elif kind == "queue_create":
			time_us = queue_creates[0][2]
		elif kind == "gpu_complete":
			time_us = selected[0][2]
		elif kind == "root_release":
			time_us = selected[1][2]
		elif kind == "transaction_retire":
			time_us = selected[2][2]
		elif kind == "ticket_release":
			time_us = selected[3][2]
		elif kind == "session_close":
			time_us = close_time
		else:
			time_us = reclaimed["time_us"]
		time_ns = time_us * 1000
		need(time_ns >= previous_time,
			f"{kind} monotonic timestamp is out of order")
		previous_time = time_ns
		events.append({"seq": seq, "time_ns": time_ns, "boot_id": boot_id,
			"session_id": session, "team_id": team, **fields})

	log_bytes = bytes(joined)
	manifest = {"schema_version": 2, "run_id": run_id, "boot_id": boot_id,
		"candidate_id": candidate_id, "candidate_sha256": candidate_sha256,
		"kernel_log_sha256": sha(log_bytes), "kernel_log_sources": source_manifest,
		"deduplicated_lifecycle_lines": deduplicated_lifecycle_lines,
		"probe_session_id": probe_session or 0}
	manifest_bytes = (json.dumps(manifest, sort_keys=True, separators=(",", ":"))
		+ "\n").encode("utf-8")
	return {
		"receipt": {
			"schema_version": 2, "coverage": "rm006_launch_lifecycle",
			"candidate_id": candidate_id, "candidate_sha256": candidate_sha256,
			"boot_id": boot_id, "run_id": run_id,
			"runtime_manifest_sha256": runtime_manifest_sha256,
			"launch_label": label, "launch_token": launch_text,
			"workload": "RM006", "frame": frame, "session_id": session,
			"team_id": team, "process_id": process_id,
			"workload_source": "captured_exec_argv",
			"process_exit_evidence": {
				"process_id": process_id, "exit_code": 0,
				"team_file_sha256": sha(team_bytes),
				"status_file_sha256": sha(status_bytes),
				"argv_file_sha256": sha(argv_bytes),
				"launch_file_sha256": sha(launch_bytes)},
			"recovery_required": False, "events": events,
			"kernel_reclaim_log": {
				"sha256": sha(log_bytes), "line_number": reclaim_line,
				"line_sha256": sha(lines[reclaim_line - 1].encode("ascii")),
				"capture_manifest_sha256": sha(manifest_bytes)},
		},
		"kernel_log": log_bytes,
		"capture_manifest": manifest_bytes,
	}


def _write_limited(path, data, maximum, label):
	need(len(data) <= maximum, f"{label} exceeds {maximum} byte limit")
	path = Path(path)
	path.parent.mkdir(parents=True, exist_ok=True)
	try:
		fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC
			| getattr(os, "O_NOFOLLOW", 0), 0o600)
		with os.fdopen(fd, "wb") as stream:
			stream.write(data)
			stream.flush()
	except OSError as error:
		raise CollectionError(f"{label} cannot be written: {error}") from error


def main():
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("--guest-results", type=Path, required=True)
	parser.add_argument("--label", choices=tuple(EXPECTED), required=True)
	parser.add_argument("--kernel-log", type=Path, action="append", required=True,
		help="same-boot raw syslog input, oldest rotation first; may be repeated")
	parser.add_argument("--candidate-id", required=True)
	parser.add_argument("--candidate-sha256", required=True)
	parser.add_argument("--runtime-manifest-sha256", required=True)
	parser.add_argument("--run-id", required=True)
	parser.add_argument("--boot-id", required=True,
		help="operator/launcher supplied boot identity; not kernel authenticated")
	parser.add_argument("--output-receipt", type=Path, required=True)
	parser.add_argument("--output-kernel-log", type=Path, required=True)
	parser.add_argument("--output-capture-manifest", type=Path, required=True)
	args = parser.parse_args()
	try:
		collected = collect(args.guest_results, args.label, args.kernel_log,
			args.candidate_id, args.candidate_sha256,
			args.run_id, args.boot_id, args.runtime_manifest_sha256)
		_write_limited(args.output_kernel_log, collected["kernel_log"],
			MAX_LOG_BYTES, "output kernel log")
		_write_limited(args.output_capture_manifest,
			collected["capture_manifest"], MAX_CAPTURE_MANIFEST_BYTES,
			"output capture manifest")
		receipt_bytes = (json.dumps(collected["receipt"], indent=2,
			sort_keys=True) + "\n").encode("utf-8")
		_write_limited(args.output_receipt, receipt_bytes,
			MAX_RECEIPT_BYTES, "output receipt")
	except (CollectionError, OSError, ValueError, TypeError) as error:
		print(f"lifecycle receipt collection failed: {error}", file=sys.stderr)
		return 1
	print("Collected lifecycle identity consistency only; process exit is guest "
		"wait evidence and boot/candidate identities are operator supplied")
	return 0


if __name__ == "__main__":
	sys.exit(main())
