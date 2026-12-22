#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Keep private RCS submit failures diagnosable on target."""

import os
from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[6]
SOURCE = ROOT / "src/add-ons/kernel/bus_managers/intel_memory_owner/NativeBufferObjects.inc"
ABI = ROOT / "headers/private/graphics/intel_extreme/RenderDevice.h"
QUEUE_MODULE = ROOT / "headers/private/graphics/intel_extreme/RenderQueueModule.h"
RENDER_DEVICE = ROOT / "src/add-ons/kernel/drivers/graphics/intel_extreme/render_device.cpp"
# The private smoke fixtures are maintained out of tree on some builds.
SMOKE_DIR = Path(os.environ.get("RENKU_PRIVATE_RCS_SMOKE_DIR",
	ROOT / "src/tests/system/gpu/private_rcs"))
SMOKE = SMOKE_DIR / "private_rcs_setup_smoke.cpp"
SMOKE_HEADER = SMOKE_DIR / "private_rcs_smoke.h"
needs_smoke = unittest.skipUnless(SMOKE.is_file(),
	"missing private_rcs_setup_smoke.cpp; set RENKU_PRIVATE_RCS_SMOKE_DIR")
FAILURE_RECORD = ROOT / "src/add-ons/kernel/bus_managers/intel_memory_owner/render/RenderQueueFailureInfoRecord.h"
CSB_READER = ROOT / "src/add-ons/kernel/bus_managers/intel_memory_owner/IntelN100CsbReader.h"


def function_body(source, name):
	pattern = r"static\s+(?:status_t|bool|void|IntelN100CsbReader::Io|IntelN100Gen12RenderStreamAnalyzer::Result)\s+" + re.escape(name) + r"\s*\("
	for match in re.finditer(pattern, source):
		opening = source.index("{", match.end())
		if ";" in source[match.end():opening]:
			continue
		depth = 0
		for index in range(opening, len(source)):
			if source[index] == "{":
				depth += 1
			elif source[index] == "}":
				depth -= 1
				if depth == 0:
					return source[opening:index + 1]
	raise AssertionError(f"missing function definition: {name}")


class RenderQueueFailureTraceTest(unittest.TestCase):
	def test_draw_preflight_failure_logs_validator_operation_and_reason(self):
		source = SOURCE.read_text(encoding="utf-8")
		logger = function_body(source, "RenderQueueLogDrawPreflightFailure")
		submit = function_body(source, "RenderPrivateQueueSubmit")
		for field in (
			"trace.operation", "trace.status", "trace.reason", "trace.kind",
			"trace.operand", "analysis.drawCount", "analysis.packetCount",
		):
			with self.subTest(field=field):
				self.assertIn(field, logger)
		classify = function_body(source, "RenderQueueClassifySnapshot")
		self.assertEqual(submit.count("RenderQueueClassifySnapshot("), 1)
		self.assertEqual(submit.count("RenderQueueLogDrawPreflightFailure("), 2)
		self.assertEqual(classify.count("RenderQueueLogDrawPreflightFailure("), 1)
		transfer = classify[classify.index("transferRecognized = true;"):
			classify.index("if (!transferRecognized")]
		self.assertIn("RenderQueueCheckTransferResources(", transfer)
		self.assertIn("RenderQueueLogDrawPreflightFailure(", transfer)
		self.assertIn("RenderQueueClearPreflightEvidence(", transfer)
		self.assertNotIn("drawImageBuilt = true", transfer)
		self.assertLess(submit.rindex("RenderQueueLogDrawPreflightFailure("),
			submit.index("preflight.Unset();"))

	def test_transfer_finish_reports_which_second_verification_failed(self):
		source = SOURCE.read_text(encoding="utf-8")
		finish = function_body(source, "RenderQueueFinishTransferImage")
		verify = finish[finish.index("trace.operation = INTEL_RENDER_DRAW_VERIFY_MAPPING;"):]
		self.assertIn('"intel_memory_owner: transfer verification failed phase=%s"', verify)
		self.assertRegex(verify,
			r'if \(!image\.VerifyData\([^;]+&dataFailure\)\)\s*\{[^}]+'
			r'return reject\("data"\);')
		self.assertRegex(verify,
			r'if \(!session->vm->KernelOwnedImageMatches\([^;]+\)\s*'
			r'return reject\("mapping"\);')
		self.assertRegex(verify,
			r'if \(!retained->PrepareCaptured\([^;]+\)\s*\{[^}]+'
			r'return reject\("completion"\);')
		for field in ("dataFailure.reason", "dataFailure.drawOrdinal",
			"failure.reason", "failure.imageOrdinal", "failure.outputsBuilt",
			"RenderQueueTransferCompletion::kMaxOutputsValue"):
			with self.subTest(field=field):
				self.assertIn(field, verify)
		self.assertLess(verify.index('return reject("data");'),
			verify.index('return reject("mapping");'))
		self.assertLess(verify.index('return reject("mapping");'),
			verify.index('return reject("completion");'))

	def test_shader_rejection_logs_bounded_instruction_diagnostic(self):
		source = SOURCE.read_text(encoding="utf-8")
		body = function_body(source, "RenderQueueValidateShaderSpan")
		self.assertIn("ShaderPolicy::FailureTrace", body)
		self.assertIn("&failureTrace", body)
		self.assertIn("private RCS shader preflight failure", body)
		self.assertIn("failureTrace.instruction", body)

	def test_r8_progress_trace_is_bounded_and_wired_into_owner_transaction(self):
		reader = CSB_READER.read_text(encoding="utf-8")
		source = SOURCE.read_text(encoding="utf-8")
		self.assertRegex(reader, r"kProgressSampleInterval\s*=\s*16")
		self.assertRegex(reader, r"kProgressSampleCapacity\s*=\s*8")
		self.assertIn("CaptureProgress(io);", reader)
		io = function_body(source, "RenderQueueCsbIo")
		self.assertRegex(io, r"return\s*\{request\.hardware,\s*HandshakeTime,"
			r"[^{};]*&request,\s*RenderQueueCaptureProgressSample\};")
		transaction = function_body(source, "RenderQueueRunClientTransaction")
		self.assertRegex(transaction, r"IntelN100CsbReader::Io csbIo\s*=\s*"
			r"RenderQueueCsbIo\(request\);")
		self.assertRegex(transaction, r"sRenderQueueTransaction\.Run\([^;]*"
			r"engineIo,\s*csbIo,\s*evidenceIo,\s*tlbIo,")
		self.assertIn("RenderQueueLogProgressSamples(request, report.csb);", source)
		self.assertIn("private RCS owner image prepared", source)
		self.assertIn("request.image.clientDescriptor", source)
		self.assertIn("request.backing.clientRingGgtt", source)
		for field in (
			"sample.acthd",
			"sample.ipehr",
			"sample.scratch",
			"sample.cookieSequence",
			"report.progressSamples",
		):
			with self.subTest(field=field):
				self.assertIn(field, source)

	def test_r8_transaction_receipts_include_successful_retirement(self):
		source = SOURCE.read_text(encoding="utf-8")
		body = function_body(source, "RenderQueueSubmitClient")
		self.assertIn('dprintf("private RCS transaction result', body)
		self.assertIsNone(re.search(
			r"if\s*\(\s*!ok\s*\)\s*\{\s*"
			r'dprintf\("private RCS transaction result', body))
		self.assertIn("RenderQueueLogProgressSamples(request, report.csb);", body)
		self.assertIsNone(re.search(
			r"if\s*\(\s*!ok\s*\)\s*"
			r"RenderQueueLogProgressSamples\(request, report\.csb\);", body))

	def test_non_success_submit_logs_status_and_failure_stage(self):
		source = SOURCE.read_text(encoding="utf-8")
		body = function_body(source, "RenderPrivateQueueSubmit")
		self.assertRegex(
			body,
			r"if \(result != B_OK\)\s*dprintf\(\s*"
			r'"intel_memory_owner: private RCS submit failed status=%" B_PRId32'
			r'\s*" stage=%s',
		)

	def test_cleanup_failures_have_distinct_stage_labels(self):
		source = SOURCE.read_text(encoding="utf-8")
		body = function_body(source, "RenderPrivateQueueSubmit")
		for stage in (
			"safe_abort_image_release",
			"arena_cancel_after_success",
			"success_draw_image_release",
			"ticket_cancel",
			"failure_draw_image_release",
			"arena_release",
			"root_release",
		):
			with self.subTest(stage=stage):
				self.assertIn(f'"{stage}"', body)

	PREFLIGHT_STAGES = (
		("RANGE_RESOLUTION", "range_resolution"),
		("ARENA_TICKET", "arena_ticket"),
		("COMMAND_SNAPSHOT", "command_snapshot"),
		("STREAM_ANALYSIS", "stream_analysis"),
		("STREAM_CLASSIFICATION", "stream_classification"),
		("SETUP_PLAN", "setup_plan"),
		("SETUP_AUXILIARY", "setup_auxiliary"),
		("SETUP_AUXILIARY_BIND", "setup_auxiliary_bind"),
		("SETUP_IMAGE_BIND", "setup_image_bind"),
		("SETUP_SNAPSHOT", "setup_snapshot"),
		("SETUP_SNAPSHOT_SIZE", "setup_snapshot_size"),
		("SETUP_IMAGE_BUILD", "setup_image_build"),
		("SETUP_IMAGE_VALIDATE", "setup_image_validate"),
	)

	def test_setup_preflight_reports_its_first_failing_operation(self):
		source = SOURCE.read_text(encoding="utf-8")
		body = function_body(source, "RenderPrivateQueueSubmit")
		abi = ABI.read_text(encoding="utf-8")
		for stage, _ in self.PREFLIGHT_STAGES:
			with self.subTest(stage=stage):
				constant = f"INTEL_RENDER_QUEUE_FAILURE_{stage}"
				self.assertIn(constant, abi)
				owner = (function_body(source, "RenderQueueClassifySnapshot")
					if stage == "STREAM_ANALYSIS" else body)
				self.assertRegex(owner, rf"failureCode\s*=\s*{constant}")

	@needs_smoke
	def test_smoke_caller_names_the_preflight_failure_stages(self):
		smoke = SMOKE.read_text(encoding="utf-8")
		for _, name in self.PREFLIGHT_STAGES:
			with self.subTest(stage=name):
				self.assertIn(f'"{name}"', smoke)

	def test_early_returns_set_a_submit_failure_stage(self):
		source = SOURCE.read_text(encoding="utf-8")
		body = function_body(source, "RenderPrivateQueueSubmit")
		self.assertIn("uint32* _failureStage", source)
		for stage in (
			"CURRENT_TEAM",
			"DMA_ADMISSION",
			"NON_DIRECT_DMA",
			"SESSION_VALIDATION",
			"QUEUE_LOOKUP",
			"QUEUE_BUSY",
			"COMMAND_BUFFER",
			"COMMAND_BINDING",
			"BACKING_PREPARATION",
			"ARENA_PREPARATION",
			"PREFLIGHT_ALLOCATION",
			"ROOT_LEASE",
		):
			with self.subTest(stage=stage):
				self.assertIn(f"INTEL_RENDER_QUEUE_FAILURE_{stage}", body)

	def test_failure_stage_reaches_the_ioctl_caller(self):
		abi = ABI.read_text(encoding="utf-8")
		module = QUEUE_MODULE.read_text(encoding="utf-8")
		driver = RENDER_DEVICE.read_text(encoding="utf-8")
		self.assertIn("uint32_t failure_stage;", abi)
		self.assertIn("uint32* failureStage", module)
		self.assertRegex(
			driver,
			r"request\.command_size,\s*request\.scratch_buffer_handle,\s*"
			r"request\.scratch_offset,\s*&request\.sequence,\s*"
			r"&request\.failure_stage,\s*&failure\)",
		)
		self.assertRegex(
			driver,
			re.compile(
				r"\(status == B_OK \|\| request\.failure_stage\s*!= "
				r"INTEL_RENDER_QUEUE_FAILURE_NONE\).*?user_memcpy",
				re.DOTALL,
			),
		)

	@needs_smoke
	def test_smoke_caller_reports_the_submit_failure_stage(self):
		self.assertIn("FailureStageName(submit.failure_stage)", SMOKE.read_text(encoding="utf-8"))

	def test_private_failure_info_preserves_operation_and_cleanup_results(self):
		abi = ABI.read_text(encoding="utf-8")
		module = QUEUE_MODULE.read_text(encoding="utf-8")
		driver = RENDER_DEVICE.read_text(encoding="utf-8")
		owner = SOURCE.read_text(encoding="utf-8")
		record = FAILURE_RECORD.read_text(encoding="utf-8")
		self.assertIn("INTEL_RENDER_IOCTL_QUEUE_FAILURE_INFO", abi)
		self.assertIn("struct intel_render_queue_failure_info", abi)
		self.assertIn("IntelRenderQueueFailureInfoRequestIsValid", abi)
		self.assertIn('private_rcs_queue/v3', module)
		self.assertIn("intel_render_queue_failure_info* failureInfo", module)
		self.assertIn("INTEL_RENDER_IOCTL_QUEUE_FAILURE_INFO", driver)
		self.assertIn("lastQueueFailureInfo", driver)
		self.assertIn("INTEL_RENDER_QUEUE_FAILURE_INFO_CLEANUP_VALID", record)
		self.assertIn("RecordCleanup", record)
		self.assertIn("operation_status", record)
		self.assertIn("static_assert(sizeof(intel_render_queue_submit) == 56", abi)

	@needs_smoke
	def test_smoke_caller_decodes_private_failure_info(self):
		smoke = SMOKE.read_text(encoding="utf-8")
		self.assertIn("DecodeFailureInfo", smoke)
		self.assertIn("errno", smoke)

	def test_failure_info_remains_readable_after_queue_admission_closes(self):
		abi = ABI.read_text(encoding="utf-8")
		driver = RENDER_DEVICE.read_text(encoding="utf-8")
		self.assertIn("IntelRenderQueueRequiresAdmission", abi)
		self.assertRegex(
			driver,
			r"IntelRenderQueueRequiresAdmission\(opcode\)\s*"
			r"&& atomic_get\(&client\.private_rcs_admitted\) == 0",
		)
		self.assertLess(
			driver.index("IntelRenderQueueRequiresAdmission(opcode)"),
			driver.index("if (opcode == INTEL_RENDER_IOCTL_QUEUE_FAILURE_INFO)"),
		)

	def test_public_query_uses_explicit_setting_without_private_opt_in(self):
		driver = RENDER_DEVICE.read_text(encoding="utf-8")
		abi = ABI.read_text(encoding="utf-8")
		self.assertIn("INTEL_RENDER_CAP_VALIDATED_RCS", abi)
		self.assertRegex(driver,
			r'get_driver_boolean_parameter\(settings,\s*"public_enabled"')
		self.assertIn("IntelRenderAdmitPublicRcs", driver)
		self.assertRegex(driver,
			r"atomic_set\(&client\.private_rcs_admitted, 1\)")

	def test_setup_image_bind_diagnostic_reports_declared_plan_extents(self):
		source = SOURCE.read_text(encoding="utf-8")
		body = function_body(source, "RenderPrivateQueueSubmit")
		self.assertTrue(
			"plan.commandBytes, plan.imageMappingBytes" in body,
			"setup bind detail must use the declared logical and mapping extents")
		self.assertTrue(
			"plan.imageBytes" not in body,
			"SetupPlan has no imageBytes field")

	def test_current_team_failure_detail_has_initialized_sentinel(self):
		source = SOURCE.read_text(encoding="utf-8")
		body = function_body(source, "RenderPrivateQueueSubmit")
		self.assertTrue(
			re.search(r"team_id owner\s*=\s*-1\s*;", body) is not None,
			"owner detail must be defined if current-team lookup fails")

	def test_setup_area_delete_failure_is_recorded_separately(self):
		source = SOURCE.read_text(encoding="utf-8")
		body = function_body(source, "RenderQueueBindSetupImageForLease")
		self.assertTrue(
			"const status_t cleanupStatus = delete_area(area);" in body,
			"successful area creation with a null address must check deletion")
		self.assertTrue(
			"*_cleanupStatus = cleanupStatus;" in body,
			"area deletion failure must reach the separate cleanup result")

	@needs_smoke
	def test_private_smoke_exposes_a_preflight_validator_failure_probe(self):
		smoke = SMOKE.read_text(encoding="utf-8")
		self.assertIn('"--inject-validator-failure"', smoke)
		self.assertIn("expected_stage=stream_analysis", smoke)
		self.assertIn("injectUnsupportedPacket))", smoke)

	def test_owner_image_failure_reports_the_exact_queue_precondition(self):
		abi = ABI.read_text(encoding="utf-8")
		render = (ROOT / "src/add-ons/kernel/bus_managers/intel_memory_owner/NativeRender.inc").read_text(encoding="utf-8")
		owner = SOURCE.read_text(encoding="utf-8")
		self.assertIn("INTEL_RENDER_QUEUE_FAILURE_DETAIL_OWNER_IMAGE_GATE", abi)
		for operation in (
			"BACKING_NOT_READY",
			"BACKING_APERTURE_QUERY",
			"BACKING_ALLOCATE",
			"BACKING_APERTURE_RANGE",
			"BACKING_GGTT_RANGE",
			"BACKING_MAPPING_OVERLAP",
			"BACKING_RENDER_OVERLAP",
			"BACKING_QUEUE_OVERLAP",
			"QUEUE_NOT_READY",
			"QUEUE_HANDLE",
			"SUBMISSION_SEQUENCE",
			"BOOTSTRAP_INITIALIZED",
			"BOOTSTRAP_DEFAULT_CONTEXT",
			"BOOTSTRAP_RETIRED",
			"BOOTSTRAP_SHUTDOWN",
			"BOOTSTRAP_LIFECYCLE",
			"BOOTSTRAP_OBSERVATION",
			"BOOTSTRAP_GROUP_REUSE",
			"BOOTSTRAP_RENDER_OWNER",
			"BOOTSTRAP_DIRECT_DMA",
			"BOOTSTRAP_CSB_STATE",
			"BOOTSTRAP_CSB_ACCEPTED",
			"BOOTSTRAP_CSB_TAG",
			"INITIAL_AWAY_TAG",
			"ANV_PROFILE",
			"COOKIE_MAPPING",
			"QUEUE_BEGIN",
			"QUEUE_SEQUENCE_WIDTH",
		):
			with self.subTest(operation=operation):
				self.assertIn(
					f"INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_{operation}", abi)
		self.assertIn("NativeRenderQueueBackingFailure", render)
		self.assertIn("NativeRenderQueueBootstrapFailure", render)
		self.assertIn("RenderQueueRecordOwnerImageFailure", owner)

	@needs_smoke
	def test_smoke_caller_reports_the_owner_image_operation(self):
		smoke = SMOKE.read_text(encoding="utf-8")
		self.assertIn("OwnerImageOperationName", smoke)
		self.assertIn("owner_operation=%s", smoke)

	@unittest.skipUnless(SMOKE_HEADER.is_file(),
		"missing private_rcs_smoke.h; set RENKU_PRIVATE_RCS_SMOKE_DIR")
	def test_smoke_header_declares_the_failure_decoder(self):
		self.assertIn("DecodeFailureInfo", SMOKE_HEADER.read_text(encoding="utf-8"))


if __name__ == "__main__":
	unittest.main()
