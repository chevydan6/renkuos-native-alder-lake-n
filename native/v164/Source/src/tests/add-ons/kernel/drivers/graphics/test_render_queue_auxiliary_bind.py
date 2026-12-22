#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Guard the production auxiliary-image caller's logical extent."""

from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[6]
SOURCE = ROOT / "src/add-ons/kernel/bus_managers/intel_memory_owner/NativeBufferObjects.inc"
LAYOUT = ROOT / "src/add-ons/kernel/bus_managers/intel_memory_owner/render/RenderQueueAuxiliaryLayout.h"
VM_TEST = ROOT / "src/tests/add-ons/kernel/drivers/graphics/intel_n100_client_vm_test.cpp"


def function_body(source, name):
	pattern = r"static\s+bool\s+" + re.escape(name) + r"\s*\("
	match = re.search(pattern, source)
	if match is None:
		raise AssertionError(f"missing function definition: {name}")
	opening = source.index("{", match.end())
	depth = 0
	for index in range(opening, len(source)):
		if source[index] == "{":
			depth += 1
		elif source[index] == "}":
			depth -= 1
			if depth == 0:
				return source[opening:index + 1]
	raise AssertionError(f"unterminated function definition: {name}")


class RenderQueueAuxiliaryBindTest(unittest.TestCase):
	def test_production_bind_and_reuse_call_the_shared_layout_helpers(self):
		source = SOURCE.read_text(encoding="utf-8")
		body = function_body(source, "RenderQueueBindAuxiliaryForLease")
		self.assertTrue(
			"ImageMatchesForLease" in body,
			"production auxiliary reuse must use the layout helper")
		self.assertTrue(
			"BindForLease" in body,
			"production auxiliary bind must use the layout helper")

	def test_fake_vm_regression_calls_the_production_layout_helpers(self):
		source = VM_TEST.read_text(encoding="utf-8")
		self.assertTrue(
			"IntelN100RenderQueueAuxiliaryLayout::BindForLease" in source,
			"FakeVmBackend test must exercise the production bind helper")
		self.assertTrue(
			"IntelN100RenderQueueAuxiliaryLayout::ImageMatchesForLease" in source,
			"FakeVmBackend test must exercise the production reuse helper")

	def test_layout_matches_the_two_segment_cookie_extent(self):
		layout = LAYOUT.read_text(encoding="utf-8")
		self.assertIn("RcsRetireBatch::kByteCount", layout)
		self.assertIn("RcsRetireBatch::kStoreCount * sizeof(uint32_t)", layout)
		self.assertIn("LogicalBytes()", layout)
		self.assertIn("MappingBytes()", layout)
		self.assertRegex(layout, r"static_assert\([^;]*4108")


if __name__ == "__main__":
	unittest.main()
