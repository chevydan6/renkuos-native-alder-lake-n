# SPDX-License-Identifier: MIT
"""Guard queue-backing slot mapping and cold-profile admission."""

from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[6]
NATIVE_RENDER = ROOT / "src/add-ons/kernel/bus_managers/intel_memory_owner/NativeRender.inc"
BUFFER_OBJECTS = ROOT / "src/add-ons/kernel/bus_managers/intel_memory_owner/NativeBufferObjects.inc"


class RenderQueueBackingBootstrapTest(unittest.TestCase):
	def test_production_backing_uses_one_bank_local_size_for_all_ranges(self):
		source = NATIVE_RENDER.read_text(encoding="utf-8")
		setup = source.split("static status_t NativeRenderEnsureQueueBacking(", 1)[1].split(
			"static bool NativeRenderOffset", 1)[0]
		self.assertIn("RcsQueueBackingLayout::ForEach", setup)
		self.assertIn("RcsQueueBackingLayout::kBankCount", source)
		self.assertIn("RcsQueueBackingLayout::kSlotsPerBank", source)
		self.assertIn("Allocate(sMappingLease, size", setup)
		self.assertIn("if (size > aperture.size)", setup)
		self.assertIn("buffer.size = size", setup)
		self.assertIn("AllocationFailureDetail(\n\t\t\t\t\t\tindex, size)", setup)
		self.assertNotRegex(setup, r"sizes\s*\[\s*i\s*\]")

	def test_allocation_failure_retains_native_status_and_slot_detail(self):
		source = NATIVE_RENDER.read_text(encoding="utf-8")
		setup = source.split("static status_t NativeRenderEnsureQueueBacking(", 1)[1].split(
			"static bool NativeRenderOffset", 1)[0]
		self.assertIn("allocateStatus, allocateStatus", setup)
		self.assertIn("INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BACKING_ALLOCATE", setup)
		self.assertIn("AllocationFailureDetail(\n\t\t\t\t\t\tindex, size)", setup)

	def test_cold_owner_can_bootstrap_profile_but_warm_owner_cannot_skip_it(self):
		source = BUFFER_OBJECTS.read_text(encoding="utf-8")
		submit = source.split("RenderPrivateQueueSubmit(uint64 id", 1)[1].split(
			"static status_t\nRenderPrivateQueueDestroy", 1)[0]
		bootstrap = submit.index("NativeRenderPrivateQueueBootstrapState(coldBootstrap")
		profile_gate = submit.index("!sRenderAnvQueueProfileValid && !coldBootstrap")
		self.assertLess(bootstrap, profile_gate)
		self.assertIn("const status_t executed = NativeRenderExecutePrivateQueue(work,",
			submit)
		self.assertNotIn("== B_OK ? B_OK : B_IO_ERROR", submit)
		prepare = source.split("RenderQueuePrepareClient(void* context)", 1)[1].split(
			"static bool\nRenderQueueSubmitClient", 1)[0]
		self.assertLess(prepare.index("if (!sRenderAnvQueueProfileValid)"),
			prepare.index("QueueImage::Build"))
		self.assertIn("request.clientPreparationStatus = B_NOT_SUPPORTED", prepare)
		self.assertIn("INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_ANV_PROFILE", prepare)
		self.assertIn("transaction.clientPreparationOperation", submit)
		self.assertIn("RenderQueueRecordOwnerImageFailure(_failureInfo, queueHandle,", submit)

	def test_primary_failure_is_recorded_before_cleanup_can_fail(self):
		source = BUFFER_OBJECTS.read_text(encoding="utf-8")
		submit = source.split("RenderPrivateQueueSubmit(uint64 id", 1)[1].split(
			"static status_t\nRenderPrivateQueueDestroy", 1)[0]
		primary_record = submit.index(
			"if (result != B_OK && (_failureInfo->flags")
		cleanup = submit.index("if (ticket != 0 && !storage->ownerFaulted")
		self.assertLess(primary_record, cleanup)
		self.assertIn("RenderQueueRecordCleanupFailure(_failureInfo", submit[cleanup:])


if __name__ == "__main__":
	unittest.main()
