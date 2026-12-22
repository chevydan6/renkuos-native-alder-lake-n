#!/usr/bin/env python3
# SPDX-License-Identifier: MIT

"""Check the optional Mesa ANV image feature and its loader dependency."""

from pathlib import Path
import os
import shlex
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
PACKAGES = ROOT / "build/jam/HaikuPackages"
IMAGE = ROOT / "build/jam/images/HaikuImage"
JAM = os.environ.get("HAIKU_JAM") or shutil.which("jam")


def run_jam(target, dry_run=True):
	if not JAM:
		raise unittest.SkipTest("set HAIKU_JAM or put jam on PATH")
	config = ROOT / "generated/UserBuildConfig"
	config.parent.mkdir(parents=True, exist_ok=True)
	original = config.read_text(encoding="utf-8") if config.exists() else None
	probe = """
if $(MESA_ANV_ENABLED) {
	EnableBuildFeatures mesa_anv ;
	EnableBuildFeatures vulkan_loader ;
}
rule UserBuildConfigRulePostImage
{
	local packages = [ on haiku-image-container
		return $(HAIKU_SYSTEM_PACKAGES_IN_IMAGE) ] ;
	ECHO "REGRESSION_IMAGE_SYSTEM_PACKAGES=$(packages)" ;
}
"""
	try:
		config.write_text((original or "") + "\n" + probe, encoding="utf-8")
		result = subprocess.run(
			[
				str(JAM), "-n" if dry_run else "-q", "-sMESA_ANV_ENABLED=1",
				"-sHAIKU_MESA_ANV_LIBRARY=feature-test-library",
				"-sHAIKU_VULKAN_LOADER_SOURCE=feature-test-source",
				"-sHAIKU_VULKAN_LOADER_CMAKE=cmake",
				"-sHAIKU_VULKAN_LOADER_NINJA=ninja",
				"-sHAIKU_VULKAN_HEADERS_DIR=feature-test-headers", target,
			],
			cwd=ROOT, text=True, stdout=subprocess.PIPE,
			stderr=subprocess.STDOUT,
		)
		if result.returncode and "REGRESSION_IMAGE_SYSTEM_PACKAGES=" not in result.stdout \
				and "build_haiku_repository " not in result.stdout:
			raise AssertionError(f"Jam failed ({result.returncode}):\n{result.stdout[-4000:]}")
		return result.stdout
	finally:
		if original is None:
			config.unlink(missing_ok=True)
		else:
			config.write_text(original, encoding="utf-8")


class MesaANVImageFeatureTest(unittest.TestCase):
	def test_anv_feature_enables_loader_before_package_filter(self):
		packages = PACKAGES.read_text(encoding="utf-8")
		dependency = "if [ FIsBuildFeatureEnabled mesa_anv ] {"
		self.assertIn(dependency, packages)
		self.assertIn("EnableBuildFeatures vulkan_loader ;", packages)
		self.assertLess(packages.index(dependency), packages.index("local packages"))

	def test_anv_image_feature_installs_loader_and_driver_packages(self):
		image = IMAGE.read_text(encoding="utf-8")
		self.assertRegex(
			image,
			r"if \[ FIsBuildFeatureEnabled mesa_anv \] \{\s*"
			r"AddPackageFilesToHaikuImage system packages :\s*"
			r"mesa_anv\.hpkg\s*;")
		self.assertRegex(
			image,
			r"if \[ FIsBuildFeatureEnabled vulkan_loader \] \{\s*"
			r"AddPackageFilesToHaikuImage system packages :\s*"
			r"vulkan_loader\.hpkg\s*;")

	@unittest.skipUnless(JAM, "set HAIKU_JAM or put jam on PATH")
	def test_feature_packages_are_in_image_but_not_renku_repo_inputs(self):
		image_output = run_jam("<HaikuImage>haiku.image-copy-files")
		image_lines = [line for line in image_output.splitlines()
			if "REGRESSION_IMAGE_SYSTEM_PACKAGES=" in line]
		self.assertTrue(image_lines, "Jam did not report resolved image packages")
		image_packages = image_lines[-1].split("REGRESSION_IMAGE_SYSTEM_PACKAGES=", 1)[1]
		self.assertIn("vulkan_loader.hpkg", image_packages)
		self.assertIn("mesa_anv.hpkg", image_packages)

		repo_output = run_jam("<repository>Renku")
		actions = [line for line in repo_output.splitlines()
			if "build_haiku_repository " in line]
		self.assertTrue(actions, "Jam did not generate a Renku repository action")
		repo_inputs = actions[-1]
		self.assertNotIn("vulkan_loader.hpkg", repo_inputs)
		self.assertNotIn("mesa_anv.hpkg", repo_inputs)

		command = shlex.split(repo_inputs)
		package_repo = ROOT / "generated/objects/linux/x86_64/release/tools/package_repo/package_repo"
		self.assertTrue(package_repo.is_file(), "build package_repo before running this test")
		# The repository creation script sources variables emitted by this Jam
		# target. Generate that small script so the regression works in a fresh
		# build tree, not only after a prior full repository build.
		run_jam("<repository>Renku-repository-init-vars", dry_run=False)
		with tempfile.TemporaryDirectory(prefix="renku-repo-regression-") as temp_dir:
			repository_dir = Path(temp_dir) / "Renku"
			build = subprocess.run(
				[str(ROOT / command[0]), command[1], str(repository_dir), *command[3:]],
				cwd=ROOT, text=True, stdout=subprocess.PIPE,
				stderr=subprocess.STDOUT,
			)
			self.assertEqual(build.returncode, 0, build.stdout)
			listed = subprocess.run(
				[str(package_repo), "list", str(repository_dir / "repo")],
				cwd=ROOT, text=True, stdout=subprocess.PIPE,
				stderr=subprocess.STDOUT,
			)
			self.assertEqual(listed.returncode, 0, listed.stdout)
			self.assertNotIn("mesa_anv", listed.stdout)
			self.assertNotIn("vulkan_loader", listed.stdout)


if __name__ == "__main__":
	unittest.main()
