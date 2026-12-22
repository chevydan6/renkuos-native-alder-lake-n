#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Validate one RM006 process/session lifecycle receipt.

The receipt is deliberately per launch because the suite invokes frames 0,
30, and the restart as separate application processes. Validation establishes
schema, ordering, and hash-linked identity consistency; it cannot authenticate
the collector or prove physical GPU behavior.
"""

import re

from validate_n100_lifecycle_receipt import (
	ReceiptError, _HEX256, _integer, _need, _verify_kernel_reclaim)


COMMON = {"type", "seq", "time_ns", "boot_id", "session_id", "team_id"}
FIELDS = {
	"session_open": set(),
	"queue_create": {"queue_id"},
	"transaction_submit": {"queue_id", "transaction_id", "root_lease_id",
		"queue_sequence", "submission_sequence", "ticket_ids"},
	"gpu_complete": {"queue_id", "transaction_id", "cookie",
		"cookie_complement", "cookie_sequence", "cookie_match", "idle_clear",
		"tlb_invalidated"},
	"transaction_retire": {"queue_id", "transaction_id", "cookie", "ticket_ids"},
	"ticket_release": {"transaction_id", "ticket_id"},
	"root_release": {"transaction_id", "root_lease_id"},
	"session_close": {"close_status"},
	"reset_proof": {"context_stopped", "tlb_invalidated",
		"context_generation_before", "context_generation_after",
		"tlb_generation_before", "tlb_generation_after"},
	"session_reclaim": {"last_admitted_queue", "last_admitted_sequence",
		"device_used", "queue_handles", "queue_instances", "outstanding_tickets",
		"root_leases", "bindings", "vm_pins", "table_pages", "objects"},
}
ZERO_COUNTS = ("queue_handles", "queue_instances", "outstanding_tickets",
	"root_leases", "bindings", "vm_pins", "table_pages", "objects")


def validate_launch_receipt(receipt, kernel_log_bytes, capture_manifest_bytes):
	_need(type(receipt) is dict, "launch lifecycle receipt must be an object")
	keys = {"schema_version", "coverage", "candidate_id", "candidate_sha256",
		"boot_id", "run_id", "runtime_manifest_sha256", "launch_label",
		"launch_token", "workload", "frame", "session_id", "team_id",
		"process_id", "process_exit_evidence", "workload_source",
		"recovery_required", "events", "kernel_reclaim_log"}
	_need(set(receipt) == keys, "launch lifecycle receipt fields do not match schema")
	_need(type(receipt["schema_version"]) is int and receipt["schema_version"] == 2,
		"launch lifecycle schema_version must be 2")
	_need(receipt["coverage"] == "rm006_launch_lifecycle",
		"coverage must be rm006_launch_lifecycle")
	for key in ("candidate_id", "boot_id", "run_id"):
		_need(type(receipt[key]) is str and receipt[key], f"{key} is required")
	for key in ("candidate_sha256", "runtime_manifest_sha256"):
		_need(type(receipt[key]) is str and _HEX256.fullmatch(receipt[key]) is not None,
			f"{key} must be lowercase SHA-256")
	_need(receipt["workload"] == "RM006", "launch workload must be RM006")
	_need(type(receipt["frame"]) is int and receipt["frame"] in (0, 30),
		"launch frame must be integer 0 or 30")
	_need(receipt["launch_label"] in ("RM006-frame0", "RM006-frame30",
		"RM006-restart"), "unsupported RM006 launch label")
	label_frame = {"RM006-frame0": 0, "RM006-frame30": 30,
		"RM006-restart": 30}[receipt["launch_label"]]
	_need(receipt["frame"] == label_frame, "launch label/frame mismatch")
	team = _integer(receipt["team_id"], "team_id", 1)
	_need(_integer(receipt["session_id"], "session_id", 1) > 0,
		"session_id must be positive")
	_need(_integer(receipt["process_id"], "process_id", 1) == team,
		"application process and Haiku team identity mismatch")
	_need(type(receipt["recovery_required"]) is bool,
		"recovery_required must be boolean")
	_need(receipt["workload_source"] == "captured_exec_argv",
		"workload/frame identity must come from captured exec argv")
	exit_evidence = receipt["process_exit_evidence"]
	_need(type(exit_evidence) is dict and set(exit_evidence) == {
		"process_id", "exit_code", "team_file_sha256", "status_file_sha256",
		"argv_file_sha256", "launch_file_sha256"},
		"process_exit_evidence fields do not match schema")
	_need(_integer(exit_evidence["process_id"], "process_exit_evidence.process_id", 1)
		== receipt["process_id"] and exit_evidence["process_id"] == team,
		"guest wait evidence process/team identity mismatch")
	_need(type(exit_evidence["exit_code"]) is int and exit_evidence["exit_code"] == 0,
		"guest wait evidence reports nonzero exit")
	for key in ("team_file_sha256", "status_file_sha256", "argv_file_sha256",
			"launch_file_sha256"):
		_need(type(exit_evidence[key]) is str and _HEX256.fullmatch(exit_evidence[key]),
			f"{key} must be lowercase SHA-256")
	launch = receipt["launch_label"]
	_need(type(receipt["launch_token"]) is str and re.fullmatch(
		re.escape(launch) + r"-\d{8}T\d{6}Z-" + str(team),
		receipt["launch_token"]) is not None,
		"launch token does not identify its label/team")

	events = receipt["events"]
	_need(type(events) is list and events, "events must be a nonempty array")
	seen = []
	previous_seq = -1
	previous_time = -1
	for index, event in enumerate(events):
		_need(type(event) is dict, f"events[{index}] must be an object")
		kind = event.get("type")
		_need(type(kind) is str and kind in FIELDS,
			f"events[{index}] has unsupported event type")
		_need(set(event) == COMMON | FIELDS[kind],
			f"events[{index}] fields do not match {kind} schema")
		_need(event["boot_id"] == receipt["boot_id"],
			f"events[{index}] boot identity mismatch")
		_need(type(event["session_id"]) is int and event["session_id"] == receipt["session_id"],
			f"events[{index}] session identity mismatch")
		_need(type(event["team_id"]) is int and event["team_id"] == team,
			f"events[{index}] team identity mismatch")
		seq = _integer(event["seq"], f"events[{index}].seq")
		time_ns = _integer(event["time_ns"], f"events[{index}].time_ns")
		_need(seq > previous_seq and time_ns >= previous_time,
			"events must have strictly increasing seq and nondecreasing time_ns")
		previous_seq, previous_time = seq, time_ns
		for key in ("queue_id", "queue_sequence", "last_admitted_queue",
				"last_admitted_sequence", "transaction_id", "root_lease_id",
				"submission_sequence", "ticket_id", "cookie", "cookie_complement",
				"cookie_sequence", "pid"):
			if key in event:
				_integer(event[key], f"events[{index}].{key}",
					0 if key == "cookie_complement" else 1)
		if "ticket_ids" in event:
			_need(type(event["ticket_ids"]) is list and event["ticket_ids"]
				and all(type(ticket) is int and ticket > 0 for ticket in event["ticket_ids"])
				and len(set(event["ticket_ids"])) == len(event["ticket_ids"]),
				f"events[{index}].ticket_ids must be unique positive integers")
		if "frame" in event:
			_need(type(event["frame"]) is int and event["frame"] in (0, 30),
				f"events[{index}].frame must be 0 or 30")
		for key in ("queue_handles", "queue_instances", "outstanding_tickets",
				"root_leases", "bindings", "vm_pins", "table_pages", "objects"):
			if key in event:
				_integer(event[key], f"events[{index}].{key}")
		if "device_used" in event:
			_need(type(event["device_used"]) is int and event["device_used"] in (0, 1),
				f"events[{index}].device_used must be 0 or 1")
		seen.append(kind)

	positions = {kind: [i for i, event_kind in enumerate(seen) if event_kind == kind]
		for kind in FIELDS}
	for kind in ("session_open", "queue_create", "transaction_submit", "gpu_complete",
			"transaction_retire", "root_release", "session_close",
			"session_reclaim"):
		_need(len(positions[kind]) == 1, f"exactly one {kind} is required")
	_need(len(positions["ticket_release"]) >= 1,
		"at least one ticket_release is required")
	_need(len(positions["reset_proof"]) == int(receipt["recovery_required"]),
		"reset_proof presence disagrees with recovery_required")

	queue = events[positions["queue_create"][0]]
	submitted = events[positions["transaction_submit"][0]]
	completed = events[positions["gpu_complete"][0]]
	retired = events[positions["transaction_retire"][0]]
	root = events[positions["root_release"][0]]
	close = events[positions["session_close"][0]]
	reclaim = events[positions["session_reclaim"][0]]
	_need(positions["session_open"][0] < positions["queue_create"][0]
		< positions["transaction_submit"][0],
		"session open and queue creation must precede transaction submit")
	_need(submitted["queue_id"] == queue["queue_id"], "queue identity mismatch")
	_need(completed["queue_id"] == retired["queue_id"] == submitted["queue_id"]
		and completed["transaction_id"] == retired["transaction_id"]
		== submitted["transaction_id"], "transaction identity mismatch")
	_need(completed["cookie"] == retired["cookie"],
		"completion/retirement cookie mismatch")
	_need(completed["cookie_complement"] == (~completed["cookie"] & 0xffffffff)
		and completed["cookie_sequence"] == submitted["submission_sequence"]
		and completed["cookie_match"] is True
		and completed["idle_clear"] is True
		and completed["tlb_invalidated"] is True,
		"completion event lacks matching cookie/idle/TLB proof")
	_need(retired["ticket_ids"] == submitted["ticket_ids"],
		"retirement ticket list mismatch")
	releases = [events[i] for i in positions["ticket_release"]]
	_need([event["transaction_id"] for event in releases]
		== [submitted["transaction_id"]] * len(releases)
		and [event["ticket_id"] for event in releases] == submitted["ticket_ids"],
		"released ticket list/order differs from submitted transaction")
	_need(root["transaction_id"] == submitted["transaction_id"]
		and root["root_lease_id"] == submitted["root_lease_id"],
		"root lease release identity mismatch")
	_need(submitted["seq"] < completed["seq"] < root["seq"]
		< retired["seq"] < releases[0]["seq"] <= releases[-1]["seq"]
		< close["seq"],
		"transaction retirement and release ordering is invalid")
	_need(close["close_status"] == 0, "session close failed")
	_need(reclaim["last_admitted_queue"] == submitted["queue_id"]
		and reclaim["last_admitted_sequence"] == submitted["queue_sequence"],
		"reclaim last-admitted transaction identity mismatch")
	_need(reclaim["device_used"] == 1, "reclaim device_used must be 1")
	for key in ZERO_COUNTS:
		_need(reclaim[key] == 0, f"reclaim reports nonzero {key}")
	if receipt["recovery_required"]:
		reset = events[positions["reset_proof"][0]]
		_need(close["seq"] < reset["seq"] < reclaim["seq"],
			"reset proof must follow close and precede reclaim")
		_need(reset["context_stopped"] is True and reset["tlb_invalidated"] is True,
			"reset proof must confirm stopped context and invalidated TLB")
		for key in ("context_generation_before", "context_generation_after",
				"tlb_generation_before", "tlb_generation_after"):
			_integer(reset[key], f"reset_proof.{key}")
		_need(reset["context_generation_after"] > reset["context_generation_before"]
			and reset["tlb_generation_after"] > reset["tlb_generation_before"],
			"reset/TLB proof generations must advance")
	else:
		_need(close["seq"] < reclaim["seq"], "close must precede reclaim")

	kernel = _verify_kernel_reclaim(receipt, kernel_log_bytes, capture_manifest_bytes)
	_need(kernel["session"] == receipt["session_id"] and kernel["team"] == team,
		"raw kernel reclaim session/team mismatch")
	_need(kernel["queue"] == submitted["queue_id"]
		and kernel["sequence"] == submitted["queue_sequence"],
		"raw kernel reclaim does not match the submitted transaction")
	_need(kernel["device_used"] == reclaim["device_used"],
		"raw kernel reclaim device_used mismatch")
	field_map = {"queue_handles": "queue_handles", "queue_instances": "queue_instances",
		"tickets": "outstanding_tickets", "roots": "root_leases",
		"bindings": "bindings", "pins": "vm_pins", "pages": "table_pages",
		"objects": "objects"}
	for kernel_key, event_key in field_map.items():
		_need(kernel[kernel_key] == reclaim[event_key],
			f"raw kernel reclaim {kernel_key} mismatch")
	return True

