#!/usr/bin/env python3
"""Verify a full sha256sum runtime manifest against an extracted image.

The image search is content-addressed: filenames are reported but never used
as the identity criterion. This verifies retained bytes and extracted runtime
files, not which objects a booted system actually loaded.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import stat
import sys


MANIFEST_LINE = re.compile(r"([0-9a-f]{64})  ([^\s]+)\Z")
OWNER_RUNTIME_PATH = "system/add-ons/kernel/bus_managers/intel_memory_owner"


def require(condition, message):
	if not condition:
		raise ValueError(message)


def sha256(path):
	digest = hashlib.sha256()
	with Path(path).open("rb") as stream:
		for block in iter(lambda: stream.read(1024 * 1024), b""):
			digest.update(block)
	return digest.hexdigest()


def parse_manifest(path, expected_entries):
	entries = {}
	for number, line in enumerate(Path(path).read_text(encoding="utf-8").splitlines(), 1):
		match = MANIFEST_LINE.fullmatch(line)
		require(match is not None, f"malformed sha256sum entry at line {number}")
		digest, name = match.groups()
		posix_path = PurePosixPath(name)
		parts = posix_path.parts
		require(not posix_path.is_absolute() and ".." not in parts
			and "." not in parts and "\\" not in name
			and posix_path.as_posix() == name,
			f"unsafe runtime path at line {number}: {name!r}")
		require(name not in entries, f"duplicate runtime path: {name}")
		entries[name] = digest
	require(len(entries) == expected_entries,
		f"expected {expected_entries} runtime entries, found {len(entries)}")
	return entries


def verify_embedded_manifest(manifest_path, embedded_path, expected_entries):
	entries = parse_manifest(manifest_path, expected_entries)
	embedded = parse_manifest(embedded_path, expected_entries)
	require(embedded == entries and Path(manifest_path).read_bytes() == Path(embedded_path).read_bytes(),
		"embedded image runtime manifest differs")
	return entries


def _inside_root(root, relative):
	root = Path(root).resolve(strict=True)
	path = (root / relative).resolve(strict=True)
	try:
		path.relative_to(root)
	except ValueError as exc:
		raise ValueError(f"runtime path escapes extraction root: {relative}") from exc
	mode = path.stat().st_mode
	require(stat.S_ISREG(mode), f"runtime entry is not a regular file: {relative}")
	return path


def verify_runtime(entries, package_root, direct_root):
	for name, expected in entries.items():
		if name.startswith("system/") and not name.startswith("system/settings/"):
			path = _inside_root(package_root, name[len("system/"):])
		else:
			path = _inside_root(direct_root, name)
		observed = sha256(path)
		require(observed == expected,
			f"runtime SHA mismatch: {name}: expected {expected}, got {observed}")
	return len(entries)


def verify_direct_inputs(entries, specifications):
	verified = {}
	for specification in specifications:
		require("=" in specification,
			"direct input must be RUNTIME_PATH=FILE")
		name, raw_path = specification.split("=", 1)
		require(name in entries, f"direct input path is not in manifest: {name}")
		path = Path(raw_path)
		info = path.lstat()
		require(stat.S_ISREG(info.st_mode),
			f"direct input is not a regular non-symlink file: {path}")
		observed = sha256(path)
		require(observed == entries[name],
			f"direct input does not match runtime entry {name}")
		require(name not in verified, f"duplicate direct input mapping: {name}")
		verified[name] = {"path": str(path.resolve()), "sha256": observed}
	return verified


def _iter_regular_files(root):
	root = Path(root)
	for directory, dirnames, filenames in os.walk(root, followlinks=False):
		dirnames[:] = [name for name in dirnames
			if not (Path(directory) / name).is_symlink()]
		for name in filenames:
			path = Path(directory) / name
			try:
				info = path.lstat()
			except OSError:
				continue
			if stat.S_ISREG(info.st_mode):
				yield path, info.st_size


def find_images_by_digest(search_roots, expected_sha256, expected_size):
	matches = []
	seen = set()
	for root in search_roots:
		root = Path(root).resolve(strict=True)
		require(root.is_dir(), f"image search root is not a directory: {root}")
		for path, size in _iter_regular_files(root):
			if size != expected_size:
				continue
			resolved = path.resolve(strict=True)
			if resolved in seen:
				continue
			seen.add(resolved)
			if sha256(path) == expected_sha256:
				matches.append(str(path))
	require(matches, "no image in search roots matches the expected size and SHA-256")
	return sorted(matches)


def verify_readbacks(paths, expected_sha256, expected_size):
	verified = []
	for raw_path in paths:
		path = Path(raw_path)
		info = path.lstat()
		require(stat.S_ISREG(info.st_mode) and info.st_size == expected_size,
			f"image readback has wrong type or size: {path}")
		observed = sha256(path)
		require(observed == expected_sha256,
			f"image readback digest mismatch: {path}")
		verified.append({"path": str(path.resolve()), "size": info.st_size,
			"sha256": observed})
	return verified


def verify_metadata(path, expected_sha256, expected_entries):
	if path is None:
		return None
	metadata = json.loads(Path(path).read_text(encoding="utf-8"))
	require(isinstance(metadata, dict), "candidate metadata must be a JSON object")
	require(metadata.get("candidate_image_sha256") == expected_sha256,
		"candidate metadata image digest mismatch")
	require(type(metadata.get("runtime_entry_count")) is int
		and metadata["runtime_entry_count"] == expected_entries,
		"candidate metadata runtime entry count mismatch")
	if "audit" in metadata:
		require(isinstance(metadata["audit"], dict),
			"candidate metadata audit must be a JSON object")
		require(type(metadata["audit"].get("verified_runtime_entries")) is int
			and metadata["audit"]["verified_runtime_entries"] == expected_entries,
			"candidate metadata audit entry count mismatch")
	return {"path": str(Path(path).resolve()),
		"candidate_image_sha256": expected_sha256,
		"runtime_entry_count": expected_entries}


def main():
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("--manifest", type=Path, required=True,
		help="sha256sum-format runtime manifest")
	parser.add_argument("--embedded-manifest", type=Path, required=True,
		help="manifest extracted from the candidate image")
	parser.add_argument("--package-runtime-root", type=Path, required=True,
		help="merged extraction of runtime packages (paths below system/)")
	parser.add_argument("--direct-runtime-root", type=Path, required=True,
		help="image-extracted direct files (home/ and system/settings/)")
	parser.add_argument("--image-search-root", type=Path, action="append", required=True,
		help="search recursively for image by exact size and SHA; repeatable")
	parser.add_argument("--image-sha256", required=True)
	parser.add_argument("--image-size", type=int, required=True)
	parser.add_argument("--image-readback", type=Path, action="append", default=[],
		help="readback image copy to compare; repeatable")
	parser.add_argument("--direct-input", action="append", default=[],
		help="compare a direct build/input file as RUNTIME_PATH=FILE; repeatable")
	parser.add_argument("--candidate-metadata", type=Path,
		help="optional package-manifest JSON with candidate digest and entry count")
	parser.add_argument("--expected-entries", type=int, default=247)
	parser.add_argument("--manifest-sha256",
		help="optional expected SHA-256 of the exact manifest file")
	args = parser.parse_args()
	require(re.fullmatch(r"[0-9a-f]{64}", args.image_sha256) is not None,
		"invalid image SHA-256")
	manifest_bytes = args.manifest.read_bytes()
	manifest_sha256 = hashlib.sha256(manifest_bytes).hexdigest()
	if args.manifest_sha256 is not None:
		require(manifest_sha256 == args.manifest_sha256,
			"runtime manifest file SHA-256 mismatch")
	entries = verify_embedded_manifest(args.manifest, args.embedded_manifest,
		args.expected_entries)
	verified_entries = verify_runtime(entries, args.package_runtime_root,
		args.direct_runtime_root)
	direct_inputs = verify_direct_inputs(entries, args.direct_input)
	images = find_images_by_digest(args.image_search_root,
		args.image_sha256, args.image_size)
	readbacks = verify_readbacks(args.image_readback,
		args.image_sha256, args.image_size)
	metadata = verify_metadata(args.candidate_metadata,
		args.image_sha256, args.expected_entries)
	print(json.dumps({
		"status": "PASS",
		"image_identity": {"sha256": args.image_sha256,
			"size": args.image_size, "digest_matched_paths": images,
			"identity_basis": "exact content digest and size"},
		"manifest": {"sha256": manifest_sha256,
			"entries": verified_entries, "embedded_manifest_matches": True},
		"direct_inputs": direct_inputs,
		"image_readbacks": readbacks,
		"candidate_metadata": metadata,
		"scope": "artifact and extracted-byte verification; does not prove runtime loader mapping",
	}, indent=2))
	return 0


if __name__ == "__main__":
	try:
		sys.exit(main())
	except (OSError, ValueError, KeyError, json.JSONDecodeError) as exc:
		print(f"FAIL: {exc}", file=sys.stderr)
		sys.exit(1)
