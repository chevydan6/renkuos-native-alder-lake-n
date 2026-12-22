#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Regression tests; raw kernel lines below are synthetic fixtures, not hardware."""
import copy
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from validate_n100_lifecycle_receipt import (
	ReceiptError, _load_json_bytes, _load_receipt_bytes, _read_limited,
	parse_kernel_reclaim_line, validate_receipt)


_CANDIDATE = "V-next-test"
_CANDIDATE_SHA = "a" * 64
_BOOT = "boot-abc"
_RUN = "run-test-001"
_SESSION = 17
_TEAM = 44
_QUEUE = 3
_LAST_SEQUENCE = 200


def _hash(data):
	return hashlib.sha256(data).hexdigest()


def _kernel_line(session=_SESSION, team=_TEAM, queue=_QUEUE,
		sequence=_LAST_SEQUENCE, **overrides):
	fields = {"device_used": 1, "queue_handles": 0, "queue_instances": 0,
		"outstanding_tickets": 0, "root_leases": 0, "bindings": 0,
		"vm_pins": 0, "table_pages": 0, "objects": 0}
	fields.update(overrides)
	return ("intel_memory_owner: buffer session reclaimed "
		f"id={session} team={team} device_used={fields['device_used']} "
		f"last_admitted_queue={queue} last_admitted_sequence={sequence} "
		f"queue_handles={fields['queue_handles']} "
		f"queue_instances={fields['queue_instances']} "
		f"outstanding_tickets={fields['outstanding_tickets']} "
		f"root_leases={fields['root_leases']} bindings={fields['bindings']} "
		f"vm_pins={fields['vm_pins']} table_pages={fields['table_pages']} "
		f"objects={fields['objects']}")


def external_artifacts(receipt, line=None, manifest_updates=None):
	"""Make hash-bound synthetic log/manifest inputs for parser unit tests."""
	if line is None:
		line = _kernel_line()
	log_bytes = ("boot started\n" + line + "\n").encode("ascii")
	manifest = {"schema_version": 1, "run_id": _RUN, "boot_id": _BOOT,
		"candidate_id": _CANDIDATE, "candidate_sha256": _CANDIDATE_SHA,
		"kernel_log_sha256": _hash(log_bytes)}
	if manifest_updates:
		manifest.update(manifest_updates)
	manifest_bytes = (json.dumps(manifest, sort_keys=True) + "\n").encode("utf-8")
	receipt["kernel_reclaim_log"] = {
		"sha256": _hash(log_bytes), "line_number": 2,
		"line_sha256": _hash(line.encode("ascii")),
		"capture_manifest_sha256": _hash(manifest_bytes)}
	return log_bytes, manifest_bytes


def check(receipt_value, log_bytes=None, manifest_bytes=None):
	if log_bytes is None or manifest_bytes is None:
		log_bytes, manifest_bytes = external_artifacts(receipt_value)
	return validate_receipt(receipt_value, log_bytes, manifest_bytes)


def event(kind, seq, **fields):
	return {"type": kind, "seq": seq, "time_ns": seq * 100,
		"boot_id": _BOOT, "session_id": _SESSION, "team_id": _TEAM, **fields}


def receipt(recovery=False):
	events = [
		event("session_open", 1),
		event("queue_create", 2, queue_id=_QUEUE),
		event("transaction_submit", 3, queue_id=_QUEUE, queue_sequence=100,
			transaction_id=9, root_lease_id=81, ticket_ids=[11, 12],
			workload="RM006", frame=0),
		event("gpu_complete", 4, queue_id=_QUEUE, transaction_id=9, cookie=12345),
		event("transaction_retire", 5, queue_id=_QUEUE, transaction_id=9,
			cookie=12345, ticket_ids=[11, 12]),
		event("ticket_release", 6, transaction_id=9, ticket_id=11),
		event("ticket_release", 7, transaction_id=9, ticket_id=12),
		event("root_release", 8, transaction_id=9, root_lease_id=81),
		event("transaction_submit", 9, queue_id=_QUEUE, queue_sequence=200,
			transaction_id=10, root_lease_id=82, ticket_ids=[13],
			workload="RM006", frame=30),
		event("gpu_complete", 10, queue_id=_QUEUE, transaction_id=10, cookie=23456),
		event("transaction_retire", 11, queue_id=_QUEUE, transaction_id=10,
			cookie=23456, ticket_ids=[13]),
		event("ticket_release", 12, transaction_id=10, ticket_id=13),
		event("root_release", 13, transaction_id=10, root_lease_id=82),
		event("process_exit", 14, pid=401, exit_code=0),
		event("session_close", 15, close_status=0),
	]
	if recovery:
		events.append(event("reset_proof", 16, context_stopped=True,
			tlb_invalidated=True, context_generation_before=5,
			context_generation_after=6, tlb_generation_before=7,
			tlb_generation_after=8))
	events.append(event("session_reclaim", len(events) + 1,
		last_admitted_queue=_QUEUE, last_admitted_sequence=_LAST_SEQUENCE,
		device_used=1, queue_handles=0, queue_instances=0, outstanding_tickets=0,
		root_leases=0, bindings=0, vm_pins=0, table_pages=0, objects=0))
	control = {"receipt_sha256": "b" * 64, "candidate_id": _CANDIDATE,
		"candidate_sha256": _CANDIDATE_SHA, "boot_id": _BOOT, "workload": "RM001",
		"session_id": 18, "team_id": _TEAM, "process_id": 402,
		"started_ns": events[-1]["time_ns"] + 100, "draw_completed": True,
		"presented": True, "expected_pixels": True, "exit_code": 0,
		"close_status": 0, "session_reclaimed": True}
	value = {"schema_version": 2, "coverage": "rm006_session_lifecycle",
		"candidate_id": _CANDIDATE, "candidate_sha256": _CANDIDATE_SHA,
		"run_id": _RUN, "boot_id": _BOOT, "session_id": _SESSION,
		"team_id": _TEAM, "workload": "RM006", "required_frames": [0, 30],
		"recovery_required": recovery, "post_reclaim_control": control,
		"events": events}
	external_artifacts(value)
	return value


class LifecycleReceiptTest(unittest.TestCase):
	def test_accepts_complete_receipt_with_hash_bound_kernel_log(self):
		self.assertTrue(check(receipt()))

	def test_parser_accepts_exact_owner_reclaim_line_and_tolerates_collector_prefix(self):
		line = _kernel_line()
		parsed = parse_kernel_reclaim_line(line)
		self.assertEqual(parse_kernel_reclaim_line("kernel: " + line), parsed)
		self.assertEqual(parsed["session"], _SESSION)
		self.assertEqual(parsed["team"], _TEAM)
		self.assertEqual(parsed["queue"], _QUEUE)
		self.assertEqual(parsed["sequence"], _LAST_SEQUENCE)
		self.assertEqual(parsed["tickets"], 0)
		self.assertEqual(parse_kernel_reclaim_line(line + " time_us=55")["time_us"], 55)

	def test_rejects_raw_log_or_manifest_hash_mismatch(self):
		value = receipt()
		log, manifest = external_artifacts(value)
		with self.assertRaisesRegex(ReceiptError, "raw kernel log SHA-256 mismatch"):
			check(value, log + b"tampered\n", manifest)
		with self.assertRaisesRegex(ReceiptError, "capture manifest SHA-256 mismatch"):
			check(value, log, manifest + b" ")

	def test_rejects_wrong_kernel_identity_and_queue_sequence(self):
		value = receipt()
		line = _kernel_line(session=18)
		log, manifest = external_artifacts(value, line)
		with self.assertRaisesRegex(ReceiptError, "session/team identity mismatch"):
			check(value, log, manifest)
		value = receipt()
		line = _kernel_line(sequence=199)
		log, manifest = external_artifacts(value, line)
		with self.assertRaisesRegex(ReceiptError, "last-admitted queue/sequence mismatch"):
			check(value, log, manifest)

	def test_rejects_nonzero_kernel_teardown_counter(self):
		value = receipt()
		line = _kernel_line(outstanding_tickets=1)
		log, manifest = external_artifacts(value, line)
		with self.assertRaisesRegex(ReceiptError, "kernel reclaim tickets disagrees"):
			check(value, log, manifest)

	def test_rejects_device_used_record_disagreement(self):
		value = receipt()
		value["events"][-1]["device_used"] = 0
		with self.assertRaisesRegex(ReceiptError, "device_used disagrees"):
			check(value)

	def test_rejects_malformed_line_even_when_hash_bound(self):
		value = receipt()
		line = _kernel_line().replace("objects=0", "objects=0 trailing")
		log, manifest = external_artifacts(value, line)
		with self.assertRaisesRegex(ReceiptError, "invalid format"):
			check(value, log, manifest)

	def test_rejects_out_of_range_numeric_and_cli_reports_invalid_receipt(self):
		value = receipt()
		line = _kernel_line(session=99999999999999999999)
		with self.assertRaisesRegex(ReceiptError, "exceeds owner integer bounds"):
			parse_kernel_reclaim_line(line)
		log, manifest = external_artifacts(value, line)
		with tempfile.TemporaryDirectory() as directory:
			root = Path(directory)
			(root / "receipt.json").write_text(json.dumps(value), encoding="utf-8")
			(root / "kernel.log").write_bytes(log)
			(root / "manifest.json").write_bytes(manifest)
			tool = Path(__file__).with_name("validate_n100_lifecycle_receipt.py")
			result = subprocess.run([sys.executable, str(tool),
				str(root / "receipt.json"), "--kernel-log", str(root / "kernel.log"),
				"--capture-manifest", str(root / "manifest.json")],
				capture_output=True, text=True, check=False)
			self.assertEqual(result.returncode, 1)
			self.assertIn("exceeds owner integer bounds", result.stderr)

	def test_bounded_reader_rejects_oversized_capture_input(self):
		with tempfile.TemporaryDirectory() as directory:
			path = Path(directory) / "oversized.log"
			path.write_bytes(b"12345")
			with self.assertRaisesRegex(ReceiptError, "exceeds 4-byte limit"):
				_read_limited(path, 4, "kernel log")

	def test_receipt_and_capture_manifest_apply_the_same_json_nesting_limit(self):
		def nested_object(array_count):
			return b'{"data":' + b"[" * array_count + b"0" + b"]" * array_count + b"}"

		for name, load in (
			("lifecycle receipt", _load_receipt_bytes),
			("capture manifest", lambda data: _load_json_bytes(data, "capture manifest")),
		):
			with self.subTest(document=name):
				self.assertIn("data", load(nested_object(510)))
				with self.assertRaisesRegex(ReceiptError, f"{name} nesting exceeds"):
					load(nested_object(511))

	def test_cli_rejects_deeply_nested_receipt_without_traceback(self):
		value = receipt()
		log, manifest = external_artifacts(value)
		with tempfile.TemporaryDirectory() as directory:
			root = Path(directory)
			(root / "receipt.json").write_bytes(b"[" * 10000 + b"0" + b"]" * 10000)
			(root / "kernel.log").write_bytes(log)
			(root / "manifest.json").write_bytes(manifest)
			tool = Path(__file__).with_name("validate_n100_lifecycle_receipt.py")
			result = subprocess.run([sys.executable, str(tool),
				str(root / "receipt.json"), "--kernel-log", str(root / "kernel.log"),
				"--capture-manifest", str(root / "manifest.json")],
				capture_output=True, text=True, check=False)
			self.assertEqual(result.returncode, 1)
			self.assertIn("nesting exceeds JSON parser limit", result.stderr)

	def test_rejects_capture_manifest_identity_mismatch(self):
		value = receipt()
		log, _ = external_artifacts(value)
		_, manifest = external_artifacts(value, manifest_updates={"boot_id": "other"})
		with self.assertRaisesRegex(ReceiptError, "manifest boot_id"):
			check(value, log, manifest)

	def test_accepts_reset_only_with_context_and_tlb_generation_proof(self):
		self.assertTrue(check(receipt(recovery=True)))

	def test_rejects_missing_event_or_schema_field(self):
		missing_event = receipt()
		missing_event["events"] = [e for e in missing_event["events"]
			if e["type"] != "root_release"]
		with self.assertRaisesRegex(ReceiptError, "exactly two root_release"):
			check(missing_event)
		missing_field = receipt()
		del missing_field["events"][2]["root_lease_id"]
		with self.assertRaisesRegex(ReceiptError, "fields do not match schema"):
			check(missing_field)

	def test_rejects_wrong_identity_and_completion_cookie(self):
		wrong_boot = receipt()
		wrong_boot["events"][4]["boot_id"] = "other-boot"
		with self.assertRaisesRegex(ReceiptError, "boot identity mismatch"):
			check(wrong_boot)
		wrong_cookie = receipt()
		wrong_cookie["events"][4]["cookie"] = 888
		with self.assertRaisesRegex(ReceiptError, "cookie mismatch"):
			check(wrong_cookie)
		boolean_identity = receipt()
		boolean_identity["events"][2]["session_id"] = True
		with self.assertRaisesRegex(ReceiptError, "session identity mismatch"):
			check(boolean_identity)
		boolean_top_identity = receipt()
		boolean_top_identity["team_id"] = True
		with self.assertRaisesRegex(ReceiptError, "team_id must be a positive integer"):
			check(boolean_top_identity)
		boolean_transaction_id = receipt()
		boolean_transaction_id["events"][2]["transaction_id"] = True
		with self.assertRaisesRegex(ReceiptError, "transaction_id must be an integer"):
			check(boolean_transaction_id)
		sequence_reversed = receipt()
		sequence_reversed["events"][2]["queue_sequence"] = 300
		with self.assertRaisesRegex(ReceiptError, "frame 0 queue sequence must precede"):
			check(sequence_reversed)

	def test_rejects_out_of_order_and_intervening_render(self):
		out_of_order = receipt()
		out_of_order["events"][3], out_of_order["events"][4] = (
			out_of_order["events"][4], out_of_order["events"][3])
		with self.assertRaisesRegex(ReceiptError, "strictly increasing"):
			check(out_of_order)
		intervening = receipt()
		new_render = copy.deepcopy(intervening["events"][2])
		new_render["seq"] = 4
		new_render["time_ns"] = 350
		new_render["transaction_id"] = 99
		intervening["events"].insert(3, new_render)
		for index, item in enumerate(intervening["events"], 1):
			item["seq"] = index
			item["time_ns"] = index * 100
		with self.assertRaisesRegex(ReceiptError, "exactly two transaction_submit"):
			check(intervening)
		reversed_frames = receipt()
		events = reversed_frames["events"]
		events[2:13] = events[8:13] + events[2:8]
		for index, item in enumerate(events, 1):
			item["seq"] = index
			item["time_ns"] = index * 100
		with self.assertRaisesRegex(ReceiptError, "frame 0 must be submitted"):
			check(reversed_frames)

	def test_rejects_unproven_reset_and_nonzero_reclaim(self):
		bad_reset = receipt(recovery=True)
		bad_reset["events"][15]["tlb_invalidated"] = False
		with self.assertRaisesRegex(ReceiptError, "confirm context stop and TLB"):
			check(bad_reset)
		bad_order = receipt(recovery=True)
		bad_order["events"][15]["context_generation_after"] = 4
		with self.assertRaisesRegex(ReceiptError, "generations must advance"):
			check(bad_order)
		leaked = receipt()
		leaked["events"][-1]["vm_pins"] = 1
		with self.assertRaisesRegex(ReceiptError, "nonzero vm_pins"):
			check(leaked)

	def test_rejects_malformed_event_type_without_uncaught_exception(self):
		malformed = receipt()
		malformed["events"][0]["type"] = {"nested": "object"}
		with self.assertRaisesRegex(ReceiptError, "unsupported event type"):
			check(malformed)

	def test_requires_linked_same_boot_rm001_control_after_reclamation(self):
		wrong_boot = receipt()
		wrong_boot["post_reclaim_control"]["boot_id"] = "other-boot"
		with self.assertRaisesRegex(ReceiptError, "post-close control boot identity"):
			check(wrong_boot)
		before_reclaim = receipt()
		before_reclaim["post_reclaim_control"]["started_ns"] = 1500
		with self.assertRaisesRegex(ReceiptError, "start after RM006 session reclamation"):
			check(before_reclaim)


if __name__ == "__main__":
	unittest.main()
