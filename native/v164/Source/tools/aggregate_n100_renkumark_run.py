#!/usr/bin/env python3
"""Join candidate, guest manifest, launch and RM006 lifecycle receipts.

This is an evidence consistency checker. It does not authenticate the source
of supplied files, prove that runtime objects were loaded, or verify pixels.
Pixel and HDMI claims remain a separate independent acceptance input.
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
from validate_n100_launch_lifecycle_receipt import (
	ReceiptError, validate_launch_receipt)
from verify_n100_final_session import audit as audit_final_session, read_capture


MANIFEST_LINE = re.compile(r"([0-9a-f]{64})  ([^\s]+)\Z")
GUEST_MANIFEST_RECEIPT = re.compile(
	r"([0-9a-f]{64})  home/v91-runtime\.sha256\Z")
LIFECYCLE_HELPER_PATH = "home/n100_lifecycle_transition"
PACKAGE_RUNTIME_ALLOWLIST = {
	"system/add-ons/kernel/bus_managers/intel_memory_owner",
	"system/lib/libvulkan_intel.so",
	"home/v91-suite.sh",
	"home/v91-session-receipts.sh",
	LIFECYCLE_HELPER_PATH,
}
SAFE_ID = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.+-]{0,127}\Z")
RUN_BEGIN = re.compile(r"BEGIN ([A-Za-z0-9_-]+) (.+)\Z")
RUN_END = re.compile(r"END ([A-Za-z0-9_-]+) (-?[0-9]+) (.+)\Z")
EXPECTED_LAUNCHES = [
	("RM001-clean", "RM001", "./renkumark", 30),
	("RM003-depth", "RM003", "./renkumark", 30),
	("RM003-witness", "RM003", "/boot/home/v91-depth-witness", 30),
	("RM002-frame0", "RM002", "./renkumark", 0),
	("RM002-frame30", "RM002", "./renkumark", 30),
	("RM004-blend", "RM004", "./renkumark", 30),
	("RM005-mrt", "RM005", "./renkumark", 30),
	("RM001-after-mrt", "RM001", "./renkumark", 30),
	("RM005-restart", "RM005", "./renkumark", 30),
	("RM006-frame0", "RM006", "./renkumark", 0),
	("RM006-frame30", "RM006", "./renkumark", 30),
	("RM006-restart", "RM006", "./renkumark", 30),
	("RM001-after-light", "RM001", "./renkumark", 30),
	("RM001-sustained", "RM001", "./renkumark", 30),
]
RM006_LABELS = ("RM006-frame0", "RM006-frame30", "RM006-restart")
SUSTAINED_SECONDS = 600
MAX_JSON_BYTES = 16 * 1024 * 1024
MAX_MANIFEST_BYTES = 64 * 1024 * 1024
MAX_PROBE_BYTES = 8 * 1024 * 1024
MAX_STATUS_BYTES = 64
MAX_LIFECYCLE_LOG_BYTES = 64 * 1024 * 1024


class AggregateError(ValueError):
	pass


def require(condition, message):
	if not condition:
		raise AggregateError(message)


def _regular_bytes(path, maximum, label):
	path = Path(path)
	try:
		info = path.lstat()
	except OSError as error:
		raise AggregateError(f"{label} cannot be read: {error}") from error
	require(stat.S_ISREG(info.st_mode), f"{label} must be a regular non-symlink file")
	if info.st_size > maximum:
		raise AggregateError(f"{label} exceeds {maximum} bytes")
	data = path.read_bytes()
	require(len(data) == info.st_size, f"{label} changed while reading")
	return data


def _json_file(path, label):
	data = _regular_bytes(path, MAX_JSON_BYTES, label)
	try:
		value = json.loads(data.decode("utf-8"))
	except (UnicodeDecodeError, json.JSONDecodeError, RecursionError) as error:
		raise AggregateError(f"{label} is invalid JSON: {error}") from error
	require(type(value) is dict, f"{label} must contain an object")
	return value, hashlib.sha256(data).hexdigest()


def _safe_id(value, label):
	require(type(value) is str and SAFE_ID.fullmatch(value) is not None,
		f"{label} is not a safe identifier")


def _parse_manifest(data):
	try:
		text = data.decode("ascii")
	except UnicodeDecodeError as error:
		raise AggregateError("candidate runtime manifest must be ASCII") from error
	entries = {}
	for number, line in enumerate(text.splitlines(), 1):
		match = MANIFEST_LINE.fullmatch(line)
		require(match is not None, f"malformed candidate manifest row {number}")
		digest, path = match.groups()
		parts = Path(path).parts
		require(not Path(path).is_absolute() and ".." not in parts
			and "\\" not in path, f"unsafe candidate manifest path {path!r}")
		require(path not in entries, f"duplicate candidate manifest path {path!r}")
		entries[path] = digest
	entry_count = len(entries)
	require(entry_count in (247, 248),
		f"candidate runtime manifest must have 247 entries, or 248 with the lifecycle helper; found {entry_count}")
	helper_path = LIFECYCLE_HELPER_PATH
	if entry_count == 247:
		require(helper_path not in entries,
			"247-entry baseline must not contain the lifecycle helper")
	else:
		require(helper_path in entries,
			"248-entry runtime manifest must add home/n100_lifecycle_transition")
	return entries


def _validate_candidate(candidate_verification, candidate_identity,
		full_manifest_bytes, run_identity, package_trial_manifest=None):
	manifest_hash = hashlib.sha256(full_manifest_bytes).hexdigest()
	entries = _parse_manifest(full_manifest_bytes)
	entry_count = len(entries)
	image = candidate_verification.get("image_identity")
	manifest = candidate_verification.get("manifest")
	require(type(image) is dict and type(manifest) is dict,
		"candidate verification is missing image/manifest records")
	candidate_sha = image.get("sha256")
	require(type(candidate_sha) is str and re.fullmatch(r"[0-9a-f]{64}", candidate_sha),
		"candidate verification image SHA is invalid")
	require(image.get("identity_basis") == "exact content digest and size",
		"candidate image identity is not content-addressed")
	helper_record = None
	package_manifest_hash = None
	if entry_count == 248:
		helper_record, package_manifest_hash = _validate_lifecycle_helper_package(
			package_trial_manifest, entries, manifest_hash, candidate_sha)
	else:
		require(package_trial_manifest is None,
			"lifecycle helper package evidence is only valid with the 248-entry manifest")
	require(manifest.get("sha256") == manifest_hash
		and manifest.get("entries") == entry_count
		and manifest.get("embedded_manifest_matches") is True,
		f"candidate verification does not match the exact {entry_count}-entry manifest")
	require(run_identity.get("candidate_sha256") == candidate_sha,
		"run identity candidate image hash mismatch")
	for field in ("candidate_id", "source_revision", "build_id", "run_id", "boot_id"):
		_safe_id(run_identity.get(field), f"run identity {field}")
	require(candidate_identity.get("schema") == "renkuos.candidate_runtime_identity.v1",
		"candidate identity schema mismatch")
	require(candidate_identity.get("candidate_id") == run_identity["candidate_id"]
		and candidate_identity.get("source_revision") == run_identity["source_revision"]
		and candidate_identity.get("build_id") == run_identity["build_id"],
		"candidate identity labels disagree with run identity")
	# This is intentionally the owner+ANV subset manifest from the candidate
	# identity record. Never compare it with the full 247-entry manifest digest.
	artifacts = candidate_identity.get("artifacts")
	require(type(artifacts) is list and len(artifacts) == 2,
		"candidate identity must contain owner and ANV artifact entries")
	artifact_map = {}
	for artifact in artifacts:
		require(type(artifact) is dict, "candidate identity artifact must be an object")
		path, digest = artifact.get("path"), artifact.get("sha256")
		require(path in ("system/add-ons/kernel/bus_managers/intel_memory_owner",
		"system/lib/libvulkan_intel.so"), "unexpected candidate identity artifact path")
		require(type(digest) is str and re.fullmatch(r"[0-9a-f]{64}", digest),
			"candidate identity artifact SHA is invalid")
		require(path not in artifact_map, "duplicate candidate identity artifact")
		artifact_map[path] = digest
	require(set(artifact_map) == {
		"system/add-ons/kernel/bus_managers/intel_memory_owner",
		"system/lib/libvulkan_intel.so"}, "candidate owner/ANV artifact set incomplete")
	for path, digest in artifact_map.items():
		require(entries.get(path) == digest,
			f"candidate owner/ANV artifact {path} disagrees with full manifest")
	readbacks = candidate_identity.get("package_readbacks")
	require(type(readbacks) is dict, "candidate package readback record is required")
	for label in ("owner_module", "anv_library"):
		result = readbacks.get(label)
		require(type(result) is dict and result.get("checked") is True
			and result.get("matches") is True,
			f"candidate {label} package readback was not verified")
	result = {
		"candidate_id": run_identity["candidate_id"],
		"candidate_sha256": candidate_sha,
		"full_runtime_manifest_sha256": manifest_hash,
		"runtime_entries": entry_count,
		"source_revision": run_identity["source_revision"],
		"build_id": run_identity["build_id"],
		"candidate_verification_sha256": candidate_verification.get("_input_sha256"),
		"candidate_identity_sha256": candidate_identity.get("_input_sha256"),
		"identity_scope": "candidate filesystem bytes; runtime loading not established",
	}
	if helper_record is not None:
		result["lifecycle_helper"] = helper_record
		result["package_trial_manifest_sha256"] = package_manifest_hash
	return result


def _validate_lifecycle_helper_package(package_trial_manifest, entries,
		manifest_hash, candidate_sha256):
	helper_path = LIFECYCLE_HELPER_PATH
	require(type(package_trial_manifest) is dict,
		"248-entry manifest requires frozen candidate package-trial evidence")
	package_manifest_hash = package_trial_manifest.get("_input_sha256")
	require(type(package_manifest_hash) is str
		and re.fullmatch(r"[0-9a-f]{64}", package_manifest_hash) is not None,
		"candidate package-trial evidence must be loaded from a hashed regular file")
	require(package_trial_manifest.get("artifact_role") == "host-packaging-trial"
		and package_trial_manifest.get("qualification_status") == "not-qualified"
		and package_trial_manifest.get("physical_deployment") is False,
		"candidate package-trial evidence role or qualification state is invalid")
	require(package_trial_manifest.get("trial_image_sha256") == candidate_sha256,
		"package-trial image SHA does not match candidate image identity")
	require(package_trial_manifest.get("runtime_manifest_sha256") == manifest_hash
		and package_trial_manifest.get("runtime_entry_count") == 248,
		"package-trial runtime manifest identity or entry count mismatch")
	base_manifest_sha = package_trial_manifest.get("base_runtime_manifest_sha256")
	require(type(base_manifest_sha) is str
		and re.fullmatch(r"[0-9a-f]{64}", base_manifest_sha) is not None,
		"package-trial base runtime manifest identity is invalid")
	require(package_trial_manifest.get("lifecycle_helper_runtime_path") == helper_path,
		"package-trial lifecycle helper runtime path mismatch")
	input_hashes = package_trial_manifest.get("input_sha256")
	require(type(input_hashes) is dict,
		"package-trial input hashes are missing")
	helper_sha = input_hashes.get("lifecycle_helper")
	require(type(helper_sha) is str
		and re.fullmatch(r"[0-9a-f]{64}", helper_sha) is not None
		and entries.get(helper_path) == helper_sha,
		"lifecycle helper SHA does not match the 248-entry manifest")
	require(package_trial_manifest.get("lifecycle_helper_readback_sha256") == helper_sha
		and package_trial_manifest.get("lifecycle_helper_readback_executable") is True,
		"lifecycle helper package readback hash or executable bit is invalid")
	mode = package_trial_manifest.get("lifecycle_helper_mode")
	require(type(mode) is str and re.fullmatch(r"0o[0-7]{3,4}", mode) is not None
		and int(mode, 8) & 0o111 != 0,
		"lifecycle helper package mode is missing executable permission")
	changed = package_trial_manifest.get("changed_runtime_paths")
	require(type(changed) is list and all(type(path) is str for path in changed)
		and len(changed) == len(set(changed)) and helper_path in changed,
		"package-trial delta does not identify the added lifecycle helper")
	allowlisted = package_trial_manifest.get("allowlisted_runtime_paths")
	require(type(allowlisted) is list
		and allowlisted == sorted(PACKAGE_RUNTIME_ALLOWLIST),
		"package-trial runtime allowlist mismatch")
	delta = package_trial_manifest.get("runtime_delta")
	require(type(delta) is list and len(delta) == len(changed)
		and all(type(record) is dict for record in delta),
		"package-trial runtime delta records are incomplete")
	delta_by_path = {}
	for record in delta:
		path = record.get("path")
		require(type(path) is str and path in changed and path not in delta_by_path,
			"package-trial runtime delta has an unknown or duplicate path")
		require(path in PACKAGE_RUNTIME_ALLOWLIST,
			"package-trial runtime delta changes a non-allowlisted path")
		if record.get("change") == "added":
			require(path == helper_path
				and set(record) == {"path", "change", "after_sha256"}
				and record.get("after_sha256") == helper_sha,
				"only the lifecycle helper may be added, with its verified SHA")
		else:
			require(record.get("change") == "updated"
				and set(record) == {"path", "change", "before_sha256", "after_sha256"}
				and type(record.get("before_sha256")) is str
				and re.fullmatch(r"[0-9a-f]{64}", record["before_sha256"]) is not None
				and record.get("after_sha256") == entries.get(path),
				"package-trial updated runtime row does not match the full manifest")
		delta_by_path[path] = record
	require(set(delta_by_path) == set(changed)
		and delta_by_path[helper_path].get("change") == "added",
		"package-trial runtime delta must contain exactly one added helper row")
	audit = package_trial_manifest.get("audit")
	require(type(audit) is dict
		and audit.get("verified_runtime_entries") == 248,
		"package-trial audit did not verify all 248 runtime entries")
	return ({"runtime_path": helper_path, "sha256": helper_sha,
		"package_trial_image_sha256": package_trial_manifest["trial_image_sha256"],
		"runtime_manifest_sha256": manifest_hash},
		package_manifest_hash)


def _expected_args(label, test_id, executable, frame, results_guest_path):
	args = [executable, "--test", test_id, "--capture-frame", str(frame)]
	if label == "RM001-sustained":
		args += ["--duration-seconds", str(SUSTAINED_SECONDS)]
	return args + ["--output", f"{results_guest_path}/{label}"]


def _read_text(path, maximum, label):
	data = _regular_bytes(path, maximum, label)
	try:
		return data.decode("utf-8")
	except UnicodeDecodeError as error:
		raise AggregateError(f"{label} must be UTF-8") from error


def _launch_set(results, run_identity, manifest_hash):
	results = Path(results).resolve(strict=True)
	probe = _read_text(results / "probe.log", MAX_PROBE_BYTES, "guest probe log")
	require("WORKLOAD_FAILURES 0" in probe.splitlines(),
		"guest suite reports workload failures")
	require(probe.splitlines().count("RUN_MODE qualification+sustained") == 1,
		"guest probe does not confirm the full qualification and sustained mode")
	begin_rows = [RUN_BEGIN.fullmatch(line) for line in probe.splitlines()
		if line.startswith("BEGIN ")]
	end_rows = [RUN_END.fullmatch(line) for line in probe.splitlines()
		if line.startswith("END ")]
	require(all(begin_rows) and all(end_rows),
		"guest probe has malformed BEGIN/END records")
	begin_labels = [match.group(1) for match in begin_rows]
	end_labels = [match.group(1) for match in end_rows]
	expected_labels = [row[0] for row in EXPECTED_LAUNCHES]
	require(begin_labels == expected_labels and end_labels == expected_labels,
		"guest BEGIN/END launch sequence differs from the qualified suite order")
	end_codes = {match.group(1): int(match.group(2)) for match in end_rows}
	require(all(code == 0 for code in end_codes.values()),
		"one or more guest workload invocations exited nonzero")
	manifest_receipt = _read_text(results / "runtime-manifest.sha256", 256,
		"guest runtime-manifest.sha256 receipt")
	receipt_rows = manifest_receipt.splitlines()
	require(len(receipt_rows) == 1, "guest runtime manifest receipt must have one line")
	match = GUEST_MANIFEST_RECEIPT.fullmatch(receipt_rows[0])
	require(match is not None, "guest manifest receipt path/format is invalid")
	require(match.group(1) == manifest_hash,
		"guest runtime-manifest receipt does not match candidate manifest bytes")

	teams = set()
	launches = []
	for label, workload, executable, frame in EXPECTED_LAUNCHES:
		team_text = _read_text(results / f"{label}.team", 64, f"{label}.team").strip()
		require(re.fullmatch(r"[1-9][0-9]*", team_text) is not None,
			f"{label} team identity is invalid")
		team = int(team_text)
		require(team not in teams, "application team identity reused across launches")
		teams.add(team)
		launch_token = _read_text(results / f"{label}.launch", 256,
			f"{label}.launch").strip()
		require(re.fullmatch(re.escape(label) + r"-\d{8}T\d{6}Z-" + str(team),
			launch_token) is not None, f"{label} launch token/team mismatch")
		status_text = _read_text(results / f"{label}.status", MAX_STATUS_BYTES,
			f"{label}.status").strip()
		require(status_text == "0", f"{label} exited nonzero")
		require(end_codes[label] == 0,
			f"{label} END record reports a nonzero exit status")
		require(status_text == str(end_codes[label]),
			f"{label} status disagrees with END record")
		argv_text = _read_text(results / f"{label}.argv", 4096, f"{label}.argv")
		argv = argv_text.splitlines()
		require(argv == _expected_args(label, workload, executable, frame,
			"/boot/home/v91-results"), f"{label} exact argv does not match suite plan")
		marker = f"renkumark workload start token={launch_token}"
		logs = []
		for suffix in ("syslog", "syslog.1"):
			path = results / f"{label}.{suffix}"
			if path.exists():
				logs.append(_read_text(path, MAX_LIFECYCLE_LOG_BYTES,
					f"{label}.{suffix}"))
		if label == "RM001-sustained" and (results / "session-lifecycle/sustained-start").exists():
			try:
				lines, _ = read_capture(results, "sustained-start")
			except (OSError, ValueError) as error:
				raise AggregateError(f"invalid sustained start capture: {error}") from error
		else:
			lines = [line for log in logs for line in log.splitlines()]
		require(sum(line.endswith(marker) for line in lines) == 1,
			f"{label} has no syslog start marker bound to its launch token")
		report_path = results / label / "report.json"
		report, report_sha = _json_file(report_path, f"{label} application report")
		require(report.get("test_id") == workload,
			f"{label} application report workload mismatch")
		require(type(report.get("capture_frame")) is int
			and report["capture_frame"] == frame,
			f"{label} application report frame mismatch")
		require(type(report.get("run_id")) is str and report["run_id"],
			f"{label} application report run_id is missing")
		require(type(report.get("source_revision")) is str
			and SAFE_ID.fullmatch(report["source_revision"]) is not None,
			f"{label} application report source revision is invalid")
		if label == "RM001-sustained":
			measurement = report.get("measurement")
			require(type(measurement) is dict
				and type(measurement.get("requested_duration_seconds")) is int
				and measurement["requested_duration_seconds"] == SUSTAINED_SECONDS
				and type(measurement.get("render_loop_duration_ms")) in (int, float)
				and measurement["render_loop_duration_ms"] >= SUSTAINED_SECONDS * 1000,
				"RM001 sustained report does not prove the requested 600-second render loop")
		launches.append({"label": label, "workload": workload, "frame": frame,
			"team_id": team, "launch_token": launch_token,
			"argv_sha256": hashlib.sha256(argv_text.encode()).hexdigest(),
			"application_run_id": report["run_id"],
			"application_source_revision": report["source_revision"],
			"application_report_sha256": report_sha,
			"exit_code": end_codes[label]})
	require(len({launch["application_run_id"] for launch in launches}) == len(launches),
		"application report run_id must be unique across workload launches")
	return launches


def _inside_results(results, relative, label):
	path = Path(relative)
	require(not path.is_absolute() and ".." not in path.parts,
		f"{label} must be a relative path inside guest results")
	resolved = (Path(results) / path).resolve(strict=True)
	try:
		resolved.relative_to(Path(results).resolve(strict=True))
	except ValueError as error:
		raise AggregateError(f"{label} escapes guest results") from error
	return resolved


def _lifecycle_set(results, index_path, run_identity, candidate, manifest_hash,
		launches):
	index, index_sha = _json_file(index_path, "RM006 lifecycle index")
	require(set(index) == {"schema_version", "evidence_class", "records"}
		and type(index["schema_version"]) is int and index["schema_version"] == 1
		and index["evidence_class"] == "per-launch RM006 lifecycle receipt index",
		"RM006 lifecycle index schema mismatch")
	need = set(RM006_LABELS)
	require(type(index["records"]) is list and len(index["records"]) == len(need),
		"one lifecycle receipt is required for each RM006 frame/restart launch")
	by_launch = {launch["label"]: launch for launch in launches}
	records = {}
	for row in index["records"]:
		require(type(row) is dict and set(row) == {
			"launch_label", "receipt", "kernel_log", "capture_manifest"},
			"lifecycle index record fields mismatch")
		label = row["launch_label"]
		require(label in need and label not in records,
			"lifecycle index has unknown or duplicate launch label")
		paths = {key: _inside_results(results, row[key], f"{label}.{key}")
			for key in ("receipt", "kernel_log", "capture_manifest")}
		receipt, receipt_sha = _json_file(paths["receipt"], f"{label} lifecycle receipt")
		log_bytes = _regular_bytes(paths["kernel_log"], MAX_LIFECYCLE_LOG_BYTES,
			f"{label} raw kernel log")
		manifest_bytes = _regular_bytes(paths["capture_manifest"], MAX_JSON_BYTES,
			f"{label} capture manifest")
		launch = by_launch[label]
		for key, expected in (("candidate_id", run_identity["candidate_id"]),
				("candidate_sha256", candidate["candidate_sha256"]),
				("boot_id", run_identity["boot_id"]),
				("run_id", run_identity["run_id"]),
				("runtime_manifest_sha256", manifest_hash),
				("launch_label", label), ("launch_token", launch["launch_token"]),
				("team_id", launch["team_id"])):
			require(receipt.get(key) == expected,
				f"{label} lifecycle {key} disagrees with candidate/launch identity")
		try:
			validate_launch_receipt(receipt, log_bytes, manifest_bytes)
		except ReceiptError as error:
			raise AggregateError(f"{label} lifecycle receipt invalid: {error}") from error
		frames = {"RM006-frame0": 0, "RM006-frame30": 30, "RM006-restart": 30}
		require(receipt["frame"] == frames[label],
			f"{label} lifecycle frame identity mismatch")
		records[label] = {"receipt_sha256": receipt_sha,
			"kernel_log_sha256": hashlib.sha256(log_bytes).hexdigest(),
			"session_id": receipt["session_id"], "team_id": receipt["team_id"],
			"frame": receipt["frame"], "launch_token": receipt["launch_token"],
			"event_consistency": "validated; physical truth not authenticated"}
	require(set(records) == need, "RM006 lifecycle receipt set is incomplete")
	require(len({record["session_id"] for record in records.values()}) == len(need),
		"RM006 launches must have distinct session identities")
	return {"index_sha256": index_sha, "launches": records,
		"claim_scope": "per-launch lifecycle receipts; not hardware reset authentication"}


def _final_session_set(results, run_identity, candidate, launches):
	try:
		record = audit_final_session(Path(results))
	except (OSError, ValueError) as error:
		raise AggregateError(f"final sustained-session close/reclaim audit failed: {error}") from error
	require(record["workload"] == "RM001-sustained"
		and launches[-1]["label"] == "RM001-sustained"
		and record["team"] == launches[-1]["team_id"],
		"final session reclaim does not belong to the sustained RM001 launch")
	capture_hashes = {}
	phases = ["after-final-close", "after-quiescence"]
	if (Path(results) / "session-lifecycle/sustained-start").exists():
		phases.insert(0, "sustained-start")
	for phase in phases:
		folder = Path(results) / "session-lifecycle" / phase
		files = {}
		for path in sorted(folder.iterdir(), key=lambda item: item.name):
			limit = MAX_LIFECYCLE_LOG_BYTES if path.name.startswith("syslog") else 64 * 1024
			data = _regular_bytes(path, limit, f"{phase}/{path.name}")
			files[path.name] = hashlib.sha256(data).hexdigest()
		capture_hashes[phase] = files
	return {"candidate_id": run_identity["candidate_id"],
		"candidate_sha256": candidate["candidate_sha256"],
		"run_id": run_identity["run_id"], "boot_id": run_identity["boot_id"],
		**record, "capture_file_sha256": capture_hashes,
		"claim_scope": "host audit of guest logs; identity source is operator supplied"}


def aggregate(candidate_verification, candidate_identity, full_manifest_bytes,
		run_identity, guest_results, lifecycle_index,
		package_trial_manifest=None):
	candidate = _validate_candidate(candidate_verification, candidate_identity,
		full_manifest_bytes, run_identity, package_trial_manifest)
	manifest_hash = candidate["full_runtime_manifest_sha256"]
	entry_count = candidate["runtime_entries"]
	launches = _launch_set(guest_results, run_identity, manifest_hash)
	lifecycle = _lifecycle_set(guest_results, lifecycle_index, run_identity,
		candidate, manifest_hash, launches)
	final_session = _final_session_set(guest_results, run_identity, candidate,
		launches)
	return {
		"schema_version": 1,
		"evidence_class": "host aggregation of candidate, guest self-check and lifecycle receipts",
		"run_id": run_identity["run_id"],
		"boot_id": run_identity["boot_id"],
		"candidate": candidate,
		"guest_manifest_self_check": {
			"manifest_sha256": manifest_hash,
			"entry_count": entry_count,
			"receipt_matches_candidate_bytes": True,
			"scope": "guest-reported sha256sum receipt; not runtime loader proof",
		},
		"launches": launches,
		"rm006_lifecycle": lifecycle,
		"final_session_lifecycle": final_session,
		"visual_acceptance": {
			"status": "not evaluated here",
			"required_independent_workloads": [label for label, *_ in EXPECTED_LAUNCHES],
			"scope": "pixel/HDMI correctness must come from separate QA evidence",
		},
	}


def main():
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("--candidate-verification", type=Path, required=True,
		help="JSON output from verify_candidate_runtime_image.py")
	parser.add_argument("--candidate-identity", type=Path, required=True,
		help="candidate artifact identity record (owner/ANV readbacks)")
	parser.add_argument("--full-runtime-manifest", type=Path, required=True,
		help="authoritative full 247-entry baseline or 248-entry helper sha256sum manifest")
	parser.add_argument("--run-identity", type=Path, required=True,
		help="operator supplied candidate/run/boot/source/build identity record")
	parser.add_argument("--guest-results", type=Path, required=True,
		help="captured /boot/home/v91-results directory")
	parser.add_argument("--lifecycle-index", type=Path, required=True,
		help="index of one raw lifecycle receipt per RM006 process launch")
	parser.add_argument("--candidate-package-trial-manifest", type=Path,
		help="frozen package-trial-manifest.json, required only for the 248-entry helper candidate")
	parser.add_argument("--output", type=Path, required=True)
	args = parser.parse_args()
	try:
		verification, verification_sha = _json_file(args.candidate_verification,
			"candidate verification")
		identity, identity_sha = _json_file(args.candidate_identity,
			"candidate identity")
		package_trial = None
		if args.candidate_package_trial_manifest is not None:
			package_trial, package_trial_sha = _json_file(
				args.candidate_package_trial_manifest, "candidate package-trial manifest")
			package_trial["_input_sha256"] = package_trial_sha
		run_identity, _ = _json_file(args.run_identity, "run identity")
		verification["_input_sha256"] = verification_sha
		identity["_input_sha256"] = identity_sha
		manifest_bytes = _regular_bytes(args.full_runtime_manifest,
			MAX_MANIFEST_BYTES, "full runtime manifest")
		result = aggregate(verification, identity, manifest_bytes, run_identity,
			args.guest_results, args.lifecycle_index, package_trial)
		args.output.parent.mkdir(parents=True, exist_ok=True)
		args.output.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n",
			encoding="utf-8")
	except (OSError, ValueError, KeyError, TypeError) as error:
		print(f"RenkuMark evidence aggregation failed: {error}", file=sys.stderr)
		return 1
	print("Evidence identities and ordered launches are structurally consistent; "
		"visual acceptance remains independent")
	return 0


if __name__ == "__main__":
	sys.exit(main())
