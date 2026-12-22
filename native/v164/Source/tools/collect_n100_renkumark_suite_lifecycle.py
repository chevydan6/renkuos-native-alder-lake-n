#!/usr/bin/env python3
"""Collect the three RM006 per-process receipts from one guest results tree."""

import argparse
import json
import re
import os
from pathlib import Path
import shutil
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from collect_n100_launch_lifecycle_receipt import (
	CollectionError, EXPECTED, collect, limited_bytes, sha, text_sidecar)


LABELS = ("RM006-frame0", "RM006-frame30", "RM006-restart")
SUCCESSORS = {"RM006-frame0": "RM006-frame30",
	"RM006-frame30": "RM006-restart", "RM006-restart": "RM001-after-light"}


def _capture_logs(results, label):
	paths = []
	for name in (f"{label}.syslog.1", f"{label}.syslog"):
		path = results / name
		if path.exists():
			paths.append(path)
	return paths


def _require_successor_capture(results, target, successor):
	team_path = results / f"{successor}.team"
	launch_path = results / f"{successor}.launch"
	paths = _capture_logs(results, successor)
	if not team_path.exists() and not launch_path.exists() and not paths:
		return []
	if not team_path.exists() or not launch_path.exists() or not paths:
		raise CollectionError(f"{target} has incomplete successor capture metadata")
	_, token = text_sidecar(results, successor, "launch")
	_, team = text_sidecar(results, successor, "team")
	token, team = token.strip(), team.strip()
	if not (re.fullmatch(r"[1-9][0-9]*", team) and re.fullmatch(
			re.escape(successor) + r"-\d{8}T\d{6}Z-" + team, token)):
		raise CollectionError(
		f"{target} successor launch identity is malformed")
	marker = f"renkumark workload start token={token}".encode("ascii")
	count = 0
	seen = set()
	for path in paths:
		data = limited_bytes(path, 64 * 1024 * 1024, f"{successor} successor log")
		local = set()
		for line in data.splitlines():
			if line.endswith(marker):
				if line in seen and line not in local:
					local.add(line)
					continue
				count += 1
				local.add(line)
				seen.add(line)
	if count != 1:
		raise CollectionError(f"{target} requires exactly one successor launch marker")
	return paths


def collect_suite(results, candidate_id, candidate_sha256, runtime_manifest_sha256,
		run_id, boot_id):
	results = Path(results).resolve(strict=True)
	final_dir = results / "lifecycle"
	index_path = results / "lifecycle-index.json"
	if final_dir.exists() or index_path.exists():
		raise CollectionError("lifecycle output already exists")
	stage = Path(tempfile.mkdtemp(prefix=".lifecycle-stage-", dir=results))
	index_tmp = results / f".lifecycle-index-{os.getpid()}.tmp"
	try:
		rows = []
		for label in LABELS:
			logs = _capture_logs(results, label)
			if not logs:
				raise CollectionError(f"{label} has no captured syslog")
			successor = SUCCESSORS[label]
			logs.extend(_require_successor_capture(results, label, successor))

			collected = collect(results, label, logs, candidate_id,
				candidate_sha256, run_id, boot_id, runtime_manifest_sha256)
			receipt_name = f"{label}.json"
			log_name = f"{label}.kernel.log"
			manifest_name = f"{label}.capture.json"
			(stage / receipt_name).write_text(json.dumps(collected["receipt"],
				indent=2, sort_keys=True) + "\n", encoding="utf-8")
			(stage / log_name).write_bytes(collected["kernel_log"])
			(stage / manifest_name).write_bytes(collected["capture_manifest"])
			rows.append({"launch_label": label,
				"receipt": f"lifecycle/{receipt_name}",
				"kernel_log": f"lifecycle/{log_name}",
				"capture_manifest": f"lifecycle/{manifest_name}"})
		index = {"schema_version": 1,
			"evidence_class": "per-launch RM006 lifecycle receipt index",
			"records": rows}
		index_bytes = (json.dumps(index, sort_keys=True, separators=(",", ":"))
			+ "\n").encode("utf-8")
		index_tmp.write_bytes(index_bytes)
		os.rename(stage, final_dir)
		os.replace(index_tmp, index_path)
		return index_path
	except Exception:
		shutil.rmtree(stage, ignore_errors=True)
		try:
			index_tmp.unlink()
		except FileNotFoundError:
			pass
		if final_dir.exists() and not index_path.exists():
			shutil.rmtree(final_dir, ignore_errors=True)
		raise


def main():
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("--guest-results", type=Path, required=True)
	parser.add_argument("--candidate-id", required=True)
	parser.add_argument("--candidate-sha256", required=True)
	parser.add_argument("--runtime-manifest-sha256", required=True)
	parser.add_argument("--run-id", required=True)
	parser.add_argument("--boot-id", required=True)
	args = parser.parse_args()
	try:
		path = collect_suite(args.guest_results, args.candidate_id,
			args.candidate_sha256, args.runtime_manifest_sha256,
			args.run_id, args.boot_id)
	except (CollectionError, OSError, ValueError, TypeError) as error:
		print(f"suite lifecycle collection failed: {error}", file=sys.stderr)
		return 1
	print(path)
	return 0


if __name__ == "__main__":
	sys.exit(main())
