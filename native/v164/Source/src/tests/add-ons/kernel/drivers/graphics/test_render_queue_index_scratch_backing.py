#!/usr/bin/env python3
"""Guard production index-scratch backing setup and cleanup."""

from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[6]
SOURCE = ROOT / "src/add-ons/kernel/bus_managers/intel_memory_owner/NativeBufferObjects.inc"
ARENA = ROOT / "src/add-ons/kernel/bus_managers/intel_memory_owner/IntelN100SubmissionArena.h"


class IndexScratchBackingTest(unittest.TestCase):
	def test_arena_uses_kernel_owned_scratch_binding_separate_from_commands(self):
		source = SOURCE.read_text(encoding="utf-8")
		setup = source.split("static status_t\nRenderQueueEnsureArenaLocked(", 1)[1].split(
			"static bool\nRenderQueueValidateShaderSpan", 1)[0]
		self.assertRegex(setup, r"indexScratchArea\s*=\s*status")
		self.assertRegex(setup, r"BindKernelOwnedAtFreeRange\(\s*"
			r"storage->indexScratchHandle,")
		self.assertRegex(setup, r"storage->indexScratchAddress,\s*"
			r"storage->indexScratchCapacity,\s*3,\s*false,\s*indexScratchGpuAddress\)")
		self.assertRegex(setup, r"IndexScratchConfig\s+indexScratchSlot\s*=\s*\{\s*"
			r"storage->indexScratchHandle,\s*storage->indexScratchGpuAddress,\s*"
			r"storage->indexScratchAddress,\s*storage->indexScratchCapacity\s*\}")
		self.assertRegex(setup, r"Initialize\(\*session->vm,\s*&slot,\s*1,\s*"
			r"&indexScratchSlot,\s*1\)")
		arena = ARENA.read_text(encoding="utf-8")
		validation = arena.split("static bool ValidIndexScratchSlot(", 1)[1].split(
			"static bool GpuRangesOverlap", 1)[0]
		self.assertIn("BindingMatches(slot.bindingHandle, slot.cpuAddress,", validation)
		self.assertIn("KernelBufferRangeMatches(slot.cpuAddress, slot.gpuAddress,", validation)
		self.assertIn("CpuRangesOverlap(indexScratchSlots[i].cpuAddress,", arena)
		self.assertIn("GpuRangesOverlap(indexScratchSlots[i].gpuAddress,", arena)
		self.assertIn("kRenderQueueIndexScratchBytes =\n\tIntelN100Gen12Geometry::kMaxIndexSnapshotBytes", source)
		self.assertRegex(setup, r"renku_vm_page_store_create\(\s*"
			r"kRenderQueueIndexScratchBytes,\s*&indexScratchAddress\)")

	def test_cleanup_unbinds_exact_scratch_binding_before_deleting_area(self):
		source = SOURCE.read_text(encoding="utf-8")
		cleanup = source.split("static bool\nRenderQueueReleaseCommandArenaLocked(", 1)[1].split(
			"static bool\nRenderQueueReleaseArenaLocked", 1)[0]
		unbind = cleanup.index("if (storage->indexScratchHandle != 0) {")
		free = cleanup.index("if (storage->indexScratchArea >= B_OK) {")
		self.assertIn("storage->indexScratchHandle, false)", cleanup[unbind:free])
		self.assertIn("Unbind(storage->indexScratchHandle, false)", cleanup[unbind:free])
		self.assertIn("delete_area(storage->indexScratchArea)", cleanup[free:])
		self.assertLess(unbind, free)


if __name__ == "__main__":
	unittest.main()
