#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Validate correlation and ordering in a same-boot native lifecycle receipt.

This checks evidence structure; it cannot authenticate a kernel log or prove
that a reported reset physically occurred. See the RM006 receipt checklist.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import sys


class ReceiptError(ValueError):
	pass


_HEX256 = re.compile(r"^[0-9a-f]{64}$")
_MAX_U64 = (1 << 64) - 1
_MAX_I32 = (1 << 31) - 1
_MAX_KERNEL_LOG_BYTES = 64 * 1024 * 1024
_MAX_CAPTURE_MANIFEST_BYTES = 64 * 1024
_MAX_RECEIPT_BYTES = 4 * 1024 * 1024
_RECLAIM_LINE = re.compile(
	r"intel_memory_owner: buffer session reclaimed "
	r"id=(?P<session>[0-9]{1,20}) team=(?P<team>-?[0-9]{1,11}) "
	r"device_used=(?P<device_used>[01]) "
	r"last_admitted_queue=(?P<queue>[0-9]{1,20}) "
	r"last_admitted_sequence=(?P<sequence>[0-9]{1,20}) "
	r"queue_handles=(?P<queue_handles>[0-9]{1,20}) "
	r"queue_instances=(?P<queue_instances>[0-9]{1,20}) "
	r"outstanding_tickets=(?P<tickets>[0-9]{1,20}) "
	r"root_leases=(?P<roots>[0-9]{1,20}) bindings=(?P<bindings>[0-9]{1,20}) "
	r"vm_pins=(?P<pins>[0-9]{1,20}) table_pages=(?P<pages>[0-9]{1,20}) "
	r"objects=(?P<objects>[0-9]{1,20})(?: time_us=(?P<time_us>[0-9]{1,20}))?$")
_EVENT_FIELDS = {
	"session_open": set(),
	"queue_create": {"queue_id"},
	"transaction_submit": {"queue_id", "transaction_id", "root_lease_id",
		"queue_sequence", "ticket_ids", "workload", "frame"},
	"gpu_complete": {"queue_id", "transaction_id", "cookie"},
	"transaction_retire": {"queue_id", "transaction_id", "cookie",
		"ticket_ids"},
	"ticket_release": {"transaction_id", "ticket_id"},
	"root_release": {"transaction_id", "root_lease_id"},
	"process_exit": {"pid", "exit_code"},
	"session_close": {"close_status"},
	"reset_proof": {"context_stopped", "tlb_invalidated",
		"context_generation_before", "context_generation_after",
		"tlb_generation_before", "tlb_generation_after"},
	"session_reclaim": {"last_admitted_queue", "last_admitted_sequence",
		"device_used", "queue_handles", "queue_instances", "outstanding_tickets",
		"root_leases", "bindings", "vm_pins", "table_pages", "objects"},
}
_COMMON = {"type", "seq", "time_ns", "boot_id", "session_id", "team_id"}
_LOG_META_FIELDS = {"sha256", "line_number", "line_sha256",
	"capture_manifest_sha256"}
_CAPTURE_MANIFEST_FIELDS = {"schema_version", "run_id", "boot_id",
	"candidate_id", "candidate_sha256", "kernel_log_sha256"}
_CAPTURE_MANIFEST_V2_FIELDS = _CAPTURE_MANIFEST_FIELDS | {
	"kernel_log_sources", "deduplicated_lifecycle_lines", "probe_session_id"}


def parse_kernel_reclaim_line(line):
	"""Parse one exact owner reclaim record; reject partial/ambiguous records."""
	_need(type(line) is str, "kernel reclaim line must be text")
	# Kernel log collectors may prepend a timestamp/severity. The hash-bound raw
	# line remains authoritative; parse only the unique owner record suffix.
	marker = "intel_memory_owner: buffer session reclaimed "
	_need(line.count(marker) == 1, "line must contain exactly one reclaim record")
	record = line[line.index(marker):]
	match = _RECLAIM_LINE.fullmatch(record)
	_need(match is not None, "kernel reclaim record has invalid format")
	try:
		parsed = {key: int(value) for key, value in match.groupdict().items()
			if value is not None}
	except ValueError as error:
		raise ReceiptError("kernel reclaim record contains invalid numeric fields") from error
	_need(parsed["session"] > 0 and parsed["team"] > 0,
		"kernel reclaim record has invalid session/team")
	_need(parsed["session"] <= _MAX_U64 and parsed["team"] <= _MAX_I32,
		"kernel reclaim session/team exceeds owner integer bounds")
	for key, value in parsed.items():
		if key not in ("team", "device_used"):
			_need(value <= _MAX_U64,
				f"kernel reclaim {key} exceeds unsigned 64-bit range")
	return parsed


_MAX_JSON_DEPTH = 512


def _json_too_deep(value):
	# Python 3.14's json no longer raises RecursionError on deep input,
	# so bound the nesting explicitly, without recursion.
	stack = [(value, 1)]
	while stack:
		item, depth = stack.pop()
		if depth > _MAX_JSON_DEPTH:
			return True
		if isinstance(item, dict):
			stack.extend((child, depth + 1) for child in item.values())
		elif isinstance(item, list):
			stack.extend((child, depth + 1) for child in item)
	return False


def _load_json_bytes(data, name):
	try:
		value = json.loads(data.decode("utf-8"))
	except RecursionError as error:
		raise ReceiptError(f"{name} nesting exceeds JSON parser limit") from error
	except (UnicodeDecodeError, json.JSONDecodeError, ValueError) as error:
		raise ReceiptError(f"{name} is not valid UTF-8 JSON: {error}") from error
	_need(not _json_too_deep(value), f"{name} nesting exceeds JSON parser limit")
	_need(type(value) is dict, f"{name} must be an object")
	return value


def _load_receipt_bytes(data):
	try:
		value = json.loads(data.decode("utf-8"))
	except RecursionError as error:
		raise ReceiptError("lifecycle receipt nesting exceeds JSON parser limit") from error
	except (UnicodeDecodeError, json.JSONDecodeError, ValueError) as error:
		raise ReceiptError(f"lifecycle receipt is not valid UTF-8 JSON: {error}") from error
	_need(not _json_too_deep(value), "lifecycle receipt nesting exceeds JSON parser limit")
	_need(type(value) is dict, "lifecycle receipt must be an object")
	return value


def _sha256(data):
	return hashlib.sha256(data).hexdigest()


def _read_limited(path, maximum, name):
	with path.open("rb") as stream:
		data = stream.read(maximum + 1)
	_need(len(data) <= maximum, f"{name} exceeds {maximum}-byte limit")
	return data


def _verify_kernel_reclaim(receipt, log_bytes, manifest_bytes):
	_need(type(log_bytes) is bytes, "raw kernel log bytes are required")
	_need(type(manifest_bytes) is bytes, "capture manifest bytes are required")
	meta = receipt.get("kernel_reclaim_log")
	_need(type(meta) is dict and set(meta) == _LOG_META_FIELDS,
		"kernel_reclaim_log fields do not match schema")
	_need(type(meta["sha256"]) is str and _HEX256.fullmatch(meta["sha256"]) is not None
		and type(meta["line_sha256"]) is str
		and _HEX256.fullmatch(meta["line_sha256"]) is not None
		and type(meta["capture_manifest_sha256"]) is str
		and _HEX256.fullmatch(meta["capture_manifest_sha256"]) is not None,
		"kernel log and manifest hashes must be lowercase SHA-256")
	_need(_sha256(log_bytes) == meta["sha256"], "raw kernel log SHA-256 mismatch")
	_need(_sha256(manifest_bytes) == meta["capture_manifest_sha256"],
		"capture manifest SHA-256 mismatch")
	manifest = _load_json_bytes(manifest_bytes, "capture manifest")
	version = manifest.get("schema_version")
	_need(type(version) is int and version in (1, 2), "unsupported capture manifest version")
	fields = _CAPTURE_MANIFEST_FIELDS if version == 1 else _CAPTURE_MANIFEST_V2_FIELDS
	_need(set(manifest) == fields, "capture manifest fields do not match schema")
	_need(isinstance(manifest["run_id"], str) and manifest["run_id"],
		"capture manifest run_id is required")
	for key in ("run_id", "boot_id", "candidate_id", "candidate_sha256"):
		_need(manifest[key] == receipt[key],
			f"capture manifest {key} does not match receipt")
	_need(manifest["kernel_log_sha256"] == meta["sha256"],
		"capture manifest kernel log hash mismatch")
	if version == 2:
		_need(type(manifest["kernel_log_sources"]) is list and manifest["kernel_log_sources"],
			"capture manifest must identify source logs")
		for index, source in enumerate(manifest["kernel_log_sources"]):
			_need(type(source) is dict and set(source) == {"name", "sha256", "bytes"},
				f"capture manifest source {index} has invalid fields")
			_need(type(source["name"]) is str and source["name"]
				and type(source["sha256"]) is str and _HEX256.fullmatch(source["sha256"])
				and type(source["bytes"]) is int and source["bytes"] >= 0,
				f"capture manifest source {index} is malformed")
		_need(type(manifest["deduplicated_lifecycle_lines"]) is int
			and manifest["deduplicated_lifecycle_lines"] >= 0,
			"capture manifest deduplicated line count is invalid")
		_need(type(manifest["probe_session_id"]) is int and manifest["probe_session_id"] >= 0
			and manifest["probe_session_id"] != receipt["session_id"],
			"capture manifest probe session identity is invalid")
	line_number = _integer(meta["line_number"], "kernel_reclaim_log.line_number", 1)
	lines = log_bytes.splitlines()
	_need(line_number <= len(lines), "kernel reclaim line number is outside log")
	line_bytes = lines[line_number - 1]
	_need(_sha256(line_bytes) == meta["line_sha256"],
		"kernel reclaim line SHA-256 mismatch")
	try:
		line = line_bytes.decode("ascii")
	except UnicodeDecodeError as error:
		raise ReceiptError("kernel reclaim line must be ASCII") from error
	return parse_kernel_reclaim_line(line)


def _need(condition, message):
	if not condition:
		raise ReceiptError(message)


def _integer(value, name, minimum=0):
	_need(type(value) is int and value >= minimum, f"{name} must be an integer >= {minimum}")
	return value


def validate_receipt(receipt, kernel_log_bytes, capture_manifest_bytes):
	_need(type(receipt) is dict, "receipt must be an object")
	_need(receipt.get("schema_version") == 2, "schema_version must be 2")
	_need(receipt.get("coverage") == "rm006_session_lifecycle",
		"coverage must be scoped to rm006_session_lifecycle")
	_need(isinstance(receipt.get("candidate_id"), str) and receipt["candidate_id"],
		"candidate_id is required")
	_need(isinstance(receipt.get("candidate_sha256"), str)
		and _HEX256.fullmatch(receipt["candidate_sha256"]) is not None,
		"candidate_sha256 must be a lowercase SHA-256")
	_need(isinstance(receipt.get("boot_id"), str) and receipt["boot_id"],
		"boot_id is required")
	_need(isinstance(receipt.get("run_id"), str) and receipt["run_id"],
		"run_id is required")
	_need(type(receipt.get("session_id")) is int and receipt["session_id"] > 0,
		"session_id must be a positive integer")
	_need(type(receipt.get("team_id")) is int and receipt["team_id"] > 0,
		"team_id must be a positive integer")
	_need(receipt.get("workload") == "RM006", "workload must be RM006")
	_need(type(receipt.get("required_frames")) is list
		and all(type(frame) is int for frame in receipt["required_frames"])
		and receipt["required_frames"] == [0, 30],
		"required_frames must explicitly list RM006 frames [0, 30]")
	_need(type(receipt.get("recovery_required")) is bool,
		"recovery_required must be a boolean")
	control = receipt.get("post_reclaim_control")
	control_fields = {"receipt_sha256", "candidate_id", "candidate_sha256", "boot_id",
		"workload", "session_id", "team_id", "process_id", "started_ns",
		"draw_completed", "presented", "expected_pixels", "exit_code",
		"close_status", "session_reclaimed"}
	_need(type(control) is dict and set(control) == control_fields,
		"post_reclaim_control fields do not match schema")
	_need(isinstance(control["receipt_sha256"], str)
		and _HEX256.fullmatch(control["receipt_sha256"]) is not None,
		"post_reclaim_control receipt_sha256 must be lowercase SHA-256")
	_need(control["candidate_id"] == receipt["candidate_id"]
		and control["candidate_sha256"] == receipt["candidate_sha256"],
		"post-close control candidate identity mismatch")
	_need(control["boot_id"] == receipt["boot_id"],
		"post-close control boot identity mismatch")
	_need(control["workload"] == "RM001", "post-close control must be RM001")
	for key in ("session_id", "team_id", "process_id", "started_ns"):
		_integer(control[key], f"post_reclaim_control.{key}", 1)
	_need(control["team_id"] == receipt["team_id"]
		and control["session_id"] != receipt["session_id"],
		"post-close control must use a new session under the same team")
	for key in ("draw_completed", "presented", "expected_pixels", "session_reclaimed"):
		_need(control[key] is True, f"post-close control {key} must be verified true")
	_need(type(control["exit_code"]) is int and control["exit_code"] == 0
		and type(control["close_status"]) is int and control["close_status"] == 0,
		"post-close control process and session close must succeed")
	
	events = receipt.get("events")
	_need(type(events) is list and events, "events must be a non-empty array")
	previous_seq = -1
	previous_time = -1
	seen = []
	for index, event in enumerate(events):
		_need(type(event) is dict, f"events[{index}] must be an object")
		kind = event.get("type")
		_need(isinstance(kind, str) and kind in _EVENT_FIELDS,
			f"events[{index}] has unsupported event type {kind!r}")
		_need(set(event) == _COMMON | _EVENT_FIELDS[kind],
			f"events[{index}] fields do not match schema for {kind}")
		_need(event["boot_id"] == receipt["boot_id"],
			f"events[{index}] boot identity mismatch")
		_need(type(event["session_id"]) is int and event["session_id"] > 0
			and event["session_id"] == receipt["session_id"],
			f"events[{index}] session identity mismatch")
		_need(type(event["team_id"]) is int and event["team_id"] > 0
			and event["team_id"] == receipt["team_id"],
			f"events[{index}] team identity mismatch")
		seq = _integer(event["seq"], f"events[{index}].seq")
		time_ns = _integer(event["time_ns"], f"events[{index}].time_ns")
		for key in ("queue_id", "queue_sequence", "last_admitted_queue",
				"last_admitted_sequence",
				"transaction_id", "root_lease_id", "ticket_id",
				"cookie", "pid"):
			if key in event:
				_integer(event[key], f"events[{index}].{key}", 1)
		if "ticket_ids" in event:
			_need(type(event["ticket_ids"]) is list and event["ticket_ids"]
				and all(type(ticket) is int and ticket > 0 for ticket in event["ticket_ids"])
				and len(set(event["ticket_ids"])) == len(event["ticket_ids"]),
				f"events[{index}].ticket_ids must be unique positive integers")
		if "frame" in event:
			_need(type(event["frame"]) is int and event["frame"] in (0, 30),
				f"events[{index}].frame must be integer 0 or 30")
		for key in ("close_status", "exit_code"):
			if key in event:
				_need(type(event[key]) is int, f"events[{index}].{key} must be an integer")
		for key in ("vm_pins", "bindings", "queue_handles", "queue_instances",
				"outstanding_tickets", "root_leases", "table_pages", "objects"):
			if key in event:
				_integer(event[key], f"events[{index}].{key}")
		if "device_used" in event:
			_need(type(event["device_used"]) is int and event["device_used"] in (0, 1),
				f"events[{index}].device_used must be integer 0 or 1")
		_need(seq > previous_seq and time_ns > previous_time,
			"events must have strictly increasing seq and time_ns")
		previous_seq, previous_time = seq, time_ns
		seen.append(kind)

	positions = {kind: [i for i, actual in enumerate(seen) if actual == kind]
		for kind in _EVENT_FIELDS}
	for kind in ("session_open", "queue_create", "process_exit", "session_close",
			"session_reclaim"):
		_need(len(positions[kind]) == 1, f"exactly one {kind} event is required")
	for kind in ("transaction_submit", "gpu_complete", "transaction_retire",
			"root_release"):
		_need(len(positions[kind]) == 2, f"exactly two {kind} events are required")
	_need(len(positions["ticket_release"]) >= 2,
		"at least two ticket_release events are required")
	_need(len(positions["reset_proof"]) == (1 if receipt["recovery_required"] else 0),
		"reset_proof must appear exactly when recovery_required is true")
	_need(positions["session_open"][0] < positions["queue_create"][0]
		< positions["transaction_submit"][0],
		"session open and queue creation must precede rendering")

	queue = events[positions["queue_create"][0]]
	_integer(queue["queue_id"], "queue_id", 1)
	transactions = {}
	for frame in receipt["required_frames"]:
		submits = [events[i] for i in positions["transaction_submit"]
			if type(events[i]["frame"]) is int and events[i]["frame"] == frame]
		_need(len(submits) == 1, f"exactly one RM006 frame {frame} submission is required")
		submitted = submits[0]
		_need(submitted["workload"] == "RM006", "submitted workload mismatch")
		_need(submitted["queue_id"] == queue["queue_id"], "queue identity mismatch")
		_integer(submitted["queue_sequence"], "queue_sequence", 1)
		for value, name in ((submitted["transaction_id"], "transaction_id"),
				(submitted["root_lease_id"], "root_lease_id")):
			_integer(value, name, 1)
		_need(isinstance(submitted["ticket_ids"], list) and submitted["ticket_ids"],
			"transaction must name at least one ticket")
		_need(all(type(value) is int and value > 0 for value in submitted["ticket_ids"])
			and len(set(submitted["ticket_ids"])) == len(submitted["ticket_ids"]),
			"ticket IDs must be unique positive integers")
		transactions[submitted["transaction_id"]] = submitted
	_need(len(transactions) == 2, "transaction IDs must be unique across frames")
	frame0 = next(submitted for submitted in transactions.values()
		if submitted["frame"] == 0)
	frame30 = next(submitted for submitted in transactions.values()
		if submitted["frame"] == 30)
	_need(frame0["seq"] < frame30["seq"], "frame 0 must be submitted before frame 30")
	_need(frame0["queue_sequence"] < frame30["queue_sequence"],
		"frame 0 queue sequence must precede frame 30")
	expected_ticket_releases = sum(len(event["ticket_ids"])
		for event in transactions.values())
	_need(len(positions["ticket_release"]) == expected_ticket_releases,
		"ticket release events must correspond exactly to both submissions")
	completion_cookies = []
	for transaction_id, submitted in transactions.items():
		completed = [event for event in events if event["type"] == "gpu_complete"
			and event["transaction_id"] == transaction_id]
		retired = [event for event in events if event["type"] == "transaction_retire"
			and event["transaction_id"] == transaction_id]
		root = [event for event in events if event["type"] == "root_release"
			and event["transaction_id"] == transaction_id]
		tickets = [event for event in events if event["type"] == "ticket_release"
			and event["transaction_id"] == transaction_id]
		_need(len(completed) == len(retired) == len(root) == 1,
			f"transaction {transaction_id} needs one completion, retirement, and root release")
		completed, retired, root = completed[0], retired[0], root[0]
		_need(completed["queue_id"] == retired["queue_id"] == submitted["queue_id"],
			"queue identity mismatch")
		_integer(completed["cookie"], "completion cookie", 1)
		_integer(retired["cookie"], "retirement cookie", 1)
		_need(completed["cookie"] == retired["cookie"], "completion and retirement cookie mismatch")
		completion_cookies.append(completed["cookie"])
		_need(retired["ticket_ids"] == submitted["ticket_ids"],
			"retirement ticket set differs from submission")
		_need([event["ticket_id"] for event in tickets] == submitted["ticket_ids"],
			"released ticket list/order differs from submitted ticket list")
		for event in tickets:
			_integer(event["ticket_id"], "ticket_id", 1)
			_integer(event["transaction_id"], "ticket transaction_id", 1)
		_need(root["root_lease_id"] == submitted["root_lease_id"],
			"root lease release identity mismatch")
		_need(submitted["seq"] < completed["seq"] < retired["seq"]
			and retired["seq"] < tickets[0]["seq"] <= tickets[-1]["seq"]
			< root["seq"], "transaction completion and release ordering is invalid")
	_need(len(set(completion_cookies)) == 2, "frame completion cookies must be unique")
	_need(len({event["root_lease_id"] for event in transactions.values()}) == 2,
		"frame root leases must be unique")
	queue_sequences = [event["queue_sequence"] for event in transactions.values()]
	_need(len(set(queue_sequences)) == 2,
		"queue sequences must be unique across frame submissions")
	process_exit = events[positions["process_exit"][0]]
	close = events[positions["session_close"][0]]
	reclaim = events[positions["session_reclaim"][0]]
	_need(control["started_ns"] > reclaim["time_ns"],
		"post-close RM001 control must start after RM006 session reclamation")
	last_release = max(event["seq"] for event in events
		if event["type"] in ("ticket_release", "root_release"))
	_need(max(positions["transaction_retire"]) < positions["process_exit"][0]
		and last_release < process_exit["seq"] < close["seq"],
		"both transactions and resource releases must precede process exit and close")
	if receipt["recovery_required"]:
		reset = events[positions["reset_proof"][0]]
		_need(close["seq"] < reset["seq"] < reclaim["seq"],
			"reset proof must follow close and precede reclamation")
	else:
		_need(close["seq"] < reclaim["seq"], "session close must precede reclamation")
	_need(process_exit["exit_code"] == 0,
		"application process must exit successfully")
	_need(close["close_status"] == 0,
		"session close must succeed")
	reset = events[positions["reset_proof"][0]] if receipt["recovery_required"] else None
	if reset is not None:
		_need(reset["context_stopped"] is True and reset["tlb_invalidated"] is True,
			"reset proof must confirm context stop and TLB invalidation")
		for key in ("context_generation_before", "context_generation_after",
				"tlb_generation_before", "tlb_generation_after"):
			_integer(reset[key], f"reset_proof.{key}")
		_need(reset["context_generation_after"] > reset["context_generation_before"]
			and reset["tlb_generation_after"] > reset["tlb_generation_before"],
			"reset and TLB generations must advance")
	reclaimed = reclaim
	for key in ("queue_handles", "queue_instances", "outstanding_tickets",
			"root_leases", "bindings", "vm_pins", "table_pages", "objects"):
		_need(reclaimed[key] == 0, f"session reclaim has nonzero {key}")
	last_submission = max(transactions.values(), key=lambda event: event["seq"])
	_need(reclaimed["last_admitted_queue"] == last_submission["queue_id"]
		and reclaimed["last_admitted_sequence"] == last_submission["queue_sequence"],
		"session reclaim last-admitted queue/sequence mismatch")
	kernel = _verify_kernel_reclaim(receipt, kernel_log_bytes,
		capture_manifest_bytes)
	_need(kernel["session"] == receipt["session_id"]
		and kernel["team"] == receipt["team_id"],
		"kernel reclaim session/team identity mismatch")
	_need(kernel["queue"] == reclaimed["last_admitted_queue"]
		and kernel["sequence"] == reclaimed["last_admitted_sequence"],
		"kernel reclaim last-admitted queue/sequence mismatch")
	_need(kernel["device_used"] == reclaimed["device_used"],
		"kernel reclaim device_used disagrees with receipt")
	field_map = {"queue_handles": "queue_handles", "queue_instances": "queue_instances",
		"tickets": "outstanding_tickets", "roots": "root_leases",
		"bindings": "bindings", "pins": "vm_pins", "pages": "table_pages",
		"objects": "objects"}
	for kernel_key, receipt_key in field_map.items():
		_need(kernel[kernel_key] == reclaimed[receipt_key],
			f"kernel reclaim {kernel_key} disagrees with receipt")
	return True


def main():
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("receipt", type=Path)
	parser.add_argument("--kernel-log", type=Path, required=True,
		help="raw kernel log containing the hash-bound reclaim line")
	parser.add_argument("--capture-manifest", type=Path, required=True,
		help="external run/boot/candidate identity manifest")
	args = parser.parse_args()
	try:
		receipt_bytes = _read_limited(args.receipt, _MAX_RECEIPT_BYTES,
			"lifecycle receipt")
		validate_receipt(_load_receipt_bytes(receipt_bytes),
			_read_limited(args.kernel_log, _MAX_KERNEL_LOG_BYTES, "kernel log"),
			_read_limited(args.capture_manifest, _MAX_CAPTURE_MANIFEST_BYTES,
				"capture manifest"))
	except (OSError, ValueError) as error:
		print(f"INVALID lifecycle receipt: {error}", file=sys.stderr)
		return 1
	print("VALID lifecycle receipt structure and hash-bound kernel reclaim record "
		"(evidence authenticity and physical truth not verified)")
	return 0


if __name__ == "__main__":
	sys.exit(main())
