#!/usr/bin/env python3
"""Synthetic tests for final sustained-launch session close/reclaim audit."""

import hashlib
import sys
from pathlib import Path
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from verify_n100_final_session import audit


def digest(data):
	return hashlib.sha256(data).hexdigest()


class FinalSessionTests(unittest.TestCase):
	def setUp(self):
		self.temp = tempfile.TemporaryDirectory(prefix="final-session-")
		self.addCleanup(self.temp.cleanup)
		self.root = Path(self.temp.name)
		self.team = 901
		self.session = 7001
		self.label = "RM001-sustained"
		self.token = f"{self.label}-20261212T123456Z-{self.team}"
		(self.root / "probe.log").write_text(
			f"BEGIN {self.label} Thu Jan  1 00:00:00 UTC 1970\n"
			f"END {self.label} 0 Thu Jan  1 00:10:00 UTC 1970\n"
			"RUN_MODE qualification+sustained\nWORKLOAD_FAILURES 0\n")
		(self.root / f"{self.label}.team").write_text(f"{self.team}\n")
		(self.root / f"{self.label}.launch").write_text(self.token + "\n")
		self.close = ("KERN: intel_memory_owner: device-used buffer session close "
			f"requested id={self.session} team={self.team} status=0 time_us=10")
		self.before_token = "after-final-close-20261212T123456Z-1"
		self.reclaim = ("KERN: intel_memory_owner: buffer session reclaimed "
			f"id={self.session} team={self.team} device_used=1 "
			"last_admitted_queue=14 last_admitted_sequence=29 "
			"queue_handles=0 queue_instances=0 outstanding_tickets=0 "
			"root_leases=0 bindings=0 vm_pins=0 table_pages=0 objects=0 time_us=20")
		self._capture("after-final-close", [
			f"KERN: renkumark workload start token={self.token}",
			self.close, self.reclaim])
		self._capture("after-quiescence", [
			f"KERN: renkumark workload start token={self.token}",
			self.close, self.reclaim,
			f"KERN: renkumark session capture token={self.before_token}"])

	def _capture(self, phase, lines):
		folder = self.root / "session-lifecycle" / phase
		folder.mkdir(parents=True, exist_ok=True)
		token = self.before_token if phase == "after-final-close" else \
			f"{phase}-20261212T124000Z-2"
		log = ("\n".join(lines + [f"KERN: renkumark session capture token={token}", ""])).encode()
		(folder / "syslog").write_bytes(log)
		(folder / "capture.token").write_text(token + "\n")
		rows = [f"{digest(log)}  syslog", f"{digest((token + chr(10)).encode())}  capture.token"]
		(folder / "archive.sha256").write_text("\n".join(rows) + "\n")

	def _rotated_capture(self, phase, old_lines, new_lines):
		folder = self.root / "session-lifecycle" / phase
		folder.mkdir(parents=True, exist_ok=True)
		token = self.before_token if phase == "after-final-close" else \
			f"{phase}-20261212T124000Z-2"
		old = ("\n".join(old_lines) + "\n").encode()
		new = ("\n".join(new_lines + [
			f"KERN: renkumark session capture token={token}", ""]) + "\n").encode()
		(folder / "syslog.1").write_bytes(old)
		(folder / "syslog").write_bytes(new)
		(folder / "capture.token").write_text(token + "\n")
		entries = []
		for name in ("syslog.1", "syslog", "capture.token"):
			data = (folder / name).read_bytes()
			entries.append(f"{digest(data)}  {name}")
		(folder / "archive.sha256").write_text("\n".join(entries) + "\n")

	def _add_sustained_start(self, queue_session=None, team=None, duplicate_queue=False):
		team = self.team if team is None else team
		queue_session = self.session if queue_session is None else queue_session
		start_lines = [
			f"KERN: renkumark workload start token={self.token}",
			f"KERN: intel_memory_owner: lifecycle event=session_open time_us=1 session=6999 team={team}",
			f"KERN: intel_memory_owner: lifecycle event=session_open time_us=2 session={queue_session} team={team}",
			f"KERN: intel_memory_owner: lifecycle event=queue_create time_us=3 session={queue_session} team={team} queue=17",
		]
		if duplicate_queue:
			start_lines.append(
				f"KERN: intel_memory_owner: lifecycle event=queue_create time_us=4 session={queue_session} team={team} queue=18")
		self._rotated_capture("sustained-start", start_lines, [])

	def _add_final_transaction_receipt(self, queue=17, transaction=8001,
			session=None, team=None, retire_ticket=9001,
			completion_cookie=12, completion_complement=4294967283,
			wrong_order=False, reclaim_queue=None, reclaim_transaction=None):
		session = self.session if session is None else session
		team = self.team if team is None else team
		self.reclaim = self.reclaim.replace("last_admitted_queue=14",
			f"last_admitted_queue={queue}").replace("last_admitted_sequence=29",
			f"last_admitted_sequence={transaction}")
		if reclaim_queue is not None:
			self.reclaim = self.reclaim.replace(f"last_admitted_queue={queue}",
				f"last_admitted_queue={reclaim_queue}")
		if reclaim_transaction is not None:
			self.reclaim = self.reclaim.replace(f"last_admitted_sequence={transaction}",
				f"last_admitted_sequence={reclaim_transaction}")
		common = f"session={session} team={team} queue={queue} transaction={transaction}"
		submit = f"KERN: intel_memory_owner: lifecycle event=transaction_submit time_us=10 {common} root_lease=9001 sequence=42 ticket=9001"
		complete = f"KERN: intel_memory_owner: lifecycle event=gpu_complete time_us=11 {common} root_lease=9001 cookie={completion_cookie} cookie_complement={completion_complement} cookie_sequence=42 cookie_match=1 idle_clear=1 tlb_invalidated=1"
		root_release = f"KERN: intel_memory_owner: lifecycle event=root_release time_us=12 {common} root_lease=9001"
		retire = f"KERN: intel_memory_owner: lifecycle event=transaction_retire time_us=13 {common} cookie={completion_cookie} ticket={retire_ticket}"
		self._rotated_capture("after-final-close", [
			submit, complete, retire if wrong_order else root_release,
		], [
			root_release if wrong_order else retire,
			f"KERN: intel_memory_owner: lifecycle event=ticket_release time_us=14 {common} ticket=9001",
			self.close,
			self.reclaim,
		])
		self._capture("after-quiescence", [
			self.close, self.reclaim,
			f"KERN: renkumark session capture token={self.before_token}"])

	def test_accepts_successful_sustained_launch_and_reclaimed_session(self):
		result = audit(self.root)
		self.assertEqual(result["workload"], "RM001-sustained")
		self.assertEqual(result["team"], self.team)
		self.assertEqual(result["sessions"][0]["id"], self.session)

	def test_rejects_nonzero_sustained_exit(self):
		probe = self.root / "probe.log"
		probe.write_text(probe.read_text().replace("END RM001-sustained 0 ",
			"END RM001-sustained 124 "))
		with self.assertRaisesRegex(ValueError, "sustained run"):
			audit(self.root)

	def test_rejects_missing_sustained_mode_marker(self):
		probe = self.root / "probe.log"
		probe.write_text(probe.read_text().replace(
			"RUN_MODE qualification+sustained\n", ""))
		with self.assertRaisesRegex(ValueError, "did not enter the sustained"):
			audit(self.root)

	def test_ignores_stale_session_before_sustained_marker(self):
		self._capture("sustained-start", [
			f"KERN: intel_memory_owner: lifecycle event=session_open time_us=2 session={self.session} team={self.team}",
			f"KERN: intel_memory_owner: lifecycle event=queue_create time_us=3 session={self.session} team={self.team} queue=17",
			f"KERN: renkumark workload start token={self.token}"])
		self._add_final_transaction_receipt()
		with self.assertRaises(ValueError):
			audit(self.root)

	def test_accepts_rotated_start_and_final_transaction_receipts(self):
		self._add_sustained_start()
		self._add_final_transaction_receipt()
		result = audit(self.root)
		self.assertEqual(result["sustained_start"]["session"], self.session)
		self.assertEqual(result["sustained_start"]["queue"], 17)
		self.assertEqual(result["sustained_start"]["transaction_retirements"][0]["transaction"], 8001)

	def test_rejects_start_capture_without_matching_queue(self):
		self._rotated_capture("sustained-start", [
			f"KERN: renkumark workload start token={self.token}",
			f"KERN: intel_memory_owner: lifecycle event=session_open time_us=1 session={self.session} team={self.team}",
			"KERN: intel_memory_owner: lifecycle event=queue_create time_us=2 session=7002 team=901 queue=17",
		], [])
		self._add_final_transaction_receipt()
		with self.assertRaisesRegex(ValueError, "exactly one queue"):
			audit(self.root)

	def test_rejects_retirement_for_different_queue_or_ticket(self):
		self._add_sustained_start()
		self._add_final_transaction_receipt(retire_ticket=9002)
		with self.assertRaisesRegex(ValueError, "ordered submit/complete"):
			audit(self.root)

	def test_requires_final_close_of_queue_selected_session(self):
		self._add_sustained_start(queue_session=7002)
		self._add_final_transaction_receipt(session=7002)
		with self.assertRaisesRegex(ValueError, "final close does not identify"):
			audit(self.root)

	def test_rejects_duplicate_active_queue(self):
		self._add_sustained_start(duplicate_queue=True)
		self._add_final_transaction_receipt()
		with self.assertRaisesRegex(ValueError, "exactly one queue"):
			audit(self.root)

	def test_rejects_invalid_completion_cookie_complement(self):
		self._add_sustained_start()
		self._add_final_transaction_receipt(completion_complement=0)
		with self.assertRaisesRegex(ValueError, "valid cookie"):
			audit(self.root)

	def test_rejects_out_of_order_transaction_lifecycle(self):
		self._add_sustained_start()
		self._add_final_transaction_receipt(wrong_order=True)
		with self.assertRaisesRegex(ValueError, "ordered submit/complete"):
			audit(self.root)

	def test_rejects_reclaim_for_different_queue_or_transaction(self):
		self._add_sustained_start()
		self._add_final_transaction_receipt(reclaim_queue=18)
		with self.assertRaisesRegex(ValueError, "last_admitted_queue"):
			audit(self.root)

	def test_rejects_reclaim_for_unretired_transaction(self):
		self._add_sustained_start()
		self._add_final_transaction_receipt(reclaim_transaction=8002)
		with self.assertRaisesRegex(ValueError, "last_admitted_sequence"):
			audit(self.root)


if __name__ == "__main__":
	unittest.main()
