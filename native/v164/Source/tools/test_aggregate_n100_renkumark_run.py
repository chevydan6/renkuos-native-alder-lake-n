#!/usr/bin/env python3
"""Synthetic regressions for candidate/guest/launch/lifecycle aggregation."""

import copy
import hashlib
import json
from pathlib import Path
import re
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from aggregate_n100_renkumark_run import (
	AggregateError, EXPECTED_LAUNCHES, aggregate, _launch_set)


CANDIDATE_ID = "V-test"
CANDIDATE_SHA = "a" * 64
SOURCE = "a927c5768bf4c02774387bbc12425901b26f142e"
APP_SOURCE = "f76daa6e0c74"
BUILD = "build-test-1"
RUN = "run-test-1"
BOOT = "boot-test-1"


def sha(data):
	return hashlib.sha256(data).hexdigest()


def _event(kind, seq, session, team, **fields):
	return {"type": kind, "seq": seq, "time_ns": seq * 100,
		"boot_id": BOOT, "session_id": session, "team_id": team, **fields}


def _runtime_manifest():
	items = [
		("system/add-ons/kernel/bus_managers/intel_memory_owner", "owner-module"),
		("system/lib/libvulkan_intel.so", "anv-module"),
	]
	for index in range(245):
		items.append((f"system/runtime/file-{index:03d}", f"runtime-{index}"))
	return "".join(f"{sha(value.encode())}  {path}\n" for path, value in items).encode()


class AggregatorTests(unittest.TestCase):
	def setUp(self):
		self.temp = tempfile.TemporaryDirectory(prefix="renkumark-aggregate-")
		self.root = Path(self.temp.name)
		self.results = self.root / "guest-results"
		self.results.mkdir()
		self.manifest = _runtime_manifest()
		self.manifest_sha = sha(self.manifest)
		artifacts = [
			{"path": "system/add-ons/kernel/bus_managers/intel_memory_owner",
				"sha256": sha(b"owner-module"), "size": 12},
			{"path": "system/lib/libvulkan_intel.so",
				"sha256": sha(b"anv-module"), "size": 10},
		]
		self.candidate_identity = {
			"schema": "renkuos.candidate_runtime_identity.v1",
			"candidate_id": CANDIDATE_ID, "source_revision": SOURCE,
			"build_id": BUILD, "runtime_manifest_sha256": "b" * 64,
			"artifacts": artifacts,
			"package_readbacks": {
				"owner_module": {"checked": True, "matches": True},
				"anv_library": {"checked": True, "matches": True}},
		}
		self.candidate_verification = {
			"image_identity": {"sha256": CANDIDATE_SHA, "size": 123456,
				"identity_basis": "exact content digest and size"},
			"manifest": {"sha256": self.manifest_sha, "entries": 247,
				"embedded_manifest_matches": True},
		}
		self.run_identity = {"schema_version": 1, "candidate_id": CANDIDATE_ID,
			"candidate_sha256": CANDIDATE_SHA, "source_revision": SOURCE,
			"build_id": BUILD, "run_id": RUN, "boot_id": BOOT}
		(self.results / "runtime-manifest.sha256").write_text(
			f"{self.manifest_sha}  home/v91-runtime.sha256\n")
		self.launches = {}
		for index, (label, workload, executable, frame) in enumerate(EXPECTED_LAUNCHES):
			team = 1000 + index
			token = f"{label}-20261212T121314Z-{team}"
			(self.results / f"{label}.team").write_text(f"{team}\n")
			(self.results / f"{label}.launch").write_text(f"{token}\n")
			(self.results / f"{label}.status").write_text("0\n")
			args = [executable, "--test", workload, "--capture-frame", str(frame),
			]
			if label == "RM001-sustained":
				args += ["--duration-seconds", "600"]
			args += ["--output", f"/boot/home/v91-results/{label}"]
			(self.results / f"{label}.argv").write_text("\n".join(args) + "\n")
			(self.results / f"{label}.syslog").write_text(
				f"notice: renkumark workload start token={token}\n")
			run_dir = self.results / label
			run_dir.mkdir()
			report = {
				"test_id": workload, "capture_frame": frame,
				"run_id": f"app-run-{index}", "source_revision": APP_SOURCE,
			}
			if label == "RM001-sustained":
				report["measurement"] = {"requested_duration_seconds": 600,
					"render_loop_duration_ms": 600000.0}
			(run_dir / "report.json").write_text(json.dumps(report, sort_keys=True) + "\n")
			self.launches[label] = {"team": team, "token": token, "frame": frame,
				"workload": workload}
		probe = []
		for label, _, _, _ in EXPECTED_LAUNCHES:
			probe += [f"BEGIN {label} 2026-12-12T12:13:14Z",
				f"END {label} 0 2026-12-12T12:13:15Z"]
		probe.append("WORKLOAD_FAILURES 0")
		probe.append("RUN_MODE qualification+sustained")
		(self.results / "probe.log").write_text("\n".join(probe) + "\n")
		self.lifecycle_index = self._write_lifecycle_set()
		self._write_final_session_capture()

	def tearDown(self):
		self.temp.cleanup()

	def _make_lifecycle(self, label):
		identity = self.launches[label]
		team = identity["team"]
		session = team + 5000
		queue = 7
		sequence = 42
		transaction = 123
		lease = 456
		ticket = 789
		cookie = 987
		frame = identity["frame"]
		events = [
			_event("session_open", 1, session, team),
			_event("queue_create", 2, session, team, queue_id=queue),
			_event("transaction_submit", 3, session, team,
				queue_id=queue, transaction_id=transaction, root_lease_id=lease,
				queue_sequence=sequence, submission_sequence=sequence,
				ticket_ids=[ticket]),
			_event("gpu_complete", 4, session, team, queue_id=queue,
				transaction_id=transaction, cookie=cookie,
				cookie_complement=(~cookie & 0xffffffff), cookie_sequence=sequence,
				cookie_match=True, idle_clear=True, tlb_invalidated=True),
			_event("root_release", 5, session, team,
				transaction_id=transaction, root_lease_id=lease),
			_event("transaction_retire", 6, session, team, queue_id=queue,
				transaction_id=transaction, cookie=cookie, ticket_ids=[ticket]),
			_event("ticket_release", 7, session, team,
				transaction_id=transaction, ticket_id=ticket),
			_event("session_close", 8, session, team, close_status=0),
			_event("session_reclaim", 9, session, team, last_admitted_queue=queue,
				last_admitted_sequence=sequence, device_used=1, queue_handles=0,
				queue_instances=0, outstanding_tickets=0, root_leases=0,
				bindings=0, vm_pins=0, table_pages=0, objects=0),
		]
		reclaim_line = (
			f"intel_memory_owner: buffer session reclaimed id={session} team={team} "
			f"device_used=1 last_admitted_queue={queue} last_admitted_sequence={sequence} "
			"queue_handles=0 queue_instances=0 outstanding_tickets=0 root_leases=0 "
			"bindings=0 vm_pins=0 table_pages=0 objects=0 time_us=900")
		log = ("boot start\n" + reclaim_line + "\n").encode("ascii")
		manifest = {"schema_version": 1, "run_id": RUN, "boot_id": BOOT,
			"candidate_id": CANDIDATE_ID, "candidate_sha256": CANDIDATE_SHA,
			"kernel_log_sha256": sha(log)}
		manifest_bytes = (json.dumps(manifest, sort_keys=True) + "\n").encode()
		receipt = {
		"schema_version": 2, "coverage": "rm006_launch_lifecycle",
			"candidate_id": CANDIDATE_ID, "candidate_sha256": CANDIDATE_SHA,
			"boot_id": BOOT, "run_id": RUN,
			"runtime_manifest_sha256": self.manifest_sha,
			"launch_label": label, "launch_token": identity["token"],
			"workload": "RM006", "frame": frame, "session_id": session,
			"team_id": team, "process_id": team,
			"workload_source": "captured_exec_argv",
			"process_exit_evidence": {"process_id": team, "exit_code": 0,
				"team_file_sha256": "a" * 64, "status_file_sha256": "b" * 64,
				"argv_file_sha256": "c" * 64, "launch_file_sha256": "d" * 64},
			"recovery_required": False,
			"events": events,
			"kernel_reclaim_log": {
				"sha256": sha(log), "line_number": 2,
				"line_sha256": sha(reclaim_line.encode()),
				"capture_manifest_sha256": sha(manifest_bytes)},
		}
		return receipt, log, manifest_bytes

	def _write_lifecycle_set(self):
		base = self.results / "lifecycle"
		base.mkdir()
		rows = []
		for label in ("RM006-frame0", "RM006-frame30", "RM006-restart"):
			receipt, log, manifest = self._make_lifecycle(label)
			(base / f"{label}.json").write_text(json.dumps(receipt, sort_keys=True) + "\n")
			(base / f"{label}.kernel.log").write_bytes(log)
			(base / f"{label}.capture.json").write_bytes(manifest)
			rows.append({"launch_label": label,
				"receipt": f"lifecycle/{label}.json",
				"kernel_log": f"lifecycle/{label}.kernel.log",
				"capture_manifest": f"lifecycle/{label}.capture.json"})
		index = {"schema_version": 1,
			"evidence_class": "per-launch RM006 lifecycle receipt index",
			"records": rows}
		path = self.results / "lifecycle-index.json"
		path.write_text(json.dumps(index, sort_keys=True) + "\n")
		return path

	def _write_final_session_capture(self):
		final = self.launches["RM001-sustained"]
		session = 7001
		close = (f"KERN: intel_memory_owner: device-used buffer session close requested "
			f"id={session} team={final['team']} status=0 time_us=20")
		reclaim = (f"KERN: intel_memory_owner: buffer session reclaimed id={session} "
			f"team={final['team']} device_used=1 last_admitted_queue=3 "
			"last_admitted_sequence=77 queue_handles=0 queue_instances=0 "
			"outstanding_tickets=0 root_leases=0 bindings=0 vm_pins=0 "
			"table_pages=0 objects=0 time_us=30")
		before_token = "after-final-close-20261212T123456Z-1"
		for phase, token, lines in (
			("after-final-close", before_token, [
				f"KERN: renkumark workload start token={final['token']}", close, reclaim]),
			("after-quiescence", "after-quiescence-20261212T123500Z-2", [
				f"KERN: renkumark workload start token={final['token']}", close, reclaim,
				f"KERN: renkumark session capture token={before_token}"]),
		):
			folder = self.results / "session-lifecycle" / phase
			folder.mkdir(parents=True)
			log = ("\n".join(lines + [
				f"KERN: renkumark session capture token={token}", ""])).encode()
			token_bytes = (token + "\n").encode()
			(folder / "syslog").write_bytes(log)
			(folder / "capture.token").write_bytes(token_bytes)
			rows = [f"{sha(log)}  syslog", f"{sha(token_bytes)}  capture.token"]
			(folder / "archive.sha256").write_text("\n".join(rows) + "\n")

	def _aggregate(self, **changes):
		args = {"candidate_verification": copy.deepcopy(self.candidate_verification),
			"candidate_identity": copy.deepcopy(self.candidate_identity),
			"full_manifest_bytes": self.manifest,
			"run_identity": copy.deepcopy(self.run_identity),
			"guest_results": self.results, "lifecycle_index": self.lifecycle_index}
		args.update(changes)
		return aggregate(**args)

	def _lifecycle_helper_candidate(self):
		helper_path = "home/n100_lifecycle_transition"
		helper_sha = sha(b"frozen lifecycle transition helper")
		manifest = self.manifest + f"{helper_sha}  {helper_path}\n".encode("ascii")
		manifest_sha = sha(manifest)
		verification = copy.deepcopy(self.candidate_verification)
		verification["manifest"] = {"sha256": manifest_sha, "entries": 248,
			"embedded_manifest_matches": True}
		package_trial = {
			"artifact_role": "host-packaging-trial",
			"qualification_status": "not-qualified",
			"physical_deployment": False,
			"trial_image_sha256": CANDIDATE_SHA,
			"base_runtime_manifest_sha256": "b" * 64,
			"runtime_manifest_sha256": manifest_sha,
			"runtime_entry_count": 248,
			"lifecycle_helper_runtime_path": helper_path,
			"lifecycle_helper_mode": "0o755",
			"lifecycle_helper_readback_sha256": helper_sha,
			"lifecycle_helper_readback_executable": True,
			"input_sha256": {"lifecycle_helper": helper_sha},
			"changed_runtime_paths": [helper_path, "system/lib/libvulkan_intel.so"],
			"allowlisted_runtime_paths": sorted({
				"system/add-ons/kernel/bus_managers/intel_memory_owner",
				"system/lib/libvulkan_intel.so", "home/v91-suite.sh",
				"home/v91-session-receipts.sh", helper_path}),
			"runtime_delta": [
				{"path": helper_path, "change": "added", "after_sha256": helper_sha},
				{"path": "system/lib/libvulkan_intel.so", "change": "updated",
					"before_sha256": "9" * 64, "after_sha256": sha(b"anv-module")},
			],
			"audit": {"verified_runtime_entries": 248},
			"_input_sha256": "c" * 64,
		}
		return manifest, verification, package_trial, helper_sha

	def test_accepts_candidate_guest_manifest_launches_and_per_process_lifecycle(self):
		result = self._aggregate()
		self.assertEqual(result["candidate"]["runtime_entries"], 247)
		self.assertEqual(result["guest_manifest_self_check"]["manifest_sha256"],
			self.manifest_sha)
		self.assertEqual([row["label"] for row in result["launches"]],
			[row[0] for row in EXPECTED_LAUNCHES])
		self.assertEqual(result["launches"][-4]["application_run_id"],
			"app-run-10")
		self.assertEqual(result["launches"][-4]["application_source_revision"], APP_SOURCE)
		self.assertEqual(len(result["launches"][-4]["application_report_sha256"]), 64)
		self.assertEqual(result["launches"][-1]["label"], "RM001-sustained")
		self.assertEqual(set(result["rm006_lifecycle"]["launches"]),
			{"RM006-frame0", "RM006-frame30", "RM006-restart"})
		self.assertEqual(result["final_session_lifecycle"]["workload"],
			"RM001-sustained")
		self.assertEqual(result["final_session_lifecycle"]["team"],
			result["launches"][-1]["team_id"])
		self.assertEqual(result["visual_acceptance"]["status"], "not evaluated here")
		self.assertNotEqual(self.candidate_identity["runtime_manifest_sha256"],
			self.manifest_sha, "two-artifact and full runtime manifest scopes differ")

	def test_accepts_248_only_with_frozen_helper_package_evidence(self):
		manifest, verification, package_trial, helper_sha = self._lifecycle_helper_candidate()
		manifest_sha = sha(manifest)
		(self.results / "runtime-manifest.sha256").write_text(
			f"{manifest_sha}  home/v91-runtime.sha256\n")
		for label in ("RM006-frame0", "RM006-frame30", "RM006-restart"):
			receipt_path = self.results / "lifecycle" / f"{label}.json"
			receipt = json.loads(receipt_path.read_text())
			receipt["runtime_manifest_sha256"] = manifest_sha
			receipt_path.write_text(json.dumps(receipt, sort_keys=True) + "\n")
		result = self._aggregate(full_manifest_bytes=manifest,
			candidate_verification=verification,
			package_trial_manifest=package_trial)
		self.assertEqual(result["candidate"]["runtime_entries"], 248)
		self.assertEqual(result["guest_manifest_self_check"]["entry_count"], 248)
		self.assertEqual(result["candidate"]["lifecycle_helper"], {
			"runtime_path": "home/n100_lifecycle_transition",
			"sha256": helper_sha,
			"package_trial_image_sha256": CANDIDATE_SHA,
			"runtime_manifest_sha256": result["candidate"]["full_runtime_manifest_sha256"]})
		self.assertEqual(result["candidate"]["package_trial_manifest_sha256"], "c" * 64)

	def test_rejects_248_without_package_evidence(self):
		manifest, verification, _, _ = self._lifecycle_helper_candidate()
		with self.assertRaisesRegex(AggregateError, "requires frozen candidate package-trial"):
			self._aggregate(full_manifest_bytes=manifest,
				candidate_verification=verification)

	def test_rejects_helper_hash_not_matching_manifest(self):
		manifest, verification, package_trial, _ = self._lifecycle_helper_candidate()
		package_trial["input_sha256"]["lifecycle_helper"] = "d" * 64
		with self.assertRaisesRegex(AggregateError, "helper SHA does not match"):
			self._aggregate(full_manifest_bytes=manifest,
				candidate_verification=verification,
				package_trial_manifest=package_trial)

	def test_rejects_package_evidence_for_another_candidate_or_manifest(self):
		manifest, verification, package_trial, _ = self._lifecycle_helper_candidate()
		package_trial["trial_image_sha256"] = "e" * 64
		with self.assertRaisesRegex(AggregateError, "image SHA does not match"):
			self._aggregate(full_manifest_bytes=manifest,
				candidate_verification=verification,
				package_trial_manifest=package_trial)
		package_trial["trial_image_sha256"] = CANDIDATE_SHA
		package_trial["runtime_manifest_sha256"] = "f" * 64
		with self.assertRaisesRegex(AggregateError, "runtime manifest identity"):
			self._aggregate(full_manifest_bytes=manifest,
				candidate_verification=verification,
				package_trial_manifest=package_trial)

	def test_rejects_248_if_the_added_path_is_not_the_helper(self):
		manifest, verification, package_trial, _ = self._lifecycle_helper_candidate()
		rows = manifest.decode("ascii").splitlines()
		rows[-1] = f"{'d' * 64}  home/other-helper"
		manifest = ("\n".join(rows) + "\n").encode("ascii")
		with self.assertRaisesRegex(AggregateError, "must add home/n100_lifecycle_transition"):
			self._aggregate(full_manifest_bytes=manifest,
				candidate_verification=verification,
				package_trial_manifest=package_trial)

	def test_rejects_helper_evidence_on_exact_247_baseline(self):
		_, _, package_trial, _ = self._lifecycle_helper_candidate()
		with self.assertRaisesRegex(AggregateError, "only valid with the 248-entry"):
			self._aggregate(package_trial_manifest=package_trial)

	def test_rejects_guest_manifest_receipt_mismatch(self):
		(self.results / "runtime-manifest.sha256").write_text(
			f"{'f' * 64}  home/v91-runtime.sha256\n")
		with self.assertRaisesRegex(AggregateError, "does not match candidate manifest"):
			self._aggregate()

	def test_rejects_missing_or_reordered_workload_launch(self):
		probe = self.results / "probe.log"
		lines = probe.read_text().splitlines()
		lines[0], lines[2] = lines[2], lines[0]
		probe.write_text("\n".join(lines) + "\n")
		with self.assertRaisesRegex(AggregateError, "launch sequence"):
			self._aggregate()

	def test_rejects_nonzero_or_disagreeing_launch_status(self):
		label = "RM006-frame0"
		(self.results / f"{label}.status").write_text("1\n")
		with self.assertRaisesRegex(AggregateError, "exited nonzero"):
			self._aggregate()

	def test_rejects_wrong_frame_argv(self):
		label = "RM006-frame0"
		path = self.results / f"{label}.argv"
		path.write_text(path.read_text().replace("--capture-frame\n0", "--capture-frame\n30"))
		with self.assertRaisesRegex(AggregateError, "exact argv"):
			self._aggregate()

	def test_rejects_app_report_frame_or_source_mismatch(self):
		path = self.results / "RM006-frame0" / "report.json"
		data = json.loads(path.read_text())
		data["capture_frame"] = 30
		path.write_text(json.dumps(data))
		with self.assertRaisesRegex(AggregateError, "application report frame mismatch"):
			self._aggregate()
		path = self.results / "RM006-frame0" / "report.json"
		data = json.loads(path.read_text())
		data["capture_frame"] = 0
		data["source_revision"] = ""
		path.write_text(json.dumps(data))
		with self.assertRaisesRegex(AggregateError, "source revision is invalid"):
			self._aggregate()

	def test_rejects_duplicate_application_run_id(self):
		path = self.results / "RM006-frame30" / "report.json"
		data = json.loads(path.read_text())
		data["run_id"] = "app-run-9"
		path.write_text(json.dumps(data))
		with self.assertRaisesRegex(AggregateError, "run_id must be unique"):
			self._aggregate()

	def test_rejects_sustained_report_shorter_than_requested_duration(self):
		path = self.results / "RM001-sustained" / "report.json"
		data = json.loads(path.read_text())
		data["measurement"]["render_loop_duration_ms"] = 599999
		path.write_text(json.dumps(data))
		with self.assertRaisesRegex(AggregateError, "does not prove the requested 600-second"):
			self._aggregate()

	def test_early_archived_marker_survives_sustained_rotation(self):
		last = self.results / "RM001-sustained.syslog"
		early = self.results / "session-lifecycle" / "sustained-start"
		early.mkdir()
		token = b"sustained-start-20261212T121316Z-1"
		log = last.read_bytes() + b"notice: renkumark session capture token=" + token + b"\n"
		last.write_bytes(b"rotated\n")
		for path, data in (("syslog", log), ("capture.token", token)):
			(early / path).write_bytes(data)
		(early / "archive.sha256").write_text(
			f"{sha(log)}  syslog\n{sha(token)}  capture.token\n")
		self.assertEqual(len(_launch_set(self.results, self.run_identity,
			self.manifest_sha)), len(EXPECTED_LAUNCHES))
		(early / "syslog").write_bytes(log + b"changed\n")
		with self.assertRaises(AggregateError):
			_launch_set(self.results, self.run_identity, self.manifest_sha)

	def test_rejects_missing_early_and_late_marker(self):
		(self.results / "RM001-sustained.syslog").write_text("rotated\n")
		with self.assertRaises(AggregateError):
			self._aggregate()

	def test_rejects_missing_final_sustained_session_reclaim(self):
		for phase in ("after-final-close", "after-quiescence"):
			folder = self.results / "session-lifecycle" / phase
			log_path = folder / "syslog"
			lines = [line for line in log_path.read_text().splitlines()
				if "buffer session reclaimed" not in line]
			log_path.write_text("\n".join(lines) + "\n")
			rows = [f"{sha((folder / name).read_bytes())}  {name}"
				for name in ("syslog", "capture.token")]
			(folder / "archive.sha256").write_text("\n".join(rows) + "\n")
		with self.assertRaisesRegex(AggregateError, "missing reclaim"):
			self._aggregate()

	def test_rejects_launch_token_team_mismatch(self):
		(self.results / "RM006-frame0.launch").write_text(
			"RM006-frame0-20261212T121314Z-999999\n")
		with self.assertRaisesRegex(AggregateError, "token/team mismatch"):
			self._aggregate()

	def test_rejects_candidate_manifest_or_image_digest_mismatch(self):
		with self.assertRaisesRegex(AggregateError, "exact 247-entry manifest"):
			self._aggregate(candidate_verification={**self.candidate_verification,
				"manifest": {"sha256": "0" * 64, "entries": 247,
					"embedded_manifest_matches": True}})
		with self.assertRaisesRegex(AggregateError, "candidate image hash mismatch"):
			self._aggregate(run_identity={**self.run_identity,
				"candidate_sha256": "0" * 64})

	def test_rejects_lifecycle_identity_not_matching_launch_transaction(self):
		path = self.results / "lifecycle/RM006-frame0.json"
		receipt = json.loads(path.read_text())
		receipt["team_id"] += 1
		path.write_text(json.dumps(receipt))
		with self.assertRaisesRegex(AggregateError, "lifecycle team_id"):
			self._aggregate()

	def test_rejects_missing_lifecycle_receipt_for_restart(self):
		index = json.loads(self.lifecycle_index.read_text())
		index["records"] = index["records"][:-1]
		self.lifecycle_index.write_text(json.dumps(index))
		with self.assertRaisesRegex(AggregateError, "one lifecycle receipt"):
			self._aggregate()

	def test_rejects_corrupted_kernel_reclaim_identity(self):
		path = self.results / "lifecycle/RM006-frame30.kernel.log"
		path.write_text(path.read_text().replace("sequence=42", "sequence=43"))
		with self.assertRaisesRegex(AggregateError, "raw kernel log SHA-256 mismatch"):
			self._aggregate()


if __name__ == "__main__":
	unittest.main()
