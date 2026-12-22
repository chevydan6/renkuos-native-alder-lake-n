#!/usr/bin/env python3
"""Build and readback-verify a host-only RenkuMark package trial.

The V94 image and its package/runtime receipts are immutable inputs. The
result is deliberately labelled a packaging trial, not a hardware candidate.
No NanoKVM, device-selection, or installation actions are performed.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys

from verify_candidate_runtime_image import (
	OWNER_RUNTIME_PATH,
	find_images_by_digest,
	parse_manifest,
	sha256,
	verify_runtime,
	verify_embedded_manifest,
)


V94_IMAGE_SHA256 = "11226fc7e9697f351b5f19768623af732a9e38357e9ad27c60aabf8f3a1ecd64"
V94_IMAGE_SIZE = 1_921_055_744
V94_RUNTIME_MANIFEST_SHA256 = "1373b58bb94f622761e219335d31fb8df2bd44913845aaf2da58e219a79d5bb4"
V94_APP_SHA256 = "877da68036c128262353f734ba61fed864d469df5755e708d013584d71376c5e"
PLACEMENT_APP_SHA256 = "49369391f2144bbbc33189bb37870dad5e4a72c5b409222ca4cf05adaed7bab0"
PLACEMENT_APP_REVISION = "b780df39e50468a9dcd9426d909bc702216bc314"
V94_DISPLAY_SHA256 = "e5497393c7ae82ca07a6592ea3a9ac1bc02f2f302929aaf9589b1b8d740019fb"
V94_OWNER_SHA256 = "7c562f2a24ce9c079e7b120e844ad06d7b7807da19f1c203813a4762ce27ed82"
V94_SYSTEM_PACKAGE_SHA256 = "bc11193496e13cbe1ac1f208249dc3fea64cbf616b8ecee36407ad1ab19de0a2"
V94_MESA_PACKAGE_SHA256 = "6a6ea4b833aa52795ad847f822a04bbaaf17ceac6211d05963311db860455261"
V94_LOADER_PACKAGE_SHA256 = "01ccd4ca1526e5cb4be718acecfa387fda7156ef50f6eff6616b6e7f5323621d"

SYSTEM_PACKAGE_NAME = "haiku-r1~beta6_hrev60072_975_dirty-1-x86_64.hpkg"
MESA_PACKAGE_NAME = "mesa_anv.hpkg"
LOADER_PACKAGE_NAME = "vulkan_loader.hpkg"
VOLUME_OFFSET = 33_618_944
DISPLAY_PACKAGE_PATH = "add-ons/kernel/drivers/bin/intel_extreme"
DISPLAY_RUNTIME_PATH = "system/" + DISPLAY_PACKAGE_PATH
ACCELERANT_PACKAGE_PATH = "add-ons/accelerants/intel_extreme.accelerant"
ACCELERANT_RUNTIME_PATH = "system/" + ACCELERANT_PACKAGE_PATH
BASE_ACCELERANT_SHA256 = "879b3b6a9cd76995e01a1cf997a698230100061021a9d257388d12855da7d17e"
MESA_RUNTIME_PATH = "system/lib/libvulkan_intel.so"
APP_RUNTIME_PATH = "home/v73-app/renkumark"
LAUNCH_RUNTIME_PATH = "home/v91-suite.sh"
RECEIPT_RUNTIME_PATH = "home/v91-session-receipts.sh"
LIFECYCLE_HELPER_RUNTIME_PATH = "home/n100_lifecycle_transition"
KERNEL_SETTINGS_RUNTIME_PATH = "home/config/settings/kernel/drivers/kernel"
V94_KERNEL_SETTINGS_SHA256 = "2caa8947b6373f1cd86192b42dd821d9af6c5c1ed454518408663cb9713608f6"
PRIVATE_KERNEL_SETTINGS_SHA256 = "1dba42e0af9118916244aef13abb49eab68218ead9c39dfa6195f7d3327c36bb"
SUITE_SOURCES = Path("src/tests/add-ons/kernel/drivers/graphics")
LAUNCH_GUEST_PATH = "/myfs/home/v91-suite.sh"
RUNTIME_ALLOWLIST = {
	OWNER_RUNTIME_PATH,
	MESA_RUNTIME_PATH,
	LAUNCH_RUNTIME_PATH,
	RECEIPT_RUNTIME_PATH,
}
SYSTEM_PACKAGE_ALLOWLIST = {"add-ons/kernel/bus_managers/intel_memory_owner"}
MESA_PACKAGE_ALLOWLIST = {"lib/libvulkan_intel.so"}


def require(condition, message):
	if not condition:
		raise RuntimeError(message)


def stable_regular_sha256(path):
	path = Path(path)
	info_before = path.lstat()
	require(stat.S_ISREG(info_before.st_mode),
		f"input must be a regular non-symlink file: {path}")
	digest = sha256(path)
	info_after = path.lstat()
	require((info_before.st_dev, info_before.st_ino, info_before.st_size,
		info_before.st_mtime_ns, info_before.st_ctime_ns)
		== (info_after.st_dev, info_after.st_ino, info_after.st_size,
			info_after.st_mtime_ns, info_after.st_ctime_ns),
		f"input changed while hashing: {path}")
	return digest


def inventory(root):
	root = Path(root)
	result = {}
	for path in root.rglob("*"):
		info = path.lstat()
		relative = path.relative_to(root).as_posix()
		if stat.S_ISLNK(info.st_mode):
			result[relative] = {"type": "symlink", "target": os.readlink(path),
				"mode": stat.S_IMODE(info.st_mode)}
		elif stat.S_ISREG(info.st_mode):
			result[relative] = {"type": "file", "sha256": stable_regular_sha256(path),
				"bytes": info.st_size, "mode": stat.S_IMODE(info.st_mode)}
		elif stat.S_ISDIR(info.st_mode):
			result[relative] = {"type": "directory", "mode": stat.S_IMODE(info.st_mode)}
		else:
			raise RuntimeError(f"unsupported package entry: {path}")
	return result


def changed_paths(before, after):
	require(before.keys() == after.keys(), "package entry paths changed")
	return sorted(path for path in before if before[path] != after[path])


def validate_package_delta(before, after, allowlist, label, exact=None):
	delta = changed_paths(before, after)
	require(set(delta).issubset(set(allowlist)),
		f"{label} package delta is outside allowlist: {delta}")
	if exact is not None:
		require(delta == sorted(exact),
			f"{label} package delta does not match expected entries: {delta}")
	return delta


def validate_placement_app(path, *, readback=False):
	digest = stable_regular_sha256(path)
	mode = stat.S_IMODE(path.lstat().st_mode)
	require(digest == PLACEMENT_APP_SHA256 and mode & 0o111
		and (not readback or mode == 0o755),
		f"unexpected placement app identity or mode: {path}")
	return digest


def validate_accelerant(path):
	digest = stable_regular_sha256(path)
	data = path.read_bytes()
	require(hashlib.sha256(data).hexdigest() == digest
		and data.startswith(b"\x7fELF\x02\x01\x01")
		and data[16:20] == b"\x03\x00\x3e\x00"
		and b"get_accelerant_hook\0" in data
		and b"ADL HDMI native: selected TC2 pipe1" in data
		and b"ADL HDMI native: fallback reason=" in data
		and digest != BASE_ACCELERANT_SHA256,
		"expected a changed x86-64 intel_extreme accelerant ELF")
	return digest


def validate_display_input(path):
	digest = stable_regular_sha256(path)
	data = path.read_bytes()
	require(hashlib.sha256(data).hexdigest() == digest
		and data.startswith(b"\x7fELF\x02\x01\x01")
		and data[16:20] == b"\x03\x00\x3e\x00"
		and all(marker in data for marker in (b"intel_extreme", b"init_hardware\0",
			b"publish_devices\0", b"find_device\0")),
		"expected an x86-64 intel_extreme driver ELF")
	require(digest != V94_DISPLAY_SHA256, "display ELF is unchanged from V94")
	return digest


def stage_module(source, target, expected, epoch):
	target.parent.mkdir(parents=True, exist_ok=True)
	shutil.copy2(source, target)
	target.chmod(0o755)
	if epoch is not None:
		os.utime(target, (int(epoch), int(epoch)))
	require(stable_regular_sha256(target) == expected,
		f"staged module differs from explicit input: {source}")


def verify_display(tree, expected, relative=DISPLAY_PACKAGE_PATH):
	path = tree / relative
	digest = stable_regular_sha256(path)
	require(digest == expected and stat.S_IMODE(path.stat().st_mode) == 0o755,
		f"display module identity or mode mismatch: {path}")
	return digest


def stage_private_kernel_settings(template, output):
	require(stable_regular_sha256(template) == V94_KERNEL_SETTINGS_SHA256,
		"template differs from the retained V94 kernel settings")
	original = template.read_bytes()
	output.write_bytes(original.replace(b"#serial_debug_output false\n",
		b"serial_debug_output false\n", 1))
	output.chmod(0o664)
	require(stable_regular_sha256(output) == PRIVATE_KERNEL_SETTINGS_SHA256,
		"unexpected private kernel settings")


def validate_runtime_delta(before, after, lifecycle_helper_sha256=None, *,
		private_syslog_only=False, display_sha256=None, placement_app_sha256=None,
		accelerant_sha256=None):
	added = {}
	if lifecycle_helper_sha256 is not None:
		require(re.fullmatch(r"[0-9a-f]{64}", lifecycle_helper_sha256) is not None,
			"invalid lifecycle helper SHA-256")
		added[LIFECYCLE_HELPER_RUNTIME_PATH] = lifecycle_helper_sha256
	if private_syslog_only:
		require(lifecycle_helper_sha256 is not None, "missing private lifecycle helper")
		added[KERNEL_SETTINGS_RUNTIME_PATH] = PRIVATE_KERNEL_SETTINGS_SHA256
	if accelerant_sha256 is not None:
		require(private_syslog_only and display_sha256 and placement_app_sha256
			and re.fullmatch(r"[0-9a-f]{64}", accelerant_sha256)
			and accelerant_sha256 != BASE_ACCELERANT_SHA256,
			"invalid private accelerant configuration")
		added[ACCELERANT_RUNTIME_PATH] = accelerant_sha256
	if private_syslog_only:
		require(list(after)[-len(added):] == list(added),
			"unexpected private runtime suffix")

	require(set(before).isdisjoint(added) and set(after) == set(before) | set(added),
		f"runtime manifest must add exactly {sorted(added)}" if added else
		"runtime manifest entry set/count changed")
	expected_count = 247 + len(added)
	require(len(after) == expected_count,
		f"runtime manifest must have {expected_count} entries")
	for path, digest in added.items():
		require(after[path] == digest,
			f"manifest row differs from verified input hash: {path}")
	delta = {path for path in before if before[path] != after[path]}
	allowed = set(RUNTIME_ALLOWLIST)
	if display_sha256 is not None:
		require(private_syslog_only and before.get(DISPLAY_RUNTIME_PATH) == V94_DISPLAY_SHA256,
			"display update requires the private trial and V94 display baseline")
		require(re.fullmatch(r"[0-9a-f]{64}", display_sha256) is not None
			and DISPLAY_RUNTIME_PATH in delta and after[DISPLAY_RUNTIME_PATH] == display_sha256,
			"display manifest row differs from requested replacement")
		allowed.add(DISPLAY_RUNTIME_PATH)
	if placement_app_sha256 is not None:
		require(private_syslog_only and before.get(APP_RUNTIME_PATH) == V94_APP_SHA256,
			"placement app requires a private trial and the V94 application baseline")
		require(placement_app_sha256 == PLACEMENT_APP_SHA256
			and APP_RUNTIME_PATH in delta and after[APP_RUNTIME_PATH] == placement_app_sha256,
			"placement app manifest row differs from the approved diagnostic")
		allowed.add(APP_RUNTIME_PATH)
	require(delta.issubset(allowed),
		f"runtime manifest changed paths outside allowlist: {sorted(delta)}")
	return sorted(delta | set(added))


def validate_lifecycle_helper(path):
	path = Path(path)
	digest = stable_regular_sha256(path)
	mode = stat.S_IMODE(path.lstat().st_mode)
	require(mode & 0o111 != 0,
		f"lifecycle helper input is not executable: {path}")
	return digest, mode


def runtime_delta_records(before, after, changed):
	records = []
	for path in sorted(changed):
		if path in before:
			records.append({"path": path, "change": "updated",
				"before_sha256": before[path], "after_sha256": after[path]})
		else:
			records.append({"path": path, "change": "added",
				"after_sha256": after[path]})
	return records


def packaging_environment(epoch, *, filesystem=False):
	env = os.environ.copy()
	env.pop("FSSH_SOURCE_DATE_EPOCH", None)
	if epoch is not None:
		require(re.fullmatch("[0-9]{1,10}", epoch) is not None
			and int(epoch) <= 0xffffffff, "invalid packaging epoch")
		env["SOURCE_DATE_EPOCH"] = epoch
		if filesystem:
			env["FSSH_SOURCE_DATE_EPOCH"] = epoch
	return env


def run(command, log, cwd=None, env=None):
	with Path(log).open("w") as output:
		subprocess.run(list(map(str, command)), cwd=cwd, env=env,
			stdout=output, stderr=subprocess.STDOUT, check=True)


def package_extract(package_tool, package, target, log):
	target = Path(target)
	target.mkdir(parents=True, exist_ok=True)
	run([package_tool, "extract", "-C", target, package], log)


def bfs(bfs_tool, image, commands, output_dir, name, epoch=None):
	output_dir = Path(output_dir)
	require(not any(char.isspace() for char in str(output_dir.resolve())),
		"BFS extraction directory cannot contain whitespace")
	script = output_dir / f"{name}.bfs"
	log = output_dir / f"{name}.log"
	script.write_text("\n".join([*commands, "quit"]) + "\n")
	with script.open() as source, log.open("w") as output:
		result = subprocess.run([str(bfs_tool), "--start-offset",
			str(VOLUME_OFFSET), str(image)], stdin=source, stdout=output,
			stderr=subprocess.STDOUT, env=packaging_environment(epoch, filesystem=True))
	transcript = log.read_text(errors="replace")
	if epoch is not None:
		require(f"Filesystem image epoch {epoch}" in transcript.splitlines(),
			"BFS shell did not confirm the requested image epoch")
	busy = "Error: Unmounting FS failed: Device or resource busy"
	errors = [line for line in transcript.splitlines()
		if "Error:" in line and busy not in line]
	require(not errors, f"BFS operation error(s): {errors}")
	require(result.returncode == 0 or busy in transcript,
		f"BFS failed with status {result.returncode}")


def merge_package_trees(roots, output_root):
	output_root = Path(output_root)
	for source_root in roots:
		for source in Path(source_root).rglob("*"):
			if not source.is_file() and not source.is_symlink():
				continue
			relative = source.relative_to(source_root)
			destination = output_root / relative
			if destination.exists() or destination.is_symlink():
				destination.unlink()
			destination.parent.mkdir(parents=True, exist_ok=True)
			if source.is_symlink():
				destination.symlink_to(os.readlink(source))
			else:
				shutil.copy2(source, destination)
	return output_root


def _source_metadata(source_tree, source_revision):
	resolved = subprocess.check_output(["git", "-C", str(source_tree),
		"rev-parse", f"{source_revision}^{{commit}}"], text=True).strip()
	require(resolved == source_revision and re.fullmatch(r"[0-9a-f]{40}", resolved),
		"source revision must be a full canonical commit hash")
	head = subprocess.check_output(["git", "-C", str(source_tree),
		"rev-parse", "HEAD"], text=True).strip()
	require(head == resolved, "source input differs from checked-out revision")
	status = subprocess.check_output(["git", "-C", str(source_tree),
		"status", "--porcelain"], text=True)
	require(not status.strip(), "packaging requires a clean source checkout")
	return {"source_revision": resolved, "source_tree_clean": True}


def _runtime_lines(paths, base_entries, updates):
	lines = []
	for path in paths:
		digest = updates[path] if path in updates else base_entries[path]
		lines.append(f"{digest}  {path}\n")
	return "".join(lines)


def _copy_command(source, guest_path):
	return f"cp :{source} {guest_path}"


def main():
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("--base-artifacts", type=Path, required=True,
		help="retained V94 package verification directory")
	parser.add_argument("--owner-elf", type=Path, required=True,
		help="explicit Haiku owner module input")
	parser.add_argument("--accelerant-elf", type=Path,
		help="install the private clone timing accelerant after kernel settings")
	parser.add_argument("--display-elf", type=Path,
		help="replace intel_extreme in a private syslog-only trial")
	parser.add_argument("--placement-app", type=Path,
		help="install the pinned RenkuMark worker placement diagnostic in a private trial")
	parser.add_argument("--mesa-package", type=Path, required=True,
		help="explicit complete mesa_anv.hpkg input")
	parser.add_argument("--launch-script", type=Path, required=True,
		help="explicit suite script installed as /boot/home/v91-suite.sh")
	parser.add_argument("--lifecycle-helper", type=Path,
		help="optional executable installed as /boot/home/n100_lifecycle_transition")
	parser.add_argument("--private-syslog-only", action="store_true",
		help="disable serial debug duplication in the private trial (requires --lifecycle-helper)")
	parser.add_argument("--source-tree", type=Path, required=True)
	parser.add_argument("--source-revision", required=True)
	parser.add_argument("--repo", type=Path, required=True,
		help="repository with Linux package and BFS tools")
	parser.add_argument("--output", type=Path, required=True,
		help="new output directory outside the source project")
	parser.add_argument("--package-tool", type=Path)
	parser.add_argument("--bfs-tool", type=Path)
	parser.add_argument("--source-date-epoch",
		help="fixed Unix timestamp for the owner package and offline BFS install")
	args = parser.parse_args()
	if args.private_syslog_only and not args.lifecycle_helper:
		parser.error("--private-syslog-only requires --lifecycle-helper")
	if args.display_elf and not args.private_syslog_only:
		parser.error("--display-elf requires --private-syslog-only")
	if args.placement_app and not args.private_syslog_only:
		parser.error("--placement-app requires --private-syslog-only and --lifecycle-helper")
	if args.accelerant_elf and not (args.display_elf and args.placement_app):
		parser.error("--accelerant-elf requires private display and placement inputs")
	accelerant = args.accelerant_elf.absolute() if args.accelerant_elf else None
	accel_sha = validate_accelerant(accelerant) if accelerant is not None else None
	epoch = args.source_date_epoch
	package_env = packaging_environment(epoch)

	base = args.base_artifacts.resolve(strict=True)
	owner = args.owner_elf.resolve(strict=True)
	display = args.display_elf.absolute() if args.display_elf else None
	display_sha = validate_display_input(display) if display is not None else None
	app = args.placement_app.absolute() if args.placement_app else None
	app_sha = validate_placement_app(app) if app is not None else None
	mesa_input = args.mesa_package.resolve(strict=True)
	launch = args.launch_script.resolve(strict=True)
	helper = args.lifecycle_helper.absolute() if args.lifecycle_helper else None
	repo = args.repo.resolve(strict=True)
	output = args.output.resolve()
	require(not output.exists(), f"output already exists; refusing overwrite: {output}")
	build_root = Path("/mnt/AI_Drive/.codex-build/renkumark-vnext").resolve(strict=True)
	require(output.is_relative_to(build_root),
		"output must be under /mnt/AI_Drive/.codex-build/renkumark-vnext")
	for path, label in ((owner, "owner ELF"), (mesa_input, "Mesa package"),
			(launch, "launch script")):
		stable_regular_sha256(path)
	package_tool = args.package_tool or (repo / "generated/objects/linux/x86_64/release/tools/package/package")
	bfs_tool = args.bfs_tool or (repo / "generated/objects/linux/x86_64/release/tools/bfs_shell/bfs_shell")
	require(package_tool.is_file() and bfs_tool.is_file(),
		"host package tool or BFS shell is missing")

	package_manifest_path = base / "package-manifest.json"
	package_manifest = json.loads(package_manifest_path.read_text())
	require(package_manifest.get("candidate_image_sha256") == V94_IMAGE_SHA256
		and package_manifest.get("runtime_entry_count") == 247,
		"retained package metadata does not identify the V94 247-entry baseline")
	base_image = base / package_manifest["candidate_image"]
	base_image_sha = stable_regular_sha256(base_image)
	require(base_image.stat().st_size == V94_IMAGE_SIZE
		and base_image_sha == V94_IMAGE_SHA256,
		"retained image is not the digest-identified V94 pristine baseline")
	readback = base / "readback.img"
	require(stable_regular_sha256(readback) == V94_IMAGE_SHA256,
		"retained V94 raw readback differs from pristine image")
	image_matches = find_images_by_digest([base], V94_IMAGE_SHA256, V94_IMAGE_SIZE)
	require(str(base_image) in image_matches,
		"package metadata image path is not among digest-matched V94 images")

	base_system = base / "system.hpkg"
	base_mesa = base / "verify/mesa_anv.hpkg"
	base_loader = base / "verify/vulkan_loader.hpkg"
	base_runtime = base / "runtime.sha256"
	base_map = parse_manifest(base_runtime, 247)
	base_runtime_sha = stable_regular_sha256(base_runtime)
	require(base_runtime_sha == V94_RUNTIME_MANIFEST_SHA256,
		"V94 runtime manifest digest mismatch")
	require(base_map[OWNER_RUNTIME_PATH] == V94_OWNER_SHA256,
		"V94 owner manifest entry mismatch")
	base_system_sha = stable_regular_sha256(base_system)
	base_mesa_sha = stable_regular_sha256(base_mesa)
	base_loader_sha = stable_regular_sha256(base_loader)
	require(base_system_sha == V94_SYSTEM_PACKAGE_SHA256
		and base_mesa_sha == V94_MESA_PACKAGE_SHA256
		and base_loader_sha == V94_LOADER_PACKAGE_SHA256,
		"retained V94 package input hash mismatch")
	for key, actual in (("system_package_sha256", base_system_sha),
		("unchanged_mesa_anv_package_sha256", base_mesa_sha),
		("unchanged_vulkan_loader_package_sha256", base_loader_sha)):
		require(package_manifest.get(key) == actual,
			f"V94 package metadata hash mismatch: {key}")

	owner_sha = stable_regular_sha256(owner)
	launch_sha = stable_regular_sha256(launch)
	helper_sha = None
	helper_mode = None
	if helper is not None:
		helper_sha, helper_mode = validate_lifecycle_helper(helper)
	suite = args.source_tree.resolve(strict=True) / SUITE_SOURCES
	require(launch_sha == stable_regular_sha256(suite / "n100_renkumark_suite.sh"),
		"launch script differs from checked-out source")
	receipt = suite / "n100_session_receipts.sh"
	receipt_sha = stable_regular_sha256(receipt)
	mesa_input_sha = stable_regular_sha256(mesa_input)
	metadata = _source_metadata(args.source_tree.resolve(strict=True),
		args.source_revision)

	output.mkdir(parents=True)
	inputs = {
		"artifact_role": "host-package-trial-inputs",
		"source_date_epoch": epoch,
		"package_tool_sha256": stable_regular_sha256(package_tool),
		"bfs_tool_sha256": stable_regular_sha256(bfs_tool),
		"base_image": str(base_image), "base_image_sha256": base_image_sha,
		"base_runtime_manifest_sha256": base_runtime_sha,
		"base_system_package_sha256": base_system_sha,
		"base_mesa_anv_package_sha256": base_mesa_sha,
		"base_vulkan_loader_package_sha256": base_loader_sha,
		"owner_elf": str(owner), "owner_sha256": owner_sha,
		"mesa_anv_package": str(mesa_input), "mesa_anv_package_sha256": mesa_input_sha,
		"launch_script": str(launch), "launch_script_sha256": launch_sha,
		"session_receipts": str(receipt), "session_receipts_sha256": receipt_sha,
		**metadata,
	}
	if helper is not None:
		inputs.update({"lifecycle_helper": str(helper.resolve()),
			"lifecycle_helper_sha256": helper_sha,
			"lifecycle_helper_mode": oct(helper_mode)})
	if accelerant is not None:
		inputs.update({"accelerant_elf": str(accelerant), "accelerant_sha256": accel_sha,
			"accelerant_base_sha256": BASE_ACCELERANT_SHA256})
	if display is not None:
		inputs.update({"display_elf": str(display), "display_sha256": display_sha,
			"display_base_sha256": V94_DISPLAY_SHA256})
	if app is not None:
		inputs.update({"placement_app": str(app), "placement_app_sha256": app_sha,
			"placement_app_base_sha256": V94_APP_SHA256,
			"placement_app_revision": PLACEMENT_APP_REVISION})
		app_copy = output / "placement-app"
		stage_module(app, app_copy, app_sha, epoch)
	if args.private_syslog_only:
		template = args.source_tree.resolve(strict=True) / "data/settings/kernel/drivers/kernel"
		kernel_settings = output / "kernel"
		base_settings = output / "kernel.v94"
		stage_private_kernel_settings(template, kernel_settings)
		inputs.update({"private_syslog_only": True,
			"kernel_settings_template": str(template),
			"kernel_settings_base_sha256": V94_KERNEL_SETTINGS_SHA256,
			"kernel_settings_sha256": PRIVATE_KERNEL_SETTINGS_SHA256})
	(output / "inputs.json").write_text(json.dumps(inputs, indent=2) + "\n")
	helper_copy = None
	if helper is not None:
		helper_copy = output / "n100_lifecycle_transition"
		shutil.copy2(helper, helper_copy)
		require(stable_regular_sha256(helper_copy) == helper_sha
			and stat.S_IMODE(helper_copy.stat().st_mode) & 0o111 != 0,
			"staged lifecycle helper copy differs from explicit executable input")

	# Update only explicitly requested modules in one package operation.
	owner_relative = Path("add-ons/kernel/bus_managers/intel_memory_owner")
	package_work = output / "system.hpkg"
	shutil.copy2(base_system, package_work)
	overlay = output / "owner-overlay"
	system_paths = set(SYSTEM_PACKAGE_ALLOWLIST)
	stage_module(owner, overlay / owner_relative, owner_sha, epoch)
	if display is not None:
		stage_module(display, overlay / DISPLAY_PACKAGE_PATH, display_sha, epoch)
		system_paths.add(DISPLAY_PACKAGE_PATH)
	if accelerant is not None:
		stage_module(accelerant, overlay / ACCELERANT_PACKAGE_PATH, accel_sha, epoch)
		system_paths.add(ACCELERANT_PACKAGE_PATH)
	run([package_tool, "add", "-f", "-C", overlay, package_work,
		*sorted(system_paths)], output / "system-package-add.log", env=package_env)

	# Extract source and output packages and require the smallest package deltas.
	base_system_tree = output / "base-system-tree"
	new_system_tree = output / "new-system-tree"
	base_mesa_tree = output / "base-mesa-tree"
	new_mesa_tree = output / "new-mesa-tree"
	package_extract(package_tool, base_system, base_system_tree,
		output / "base-system-extract.log")
	package_extract(package_tool, package_work, new_system_tree,
		output / "new-system-extract.log")
	package_extract(package_tool, base_mesa, base_mesa_tree,
		output / "base-mesa-extract.log")
	shutil.copy2(mesa_input, output / MESA_PACKAGE_NAME)
	package_extract(package_tool, output / MESA_PACKAGE_NAME, new_mesa_tree,
		output / "new-mesa-extract.log")
	system_delta = validate_package_delta(inventory(base_system_tree),
		inventory(new_system_tree), system_paths, "system", system_paths)
	if display is not None:
		verify_display(base_system_tree, V94_DISPLAY_SHA256)
		verify_display(new_system_tree, display_sha)
	if accelerant is not None:
		verify_display(base_system_tree, BASE_ACCELERANT_SHA256, ACCELERANT_PACKAGE_PATH)
		verify_display(new_system_tree, accel_sha, ACCELERANT_PACKAGE_PATH)
	require(stable_regular_sha256(new_system_tree / owner_relative) == owner_sha,
		"owner package readback differs from explicit ELF input")
	mesa_delta = validate_package_delta(inventory(base_mesa_tree),
		inventory(new_mesa_tree), MESA_PACKAGE_ALLOWLIST, "Mesa")
	new_anv = new_mesa_tree / "lib/libvulkan_intel.so"
	require(new_anv.is_file(), "new Mesa package has no lib/libvulkan_intel.so")
	anv_sha = stable_regular_sha256(new_anv)
	base_anv_sha = base_map[MESA_RUNTIME_PATH]

	# Keep the V94 rows in place and append only explicitly requested entries.
	updates = {
		OWNER_RUNTIME_PATH: owner_sha,
		MESA_RUNTIME_PATH: anv_sha,
		LAUNCH_RUNTIME_PATH: launch_sha,
		RECEIPT_RUNTIME_PATH: receipt_sha,
	}
	if display is not None:
		updates[DISPLAY_RUNTIME_PATH] = display_sha
	if app is not None:
		updates[APP_RUNTIME_PATH] = app_sha
	require(set(updates).issubset(base_map),
		"V94 manifest is missing one or more packaging allowlist rows")
	runtime_paths = list(base_map)
	runtime_updates = dict(updates)
	if helper is not None:
		runtime_paths.append(LIFECYCLE_HELPER_RUNTIME_PATH)
		runtime_updates[LIFECYCLE_HELPER_RUNTIME_PATH] = helper_sha
	if args.private_syslog_only:
		runtime_paths.append(KERNEL_SETTINGS_RUNTIME_PATH)
		runtime_updates[KERNEL_SETTINGS_RUNTIME_PATH] = PRIVATE_KERNEL_SETTINGS_SHA256
	if accelerant is not None:
		runtime_paths.append(ACCELERANT_RUNTIME_PATH)
		runtime_updates[ACCELERANT_RUNTIME_PATH] = accel_sha
	runtime_text = _runtime_lines(runtime_paths, base_map, runtime_updates)
	runtime = output / "runtime.sha256"
	runtime.write_text(runtime_text)
	entry_count = len(runtime_paths)
	updated_map = parse_manifest(runtime, entry_count)
	changed_runtime_paths = validate_runtime_delta(base_map, updated_map, helper_sha,
		private_syslog_only=args.private_syslog_only, display_sha256=display_sha,
		placement_app_sha256=app_sha, accelerant_sha256=accel_sha)

	# Assemble a copy of the retained V94 pristine image; never edit the baseline.
	trial_image = output / "renkumark-n100-package-trial.img"
	run(["cp", "--reflink=auto", "--sparse=always", base_image, trial_image],
		output / "image-copy.log")
	require(stable_regular_sha256(trial_image) == V94_IMAGE_SHA256,
		"new image copy differs from retained V94 image")
	commands = [
		f"rm /myfs/system/packages/{SYSTEM_PACKAGE_NAME}",
		f"cp :{package_work} /myfs/system/packages/{SYSTEM_PACKAGE_NAME}",
		f"rm /myfs/system/packages/{MESA_PACKAGE_NAME}",
		f"cp :{output / MESA_PACKAGE_NAME} /myfs/system/packages/{MESA_PACKAGE_NAME}",
		f"cp :{runtime} /myfs/home/v91-runtime.sha256",
		_copy_command(launch, LAUNCH_GUEST_PATH),
		_copy_command(receipt, "/myfs/" + RECEIPT_RUNTIME_PATH),
	]
	if helper is not None:
		commands.append(_copy_command(helper_copy,
			"/myfs/" + LIFECYCLE_HELPER_RUNTIME_PATH))
	if args.private_syslog_only:
		guest_settings = "/myfs/" + KERNEL_SETTINGS_RUNTIME_PATH
		commands.append(f"cp {guest_settings} :{base_settings}")
		commands.append(_copy_command(kernel_settings, guest_settings))
	if app is not None:
		commands.append(_copy_command(app_copy, "/myfs/" + APP_RUNTIME_PATH))
	commands.append("sync")
	bfs(bfs_tool, trial_image, commands, output, "install-trial", epoch)
	if args.private_syslog_only:
		require(stable_regular_sha256(base_settings) == V94_KERNEL_SETTINGS_SHA256,
			"V94 image kernel settings differ from the verified template")
	trial_sha = stable_regular_sha256(trial_image)

	# Preserve a raw readback and audit only a separate copy, since BFS mount/unmount
	# can alter filesystem bookkeeping even when no requested files change.
	trial_readback = output / "readback.img"
	run(["cp", "--reflink=auto", "--sparse=always", trial_image, trial_readback],
		output / "readback-copy.log")
	readback_sha = stable_regular_sha256(trial_readback)
	require(readback_sha == trial_sha, "raw trial image readback differs")
	audit_image = output / "audit-source.img"
	run(["cp", "--reflink=auto", "--sparse=always", trial_readback, audit_image],
		output / "audit-copy.log")
	require(stable_regular_sha256(audit_image) == readback_sha,
		"audit image copy differs before BFS inspection")

	verify_dir = output / "verify"
	verify_dir.mkdir()
	extracted_system = verify_dir / "system.hpkg"
	extracted_mesa = verify_dir / MESA_PACKAGE_NAME
	extracted_loader = verify_dir / LOADER_PACKAGE_NAME
	extracted_manifest = verify_dir / "runtime.sha256"
	copy_commands = [
		f"cp /myfs/system/packages/{SYSTEM_PACKAGE_NAME} :{extracted_system}",
		f"cp /myfs/system/packages/{MESA_PACKAGE_NAME} :{extracted_mesa}",
		f"cp /myfs/system/packages/{LOADER_PACKAGE_NAME} :{extracted_loader}",
		f"cp /myfs/home/v91-runtime.sha256 :{extracted_manifest}",
	]
	for name in updated_map:
		if name.startswith("system/") and not name.startswith("system/settings/"):
			continue
		host_path = verify_dir / "guest" / name
		host_path.parent.mkdir(parents=True, exist_ok=True)
		copy_commands.append(f"cp /myfs/{name} :{host_path}")
	bfs(bfs_tool, audit_image, copy_commands, output, "readback-extract")
	require(verify_embedded_manifest(runtime, extracted_manifest, entry_count) == updated_map,
		f"embedded trial manifest differs from expected {entry_count} rows")

	for actual, expected, label in (
		(extracted_system, stable_regular_sha256(package_work), "system package"),
		(extracted_mesa, mesa_input_sha, "Mesa ANV package"),
		(extracted_loader, base_loader_sha, "Vulkan loader package"),
	):
		require(stable_regular_sha256(actual) == expected,
			f"image-extracted {label} differs from exact input")

	package_trees = []
	for name, archive in (("system-tree", extracted_system),
		("mesa-tree", extracted_mesa), ("loader-tree", extracted_loader)):
		target = verify_dir / name
		package_extract(package_tool, archive, target, output / f"verify-{name}.log")
		package_trees.append(target)
	merged = merge_package_trees(package_trees, verify_dir / "runtime-system")
	verified_count = verify_runtime(updated_map, merged, verify_dir / "guest")
	require(verified_count == entry_count,
		f"not all {entry_count} trial runtime entries verified")
	if accelerant is not None:
		for tree in (verify_dir / "system-tree", merged):
			accel_readback = verify_display(tree, accel_sha, ACCELERANT_PACKAGE_PATH)
		require(stable_regular_sha256(accelerant) == updated_map[ACCELERANT_RUNTIME_PATH],
			"explicit accelerant ELF input changed during packaging")
	if display is not None:
		display_readback_sha = verify_display(verify_dir / "system-tree", display_sha)
		verify_display(merged, display_sha)
		require(stable_regular_sha256(display) == updated_map[DISPLAY_RUNTIME_PATH],
			"explicit display ELF input changed during packaging")
	if app is not None:
		extracted_app = verify_dir / "guest" / APP_RUNTIME_PATH
		app_readback_sha = validate_placement_app(extracted_app, readback=True)
		require(app_readback_sha == updated_map[APP_RUNTIME_PATH]
			== validate_placement_app(app_copy, readback=True) == validate_placement_app(app),
			"placement app differs between input, staging, manifest and image")
	if helper is not None:
		extracted_helper = verify_dir / "guest" / LIFECYCLE_HELPER_RUNTIME_PATH
		require(stable_regular_sha256(extracted_helper) == helper_sha,
			"image-extracted lifecycle helper differs from explicit input")
		require(stat.S_IMODE(extracted_helper.stat().st_mode) & 0o111 != 0,
			"image-extracted lifecycle helper is not executable")
	for name, path in ((OWNER_RUNTIME_PATH, new_system_tree / owner_relative),
		(MESA_RUNTIME_PATH, new_anv), (LAUNCH_RUNTIME_PATH, launch),
		(RECEIPT_RUNTIME_PATH, receipt)):
		require(stable_regular_sha256(path) == updated_map[name],
			f"direct input/readback hash mismatch: {name}")

	# The trial image stays byte-identical during separate audit extraction.
	require(stable_regular_sha256(trial_image) == trial_sha,
		"trial image changed during readback verification")
	require(stable_regular_sha256(trial_readback) == readback_sha,
		"raw readback changed during separate audit")
	for original, expected, label in (
		(base_image, V94_IMAGE_SHA256, "V94 image"),
		(base_system, V94_SYSTEM_PACKAGE_SHA256, "V94 system package"),
		(base_mesa, V94_MESA_PACKAGE_SHA256, "V94 Mesa package"),
		(base_loader, V94_LOADER_PACKAGE_SHA256, "V94 loader package"),
	):
		require(stable_regular_sha256(original) == expected,
			f"protected {label} changed during packaging")
	for path, expected, label in ((owner, owner_sha, "owner ELF"),
		(mesa_input, mesa_input_sha, "Mesa package input"),
		(launch, launch_sha, "launch script"), (receipt, receipt_sha, "session receipts")):
		require(stable_regular_sha256(path) == expected,
			f"explicit {label} input changed during packaging")
	if helper is not None:
		current_helper_sha, current_helper_mode = validate_lifecycle_helper(helper)
		require(current_helper_sha == helper_sha and current_helper_mode == helper_mode,
			"explicit lifecycle helper input changed during packaging")

	require(metadata == _source_metadata(args.source_tree.resolve(strict=True),
		args.source_revision), "source revision changed during packaging")
	manifest = {
		"artifact_role": "host-packaging-trial",
		"qualification_status": "not-qualified",
		"physical_deployment": False,
		"source_revision": metadata["source_revision"],
		"source_tree_clean": metadata["source_tree_clean"],
		"base_v94_image_sha256": V94_IMAGE_SHA256,
		"trial_image": trial_image.name,
		"trial_image_sha256": trial_sha,
		"readback_image_sha256": readback_sha,
		"base_runtime_manifest_sha256": V94_RUNTIME_MANIFEST_SHA256,
		"runtime_manifest_sha256": stable_regular_sha256(runtime),
		"runtime_entry_count": len(updated_map),
		"changed_runtime_paths": changed_runtime_paths,
		"allowlisted_runtime_paths": sorted(runtime_updates),
		"system_package_changed_paths": system_delta,
		"mesa_package_changed_paths": mesa_delta,
		"package_sha256": {
			"system": stable_regular_sha256(package_work),
			"mesa_anv": mesa_input_sha,
			"vulkan_loader": base_loader_sha,
		},
		"input_sha256": {
			"owner_elf": owner_sha,
			"mesa_anv_package": mesa_input_sha,
			"launch_script": launch_sha,
			"session_receipts": receipt_sha,
		},
		"audit": {"verified_runtime_entries": verified_count,
			"audit_image_sha256_after_bfs": stable_regular_sha256(audit_image),
			"audit_image_is_not_pristine": True},
	}
	if helper is not None:
		helper_readback_sha = stable_regular_sha256(extracted_helper)
		helper_readback_executable = stat.S_IMODE(
			extracted_helper.stat().st_mode) & 0o111 != 0
		manifest["lifecycle_helper_runtime_path"] = LIFECYCLE_HELPER_RUNTIME_PATH
		manifest["input_sha256"]["lifecycle_helper"] = helper_sha
		manifest["lifecycle_helper_mode"] = oct(helper_mode)
		manifest["lifecycle_helper_readback_sha256"] = helper_readback_sha
		manifest["lifecycle_helper_readback_executable"] = helper_readback_executable
		manifest["runtime_delta"] = runtime_delta_records(base_map,
			updated_map, changed_runtime_paths)
	if display is not None:
		manifest.update({"display_runtime_path": DISPLAY_RUNTIME_PATH,
			"display_base_sha256": V94_DISPLAY_SHA256,
			"display_readback_sha256": display_readback_sha})
		manifest["input_sha256"]["display_elf"] = display_sha
	if accelerant is not None:
		manifest.update({"accelerant_runtime_path": ACCELERANT_RUNTIME_PATH,
			"accelerant_base_sha256": BASE_ACCELERANT_SHA256,
			"accelerant_readback_sha256": accel_readback})
		manifest["input_sha256"]["accelerant_elf"] = accel_sha
	if app is not None:
		manifest.update({"placement_app_runtime_path": APP_RUNTIME_PATH,
			"placement_app_revision": PLACEMENT_APP_REVISION,
			"placement_app_base_sha256": V94_APP_SHA256,
			"placement_app_readback_sha256": app_readback_sha,
			"placement_app_readback_mode": oct(stat.S_IMODE(extracted_app.stat().st_mode))})
		manifest["input_sha256"]["placement_app"] = app_sha
	if args.private_syslog_only:
		extracted = verify_dir / "guest" / KERNEL_SETTINGS_RUNTIME_PATH
		readback_settings_sha = stable_regular_sha256(extracted)
		require(readback_settings_sha == stable_regular_sha256(kernel_settings)
			== PRIVATE_KERNEL_SETTINGS_SHA256,
			"image-extracted kernel settings differ from staged input")
		manifest.update({"private_syslog_only": True,
			"kernel_settings_runtime_path": KERNEL_SETTINGS_RUNTIME_PATH,
			"kernel_settings_base_sha256": V94_KERNEL_SETTINGS_SHA256,
			"kernel_settings_readback_sha256": readback_settings_sha})
		manifest["input_sha256"]["kernel_settings"] = PRIVATE_KERNEL_SETTINGS_SHA256
	(output / "package-trial-manifest.json").write_text(
		json.dumps(manifest, indent=2) + "\n")
	(output / "trial-image.sha256").write_text(
		f"{trial_sha}  {trial_image.name}\n")
	(output / "trial-result.json").write_text(json.dumps({
		"status": "PASS", "artifact_role": "host-packaging-trial",
		"trial_image_sha256": trial_sha, "readback_image_sha256": readback_sha,
		"runtime_entries_verified": verified_count,
		"changed_runtime_paths": changed_runtime_paths,
		"qualification_status": "not-qualified",
	}, indent=2) + "\n")
	print(json.dumps(manifest, indent=2))
	return 0


if __name__ == "__main__":
	try:
		sys.exit(main())
	except (OSError, subprocess.CalledProcessError, RuntimeError, KeyError,
			ValueError, json.JSONDecodeError) as exc:
		print(f"ERROR: {exc}", file=sys.stderr)
		sys.exit(2)
