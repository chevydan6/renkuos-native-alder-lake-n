#!/usr/bin/env python3
"""Synthetic handoff tests from guest per-launch files to aggregate index."""

import json
import sys
from pathlib import Path
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent / "src/tests/add-ons/kernel/drivers/graphics"))
from collect_n100_renkumark_suite_lifecycle import collect_suite, CollectionError
from validate_n100_launch_lifecycle_receipt import validate_launch_receipt


LABEL_FRAMES = (("RM006-frame0", 0), ("RM006-frame30", 30),
	("RM006-restart", 30))


class SuiteLifecycleHandoffTests(unittest.TestCase):
	def setUp(self):
		temp = tempfile.TemporaryDirectory(prefix="suite-lifecycle-collection-")
		self.addCleanup(temp.cleanup)
		self.results = Path(temp.name) / "guest-results"
		self.results.mkdir()
		for index, (label, frame) in enumerate(LABEL_FRAMES):
			team = 515 + index
			session = 800 + index
			queue, transaction, lease, ticket = 4, 92, 303, 707
			cookie = 0x3456789a
			base = ["./renkumark", "--test", "RM006", "--capture-frame",
				str(frame), "--output", f"/boot/home/v91-results/{label}"]
			(self.results / f"{label}.team").write_text(f"{team}\n")
			(self.results / f"{label}.launch").write_text(
				f"{label}-20261212T123456Z-{team}\n")
			(self.results / f"{label}.status").write_text("0\n")
			(self.results / f"{label}.argv").write_text("\n".join(base) + "\n")
			start = f"renkumark workload start token={label}-20261212T123456Z-{team}"
			events = [
				f"intel_memory_owner: lifecycle event=session_open time_us=10 session={session} team={team}",
				f"intel_memory_owner: lifecycle event=queue_create time_us=20 session={session} team={team} queue={queue}",
				f"intel_memory_owner: lifecycle event=transaction_submit time_us=30 session={session} team={team} queue={queue} transaction={transaction} root_lease={lease} sequence=77 ticket={ticket}",
				f"intel_memory_owner: lifecycle event=gpu_complete time_us=40 session={session} team={team} queue={queue} transaction={transaction} root_lease={lease} cookie={cookie} cookie_complement={(~cookie & 0xffffffff)} cookie_sequence=77 cookie_match=1 idle_clear=1 tlb_invalidated=1",
				f"intel_memory_owner: lifecycle event=root_release time_us=50 session={session} team={team} queue={queue} transaction={transaction} root_lease={lease}",
				f"intel_memory_owner: lifecycle event=transaction_retire time_us=60 session={session} team={team} queue={queue} transaction={transaction} cookie={cookie} ticket={ticket}",
				f"intel_memory_owner: lifecycle event=ticket_release time_us=70 session={session} team={team} queue={queue} transaction={transaction} ticket={ticket}",
			f"intel_memory_owner: device-used buffer session close requested id={session} team={team} status=0 time_us=80",
			f"intel_memory_owner: buffer session reclaimed id={session} team={team} device_used=1 last_admitted_queue={queue} last_admitted_sequence={transaction} queue_handles=0 queue_instances=0 outstanding_tickets=0 root_leases=0 bindings=0 vm_pins=0 table_pages=0 objects=0 time_us=90",
			]
			(self.results / f"{label}.syslog").write_text(
				"\n".join([start] + ["KERN: " + event for event in events]) + "\n")

	def test_collects_all_three_guest_launch_records_atomically(self):
		index_path = collect_suite(self.results, "V95", "a" * 64,
			"b" * 64, "run-1", "boot-1")
		index = json.loads(index_path.read_text())
		self.assertEqual([row["launch_label"] for row in index["records"]],
			[label for label, _ in LABEL_FRAMES])
		for row in index["records"]:
			receipt_path = self.results / row["receipt"]
			log_path = self.results / row["kernel_log"]
			manifest_path = self.results / row["capture_manifest"]
			receipt = json.loads(receipt_path.read_text())
			self.assertTrue(validate_launch_receipt(receipt,
				log_path.read_bytes(), manifest_path.read_bytes()))

	def test_bad_launch_leaves_no_partial_index_or_lifecycle_directory(self):
		(self.results / "RM006-frame30.argv").write_text("wrong\n")
		with self.assertRaises(CollectionError):
			collect_suite(self.results, "V95", "a" * 64, "b" * 64,
				"run-1", "boot-1")
		self.assertFalse((self.results / "lifecycle-index.json").exists())
		self.assertFalse((self.results / "lifecycle").exists())


if __name__ == "__main__":
	unittest.main()
