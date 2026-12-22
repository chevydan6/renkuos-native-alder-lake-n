#!/usr/bin/env python3
"""Join RM006 frame-0/frame-30/restart pixels to candidate launch evidence.

This checks RenkuMark's capture reports, presentation-frame rows, image
motion/repeatability, and separately operator-attributed HDMI check receipts.
It joins report hash/run_id and source revision to the host launch aggregate.
It does not authenticate the aggregate, verify GPU transaction retirement or
session reclamation, or prove HDMI frame attribution from pixels alone.
"""

import argparse
import csv
import hashlib
import json
from pathlib import Path
import sys

from PIL import Image, ImageChops


RUNS = (("RM006-frame0", 0), ("RM006-frame30", 30), ("RM006-restart", 30))
DEFAULT_MODULE_VERSION = "0.1-granite-forward"


class EvidenceError(ValueError):
	pass


def _need(condition, message):
	if not condition:
		raise EvidenceError(message)


def _load_json(path, name):
	try:
		value = json.loads(path.read_text(encoding="utf-8"))
	except (OSError, UnicodeDecodeError, json.JSONDecodeError) as error:
		raise EvidenceError(f"could not read {name}: {error}") from error
	_need(type(value) is dict, f"{name} must be a JSON object")
	return value


def _load_run(root, label, requested_frame, module_version, aggregate_launch,
		candidate):
	run_dir = root / label
	_need(run_dir.is_dir(), f"missing run directory: {label}")
	report_path = run_dir / "report.json"
	report = _load_json(report_path, f"{label} report")
	_need(report.get("test_id") == "RM006", f"{label} is not RM006")
	_need(type(report.get("capture_frame")) is int
		and report["capture_frame"] == requested_frame,
		f"{label} report does not identify requested frame {requested_frame}")
	_need(report.get("capability_status") == "SUPPORTED",
		f"{label} capability is not SUPPORTED")
	for key in ("runner_correctness", "correctness"):
		result = report.get(key)
		_need(type(result) is dict and result.get("status") == "PASS",
			f"{label} {key} did not pass")
	_need(report.get("using_lavapipe") is False,
		f"{label} is a software-rendered run")
	_need(type(report.get("vendor_id")) is int and report["vendor_id"] == 0x8086,
		f"{label} does not report the Intel vendor ID")
	_need(isinstance(report.get("device"), str)
		and "intel" in report["device"].lower(),
		f"{label} device is not identified as Intel")
	_need(type(report.get("presented_frames")) is int
		and report["presented_frames"] > requested_frame,
		f"{label} has no present count beyond the selected frame")
	_need(isinstance(report.get("run_id"), str) and report["run_id"],
		f"{label} has no run_id")
	_need(report["run_id"] == aggregate_launch["application_run_id"],
		f"{label} application run_id does not match guest launch aggregate")
	report_sha = hashlib.sha256(report_path.read_bytes()).hexdigest()
	_need(report_sha == aggregate_launch["application_report_sha256"],
		f"{label} application report hash does not match guest launch aggregate")
	_need(report.get("source_revision") == aggregate_launch["application_source_revision"],
		f"{label} application source revision does not match guest launch aggregate")
	module = report.get("module")
	_need(type(module) is dict and module.get("version") == module_version,
		f"{label} module version mismatch")
	for field in ("source_revision", "granite_revision", "driver", "driver_info"):
		_need(isinstance(report.get(field), str) and report[field],
			f"{label} is missing {field}")
	_need(type(report.get("device_id")) is int,
		f"{label} is missing integer device_id")
	
	presents_path = run_dir / "presents.csv"
	try:
		with presents_path.open(newline="", encoding="utf-8") as stream:
			reader = csv.DictReader(stream)
			_need(reader.fieldnames == ["frame", "image_index", "granite_view_cookie"],
				f"{label} presents.csv header mismatch")
			rows = list(reader)
	except OSError as error:
		raise EvidenceError(f"could not read {label} presents.csv: {error}") from error
	frame_rows = [row for row in rows if row.get("frame") == str(requested_frame)]
	_need(len(frame_rows) == 1,
		f"{label} presents.csv must contain exactly one selected frame row")
	
	capture_path = run_dir / "triangle.ppm"
	try:
		with Image.open(capture_path) as image:
			_need(image.format == "PPM", f"{label} capture is not PPM")
			image = image.convert("RGB")
			_need(image.width > 0 and image.height > 0,
				f"{label} capture has invalid dimensions")
			pixels = image.copy()
	except (OSError, ValueError) as error:
		raise EvidenceError(f"could not decode {label} capture: {error}") from error
	return {
		"label": label,
		"launch_token": aggregate_launch["launch_token"],
		"team_id": aggregate_launch["team_id"],
		"candidate_id": candidate["candidate_id"],
		"candidate_sha256": candidate["candidate_sha256"],
		"boot_id": candidate["boot_id"],
		"aggregate_run_id": candidate["run_id"],
		"application_source_revision": report["source_revision"],
		"frame": requested_frame,
		"run_id": report["run_id"],
		"report_path": str(report_path.resolve()),
		"report_sha256": report_sha,
		"source_revision": report["source_revision"],
		"granite_revision": report["granite_revision"],
		"driver": report["driver"],
		"driver_info": report["driver_info"],
		"device": report["device"],
		"device_id": report["device_id"],
		"presented_frames": report["presented_frames"],
		"capture_path": str(capture_path.resolve()),
		"capture_sha256": hashlib.sha256(capture_path.read_bytes()).hexdigest(),
		"capture": pixels,
	}


def _image_difference(left, right, changed_threshold=5):
	_need(left.size == right.size, "RM006 captures have different dimensions")
	diff = ImageChops.difference(left, right)
	values = list(diff.getdata())
	per_pixel = [max(pixel) for pixel in values]
	changed = sum(value > changed_threshold for value in per_pixel)
	maximum = max(per_pixel, default=0)
	mean = sum(sum(pixel) for pixel in values) / max(1, len(values) * 3)
	return {"changed_pixels_over_5": changed,
		"maximum_channel_error": maximum,
		"mean_absolute_channel_error": mean}


def _load_hdmi_check(label, expected_frame, path):
	check = _load_json(path, f"{label} HDMI check")
	_need(check.get("workload") == "RM006",
		f"{label} HDMI check is not RM006")
	_need(type(check.get("frame_index")) is int
		and check["frame_index"] == expected_frame,
		f"{label} HDMI frame attribution mismatch")
	_need(check.get("passed") is True,
		f"{label} HDMI pixel check did not pass")
	checks = check.get("checks")
	_need(type(checks) is list and checks
		and all(type(item) is dict and item.get("passed") is True for item in checks),
		f"{label} HDMI per-probe checks are incomplete or failed")
	_need(check.get("native_client_size") == [256, 256],
		f"{label} HDMI check does not cover the 256x256 native client")
	_need(isinstance(check.get("frame_note"), str)
		and "attribution" in check["frame_note"].lower(),
		f"{label} HDMI checker does not label frame attribution")
	image_path = Path(check.get("image", ""))
	_need(image_path.is_file(), f"{label} HDMI screenshot is missing")
	return {"path": str(path.resolve()), "frame_index": expected_frame,
		"screenshot_path": str(image_path.resolve()),
		"screenshot_sha256": hashlib.sha256(image_path.read_bytes()).hexdigest(),
		"frame_attribution": "operator/checker supplied; not independently decoded from pixels"}


def verify_frame_set(results_root, hdmi_checks, run_aggregate,
		module_version=DEFAULT_MODULE_VERSION):
	root = Path(results_root).resolve(strict=True)
	_need(root.is_dir(), "results root must be a directory")
	_need(type(run_aggregate) is dict
		and run_aggregate.get("evidence_class")
		== "host aggregation of candidate, guest self-check and lifecycle receipts",
		"run aggregate schema/evidence class mismatch")
	candidate = run_aggregate.get("candidate")
	_need(type(candidate) is dict, "run aggregate has no candidate identity")
	for key in ("candidate_id", "candidate_sha256", "source_revision"):
		_need(type(candidate.get(key)) is str and candidate[key],
			f"run aggregate candidate {key} is missing")
	_need(len(candidate["candidate_sha256"]) == 64
		and all(char in "0123456789abcdef" for char in candidate["candidate_sha256"]),
		"run aggregate candidate image SHA is invalid")
	for key in ("run_id", "boot_id"):
		_need(type(run_aggregate.get(key)) is str and run_aggregate[key],
			f"run aggregate {key} is missing")
	launch_rows = run_aggregate.get("launches")
	_need(type(launch_rows) is list
		and all(type(row) is dict for row in launch_rows),
		"run aggregate launch rows are malformed")
	by_label = {row.get("label"): row for row in launch_rows}
	_need(len(by_label) == len(launch_rows), "run aggregate has duplicate launch labels")
	launch_labels = {label for label, _frame in RUNS}
	_need(launch_labels <= set(by_label), "run aggregate is missing RM006 launch identities")
	selected_launches = {}
	for label, frame in RUNS:
		row = by_label[label]
		_need(row.get("workload") == "RM006" and type(row.get("frame")) is int
			and row["frame"] == frame, f"{label} aggregate workload/frame mismatch")
		_need(type(row.get("team_id")) is int and row["team_id"] > 0
			and type(row.get("launch_token")) is str and row["launch_token"],
			f"{label} aggregate process identity is missing")
		_need(type(row.get("application_run_id")) is str
			and row["application_run_id"] and type(row.get("application_report_sha256")) is str
			and len(row["application_report_sha256"]) == 64
			and all(char in "0123456789abcdef" for char in row["application_report_sha256"]),
			f"{label} aggregate application report identity is missing")
		selected_launches[label] = row
	_need(set(hdmi_checks) == {label for label, _frame in RUNS},
		"HDMI checks must provide exactly frame0, frame30, and restart labels")
	runs = [_load_run(root, label, frame, module_version,
		selected_launches[label], {**candidate, "boot_id": run_aggregate["boot_id"],
			"run_id": run_aggregate["run_id"]}) for label, frame in RUNS]
	_need(len({run["run_id"] for run in runs}) == len(RUNS),
		"RM006 launches must have distinct run_id values")
	identity_fields = ("source_revision", "granite_revision", "driver", "driver_info",
		"device", "device_id")
	for field in identity_fields:
		_need(len({run[field] for run in runs}) == 1,
			f"RM006 frame runs disagree on {field}")

	frame0, frame30, restart = runs
	motion = _image_difference(frame0["capture"], frame30["capture"])
	_need(motion["changed_pixels_over_5"] > 1000
		and motion["maximum_channel_error"] > 20
		and motion["mean_absolute_channel_error"] > 0.25,
		"RM006 frame 0 and frame 30 do not show the expected moving-light change")
	repeat = _image_difference(frame30["capture"], restart["capture"])
	_need(repeat["changed_pixels_over_5"] <= 1000
		and repeat["mean_absolute_channel_error"] <= 0.25,
		"RM006 frame 30 and restart capture are not sufficiently repeatable")
	for run in runs:
		run.pop("capture")
	for (label, frame), run in zip(RUNS, runs):
		run["hdmi"] = _load_hdmi_check(label, frame, Path(hdmi_checks[label]))
	return {
		"schema_version": 1,
		"candidate_id": candidate["candidate_id"],
		"candidate_sha256": candidate["candidate_sha256"],
		"boot_id": run_aggregate["boot_id"],
		"aggregate_run_id": run_aggregate["run_id"],
		"status": "PASS",
		"workload": "RM006",
		"coverage": "selected frame output, moving-light change, restart repeatability, and attributed HDMI pixel checks",
		"runs": runs,
		"frame0_vs_frame30": motion,
		"frame30_vs_restart": repeat,
		"limitations": [
			"candidate/runtime manifest, transaction completion, retirement, and session reclamation are separate checks",
			"HDMI frame attribution is supplied by the capture operator/checker and is not inferable from screenshot pixels alone",
		],
	}


def main(argv=None):
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("results_root", type=Path)
	parser.add_argument("--hdmi-check", action="append", default=[], metavar="LABEL=JSON",
		help="HDMI checker receipt for RM006-frame0, RM006-frame30, or RM006-restart; provide all three")
	parser.add_argument("--run-aggregate", type=Path, required=True,
		help="JSON output from aggregate_n100_renkumark_run.py")
	parser.add_argument("--module-version", default=DEFAULT_MODULE_VERSION)
	parser.add_argument("--output", type=Path)
	args = parser.parse_args(argv)
	checks = {}
	for item in args.hdmi_check:
		_need("=" in item, "--hdmi-check must be LABEL=JSON")
		label, raw_path = item.split("=", 1)
		_need(label not in checks, f"duplicate HDMI label: {label}")
		checks[label] = raw_path
	try:
		run_aggregate = _load_json(args.run_aggregate, "host run aggregate")
		result = verify_frame_set(args.results_root, checks, run_aggregate,
			args.module_version)
	except (EvidenceError, OSError) as error:
		print(json.dumps({"status": "FAIL", "reason": str(error)}, indent=2), file=sys.stderr)
		return 1
	encoded = json.dumps(result, indent=2) + "\n"
	if args.output:
		args.output.parent.mkdir(parents=True, exist_ok=True)
		args.output.write_text(encoded, encoding="utf-8")
	print(encoded, end="")
	return 0


if __name__ == "__main__":
	raise SystemExit(main())
