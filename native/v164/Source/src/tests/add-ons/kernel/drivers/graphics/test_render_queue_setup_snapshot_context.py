#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Keep setup snapshot callbacks paired with their actual context type."""

from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[6]
SOURCE = ROOT / "src/add-ons/kernel/bus_managers/intel_memory_owner/NativeBufferObjects.inc"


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


class RenderQueueSetupSnapshotContextTest(unittest.TestCase):
	def test_setup_copy_adapter_uses_setup_context(self):
		source = SOURCE.read_text(encoding="utf-8")
		adapter = function_body(source, "RenderQueueCopySetupRange")
		self.assertIn("RenderQueueSetupSnapshotContext* snapshot", adapter)
		self.assertIn("CopyClientRangeForSnapshot", adapter)

	def test_setup_build_uses_setup_copy_adapter(self):
		source = SOURCE.read_text(encoding="utf-8")
		body = source[source.index("Snapshot::BuildSetup("):]
		body = body[:body.index(";", body.index("Snapshot::BuildSetup(")) + 1]
		self.assertIn("RenderQueueCopySetupRange", body)
		self.assertNotIn("RenderQueueCopyOwnerRange", body)


if __name__ == "__main__":
	unittest.main()
