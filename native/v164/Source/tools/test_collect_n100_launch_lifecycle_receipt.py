#!/usr/bin/env python3
"""Mocked regressions for bounded per-launch lifecycle collection."""

import sys
import re
from pathlib import Path
import tempfile
import unittest

HERE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(HERE / "src/tests/add-ons/kernel/drivers/graphics"))
sys.path.insert(0, str(Path(__file__).resolve().parent))
from collect_n100_launch_lifecycle_receipt import (
	CollectionError, collect)
import collect_n100_launch_lifecycle_receipt as collector_module
from validate_n100_launch_lifecycle_receipt import validate_launch_receipt


class LifecycleCollectorTests(unittest.TestCase):
	def setUp(self):
		self.temp = tempfile.TemporaryDirectory()
		self.addCleanup(self.temp.cleanup)
		self.root = Path(self.temp.name)
		self.results = self.root / "results"
		self.results.mkdir()
		self.label = "RM006-frame0"
		self.team = 515
		self.session = 800
		self.queue = 4
		self.transaction = 92
		self.lease = 303
		self.ticket = 707
		self.cookie = 0x3456789a
		(self.results / f"{self.label}.team").write_text(f"{self.team}\n")
		(self.results / f"{self.label}.launch").write_text(
			f"{self.label}-20261212T123456Z-{self.team}\n")
		(self.results / f"{self.label}.status").write_text("0\n")
		(self.results / f"{self.label}.argv").write_text(
			"./renkumark\n--test\nRM006\n--capture-frame\n0\n--output\n"
			f"/boot/home/v91-results/{self.label}\n")
		self.log_path = self.root / "syslog"
		self.log_path.write_text(self._valid_log())

	def event(self, kind, time_us, fields):
		return ("KERN: intel_memory_owner: lifecycle event=" + kind
			+ f" time_us={time_us} session={self.session} team={self.team}"
			+ (f" {fields}" if fields else ""))

	def reclaim(self):
		return ("KERN: intel_memory_owner: buffer session reclaimed "
			f"id={self.session} team={self.team} device_used=1 "
			f"last_admitted_queue={self.queue} "
			f"last_admitted_sequence={self.transaction} queue_handles=0 "
			"queue_instances=0 outstanding_tickets=0 root_leases=0 bindings=0 "
			"vm_pins=0 table_pages=0 objects=0 time_us=90")

	def _valid_log(self):
		return "\n".join([
			f"user.notice: renkumark workload start token={self.label}-20261212T123456Z-{self.team}",
			self.event("session_open", 10, ""),
			self.event("queue_create", 20, f"queue={self.queue}"),
			self.event("transaction_submit", 30,
				f"queue={self.queue} transaction={self.transaction} "
				f"root_lease={self.lease} sequence={self.transaction} ticket={self.ticket}"),
			self.event("gpu_complete", 40,
				f"queue={self.queue} transaction={self.transaction} "
				f"root_lease={self.lease} cookie={self.cookie} "
			f"cookie_complement={(~self.cookie & 0xffffffff)} "
			f"cookie_sequence={self.transaction} cookie_match=1 idle_clear=1 "
			"tlb_invalidated=1"),
			self.event("root_release", 50,
				f"queue={self.queue} transaction={self.transaction} root_lease={self.lease}"),
			self.event("transaction_retire", 60,
				f"queue={self.queue} transaction={self.transaction} "
				f"cookie={self.cookie} ticket={self.ticket}"),
			self.event("ticket_release", 70,
				f"queue={self.queue} transaction={self.transaction} ticket={self.ticket}"),
			("KERN: intel_memory_owner: device-used buffer session close requested "
				f"id={self.session} team={self.team} status=0 time_us=80"),
			self.reclaim(),
		]) + "\n"

	def collect(self):
		return collect(self.results, self.label, [self.log_path], "V95", "a" * 64,
			"run-01", "boot-01", "b" * 64)

	def test_collects_ordered_kernel_events_and_separate_process_exit(self):
		collected = self.collect()
		receipt = collected["receipt"]
		self.assertEqual(receipt["schema_version"], 2)
		self.assertEqual(receipt["session_id"], self.session)
		self.assertEqual([event["type"] for event in receipt["events"]], [
			"session_open", "queue_create", "transaction_submit", "gpu_complete",
			"root_release", "transaction_retire", "ticket_release",
			"session_close", "session_reclaim"])
		self.assertEqual(receipt["process_exit_evidence"]["process_id"], self.team)
		self.assertEqual(receipt["workload_source"], "captured_exec_argv")
		submit = next(event for event in receipt["events"]
			if event["type"] == "transaction_submit")
		self.assertNotIn("workload", submit)
		self.assertNotIn("frame", submit)
		self.assertTrue(validate_launch_receipt(receipt, collected["kernel_log"],
			collected["capture_manifest"]))

	def test_equal_microsecond_timestamps_keep_log_order_as_causality(self):
		self.log_path.write_text(re.sub(r"time_us=\d+", "time_us=10",
			self._valid_log()))
		collected = self.collect()
		events = collected["receipt"]["events"]
		self.assertEqual(len({event["time_ns"] for event in events}), 1)
		self.assertEqual([event["seq"] for event in events],
			list(range(1, len(events) + 1)))
		self.assertTrue(validate_launch_receipt(collected["receipt"],
			collected["kernel_log"], collected["capture_manifest"]))

	def test_rejects_decreasing_microsecond_timestamps(self):
		log = self._valid_log().replace(
			"event=root_release time_us=50", "event=root_release time_us=39")
		self.log_path.write_text(log)
		with self.assertRaisesRegex(CollectionError, "times are out of order"):
			self.collect()

	def test_rejects_old_v94_logs_without_structured_transaction_metadata(self):
		self.log_path.write_text(
			f"renkumark workload start token={self.label}-20261212T123456Z-{self.team}\n"
			"private RCS client submit begin queue=4 sequence=92\n"
			+ self.reclaim() + "\n")
		with self.assertRaisesRegex(CollectionError, "session open"):
			self.collect()

	def test_reused_team_stale_session_before_matching_marker_is_ignored(self):
		stale = self.event("session_open", 5, "").replace(
			f"session={self.session}", f"session={self.session - 1}")
		self.log_path.write_text(stale + "\n" + self._valid_log())
		collected = self.collect()
		self.assertEqual(collected["receipt"]["session_id"], self.session)

	def test_rejects_matching_marker_after_session_open(self):
		lines = self._valid_log().splitlines()
		marker = lines.pop(0)
		lines.append(marker)
		self.log_path.write_text("\n".join(lines) + "\n")
		with self.assertRaisesRegex(CollectionError,
				"session open after launch marker"):
			self.collect()

	def test_rejects_missing_ticket_release_and_cookie_corruption(self):
		self.log_path.write_text("\n".join(
			line for line in self._valid_log().splitlines()
			if "event=ticket_release" not in line) + "\n")
		with self.assertRaisesRegex(CollectionError, "completion/release/retirement events"):
			self.collect()
		self.log_path.write_text(self._valid_log().replace(
			f"cookie_complement={(~self.cookie & 0xffffffff)}",
			"cookie_complement=1"))
		with self.assertRaisesRegex(CollectionError, "cookie triple"):
			self.collect()

	def test_rejects_wrong_argv_and_nonzero_status(self):
		(self.results / f"{self.label}.argv").write_text("./renkumark\n--test\nRM002\n")
		with self.assertRaisesRegex(CollectionError, "captured argv"):
			self.collect()
		(self.results / f"{self.label}.argv").write_text(
			"./renkumark\n--test\nRM006\n--capture-frame\n0\n--output\n"
			f"/boot/home/v91-results/{self.label}\n")
		(self.results / f"{self.label}.status").write_text("1\n")
		with self.assertRaisesRegex(CollectionError, "nonzero process exit"):
			self.collect()

	def test_rejects_log_over_configured_bound(self):
		self.log_path.write_text(self._valid_log())
		previous_limit = collector_module.MAX_LOG_BYTES
		collector_module.MAX_LOG_BYTES = 100
		try:
			with self.assertRaisesRegex(CollectionError, "exceeds 100 byte limit"):
				self.collect()
		finally:
			collector_module.MAX_LOG_BYTES = previous_limit

	def test_reclaim_line_hash_and_resource_counts_are_bound(self):
		self.log_path.write_text(self._valid_log().replace("vm_pins=0", "vm_pins=1"))
		with self.assertRaisesRegex(CollectionError, "retained resource count"):
			self.collect()

	def test_defers_recovery_receipt_when_reset_lacks_detailed_proof(self):
		self.log_path.write_text(self._valid_log().replace(
			self.event("root_release", 50,
				f"queue={self.queue} transaction={self.transaction} root_lease={self.lease}") + "\n",
			self.event("root_release", 50,
				f"queue={self.queue} transaction={self.transaction} root_lease={self.lease}")
			+ "\nintel_memory_owner: private RCS reset and TLB invalidation confirmed\n"))
		with self.assertRaisesRegex(CollectionError, "reset proof telemetry is unavailable"):
			self.collect()


if __name__ == "__main__":
	unittest.main()
