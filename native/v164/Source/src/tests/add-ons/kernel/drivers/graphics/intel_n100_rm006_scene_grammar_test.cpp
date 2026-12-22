// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stddef.h>
#include <stdint.h>

using uint32 = uint32_t;

#include <IntelN100Gen12RenderStreamAnalyzer.h>
#include <IntelN100Gen12ShaderEffectPolicy.h>

#include "rm006_batch_fixture.h"
#include "rm006_fragment_fixture.h"
#include "rm006_v91_transform_fixture.h"
#include "rm006_v81t_vertex_fixture.h"
#include "intel_n100_rm001_r7_shader_fixture.h"

using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;

// V81T fixture offsets reconstructed from the captured instruction-heap
// state: all three RM006 draws select VS 0x180 and FS 0x500. These fixtures
// are not claimed to be shader bytes from V94 or another later candidate.
static const uint64_t kRm006VertexKernelOffset = 0x180;
static const uint64_t kRm006FragmentKernelOffset = 0x500;

static bool
HasReconstructedRm006ShaderPair(const Analyzer::DrawStateSnapshot& operation)
{
	const auto& stages = operation.renderStages;
	return stages.vertex.enabled && stages.vertex.kernelStartPointer
		== kRm006VertexKernelOffset && stages.pixel.active
		&& stages.pixel.dispatchEnabled[0]
		&& !stages.pixel.dispatchEnabled[1] && !stages.pixel.dispatchEnabled[2]
		&& stages.pixel.kernelStartPointer[0] == kRm006FragmentKernelOffset;
}

static void
VerifyReconstructedRm006ShaderPrograms()
{
	static_assert(sizeof(kRm006V81tVertexProgram) == 848,
		"the V81T reconstructed vertex program must include its complete EOT span");
	static_assert(sizeof(kV81TRm006Fragment) == 2128,
		"the V81T reconstructed fragment program must include its complete EOT span");
	ShaderPolicy::Analysis vertexEffects = {};
	ShaderPolicy::Analysis fragmentEffects = {};
	size_t vertexBytes = 0;
	size_t fragmentBytes = 0;
	assert(ShaderPolicy::FindProgramSpan(kRm006V81tVertexProgram,
		sizeof(kRm006V81tVertexProgram), ShaderPolicy::kVertexStage,
		vertexEffects, vertexBytes) == ShaderPolicy::Success);
	assert(ShaderPolicy::FindProgramSpan(kV81TRm006Fragment,
		sizeof(kV81TRm006Fragment), ShaderPolicy::kFragmentStage,
		fragmentEffects, fragmentBytes) == ShaderPolicy::Success);
	assert(vertexBytes == 848 && fragmentBytes == 2128);
	ShaderPolicy::Policy vertexPolicy = {};
	ShaderPolicy::Policy fragmentPolicy = {};
	fragmentPolicy.allowRenderTargetWrite = true;
	fragmentPolicy.authorizedRenderTargetBindingTableIndex = 0;
	assert(ShaderPolicy::IsAllowed(vertexEffects, vertexPolicy));
	assert(ShaderPolicy::IsAllowed(fragmentEffects, fragmentPolicy));
}

static bool
AllowReconstructedClientRanges(void*, uint64_t, size_t)
{
	return true;
}

struct ReconstructedIndices {
	uint8_t bytes[64 * 1024];
};

static bool
ReadReconstructedIndices(void* context, uint64_t, size_t requestedBytes,
	const uint8_t*& output, size_t& outputBytes)
{
	const auto* fixture = static_cast<const ReconstructedIndices*>(context);
	if (fixture == NULL || requestedBytes == 0
		|| requestedBytes > sizeof(fixture->bytes))
		return false;
	output = fixture->bytes;
	outputBytes = requestedBytes;
	return true;
}

struct ReconstructedExternalConstant {
	struct Entry { uint64_t address; size_t bytes; uint64_t handle; } entries[4];
	size_t count;
};

static uint64_t
ResolveReconstructedExternalConstant(void* context, uint64_t address, size_t bytes)
{
	const auto* mapping = static_cast<const ReconstructedExternalConstant*>(context);
	if (mapping == NULL)
		return 0;
	for (size_t i = 0; i < mapping->count; ++i) {
		const auto& entry = mapping->entries[i];
		if (address == entry.address && bytes == entry.bytes)
			return entry.handle;
	}
	return 0;
}

static ReconstructedExternalConstant
ValidReconstructedConstants()
{
	// V81W includes the packet addresses, but the mapped uniform allocation and
	// allocation handle are reconstructed from its independent capture records.
	return {{{UINT64_C(0x7400c0080), 64, 9},
		{UINT64_C(0x3c0058260), 64, 9},
		{UINT64_C(0x7400c0460), 64, 9},
		{UINT64_C(0x7400c02c0), 32, 9}}, 4};
}

static void
TestCapturedRm006SevenOperationSceneAndPerDrawAssociation()
{
	VerifyReconstructedRm006ShaderPrograms();
	static_assert(sizeof(kRm006V91TransformWords[0]) == 48,
		"the reconstructed RM006 transform record is one 48-byte triple");
	ReconstructedIndices indices = {};
	Analyzer::BatchView view = {UINT64_C(0xeffeffff1000), kRm006Batch,
		sizeof(kRm006Batch)};
	Analyzer::Workspace workspace = {};
	Analyzer::StagedDrawAnalysis staged = {};
	Analyzer::Report report = {};
	ReconstructedExternalConstant external = ValidReconstructedConstants();
	Analyzer::PushConstantPolicy::ExternalSourceResolver externalResolver = {
		ResolveReconstructedExternalConstant, &external};
	const Analyzer::Result result = Analyzer::AnalyzeStagedTwoPassDraw(view,
		AllowReconstructedClientRanges, NULL, workspace, staged, &report,
		Analyzer::RenderStageState::kBtpAlignment32Byte,
		ReadReconstructedIndices, &indices, UINT64_C(0xeffeffffe100), 2, true,
		&externalResolver);
	assert(result == Analyzer::Success);
	assert(staged.twoPass && staged.sceneDepthClear
		&& staged.additionalSceneDraws == 2 && staged.count == 7
		&& staged.ExpectedCount() == 7 && staged.HasCompleteTwoPassSequence());
	assert(staged.ClearIndex() == 1 && staged.TriangleIndex() == 2
		&& staged.LastSceneDrawIndex() == 4 && staged.SecondClearIndex() == 5
		&& staged.SecondTriangleIndex() == 6 && staged.ReadbackIndex() == 7);
	static const uint32_t expectedBtp[] = {0x40, 0x80, 0xa0};
	for (size_t sphere = 0; sphere < 3; ++sphere) {
		const size_t operationIndex = staged.TriangleIndex() + sphere;
		Analyzer::Analysis operation = {};
		assert(staged.GetOperation(operationIndex, operation));
		assert(staged.operations[operationIndex].singleDirectDraw
			&& staged.operations[operationIndex].indexed
			&& staged.operations[operationIndex].renderStages.vertex.enabled
			&& staged.operations[operationIndex].renderStages.vertex.stateKnown
			&& staged.operations[operationIndex].renderStages.vertex.bindingTablePointerOffset
				== expectedBtp[sphere]);
		assert(staged.operations[operationIndex].sourceLocations.primitivePacket.valid);
		assert(HasReconstructedRm006ShaderPair(staged.operations[operationIndex]));
	}
	Analyzer::DrawStateSnapshot wrongVertex =
		staged.operations[staged.TriangleIndex()];
	wrongVertex.renderStages.vertex.kernelStartPointer += 16;
	assert(!HasReconstructedRm006ShaderPair(wrongVertex));
	Analyzer::DrawStateSnapshot wrongFragment =
		staged.operations[staged.TriangleIndex()];
	wrongFragment.renderStages.pixel.kernelStartPointer[0] += 16;
	assert(!HasReconstructedRm006ShaderPair(wrongFragment));
	wrongFragment = staged.operations[staged.TriangleIndex()];
	wrongFragment.renderStages.pixel.dispatchEnabled[0] = false;
	assert(!HasReconstructedRm006ShaderPair(wrongFragment));
	const auto& firstSphere = staged.operations[staged.TriangleIndex()];
	assert(firstSphere.pushConstants[0].valid
		&& firstSphere.pushConstants[0].packet.externalHandles[3] == 9);
	Analyzer::Analysis depthClear = {};
	Analyzer::Analysis sceneClear = {};
	Analyzer::Analysis presentationClear = {};
	assert(staged.GetOperation(0, depthClear) && depthClear.drawState.depth.clear);
	assert(staged.GetOperation(staged.ClearIndex(), sceneClear)
		&& sceneClear.drawState.rectangleClear);
	assert(staged.GetOperation(staged.SecondClearIndex(), presentationClear)
		&& presentationClear.drawState.rectangleClear);
}

static uint64_t
PixelKernel(const Analyzer::DrawStateSnapshot& draw)
{
	return draw.renderStages.pixel.kernelStartPointer[0];
}

static void
TestReconstructedSevenOperationShaderMap()
{
	// This checks the reconstructed fixture assignment used by L3's seven-op
	// Build probe. V81T scene VS/FS bytes come from retained disassembly
	// reconstruction. The 80/320/128-byte R7 clear/present binaries are retained
	// R7 uploads reused as R8 fixture surrogates. None of these establishes V94
	// or next-candidate shader identity.
	ReconstructedIndices indices = {};
	Analyzer::BatchView view = {UINT64_C(0xeffeffff1000), kRm006Batch,
		sizeof(kRm006Batch)};
	Analyzer::Workspace workspace = {};
	Analyzer::StagedDrawAnalysis staged = {};
	Analyzer::Report report = {};
	ReconstructedExternalConstant external = ValidReconstructedConstants();
	Analyzer::PushConstantPolicy::ExternalSourceResolver resolver = {
		ResolveReconstructedExternalConstant, &external};
	assert(Analyzer::AnalyzeStagedTwoPassDraw(view,
		AllowReconstructedClientRanges, NULL, workspace, staged, &report,
		Analyzer::RenderStageState::kBtpAlignment32Byte,
		ReadReconstructedIndices, &indices, UINT64_C(0xeffeffffe100), 2, true,
		&resolver) == Analyzer::Success);
	assert(staged.count == 7 && staged.ExpectedCount() == 7);

	const auto& depth = staged.operations[0];
	assert(depth.depth.clear && depth.renderStages.vertex.kernelStartPointer == 0
		&& PixelKernel(depth) == 0);
	const auto& sceneClear = staged.operations[staged.ClearIndex()];
	const auto& presentClear = staged.operations[staged.SecondClearIndex()];
	assert(sceneClear.rectangleClear
		&& sceneClear.renderStages.vertex.kernelStartPointer == 0
		&& PixelKernel(sceneClear) == 0x100);
	assert(presentClear.rectangleClear
		&& presentClear.renderStages.vertex.kernelStartPointer == 0
		&& PixelKernel(presentClear) == 0x100);

	for (size_t i = staged.TriangleIndex(); i <= staged.LastSceneDrawIndex(); ++i) {
		const auto& draw = staged.operations[i];
		assert(draw.renderStages.vertex.kernelStartPointer == 0x180);
		assert(PixelKernel(draw) == 0x500);
	}
	// ReadbackIndex() is a sentinel at 7 for this seven-operation scene. The
	// terminal presentation draw is the actual last operation (index 6).
	const auto& present = staged.operations[staged.count - 1];
	assert(present.renderStages.vertex.kernelStartPointer == 0xd80);
	assert(PixelKernel(present) == 0xec0);

	struct Program {
		const uint8_t* bytes;
		size_t size;
		ShaderPolicy::Stage stage;
	};
	const Program programs[] = {
		{kN100R7ClearFragment, sizeof(kN100R7ClearFragment), ShaderPolicy::kFragmentStage},
		{kRm006V81tVertexProgram, sizeof(kRm006V81tVertexProgram), ShaderPolicy::kVertexStage},
		{kV81TRm006Fragment, sizeof(kV81TRm006Fragment), ShaderPolicy::kFragmentStage},
		{kN100R7PresentVertex, sizeof(kN100R7PresentVertex), ShaderPolicy::kVertexStage},
		{kN100R7PresentFragment, sizeof(kN100R7PresentFragment), ShaderPolicy::kFragmentStage},
	};
	for (const Program& program : programs) {
		ShaderPolicy::Analysis analysis = {};
		size_t consumed = 0;
		assert(ShaderPolicy::FindProgramSpan(program.bytes, program.size,
			program.stage, analysis, consumed) == ShaderPolicy::Success);
		assert(consumed == program.size && analysis.instructionCount != 0);
		const ShaderPolicy::Stage wrongStage = program.stage == ShaderPolicy::kVertexStage
			? ShaderPolicy::kFragmentStage : ShaderPolicy::kVertexStage;
		assert(ShaderPolicy::FindProgramSpan(program.bytes, program.size,
			wrongStage, analysis, consumed) != ShaderPolicy::Success);
		assert(ShaderPolicy::FindProgramSpan(program.bytes, program.size - 16,
			program.stage, analysis, consumed) != ShaderPolicy::Success);
	}
}

static void
TestRm006SceneOperationCountIsBounded()
{
	ReconstructedIndices indices = {};
	Analyzer::BatchView view = {UINT64_C(0xeffeffff1000), kRm006Batch,
		sizeof(kRm006Batch)};
	Analyzer::Workspace workspace = {};
	Analyzer::StagedDrawAnalysis staged = {};
	Analyzer::Report report = {};
	assert(Analyzer::AnalyzeStagedTwoPassDraw(view,
		AllowReconstructedClientRanges, NULL, workspace, staged, &report,
		Analyzer::RenderStageState::kBtpAlignment32Byte,
		ReadReconstructedIndices, &indices, UINT64_C(0xeffeffffe100), 3, true)
		== Analyzer::InvalidArgument);
	assert(staged.count == 0);
	assert(Analyzer::AnalyzeStagedTwoPassDraw(view,
		AllowReconstructedClientRanges, NULL, workspace, staged, &report,
		Analyzer::RenderStageState::kBtpAlignment32Byte,
		ReadReconstructedIndices, &indices, UINT64_C(0xeffeffffe100), UINT8_MAX, true)
		== Analyzer::InvalidArgument);
	assert(staged.count == 0);
}

static void
TestExternalConstantRangeFailsClosed()
{
	ReconstructedIndices indices = {};
	Analyzer::BatchView view = {UINT64_C(0xeffeffff1000), kRm006Batch,
		sizeof(kRm006Batch)};
	Analyzer::Workspace workspace = {};
	Analyzer::StagedDrawAnalysis staged = {};
	Analyzer::Report report = {};
	ReconstructedExternalConstant external = ValidReconstructedConstants();
	external.entries[0].bytes = 63;
	Analyzer::PushConstantPolicy::ExternalSourceResolver resolver = {
		ResolveReconstructedExternalConstant, &external};
	assert(Analyzer::AnalyzeStagedTwoPassDraw(view,
		AllowReconstructedClientRanges, NULL, workspace, staged, &report,
		Analyzer::RenderStageState::kBtpAlignment32Byte,
		ReadReconstructedIndices, &indices, UINT64_C(0xeffeffffe100), 2, true,
		&resolver) == Analyzer::UnsupportedPacket);
	assert(staged.count == 0 && report.dwordOffset == 682);
}

static void
TestPushConstantExternalBoundsAndOverlap()
{
	uint32_t packet[Analyzer::PushConstantPolicy::kPacketDwords] = {};
	packet[0] = UINT32_C(0x78150409);
	packet[2] = UINT32_C(0x00020000); // slot 3: 2 x 32-byte units
	packet[9] = UINT32_C(0x400c0080);
	packet[10] = UINT32_C(0x00000007);
	ReconstructedExternalConstant constants = ValidReconstructedConstants();
	Analyzer::PushConstantPolicy::ExternalSourceResolver resolver = {
		ResolveReconstructedExternalConstant, &constants};
	Analyzer::PushConstantPolicy::Packet decoded = {};
	assert(!Analyzer::PushConstantPolicy::Decode(packet,
		Analyzer::PushConstantPolicy::kPacketDwords,
		Analyzer::PushConstantPolicy::kMocs, UINT64_C(0x3c0000000), 0x80000,
		decoded, NULL));
	assert(Analyzer::PushConstantPolicy::Decode(packet,
		Analyzer::PushConstantPolicy::kPacketDwords,
		Analyzer::PushConstantPolicy::kMocs, UINT64_C(0x3c0000000), 0x80000,
		decoded, &resolver));
	assert(decoded.externalHandles[3] == 9 && decoded.ranges[3].bytes == 64);
	const uint32_t* pixelPacket = kRm006Batch + 693;
	assert(Analyzer::PushConstantPolicy::Decode(pixelPacket,
		Analyzer::PushConstantPolicy::kPacketDwords,
		Analyzer::PushConstantPolicy::kMocs, UINT64_C(0x3c0000000), 0x80000,
		decoded, &resolver));
	assert(decoded.stage == Analyzer::PushConstantPolicy::Pixel
		&& decoded.externalHandles[1] == 0 && decoded.externalHandles[2] == 9
		&& decoded.externalHandles[3] == 9);
	// A source that partially aliases the internally authorized dynamic heap is
	// rejected even if the callback claims it belongs to an external allocation.
	assert(!Analyzer::PushConstantPolicy::Decode(packet,
		Analyzer::PushConstantPolicy::kPacketDwords,
		Analyzer::PushConstantPolicy::kMocs, UINT64_C(0x7400c00a0), 0x40,
		decoded, &resolver));
	packet[10] = UINT32_C(0xffff); // non-canonical high bits / address overflow
	assert(!Analyzer::PushConstantPolicy::Decode(packet,
		Analyzer::PushConstantPolicy::kPacketDwords,
		Analyzer::PushConstantPolicy::kMocs, UINT64_C(0x3c0000000), 0x80000,
		decoded, &resolver));
}

int
main()
{
	TestCapturedRm006SevenOperationSceneAndPerDrawAssociation();
	TestReconstructedSevenOperationShaderMap();
	TestRm006SceneOperationCountIsBounded();
	TestExternalConstantRangeFailsClosed();
	TestPushConstantExternalBoundsAndOverlap();
	return 0;
}
