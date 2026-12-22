"""Focused tests for V97 two-session opens and delayed reaper collection."""
import json
from pathlib import Path
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent / "src/tests/add-ons/kernel/drivers/graphics"))
from collect_n100_renkumark_suite_lifecycle import collect_suite, CollectionError
from validate_n100_launch_lifecycle_receipt import validate_launch_receipt

LABELS = (("RM006-frame0", 0), ("RM006-frame30", 30), ("RM006-restart", 30))
NEXT = {"RM006-frame0": "RM006-frame30", "RM006-frame30": "RM006-restart",
	"RM006-restart": "RM001-after-light"}


class DualSessionTests(unittest.TestCase):
	def setUp(self):
		tmp = tempfile.TemporaryDirectory(prefix="v97-dual-session-")
		self.addCleanup(tmp.cleanup)
		self.results = Path(tmp.name) / "results"
		self.results.mkdir()
		self.logs = {}
		self.ids = {}
		for i, (label, frame) in enumerate(LABELS):
			team, probe, active = 515 + i, 799 + i, 800 + i
			queue, txn, lease, ticket = 4 + i, 92 + i, 303 + i, 707 + i
			cookie = 0x3456789A + i
			launch = f"{label}-20261212T123456Z-{team}"
			(self.results / f"{label}.team").write_text(f"{team}\n")
			(self.results / f"{label}.launch").write_text(launch + "\n")
			(self.results / f"{label}.status").write_text("0\n")
			argv = ["./renkumark", "--test", "RM006", "--capture-frame", str(frame),
				"--output", f"/boot/home/v91-results/{label}"]
			(self.results / f"{label}.argv").write_text("\n".join(argv) + "\n")
			lines = [f"USER 'user': renkumark workload start token={launch}",
				f"KERN: intel_memory_owner: lifecycle event=session_open time_us=10 session={probe} team={team}",
				f"KERN: intel_memory_owner: lifecycle event=session_open time_us=11 session={active} team={team}",
				f"KERN: intel_memory_owner: lifecycle event=queue_create time_us=20 session={active} team={team} queue={queue}",
				f"KERN: intel_memory_owner: lifecycle event=transaction_submit time_us=30 session={active} team={team} queue={queue} transaction={txn} root_lease={lease} sequence=77 ticket={ticket}",
				f"KERN: intel_memory_owner: lifecycle event=gpu_complete time_us=40 session={active} team={team} queue={queue} transaction={txn} root_lease={lease} cookie={cookie} cookie_complement={(~cookie & 0xffffffff)} cookie_sequence=77 cookie_match=1 idle_clear=1 tlb_invalidated=1",
				f"KERN: intel_memory_owner: lifecycle event=root_release time_us=50 session={active} team={team} queue={queue} transaction={txn} root_lease={lease}",
				f"KERN: intel_memory_owner: lifecycle event=transaction_retire time_us=60 session={active} team={team} queue={queue} transaction={txn} cookie={cookie} ticket={ticket}",
				f"KERN: intel_memory_owner: lifecycle event=ticket_release time_us=70 session={active} team={team} queue={queue} transaction={txn} ticket={ticket}",
				f"KERN: intel_memory_owner: device-used buffer session close requested id={active} team={team} status=0 time_us=80",
				f"KERN: intel_memory_owner: buffer session reclaimed id={probe} team={team} device_used=0 last_admitted_queue=0 last_admitted_sequence=0 queue_handles=0 queue_instances=0 outstanding_tickets=0 root_leases=0 bindings=0 vm_pins=0 table_pages=0 objects=0 time_us=81"]
			self.logs[label] = "\n".join(lines) + "\n"
			self.ids[label] = (team, active, queue, txn)
		final_team = 900
		final_launch = f"RM001-after-light-20261212T123456Z-{final_team}"
		(self.results / "RM001-after-light.team").write_text(f"{final_team}\n")
		(self.results / "RM001-after-light.launch").write_text(final_launch + "\n")
		self.logs["RM001-after-light"] = f"USER 'user': renkumark workload start token={final_launch}\n"
		for label, _ in LABELS:
			team, active, queue, txn = self.ids[label]
			late = (f"KERN: intel_memory_owner: buffer session reclaimed id={active} team={team} "
				f"device_used=1 last_admitted_queue={queue} last_admitted_sequence={txn} "
				"queue_handles=0 queue_instances=0 outstanding_tickets=0 root_leases=0 bindings=0 "
			f"vm_pins=0 table_pages=0 objects=0 time_us=90\n")
			successor = NEXT[label]
			self.logs[successor] += late
		for label, content in self.logs.items():
			# Rotated snapshots overlap; duplicate records across files are expected.
			for suffix in ("syslog.1", "syslog"):
				(self.results / f"{label}.{suffix}").write_text(content)

	def collect(self):
		return collect_suite(self.results, "V97", "a" * 64, "b" * 64, "run-v97", "boot-v97")

	def test_accepts_dual_opens_delayed_reclaim_and_overlapping_logs(self):
		index_path = self.collect()
		index = json.loads(index_path.read_text())
		for row in index["records"]:
			p = self.results / row["receipt"]
			receipt = json.loads(p.read_text())
			kernel = (self.results / row["kernel_log"]).read_bytes()
			manifest = (self.results / row["capture_manifest"]).read_bytes()
			self.assertTrue(validate_launch_receipt(receipt, kernel, manifest))
			capture = json.loads(manifest)
			self.assertNotEqual(capture["probe_session_id"], receipt["session_id"])
			self.assertGreater(capture["deduplicated_lifecycle_lines"], 0)

	def test_rejects_second_active_session(self):
		row = ("KERN: intel_memory_owner: lifecycle event=queue_create time_us=12 "
			"session=799 team=515 queue=9\n"
			"KERN: intel_memory_owner: lifecycle event=transaction_submit time_us=13 "
			"session=799 team=515 queue=9 transaction=99 root_lease=909 sequence=78 ticket=909\n")
		for suffix in ("syslog", "syslog.1"):
			p = self.results / f"RM006-frame0.{suffix}"
			p.write_text(p.read_text() + row)
		with self.assertRaisesRegex(CollectionError, "ambiguous active sessions"):
			self.collect()

	def test_rejects_unknown_extra_session(self):
		row = "KERN: intel_memory_owner: lifecycle event=session_open time_us=12 session=777 team=515\n"
		for suffix in ("syslog", "syslog.1"):
			p = self.results / f"RM006-frame0.{suffix}"
			p.write_text(p.read_text() + row)
		with self.assertRaisesRegex(CollectionError, "optionally with one unused probe"):
			self.collect()

	def test_rejects_repeated_marker_within_one_source(self):
		p = self.results / "RM006-frame0.syslog.1"
		launch = (self.results / "RM006-frame0.launch").read_text().strip()
		with p.open("a") as f:
			f.write(f"USER 'user': renkumark workload start token={launch}\n")
		with self.assertRaisesRegex(CollectionError, "exactly one matching launch marker"):
			self.collect()

	def test_rejects_missing_successor_reclaim(self):
		for suffix in ("syslog", "syslog.1"):
			p = self.results / f"RM006-frame30.{suffix}"
			p.write_text("\n".join(line for line in p.read_text().splitlines()
				if "reclaimed id=800 team=515 " not in line) + "\n")
		with self.assertRaisesRegex(CollectionError, "same-team session reclaim"):
			self.collect()


if __name__ == "__main__":
	unittest.main(verbosity=2)
