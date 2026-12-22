#!/usr/bin/env python3
"""Guard the same-storage private queue safe-abort lifetime contract."""

from pathlib import Path
import re
import unittest


SOURCE = (Path(__file__).resolve().parents[6]
	/ "src/add-ons/kernel/bus_managers/intel_memory_owner/NativeBufferObjects.inc")


class SafeAbortCleanupTest(unittest.TestCase):
	def test_clear_preflight_accepts_fragment_only_without_sampling(self):
		source = SOURCE.read_text(encoding="utf-8")
		resolver = source.split("RenderQueueResolveSampledResources(", 1)[1].split(
			"RenderQueueValidateDrawShaders(", 1)[0]
		self.assertRegex(resolver, re.compile(
			r"if \(validatedVertex == semantic\.IsFragmentOnlyDraw\(\).*?"
			r"\|\| \(semantic\.drawState\.rectangleClear && sampledStageIndex != UINT32_MAX\)"
			r"\s*\|\| \(semantic\.rectangleCopy\.valid && sampledStageIndex == UINT32_MAX\)",
			re.DOTALL))

	def test_stream_classification_preserves_clear_preflight_failure(self):
		source = SOURCE.read_text(encoding="utf-8")
		classification = source.rsplit("INTEL_RENDER_QUEUE_FAILURE_STREAM_CLASSIFICATION", 1)[0]
		self.assertRegex(classification, re.compile(
			r"&& !analysis.setupOnly\s*&& !analysis\.IsSingleTypedDraw\(\)\)\s*\{"
			r"\s*RenderQueueSetFailureInfo\(_failureInfo, queueHandle,\s*$"))

	def test_uploaded_texture_resolver_is_fragment_only(self):
		source = SOURCE.read_text(encoding="utf-8")
		stage = source.split("RenderQueueResolveSampledStage(", 1)[1].split(
			"RenderQueueResolveSampledResources(", 1)[0]
		self.assertIn("auto stageResources = Resolver::Resolve;", stage)
		self.assertRegex(stage, re.compile(
			r"else if \(semantic.uploadedTextureSample\s*"
			r"&& evidence.stage == ShaderPolicy::kFragmentStage\)\s*\{\s*"
			r"stageResources = Resolver::StageUploadedTextureSample;"))

	def test_draw_owner_binding_uses_the_planned_target_alignment(self):
		source = SOURCE.read_text(encoding="utf-8")
		binding = source.split("RenderQueueBindOwnerImageForLease(", 1)[1].split(
			"OwnerImageBindSuccess", 1)[0]
		self.assertRegex(binding, re.compile(
			r"span.kind != targetKind.*?"
			r"targetOffset = span.imageOffset;.*?"
			r"BindKernelOwnedImageForLease\(lease, address,.*?"
			r"gpuAlignment, alignedOffset\)", re.DOTALL))

	def test_draw_owner_binding_accepts_aligned_two_pass_targets(self):
		source = SOURCE.read_text(encoding="utf-8")
		binding = source.split("RenderQueueBindOwnerImageForLease(", 1)[1].split(
			"OwnerImageBindSuccess", 1)[0]
		self.assertRegex(binding, re.compile(
			r"bool targetFound = false;.*?"
			r"if \(!targetFound\).*?targetOffset = span.imageOffset;.*?"
			r"targetFound = true;.*?"
			r"else if \(span\.imageOffset % plan\.targetGpuAlignment\s+"
			r"!= targetOffset % plan\.targetGpuAlignment\)\s+return false;.*?"
			r"if \(targetOffset >= plan.imageMappingBytes \|\| !targetFound\)",
			re.DOTALL))

	def test_draw_lifecycle_receipt_follows_successful_ticket_and_image_release(self):
		source = SOURCE.read_text(encoding="utf-8")
		cleanup = source.split("arena_cancel_after_success", 1)[1].split(
			"} else if (!storage->ownerFaulted)", 1)[0]
		cancel_failure, release = cleanup.split("} else if (!RenderQueueReleaseDrawImageLocked(", 1)
		release_failure, success = release.split("} else {", 1)
		# Failed cancellation leaves a ticket for the epilogue. Once consumed,
		# neither release outcome may let the epilogue cancel it a second time.
		self.assertNotIn("ticket = 0;", cancel_failure)
		self.assertIn('failureStage = "success_draw_image_release";', release_failure)
		self.assertIn("ticket = 0;", release_failure)
		self.assertNotIn("receipt.", release_failure)
		self.assertIn("receipt.ticket == ticket", success)
		self.assertIn("receipt.ticketReleaseTimeUs = (uint64)system_time();", success)
		self.assertIn("receipt.valid = true;", success)
		self.assertLess(success.index("receipt.ticketReleaseTimeUs"),
			success.index("ticket = 0;"))
		close = source.split("RenderBufferClose(uint64 id)", 1)[1].split(
			"static status_t\nRenderPrivateQueueCreate", 1)[0]
		self.assertIn("if (receipt.valid && receipt.queue == session->lastQueueHandle", close)
		self.assertIn('lifecycle event=ticket_release', close)


	def test_releases_new_draw_image_and_keeps_prior_retire_context(self):
		source = SOURCE.read_text(encoding="utf-8")
		marker = "if (executed == B_OK && transaction.safeAbort) {"
		self.assertIn(marker, source)
		branch = source.split(marker, 1)[1].split(
			"} else if (executed == B_OK)", 1)[0]

		# The new request's draw binding is disposable after the owner proved no
		# publication store, even when this storage still owns the prior active
		# retire context. Retire backing must remain attached for retry.
		self.assertRegex(
			branch,
			r"if \(!RenderQueueReleaseDrawImageLocked\(session, storage, 0,\s*"
			r"false\)\)\s*\{\s*result = B_ERROR;\s*"
			r'failureStage = "safe_abort_image_release";\s*'
			r"failureCode = INTEL_RENDER_QUEUE_FAILURE_SAFE_ABORT_RELEASE;\s*"
			r"RenderQueueRecordCleanupFailure\(_failureInfo,\s*"
			r"queueHandle, failureCode, result\);\s*\}")
		self.assertNotIn("storage->retireContextActive = false", branch)
		self.assertNotIn("storage->ownerFaulted = true", branch)


	def test_prepublication_failure_unbinds_new_image_under_lease(self):
		source = SOURCE.read_text(encoding="utf-8")
		marker = "if (drawImageBuilt && completionPrepared && !storage->ownerFaulted) {"
		capture = source.index("completionPrepared = RenderQueueCaptureCompletionOutputs(")
		release = source.index("preflight.Unset();", capture)
		self.assertLess(release, source.index(marker, capture))
		cleanup = source.split("RenderPrivateQueueSubmit(", 1)[1].split(
			"static status_t\nRenderPrivateQueueCloseSession", 1)[0]
		failure_cleanup = cleanup.split(
			"RenderQueueClearPreflightEvidence(storage);", 1)[1].split(
			"\n\tmutex_unlock(&sBufferLock);", 1)[0]

		# A later prepublication failure may leave this storage's older retire
		# context active. A released root is usable only after a proved
		# pre-store cancellation. Leave the prior context untouched.
		self.assertIn("request.releasedBeforeStore = !report.published && report.rootReleased"
			"\n\t\t\t\t&& !report.resourcesRetained;", source)
		self.assertIn("IntelN100ClientVm::RootLeaseAcquired", failure_cleanup)
		self.assertIn("releasedBeforeStore && !session->vm->RootLeaseActive()", failure_cleanup)
		self.assertRegex(
			failure_cleanup,
			re.compile(
				r"if \(drawImageBound && !storage->ownerFaulted"
				r"\s*&& result != B_OK(?:(?!\{).)*\{"
				r"(?:(?!storage->retireContextActive).)*?"
				r"RenderQueueReleaseDrawImageLocked\(session, storage,\s*releasedBeforeStore \? 0 : lease, false\)",
				re.DOTALL,
			),
		)
		self.assertNotIn("storage->retireContextActive = false", failure_cleanup)


if __name__ == "__main__":
	unittest.main()
