import contextlib
import importlib.util
import io
import hashlib
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch


SCRIPT = Path(__file__).resolve().parents[1] / "tools/package_renkumark_host_trial.py"
sys.path.insert(0, str(SCRIPT.parent))
SPEC = importlib.util.spec_from_file_location("package_renkumark_host_trial", SCRIPT)
PACKAGE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(PACKAGE)


class PackageTrialPolicyTest(unittest.TestCase):
	def test_timestamp_is_local_to_packaging_steps(self):
		for bad in ("", " 1", "-1", "2s", "4294967296", "2.5", "3\n"):
			with self.assertRaisesRegex(RuntimeError, "invalid packaging epoch"):
				PACKAGE.packaging_environment(bad)
		with patch.dict("os.environ", {"FSSH_SOURCE_DATE_EPOCH": "123"}):
			for epoch in ("0", "1797074686", "4294967295"):
				pkg = PACKAGE.packaging_environment(epoch)
				self.assertEqual(pkg["SOURCE_DATE_EPOCH"], epoch)
				self.assertNotIn("FSSH_SOURCE_DATE_EPOCH", pkg)
				install = PACKAGE.packaging_environment(epoch, filesystem=True)
				self.assertEqual(install["FSSH_SOURCE_DATE_EPOCH"], epoch)
			self.assertNotIn("FSSH_SOURCE_DATE_EPOCH",
				PACKAGE.packaging_environment(None, filesystem=True))

	def test_old_shell_cannot_claim_reproducible_install(self):
		with tempfile.TemporaryDirectory() as folder:
			with self.assertRaisesRegex(RuntimeError, "did not confirm"):
				PACKAGE.bfs("/bin/true", "unused", [], folder, "test", "123")

	@patch("subprocess.check_output")
	def test_source_revision_must_be_checked_out(self, command):
		claimed = "a" * 40
		command.side_effect = [claimed, "b" * 40, ""]
		with self.assertRaisesRegex(RuntimeError, "checked-out revision"):
			PACKAGE._source_metadata(SCRIPT.parent, claimed)

	@patch("subprocess.check_output")
	def test_dirty_checkout_cannot_establish_trial_identity(self, command):
		claimed = "a" * 40
		command.side_effect = [claimed, claimed, " M source.cpp"]
		with self.assertRaisesRegex(RuntimeError, "clean source"):
			PACKAGE._source_metadata(SCRIPT.parent, claimed)

	def test_manifest_update_preserves_247_paths_and_allowlist(self):
		base = {f"home/{index:03}.dat": "0" * 64 for index in range(243)}
		base.update({
			PACKAGE.OWNER_RUNTIME_PATH: "1" * 64,
			PACKAGE.MESA_RUNTIME_PATH: "2" * 64,
			PACKAGE.LAUNCH_RUNTIME_PATH: "3" * 64,
			PACKAGE.RECEIPT_RUNTIME_PATH: "7" * 64,
		})
		updated = dict(base)
		updated[PACKAGE.OWNER_RUNTIME_PATH] = "4" * 64
		updated[PACKAGE.LAUNCH_RUNTIME_PATH] = "5" * 64
		self.assertEqual(len(updated), 247)
		self.assertEqual(PACKAGE.validate_runtime_delta(base, updated),
			sorted([PACKAGE.OWNER_RUNTIME_PATH, PACKAGE.LAUNCH_RUNTIME_PATH]))
		updated[PACKAGE.RECEIPT_RUNTIME_PATH] = "8" * 64
		self.assertIn("home/v91-session-receipts.sh",
			PACKAGE.validate_runtime_delta(base, updated))
		updated["home/001.dat"] = "6" * 64
		with self.assertRaisesRegex(RuntimeError, "outside allowlist"):
			PACKAGE.validate_runtime_delta(base, updated)

	def test_rejects_runtime_entry_addition_or_removal(self):
		base = {f"home/{index:03}.dat": "0" * 64 for index in range(247)}
		updated = dict(base)
		del updated["home/000.dat"]
		with self.assertRaisesRegex(RuntimeError, "entry set/count changed"):
			PACKAGE.validate_runtime_delta(base, updated)

	def test_optional_helper_adds_exact_verified_248th_row(self):
		base = {f"home/{index:03}.dat": "0" * 64 for index in range(243)}
		base.update({
			PACKAGE.OWNER_RUNTIME_PATH: "1" * 64,
			PACKAGE.MESA_RUNTIME_PATH: "2" * 64,
			PACKAGE.LAUNCH_RUNTIME_PATH: "3" * 64,
			PACKAGE.RECEIPT_RUNTIME_PATH: "7" * 64,
		})
		helper_sha = "a" * 64
		updated = dict(base)
		updated[PACKAGE.OWNER_RUNTIME_PATH] = "4" * 64
		updated[PACKAGE.LIFECYCLE_HELPER_RUNTIME_PATH] = helper_sha
		self.assertEqual(len(updated), 248)
		lines = PACKAGE._runtime_lines(list(base) +
			[PACKAGE.LIFECYCLE_HELPER_RUNTIME_PATH], base,
			{PACKAGE.LIFECYCLE_HELPER_RUNTIME_PATH: helper_sha})
		self.assertTrue(lines.endswith(
			f"{helper_sha}  {PACKAGE.LIFECYCLE_HELPER_RUNTIME_PATH}\n"))
		self.assertEqual(PACKAGE.validate_runtime_delta(base, updated, helper_sha),
			sorted([PACKAGE.OWNER_RUNTIME_PATH,
				PACKAGE.LIFECYCLE_HELPER_RUNTIME_PATH]))
		records = PACKAGE.runtime_delta_records(base, updated,
			PACKAGE.validate_runtime_delta(base, updated, helper_sha))
		helper_record = next(record for record in records
			if record["path"] == PACKAGE.LIFECYCLE_HELPER_RUNTIME_PATH)
		self.assertEqual(helper_record, {"path": PACKAGE.LIFECYCLE_HELPER_RUNTIME_PATH,
			"change": "added", "after_sha256": helper_sha})

	def test_optional_helper_rejects_wrong_hash_and_extra_manifest_row(self):
		base = {f"home/{index:03}.dat": "0" * 64 for index in range(243)}
		base.update({
			PACKAGE.OWNER_RUNTIME_PATH: "1" * 64,
			PACKAGE.MESA_RUNTIME_PATH: "2" * 64,
			PACKAGE.LAUNCH_RUNTIME_PATH: "3" * 64,
			PACKAGE.RECEIPT_RUNTIME_PATH: "7" * 64,
		})
		updated = dict(base)
		updated[PACKAGE.LIFECYCLE_HELPER_RUNTIME_PATH] = "b" * 64
		with self.assertRaisesRegex(RuntimeError, "row differs"):
			PACKAGE.validate_runtime_delta(base, updated, "a" * 64)
		updated[PACKAGE.LIFECYCLE_HELPER_RUNTIME_PATH] = "a" * 64
		updated["home/unexpected"] = "c" * 64
		with self.assertRaisesRegex(RuntimeError, "add exactly"):
			PACKAGE.validate_runtime_delta(base, updated, "a" * 64)

	@unittest.skipUnless((SCRIPT.parents[1] / "data/settings/kernel/drivers/kernel").is_file(),
		"needs the reconstructed RenkuOS source tree for data/settings/kernel/drivers/kernel")
	def test_private_setting_preserves_v94_except_one_comment_marker(self):
		source = SCRIPT.parents[1] / "data/settings/kernel/drivers/kernel"
		base = source.read_bytes()
		with tempfile.TemporaryDirectory() as directory:
			output = Path(directory) / "kernel"
			PACKAGE.stage_private_kernel_settings(source, output)
			self.assertEqual(output.read_bytes(), base.replace(
				b"#serial_debug_output false\n", b"serial_debug_output false\n"))
			self.assertEqual(PACKAGE.sha256(output),
				"1dba42e0af9118916244aef13abb49eab68218ead9c39dfa6195f7d3327c36bb")
			self.assertEqual(output.stat().st_mode & 0o777, 0o664)
			output.write_bytes(base + b"syslog_debug_output false\n")
			with self.assertRaisesRegex(RuntimeError, "V94 kernel settings"):
				PACKAGE.stage_private_kernel_settings(output, Path(directory) / "bad")

	def test_private_trial_adds_only_verified_249th_row_after_helper(self):
		base = {f"home/{index:03}.dat": "0" * 64 for index in range(247)}
		helper = PACKAGE.LIFECYCLE_HELPER_RUNTIME_PATH
		settings = "home/config/settings/kernel/drivers/kernel"
		added = {helper: "a" * 64, settings: PACKAGE.PRIVATE_KERNEL_SETTINGS_SHA256}
		updated = {**base, **added}
		self.assertEqual(PACKAGE.validate_runtime_delta(base, updated,
			added[helper], private_syslog_only=True), sorted(added))
		with self.assertRaises(RuntimeError):
			PACKAGE.validate_runtime_delta(base, updated, added[helper])
		with self.assertRaises(RuntimeError):
			PACKAGE.validate_runtime_delta(base, {**base, settings: added[settings]},
				private_syslog_only=True)
		for invalid in ({helper: added[helper]}, {**added, settings: "b" * 64},
			{**added, "home/unrelated": "c" * 64}, {**added, "home/000.dat": "d" * 64},
			{settings: added[settings], helper: added[helper]}):
			with self.assertRaises(RuntimeError):
				PACKAGE.validate_runtime_delta(base, {**base, **invalid},
					added[helper], private_syslog_only=True)

	def test_placement_app_only_replaces_pinned_private_row(self):
		app = "home/v73-app/renkumark"
		witness = "home/v91-depth-witness"
		base = {f"home/{n}.dat": "0" * 64 for n in range(245)}
		base[app] = "877da68036c128262353f734ba61fed864d469df5755e708d013584d71376c5e"
		base[witness] = "f" * 64
		pinned = "49369391f2144bbbc33189bb37870dad5e4a72c5b409222ca4cf05adaed7bab0"
		helper = "b" * 64
		previous = {**base, PACKAGE.LIFECYCLE_HELPER_RUNTIME_PATH: helper,
			PACKAGE.KERNEL_SETTINGS_RUNTIME_PATH: PACKAGE.PRIVATE_KERNEL_SETTINGS_SHA256}
		after = {**previous, app: pinned}
		def validate(rows, source=base, private=True, digest=pinned):
			return PACKAGE.validate_runtime_delta(source, rows, helper,
				private_syslog_only=private, placement_app_sha256=digest)
		self.assertEqual(validate(after), sorted([app, PACKAGE.LIFECYCLE_HELPER_RUNTIME_PATH,
			PACKAGE.KERNEL_SETTINGS_RUNTIME_PATH]))
		for bad in (previous, {**after, app: "c" * 64}, {**after, "home/new": "e" * 64},
				{**after, witness: pinned}):
			with self.assertRaises(RuntimeError):
				validate(bad)
		with self.assertRaises(RuntimeError):
			validate(after, source={**base, app: "0" * 64})
		with self.assertRaises(RuntimeError):
			validate(after, digest=None)
		with self.assertRaises(RuntimeError):
			validate({**after, app: "1" * 64}, digest="1" * 64)
		with self.assertRaises(RuntimeError):
			validate({**base, app: pinned, PACKAGE.LIFECYCLE_HELPER_RUNTIME_PATH: helper},
				private=False)

	def test_placement_app_requires_explicit_private_cli(self):
		args = [str(SCRIPT), "--base-artifacts", ".", "--owner-elf", "owner",
			"--placement-app", "renkumark", "--mesa-package", "mesa",
			"--launch-script", "launch", "--source-tree", ".",
			"--source-revision", "a" * 40, "--repo", ".", "--output", "out"]
		for extra, message in ((["--lifecycle-helper", "helper"], "--placement-app requires"),
				(["--private-syslog-only"], "requires --lifecycle-helper")):
			with patch.object(sys, "argv", args + extra), contextlib.redirect_stderr(io.StringIO()) as log:
				with self.assertRaises(SystemExit):
					PACKAGE.main()
			self.assertIn(message, log.getvalue())

	def test_placement_app_pins_input_mode_and_readback(self):
		with tempfile.TemporaryDirectory() as directory:
			root = Path(directory)
			source = root / "app"
			source.write_bytes(b"test worker build")
			source.chmod(0o775)
			digest = PACKAGE.sha256(source)
			with self.assertRaisesRegex(RuntimeError, "placement app"):
				PACKAGE.validate_placement_app(source)
			with patch.object(PACKAGE, "PLACEMENT_APP_SHA256", digest):
				self.assertEqual(PACKAGE.validate_placement_app(source), digest)
				link = root / "symlink"
				link.symlink_to(source)
				with self.assertRaisesRegex(RuntimeError, "regular non-symlink"):
					PACKAGE.validate_placement_app(link)
				output = root / "guest/home/v73-app/renkumark"
				PACKAGE.stage_module(source, output, digest, "1797121604")
				self.assertEqual(output.stat().st_mtime, 1797121604)
				self.assertEqual(PACKAGE.validate_placement_app(output, readback=True), digest)
				output.chmod(0o775)
				with self.assertRaises(RuntimeError):
					PACKAGE.validate_placement_app(output, readback=True)
				output.chmod(0o755)
				output.write_bytes(b"mutated")
				with self.assertRaises(RuntimeError):
					PACKAGE.validate_placement_app(output, readback=True)
				source.chmod(0o644)
				with self.assertRaises(RuntimeError):
					PACKAGE.validate_placement_app(source)

	def test_display_trial_updates_only_the_existing_private_driver_row(self):
		display = "system/add-ons/kernel/drivers/bin/intel_extreme"
		base = {f"home/{index:03}.dat": "0" * 64 for index in range(246)}
		base[display] = PACKAGE.V94_DISPLAY_SHA256
		helper = "a" * 64
		previous = {**base, PACKAGE.LIFECYCLE_HELPER_RUNTIME_PATH: helper,
			PACKAGE.KERNEL_SETTINGS_RUNTIME_PATH: PACKAGE.PRIVATE_KERNEL_SETTINGS_SHA256}
		changed = {**previous, display: "b" * 64}
		def validate(entries, source=base, private=True, identity="b" * 64):
			return PACKAGE.validate_runtime_delta(source, entries, helper,
				private_syslog_only=private, display_sha256=identity)
		self.assertEqual(validate(changed), sorted([display,
			PACKAGE.LIFECYCLE_HELPER_RUNTIME_PATH, PACKAGE.KERNEL_SETTINGS_RUNTIME_PATH]))
		for bad in (previous, {**changed, display: "c" * 64},
			{**changed, "home/001.dat": "f" * 64}, {**changed, "home/new": "9" * 64}):
			with self.assertRaises(RuntimeError):
				validate(bad)
		with self.assertRaises(RuntimeError):
			validate(changed, source={**base, display: "e" * 64})
		with self.assertRaises(RuntimeError):
			validate(changed, private=False)
		with self.assertRaises(RuntimeError):
			validate(previous, identity=PACKAGE.V94_DISPLAY_SHA256)
		with self.assertRaises(RuntimeError):
			validate(changed, identity=None)

	def test_private_accelerant_is_last_and_requires_display_and_placement(self):
		app, display = PACKAGE.APP_RUNTIME_PATH, PACKAGE.DISPLAY_RUNTIME_PATH
		accel = PACKAGE.ACCELERANT_RUNTIME_PATH
		base = {f"home/{n}": "0" * 64 for n in range(245)}
		base.update({app: PACKAGE.V94_APP_SHA256, display: PACKAGE.V94_DISPLAY_SHA256})
		helper = PACKAGE.LIFECYCLE_HELPER_RUNTIME_PATH
		settings = PACKAGE.KERNEL_SETTINGS_RUNTIME_PATH
		rows = {**base, app: PACKAGE.PLACEMENT_APP_SHA256, display: "a" * 64,
			helper: "b" * 64, settings: PACKAGE.PRIVATE_KERNEL_SETTINGS_SHA256, accel: "c" * 64}
		def check(mapping, elf="c" * 64, driver="a" * 64, app_sha=PACKAGE.PLACEMENT_APP_SHA256):
			return PACKAGE.validate_runtime_delta(base, mapping, "b" * 64,
				private_syslog_only=True, display_sha256=driver,
				placement_app_sha256=app_sha, accelerant_sha256=elf)
		self.assertEqual(check(rows), sorted([app, display, helper, settings, accel]))
		for kwargs in (dict(driver=None), dict(app_sha=None), dict(elf="d" * 64),
				dict(elf=PACKAGE.BASE_ACCELERANT_SHA256)):
			with self.assertRaises(RuntimeError):
				check(rows, **kwargs)
		rows[settings] = rows.pop(settings)
		with self.assertRaises(RuntimeError):
			check(rows)

	def test_display_cli_requires_private_trial(self):
		args = [str(SCRIPT), "--base-artifacts", ".", "--owner-elf", "owner",
			"--display-elf", "display", "--mesa-package", "mesa",
			"--launch-script", "launch", "--source-tree", ".",
			"--source-revision", "a" * 40, "--repo", ".", "--output", "out"]
		with patch.object(sys, "argv", args), contextlib.redirect_stderr(io.StringIO()) as log:
			with self.assertRaises(SystemExit):
				PACKAGE.main()
		self.assertIn("--display-elf requires --private-syslog-only", log.getvalue())

	def test_display_package_requires_exact_pair(self):
		owner = "add-ons/kernel/bus_managers/intel_memory_owner"
		driver = "add-ons/kernel/drivers/bin/intel_extreme"
		expected = PACKAGE.SYSTEM_PACKAGE_ALLOWLIST | {PACKAGE.DISPLAY_PACKAGE_PATH}
		base = {owner: "old", driver: "old", "other": "unchanged"}
		output = {**base, owner: "new", driver: "new"}
		self.assertEqual(PACKAGE.validate_package_delta(base, output, expected,
			"system", expected), sorted([owner, driver]))
		for bad in ({**output, driver: "old"}, {**output, "other": "changed"}):
			with self.assertRaises(RuntimeError):
				PACKAGE.validate_package_delta(base, bad, expected, "system", expected)

	def test_display_staging_and_readback_pin_mode_path_digest_and_epoch(self):
		with tempfile.TemporaryDirectory() as directory:
			root = Path(directory)
			source = root / "intel_extreme"
			source.write_bytes(b"display ELF fixture")
			digest = PACKAGE.sha256(source)
			relative = "add-ons/kernel/drivers/bin/intel_extreme"
			tree = root / "overlay"
			PACKAGE.stage_module(source, tree / relative, digest, "1797121604")
			staged = tree / relative
			self.assertEqual(staged.stat().st_mtime, 1797121604)
			self.assertEqual(PACKAGE.verify_display(tree, digest), digest)
			staged.chmod(0o644)
			with self.assertRaises(RuntimeError):
				PACKAGE.verify_display(tree, digest)
			staged.chmod(0o755)
			staged.write_bytes(b"unexpected")
			with self.assertRaises(RuntimeError):
				PACKAGE.verify_display(tree, digest)
			with self.assertRaises(RuntimeError):
				PACKAGE.stage_module(source, root / "bad", "0" * 64, None)
			staged.unlink()
			staged.symlink_to(source)
			with self.assertRaises(RuntimeError):
				PACKAGE.verify_display(tree, digest)

	def test_display_rejects_invalid_inputs(self):
		with tempfile.TemporaryDirectory() as directory:
			module = Path(directory) / "invalid"
			module.write_bytes(b"not a driver")
			module.chmod(0o755)
			with self.assertRaisesRegex(RuntimeError, "ELF"):
				PACKAGE.validate_display_input(module)
			link = Path(directory) / "link"
			link.symlink_to(module)
			with self.assertRaisesRegex(RuntimeError, "regular non-symlink"):
				PACKAGE.validate_display_input(link)

	def test_lifecycle_helper_input_must_be_executable_regular_file(self):
		with tempfile.TemporaryDirectory() as directory:
			helper = Path(directory) / "n100_lifecycle_transition"
			helper.write_bytes(b"helper bytes")
			helper.chmod(0o644)
			with self.assertRaisesRegex(RuntimeError, "not executable"):
				PACKAGE.validate_lifecycle_helper(helper)
			helper.chmod(0o755)
			digest, mode = PACKAGE.validate_lifecycle_helper(helper)
			self.assertEqual(digest, hashlib.sha256(b"helper bytes").hexdigest())
			self.assertEqual(mode, 0o755)
			link = Path(directory) / "helper-link"
			link.symlink_to(helper)
			with self.assertRaisesRegex(RuntimeError, "regular non-symlink"):
				PACKAGE.validate_lifecycle_helper(link)

	def test_package_allowlist_allows_only_expected_inventory_change(self):
		before = {".PackageInfo": "a", "lib/libvulkan_intel.so": "old"}
		after = {".PackageInfo": "a", "lib/libvulkan_intel.so": "new"}
		self.assertEqual(PACKAGE.validate_package_delta(before, after,
			PACKAGE.MESA_PACKAGE_ALLOWLIST, "Mesa"),
			["lib/libvulkan_intel.so"])
		after[".PackageInfo"] = "changed"
		with self.assertRaisesRegex(RuntimeError, "outside allowlist"):
			PACKAGE.validate_package_delta(before, after,
				PACKAGE.MESA_PACKAGE_ALLOWLIST, "Mesa")

	def test_system_package_must_change_exactly_the_owner(self):
		owner_path = next(iter(PACKAGE.SYSTEM_PACKAGE_ALLOWLIST))
		before = {owner_path: "old", "other": "same"}
		after = {owner_path: "new", "other": "same"}
		self.assertEqual(PACKAGE.validate_package_delta(before, after,
			PACKAGE.SYSTEM_PACKAGE_ALLOWLIST, "system",
			PACKAGE.SYSTEM_PACKAGE_ALLOWLIST), [owner_path])
		after["other"] = "changed"
		with self.assertRaisesRegex(RuntimeError, "outside allowlist"):
			PACKAGE.validate_package_delta(before, after,
				PACKAGE.SYSTEM_PACKAGE_ALLOWLIST, "system",
				PACKAGE.SYSTEM_PACKAGE_ALLOWLIST)


if __name__ == "__main__":
	unittest.main()
