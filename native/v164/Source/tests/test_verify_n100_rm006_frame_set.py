import hashlib
import json
from pathlib import Path
import tempfile
import unittest

try:
    from PIL import Image, ImageDraw
    from tools.verify_n100_rm006_frame_set import EvidenceError, RUNS, verify_frame_set
except ModuleNotFoundError as error:  # The tool and its tests need Pillow.
    if error.name != "PIL":
        raise
    Image = None


@unittest.skipIf(Image is None, "Pillow is not installed")
class Rm006FrameSetTest(unittest.TestCase):
	def setUp(self):
		self.temp = tempfile.TemporaryDirectory(prefix="rm006-frame-set-")
		self.root = Path(self.temp.name)
		self.hdmi = {}
		launch_rows = []
		for index, (label, frame) in enumerate(RUNS):
			run = self.root / label
			run.mkdir()
			self._write_report(run / "report.json", label, frame, f"run-{index}")
			self._write_present_rows(run / "presents.csv")
			self._write_capture(run / "triangle.ppm", later=(frame == 30))
			screenshot = self.root / f"{label}.png"
			Image.new("RGB", (32, 32), (20, 30, 40)).save(screenshot)
			check = self.root / f"{label}.hdmi.json"
			check.write_text(json.dumps({
				"workload": "RM006",
				"frame_index": frame,
				"passed": True,
				"native_client_size": [256, 256],
				"checks": [{"probe": "material", "passed": True}],
				"frame_note": "Frame is recorded for attribution.",
				"image": str(screenshot),
			}), encoding="utf-8")
			self.hdmi[label] = check
			launch_rows.append({"label": label, "workload": "RM006", "frame": frame,
				"team_id": 700 + index,
				"launch_token": f"{label}-20261212T121314Z-{700 + index}",
				"application_run_id": f"run-{index}",
				"application_source_revision": "renkumark-revision",
				"application_report_sha256": hashlib.sha256(
					(run / "report.json").read_bytes()).hexdigest()})
		self.aggregate = {
			"evidence_class": "host aggregation of candidate, guest self-check and lifecycle receipts",
			"run_id": "aggregate-run-1", "boot_id": "boot-1",
			"candidate": {"candidate_id": "V-test", "candidate_sha256": "a" * 64,
				"source_revision": "renkuos-native-revision"},
			"launches": launch_rows,
		}

	def tearDown(self):
		self.temp.cleanup()

	@staticmethod
	def _write_report(path, label, frame, run_id):
		path.write_text(json.dumps({
			"test_id": "RM006",
			"capture_frame": frame,
			"capability_status": "SUPPORTED",
			"runner_correctness": {"status": "PASS"},
			"correctness": {"status": "PASS"},
			"using_lavapipe": False,
			"vendor_id": 0x8086,
			"device_id": 0x46d1,
			"device": "Intel(R) UHD Graphics",
			"driver": "Intel ANV",
			"driver_info": "candidate-driver",
			"run_id": run_id,
			"source_revision": "renkumark-revision",
			"granite_revision": "granite-revision",
			"presented_frames": 180,
			"module": {"version": "0.1-granite-forward"},
		}), encoding="utf-8")

	@staticmethod
	def _write_present_rows(path):
		path.write_text("frame,image_index,granite_view_cookie\n" + "".join(
			f"{frame},{frame % 3},{1000 + frame}\n" for frame in range(180)),
			encoding="utf-8")

	@staticmethod
	def _write_capture(path, later):
		image = Image.new("RGB", (64, 48), (10, 15, 23))
		draw = ImageDraw.Draw(image)
		if later:
			draw.rectangle((0, 0, 47, 31), fill=(210, 80, 40))
		else:
			draw.rectangle((12, 8, 57, 39), fill=(50, 100, 220))
		image.save(path, format="PPM")

	def _verify(self):
		return verify_frame_set(self.root, self.hdmi, self.aggregate)

	def test_accepts_selected_frames_motion_repeat_and_hdmi_attribution(self):
		result = self._verify()
		self.assertEqual(result["status"], "PASS")
		self.assertEqual([(run["label"], run["frame"], run["launch_token"], run["team_id"])
			for run in result["runs"]], [(label, frame,
				f"{label}-20261212T121314Z-{700 + index}", 700 + index)
				for index, (label, frame) in enumerate(RUNS)])
		self.assertEqual(result["candidate_sha256"], "a" * 64)
		self.assertEqual(len({run["report_sha256"] for run in result["runs"]}), 3)
		self.assertGreater(result["frame0_vs_frame30"]["changed_pixels_over_5"], 1000)
		self.assertEqual(result["frame30_vs_restart"]["changed_pixels_over_5"], 0)

	def test_rejects_wrong_capture_frame(self):
		report = self.root / "RM006-frame30" / "report.json"
		data = json.loads(report.read_text())
		data["capture_frame"] = 0
		report.write_text(json.dumps(data))
		with self.assertRaisesRegex(EvidenceError, "requested frame 30"):
			self._verify()

	def test_rejects_report_from_different_guest_launch(self):
		report_path = self.root / "RM006-frame30" / "report.json"
		data = json.loads(report_path.read_text())
		data["run_id"] = "unrelated-process"
		report_path.write_text(json.dumps(data))
		with self.assertRaisesRegex(EvidenceError, "run_id does not match"):
			self._verify()

	def test_rejects_report_hash_mismatch_with_guest_aggregate(self):
		self.aggregate["launches"][0]["application_report_sha256"] = "0" * 64
		with self.assertRaisesRegex(EvidenceError, "report hash does not match"):
			self._verify()

	def test_rejects_application_source_revision_mismatch(self):
		self.aggregate["launches"][0]["application_source_revision"] = "other-revision"
		with self.assertRaisesRegex(EvidenceError, "source revision does not match"):
			self._verify()

	def test_rejects_duplicate_run_id(self):
		first = json.loads((self.root / "RM006-frame0" / "report.json").read_text())
		second_path = self.root / "RM006-frame30" / "report.json"
		second = json.loads(second_path.read_text())
		second["run_id"] = first["run_id"]
		second_path.write_text(json.dumps(second))
		self.aggregate["launches"][1]["application_run_id"] = first["run_id"]
		self.aggregate["launches"][1]["application_report_sha256"] = hashlib.sha256(
			second_path.read_bytes()).hexdigest()
		with self.assertRaisesRegex(EvidenceError, "distinct run_id"):
			self._verify()

	def test_rejects_missing_motion(self):
		self._write_capture(self.root / "RM006-frame0" / "triangle.ppm", later=True)
		with self.assertRaisesRegex(EvidenceError, "moving-light change"):
			self._verify()

	def test_rejects_nonrepeatable_restart(self):
		self._write_capture(self.root / "RM006-restart" / "triangle.ppm", later=False)
		with self.assertRaisesRegex(EvidenceError, "sufficiently repeatable"):
			self._verify()

	def test_requires_every_hdmi_check_and_exact_frame(self):
		checks = dict(self.hdmi)
		checks.pop("RM006-restart")
		with self.assertRaisesRegex(EvidenceError, "exactly frame0"):
			verify_frame_set(self.root, checks, self.aggregate)
		check_path = self.hdmi["RM006-frame30"]
		data = json.loads(check_path.read_text())
		data["frame_index"] = 0
		check_path.write_text(json.dumps(data))
		with self.assertRaisesRegex(EvidenceError, "frame attribution mismatch"):
			self._verify()

	def test_rejects_software_or_failed_capture(self):
		path = self.root / "RM006-frame0" / "report.json"
		data = json.loads(path.read_text())
		data["using_lavapipe"] = True
		path.write_text(json.dumps(data))
		with self.assertRaisesRegex(EvidenceError, "software-rendered"):
			self._verify()


if __name__ == "__main__":
	unittest.main()
