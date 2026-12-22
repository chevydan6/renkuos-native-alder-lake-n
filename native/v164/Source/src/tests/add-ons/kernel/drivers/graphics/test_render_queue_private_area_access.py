#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Keep kernel-parsed RCS staging data in supervisor-only mappings."""

from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[6]
SOURCE = ROOT / "src/add-ons/kernel/bus_managers/intel_memory_owner/NativeBufferObjects.inc"
BRIDGE = ROOT / "src/add-ons/kernel/bus_managers/intel_memory_owner/native_page_bridge.cpp"
DRIVER = ROOT / "src/add-ons/kernel/drivers/graphics/intel_extreme/render_device.cpp"


def function_body(source, name):
	pattern = r"(?:static\s+|extern\s+\"C\"\s+)"
	pattern += r"(?:status_t|bool|int32_t)\s+" + re.escape(name) + r"\s*\("
	for match in re.finditer(pattern, source):
		opening = source.index("{", match.end())
		semicolon = source.find(";", match.end())
		if semicolon != -1 and semicolon < opening:
			continue
		break
	else:
		raise AssertionError(f"missing function definition: {name}")
	depth = 0
	for index in range(opening, len(source)):
		if source[index] == "{":
			depth += 1
		elif source[index] == "}":
			depth -= 1
			if depth == 0:
				return source[opening:index + 1]
	raise AssertionError(f"unterminated function: {name}")


class RenderQueuePrivateAreaAccessTest(unittest.TestCase):
	def test_lab_queue_settings_are_loaded_from_the_system_image(self):
		source = DRIVER.read_text(encoding="utf-8")
		body = function_body(source, "render_device_ioctl")
		self.assertRegex(body, r'load_driver_settings\(\s*'
			r'"/boot/system/settings/kernel/drivers/intel_extreme_private_rcs"\s*\)')

	def test_private_command_and_owner_images_use_kernel_only_areas(self):
		source = SOURCE.read_text(encoding="utf-8")
		for name in (
			"RenderQueueEnsureArenaLocked",
			"RenderQueueEnsureAuxiliaryLocked",
			"RenderQueueBindOwnerImageForLease",
			"RenderQueueBindSetupImageForLease",
		):
			with self.subTest(function=name):
				body = function_body(source, name)
				self.assertIn("renku_vm_page_store_create(", body)
				self.assertNotIn("renku_vm_page_store_create_shareable(", body)

	def test_owner_image_wrappers_use_the_private_allocator(self):
		source = SOURCE.read_text(encoding="utf-8")
		for name, kind in (
			("RenderQueueBindDrawImageForLease", "kRenderTarget"),
			("RenderQueueBindPairedReadbackImageForLease", "kReadbackBuffer"),
		):
			with self.subTest(function=name):
				body = function_body(source, name)
				self.assertRegex(body, r"return\s+RenderQueueBindOwnerImageForLease\("
					r"session,\s*storage,\s*lease,\s*plan,[^;]*"
					r"IntelN100Gen12OwnerSnapshot::" + kind + r"\);")
				self.assertNotIn("renku_vm_page_store_create_shareable(", body)

	def test_user_shareable_bo_mapping_keeps_its_distinct_contract(self):
		bridge = BRIDGE.read_text(encoding="utf-8")
		shareable = function_body(bridge, "renku_vm_page_store_create_shareable")
		self.assertIn("B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA", shareable)
		self.assertIn("B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA", shareable)
		private = function_body(bridge, "renku_vm_page_store_create_policy")
		self.assertIn("B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA", private)
		self.assertNotIn("B_READ_AREA", private)
		self.assertNotIn("B_WRITE_AREA", private)


if __name__ == "__main__":
	unittest.main()
