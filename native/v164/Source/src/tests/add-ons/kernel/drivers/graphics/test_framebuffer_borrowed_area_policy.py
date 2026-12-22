#!/usr/bin/env python3
"""Keep the kernel-owned boot framebuffer area untouched during teardown."""

from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[6]
FRAMEBUFFER_SOURCE = ROOT / "src/add-ons/kernel/drivers/graphics/framebuffer/framebuffer.cpp"
VESA_SOURCE = ROOT / "src/add-ons/kernel/drivers/graphics/vesa/vesa.cpp"


class FramebufferBorrowedAreaPolicyTest(unittest.TestCase):
	def assert_clone_invalidation_owned(self, path, remap_name, uninit_name):
		source = path.read_text(encoding="utf-8")
		for name in (remap_name, uninit_name):
			function = source.split(f"\n{name}(", 1)[1].split("\n}\n", 1)[0]
			self.assertEqual(function.count("vm_change_clones_to_null_areas("), 1)
			self.assertRegex(
				function,
				re.compile(
					r"if\s*\(info\.owns_frame_buffer\)\s*\{\s*"
					r"vm_change_clones_to_null_areas\(info\.frame_buffer_area\);"
				),
				f"{name} must not rewrite clones of a borrowed boot area",
			)

	def test_framebuffer_only_invalidates_clones_of_owned_area(self):
		self.assert_clone_invalidation_owned(
			FRAMEBUFFER_SOURCE, "remap_frame_buffer", "framebuffer_uninit")

	def test_vesa_only_invalidates_clones_of_owned_area(self):
		self.assert_clone_invalidation_owned(
			VESA_SOURCE, "remap_frame_buffer", "vesa_uninit")


if __name__ == "__main__":
	unittest.main()
