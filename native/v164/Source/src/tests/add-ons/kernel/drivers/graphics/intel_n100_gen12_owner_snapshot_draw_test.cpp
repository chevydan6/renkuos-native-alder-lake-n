// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
using uint32 = uint32_t;
#include <stdio.h>
#include <string.h>

#include <IntelN100Gen12OwnerSnapshot.h>
#include <IntelN100Gen12SampledResourceResolver.h>

#include "intel_n100_rm001_r8_two_pass_fixture.h"
#include "intel_n100_cts_triangle_list_fixture.h"
#include "rm006_batch_fixture.h"

using Snapshot = IntelN100Gen12OwnerSnapshot;
using Validator = IntelN100Gen12RenderTargetValidator;
using Surface = IntelN100Gen12SampledSurfaceState;
using Effects = IntelN100Gen12ShaderEffectPolicy;
using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
using Policy = IntelN100Gen12PushConstantPolicy;
using Resolver = IntelN100Gen12SampledResourceResolver;
using TargetChain = IntelN100Gen12StagedTargetChain;

struct ReconstructedRm006Indices {
	uint16_t words[6762];
};

static bool
AllowReconstructedRm006ClientRange(void*, uint64_t, size_t)
{
	return true;
}

static bool
ReadReconstructedRm006Indices(void* context, uint64_t, size_t bytes,
	const uint8_t*& output, size_t& outputBytes)
{
	const auto* indices = static_cast<const ReconstructedRm006Indices*>(context);
	if (indices == NULL || bytes == 0 || bytes > sizeof(indices->words))
		return false;
	output = reinterpret_cast<const uint8_t*>(indices->words);
	outputBytes = bytes;
	return true;
}

struct ReconstructedRm006Constants {
	struct Entry { uint64_t address; size_t bytes; uint64_t handle; } entries[4];
	size_t count;
};

static uint64_t
ResolveReconstructedRm006Constant(void* context, uint64_t address, size_t bytes)
{
	const auto* mapping = static_cast<const ReconstructedRm006Constants*>(context);
	if (mapping == NULL)
		return 0;
	for (size_t i = 0; i < mapping->count; ++i) {
		if (mapping->entries[i].address == address && mapping->entries[i].bytes == bytes)
			return mapping->entries[i].handle;
	}
	return 0;
}

static bool
AnalyzeReconstructedV81WRm006(Analyzer::StagedDrawAnalysis& staged,
	Analyzer::Workspace& workspace, Analyzer::Report& report,
	ReconstructedRm006Indices& indices)
{
	// Index bytes, external uniform allocation/handle and all VM mappings are
	// reconstructed. The command words and addresses come from the retained V81W
	// fixture (SHA-256 recorded in rm006_batch_fixture.h).
	size_t index = 0;
	for (unsigned face = 0; face < 6; ++face) {
		for (unsigned row = 0; row < 23; ++row) {
			const unsigned first = face * 24 * 24 + row * 24;
			for (unsigned x = 0; x < 24; ++x) {
				indices.words[index++] = first + x;
				indices.words[index++] = first + x + 24;
			}
			indices.words[index++] = UINT16_MAX;
		}
	}
	if (index != sizeof(indices.words) / sizeof(indices.words[0]))
		return false;
	Analyzer::BatchView view = {UINT64_C(0xeffeffff1000), kRm006Batch,
		sizeof(kRm006Batch)};
	ReconstructedRm006Constants constants = {{{UINT64_C(0x7400c0080), 64, 9},
		{UINT64_C(0x3c0058260), 64, 9}, {UINT64_C(0x7400c0460), 64, 9},
		{UINT64_C(0x7400c02c0), 32, 9}}, 4};
	Analyzer::PushConstantPolicy::ExternalSourceResolver resolver = {
		ResolveReconstructedRm006Constant, &constants};
	return Analyzer::AnalyzeStagedTwoPassDraw(view,
		AllowReconstructedRm006ClientRange, NULL, workspace, staged, &report,
		Analyzer::RenderStageState::kBtpAlignment32Byte,
		ReadReconstructedRm006Indices, &indices, UINT64_C(0xeffeffffe100),
		2, true, &resolver) == Analyzer::Success;
}

static void SetSampleRecord(Resolver::RangeRecord& record,
	Resolver::RangeKind kind, uint16_t index, uint64_t address,
	size_t bytes, size_t stagingOffset, const Resolver::OwnerRange& owner);

struct SourceMemory {
	uint8_t vertexShader[32];
	uint8_t sampledVertexShader[48];
	uint8_t fragmentShader[16];
	uint8_t sampledFragmentShader[32];
	uint8_t vertexData[32];
	uint8_t indexData[8];
	uint8_t targetData[4096];
	uint8_t dynamicData[1024];
	uint8_t sampledDataA[4096];
	uint8_t sampledDataB[4096];
	uint8_t tableEntry[4];
	uint8_t surfaceState[Surface::kRenderSurfaceStateBytes];
};

static uint8_t sYsTargetBytes[262144];

static void
WriteDword(uint8_t* bytes, size_t dword, uint32_t value)
{
	memcpy(bytes + dword * sizeof(value), &value, sizeof(value));
}

static void
SetRawOwnerRange(Snapshot::RawBufferResolver::OwnerRange& owner,
	uint64_t handle, uint64_t address, size_t bytes)
{
	owner = {handle, true, address, bytes, address, bytes, 0};
}

static void
MakeRawView(size_t operation, uint64_t payloadAddress, uint64_t lease,
	uint64_t ticket, Snapshot::RawBufferReadView& view,
	Snapshot::RawBufferResolver::StageInput& input,
	Snapshot::RawBufferResolver::Output& output, uint8_t* staging,
	const IntelN100Gen12ShaderEffectPolicy::Analysis* shader,
	uint64_t surfaceBase, uint32_t btpOffset)
{
	memset(staging, 0, Snapshot::RawBufferResolver::kStagingBytes);
	input = {shader, (uint8_t)operation, lease, ticket, true, true, surfaceBase, true, btpOffset,
		true, 4, 32};
	const uint64_t entryAddress = surfaceBase + btpOffset + 12;
	const uint64_t descriptorAddress = surfaceBase + UINT64_C(0x400)
		+ (operation - 2) * 64;
	WriteDword(staging, 0, UINT32_C(0x400) + (uint32_t)(operation - 2) * 64);
	uint8_t* descriptor = staging + 4;
	WriteDword(descriptor, 0, UINT32_C(0x87fd4000));
	WriteDword(descriptor, 1, UINT32_C(0x60000000));
	WriteDword(descriptor, 2, UINT32_C(0x0000002f));
	WriteDword(descriptor, 8, (uint32_t)payloadAddress);
	WriteDword(descriptor, 9, (uint32_t)(payloadAddress >> 32));
	WriteDword(descriptor, 11, UINT32_C(0x30));
	SetRawOwnerRange(output.bindingEntryOwner, 100 + operation,
		entryAddress, sizeof(uint32_t));
	SetRawOwnerRange(output.descriptorOwner, 200 + operation,
		descriptorAddress, 64);
	SetRawOwnerRange(output.payloadOwner, 300 + operation,
		payloadAddress, 48);
	output.rootLease = lease;
	output.operationIndex = (uint8_t)operation;
	output.ticket = ticket;
	output.bindingEntryAddress = entryAddress;
	output.descriptorAddress = descriptorAddress;
	output.payloadAddress = payloadAddress;
	output.bindingEntryOffset = 0;
	output.descriptorOffset = 4;
	output.payloadOffset = 68;
	output.stagedBytes = Snapshot::RawBufferResolver::kStagingBytes;
	view = {(uint8_t)operation, &input, &output, staging,
		Snapshot::RawBufferResolver::kStagingBytes};
}

static void
MakeRawPlanFixture(Analyzer::StagedDrawAnalysis& staged,
	Snapshot::ShaderSpan (&shaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
	Snapshot::RawBufferReadView (&views)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
	Snapshot::RawBufferResolver::StageInput (&inputs)[3],
	Snapshot::RawBufferResolver::Output (&outputs)[3], uint8_t (&staging)[3][116])
{
	static const uint32_t btpOffsets[3] = {0x40, 0x80, 0xa0};
	static const uint64_t indexAddresses[3] = {
		UINT64_C(0x74405c000), UINT64_C(0x74401c000), UINT64_C(0x74403c000)};
	static IntelN100Gen12ShaderEffectPolicy::Analysis effects[3];
	memset(&staged, 0, sizeof(staged));
	memset(shaders, 0, sizeof(shaders));
	memset(views, 0, sizeof(views));
	staged.twoPass = true;
	staged.sceneDepthClear = true;
	staged.additionalSceneDraws = 2;
	staged.count = 7;
	for (size_t i = 0; i < 3; ++i) {
		const size_t op = i + 2;
		const uint64_t shaderGpu = UINT64_C(0x60000000) + i * 0x1000;
		effects[i] = {};
		effects[i].stage = IntelN100Gen12ShaderEffectPolicy::kVertexStage;
		effects[i].vertexRawReadSendCount = 3;
		effects[i].vertexRawReadBtiMask = UINT16_C(1) << 3;
		shaders[op] = {&effects[i], shaderGpu, 64, true};
		staged.operations[op].captured = true;
		staged.operations[op].singleDirectDraw = true;
		staged.operations[op].indexed = true;
		staged.operations[op].directDraw.indexed = true;
		staged.operations[op].directDraw.firstIndex = 0;
		staged.operations[op].directDraw.indexCount = 6762;
		staged.operations[op].indexBuffer.valid = true;
		staged.operations[op].indexBuffer.buffer = {indexAddresses[i], 13524, 2};
		staged.operations[op].indexRange = {indexAddresses[i], 13524};
		staged.operations[op].stateBaseAddress.knownBaseMask =
			Analyzer::StateBaseAddressState::kInstructionBase
			| Analyzer::StateBaseAddressState::kSurfaceStateBase;
		staged.operations[op].stateBaseAddress.values.instruction.address = 0;
		staged.operations[op].stateBaseAddress.values.surfaceState.address =
			UINT64_C(0x100000000);
		staged.operations[op].renderStages.vertex.stateKnown = true;
		staged.operations[op].renderStages.vertex.enabled = true;
		staged.operations[op].renderStages.vertex.simd8DispatchEnabled = true;
		staged.operations[op].renderStages.vertex.kernelStartPointer = shaderGpu;
		staged.operations[op].renderStages.vertex.bindingTablePointerKnown = true;
		staged.operations[op].renderStages.vertex.bindingTablePointerOffset = btpOffsets[i];
		staged.operations[op].renderStages.vertex.bindingTableEntryCount = 4;
		staged.operations[op].sourceLocations.vertexBindingTablePointer = {
			true, 0, 40 + op};
		MakeRawView(op, UINT64_C(0x200000000) + i * 0x1000, 42, 77,
			views[op], inputs[i], outputs[i], staging[i], &effects[i],
			UINT64_C(0x100000000), btpOffsets[i]);
	}
}

static void
TestRm006RawPlanKeepsThreeOperationViewsDistinctAndLeaseBound()
{
	Analyzer::StagedDrawAnalysis staged = {};
	Snapshot::ShaderSpan shaders[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	Snapshot::RawBufferReadView views[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	Snapshot::RawBufferResolver::StageInput inputs[3] = {};
	Snapshot::RawBufferResolver::Output outputs[3] = {};
	uint8_t staging[3][116] = {};
	MakeRawPlanFixture(staged, shaders, views, inputs, outputs, staging);
	Snapshot::StagedDrawPlan plan = {};
	assert(Snapshot::PlanRm006RawBufferReads(staged, shaders, views, 42, 77, plan));
	assert(plan.rawTicket == 77);
	for (size_t i = 2; i <= 4; ++i) {
		assert(plan.rawReads[i].operationIndex == i);
		assert(plan.rawReads[i].rootLease == 42 && plan.rawReads[i].ticket == 77);
		assert(plan.rawReads[i].bindingTablePointerOffset
			== staged.operations[i].renderStages.vertex.bindingTablePointerOffset);
		assert(plan.rawReads[i].indexRange.gpuAddress
			== staged.operations[i].indexRange.gpuAddress
			&& plan.rawReads[i].indexRange.byteSize == 13524);
		assert(memcmp(plan.rawReads[i].staging, staging[i - 2], 116) == 0);
	}

	Snapshot::RawBufferReadView swapped[Analyzer::StagedDrawAnalysis::kMaxOperationCount];
	memcpy(swapped, views, sizeof(swapped));
	swapped[2] = views[3];
	swapped[3] = views[2];
	plan = {};
	assert(!Snapshot::PlanRm006RawBufferReads(staged, shaders, swapped, 42, 77, plan));
	assert(plan.rawTicket == 0 && plan.rawReads[2].rootLease == 0);

	MakeRawPlanFixture(staged, shaders, views, inputs, outputs, staging);
	plan = {};
	inputs[1].ticket = 78;
	outputs[1].ticket = 78;
	assert(!Snapshot::PlanRm006RawBufferReads(staged, shaders, views, 42, 77, plan));
	MakeRawPlanFixture(staged, shaders, views, inputs, outputs, staging);
	plan = {};
	inputs[2].rootLease = 43;
	outputs[2].rootLease = 43;
	assert(!Snapshot::PlanRm006RawBufferReads(staged, shaders, views, 42, 77, plan));
	MakeRawPlanFixture(staged, shaders, views, inputs, outputs, staging);
	plan = {};
	views[2].stagingBytes = 115;
	assert(!Snapshot::PlanRm006RawBufferReads(staged, shaders, views, 42, 77, plan));
	MakeRawPlanFixture(staged, shaders, views, inputs, outputs, staging);
	plan = {};
	WriteDword(staging[0], 0, UINT32_C(0x401));
	assert(!Snapshot::PlanRm006RawBufferReads(staged, shaders, views, 42, 77, plan));
	MakeRawPlanFixture(staged, shaders, views, inputs, outputs, staging);
	plan = {};
	const uint64_t alias = UINT64_C(0x100000400);
	WriteDword(staging[1] + 4, 8, (uint32_t)alias);
	WriteDword(staging[1] + 4, 9, (uint32_t)(alias >> 32));
	outputs[1].payloadAddress = alias;
	SetRawOwnerRange(outputs[1].payloadOwner, 399, alias, 48);
	assert(!Snapshot::PlanRm006RawBufferReads(staged, shaders, views, 42, 77, plan));
	MakeRawPlanFixture(staged, shaders, views, inputs, outputs, staging);
	plan = {};
	outputs[2].payloadOwner.allocationBytes = 47;
	assert(!Snapshot::PlanRm006RawBufferReads(staged, shaders, views, 42, 77, plan));
	MakeRawPlanFixture(staged, shaders, views, inputs, outputs, staging);
	plan = {};
	outputs[0].operationIndex = 4;
	assert(!Snapshot::PlanRm006RawBufferReads(staged, shaders, views, 42, 77, plan));
	MakeRawPlanFixture(staged, shaders, views, inputs, outputs, staging);
	plan = {};
	inputs[1].operationIndex = 2;
	assert(!Snapshot::PlanRm006RawBufferReads(staged, shaders, views, 42, 77, plan));
	MakeRawPlanFixture(staged, shaders, views, inputs, outputs, staging);
	plan = {};
	views[0] = views[2]; // a RAW proof attached to the depth-clear operation
	assert(!Snapshot::PlanRm006RawBufferReads(staged, shaders, views, 42, 77, plan));
	MakeRawPlanFixture(staged, shaders, views, inputs, outputs, staging);
	plan = {};
	plan.rawReads[7].operationIndex = 6;
	assert(!Snapshot::PlanRm006RawBufferReads(staged, shaders, views, 42, 77, plan));
	MakeRawPlanFixture(staged, shaders, views, inputs, outputs, staging);
	plan = {};
	plan.rawReads[7].bindingTablePointerOffset = 0x40;
	assert(!Snapshot::PlanRm006RawBufferReads(staged, shaders, views, 42, 77, plan));
	MakeRawPlanFixture(staged, shaders, views, inputs, outputs, staging);
	plan = {};
	plan.rawReads[7].payloadOwner.offset = 1;
	assert(!Snapshot::PlanRm006RawBufferReads(staged, shaders, views, 42, 77, plan));
	MakeRawPlanFixture(staged, shaders, views, inputs, outputs, staging);
	plan = {};
	plan.rawTicket = 77;
	assert(!Snapshot::PlanRm006RawBufferReads(staged, shaders, views, 42, 77, plan));
}

static void
InitializeRm006RawLayoutPlan(Analyzer::StagedDrawAnalysis& staged,
	Snapshot::ShaderSpan (&shaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
	Snapshot::RawBufferReadView (&views)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
	Snapshot::RawBufferResolver::StageInput (&inputs)[3],
	Snapshot::RawBufferResolver::Output (&outputs)[3], uint8_t (&staging)[3][116],
	Snapshot::StagedDrawPlan& plan)
{
	MakeRawPlanFixture(staged, shaders, views, inputs, outputs, staging);
	for (size_t i = 0; i < 3; ++i) {
		for (size_t b = 0; b < 48; ++b)
			staging[i][68 + b] = (uint8_t)(0x40 + 17 * i + b);
	}
	plan = {};
	plan.twoPass = true;
	plan.surfaceHeap = 1;
	plan.sampledTextureDescriptorOffset = 0xc0;
	plan.spanCount = 2;
	plan.spans[0] = {0, 64, 4096, false, Snapshot::kCommand,
		UINT64_C(0xeffeffff1000), 64, {}, {}, 0, 0};
	plan.spans[1] = {4096, 0x400, 4096, false, Snapshot::kSurfaceState,
		0, 0, {}, {}, 0, 0};
	static const uint64_t indexAddresses[3] = {
		UINT64_C(0x74405c000), UINT64_C(0x74401c000), UINT64_C(0x74403c000)};
	for (size_t i = 0; i < 3; ++i) {
		const uint8_t span = (uint8_t)(i + 2);
		plan.operations[i + 2].indexBuffer = span;
		plan.spans[span] = {8192 + i * 16384, 13524, 16384, false,
			Snapshot::kIndexBuffer, indexAddresses[i], 13524, {}, {}, 0, 0};
	}
	plan.spanCount = 5;
	plan.imageBytes = 8192 + 3 * 16384;
	plan.imageMappingBytes = plan.imageBytes;
	assert(Snapshot::PlanRm006RawBufferReads(staged, shaders, views, 42, 77, plan));
}

static void
TestRm006FrozenRawPayloadLayoutAndRelocation()
{
	Analyzer::StagedDrawAnalysis staged = {};
	Snapshot::ShaderSpan shaders[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	Snapshot::RawBufferReadView views[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	Snapshot::RawBufferResolver::StageInput inputs[3] = {};
	Snapshot::RawBufferResolver::Output outputs[3] = {};
	uint8_t staging[3][116] = {};
	Snapshot::StagedDrawPlan plan = {};
	InitializeRm006RawLayoutPlan(staged, shaders, views, inputs, outputs, staging, plan);
	uint8_t expected[3][48] = {};
	for (size_t i = 0; i < 3; ++i) {
		for (size_t b = 0; b < sizeof(expected[i]); ++b)
			expected[i][b] = (uint8_t)(0x40 + 17 * i + b);
	}
	assert(Snapshot::PlanRm006RawRelocations(staged, shaders, 0x400, 42, 77, plan));
	assert(plan.spanCount == 8 && plan.imageBytes == 16 * 4096 + 48
		&& plan.imageMappingBytes == 17 * 4096);
	for (size_t i = 0; i < 3; ++i) {
		const size_t op = i + 2;
		assert(plan.spans[plan.operations[op].rawPayloadSpan].kind
			== Snapshot::kRawBufferRead);
		assert(plan.spans[plan.operations[op].rawPayloadSpan].sourceGpu
			== plan.rawReads[op].payloadAddress);
		assert(plan.operations[op].rawDescriptorOffset == 0x100 + 64 * i);
		assert(plan.operations[op].vertexBindingTableOffset
			== plan.rawReads[op].bindingTablePointerOffset);
	}

	alignas(4096) uint8_t owner[17 * 4096];
	memset(owner, 0x5a, sizeof(owner));
	Snapshot::OwnerImage image = {};
	image.cpuBase = owner;
	image.gpuBase = UINT64_C(0x50000000);
	image.imageBytes = plan.imageBytes;
	image.imageMappingBytes = plan.imageMappingBytes;
	image.lifetimeToken = 42;
	image.resourceCount = 7;
	image.resources[0] = {owner + 4096, image.gpuBase + 4096,
		plan.spans[plan.surfaceHeap].logicalBytes, 4096,
		false, Snapshot::kSurfaceState, 0, 0, {}, {}, 0};
	for (size_t i = 0; i < 3; ++i) {
		const size_t span = i + 2;
		image.resources[span - 1] = {owner + plan.spans[span].imageOffset,
			image.gpuBase + plan.spans[span].imageOffset, 13524, 16384, false,
			Snapshot::kIndexBuffer, plan.spans[span].sourceGpu,
			plan.spans[span].sourceBytes, {}, {}, 0};
	}
	for (size_t i = 0; i < 3; ++i) {
		const size_t op = i + 2;
		const uint8_t span = plan.operations[op].rawPayloadSpan;
		uint8_t* payloadBytes = owner + plan.spans[span].imageOffset;
		image.resources[span - 1] = {payloadBytes,
			image.gpuBase + plan.spans[span].imageOffset, 48, 4096,
			false, Snapshot::kRawBufferRead, plan.spans[span].sourceGpu,
			plan.spans[span].sourceBytes, {}, {}, 0};
	}
	uint8_t payloadBefore[3][4096];
	for (size_t i = 0; i < 3; ++i) {
		const size_t span = plan.operations[i + 2].rawPayloadSpan;
		memcpy(payloadBefore[i], owner + plan.spans[span].imageOffset, 4096);
	}
	Snapshot::StagedDrawPlan outOfRangeSpan = plan;
	outOfRangeSpan.spanCount = 255;
	outOfRangeSpan.operations[2].rawPayloadSpan = 200;
	assert(!Snapshot::CopyRm006FrozenRawPayload(image, outOfRangeSpan, 2, 42, 77));
	assert(memcmp(payloadBefore[0], owner + plan.spans[plan.operations[2].rawPayloadSpan].imageOffset,
		sizeof(payloadBefore[0])) == 0);
	Snapshot::StagedDrawPlan wrongTicket = plan;
	wrongTicket.rawTicket = 78;
	assert(!Snapshot::CopyRm006FrozenRawPayload(image, wrongTicket, 2, 42, 77));
	Snapshot::StagedDrawPlan wrongOwner = plan;
	wrongOwner.rawReads[2].payloadOwner.handle = 0;
	assert(!Snapshot::CopyRm006FrozenRawPayload(image, wrongOwner, 2, 42, 77));
	assert(!Snapshot::CopyRm006FrozenRawPayload(image, plan, 2, 43, 77));
	Snapshot::StagedDrawPlan wrongIndexAssociation = plan;
	wrongIndexAssociation.operations[2].indexBuffer = 3;
	assert(!Snapshot::CopyRm006FrozenRawPayload(image, wrongIndexAssociation,
		2, 42, 77));
	Snapshot::StagedDrawPlan wrongRawSource = plan;
	wrongRawSource.spans[plan.operations[2].rawPayloadSpan].sourceGpu += 48;
	assert(!Snapshot::CopyRm006FrozenRawPayload(image, wrongRawSource, 2, 42, 77));
	Snapshot::StagedDrawPlan badDescriptorBounds = plan;
	badDescriptorBounds.operations[2].rawDescriptorOffset = 0x400;
	assert(!Snapshot::CopyRm006FrozenRawPayload(image, badDescriptorBounds,
		2, 42, 77));
	Snapshot::OwnerImage wrongAccess = image;
	wrongAccess.resources[4].gpuWrites = true;
	assert(!Snapshot::CopyRm006FrozenRawPayload(wrongAccess, plan, 2, 42, 77));
	Snapshot::OwnerImage wrongLifetime = image;
	wrongLifetime.lifetimeToken = 43;
	assert(!Snapshot::CopyRm006FrozenRawPayload(wrongLifetime, plan, 2, 42, 77));
	Snapshot::OwnerImage wrongSpanPointer = image;
	wrongSpanPointer.resources[4].ownerCpu = owner + plan.spans[5].imageOffset + 1;
	assert(!Snapshot::CopyRm006FrozenRawPayload(wrongSpanPointer, plan, 2, 42, 77));
	assert(memcmp(payloadBefore[0], owner + plan.spans[plan.operations[2].rawPayloadSpan].imageOffset,
		sizeof(payloadBefore[0])) == 0);
	memset(staging, 0xa5, sizeof(staging)); // client-side source storage changed.

	for (size_t i = 0; i < 3; ++i) {
		const size_t op = i + 2;
		const size_t span = plan.operations[op].rawPayloadSpan;
		uint8_t* payloadBytes = owner + plan.spans[span].imageOffset;
		assert(Snapshot::CopyRm006FrozenRawPayload(image, plan, op, 42, 77));
		assert(memcmp(payloadBytes, expected[i], 48) == 0);
		for (size_t b = 48; b < 4096; ++b)
			assert(payloadBytes[b] == 0);
	}
	assert(Snapshot::BuildRm006RawSurfaceRelocations(image, staged, shaders,
		plan, 42, 77));
	assert(Snapshot::ValidateRm006RawRelocations(image, staged, shaders,
		plan, 42, 77));
	Snapshot::OwnerImage badGpuImage = image;
	badGpuImage.gpuBase = (UINT64_C(1) << 48) - 2048;
	assert(!Snapshot::ValidateRm006RawRelocations(badGpuImage, staged, shaders,
		plan, 42, 77));
	Snapshot::OwnerImage badAliasImage = image;
	badAliasImage.resources[4].ownerCpu = owner + plan.spans[5].imageOffset + 1;
	assert(!Snapshot::ValidateRm006RawRelocations(badAliasImage, staged, shaders,
		plan, 42, 77));
	const uint8_t badSurfaceValues[] = {0, 0xff};
	for (uint8_t badSurface : badSurfaceValues) {
		Snapshot::StagedDrawPlan bad = plan;
		bad.surfaceHeap = badSurface;
		assert(!Snapshot::ValidateRm006RawRelocations(image, staged, shaders,
			bad, 42, 77));
		assert(!Snapshot::BuildRm006RawSurfaceRelocations(image, staged, shaders,
			bad, 42, 77));
	}

	uint8_t originalHeap[0x400];
	memcpy(originalHeap, owner + 4096, sizeof(originalHeap));
	auto rejectWithoutHeapMutation = [&](Snapshot::OwnerImage invalid) {
		assert(!Snapshot::BuildRm006RawSurfaceRelocations(invalid, staged,
			shaders, plan, 42, 77));
		assert(memcmp(originalHeap, owner + 4096, sizeof(originalHeap)) == 0);
	};
	auto rejectMalformedPlanWithoutHeapMutation =
		[&](const Snapshot::StagedDrawPlan& invalid) {
			assert(!Snapshot::BuildRm006RawSurfaceRelocations(image, staged,
				shaders, invalid, 42, 77));
			assert(!Snapshot::ValidateRm006RawRelocations(image, staged,
				shaders, invalid, 42, 77));
			assert(memcmp(originalHeap, owner + 4096, sizeof(originalHeap)) == 0);
		};
	Snapshot::StagedDrawPlan wrongIndexSpan = plan;
	wrongIndexSpan.operations[2].indexBuffer = 3;
	rejectMalformedPlanWithoutHeapMutation(wrongIndexSpan);
	Snapshot::StagedDrawPlan wrongIndexSource = plan;
	++wrongIndexSource.spans[wrongIndexSource.operations[2].indexBuffer].sourceGpu;
	rejectMalformedPlanWithoutHeapMutation(wrongIndexSource);
	Snapshot::StagedDrawPlan badBtpAlignment = plan;
	badBtpAlignment.operations[2].vertexBindingTableOffset += 4;
	rejectMalformedPlanWithoutHeapMutation(badBtpAlignment);
	Snapshot::StagedDrawPlan badDescriptorAlignment = plan;
	++badDescriptorAlignment.operations[2].rawDescriptorOffset;
	rejectMalformedPlanWithoutHeapMutation(badDescriptorAlignment);
	Snapshot::StagedDrawPlan zeroDescriptorOffset = plan;
	zeroDescriptorOffset.operations[2].rawDescriptorOffset = 0;
	rejectMalformedPlanWithoutHeapMutation(zeroDescriptorOffset);
	Snapshot::StagedDrawPlan duplicatePayloadSpan = plan;
	duplicatePayloadSpan.operations[3].rawPayloadSpan =
		duplicatePayloadSpan.operations[2].rawPayloadSpan;
	rejectMalformedPlanWithoutHeapMutation(duplicatePayloadSpan);
	Snapshot::StagedDrawPlan duplicateBindingTable = plan;
	duplicateBindingTable.operations[3].vertexBindingTableOffset =
		duplicateBindingTable.operations[2].vertexBindingTableOffset;
	duplicateBindingTable.rawReads[3].bindingTablePointerOffset =
		duplicateBindingTable.rawReads[2].bindingTablePointerOffset;
	rejectMalformedPlanWithoutHeapMutation(duplicateBindingTable);
	Snapshot::StagedDrawPlan duplicateDescriptor = plan;
	duplicateDescriptor.operations[3].rawDescriptorOffset =
		duplicateDescriptor.operations[2].rawDescriptorOffset;
	rejectMalformedPlanWithoutHeapMutation(duplicateDescriptor);
	Snapshot::StagedDrawPlan stalePayloadProof = plan;
	stalePayloadProof.rawReads[2].payloadOwner.requestedBytes = 47;
	rejectMalformedPlanWithoutHeapMutation(stalePayloadProof);
	Snapshot::OwnerImage badLifetime = image;
	badLifetime.lifetimeToken = 0;
	rejectWithoutHeapMutation(badLifetime);
	Snapshot::OwnerImage badCpuWrap = image;
	badCpuWrap.cpuBase = (void*)(UINTPTR_MAX - 16);
	rejectWithoutHeapMutation(badCpuWrap);
	Snapshot::OwnerImage badImageSize = image;
	badImageSize.imageMappingBytes -= 4096;
	rejectWithoutHeapMutation(badImageSize);
	Snapshot::OwnerImage badLogicalImageSize = image;
	--badLogicalImageSize.imageBytes;
	rejectWithoutHeapMutation(badLogicalImageSize);
	Snapshot::OwnerImage badSurfacePointer = image;
	badSurfacePointer.resources[0].ownerCpu = owner + 4096 + 1;
	rejectWithoutHeapMutation(badSurfacePointer);
	Snapshot::OwnerImage badSurfaceSize = image;
	--badSurfaceSize.resources[0].byteSize;
	rejectWithoutHeapMutation(badSurfaceSize);
	Snapshot::OwnerImage badPayloadGpu = image;
	++badPayloadGpu.resources[4].ownerGpu;
	rejectWithoutHeapMutation(badPayloadGpu);
	Snapshot::OwnerImage badPayloadPointer = image;
	badPayloadPointer.resources[4].ownerCpu = (uint8_t*)
		badPayloadPointer.resources[4].ownerCpu + 1;
	rejectWithoutHeapMutation(badPayloadPointer);
	Snapshot::OwnerImage badPayloadMapping = image;
	--badPayloadMapping.resources[4].mappingBytes;
	rejectWithoutHeapMutation(badPayloadMapping);
	Snapshot::OwnerImage badPayloadKind = image;
	badPayloadKind.resources[4].kind = Snapshot::kSampledImage;
	rejectWithoutHeapMutation(badPayloadKind);
	Snapshot::OwnerImage badPayloadAccess = image;
	badPayloadAccess.resources[4].gpuWrites = true;
	rejectWithoutHeapMutation(badPayloadAccess);
	Snapshot::OwnerImage badPayloadSource = image;
	++badPayloadSource.resources[4].sourceGpu;
	rejectWithoutHeapMutation(badPayloadSource);
	Snapshot::StagedDrawPlan malformed = plan;
	malformed.rawReads[3].staging[4 + 8] ^= 1;
	assert(!Snapshot::BuildRm006RawSurfaceRelocations(image, staged, shaders,
		malformed, 42, 77));
	assert(memcmp(originalHeap, owner + 4096, sizeof(originalHeap)) == 0);
	assert(!Snapshot::ValidateRm006RawRelocations(image, staged, shaders,
		plan, 43, 77));
	assert(!Snapshot::ValidateRm006RawRelocations(image, staged, shaders,
		plan, 42, 78));
	Snapshot::StagedDrawPlan wrongLease = plan;
	wrongLease.rawReads[2].rootLease = 43;
	assert(!Snapshot::BuildRm006RawSurfaceRelocations(image, staged, shaders,
		wrongLease, 42, 77));
	IntelN100Gen12ShaderEffectPolicy::Analysis alteredEffects =
		*shaders[3].effects;
	alteredEffects.vertexRawReadSendCount = 2;
	Snapshot::ShaderSpan alteredShaders[Analyzer::StagedDrawAnalysis::kMaxOperationCount];
	memcpy(alteredShaders, shaders, sizeof(shaders));
	alteredShaders[3].effects = &alteredEffects;
	assert(!Snapshot::ValidateRm006RawRelocations(image, staged, alteredShaders,
		plan, 42, 77));

	const size_t op = 3;
	const uint32_t table = plan.operations[op].vertexBindingTableOffset;
	const uint32_t descriptorOffset = plan.operations[op].rawDescriptorOffset;
	WriteDword(owner + 4096 + table, 3, descriptorOffset + 64);
	assert(!Snapshot::ValidateRm006RawRelocations(image, staged, shaders,
		plan, 42, 77));
	WriteDword(owner + 4096 + table, 3, descriptorOffset);
	WriteDword(owner + 4096 + descriptorOffset, 2, UINT32_C(0x2e));
	assert(!Snapshot::ValidateRm006RawRelocations(image, staged, shaders,
		plan, 42, 77));
	assert(Snapshot::BuildRm006RawSurfaceRelocations(image, staged, shaders,
		plan, 42, 77));
	owner[plan.spans[plan.operations[op].rawPayloadSpan].imageOffset] ^= 1;
	assert(!Snapshot::ValidateRm006RawRelocations(image, staged, shaders,
		plan, 42, 77));

	Analyzer::StagedDrawAnalysis copied = staged;
	for (size_t i = 2; i <= 4; ++i) {
		copied.operations[i].renderStages.vertex.bindingTablePointerOffset =
			plan.operations[i].vertexBindingTableOffset;
		const Snapshot::ResourceRange& index =
			image.resources[plan.operations[i].indexBuffer - 1];
		copied.operations[i].indexRange.gpuAddress = index.ownerGpu;
		copied.operations[i].indexRange.byteSize = index.byteSize;
		copied.operations[i].indexBuffer.buffer.gpuAddress = index.ownerGpu;
		copied.operations[i].indexBuffer.buffer.byteSize = index.byteSize;
	}
	uint8_t imageBeforeValidation[17 * 4096];
	memcpy(imageBeforeValidation, owner, sizeof(imageBeforeValidation));
	assert(Snapshot::ValidateRm006RawCommandBtp(image, staged, copied, plan,
		42, 77));
	assert(memcmp(imageBeforeValidation, owner, sizeof(imageBeforeValidation)) == 0);
	Analyzer::StagedDrawAnalysis wrongIndexAddress = copied;
	wrongIndexAddress.operations[3].indexRange.gpuAddress += 4096;
	assert(!Snapshot::ValidateRm006RawCommandBtp(image, staged,
		wrongIndexAddress, plan, 42, 77));
	assert(memcmp(imageBeforeValidation, owner, sizeof(imageBeforeValidation)) == 0);
	Analyzer::StagedDrawAnalysis wrongIndexSize = copied;
	wrongIndexSize.operations[4].indexRange.byteSize--;
	assert(!Snapshot::ValidateRm006RawCommandBtp(image, staged,
		wrongIndexSize, plan, 42, 77));
	assert(memcmp(imageBeforeValidation, owner, sizeof(imageBeforeValidation)) == 0);
	Analyzer::StagedDrawAnalysis wrongIndexBufferOwner = copied;
	wrongIndexBufferOwner.operations[2].indexBuffer.buffer.gpuAddress += 4096;
	assert(!Snapshot::ValidateRm006RawCommandBtp(image, staged,
		wrongIndexBufferOwner, plan, 42, 77));
	assert(memcmp(imageBeforeValidation, owner, sizeof(imageBeforeValidation)) == 0);
	Analyzer::StagedDrawAnalysis wrongIndexBufferSize = copied;
	wrongIndexBufferSize.operations[2].indexBuffer.buffer.byteSize--;
	assert(!Snapshot::ValidateRm006RawCommandBtp(image, staged,
		wrongIndexBufferSize, plan, 42, 77));
	assert(memcmp(imageBeforeValidation, owner, sizeof(imageBeforeValidation)) == 0);
	Snapshot::OwnerImage wrongOwnerImage = image;
	wrongOwnerImage.resources[1].ownerGpu += 4096;
	assert(!Snapshot::ValidateRm006RawCommandBtp(wrongOwnerImage, staged,
		copied, plan, 42, 77));
	assert(memcmp(imageBeforeValidation, owner, sizeof(imageBeforeValidation)) == 0);
	Snapshot::StagedDrawPlan wrongSourceAddress = plan;
	wrongSourceAddress.spans[wrongSourceAddress.operations[3].indexBuffer]
		.sourceGpu += 4096;
	assert(!Snapshot::ValidateRm006RawCommandBtp(image, staged, copied,
		wrongSourceAddress, 42, 77));
	assert(memcmp(imageBeforeValidation, owner, sizeof(imageBeforeValidation)) == 0);
	assert(!Snapshot::ValidateRm006RawCommandBtp(image, staged, copied, plan,
		43, 77));
	assert(!Snapshot::ValidateRm006RawCommandBtp(image, staged, copied, plan,
		42, 78));
	assert(memcmp(imageBeforeValidation, owner, sizeof(imageBeforeValidation)) == 0);
	copied.operations[3].renderStages.vertex.bindingTablePointerOffset =
		plan.operations[2].vertexBindingTableOffset;
	assert(!Snapshot::ValidateRm006RawCommandBtp(image, staged, copied, plan,
		42, 77));
	assert(memcmp(imageBeforeValidation, owner, sizeof(imageBeforeValidation)) == 0);
	copied.operations[3].renderStages.vertex.bindingTablePointerOffset = 0;
	assert(!Snapshot::ValidateRm006RawCommandBtp(image, staged, copied, plan,
		42, 77));
	assert(memcmp(imageBeforeValidation, owner, sizeof(imageBeforeValidation)) == 0);

	uint32_t command[128] = {};
	assert(Snapshot::RelocateRm006RawVertexBtp(command, sizeof(command), staged,
		plan));
	for (size_t i = 2; i <= 4; ++i)
		assert(command[staged.operations[i].sourceLocations.vertexBindingTablePointer.dwordOffset]
			== plan.operations[i].vertexBindingTableOffset);
	uint32_t rejectedCommand[128] = {};
	rejectedCommand[staged.operations[4].sourceLocations.vertexBindingTablePointer.dwordOffset]
		= 1;
	assert(!Snapshot::RelocateRm006RawVertexBtp(rejectedCommand,
		sizeof(rejectedCommand), staged, plan));
	assert(rejectedCommand[staged.operations[2].sourceLocations.vertexBindingTablePointer.dwordOffset]
		== 0);

	InitializeRm006RawLayoutPlan(staged, shaders, views, inputs, outputs, staging, plan);
	const size_t originalSpanCount = plan.spanCount;
	const size_t originalImageBytes = plan.imageBytes;
	plan.spans[0].sourceGpu = plan.rawReads[2].payloadAddress;
	plan.spans[0].sourceBytes = 48;
	assert(!Snapshot::PlanRm006RawRelocations(staged, shaders, 0x400, 42, 77, plan));
	assert(plan.spanCount == originalSpanCount && plan.imageBytes == originalImageBytes
		&& plan.operations[2].rawPayloadSpan == 0);

	InitializeRm006RawLayoutPlan(staged, shaders, views, inputs, outputs, staging, plan);
	assert(!Snapshot::PlanRm006RawRelocations(staged, shaders, 0x120, 42, 77, plan));
	assert(plan.spanCount == 5 && plan.imageBytes == 8192 + 3 * 16384);
	InitializeRm006RawLayoutPlan(staged, shaders, views, inputs, outputs, staging, plan);
	plan.spanCount = Snapshot::kMaxResources - 2;
	assert(!Snapshot::PlanRm006RawRelocations(staged, shaders, 0x400, 42, 77, plan));
	assert(plan.spanCount == Snapshot::kMaxResources - 2
		&& plan.imageBytes == 8192 + 3 * 16384
		&& plan.imageMappingBytes == 8192 + 3 * 16384);
}

static void
TestRm006SevenOperationOwnerMapping(
	const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount])
{
	Analyzer::StagedDrawAnalysis capturedStaged = {};
	ReconstructedRm006Indices capturedIndices = {};
	Analyzer::Workspace capturedWorkspace = {};
	Analyzer::Report capturedReport = {};
	assert(AnalyzeReconstructedV81WRm006(capturedStaged, capturedWorkspace,
		capturedReport, capturedIndices));
	assert(capturedStaged.twoPass && capturedStaged.sceneDepthClear
		&& capturedStaged.count == 7 && capturedStaged.additionalSceneDraws == 2
		&& capturedStaged.ExpectedCount() == 7);
	for (size_t i = 0; i < 7; ++i)
		assert(capturedStaged.operations[i].captured
			&& capturedStaged.operations[i].sourceLocations.primitivePacket.valid);
	// These assertions come from the actual retained V81W command bytes after
	// analyzer parsing. Resource mappings, target allocations, depth owner range,
	// shader effect records and sampled resolver records below are reconstructed.
	assert(capturedStaged.operations[0].depth.footprint.width == 512
		&& capturedStaged.operations[0].depth.footprint.height == 384
		&& capturedStaged.operations[0].depth.footprint.bytes == 786432);
	static const size_t capturedPrimitiveDwords[7] = {241,457,712,764,816,1041,1252};
	static const size_t capturedFetchCounts[7] = {2,2,2,2,2,2,0};
	for (size_t i = 0; i < 7; ++i) {
		assert(capturedStaged.operations[i].sourceLocations.primitivePacket.dwordOffset
			== capturedPrimitiveDwords[i]);
		assert(capturedStaged.operations[i].fetchRangeCount == capturedFetchCounts[i]);
	}
	Analyzer::StagedDrawAnalysis staged = {};
	Snapshot::Depth::Sequence depth = {};
	depth.attachment.width = 512;
	depth.attachment.height = 384;
	depth.attachment.rowPitch = 2048;
	depth.attachment.base = UINT64_C(0x71000000);
	depth.attachment.bytes = 786432;
	depth.attachment.owner = {90, true, UINT64_C(0x71000000), 786432,
		UINT64_C(0x71000000), 786432, 0};
	depth.clearSetup = {true, 0, 2};
	depth.drawSetup = {true, 0, 70};
	depth.rootLease = 42;
	depth.ticket = 77;
	staged.twoPass = true;
	staged.sceneDepthClear = true;
	staged.additionalSceneDraws = 2;
	staged.count = 7;
	const uint32_t primitiveDwords[7] = {40, 60, 108, 120, 132, 160, 180};
	for (size_t i = 0; i < 7; ++i) {
		staged.operations[i].captured = true;
		staged.operations[i].sourceLocations.primitivePacket = {true, 0,
			primitiveDwords[i]};
			auto& sba = staged.operations[i].stateBaseAddress;
			sba.knownBaseMask = Analyzer::StateBaseAddressState::kInstructionBase
				| Analyzer::StateBaseAddressState::kSurfaceStateBase
				| Analyzer::StateBaseAddressState::kDynamicStateBase;
			sba.knownSizeMask = Analyzer::StateBaseAddressState::kInstructionSize
				| Analyzer::StateBaseAddressState::kDynamicStateSize;
			sba.values.instruction.address = UINT64_C(0x60000000);
			sba.values.instruction.modifyEnable = true;
			sba.values.instructionSizeUnits = 4;
			sba.values.surfaceState.address = UINT64_C(0x100000000);
			sba.values.surfaceState.modifyEnable = true;
			sba.values.dynamicState.address = UINT64_C(0x200000000);
			sba.values.dynamicState.modifyEnable = true;
			sba.values.dynamicStateSizeUnits = 1;
			sba.values.dynamicStateSizeModifyEnable = true;
			auto& locations = staged.operations[i].sourceLocations;
			locations.sbaInstruction = {true, 0, 4};
			locations.sbaInstructionSize = {true, 0, 10};
			locations.sbaSurface = {true, 0, 16};
			locations.sbaDynamicState = {true, 0, 22};
			locations.sbaDynamicStateSize = {true, 0, 28};
	}
	staged.operations[0].depth.clear = true;
	staged.operations[0].depth.access.write = true;
	staged.operations[0].depth.access.compare = Snapshot::Depth::kAlways;
	staged.operations[0].depth.setup = depth.clearSetup;
		staged.operations[0].depth.setupSync = {true, 0, 26};
		staged.operations[0].depth.control = {true, 0, 32};
	staged.operations[0].depth.footprint = {512, 384, 2048,
		UINT64_C(0x71000000), 786432};
	staged.operations[1].rectangleClear = true;
	staged.operations[5].rectangleClear = true;
	staged.operations[6].singleDirectDraw = true;
	for (size_t i = 2; i <= 4; ++i) {
		staged.operations[i].depth.setup = depth.drawSetup;
		staged.operations[i].depth.access.write = true;
		staged.operations[i].depth.access.test = true;
		staged.operations[i].depth.access.compare = Snapshot::Depth::kLess;
			staged.operations[i].depth.setupSync = {true, 0, 94};
			staged.operations[i].depth.control = {true, 0, 100};
		staged.operations[i].depth.footprint = {512, 384, 2048,
			UINT64_C(0x71000000), 786432};
	}
	staged.depthClearFlush = {true, 0, 47};
	staged.clearFlush = {true, 0, 67};
	staged.renderFlush = {true, 0, 140};
	staged.samplerInvalidate = {true, 0, 150};
	staged.secondClearFlush = {true, 0, 167};
	staged.secondRenderFlush = {true, 0, 187};
	staged.terminalDisable = {true, 0, 195};
	staged.scratchWrites.count = 1;
	staged.scratchWrites.address = UINT64_C(0x78000000);

	Snapshot::StagedDrawPlan plan = {};
	plan.twoPass = true;
	plan.rawTicket = 77;
	plan.spanCount = 26;
	plan.depth = 5;
	plan.attachment = 6;
	plan.readback = 7;
	plan.surfaceHeap = 8;
	plan.sampled.payloadCount = 1;
	plan.sampled.payloads[0].surfaceBlockOffset = 0xc0;
	plan.spans[5] = {0x10000, 786432, 786432, true, Snapshot::kDepthAttachment,
		UINT64_C(0x71000000), 786432, {}, {}, 0, 0};
	plan.spans[6] = {0x11000, (size_t)targets[1].Target().requestedBytes,
		(size_t)targets[1].Target().requestedBytes, true, Snapshot::kRenderTarget,
		targets[1].Target().requestedAddress, targets[1].Target().requestedBytes,
		{}, {}, 0, 0};
	plan.spans[7] = {0x51000, (size_t)targets[5].Target().requestedBytes,
		(size_t)targets[5].Target().requestedBytes, true, Snapshot::kRenderTarget,
		targets[5].Target().requestedAddress, targets[5].Target().requestedBytes,
		{}, {}, 0, 0};
	plan.spans[8] = {0x91000, 0x800, 4096, false, Snapshot::kSurfaceState,
		0, 0, {}, {}, 0, 0};
	const uint64_t indexAddresses[3] = {
		UINT64_C(0x74405c000), UINT64_C(0x74401c000), UINT64_C(0x74403c000)};
	const uint64_t fetchAddresses[3] = {
		UINT64_C(0x744040000), UINT64_C(0x744000000), UINT64_C(0x744020000)};
	const uint32_t btpOffsets[3] = {0x40, 0x80, 0xa0};
	for (size_t n = 0; n < 3; ++n) {
		const size_t op = n + 2;
		const size_t indexSpan = n + 9;
		const size_t fetchSpan = n + 12;
		const size_t vertexSpan = n + 15;
		const size_t fragmentSpan = n + 18;
		const size_t payloadSpan = n + 2;
		const size_t descriptorOffset = 0x300 + n * 64;
		staged.operations[op].singleDirectDraw = true;
		staged.operations[op].indexed = true;
		staged.operations[op].directDraw.indexed = true;
		staged.operations[op].directDraw.indexCount = 6762;
		staged.operations[op].indexBuffer.valid = true;
		staged.operations[op].indexBuffer.buffer = {indexAddresses[n], 13524, 2};
		staged.operations[op].indexRange = {indexAddresses[n], 13524};
		staged.operations[op].fetchRangeCount = 1;
		staged.operations[op].fetchRanges[0] = {1, fetchAddresses[n], 41472};
		staged.operations[op].renderStages.vertex.bindingTablePointerKnown = true;
		staged.operations[op].renderStages.vertex.bindingTableEntryCount = 4;
		staged.operations[op].renderStages.vertex.bindingTablePointerOffset = btpOffsets[n];
		staged.operations[op].sourceLocations.vertexBindingTablePointer = {
			true, 0, (uint32_t)(31 + op)};
		plan.spans[indexSpan] = {0x100000 + n * 4096, 13524, 4096, false,
			Snapshot::kIndexBuffer, indexAddresses[n], 13524, {}, {}, 0, 0};
		plan.spans[fetchSpan] = {0x110000 + n * 4096, 41472, 45056, false,
			Snapshot::kVertexFetch, fetchAddresses[n], 41472, {}, {}, 0, 0};
		plan.spans[vertexSpan] = {0x200000 + n * 4096, 64, 4096, false,
			Snapshot::kVertexShader, UINT64_C(0x60000000) + n * 4096, 64, {}, {}, 0, 0};
		plan.spans[fragmentSpan] = {0x210000 + n * 4096, 64, 4096, false,
			Snapshot::kFragmentShader, UINT64_C(0x61000000) + n * 4096, 64, {}, {}, 0, 0};
		plan.spans[payloadSpan] = {0x220000 + n * 4096, 48, 4096, false,
			Snapshot::kRawBufferRead, UINT64_C(0x62000000) + n * 4096, 48, {}, {}, 0, 0};
		auto& operation = plan.operations[op];
		operation.indexBuffer = (uint8_t)indexSpan;
		operation.vertexFetch[0] = (uint8_t)fetchSpan;
		operation.vertexProgram = (uint8_t)vertexSpan;
		operation.fragmentProgram = (uint8_t)fragmentSpan;
		operation.rawPayloadSpan = (uint8_t)payloadSpan;
		operation.rawDescriptorOffset = (uint32_t)descriptorOffset;
		operation.vertexBindingTableOffset = btpOffsets[n];
		plan.rawReads[op].operationIndex = (uint8_t)op;
		plan.rawReads[op].rootLease = 42;
		plan.rawReads[op].ticket = 77;
		plan.rawReads[op].indexRange = staged.operations[op].indexRange;
		plan.rawReads[op].bindingTablePointerOffset = btpOffsets[n];
	}

	// Production replays the map on the fully planned image. The dynamic
	// heap offsets for sampling the scene must survive both passes.
	plan.attachmentDescriptorOffset = 0x180;
	plan.presentClearDescriptorOffset = 0x1c0;
	plan.sceneDrawDescriptorOffset = 0x200;
	plan.readbackDescriptorOffset = 0x240;
	plan.operations[6].samplerOffset = 0x100;
	plan.operations[6].borderOffset = 0x140;
	assert(Snapshot::PlanRm006SceneOperationMap(staged, depth, targets, plan, 5, 6, 7,
		0x200, 0x240, 42, 77, 4096));
	assert(plan.operations[1].targetDescriptorOffset == 0x180
		&& plan.operations[2].targetDescriptorOffset == 0x200
		&& plan.operations[4].targetDescriptorOffset == 0x200
		&& plan.operations[5].targetDescriptorOffset == 0x1c0
		&& plan.operations[6].targetDescriptorOffset == 0x240);
	const uint32_t invalidOffsets[] = {0, 0x40, 0xc0, 0x200, 0x300, 0x800};
	for (const uint32_t invalid : invalidOffsets) {
		auto alias = plan;
		alias.attachmentDescriptorOffset = invalid;
		const auto before = alias;
		assert(!Snapshot::PlanRm006SceneOperationMap(staged, depth, targets, alias,
			5, 6, 7, 0x200, 0x240, 42, 77, 4096));
		assert(memcmp(&alias, &before, sizeof(alias)) == 0);
	}
	assert(plan.operations[6].samplerOffset == 0x100
		&& plan.operations[6].borderOffset == 0x140);
	const auto replay = plan;
	assert(Snapshot::PlanRm006SceneOperationMap(staged, depth, targets, plan, 5, 6, 7,
		0x200, 0x240, 42, 77, 4096));
	assert(memcmp(&replay, &plan, sizeof(plan)) == 0);
	assert(plan.depth == 5 && plan.attachment == 6 && plan.readback == 7);
	assert(plan.operations[0].targetSpan == 5
		&& plan.operations[1].targetSpan == 6
		&& plan.operations[2].targetSpan == 6
		&& plan.operations[3].targetSpan == 6
		&& plan.operations[4].targetSpan == 6
		&& plan.operations[5].targetSpan == 7
		&& plan.operations[6].targetSpan == 7);
	assert(plan.operations[6].sampledSourceSpan == 6
		&& plan.operations[6].sampledDescriptorOffset == 0xc0);
	assert(plan.operations[2].dependencyMask == ((1u << 0) | (1u << 1))
		&& plan.operations[3].dependencyMask == 0
		&& plan.operations[4].dependencyMask == 0
		&& plan.operations[5].dependencyMask == (1u << 4)
		&& plan.operations[6].dependencyMask == (1u << 5));
	assert(plan.operations[2].vertexBindingTableOffset == 0x40
		&& plan.operations[3].vertexBindingTableOffset == 0x80
		&& plan.operations[4].vertexBindingTableOffset == 0xa0);
	assert(plan.dependencyCount == 4
		&& plan.dependencies[0].producerOperation == 0
		&& plan.dependencies[0].consumerOperation == 2
		&& plan.dependencies[1].producerOperation == 1
		&& plan.dependencies[1].consumerOperation == 2
		&& plan.dependencies[2].producerOperation == 4
		&& plan.dependencies[2].consumerOperation == 5
		&& plan.dependencies[3].producerOperation == 5
		&& plan.dependencies[3].consumerOperation == 6
		&& plan.completionFlush.dwordOffset == 187);

	Snapshot::StagedDrawPlan badRaw = plan;
	badRaw.operations[3].vertexBindingTableOffset = 0x40;
	assert(!Snapshot::PlanRm006SceneOperationMap(staged, depth, targets, badRaw, 5, 6, 7,
		0x200, 0x240, 42, 77, 4096));
	assert(badRaw.operations[1].targetSpan == plan.operations[1].targetSpan
		&& badRaw.dependencyCount == plan.dependencyCount);
	Snapshot::StagedDrawPlan badIndex = plan;
	badIndex.spans[badIndex.operations[4].indexBuffer].sourceGpu++;
	assert(!Snapshot::PlanRm006SceneOperationMap(staged, depth, targets, badIndex, 5, 6, 7,
		0x200, 0x240, 42, 77, 4096));
	Snapshot::StagedDrawPlan badDescriptor = plan;
	assert(!Snapshot::PlanRm006SceneOperationMap(staged, depth, targets, badDescriptor, 5, 6, 7,
		0x7c1, 0x240, 42, 77, 4096));
	Analyzer::StagedDrawAnalysis missingDepthClear = staged;
	missingDepthClear.operations[0].depth.clear = false;
	Snapshot::StagedDrawPlan unchanged = plan;
	assert(!Snapshot::PlanRm006SceneOperationMap(missingDepthClear, depth, targets, unchanged,
		5, 6, 7, 0x200, 0x240, 42, 77, 4096));
	Snapshot::StagedDrawPlan wrongLease = plan;
	wrongLease.rawReads[3].rootLease = 43;
	assert(!Snapshot::PlanRm006SceneOperationMap(staged, depth, targets, wrongLease,
		5, 6, 7, 0x200, 0x240, 42, 77, 4096));
	Snapshot::StagedDrawPlan wrongExpectedLease = plan;
	assert(!Snapshot::PlanRm006SceneOperationMap(staged, depth, targets,
		wrongExpectedLease, 5, 6, 7, 0x200, 0x240, 43, 77, 4096));
	Snapshot::Depth::Sequence wrongDepthLease = depth;
	wrongDepthLease.rootLease = 43;
	Snapshot::StagedDrawPlan unchangedDepthLease = plan;
	assert(!Snapshot::PlanRm006SceneOperationMap(staged, wrongDepthLease,
		targets, unchangedDepthLease, 5, 6, 7, 0x200, 0x240, 42, 77, 4096));
	Analyzer::StagedDrawAnalysis wrongLaterDepth = staged;
	wrongLaterDepth.operations[4].depth.access.test = false;
	Snapshot::StagedDrawPlan unchangedDepth = plan;
	assert(!Snapshot::PlanRm006SceneOperationMap(wrongLaterDepth, depth,
		targets, unchangedDepth, 5, 6, 7, 0x200, 0x240, 42, 77, 4096));
	// The independent presentation extent is valid only with depth disabled.
	for (size_t op = 5; op <= 6; ++op) {
		for (unsigned field = 0; field < 4; ++field) {
			auto withDepth = staged;
			auto& state = withDepth.operations[op].depth;
			switch (field) {
				case 0: state.clear = true; break;
				case 1: state.setup.valid = true; break;
				case 2: state.access.write = true; break;
				case 3: state.access.test = true; break;
			}
			auto rejected = plan;
			assert(!Snapshot::PlanRm006SceneOperationMap(withDepth, depth, targets,
				rejected, 5, 6, 7, 0x200, 0x240, 42, 77, 4096));
			assert(memcmp(&rejected, &plan, sizeof(plan)) == 0);
		}
	}
	Snapshot::Depth::Sequence wrongExtent = depth;
	++wrongExtent.attachment.width;
	Snapshot::StagedDrawPlan unchangedExtent = plan;
	assert(!Snapshot::PlanRm006SceneOperationMap(staged, wrongExtent, targets,
		unchangedExtent, 5, 6, 7, 0x200, 0x240, 42, 77, 4096));
	Analyzer::StagedDrawAnalysis wrongFootprint = staged;
	++wrongFootprint.operations[4].depth.footprint.rowPitch;
	Snapshot::StagedDrawPlan unchangedFootprint = plan;
	assert(!Snapshot::PlanRm006SceneOperationMap(wrongFootprint, depth, targets,
		unchangedFootprint, 5, 6, 7, 0x200, 0x240, 42, 77, 4096));
	Snapshot::Depth::Sequence overflowDepth = depth;
	const uint64_t overflowBase = Snapshot::Depth::kGpuLimit - 65536;
	overflowDepth.attachment.base = overflowBase;
	overflowDepth.attachment.bytes = 131072;
	overflowDepth.attachment.owner.allocationBase = overflowBase;
	overflowDepth.attachment.owner.allocationBytes = 131072;
	overflowDepth.attachment.owner.requestedAddress = overflowBase;
	overflowDepth.attachment.owner.requestedBytes = 131072;
	overflowDepth.attachment.owner.offset = 0;
	Analyzer::StagedDrawAnalysis overflowStaged = staged;
	for (size_t i = 2; i <= 4; ++i) {
		overflowStaged.operations[i].depth.footprint.base = overflowBase;
		overflowStaged.operations[i].depth.footprint.bytes = 131072;
	}
	Snapshot::StagedDrawPlan overflowPlan = plan;
	overflowPlan.spans[5].sourceGpu = overflowBase;
	overflowPlan.spans[5].sourceBytes = 131072;
	overflowPlan.spans[5].logicalBytes = 131072;
	assert(!Snapshot::PlanRm006SceneOperationMap(overflowStaged, overflowDepth, targets,
		overflowPlan, 5, 6, 7, 0x200, 0x240, 42, 77, 4096));
	assert(unchanged.operations[1].targetSpan == plan.operations[1].targetSpan
		&& unchanged.dependencyCount == plan.dependencyCount);

	// Plan entry negative controls use reconstructed owner metadata and empty
	// shader/sample records; identity must fail before any resource is published.
	Snapshot::ShaderSpan vertexShaders[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	Snapshot::ShaderSpan fragmentShaders[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	Snapshot::RawBufferReadView rawViews[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	Resolver::StageInput sampledInput = {};
	Resolver::Output sampledOutput = {};
	uint8_t sampledStaging[1] = {};
	Snapshot::SampledResourceView sampledView = {&sampledInput, &sampledOutput,
		sampledStaging, sizeof(sampledStaging)};
	Snapshot::StagedDrawPlan rejected = {};
	Snapshot::StagedPlanDiagnostic rejectedDiagnostic;
	assert(Snapshot::PlanStagedTwoPassDraw(UINT64_C(0xeffeffff1000), 4096,
		staged, vertexShaders, fragmentShaders, targets, sampledView, rejected,
		NULL, &rejectedDiagnostic, &depth, NULL, NULL, rawViews, 43, 77)
		== Snapshot::kInvalidProof);
	assert(rejected.spanCount == 0 && rejected.rawTicket == 0
		&& rejected.imageBytes == 0);
	rejected = {};
	assert(Snapshot::PlanStagedTwoPassDraw(UINT64_C(0xeffeffff1000), 4096,
		staged, vertexShaders, fragmentShaders, targets, sampledView, rejected,
		NULL, &rejectedDiagnostic, &depth, NULL, NULL, rawViews, 42, 78)
		== Snapshot::kInvalidProof);
	assert(rejected.spanCount == 0 && rejected.rawTicket == 0
		&& rejected.imageBytes == 0);

	// Run the public planner on exact analyzer output from the retained V81W
	// command fixture. Shader effect records, BO ownership/mappings, target
	// allocations, and sampled/RAW resolver records are explicitly reconstructed;
	// they are not claimed to come from one captured physical transaction.
	Analyzer::StagedDrawAnalysis planStaged = capturedStaged;
	Snapshot::ShaderSpan planVertexShaders[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	Snapshot::ShaderSpan planFragmentShaders[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	Snapshot::RawBufferReadView planRawViews[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	Snapshot::RawBufferResolver::StageInput rawInputs[3] = {};
	Snapshot::RawBufferResolver::Output rawOutputs[3] = {};
	uint8_t rawStaging[3][Snapshot::RawBufferResolver::kStagingBytes] = {};
	const uint64_t surfaceBase = planStaged.operations[2].stateBaseAddress.values.surfaceState.address;
	const uint64_t dynamicBase = planStaged.operations[6].stateBaseAddress.values.dynamicState.address;
	static Effects::Analysis rawEffects[3];
	static Effects::Analysis fragmentEffects[7];
	static Effects::Analysis finalVertexEffects;
	memset(rawEffects, 0, sizeof(rawEffects));
	memset(fragmentEffects, 0, sizeof(fragmentEffects));
	for (size_t i = 1; i <= 6; ++i) {
		auto& draw = planStaged.operations[i];
		fragmentEffects[i].stage = Effects::kFragmentStage;
		fragmentEffects[i].renderTargetWriteCount = 1;
		fragmentEffects[i].renderTargetBindingMask =
			UINT32_C(1) << targets[i].BindingTableIndex();
		fragmentEffects[i].samplerSendCount = i == 6 ? 1 : 0;
		fragmentEffects[i].uniquePairCount = i == 6 ? 1 : 0;
		if (i == 6)
			fragmentEffects[i].samplerIndexMaskByBindingTable[1] = 1;
		planFragmentShaders[i] = {&fragmentEffects[i],
			draw.stateBaseAddress.values.instruction.address
				+ draw.renderStages.pixel.kernelStartPointer[0], 64, true};
	}
	for (size_t i = 2; i <= 4; ++i) {
		auto& draw = planStaged.operations[i];
		const size_t n = i - 2;
		assert(draw.sourceLocations.pixelBindingTablePointer.dwordOffset == 707
			&& draw.renderStages.pixel.bindingTablePointerOffset == 0x60);
		rawEffects[n].stage = Effects::kVertexStage;
		rawEffects[n].instructionCount = 4;
		rawEffects[n].urbWriteCount = 1;
		rawEffects[n].urbEotWriteCount = 1;
		rawEffects[n].urbWriteEndBytes = 16;
		rawEffects[n].vertexRawReadSendCount = 3;
		rawEffects[n].vertexRawReadBtiMask = UINT16_C(1) << 3;
		const uint64_t shaderGpu = draw.stateBaseAddress.values.instruction.address
			+ draw.renderStages.vertex.kernelStartPointer;
		planVertexShaders[i] = {&rawEffects[n], shaderGpu, 64, true};
		MakeRawView(i, UINT64_C(0x200000000) + n * 0x1000, 42, 77,
			planRawViews[i], rawInputs[n], rawOutputs[n], rawStaging[n],
			&rawEffects[n], surfaceBase,
			draw.renderStages.vertex.bindingTablePointerOffset);
	}
	finalVertexEffects.stage = Effects::kVertexStage;
	finalVertexEffects.instructionCount = 1;
	planVertexShaders[6] = {&finalVertexEffects,
		planStaged.operations[6].stateBaseAddress.values.instruction.address
			+ planStaged.operations[6].renderStages.vertex.kernelStartPointer, 64, true};

	Resolver::RangeRecord sampleRecords[5] = {};
	Resolver::SampledPair samplePair = {1, 0, 0, 1, 2, 3, 4};
	const auto& sceneTarget = targets[1].Target();
	const auto& finalTarget = targets[6].Target();
	const uint64_t tableAddress = surfaceBase
		+ planStaged.operations[6].renderStages.pixel.bindingTablePointerOffset + 4;
	const uint64_t surfaceAddress = surfaceBase + 0x800;
	const uint64_t samplerOffset = planStaged.operations[6].renderStages.pixel.samplerStatePointerOffset;
	const size_t dynamicStateBytes = (size_t)(uint64_t(
		planStaged.operations[6].stateBaseAddress.values.dynamicStateSizeUnits) * 4096);
	const uint64_t samplerAddress = dynamicBase + samplerOffset;
	const uint64_t borderAddress = dynamicBase + 0x540;
	const auto ownerRange = [](uint64_t handle, uint64_t address, size_t bytes,
		uint64_t allocationBase, size_t allocationBytes) {
		return Resolver::OwnerRange{handle, true, allocationBase, allocationBytes,
			address, bytes, (size_t)(address - allocationBase)};
	};
	SetSampleRecord(sampleRecords[0], Resolver::kBindingTableEntryRange, 1,
		tableAddress, 4, 0, ownerRange(501, tableAddress, 4, surfaceBase, 4096));
	SetSampleRecord(sampleRecords[1], Resolver::kSurfaceStateRange, 1,
		surfaceAddress, Surface::kRenderSurfaceStateBytes, 4,
		ownerRange(501, surfaceAddress, Surface::kRenderSurfaceStateBytes,
			surfaceBase, 4096));
	SetSampleRecord(sampleRecords[2], Resolver::kSamplerStateRange, 0,
		samplerAddress, 16, 68, ownerRange(503, samplerAddress, 16,
			dynamicBase, dynamicStateBytes));
	SetSampleRecord(sampleRecords[3], Resolver::kBorderStateRange, 0,
		borderAddress, 16, 84, ownerRange(503, borderAddress, 16,
		dynamicBase, dynamicStateBytes));
	SetSampleRecord(sampleRecords[4], Resolver::kImagePayloadRange, 1,
		sceneTarget.requestedAddress, sceneTarget.requestedBytes,
		Resolver::kNoStagingOffset,
		ownerRange(sceneTarget.handle, sceneTarget.requestedAddress,
			sceneTarget.requestedBytes, sceneTarget.allocationBase,
			sceneTarget.allocationBytes));
	Resolver::Output sampleOutput = {&samplePair, 1, 1, sampleRecords, 5, 5,
		100, true, Resolver::kFragmentStage, planFragmentShaders[6].gpuAddress,
		planFragmentShaders[6].byteSize};
	uint8_t sampleStaging[100] = {};
	WriteDword(sampleStaging, 0, 0x800);
	memcpy(sampleStaging + 4, targets[1].SurfaceStateBytes(),
		Surface::kRenderSurfaceStateBytes);
	const uint32_t samplerWords[4] = {
		(1U << 14) | (1U << 17) | (1U << 20) | (2U << 27) | (1U << 30),
		0, 0x540, 2U | (1U << 3)};
	for (size_t i = 0; i < 4; ++i)
		WriteDword(sampleStaging + 68, i, samplerWords[i]);
	for (size_t i = 0; i < 16; ++i)
		sampleStaging[84 + i] = (uint8_t)(i + 1);
	Resolver::StageInput sampleInput = {};
	sampleInput.stage = Resolver::kFragmentStage;
	sampleInput.stageActive = true;
	sampleInput.shader.analysis = &fragmentEffects[6];
	sampleInput.shader.stage = Resolver::kFragmentStage;
	sampleInput.shader.commandKernelStart = planFragmentShaders[6].gpuAddress;
	sampleInput.shader.metadataKernelStart = planFragmentShaders[6].gpuAddress;
	sampleInput.shader.programBytes = planFragmentShaders[6].byteSize;
	sampleInput.shader.hasExactTrustedSpan = true;
	sampleInput.validatedRenderTargetKnown = true;
	sampleInput.validatedRenderTargetBindingTableIndex = targets[6].BindingTableIndex();
	sampleInput.validatedRenderTargetOwner = ownerRange(finalTarget.handle,
		finalTarget.requestedAddress, finalTarget.requestedBytes,
		finalTarget.allocationBase, finalTarget.allocationBytes);
	sampleInput.surfaceStateBaseKnown = true;
	sampleInput.surfaceStateBase = surfaceBase;
	sampleInput.dynamicStateBaseKnown = true;
	sampleInput.dynamicStateBase = dynamicBase;
	sampleInput.dynamicStateSizeKnown = true;
	sampleInput.dynamicStateBytes = dynamicStateBytes;
	sampleInput.bindingTablePointerKnown = true;
	sampleInput.bindingTablePointerOffset =
		planStaged.operations[6].renderStages.pixel.bindingTablePointerOffset;
	sampleInput.bindingTableEntryCountKnown = true;
	sampleInput.bindingTableEntryCount = 4;
	sampleInput.samplerPointerKnown = true;
	sampleInput.samplerPointerOffset = samplerOffset;
	sampleInput.samplerCountBucketKnown = true;
	sampleInput.samplerCountBucket = 1;
	sampleInput.btpAlignmentBytes = 32;
	Snapshot::SampledResourceView planSampled = {&sampleInput, &sampleOutput,
		sampleStaging, sizeof(sampleStaging)};
	Snapshot::Depth::Sequence capturedDepth = depth;
	const auto& capturedDepthFootprint = capturedStaged.operations[0].depth.footprint;
	capturedDepth.attachment.width = capturedDepthFootprint.width;
	capturedDepth.attachment.height = capturedDepthFootprint.height;
	capturedDepth.attachment.rowPitch = capturedDepthFootprint.rowPitch;
	capturedDepth.attachment.base = capturedDepthFootprint.base;
	capturedDepth.attachment.bytes = capturedDepthFootprint.bytes;
	capturedDepth.attachment.owner = {90, true, capturedDepthFootprint.base,
		(size_t)capturedDepthFootprint.bytes, capturedDepthFootprint.base,
		(size_t)capturedDepthFootprint.bytes, 0};
	capturedDepth.clearSetup = capturedStaged.operations[0].depth.setup;
	capturedDepth.drawSetup = capturedStaged.operations[capturedStaged.TriangleIndex()].depth.setup;
	const size_t capturedCommandBytes = sizeof(kRm006Batch);
	Snapshot::StagedDrawPlan positivePlan = {};
	Snapshot::StagedPlanDiagnostic positiveDiagnostic = Snapshot::kStagedPlanDiagnosticNone;
	const auto positiveResult = Snapshot::PlanStagedTwoPassDraw(UINT64_C(0xeffeffff1000),
		capturedCommandBytes,
		planStaged, planVertexShaders, planFragmentShaders, targets, planSampled,
		positivePlan, NULL, &positiveDiagnostic, &capturedDepth, NULL, NULL, planRawViews, 42, 77);
	assert(positiveResult == Snapshot::kSuccess);
	assert(positivePlan.operations[1].targetDescriptorOffset
		== positivePlan.attachmentDescriptorOffset);
	for (size_t operation = 2; operation <= 4; ++operation)
		assert(positivePlan.operations[operation].targetDescriptorOffset
			== positivePlan.sceneDrawDescriptorOffset);
	assert(positivePlan.operations[5].targetDescriptorOffset
		== positivePlan.presentClearDescriptorOffset
		&& positivePlan.operations[6].targetDescriptorOffset
			== positivePlan.readbackDescriptorOffset);
	const uint32_t targetDescriptorSlots[] = {
		positivePlan.attachmentDescriptorOffset,
		positivePlan.sceneDrawDescriptorOffset,
		positivePlan.presentClearDescriptorOffset,
		positivePlan.readbackDescriptorOffset};
	for (size_t i = 0; i < sizeof(targetDescriptorSlots) / sizeof(targetDescriptorSlots[0]); ++i) {
		assert(targetDescriptorSlots[i] != 0 && (targetDescriptorSlots[i] & 63) == 0);
		for (size_t j = 0; j < i; ++j)
			assert(targetDescriptorSlots[i] != targetDescriptorSlots[j]);
	}
	const size_t clears[] = {0, 1, 5};
	for (size_t i : clears) {
		const auto& draw = planStaged.operations[i];
		for (size_t j = 0; j < draw.fetchRangeCount; ++j) {
			const size_t span = positivePlan.operations[i].vertexFetch[j];
			assert(span > 0 && span < positivePlan.spanCount);
			const auto& fetch = positivePlan.spans[span];
			assert(fetch.kind == Snapshot::kVertexFetch && !fetch.gpuWrites
				&& fetch.sourceGpu <= draw.fetchRanges[j].gpuAddress
				&& fetch.sourceBytes >= draw.fetchRanges[j].byteSize
				&& draw.fetchRanges[j].gpuAddress - fetch.sourceGpu
					<= fetch.sourceBytes - draw.fetchRanges[j].byteSize);
		}
	}
	assert(positivePlan.operations[2].bindingTableOffset != 0
		&& positivePlan.operations[2].bindingTableOffset == positivePlan.operations[3].bindingTableOffset
		&& positivePlan.operations[2].bindingTableOffset == positivePlan.operations[4].bindingTableOffset);
	assert(positivePlan.sourceCommandGpu == UINT64_C(0xeffeffff1000)
		&& positivePlan.commandBytes == sizeof(kRm006Batch)
		&& positivePlan.operations[2].indexBuffer != 0
		&& positivePlan.spans[positivePlan.depth].sourceGpu
			== capturedDepth.attachment.base
		&& targets[1].RenderFootprint().y64k.width == 512
		&& targets[1].RenderFootprint().y64k.height == 384);
	assert(positivePlan.twoPass && positivePlan.rawTicket == 77
		&& positivePlan.spanCount <= Snapshot::kMaxResources
		&& positivePlan.imageBytes < positivePlan.imageMappingBytes
		&& positivePlan.imageBytes
			== positivePlan.spans[positivePlan.spanCount - 1].imageOffset
				+ positivePlan.spans[positivePlan.spanCount - 1].logicalBytes
		&& positivePlan.imageMappingBytes
			== positivePlan.spans[positivePlan.spanCount - 1].imageOffset
				+ positivePlan.spans[positivePlan.spanCount - 1].mappingBytes
		&& positivePlan.depth != 0 && positivePlan.attachment != 0
		&& positivePlan.readback != 0 && positivePlan.surfaceHeap != 0);
	// The VM binds a contiguous segment list, including alignment padding.
	size_t imageEnd = 0;
	for (size_t span = 0; span < positivePlan.spanCount; ++span) {
		const auto& range = positivePlan.spans[span];
		assert(range.imageOffset == imageEnd);
		assert(range.logicalBytes > 0 && range.logicalBytes <= range.mappingBytes);
		if (range.kind == Snapshot::kOwnerPadding)
			assert(!range.gpuWrites && range.sourceBytes == 0 && span + 1 == positivePlan.depth);
		imageEnd += range.mappingBytes;
	}
	const auto& last = positivePlan.spans[positivePlan.spanCount - 1];
	assert(last.kind == Snapshot::kRawBufferRead && last.logicalBytes == 48
		&& positivePlan.imageBytes == last.imageOffset + last.logicalBytes);
	assert(imageEnd == positivePlan.imageMappingBytes);
	assert(positivePlan.spans[positivePlan.depth].imageOffset
		% Snapshot::Depth::kBaseAlignment == 0);
	assert(positivePlan.operations[0].targetSpan == positivePlan.depth
		&& positivePlan.operations[1].targetSpan == positivePlan.attachment
		&& positivePlan.operations[2].targetSpan == positivePlan.attachment
		&& positivePlan.operations[3].targetSpan == positivePlan.attachment
		&& positivePlan.operations[4].targetSpan == positivePlan.attachment
		&& positivePlan.operations[5].targetSpan == positivePlan.readback
		&& positivePlan.operations[6].targetSpan == positivePlan.readback
		&& positivePlan.operations[6].sampledSourceSpan == positivePlan.attachment);
	assert(positivePlan.sampled.surfaceBlockBytes
		== positivePlan.spans[positivePlan.surfaceHeap].logicalBytes
		&& positivePlan.sampled.surfaceBlockBytes
		< positivePlan.spans[positivePlan.surfaceHeap].mappingBytes
		&& (positivePlan.operations[6].samplerOffset & 31) == 0
		&& positivePlan.operations[6].borderOffset != 0);
	for (size_t i = 2; i <= 4; ++i) {
		const auto& operation = positivePlan.operations[i];
		assert(positivePlan.rawReads[i].operationIndex == i
			&& positivePlan.rawReads[i].rootLease == 42
			&& positivePlan.rawReads[i].ticket == 77
			&& operation.indexBuffer != 0 && operation.vertexProgram != 0
			&& operation.fragmentProgram != 0 && operation.rawPayloadSpan != 0
			&& operation.rawDescriptorOffset != 0
			&& operation.vertexBindingTableOffset
				== positivePlan.rawReads[i].bindingTablePointerOffset
			&& positivePlan.rawReads[i].indexRange.gpuAddress
				== capturedStaged.operations[i].indexRange.gpuAddress
			&& positivePlan.rawReads[i].indexRange.byteSize
				== capturedStaged.operations[i].indexRange.byteSize
			&& positivePlan.rawReads[i].bindingTablePointerOffset
				== capturedStaged.operations[i].renderStages.vertex.bindingTablePointerOffset
			&& positivePlan.spans[operation.indexBuffer].sourceGpu
				== capturedStaged.operations[i].indexRange.gpuAddress);
	}
	for (size_t i = 2; i <= 4; ++i) {
		for (size_t j = 2; j < i; ++j)
			assert(positivePlan.operations[i].rawDescriptorOffset
				!= positivePlan.operations[j].rawDescriptorOffset
				&& positivePlan.operations[i].rawPayloadSpan
				!= positivePlan.operations[j].rawPayloadSpan);
	}

	const auto rejectsWithoutPlan = [&](const Analyzer::StagedDrawAnalysis& candidate,
		const Snapshot::Depth::Sequence& candidateDepth,
		const Snapshot::SampledResourceView& candidateSampled,
		const Snapshot::RawBufferReadView* candidateRaw,
		uint64_t lease, uint64_t ticket) {
		Snapshot::StagedDrawPlan rejectedPlan = {};
		Snapshot::StagedPlanDiagnostic why = Snapshot::kStagedPlanDiagnosticNone;
		const auto result = Snapshot::PlanStagedTwoPassDraw(
			UINT64_C(0xeffeffff1000), capturedCommandBytes, candidate, planVertexShaders,
			planFragmentShaders, targets, candidateSampled, rejectedPlan, NULL,
			&why, &candidateDepth, NULL, NULL, candidateRaw, lease, ticket);
		assert(result != Snapshot::kSuccess && rejectedPlan.spanCount == 0
			&& rejectedPlan.rawTicket == 0 && rejectedPlan.imageBytes == 0
			&& rejectedPlan.imageMappingBytes == 0);
		assert(why != Snapshot::kStagedPlanDiagnosticNone);
		return why;
	};
	Analyzer::StagedDrawAnalysis candidateStaged = planStaged;
	Snapshot::Depth::Sequence candidateDepth = capturedDepth;
	Snapshot::SampledResourceView candidateSampled = planSampled;
	Snapshot::RawBufferReadView candidateRaw[Analyzer::StagedDrawAnalysis::kMaxOperationCount];
	memcpy(candidateRaw, planRawViews, sizeof(candidateRaw));
	rejectsWithoutPlan(candidateStaged, candidateDepth, candidateSampled,
		candidateRaw, 43, 77);
	rejectsWithoutPlan(candidateStaged, candidateDepth, candidateSampled,
		candidateRaw, 42, 78);
	for (size_t i : clears) {
		candidateStaged.operations[i].vertexBufferCount = 0;
		rejectsWithoutPlan(candidateStaged, candidateDepth, candidateSampled,
			candidateRaw, 42, 77);
		candidateStaged = planStaged;
	}
	candidateStaged.operations[3].renderStages.pixel.bindingTablePointerOffset += 32;
	rejectsWithoutPlan(candidateStaged, candidateDepth, candidateSampled,
		candidateRaw, 42, 77);
	candidateStaged = planStaged;
	candidateStaged.operations[6].depth.access.test = true;
	assert(rejectsWithoutPlan(candidateStaged, candidateDepth, candidateSampled,
		candidateRaw, 42, 77) == Snapshot::kStagedPlanDiagnosticRm006DepthSequence);
	candidateStaged = planStaged;
	memset(&candidateRaw[3], 0, sizeof(candidateRaw[3]));
	assert(rejectsWithoutPlan(candidateStaged, candidateDepth, candidateSampled,
		candidateRaw, 42, 77) == Snapshot::kStagedPlanDiagnosticRm006RawReads);
	memcpy(candidateRaw, planRawViews, sizeof(candidateRaw));
	candidateDepth.attachment.width++;
	rejectsWithoutPlan(candidateStaged, candidateDepth, candidateSampled,
		candidateRaw, 42, 77);
	candidateDepth = capturedDepth;
	candidateSampled.input = &sampleInput;
	const auto savedTargetOwner = sampleInput.validatedRenderTargetOwner;
	sampleInput.validatedRenderTargetOwner = ownerRange(sceneTarget.handle,
		sceneTarget.requestedAddress, sceneTarget.requestedBytes,
		sceneTarget.allocationBase, sceneTarget.allocationBytes);
	rejectsWithoutPlan(candidateStaged, candidateDepth, candidateSampled,
		candidateRaw, 42, 77);
	sampleInput.validatedRenderTargetOwner = savedTargetOwner;
}

static void
SetBits(uint8_t* instruction, unsigned high, unsigned low, uint32_t value)
{
	for (unsigned bit = low; bit <= high; ++bit) {
		const uint8_t mask = (uint8_t)(1U << (bit & 7));
		uint8_t& byte = instruction[bit / 8];
		if ((value >> (bit - low)) & 1U)
			byte |= mask;
		else
			byte &= (uint8_t)~mask;
	}
}

static void
EncodeVertexShader(uint8_t* program)
{
	memset(program, 0, 32);
	SetBits(program, 6, 0, 64);
	SetBits(program, 18, 16, 3);
	SetBits(program, 50, 50, 1);
	SetBits(program, 66, 66, 1);
	SetBits(program, 98, 98, 1);
	uint8_t* instruction = program + 16;
	SetBits(instruction, 6, 0, 49);
	SetBits(instruction, 18, 16, 3);
	SetBits(instruction, 34, 34, 1);
	SetBits(instruction, 66, 66, 1);
	SetBits(instruction, 79, 72, 112);
	SetBits(instruction, 95, 92, 6);
	const uint32_t descriptor = (5U << 25) | (1U << 19) | (1U << 17)
		| (1U << 15) | (12U << 4) | 7U;
	SetBits(instruction, 123, 122, descriptor >> 30);
	SetBits(instruction, 71, 67, (descriptor >> 25) & 0x1fU);
	SetBits(instruction, 55, 51, (descriptor >> 20) & 0x1fU);
	SetBits(instruction, 121, 113, (descriptor >> 11) & 0x1ffU);
	SetBits(instruction, 91, 81, descriptor & 0x7ffU);
	SetBits(instruction, 97, 96, 0);
	SetBits(instruction, 65, 64, 0);
	SetBits(instruction, 47, 35, 0);
	SetBits(instruction, 103, 99, 0);
}

static void
EncodeCtsTriangleVertexShader(uint8_t* program)
{
	EncodeVertexShader(program);
	uint8_t* instruction = program + 16;
	const uint32_t descriptor = (3U << 25) | (1U << 19)
		| (1U << 15) | (2U << 4) | 7U;
	SetBits(instruction, 123, 122, descriptor >> 30);
	SetBits(instruction, 71, 67, (descriptor >> 25) & 0x1fU);
	SetBits(instruction, 55, 51, (descriptor >> 20) & 0x1fU);
	SetBits(instruction, 121, 113, (descriptor >> 11) & 0x1ffU);
	SetBits(instruction, 91, 81, descriptor & 0x7ffU);
}

static void
EncodeSamplerSend(uint8_t* instruction, unsigned bti, unsigned sampler)
{
	memset(instruction, 0, 16);
	SetBits(instruction, 6, 0, 49);
	SetBits(instruction, 18, 16, 3);
	SetBits(instruction, 50, 50, 1);
	SetBits(instruction, 66, 66, 1);
	SetBits(instruction, 95, 92, 2);
	const uint32_t descriptor = (2U << 25) | (1U << 20) | (1U << 17)
		| (sampler << 8) | bti;
	SetBits(instruction, 123, 122, descriptor >> 30);
	SetBits(instruction, 71, 67, (descriptor >> 25) & 0x1fU);
	SetBits(instruction, 55, 51, (descriptor >> 20) & 0x1fU);
	SetBits(instruction, 121, 113, (descriptor >> 11) & 0x1ffU);
	SetBits(instruction, 91, 81, descriptor & 0x7ffU);
}

static void
EncodeSampledVertexShader(uint8_t* program, const uint8_t* terminalUrb)
{
	EncodeSamplerSend(program, 2, 3);
	EncodeSamplerSend(program + 16, 9, 5);
	memcpy(program + 32, terminalUrb, 16);
}

static void
EncodeFragmentShader(uint8_t* program, unsigned targetBinding = 3)
{
	memset(program, 0, 16);
	SetBits(program, 6, 0, 50);
	SetBits(program, 18, 16, 4);
	SetBits(program, 66, 66, 1);
	SetBits(program, 79, 72, 112);
	SetBits(program, 95, 92, 5);
	const uint32_t descriptor = (8U << 25) | (1U << 12) | (12U << 14)
		| (targetBinding & 0xffU);
	SetBits(program, 123, 122, descriptor >> 30);
	SetBits(program, 71, 67, (descriptor >> 25) & 0x1fU);
	SetBits(program, 55, 51, (descriptor >> 20) & 0x1fU);
	SetBits(program, 121, 113, (descriptor >> 11) & 0x1ffU);
	SetBits(program, 91, 81, descriptor & 0x7ffU);
	const uint32_t extended = targetBinding << 12;
	SetBits(program, 127, 124, extended >> 28);
	SetBits(program, 97, 96, (extended >> 26) & 0x3U);
	SetBits(program, 65, 64, (extended >> 24) & 0x3U);
	SetBits(program, 47, 35, (extended >> 11) & 0x1fffU);
	SetBits(program, 103, 99, (extended >> 6) & 0x1fU);
}

static void
EncodeSampledFragmentShader(uint8_t* program)
{
	EncodeSamplerSend(program, 2, 3);
	EncodeFragmentShader(program + 16);
}

static void
EncodeTwoPassSampledFragmentShader(uint8_t* program)
{
	EncodeSamplerSend(program, 1, 0);
	EncodeFragmentShader(program + 16, 0);
}

static void
EncodeTwoPassVertexUrbShader(uint8_t* program)
{
	memset(program, 0, 16);
	SetBits(program, 6, 0, 49);
	SetBits(program, 18, 16, 3);
	SetBits(program, 34, 34, 1);
	SetBits(program, 66, 66, 1);
	SetBits(program, 79, 72, 112);
	SetBits(program, 95, 92, 6);
	const uint32_t descriptor = (4U << 25) | (1U << 19) | (1U << 15) | 7U;
	SetBits(program, 123, 122, descriptor >> 30);
	SetBits(program, 71, 67, (descriptor >> 25) & 0x1fU);
	SetBits(program, 55, 51, (descriptor >> 20) & 0x1fU);
	SetBits(program, 121, 113, (descriptor >> 11) & 0x1ffU);
	SetBits(program, 91, 81, descriptor & 0x7ffU);
}

static void
WriteDword(uint8_t* bytes, uint32_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
	bytes[2] = (uint8_t)(value >> 16);
	bytes[3] = (uint8_t)(value >> 24);
}

static uint32_t
ReadDword(const uint8_t* bytes)
{
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8)
		| ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static void
EncodeSurface(uint8_t* bytes, uint64_t targetAddress)
{
	memset(bytes, 0, Surface::kRenderSurfaceStateBytes);
	WriteDword(bytes + 0, (uint32_t)Surface::kTileYMajor << 12
		| UINT32_C(2) << 14 | UINT32_C(1) << 16
		| (uint32_t)Surface::kFormatR8G8B8A8Unorm << 18
		| UINT32_C(1) << 28 | (uint32_t)Surface::kSurfaceType2D << 29);
	WriteDword(bytes + 4, UINT32_C(8) | UINT32_C(96) << 24
		| UINT32_C(1) << 31);
	WriteDword(bytes + 8, UINT32_C(31) | (UINT32_C(31) << 16));
	WriteDword(bytes + 12, UINT32_C(127));
	WriteDword(bytes + 20, UINT32_C(1) << 8);
	WriteDword(bytes + 28, UINT32_C(4) << 16 | UINT32_C(5) << 19
		| UINT32_C(6) << 22 | UINT32_C(7) << 25);
	WriteDword(bytes + 32, (uint32_t)targetAddress);
	WriteDword(bytes + 36, (uint32_t)(targetAddress >> 32));
}

static void
EncodeYsRgba8Surface(uint8_t* bytes, uint64_t targetAddress,
	uint32_t width = 256, uint32_t height = 256,
	uint32_t rowPitchBytes = 1024)
{
	memset(bytes, 0, Surface::kRenderSurfaceStateBytes);
	WriteDword(bytes + 0, (uint32_t)Surface::kTileYMajor << 12
		| UINT32_C(1) << 14 | UINT32_C(1) << 16
		| (uint32_t)Surface::kFormatR8G8B8A8Unorm << 18
		| (uint32_t)Surface::kSurfaceType2D << 29);
	WriteDword(bytes + 4, (height / 4) | UINT32_C(96) << 24
		| UINT32_C(1) << 31);
	WriteDword(bytes + 8, (width - 1) | ((height - 1) << 16));
	WriteDword(bytes + 12, rowPitchBytes - 1);
	WriteDword(bytes + 20, UINT32_C(0x00080100));
	WriteDword(bytes + 28, UINT32_C(0x09770000));
	WriteDword(bytes + 32, (uint32_t)targetAddress);
	WriteDword(bytes + 36, (uint32_t)(targetAddress >> 32));
}

static void
EncodeCapturedYMajorRgba8Texture(uint8_t* bytes, uint64_t targetAddress)
{
	memset(bytes, 0, Surface::kRenderSurfaceStateBytes);
	WriteDword(bytes + 0, UINT32_C(0x331d7000));
	WriteDword(bytes + 4, UINT32_C(0xe0000010));
	WriteDword(bytes + 8, UINT32_C(0x003f003f));
	WriteDword(bytes + 12, UINT32_C(0x000000ff));
	WriteDword(bytes + 20, UINT32_C(0x00000100));
	WriteDword(bytes + 28, UINT32_C(0x09770000));
	WriteDword(bytes + 32, (uint32_t)targetAddress);
	WriteDword(bytes + 36, (uint32_t)(targetAddress >> 32));
}

static bool
CopyTargetState(void* context, uint64_t address, size_t bytes,
	void* destination, Validator::OwnerRange& owner)
{
	SourceMemory& memory = *(SourceMemory*)context;
	const void* source = NULL;
	if (address == UINT64_C(0x20010c) && bytes == 4)
		source = memory.tableEntry;
	else if (address == UINT64_C(0x200240)
		&& bytes == Surface::kRenderSurfaceStateBytes)
		source = memory.surfaceState;
	else
		return false;
	memcpy(destination, source, bytes);
	owner = {1, true, address, bytes, address, bytes, 0};
	return true;
}

static bool
ResolveTarget(void* context, uint64_t address, size_t bytes,
	Validator::OwnerRange& owner)
{
	(void)context;
	if (address != UINT64_C(0x300000) || bytes != 4096)
		return false;
	owner = {2, true, address, bytes, address, bytes, 0};
	return true;
}

static bool
ResolveYsTarget(void*, uint64_t address, size_t bytes,
	Validator::OwnerRange& owner)
{
	if (address != UINT64_C(0x300000) || bytes != 262144)
		return false;
	owner = {2, true, address, bytes, address, bytes, 0};
	return true;
}

struct TwoPassTargetContext {
	uint64_t tableAddress;
	uint64_t surfaceAddress;
	uint64_t targetAddress;
	size_t targetBytes;
	uint64_t targetHandle;
	uint8_t tableEntry[4];
	uint8_t surfaceState[Surface::kRenderSurfaceStateBytes];
	uint64_t allocationBase;
	uint32_t width;
	uint32_t height;
	uint32_t rowPitchBytes;
};

static void MakeTwoPassTargetContext(TwoPassTargetContext& context,
	uint64_t surfaceBase, uint64_t targetAddress, uint64_t handle,
	uint64_t tableOffset, uint64_t surfaceOffset, uint32_t width = 256,
	uint32_t height = 256, uint32_t rowPitchBytes = 1024);

static bool
CopyTwoPassTargetState(void* context, uint64_t address, size_t bytes,
	void* destination, Validator::OwnerRange& owner)
{
	TwoPassTargetContext& target = *(TwoPassTargetContext*)context;
	const void* source = NULL;
	if (address == target.tableAddress && bytes == sizeof(target.tableEntry))
		source = target.tableEntry;
	else if (address == target.surfaceAddress
		&& bytes == sizeof(target.surfaceState))
		source = target.surfaceState;
	else
		return false;
	memcpy(destination, source, bytes);
	owner = {target.targetHandle + 10, true, address, bytes, address, bytes, 0};
	return true;
}

static bool
ResolveTwoPassTarget(void* context, uint64_t address, size_t bytes,
	Validator::OwnerRange& owner)
{
	TwoPassTargetContext& target = *(TwoPassTargetContext*)context;
	if (address != target.targetAddress || bytes != target.targetBytes)
		return false;
	const uint64_t base = target.allocationBase != 0 ? target.allocationBase : address;
	assert(base <= address);
	const uint64_t offset = address - base;
	owner = {target.targetHandle, true, base, offset + bytes, address, bytes, offset};
	return true;
}

static void
TestValidateTwoPassTargetOwnership(const Analyzer::Analysis& draw,
	const Validator::ShaderEvidence& evidence, const Validator::Metadata& reference)
{
	const uint64_t referenceSurfaceBase =
		draw.drawState.stateBaseAddress.values.surfaceState.address;
	const uint64_t tableOffset = reference.BindingTableAddress() - referenceSurfaceBase;
	const uint64_t surfaceOffset = reference.SurfaceStateAddress() - referenceSurfaceBase;
	TwoPassTargetContext scene = {};
	TwoPassTargetContext present = {};
	MakeTwoPassTargetContext(scene, UINT64_C(0x220000), UINT64_C(0x300000),
		20, tableOffset, surfaceOffset);
	MakeTwoPassTargetContext(present, UINT64_C(0x230000), UINT64_C(0x500000),
		21, tableOffset, surfaceOffset);
	Analyzer::Analysis sceneDraw = draw;
	sceneDraw.drawState.stateBaseAddress.values.surfaceState.address = UINT64_C(0x220000);
	Analyzer::Analysis sceneClear = sceneDraw;
	Analyzer::Analysis presentDraw = draw;
	presentDraw.drawState.stateBaseAddress.values.surfaceState.address = UINT64_C(0x230000);
	Analyzer::Analysis presentClear = presentDraw;
	Validator::Metadata sceneClearMetadata, sceneDrawMetadata;
	Validator::Metadata presentClearMetadata, presentDrawMetadata;
	const auto sceneResult = Validator::Resolve(sceneClear, evidence,
		CopyTwoPassTargetState, ResolveTwoPassTarget, &scene, sceneClearMetadata);
	assert(sceneResult == Validator::kSuccess);
	assert(Validator::Resolve(sceneDraw, evidence, CopyTwoPassTargetState,
		ResolveTwoPassTarget, &scene, sceneDrawMetadata) == Validator::kSuccess);
	assert(Validator::Resolve(presentClear, evidence, CopyTwoPassTargetState,
		ResolveTwoPassTarget, &present, presentClearMetadata) == Validator::kSuccess);
	assert(Validator::Resolve(presentDraw, evidence, CopyTwoPassTargetState,
		ResolveTwoPassTarget, &present, presentDrawMetadata) == Validator::kSuccess);
	// RM006's retained V81W command stream programs a 512x384 depth image.
	// Its two Y64K color targets are reconstructed owner allocations, sized from
	// the Gen12 footprint formula (3 tile rows x 4 tile columns x 64 KiB).
	TwoPassTargetContext rm006Scene = {};
	TwoPassTargetContext rm006Present = {};
	const uint64_t rm006TableOffset = draw.drawState.renderStages.pixel.bindingTablePointerOffset;
	MakeTwoPassTargetContext(rm006Scene, UINT64_C(0x240000),
		UINT64_C(0x400000), 30, rm006TableOffset, surfaceOffset, 512, 384, 2048);
	MakeTwoPassTargetContext(rm006Present, UINT64_C(0x250000),
		UINT64_C(0x600000), 31, rm006TableOffset, surfaceOffset, 512, 384, 2048);
	Analyzer::Analysis rm006SceneDraw = draw;
	rm006SceneDraw.drawState.stateBaseAddress.values.surfaceState.address = UINT64_C(0x240000);
	Analyzer::Analysis rm006PresentDraw = draw;
	rm006PresentDraw.drawState.stateBaseAddress.values.surfaceState.address = UINT64_C(0x250000);
	Effects::Analysis rm006TargetEffects = *evidence.analysis;
	rm006TargetEffects.renderTargetBindingMask = 1;
	rm006TargetEffects.renderTargetWriteCount = 1;
	Validator::ShaderEvidence rm006Evidence = {&rm006TargetEffects,
		evidence.kernelStart, evidence.programBytes, evidence.hasExactTrustedSpan};
	Validator::Metadata rm006SceneMetadata, rm006PresentMetadata;
	assert(Validator::Resolve(rm006SceneDraw, rm006Evidence, CopyTwoPassTargetState,
		ResolveTwoPassTarget, &rm006Scene, rm006SceneMetadata) == Validator::kSuccess);
	assert(Validator::Resolve(rm006PresentDraw, rm006Evidence, CopyTwoPassTargetState,
		ResolveTwoPassTarget, &rm006Present, rm006PresentMetadata) == Validator::kSuccess);
	Validator::Metadata rm006Targets[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	rm006Targets[1] = rm006SceneMetadata;
	rm006Targets[2] = rm006SceneMetadata;
	rm006Targets[3] = rm006SceneMetadata;
	rm006Targets[4] = rm006SceneMetadata;
	rm006Targets[5] = rm006PresentMetadata;
	rm006Targets[6] = rm006PresentMetadata;
	assert(rm006SceneMetadata.RenderFootprint().y64k.width == 512
		&& rm006SceneMetadata.RenderFootprint().y64k.height == 384
		&& rm006SceneMetadata.RenderFootprint().y64k.rowPitchBytes == 2048
		&& rm006SceneMetadata.RenderFootprint().y64k.bytes == 786432);
	assert(Snapshot::ValidateRm006SceneTargetMetadata(rm006Targets));
	TestRm006SevenOperationOwnerMapping(rm006Targets);

	// Exercise separate clear/draw surface descriptors for both the scene and
	// presentation target. They resolve to the same two owner allocations and
	// differ only in SurfaceArray (word0 bit 28). This analyzer/Plan fixture does
	// not prove a built owner image; production acceptance must still validate
	// each relocated descriptor and per-operation binding-table entry.
	TwoPassTargetContext rm006SceneArrayClear = {};
	TwoPassTargetContext rm006SceneArrayDraw = {};
	TwoPassTargetContext rm006PresentArrayClear = {};
	TwoPassTargetContext rm006PresentArrayDraw = {};
	MakeTwoPassTargetContext(rm006SceneArrayClear, UINT64_C(0x260000),
		UINT64_C(0x400000), 30, rm006TableOffset, surfaceOffset, 512, 384, 2048);
	MakeTwoPassTargetContext(rm006SceneArrayDraw, UINT64_C(0x270000),
		UINT64_C(0x400000), 30, rm006TableOffset, surfaceOffset, 512, 384, 2048);
	MakeTwoPassTargetContext(rm006PresentArrayClear, UINT64_C(0x280000),
		UINT64_C(0x600000), 31, rm006TableOffset, surfaceOffset, 512, 384, 2048);
	MakeTwoPassTargetContext(rm006PresentArrayDraw, UINT64_C(0x290000),
		UINT64_C(0x600000), 31, rm006TableOffset, surfaceOffset, 512, 384, 2048);
	rm006SceneArrayDraw.surfaceState[3] |= 0x10;
	rm006PresentArrayDraw.surfaceState[3] |= 0x10;
	Analyzer::Analysis rm006SceneArrayClearDraw = draw;
	Analyzer::Analysis rm006SceneArrayDrawDraw = draw;
	Analyzer::Analysis rm006PresentArrayClearDraw = draw;
	Analyzer::Analysis rm006PresentArrayDrawDraw = draw;
	rm006SceneArrayClearDraw.drawState.stateBaseAddress.values.surfaceState.address =
		UINT64_C(0x260000);
	rm006SceneArrayDrawDraw.drawState.stateBaseAddress.values.surfaceState.address =
		UINT64_C(0x270000);
	rm006PresentArrayClearDraw.drawState.stateBaseAddress.values.surfaceState.address =
		UINT64_C(0x280000);
	rm006PresentArrayDrawDraw.drawState.stateBaseAddress.values.surfaceState.address =
		UINT64_C(0x290000);
	Validator::Metadata rm006SceneArrayClearMetadata, rm006SceneArrayDrawMetadata;
	Validator::Metadata rm006PresentArrayClearMetadata, rm006PresentArrayDrawMetadata;
	assert(Validator::Resolve(rm006SceneArrayClearDraw, rm006Evidence,
		CopyTwoPassTargetState, ResolveTwoPassTarget, &rm006SceneArrayClear,
		rm006SceneArrayClearMetadata) == Validator::kSuccess);
	assert(Validator::Resolve(rm006SceneArrayDrawDraw, rm006Evidence,
		CopyTwoPassTargetState, ResolveTwoPassTarget, &rm006SceneArrayDraw,
		rm006SceneArrayDrawMetadata) == Validator::kSuccess);
	assert(Validator::Resolve(rm006PresentArrayClearDraw, rm006Evidence,
		CopyTwoPassTargetState, ResolveTwoPassTarget, &rm006PresentArrayClear,
		rm006PresentArrayClearMetadata) == Validator::kSuccess);
	assert(Validator::Resolve(rm006PresentArrayDrawDraw, rm006Evidence,
		CopyTwoPassTargetState, ResolveTwoPassTarget, &rm006PresentArrayDraw,
		rm006PresentArrayDrawMetadata) == Validator::kSuccess);
	const auto onlySurfaceArrayDiffers = [](const Validator::Metadata& clear,
		const Validator::Metadata& drawView) {
		const uint8_t* clearBytes = clear.SurfaceStateBytes();
		const uint8_t* drawBytes = drawView.SurfaceStateBytes();
		return memcmp(clearBytes, drawBytes, 3) == 0
			&& ((clearBytes[3] ^ drawBytes[3]) == 0x10)
			&& memcmp(clearBytes + 4, drawBytes + 4,
				Surface::kRenderSurfaceStateBytes - 4) == 0;
	};
	assert(onlySurfaceArrayDiffers(rm006SceneArrayClearMetadata,
		rm006SceneArrayDrawMetadata));
	assert(onlySurfaceArrayDiffers(rm006PresentArrayClearMetadata,
		rm006PresentArrayDrawMetadata));
	Validator::Metadata rm006ArrayTargets[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	rm006ArrayTargets[1] = rm006SceneArrayClearMetadata;
	rm006ArrayTargets[2] = rm006SceneArrayDrawMetadata;
	rm006ArrayTargets[3] = rm006SceneArrayDrawMetadata;
	rm006ArrayTargets[4] = rm006SceneArrayDrawMetadata;
	rm006ArrayTargets[5] = rm006PresentArrayClearMetadata;
	rm006ArrayTargets[6] = rm006PresentArrayDrawMetadata;
	assert(Snapshot::ValidateRm006SceneTargetMetadata(rm006ArrayTargets));
	TestRm006SevenOperationOwnerMapping(rm006ArrayTargets);
	Validator::Metadata wrongSceneTarget[Analyzer::StagedDrawAnalysis::kMaxOperationCount];
	memcpy(wrongSceneTarget, rm006Targets, sizeof(wrongSceneTarget));
	wrongSceneTarget[3] = presentClearMetadata;
	assert(!Snapshot::ValidateRm006SceneTargetMetadata(wrongSceneTarget));

	Resolver::SampledPair pair = {};
	pair.bindingTableIndex = 1;
	pair.imagePayloadRecord = 0;
	pair.surfaceStateRecord = 1;
	Resolver::OwnerRange sceneOwner = {sceneClearMetadata.Target().handle,
		sceneClearMetadata.Target().clientOwned,
		sceneClearMetadata.Target().allocationBase,
		sceneClearMetadata.Target().allocationBytes,
		sceneClearMetadata.Target().requestedAddress,
		sceneClearMetadata.Target().requestedBytes,
		sceneClearMetadata.Target().offset};
	Resolver::RangeRecord records[2] = {};
	records[0] = {Resolver::kImagePayloadRange, 1,
		sceneClearMetadata.RenderFootprint().BaseAddress(),
		(size_t)sceneClearMetadata.RenderFootprint().MainImageBytes(),
		Resolver::kNoStagingOffset, sceneOwner};
	const uint64_t sampledSceneSurfaceAddress =
		sceneClearMetadata.SurfaceStateAddress() + 64;
	Resolver::OwnerRange sampledSceneSurfaceOwner = {31, true,
		sampledSceneSurfaceAddress, 64, sampledSceneSurfaceAddress, 64, 0};
	records[1] = {Resolver::kSurfaceStateRange, 1,
		sampledSceneSurfaceAddress, 64, 0, sampledSceneSurfaceOwner};
	Resolver::Output sampled = {};
	sampled.pairs = &pair; sampled.pairCapacity = 1; sampled.pairCount = 1;
	sampled.records = records; sampled.recordCapacity = 2; sampled.recordCount = 2;
	sampled.stagedByteCount = 64; sampled.stageKnown = true;
	sampled.stage = Resolver::kFragmentStage;
	uint8_t staging[64];
	memcpy(staging, sceneClearMetadata.SurfaceStateBytes(), sizeof(staging));
	const bool chainValid = TargetChain::ValidateTwoPass(sceneClearMetadata, sceneDrawMetadata,
		presentClearMetadata, presentDrawMetadata, sampled, staging, sizeof(staging));
	assert(chainValid);
	TargetChain::TwoPassImageLayout layout = {};
	assert(TargetChain::PlanTwoPassImageLayout(sceneClearMetadata,
		presentClearMetadata, 8192, layout));
	assert(layout.targetAlignment == Validator::Y64KSurfacePolicy::kBaseAlignment
		&& layout.sceneBytes == sceneClearMetadata.RenderFootprint().MainImageBytes()
		&& layout.presentBytes == presentClearMetadata.RenderFootprint().MainImageBytes()
		&& (layout.sceneOffset & (layout.targetAlignment - 1)) == 0
		&& (layout.presentOffset & (layout.targetAlignment - 1)) == 0
		&& layout.presentOffset >= layout.sceneOffset + layout.sceneMappingBytes
		&& layout.imageMappingBytes >= layout.presentOffset + layout.presentMappingBytes);
	Snapshot::StagedDrawPlan ownerPlan = {};
	ownerPlan.twoPass = true;
	ownerPlan.spanCount = 1;
	ownerPlan.spans[0].imageOffset = 0;
	ownerPlan.spans[0].logicalBytes = 4096;
	ownerPlan.spans[0].mappingBytes = 4096;
	ownerPlan.spans[0].sourceGpu = UINT64_C(0x8000);
	ownerPlan.spans[0].sourceBytes = 4096;
	ownerPlan.spans[0].kind = Snapshot::kCommand;
	size_t cursor = 4096;
	const Validator::Metadata targets[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {sceneClearMetadata, sceneDrawMetadata,
		presentClearMetadata, presentDrawMetadata};
	Analyzer::StagedDrawAnalysis schedule = {};
	schedule.twoPass = true;
	schedule.count = schedule.ExpectedCount();
	assert(Snapshot::AppendTwoPassTargetSpans(schedule, targets, sampled, staging,
		sizeof(staging), ownerPlan, cursor)
		== Snapshot::kSuccess);
	// Depth clear, color clear, two scene draws, present clear and present draw.
	schedule.sceneDepthClear = true;
	schedule.additionalSceneDraws = 1;
	schedule.count = schedule.ExpectedCount();
	Validator::Metadata overlayTargets[Analyzer::StagedDrawAnalysis::kMaxOperationCount] =
		{{}, sceneClearMetadata, sceneDrawMetadata, sceneDrawMetadata,
			presentClearMetadata, presentDrawMetadata};
	assert(Snapshot::ValidateTwoPassColorTargets(schedule, overlayTargets, sampled,
		staging, sizeof(staging)));
	overlayTargets[schedule.LastSceneDrawIndex()] = presentDrawMetadata;
	assert(!Snapshot::ValidateTwoPassColorTargets(schedule, overlayTargets, sampled,
		staging, sizeof(staging)));
	assert(ownerPlan.spans[ownerPlan.attachment].kind == Snapshot::kRenderTarget
		&& ownerPlan.spans[ownerPlan.attachment].gpuWrites
		&& ownerPlan.spans[ownerPlan.readback].kind == Snapshot::kRenderTarget
		&& ownerPlan.spans[ownerPlan.readback].gpuWrites
		&& ownerPlan.attachment != ownerPlan.readback);
	assert(!TargetChain::ValidateTwoPass(sceneClearMetadata, sceneDrawMetadata,
		sceneClearMetadata, sceneDrawMetadata, sampled, staging, sizeof(staging)));
	records[0].address = presentClearMetadata.RenderFootprint().BaseAddress();
	records[0].owner = {presentClearMetadata.Target().handle,
		presentClearMetadata.Target().clientOwned,
		presentClearMetadata.Target().allocationBase,
		presentClearMetadata.Target().allocationBytes,
		presentClearMetadata.Target().requestedAddress,
		presentClearMetadata.Target().requestedBytes,
		presentClearMetadata.Target().offset};
	assert(!TargetChain::ValidateTwoPass(sceneClearMetadata, sceneDrawMetadata,
		presentClearMetadata, presentDrawMetadata, sampled, staging, sizeof(staging)));
}

static void
MakeTwoPassTargetContext(TwoPassTargetContext& context, uint64_t surfaceBase,
	uint64_t targetAddress, uint64_t handle, uint64_t tableOffset,
	uint64_t surfaceOffset, uint32_t width, uint32_t height,
	uint32_t rowPitchBytes)
{
	context.tableAddress = surfaceBase + tableOffset;
	context.surfaceAddress = surfaceBase + surfaceOffset;
	context.targetAddress = targetAddress;
	context.width = width;
	context.height = height;
	context.rowPitchBytes = rowPitchBytes;
	const uint64_t tileRows = (uint64_t(height) + 127) / 128;
	const uint64_t tileColumns = rowPitchBytes / 512;
	context.targetBytes = (size_t)(tileRows * tileColumns * 65536);
	context.targetHandle = handle;
	WriteDword(context.tableEntry, (uint32_t)surfaceOffset);
	EncodeYsRgba8Surface(context.surfaceState, targetAddress, width, height,
		rowPitchBytes);
}

static bool
CopyDrawRange(void* context, uint64_t address, size_t bytes,
	void* destination)
{
	SourceMemory& memory = *(SourceMemory*)context;
	const void* source = NULL;
	if (address == UINT64_C(0x100100) && bytes == sizeof(memory.vertexShader))
		source = memory.vertexShader;
	else if (address == UINT64_C(0x100200) && bytes == 16)
		source = memory.fragmentShader;
	else if (address == UINT64_C(0x100300)
		&& bytes == sizeof(memory.sampledVertexShader))
		source = memory.sampledVertexShader;
	else if (address == UINT64_C(0x100400)
		&& bytes == sizeof(memory.sampledFragmentShader))
		source = memory.sampledFragmentShader;
	else if (address == UINT64_C(0x400000) && bytes == 32)
		source = memory.vertexData;
	else if (address == UINT64_C(0x500002) && bytes == 6)
		source = memory.indexData + 2;
	else if (address == UINT64_C(0x300000) && bytes == 4096)
		source = memory.targetData;
	else if (address >= 0x600000 && address - 0x600000 < sizeof(memory.dynamicData)
		&& bytes <= sizeof(memory.dynamicData) - (address - 0x600000))
		source = memory.dynamicData + (address - 0x600000);
	else if (address == UINT64_C(0x700000) && bytes == 4096)
		source = memory.sampledDataA;
	else if (address == UINT64_C(0x710000) && bytes == 4096)
		source = memory.sampledDataB;
	else {
		return false;
	}
	memcpy(destination, source, bytes);
	return true;
}

static bool
RevalidateOwnerImage(void*, const Snapshot::OwnerImage& image,
	const uint32_t* words, size_t commandBytes)
{
	const size_t wordCount = commandBytes / sizeof(*words);
	if (wordCount != 27 || image.commandBytes != commandBytes
		|| image.commandMappingBytes != 4096 || image.imageBytes != 32768
		|| image.resourceCount != 7 || image.lifetimeToken != 99
		|| words[wordCount - 1] != UINT32_C(0x05000000))
		return false;
	if (!image.resources[0].ownerGpu || image.resources[0].gpuWrites
		|| image.resources[0].mappingBytes != 4096
		|| image.resources[1].gpuWrites || image.resources[2].gpuWrites
		|| image.resources[3].gpuWrites || image.resources[4].gpuWrites
		|| image.resources[5].gpuWrites || image.resources[6].gpuWrites != true)
		return false;
	for (size_t i = 0; i < image.resourceCount; ++i) {
		const Snapshot::ResourceRange& range = image.resources[i];
		if (range.ownerGpu < image.gpuBase
			|| range.mappingBytes > image.gpuBase + image.imageBytes
				- range.ownerGpu
			|| ((uintptr_t)range.ownerCpu & (uintptr_t)0xfff) != 0
			|| (range.ownerGpu & UINT64_C(0xfff)) != 0
			|| range.mappingBytes == 0 || (range.mappingBytes & 0xfff) != 0)
			return false;
		for (size_t j = 0; j < i; ++j) {
			const Snapshot::ResourceRange& prior = image.resources[j];
			if (range.ownerGpu < prior.ownerGpu + prior.mappingBytes
				&& prior.ownerGpu < range.ownerGpu + range.mappingBytes)
				return false;
		}
	}
	if ((((uint64_t)words[1] << 32) | (words[0] & ~UINT32_C(0xfff)))
			!= image.gpuBase
		|| (((uint64_t)words[3] << 32) | (words[2] & ~UINT32_C(0xfff)))
			!= image.resources[4].ownerGpu
		|| words[4] != 4096 || words[5] != 8192 || words[6] != 0)
		return false;
	if ((((uint64_t)words[9] << 32) | words[8])
			!= image.resources[3].ownerGpu
		|| words[10] != 32
		|| words[11] != UINT32_C(0x780a0003)
		|| (((uint64_t)words[14] << 32) | words[13])
			!= image.resources[2].ownerGpu
		|| words[15] != 6 || words[16] != UINT32_C(0x7b000808)
		|| words[18] != 3 || words[19] != 0)
		return false;
	const uint8_t* table = (const uint8_t*)image.resources[4].ownerCpu;
	const uint8_t* surface = (const uint8_t*)image.resources[5].ownerCpu;
	if (ReadDword(table + 12) != 4096
		|| (((uint64_t)ReadDword(surface + 36) << 32)
			| ReadDword(surface + 32)) != image.resources[6].ownerGpu
		|| !image.resources[6].gpuWrites)
		return false;
	return true;
}

struct YsDrawCopyContext {
	SourceMemory* source;
	const Validator::Metadata* metadata;
};

static bool
CopyYsDrawRange(void* context, uint64_t address, size_t bytes,
	void* destination)
{
	YsDrawCopyContext& copy = *(YsDrawCopyContext*)context;
	if (address == UINT64_C(0x300000) && bytes == sizeof(sYsTargetBytes)) {
		memcpy(destination, sYsTargetBytes, bytes);
		return true;
	}
	return CopyDrawRange(copy.source, address, bytes, destination);
}

static bool
RevalidateYsDrawImage(void* context, const Snapshot::OwnerImage& image,
	const uint32_t*, size_t commandBytes)
{
	YsDrawCopyContext& validation = *(YsDrawCopyContext*)context;
	if (validation.metadata == NULL || image.commandBytes != commandBytes
		|| image.resourceCount != 7)
		return false;
	const Snapshot::ResourceRange& surface = image.resources[5];
	const Snapshot::ResourceRange& target = image.resources[6];
	for (size_t i = 0; i < image.resourceCount; ++i) {
		if (image.resources[i].gpuWrites
			!= (image.resources[i].kind == Snapshot::kRenderTarget))
			return false;
	}
	return surface.kind == Snapshot::kSurfaceState && !surface.gpuWrites
		&& target.kind == Snapshot::kRenderTarget && target.gpuWrites
		&& target.byteSize == sizeof(sYsTargetBytes)
		&& (target.ownerGpu & UINT64_C(0xffff)) == 0
		&& Validator::ValidateRelocatedTargetDescriptor(*validation.metadata,
			(const uint8_t*)surface.ownerCpu, surface.byteSize,
			target.ownerGpu, target.byteSize);
}

static void
TestBuildsCompleteRelocatedOneDrawImage()
{
	Analyzer::Analysis analysis = {};
	SourceMemory memory = {};
	EncodeVertexShader(memory.vertexShader);
	EncodeFragmentShader(memory.fragmentShader);
	for (size_t i = 0; i < sizeof(memory.vertexData); ++i)
		memory.vertexData[i] = (uint8_t)(i ^ 0x55);
	const uint8_t indexData[] = {0, 0, 1, 0, 2, 0, 3, 0};
	memcpy(memory.indexData, indexData, sizeof(indexData));
	for (size_t i = 0; i < sizeof(memory.targetData); ++i)
		memory.targetData[i] = (uint8_t)(i ^ 0xa5);
	WriteDword(memory.tableEntry, 0x240);
	EncodeSurface(memory.surfaceState, UINT64_C(0x300000));

	analysis.drawCount = 1;
	analysis.fetchRangeCount = 1;
	analysis.drawState.captured = true;
	analysis.drawState.singleDirectDraw = true;
	analysis.drawState.stateBaseAddress.knownBaseMask =
		Analyzer::StateBaseAddressState::kInstructionBase
		| Analyzer::StateBaseAddressState::kSurfaceStateBase;
	analysis.drawState.stateBaseAddress.values.instruction.address =
		UINT64_C(0x100000);
	analysis.drawState.stateBaseAddress.values.surfaceState.address =
		UINT64_C(0x200000);
	analysis.drawState.renderStages.vertex.stateKnown = true;
	analysis.drawState.renderStages.vertex.enabled = true;
	analysis.drawState.renderStages.vertex.kernelStartPointer = 0x100;
	analysis.drawState.renderStages.pixel.stateKnown = true;
	analysis.drawState.renderStages.pixel.active = true;
	analysis.drawState.renderStages.pixel.dispatchEnabled[0] = true;
	analysis.drawState.renderStages.pixel.kernelStartPointer[0] = 0x200;
	analysis.drawState.renderStages.pixel.bindingTablePointerKnown = true;
	analysis.drawState.renderStages.pixel.bindingTablePointerOffset = 0x100;
	analysis.drawState.renderStages.pixel.bindingTableEntryCount = 8;
	analysis.drawState.sourceLocations.sbaInstruction = {true, 0, 0};
	analysis.drawState.sourceLocations.sbaInstructionSize = {true, 0, 7};
	auto& instructionSba = analysis.drawState.stateBaseAddress;
	instructionSba.knownSizeMask |= Analyzer::StateBaseAddressState::kInstructionSize;
	instructionSba.values.instructionSizeUnits = 0xc0000;
	instructionSba.values.instructionSizeModifyEnable = true;
	analysis.drawState.sourceLocations.sbaSurface = {true, 0, 2};
	analysis.drawState.sourceLocations.vertexKernelPointer = {true, 0, 4};
	analysis.drawState.sourceLocations.pixelKernelPointer[0] = {true, 0, 5};
	analysis.drawState.sourceLocations.pixelBindingTablePointer = {true, 0, 6};
	analysis.drawState.indexed = true;
	analysis.drawState.indexBuffer.valid = true;
	analysis.drawState.indexBuffer.buffer = {UINT64_C(0x500000), 8, 2};
	analysis.drawState.indexBuffer.addressLocation = {true, 0, 13};
	analysis.drawState.indexBuffer.sizeLocation = {true, 0, 15};
	analysis.drawState.indexBuffer.formatLocation = {true, 0, 12};
	analysis.drawState.directDraw = {true, 0, 0, 1, 3, 0};
	analysis.drawState.indexRange = {UINT64_C(0x500002), 6};
	analysis.drawState.firstIndexLocation = {true, 0, 19};
	analysis.drawState.vertexBufferCount = 1;
	analysis.drawState.vertexBuffers[0] = {0, UINT64_C(0x400000), 128,
		{true, 0, 8}, {true, 0, 10}};
	analysis.drawState.fetchRangeCount = 1;
	analysis.drawState.fetchRanges[0] = {0, UINT64_C(0x400010), 16};

	Effects::Analysis vertexEffects = {};
	assert(Effects::AnalyzeVertex(memory.vertexShader,
		sizeof(memory.vertexShader), vertexEffects) == Effects::Success);
	Effects::Analysis fragmentEffects = {};
	assert(Effects::Analyze(memory.fragmentShader, sizeof(memory.fragmentShader),
		fragmentEffects) == Effects::Success);
	Snapshot::ShaderSpan vertexShader = {
		&vertexEffects, UINT64_C(0x100100), sizeof(memory.vertexShader), true};
	Snapshot::ShaderSpan fragmentShader = {
		&fragmentEffects, UINT64_C(0x100200), 16, true};

	Validator::ShaderEvidence evidence = {
		&fragmentEffects, UINT64_C(0x100200), sizeof(memory.fragmentShader), true};
	Validator::Metadata metadata;
	assert(Validator::Resolve(analysis, evidence, CopyTargetState,
		ResolveTarget, &memory, metadata) == Validator::kSuccess);
	TestValidateTwoPassTargetOwnership(analysis, evidence, metadata);

	uint32_t command[27] = {UINT32_C(0x100011), 0,
		UINT32_C(0x200011), 0, UINT32_C(0x100), UINT32_C(0x200),
		UINT32_C(0x20), UINT32_C(0xc0000001), UINT32_C(0x400000), 0, 128,
		UINT32_C(0x780a0003), UINT32_C(0x901), UINT32_C(0x500000), 0, 8,
		UINT32_C(0x7b000808), UINT32_C(1) << 8, 3, 1, 1, 0, 0, 0, 0, 0,
		UINT32_C(0x05000000)};
	Snapshot::DrawPlan plan = {};
	analysis.drawState.renderStages.vertex.kernelStartPointer = 0x100100;
	assert(Snapshot::PlanDraw(UINT64_C(0x8000), sizeof(command), 1,
		analysis, vertexShader, fragmentShader, metadata, plan)
		== Snapshot::kInvalidProof);
	analysis.drawState.renderStages.vertex.kernelStartPointer = 0x100;
	analysis.drawState.renderStages.pixel.kernelStartPointer[0] = 0x100200;
	assert(Snapshot::PlanDraw(UINT64_C(0x8000), sizeof(command), 1,
		analysis, vertexShader, fragmentShader, metadata, plan)
		== Snapshot::kInvalidProof);
	analysis.drawState.renderStages.pixel.kernelStartPointer[0] = 0x200;
	{
		Analyzer::Analysis clear = analysis;
		clear.drawState.singleDirectDraw = false;
		clear.drawState.rectangleClear = true;
		clear.drawState.indexed = false;
		clear.drawState.indexRange = {};
		clear.drawState.directDraw = {false, 0, 3, 0, 0, 0};
		clear.drawState.renderStages.vertex.enabled = false;
		clear.drawState.sourceLocations.vertexKernelPointer = {};
		clear.drawState.vertexBuffers[0].byteSize = 36;
		clear.drawState.fetchRanges[0] = {0, UINT64_C(0x400000), 36};
		auto& sba = clear.drawState.stateBaseAddress;
		sba.knownBaseMask |= Analyzer::StateBaseAddressState::kDynamicStateBase;
		sba.knownSizeMask |= Analyzer::StateBaseAddressState::kDynamicStateSize;
		sba.values.dynamicState.address = 0x600000;
		sba.values.dynamicStateSizeUnits = 1;
		clear.drawState.sourceLocations.sbaDynamicState = {true, 0, 21};
		clear.drawState.sourceLocations.sbaDynamicStateSize = {true, 0, 23};
		using Dynamic = IntelN100Gen12DrawDynamicState;
		auto& dynamic = clear.drawState.dynamicState;
		dynamic.count = 3;
		dynamic.references[Dynamic::kCcViewport] = {{true, 0, 24}, 0x600040, 0x40};
		dynamic.references[Dynamic::kColorCalc] = {{true, 0, 25}, 0x600080, 0x81};
		dynamic.references[Dynamic::kBlend] = {{true, 0, 26}, 0x600100, 0x101};
		uint32_t clearCommand[30] = {};
		memcpy(clearCommand, command, 11 * sizeof(uint32_t));
		clearCommand[4] = 0;
		clearCommand[10] = 36;
		clearCommand[21] = 0x600011;
		clearCommand[23] = 0x1001;
		clearCommand[24] = 0x40;
		clearCommand[25] = 0x81;
		clearCommand[26] = 0x101;
		clearCommand[29] = 0x05000000;
		const Snapshot::ShaderSpan noVertexShader = {};
		Snapshot::DrawPlan clearPlan = {};
		assert(Snapshot::PlanDraw(0x8000, sizeof(clearCommand), 1, clear,
			noVertexShader, fragmentShader, metadata, clearPlan) == Snapshot::kSuccess);
		assert(clearPlan.spans[1].kind == Snapshot::kFragmentShader);

		struct ClearCopyContext {
			SourceMemory* source;
			uint8_t positions[36];
		};
		ClearCopyContext copy = {&memory, {
			0, 0, 0, 0x42, 0, 0, 0, 0x42, 0, 0, 0, 0,
			0, 0, 0, 0, 0, 0, 0, 0x42, 0, 0, 0, 0,
			0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		}};
		const auto copyClear = [](void* context, uint64_t gpu, size_t bytes, void* out) {
			ClearCopyContext& data = *static_cast<ClearCopyContext*>(context);
			if (gpu == 0x400000 && bytes == sizeof(data.positions)) {
				memcpy(out, data.positions, bytes);
				return true;
			}
			return CopyDrawRange(data.source, gpu, bytes, out);
		};
		const auto acceptClear = [](void*, const Snapshot::OwnerImage& image,
			const uint32_t* relocated, size_t) {
			const uint64_t positions = (uint64_t(relocated[9]) << 32) | relocated[8];
			if (relocated[4] != 0 || image.resources[0].kind != Snapshot::kFragmentShader
				|| image.resources[1].kind != Snapshot::kVertexFetch
				|| positions != image.resources[1].ownerGpu)
				return false;
			for (size_t i = 0; i < image.resourceCount; ++i) {
				if (image.resources[i].kind == Snapshot::kVertexShader)
					return false;
			}
			return true;
		};
		alignas(4096) static uint8_t clearImage[32768];
		Snapshot::OwnerImage built = {};
		Snapshot::SampledSnapshot recheck = {};
		assert(Snapshot::BuildDraw(clearCommand, sizeof(clearCommand), 0x8000, 1,
			clearPlan, clear, noVertexShader, fragmentShader, metadata, 99,
			0x800000, clearImage, sizeof(clearImage), copyClear, acceptClear,
			&copy, built, recheck) == Snapshot::kSuccess);
		copy.positions[3] = 0x43;
		assert(Snapshot::BuildDraw(clearCommand, sizeof(clearCommand), 0x8000, 1,
			clearPlan, clear, noVertexShader, fragmentShader, metadata, 99,
			0x800000, clearImage, sizeof(clearImage), copyClear, acceptClear,
			&copy, built, recheck) == Snapshot::kInvalidProof);
		assert(built.resourceCount == 0);
		// Model the packed 256 x 1 UINT4 buffer fill. The copied position
		// stream must cover exactly the resolved output, including its height.
		clear.rectangleClear.valid = true;
		clear.drawState.renderStages.pixel.bindingTableEntryCount = 1;
		EncodeFragmentShader(memory.fragmentShader, 0);
		Effects::Analysis fillEffects = {};
		assert(Effects::Analyze(memory.fragmentShader, sizeof(memory.fragmentShader),
			fillEffects) == Effects::Success);
		Validator::ShaderEvidence fillEvidence = {
			&fillEffects, 0x100200, sizeof(memory.fragmentShader), true};
		Snapshot::ShaderSpan fillShader = {
			&fillEffects, 0x100200, sizeof(memory.fragmentShader), true};
		const auto copyFill = [](void* context, uint64_t address, size_t bytes,
			void* destination, Validator::OwnerRange& owner) {
			if (address == 0x200100 && bytes == 4) {
				memcpy(destination, ((SourceMemory*)context)->tableEntry, bytes);
				owner = {1, true, address, bytes, address, bytes, 0};
				return true;
			}
			return CopyTargetState(context, address, bytes, destination, owner);
		};
		const uint32_t surface[16] = {0x20094000, 0xe0000001, 255, 4095,
			0, 0x100, 0, 0x09770000, 0x300000};
		memcpy(memory.surfaceState, surface, sizeof(surface));
		Validator::Metadata fill;
		assert(Validator::Resolve(clear, fillEvidence, copyFill,
			ResolveTarget, &memory, fill) == Validator::kSuccess);
		assert(Snapshot::PlanDraw(0x8000, sizeof(clearCommand), 1, clear,
			noVertexShader, fillShader, fill, clearPlan) == Snapshot::kSuccess);
		WriteDword(copy.positions, 0x43800000);
		WriteDword(copy.positions + 4, 0x3f800000);
		WriteDword(copy.positions + 16, 0x3f800000);
		auto buildFill = [&]() {
			return Snapshot::BuildDraw(clearCommand, sizeof(clearCommand), 0x8000, 1,
				clearPlan, clear, noVertexShader, fillShader, fill, 99,
				0x800000, clearImage, sizeof(clearImage), copyClear, acceptClear,
				&copy, built, recheck);
		};
		assert(buildFill() == Snapshot::kSuccess);
		WriteDword(copy.positions, 0x43808000);
		assert(buildFill() == Snapshot::kInvalidProof);
		assert(built.resourceCount == 0);
		EncodeFragmentShader(memory.fragmentShader);
		EncodeSurface(memory.surfaceState, 0x300000);
		clear.drawState.rectangleClear = false;
		assert(Snapshot::PlanDraw(0x8000, sizeof(clearCommand), 1, clear,
			noVertexShader, fragmentShader, metadata, clearPlan) == Snapshot::kInvalidProof);
	}
	assert(Snapshot::PlanDraw(UINT64_C(0x8000), sizeof(command), 1,
		analysis, vertexShader, fragmentShader, metadata, plan)
		== Snapshot::kSuccess);
	{
		Analyzer::Analysis constantAnalysis = analysis;
		const uint64_t dynamicBase = UINT64_C(0x600000);
		const uint64_t constants = dynamicBase + 0x200;
		const uint64_t fragmentConstants = dynamicBase + 0x240;
		auto& sba = constantAnalysis.drawState.stateBaseAddress;
		sba.knownBaseMask |= Analyzer::StateBaseAddressState::kDynamicStateBase;
		sba.knownSizeMask |= Analyzer::StateBaseAddressState::kDynamicStateSize;
		sba.values.dynamicState.address = dynamicBase;
		sba.values.dynamicState.modifyEnable = true;
		sba.values.dynamicStateSizeUnits = 1;
		sba.values.dynamicStateSizeModifyEnable = true;
		constantAnalysis.drawState.sourceLocations.sbaDynamicState = {true, 0, 21};
		constantAnalysis.drawState.sourceLocations.sbaDynamicStateSize = {true, 0, 23};
		for (size_t stage = 0; stage < 2; ++stage) {
			auto& push = constantAnalysis.drawState.pushConstants[stage];
			push.valid = true;
			push.packet.stage = stage == 0
				? Policy::Vertex : Policy::Pixel;
			push.packet.ranges[3] = {stage == 0 ? constants : fragmentConstants,
				stage == 0 ? Policy::kBytes : 320};
			push.packetLocation = {true, 0, 26 + 11 * stage};
		}
		uint32_t constantCommand[49] = {};
		memcpy(constantCommand, command, 26 * sizeof(uint32_t));
		constantCommand[21] = ((uint32_t)dynamicBase & UINT32_C(0xfffff000))
			| (UINT32_C(0x33) << 4) | 1;
		constantCommand[22] = (uint32_t)(dynamicBase >> 32);
		constantCommand[23] = (UINT32_C(1) << 12) | 1;
		for (size_t stage = 0; stage < 2; ++stage) {
			uint32_t* packet = constantCommand + 26 + 11 * stage;
			packet[0] = stage == 0 ? UINT32_C(0x78150409) : UINT32_C(0x78170409);
			packet[2] = (stage == 0 ? UINT32_C(1) : UINT32_C(10)) << 16;
			const uint64_t source = stage == 0 ? constants : fragmentConstants;
			packet[9] = (uint32_t)source;
			packet[10] = (uint32_t)(source >> 32);
		}
		constantCommand[48] = UINT32_C(0x05000000);
		Snapshot::DrawPlan constantPlan = {};
		assert(Snapshot::PlanDraw(UINT64_C(0x8000), sizeof(constantCommand), 1,
			constantAnalysis, vertexShader, fragmentShader, metadata, constantPlan)
			== Snapshot::kSuccess);
		assert(constantPlan.dynamic.bytes == 352);
		Snapshot::DrawPlan constantPlanAgain = {};
		assert(Snapshot::PlanDraw(UINT64_C(0x8000), sizeof(constantCommand), 1,
			constantAnalysis, vertexShader, fragmentShader, metadata, constantPlanAgain)
			== Snapshot::kSuccess);
		assert(memcmp(&constantPlan, &constantPlanAgain, sizeof(constantPlan)) == 0);
		assert(constantPlan.dynamic.pushOffsets[0][3] == 0
			&& constantPlan.dynamic.pushOffsets[1][3] == Policy::kBytes);
		memset(memory.dynamicData + 0x200, 0x5a, Policy::kBytes);
		memset(memory.dynamicData + 0x240, 0x6b, 320);
		struct ConstantCopyContext {
			SourceMemory* memory;
			uint64_t source;
			bool reject;
		} copyContext = {&memory, constants, false};
		const auto copyConstants = [](void* context, uint64_t address,
			size_t bytes, void* destination) {
			ConstantCopyContext& copy = *static_cast<ConstantCopyContext*>(context);
			if (copy.reject && address == copy.source)
				return false;
			return CopyDrawRange(copy.memory, address, bytes, destination);
		};
		const auto revalidateConstants = [](void* context,
			const Snapshot::OwnerImage& image, const uint32_t* words, size_t bytes) {
			ConstantCopyContext& copy = *static_cast<ConstantCopyContext*>(context);
			if (copy.reject || bytes != 49 * sizeof(uint32_t)
				|| words[48] != UINT32_C(0x05000000)) {
				return false;
			}
			const Snapshot::ResourceRange* dynamic = NULL;
			for (size_t i = 0; i < image.resourceCount; ++i)
				if (image.resources[i].kind == Snapshot::kDynamicState)
					dynamic = &image.resources[i];
			if (dynamic == NULL || dynamic->gpuWrites
				|| dynamic->byteSize != 352
				|| memcmp(dynamic->ownerCpu,
					copy.memory->dynamicData + 0x200, Policy::kBytes) != 0
				|| memcmp((uint8_t*)dynamic->ownerCpu + Policy::kBytes,
					copy.memory->dynamicData + 0x240, 320) != 0) {
				return false;
			}
			const uint64_t vs = uint64_t(words[36]) << 32 | words[35];
			const uint64_t ps = uint64_t(words[47]) << 32 | words[46];
			const uint64_t sba = uint64_t(words[22]) << 32
				| (words[21] & UINT32_C(0xfffff000));
			Policy::Packet vertex = {}, pixel = {};
			return vs == dynamic->ownerGpu && ps == dynamic->ownerGpu + Policy::kBytes
				&& sba == dynamic->ownerGpu
				&& Policy::Decode(words + 26, 11, Policy::kMocs,
					dynamic->ownerGpu, dynamic->byteSize, vertex)
				&& Policy::Decode(words + 37, 11, Policy::kMocs,
					dynamic->ownerGpu, dynamic->byteSize, pixel)
				&& vertex.stage == Policy::Vertex && pixel.stage == Policy::Pixel
				&& vertex.ranges[3].address == dynamic->ownerGpu
				&& pixel.ranges[3].address == dynamic->ownerGpu + Policy::kBytes
				&& pixel.ranges[3].bytes == 320;
		};
		alignas(4096) uint8_t constantImage[65536] = {};
		Snapshot::OwnerImage constantOutput = {};
		Snapshot::SampledSnapshot constantRecheck = {};
		const Snapshot::Result constantResult = Snapshot::BuildDraw(constantCommand, sizeof(constantCommand),
			UINT64_C(0x8000), 1, constantPlan, constantAnalysis, vertexShader,
			fragmentShader, metadata, 101, UINT64_C(0x900000), constantImage,
			sizeof(constantImage), copyConstants, revalidateConstants, &copyContext,
			constantOutput, constantRecheck);
		assert(constantResult == Snapshot::kSuccess);
		copyContext.reject = true;
		assert(Snapshot::BuildDraw(constantCommand, sizeof(constantCommand),
			UINT64_C(0x8000), 1, constantPlan, constantAnalysis, vertexShader,
			fragmentShader, metadata, 101, UINT64_C(0x900000), constantImage,
			sizeof(constantImage), copyConstants, revalidateConstants, &copyContext,
			constantOutput, constantRecheck) == Snapshot::kInvalidProof);
		assert(constantOutput.resourceCount == 0);
		memset(memory.dynamicData + 0x200, 0, Policy::kBytes);
		memset(memory.dynamicData + 0x240, 0, 320);
	}
	assert(plan.targetGpuAlignment == Surface::kBaseAddressAlignment);
	assert(plan.commandMappingBytes == 4096 && plan.imageBytes == 32768
		&& plan.imageMappingBytes == 32768 && plan.spanCount == 8);
	assert(plan.spans[0].kind == Snapshot::kCommand
		&& plan.spans[0].imageOffset == 0 && !plan.spans[0].gpuWrites);
	for (size_t i = 0; i < plan.spanCount; ++i) {
		assert((plan.spans[i].imageOffset & 4095) == 0);
		assert((plan.spans[i].mappingBytes & 4095) == 0);
		assert(plan.spans[i].logicalBytes <= plan.spans[i].mappingBytes);
		assert(plan.spans[i].imageOffset + plan.spans[i].mappingBytes
			<= plan.imageMappingBytes);
		assert(plan.spans[i].gpuWrites == (i == plan.spanCount - 1));
		if (i != 0)
			assert(plan.spans[i].imageOffset
				== plan.spans[i - 1].imageOffset
					+ plan.spans[i - 1].mappingBytes);
	}
	alignas(4096) uint8_t ownerImage[32768] = {};
	Snapshot::OwnerImage output = {};
	Snapshot::SampledSnapshot sampledRecheck;
	Snapshot::Result built = Snapshot::BuildDraw(command, sizeof(command), UINT64_C(0x8000), 1,
		plan, analysis, vertexShader, fragmentShader, metadata, 99,
		UINT64_C(0x800000), ownerImage, sizeof(ownerImage), CopyDrawRange,
		RevalidateOwnerImage, &memory, output, sampledRecheck);
	assert(built == Snapshot::kSuccess);
	assert(output.cpuBase == ownerImage && output.gpuBase == UINT64_C(0x800000));
	assert(ReadDword(ownerImage + 7 * sizeof(uint32_t)) == 0x3001);
	auto relocatedInstructionProof = analysis;
	auto& relocatedSba = relocatedInstructionProof.drawState.stateBaseAddress.values;
	relocatedSba.instruction.address = output.gpuBase;
	relocatedSba.instruction.modifyEnable = true;
	relocatedSba.instructionSizeUnits = 3;
	assert(Snapshot::ValidateDrawInstructionBounds(output, relocatedInstructionProof));
	relocatedSba.instructionSizeUnits = 2;
	assert(!Snapshot::ValidateDrawInstructionBounds(output, relocatedInstructionProof));
	relocatedSba.instructionSizeUnits = 4;
	assert(!Snapshot::ValidateDrawInstructionBounds(output, relocatedInstructionProof));
	assert(output.commandBytes == sizeof(command) && output.imageBytes == 32768
		&& output.imageMappingBytes == 32768);
	assert(output.resourceCount == 7 && output.lifetimeToken == 99);
	assert(memcmp((uint8_t*)output.resources[0].ownerCpu,
		memory.vertexShader, sizeof(memory.vertexShader)) == 0);
	assert(memcmp((uint8_t*)output.resources[1].ownerCpu,
		memory.fragmentShader, sizeof(memory.fragmentShader)) == 0);
	assert(memcmp((uint8_t*)output.resources[2].ownerCpu,
		memory.indexData + 2, 6) == 0);
	assert(memcmp((uint8_t*)output.resources[3].ownerCpu,
		memory.vertexData, 32) == 0);
	assert(memcmp((uint8_t*)output.resources[6].ownerCpu,
		memory.targetData, sizeof(memory.targetData)) == 0);
	assert(ReadDword(memory.tableEntry) == 0x240);
	assert(ReadDword((const uint8_t*)output.resources[4].ownerCpu + 12) == 4096);
	assert(ReadDword((const uint8_t*)output.resources[4].ownerCpu + 12)
		!= ReadDword(memory.tableEntry));
	alignas(4096) uint8_t undersizedImage[28672];
	memset(undersizedImage, 0xa5, sizeof(undersizedImage));
	Snapshot::OwnerImage undersized = {};
	assert(Snapshot::BuildDraw(command, sizeof(command), UINT64_C(0x8000), 1,
		plan, analysis, vertexShader, fragmentShader, metadata, 99,
		UINT64_C(0x820000), undersizedImage, sizeof(undersizedImage),
		CopyDrawRange, RevalidateOwnerImage, &memory, undersized, sampledRecheck)
		== Snapshot::kCapacityExceeded);
	assert(undersized.imageBytes == 0 && undersized.resourceCount == 0);
	for (size_t i = 0; i < sizeof(undersizedImage); ++i)
		assert(undersizedImage[i] == 0xa5);
	Analyzer::Analysis changedAnalysis = analysis;
	--changedAnalysis.drawState.fetchRanges[0].byteSize;
	alignas(4096) uint8_t rejectedImage[32768];
	memset(rejectedImage, 0xa5, sizeof(rejectedImage));
	Snapshot::OwnerImage rejectedPlan = {};
	assert(Snapshot::BuildDraw(command, sizeof(command), UINT64_C(0x8000), 1,
		plan, changedAnalysis, vertexShader, fragmentShader, metadata, 99,
		UINT64_C(0x810000), rejectedImage, sizeof(rejectedImage), CopyDrawRange,
		RevalidateOwnerImage, &memory, rejectedPlan, sampledRecheck) == Snapshot::kInvalidProof);
	assert(rejectedPlan.imageBytes == 0 && rejectedPlan.resourceCount == 0);
	for (size_t i = 0; i < sizeof(rejectedImage); ++i)
		assert(rejectedImage[i] == 0xa5);
	changedAnalysis = analysis;
	changedAnalysis.drawState.sourceLocations.sbaDynamicState = {true, 0, 21};
	memset(rejectedImage, 0xa5, sizeof(rejectedImage));
	assert(Snapshot::BuildDraw(command, sizeof(command), UINT64_C(0x8000), 1,
		plan, changedAnalysis, vertexShader, fragmentShader, metadata, 99,
		UINT64_C(0x810000), rejectedImage, sizeof(rejectedImage), CopyDrawRange,
		RevalidateOwnerImage, &memory, rejectedPlan, sampledRecheck) == Snapshot::kInvalidProof);
	assert(rejectedPlan.imageBytes == 0 && rejectedPlan.resourceCount == 0);
	for (size_t i = 0; i < sizeof(rejectedImage); ++i)
		assert(rejectedImage[i] == 0xa5);
	// The final post-sync write targets a dedicated page even though the
	// original scratch address is not readable by the copy callback.
	uint32_t scratchCommand[33] = {};
	memcpy(scratchCommand, command, 26 * sizeof(uint32_t));
	const uint32_t scratchWrite[] = {0x7a000204, 0x50107023, 0x600100, 0, 1, 0};
	memcpy(scratchCommand + 26, scratchWrite, sizeof(scratchWrite));
	scratchCommand[32] = 0x05000000;
	Analyzer::Analysis scratchAnalysis = analysis;
	scratchAnalysis.scratchWrites.address = 0x600100;
	scratchAnalysis.scratchWrites.count = 1;
	scratchAnalysis.scratchWrites.destinations[0] = {true, 0, 28};
	Snapshot::DrawPlan scratchPlan = {};
	assert(Snapshot::PlanDraw(0x8000, sizeof(scratchCommand), 1, scratchAnalysis,
		vertexShader, fragmentShader, metadata, scratchPlan) == Snapshot::kSuccess);
	assert(scratchPlan.imageMappingBytes == 36864);
	alignas(4096) uint8_t scratchImage[36864];
	memset(scratchImage, 0xa5, sizeof(scratchImage));
	const auto revalidateScratch = [](void*, const Snapshot::OwnerImage& image,
		const uint32_t* words, size_t bytes) {
		if (image.resourceCount != 8 || bytes != 33 * sizeof(uint32_t))
			return false;
		const Snapshot::ResourceRange& scratch = image.resources[7];
		uint64_t initial = 1;
		memcpy(&initial, scratch.ownerCpu, sizeof(initial));
		return scratch.kind == Snapshot::kPostSyncScratch && scratch.gpuWrites
			&& scratch.byteSize == sizeof(initial) && scratch.mappingBytes == 4096
			&& scratch.sourceGpu == 0x600100 && initial == 0
			&& words[26] == 0x7a000204 && words[27] == 0x50107023
			&& words[30] == 1 && words[31] == 0 && words[32] == 0x05000000
			&& (((uint64_t)words[29] << 32) | words[28]) == scratch.ownerGpu
			&& scratch.ownerGpu == image.gpuBase + 32768;
	};
	Snapshot::OwnerImage scratchOutput = {};
	assert(Snapshot::BuildDraw(scratchCommand, sizeof(scratchCommand), 0x8000, 1,
		scratchPlan, scratchAnalysis, vertexShader, fragmentShader, metadata, 99,
		0x900000, scratchImage, sizeof(scratchImage), CopyDrawRange,
		revalidateScratch, &memory, scratchOutput, sampledRecheck) == Snapshot::kSuccess);
	assert(scratchCommand[28] == 0x600100);
	scratchCommand[28] += 8;
	assert(Snapshot::BuildDraw(scratchCommand, sizeof(scratchCommand), 0x8000, 1,
		scratchPlan, scratchAnalysis, vertexShader, fragmentShader, metadata, 99,
		0x900000, scratchImage, sizeof(scratchImage), CopyDrawRange,
		revalidateScratch, &memory, scratchOutput, sampledRecheck) == Snapshot::kInvalidProof);

	scratchAnalysis.scratchWrites.address = 0x300000; // Original target allocation.
	assert(Snapshot::PlanDraw(0x8000, sizeof(scratchCommand), 1, scratchAnalysis,
		vertexShader, fragmentShader, metadata, scratchPlan) == Snapshot::kInvalidRange);

	// Use the same sized target with a linear descriptor and relocate it.
	WriteDword(memory.surfaceState, UINT32_C(1) << 14 | UINT32_C(1) << 16
		| (uint32_t)Surface::kFormatR8G8B8A8Unorm << 18
		| (uint32_t)Surface::kSurfaceType2D << 29);
	WriteDword(memory.surfaceState + 28, 0x09770000);
	Validator::Metadata linearMetadata;
	assert(Validator::Resolve(analysis, evidence, CopyTargetState,
		ResolveTarget, &memory, linearMetadata) == Validator::kSuccess);
	assert(linearMetadata.RenderFootprint().layout == Validator::kLinearRgba8Target);
	Snapshot::DrawPlan linearPlan = {};
	assert(Snapshot::PlanDraw(0x8000, sizeof(command), 1, analysis,
		vertexShader, fragmentShader, linearMetadata, linearPlan) == Snapshot::kSuccess);
	assert(linearPlan.targetGpuAlignment == 4);
	assert(Snapshot::BuildDraw(command, sizeof(command), 0x8000, 1,
		linearPlan, analysis, vertexShader, fragmentShader, linearMetadata, 99,
		0x800000, ownerImage, sizeof(ownerImage), CopyDrawRange,
		RevalidateOwnerImage, &memory, output, sampledRecheck) == Snapshot::kSuccess);
	const Snapshot::ResourceRange& safeSurface = output.resources[5];
	const Snapshot::ResourceRange& safeTarget = output.resources[6];
	assert(Validator::ValidateRelocatedTargetDescriptor(linearMetadata,
		(const uint8_t*)safeSurface.ownerCpu, safeSurface.byteSize,
		safeTarget.ownerGpu, safeTarget.byteSize));
	assert(memcmp(safeTarget.ownerCpu, memory.targetData,
		sizeof(memory.targetData)) == 0);

	EncodeYsRgba8Surface(memory.surfaceState, UINT64_C(0x300000));
	Validator::Metadata ysMetadata;
	assert(Validator::Resolve(analysis, evidence, CopyTargetState,
		ResolveYsTarget, &memory, ysMetadata) == Validator::kSuccess);
	Snapshot::DrawPlan ysPlan = {};
	assert(Snapshot::PlanDraw(0x8000, sizeof(command), 1, analysis,
		vertexShader, fragmentShader, ysMetadata, ysPlan) == Snapshot::kSuccess);
	assert(ysPlan.targetGpuAlignment == 65536);
	const Snapshot::PlannedSpan& ysTargetSpan = ysPlan.spans[ysPlan.spanCount - 1];
	assert(ysTargetSpan.kind == Snapshot::kRenderTarget);
	assert((ysTargetSpan.imageOffset & UINT64_C(0xfff)) == 0);
	assert(ysTargetSpan.logicalBytes == 262144);
	YsDrawCopyContext ysContext = {&memory, &ysMetadata};
	alignas(4096) uint8_t ysOwnerImage[512 * 1024] = {};
	uint64_t alignedOwnerBase = UINT64_C(0x800000);
	while (((alignedOwnerBase + ysTargetSpan.imageOffset)
			& UINT64_C(0xffff)) != 0)
		alignedOwnerBase += 4096;
	Snapshot::OwnerImage ysOutput = {};
	Snapshot::SampledSnapshot ysRecheck = {};
	assert(Snapshot::BuildDraw(command, sizeof(command), 0x8000, 1,
		ysPlan, analysis, vertexShader, fragmentShader, ysMetadata, 99,
		alignedOwnerBase, ysOwnerImage, sizeof(ysOwnerImage), CopyYsDrawRange,
		RevalidateYsDrawImage, &ysContext, ysOutput, ysRecheck)
		== Snapshot::kSuccess);
	const Snapshot::ResourceRange& ysSurfaceRange = ysOutput.resources[5];
	const Snapshot::ResourceRange& ysTargetRange = ysOutput.resources[6];
	assert((ysTargetRange.ownerGpu & UINT64_C(0xffff)) == 0);
	assert(Validator::ValidateRelocatedTargetDescriptor(ysMetadata,
		(const uint8_t*)ysSurfaceRange.ownerCpu, ysSurfaceRange.byteSize,
		ysTargetRange.ownerGpu, ysTargetRange.byteSize));
	assert(memcmp(ysTargetRange.ownerCpu, sYsTargetBytes,
		sizeof(sYsTargetBytes)) == 0);
	uint64_t misalignedOwnerBase = UINT64_C(0x800000);
	while (((misalignedOwnerBase + ysTargetSpan.imageOffset)
			& UINT64_C(0xffff)) == 0)
		misalignedOwnerBase += 4096;
	assert(Snapshot::BuildDraw(command, sizeof(command), 0x8000, 1, ysPlan,
		analysis, vertexShader, fragmentShader, ysMetadata, 99,
		misalignedOwnerBase, ownerImage, sizeof(ownerImage), CopyDrawRange,
		RevalidateOwnerImage, &memory, output, sampledRecheck)
		== Snapshot::kInvalidProof);
	EncodeSurface(memory.surfaceState, UINT64_C(0x300000));

	using DynamicPolicy = Analyzer::DrawDynamicPolicy;
	uint32_t dynamicCommand[40] = {};
	memcpy(dynamicCommand, command, 26 * sizeof(uint32_t));
	dynamicCommand[26] = 0x600011; // Synthetic fixture SBA address and size fields.
	dynamicCommand[28] = 0x2001;
	Analyzer::Analysis dynamicAnalysis = analysis;
	auto& dynamicDraw = dynamicAnalysis.drawState;
	dynamicDraw.sourceLocations.sbaDynamicState = {true, 0, 26};
	dynamicDraw.sourceLocations.sbaDynamicStateSize = {true, 0, 28};
	dynamicDraw.stateBaseAddress.knownBaseMask |=
		Analyzer::StateBaseAddressState::kDynamicStateBase;
	dynamicDraw.stateBaseAddress.knownSizeMask |=
		Analyzer::StateBaseAddressState::kDynamicStateSize;
	dynamicDraw.stateBaseAddress.values.dynamicState.address = 0x600000;
	dynamicDraw.stateBaseAddress.values.dynamicStateSizeUnits = 2;
	dynamicDraw.dynamicState.count = DynamicPolicy::kCount;
	for (unsigned i = 0; i < DynamicPolicy::kCount; ++i) {
		const auto spec = DynamicPolicy::Describe((DynamicPolicy::Kind)i);
		dynamicCommand[29 + 2 * i] = spec.packet;
		dynamicCommand[30 + 2 * i] = (i * 128) | spec.flags;
		dynamicDraw.dynamicState.references[i] = {{true, 0, 30 + 2 * i},
			0x600000 + i * 128, dynamicCommand[30 + 2 * i]};
	}
	dynamicCommand[39] = 0x05000000;
	WriteDword(memory.dynamicData + 128 + 4, 0x3f800000);

	Snapshot::DrawPlan dynamicPlan = {};
	assert(Snapshot::PlanDraw(0x8000, sizeof(dynamicCommand), 1, dynamicAnalysis,
		vertexShader, fragmentShader, metadata, dynamicPlan) == Snapshot::kSuccess);
	assert(dynamicPlan.dynamic.bytes == 324);
	const auto acceptDynamicImage = [](void*, const Snapshot::OwnerImage& image,
		const uint32_t*, size_t) { return image.resourceCount == 8; };
	assert(Snapshot::BuildDraw(dynamicCommand, sizeof(dynamicCommand), 0x8000, 1,
		dynamicPlan, dynamicAnalysis, vertexShader, fragmentShader, metadata, 99,
		0x900000, scratchImage, sizeof(scratchImage), CopyDrawRange,
		acceptDynamicImage, &memory, output, sampledRecheck) == Snapshot::kSuccess);
	const auto& relocatedHeap = output.resources[6];
	assert(relocatedHeap.kind == Snapshot::kDynamicState && !relocatedHeap.gpuWrites);
	const uint32_t* rewritten = (const uint32_t*)output.cpuBase;
	assert((rewritten[26] & 0xfffff000) == relocatedHeap.ownerGpu);
	assert(rewritten[28] == 0x1001);
	Analyzer::Analysis relocated = dynamicAnalysis;
	auto& state = relocated.drawState.stateBaseAddress.values;
	state.dynamicState.address = relocatedHeap.ownerGpu;
	state.dynamicState.modifyEnable = true;
	state.dynamicStateSizeUnits = 1;
	state.dynamicStateSizeModifyEnable = true;
	for (unsigned i = 0; i < DynamicPolicy::kCount; ++i) {
		const auto spec = DynamicPolicy::Describe((DynamicPolicy::Kind)i);
		const uint32_t offset = dynamicPlan.dynamic.offsets[i];
		assert(rewritten[30 + 2 * i] == (offset | spec.flags));
		auto& reference = relocated.drawState.dynamicState.references[i];
		reference.address = relocatedHeap.ownerGpu + offset;
		reference.encodedPointer = rewritten[30 + 2 * i];
		assert(memcmp((uint8_t*)relocatedHeap.ownerCpu + offset,
			memory.dynamicData + i * 128, spec.bytes) == 0);
	}
	assert(Snapshot::ValidateDrawDynamicRelocations(output, dynamicPlan,
		dynamicAnalysis, relocated));
	// Captured V81T source-over state must agree with its direct PS controls.
	const size_t sourceBlend = DynamicPolicy::kBlend * 128;
	WriteDword(memory.dynamicData + sourceBlend, UINT32_C(0x40000000));
	WriteDword(memory.dynamicData + sourceBlend + 4, UINT32_C(0x8e603300));
	WriteDword(memory.dynamicData + sourceBlend + 8, UINT32_C(0x0000000b));
	dynamicDraw.psBlendKnown = true;
	dynamicDraw.psBlend = UINT32_C(0x6198e680);
	relocated.drawState.psBlendKnown = true;
	relocated.drawState.psBlend = dynamicDraw.psBlend;
	Snapshot::DrawPlan nonzeroTargetBlend = {};
	assert(Snapshot::PlanDraw(0x8000, sizeof(dynamicCommand), 1, dynamicAnalysis,
		vertexShader, fragmentShader, metadata, nonzeroTargetBlend)
		== Snapshot::kInvalidProof);
	EncodeFragmentShader(memory.fragmentShader, 0);
	Effects::Analysis blendFragmentEffects = {};
	assert(Effects::Analyze(memory.fragmentShader, sizeof(memory.fragmentShader),
		blendFragmentEffects) == Effects::Success);
	Snapshot::ShaderSpan blendFragment = {&blendFragmentEffects,
		UINT64_C(0x100200), sizeof(memory.fragmentShader), true};
	Validator::ShaderEvidence blendEvidence = {&blendFragmentEffects,
		UINT64_C(0x100200), sizeof(memory.fragmentShader), true};
	const auto copyBlendTargetState = [](void* context, uint64_t address,
		size_t bytes, void* destination, Validator::OwnerRange& owner) {
		if (address == UINT64_C(0x200100) && bytes == 4) {
			memcpy(destination, ((SourceMemory*)context)->tableEntry, bytes);
			owner = {1, true, address, bytes, address, bytes, 0};
			return true;
		}
		return CopyTargetState(context, address, bytes, destination, owner);
	};
	Validator::Metadata blendMetadata;
	assert(Validator::Resolve(dynamicAnalysis, blendEvidence, copyBlendTargetState,
		ResolveTarget, &memory, blendMetadata) == Validator::kSuccess);
	assert(blendMetadata.BindingTableIndex() == 0);
	assert(Snapshot::PlanDraw(0x8000, sizeof(dynamicCommand), 1, dynamicAnalysis,
		vertexShader, blendFragment, blendMetadata, dynamicPlan) == Snapshot::kSuccess);

	assert(Snapshot::BuildDraw(dynamicCommand, sizeof(dynamicCommand), 0x8000, 1,
		dynamicPlan, dynamicAnalysis, vertexShader, blendFragment, blendMetadata, 99,
		0x900000, scratchImage, sizeof(scratchImage), CopyDrawRange,
		acceptDynamicImage, &memory, output, sampledRecheck) == Snapshot::kSuccess);
	assert(Snapshot::ValidateDrawDynamicRelocations(output, dynamicPlan,
		dynamicAnalysis, relocated));
	const size_t copiedBlend = dynamicPlan.dynamic.offsets[DynamicPolicy::kBlend];
	WriteDword((uint8_t*)relocatedHeap.ownerCpu + copiedBlend + 4,
		UINT32_C(0x8e603300) ^ (UINT32_C(1) << 26));
	assert(!Snapshot::ValidateDrawDynamicRelocations(output, dynamicPlan,
		dynamicAnalysis, relocated));
	WriteDword((uint8_t*)relocatedHeap.ownerCpu + copiedBlend + 4,
		UINT32_C(0x8e603300));
	relocated.drawState.psBlend ^= UINT32_C(1) << 29;
	assert(!Snapshot::ValidateDrawDynamicRelocations(output, dynamicPlan,
		dynamicAnalysis, relocated));
	relocated.drawState.psBlend = dynamicDraw.psBlend;
	dynamicDraw.psBlendKnown = false;
	assert(Snapshot::BuildDraw(dynamicCommand, sizeof(dynamicCommand), 0x8000, 1,
		dynamicPlan, dynamicAnalysis, vertexShader, blendFragment, blendMetadata, 99,
		0x900000, scratchImage, sizeof(scratchImage), CopyDrawRange,
		acceptDynamicImage, &memory, output, sampledRecheck) == Snapshot::kInvalidProof);
	// Restore the legacy opaque fixture before its existing corruption checks.
	dynamicDraw.psBlendKnown = false;
	dynamicDraw.psBlend = 0;
	relocated.drawState.psBlendKnown = false;
	relocated.drawState.psBlend = 0;
	memset(memory.dynamicData + sourceBlend, 0, 68);
	EncodeFragmentShader(memory.fragmentShader);
	assert(Snapshot::PlanDraw(0x8000, sizeof(dynamicCommand), 1, dynamicAnalysis,
		vertexShader, fragmentShader, metadata, dynamicPlan) == Snapshot::kSuccess);
	assert(Snapshot::BuildDraw(dynamicCommand, sizeof(dynamicCommand), 0x8000, 1,
		dynamicPlan, dynamicAnalysis, vertexShader, fragmentShader, metadata, 99,
		0x900000, scratchImage, sizeof(scratchImage), CopyDrawRange,
		acceptDynamicImage, &memory, output, sampledRecheck) == Snapshot::kSuccess);

	WriteDword((uint8_t*)relocatedHeap.ownerCpu + 24, 1); // Reserved SF dword.
	assert(!Snapshot::ValidateDrawDynamicRelocations(output, dynamicPlan,
		dynamicAnalysis, relocated));
	WriteDword(memory.dynamicData + 24, 1);
	assert(Snapshot::BuildDraw(dynamicCommand, sizeof(dynamicCommand), 0x8000, 1,
		dynamicPlan, dynamicAnalysis, vertexShader, fragmentShader, metadata, 99,
		0x900000, scratchImage, sizeof(scratchImage), CopyDrawRange,
		acceptDynamicImage, &memory, output, sampledRecheck) == Snapshot::kInvalidProof);

	dynamicDraw.dynamicState.references[DynamicPolicy::kCcViewport].address = 0x600000;
	dynamicDraw.dynamicState.references[DynamicPolicy::kCcViewport].encodedPointer = 0;
	assert(Snapshot::PlanDraw(0x8000, sizeof(dynamicCommand), 1, dynamicAnalysis,
		vertexShader, fragmentShader, metadata, dynamicPlan) == Snapshot::kInvalidRange);

	memset(ownerImage, 0xa5, sizeof(ownerImage));
	fragmentEffects.samplerSendCount = 1;
	Snapshot::OwnerImage rejected = {};
	assert(Snapshot::BuildDraw(command, sizeof(command), UINT64_C(0x8000), 1,
		plan, analysis, vertexShader, fragmentShader, metadata, 99,
		UINT64_C(0x800000), ownerImage, sizeof(ownerImage), CopyDrawRange,
		RevalidateOwnerImage, &memory, rejected, sampledRecheck) == Snapshot::kInvalidProof);
	assert(rejected.imageBytes == 0 && rejected.resourceCount == 0);
	for (size_t i = 0; i < sizeof(ownerImage); ++i)
		assert(ownerImage[i] == 0xa5);
}

static void
TestTwoPassStagingCannotUseTheSingleTargetOwnerPlan()
{
	Analyzer::StagedDrawAnalysis staged = {};
	staged.twoPass = true;
	Snapshot::ShaderSpan vertex = {};
	Snapshot::ShaderSpan fragments[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	Validator::Metadata targets[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	Snapshot::StagedDrawPlan plan = {};
	assert(Snapshot::PlanStagedDraw(UINT64_C(0x8000), sizeof(uint32_t),
		staged, vertex, fragments, targets, plan) == Snapshot::kInvalidProof);
}

static void
TestTwoPassWorkloadCannotUseTheSingleRenderTargetPlan()
{
	Analyzer::StagedDrawAnalysis staged = {};
	staged.twoPass = true;
	Snapshot::ShaderSpan vertex = {};
	Snapshot::ShaderSpan fragments[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	Validator::Metadata targets[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	Snapshot::StagedDrawPlan plan = {};
	assert(Snapshot::PlanStagedDraw(UINT64_C(0x8000), sizeof(uint32_t),
		staged, vertex, fragments, targets, plan) == Snapshot::kInvalidProof);
}

struct CtsAttachmentBuildContext {
	const Analyzer::StagedDrawAnalysis* staged;
	const Snapshot::StagedDrawPlan* plan;
	const Validator::Metadata* targets;
	const uint32_t* frozenCommand;
	size_t commandBytes;
	uint64_t commandGpu;
	uint8_t vertexProgram[32];
	uint8_t fragmentPrograms[2][16];
	Analyzer::Workspace workspace;
	bool failTargetCopy;
	bool disagreeAfterCopy;
	bool revalidated;
};

static bool CheckTwoPassOwnerRange(void* context, uint64_t address, size_t bytes);

static bool
CopyCtsAttachmentRange(void* context, uint64_t address, size_t bytes,
	void* destination)
{
	CtsAttachmentBuildContext& source = *(CtsAttachmentBuildContext*)context;
	if (address == source.commandGpu && bytes == source.commandBytes) {
		memcpy(destination, source.frozenCommand, bytes);
		return true;
	}
	if (address == source.targets[0].Target().requestedAddress
		&& bytes == source.targets[0].Target().requestedBytes) {
		if (source.failTargetCopy)
			return false;
		memset(destination, 0, bytes);
		return true;
	}
	if (address == source.staged->scratchWrites.address
		&& bytes == sizeof(uint64_t)) {
		memset(destination, 0, bytes);
		return true;
	}
	if (source.staged->cpsPointer.valid
		&& address == source.staged->cpsAddress
		&& bytes == IntelN100Gen12CpsGroup::kGroupBytes) {
		const uint8_t entry[32] = {0x80, 0x10, 0x80};
		for (size_t offset = 0; offset < bytes; offset += sizeof(entry))
			memcpy((uint8_t*)destination + offset, entry, sizeof(entry));
		return true;
	}
	for (size_t i = 0; i < source.plan->spanCount; ++i) {
		const auto& span = source.plan->spans[i];
		if (span.sourceGpu != address || span.sourceBytes != bytes)
			continue;
		if (span.kind == Snapshot::kVertexShader) {
			memcpy(destination, source.vertexProgram, bytes);
			return true;
		}
		if (span.kind == Snapshot::kFragmentShader) {
			for (size_t op = 0; op < 2; ++op) {
				if (source.plan->operations[op].fragmentProgram == i) {
					memcpy(destination, source.fragmentPrograms[op], bytes);
					return true;
				}
			}
			return false;
		}
		if (span.kind == Snapshot::kVertexFetch) {
			memset(destination, 0, bytes);
			const auto& clear = source.staged->operations[0];
			for (size_t fetchIndex = 0; fetchIndex < clear.fetchRangeCount;
				++fetchIndex) {
				const auto& fetch = clear.fetchRanges[fetchIndex];
				const auto* buffer = (const Analyzer::VertexBufferSource*)NULL;
				for (size_t bufferIndex = 0; bufferIndex < clear.vertexBufferCount;
					++bufferIndex) {
					if (clear.vertexBuffers[bufferIndex].binding == fetch.binding) {
						buffer = &clear.vertexBuffers[bufferIndex];
						break;
					}
				}
				if (buffer == NULL || fetch.gpuAddress != address)
					continue;
				if (fetch.gpuAddress < buffer->gpuAddress
					|| fetch.gpuAddress - buffer->gpuAddress > buffer->byteSize
					|| fetch.byteSize > buffer->byteSize
						- (fetch.gpuAddress - buffer->gpuAddress)
					|| bytes < 9 * sizeof(uint32_t))
					continue;
				const auto& footprint = source.targets[0].RenderFootprint().y64k;
				const float width = (float)footprint.width;
				const float height = (float)footprint.height;
				uint32_t widthBits, heightBits;
				memcpy(&widthBits, &width, sizeof(widthBits));
				memcpy(&heightBits, &height, sizeof(heightBits));
				const uint32_t rectangle[] = {widthBits, heightBits, 0,
					0, heightBits, 0, 0, 0, 0};
				memcpy(destination, rectangle, sizeof(rectangle));
				return true;
			}
			return true;
		}
	}
	for (size_t op = 0; op < source.staged->count; ++op) {
		const auto& draw = source.staged->operations[op];
		for (size_t kind = 0; kind < Snapshot::DrawDynamicPolicy::kCount; ++kind) {
			const auto& ref = draw.dynamicState.references[kind];
			if (ref.location.valid && ref.address == address
				&& Snapshot::DrawDynamicPolicy::Describe(
					(Snapshot::DrawDynamicPolicy::Kind)kind).bytes == bytes) {
				memset(destination, 0, bytes);
				return true;
			}
		}
		for (const auto& push : draw.pushConstants) {
			if (!push.valid)
				continue;
			for (size_t slot = 0; slot < Analyzer::PushConstantPolicy::kSlotCount; ++slot) {
				const auto& range = push.packet.ranges[slot];
				if (range.address == address && range.bytes == bytes) {
					memset(destination, 0, bytes);
					return true;
				}
			}
		}
	}
	return false;
}

static bool
RevalidateCtsAttachmentImage(void* context, const Snapshot::OwnerImage& image,
	const uint32_t* command, size_t commandBytes)
{
	CtsAttachmentBuildContext& validation = *(CtsAttachmentBuildContext*)context;
	const auto& scratch = image.resources[validation.plan->scratch - 1];
	Analyzer::BatchView view = {image.gpuBase, command, commandBytes};
	Analyzer::StagedDrawAnalysis relocated = {};
	if (Analyzer::AnalyzeStagedDraw(view, CheckTwoPassOwnerRange,
		(void*)&image, validation.workspace, relocated, NULL,
		Analyzer::RenderStageState::kBtpAlignment32Byte, NULL, NULL,
		scratch.ownerGpu) != Analyzer::Success)
		return false;
	if (validation.disagreeAfterCopy)
		++relocated.operations[1].directDraw.vertexCount;
	validation.revalidated = Snapshot::ValidateStagedRelocations(image,
		*validation.plan, *validation.staged, relocated,
		*(const Validator::Metadata (*)[Analyzer::StagedDrawAnalysis::kMaxOperationCount])
			validation.targets);
	return validation.revalidated;
}

static void
TestCtsTriangleListPlansOnePrivateAttachment()
{
	uint32_t clientCommand[sizeof(kN100CtsTriangleListBatch) / sizeof(uint32_t)] = {};
	memcpy(clientCommand, kN100CtsTriangleListBatch, sizeof(clientCommand));
	Analyzer::BatchView view = {UINT64_C(0xeffeffff8000),
		clientCommand, sizeof(clientCommand)};
	Analyzer::Workspace workspace = {};
	Analyzer::StagedDrawAnalysis staged = {};
	Analyzer::Report report = {};
	assert(Analyzer::AnalyzeStagedDraw(view, AllowReconstructedRm006ClientRange,
		NULL, workspace, staged, &report,
		Analyzer::RenderStageState::kBtpAlignment32Byte, NULL, NULL,
		UINT64_C(0xeffeffffe100)) == Analyzer::Success);
	assert(staged.attachmentOnly && staged.count == 2);

	Analyzer::Analysis clear = {};
	Analyzer::Analysis draw = {};
	assert(staged.GetOperation(0, clear) && staged.GetOperation(1, draw));
	uint8_t vertexProgram[32] = {};
	EncodeCtsTriangleVertexShader(vertexProgram);
	IntelN100Gen12ShaderEffectPolicy::Analysis vertexEffects = {};
	assert(Effects::AnalyzeVertex(vertexProgram, sizeof(vertexProgram),
		vertexEffects) == Effects::Success);
	uint8_t fragmentPrograms[2][16] = {};
	IntelN100Gen12ShaderEffectPolicy::Analysis fragmentEffects[2] = {};
	for (size_t i = 0; i < 2; ++i) {
		EncodeFragmentShader(fragmentPrograms[i], 0);
		assert(Effects::Analyze(fragmentPrograms[i], sizeof(fragmentPrograms[i]),
			fragmentEffects[i]) == Effects::Success);
	}
	TwoPassTargetContext targetContexts[2] = {};
	Validator::Metadata targets[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	for (size_t i = 0; i < 2; ++i) {
		const auto& operation = i == 0 ? clear.drawState : draw.drawState;
		MakeTwoPassTargetContext(targetContexts[i],
			operation.stateBaseAddress.values.surfaceState.address,
			UINT64_C(0x300000), 20,
			operation.renderStages.pixel.bindingTablePointerOffset,
			UINT64_C(0x400));
		const auto& pixel = operation.renderStages.pixel;
		unsigned variant = 0;
		while (variant < 3 && !pixel.dispatchEnabled[variant])
			++variant;
		assert(variant < 3);
		Validator::ShaderEvidence evidence = {&fragmentEffects[i],
			operation.stateBaseAddress.values.instruction.address
				+ pixel.kernelStartPointer[variant], 16, true};
		assert(Validator::Resolve(i == 0 ? clear : draw, evidence,
			CopyTwoPassTargetState, ResolveTwoPassTarget,
			&targetContexts[i], targets[i]) == Validator::kSuccess);
	}

	// A single relocated descriptor is shared by both commands. The target
	// resolver accepts this SurfaceArray bit variation for other paths, but
	// this plan must reject it because the shared descriptor cannot preserve
	// both original command states.
	TwoPassTargetContext descriptorVariant = targetContexts[1];
	descriptorVariant.surfaceState[3] ^= 0x10;
	Validator::Metadata descriptorVariantTargets[
		Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	memcpy(descriptorVariantTargets, targets, sizeof(targets));
	const auto& descriptorOperation = draw.drawState;
	const auto& descriptorPixel = descriptorOperation.renderStages.pixel;
	unsigned descriptorVariantIndex = 0;
	while (descriptorVariantIndex < 3
		&& !descriptorPixel.dispatchEnabled[descriptorVariantIndex])
		++descriptorVariantIndex;
	assert(descriptorVariantIndex < 3);
	Validator::ShaderEvidence descriptorEvidence = {&fragmentEffects[1],
		descriptorOperation.stateBaseAddress.values.instruction.address
			+ descriptorPixel.kernelStartPointer[descriptorVariantIndex], 16, true};
	assert(Validator::Resolve(draw, descriptorEvidence,
		CopyTwoPassTargetState, ResolveTwoPassTarget, &descriptorVariant,
		descriptorVariantTargets[1]) == Validator::kSuccess);

	const auto& vertexState = draw.drawState.renderStages.vertex;
	const uint64_t vertexGpu = draw.drawState.stateBaseAddress.values.instruction.address
		+ vertexState.kernelStartPointer;
	Snapshot::ShaderSpan vertexShader = {&vertexEffects, vertexGpu,
		sizeof(vertexProgram), true};
	Snapshot::ShaderSpan fragments[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	for (size_t i = 0; i < 2; ++i) {
		const auto& operation = i == 0 ? clear.drawState : draw.drawState;
		const auto& pixel = operation.renderStages.pixel;
		unsigned variant = 0;
		while (variant < 3 && !pixel.dispatchEnabled[variant])
			++variant;
		fragments[i] = {&fragmentEffects[i],
			operation.stateBaseAddress.values.instruction.address
				+ pixel.kernelStartPointer[variant], sizeof(fragmentPrograms[i]), true};
	}
	Validator::Metadata wrongTarget[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	memcpy(wrongTarget, targets, sizeof(targets));
	TwoPassTargetContext wrongTargetContext = targetContexts[1];
	wrongTargetContext.targetHandle++;
	const auto& wrongOperation = draw.drawState;
	const auto& wrongPixel = wrongOperation.renderStages.pixel;
	unsigned wrongVariant = 0;
	while (wrongVariant < 3 && !wrongPixel.dispatchEnabled[wrongVariant])
		++wrongVariant;
	Validator::ShaderEvidence wrongEvidence = {&fragmentEffects[1],
		wrongOperation.stateBaseAddress.values.instruction.address
			+ wrongPixel.kernelStartPointer[wrongVariant], 16, true};
	assert(Validator::Resolve(draw, wrongEvidence, CopyTwoPassTargetState,
		ResolveTwoPassTarget, &wrongTargetContext, wrongTarget[1])
		== Validator::kSuccess);
	Snapshot::StagedDrawPlan rejectedPlan = {};
	assert(Snapshot::PlanStagedDraw(view.sourceGpuAddress, view.byteCount,
		staged, vertexShader, fragments, descriptorVariantTargets, rejectedPlan)
		== Snapshot::kInvalidProof);
	assert(Snapshot::PlanStagedDraw(view.sourceGpuAddress, view.byteCount,
		staged, vertexShader, fragments, wrongTarget, rejectedPlan)
		== Snapshot::kInvalidProof);

	Analyzer::Workspace truncatedWorkspace = {};
	Analyzer::StagedDrawAnalysis truncated = {};
	Analyzer::BatchView truncatedView = {view.sourceGpuAddress, clientCommand,
		view.byteCount - sizeof(uint32_t)};
	assert(Analyzer::AnalyzeStagedDraw(truncatedView,
		AllowReconstructedRm006ClientRange, NULL, truncatedWorkspace, truncated,
		NULL, Analyzer::RenderStageState::kBtpAlignment32Byte, NULL, NULL,
		UINT64_C(0xeffeffffe100)) != Analyzer::Success);

	const auto rejectBindings = [&](const Analyzer::RenderStageState::State& stages) {
		auto invalid = staged;
		invalid.operations[1].renderStages = stages;
		assert(Snapshot::PlanStagedDraw(view.sourceGpuAddress, view.byteCount,
			invalid, vertexShader, fragments, targets, rejectedPlan) == Snapshot::kInvalidProof);
	};
	auto stages = draw.drawState.renderStages;
	stages.pixel.bindingTableEntryCount = 9;
	rejectBindings(stages);
	stages = draw.drawState.renderStages;
	stages.pixel.samplerPrefetchCount = 1;
	rejectBindings(stages);
	stages = draw.drawState.renderStages;
	stages.vertex.bindingTableEntryCount = 1;
	rejectBindings(stages);
	stages = draw.drawState.renderStages;
	stages.vertex.bindingTablePointerOffset = 32;
	rejectBindings(stages);
	stages = draw.drawState.renderStages;
	stages.vertex.samplerPrefetchCount = 1;
	rejectBindings(stages);

	Snapshot::StagedDrawPlan plan = {};
	const auto planResult = Snapshot::PlanStagedDraw(view.sourceGpuAddress,
		view.byteCount, staged, vertexShader, fragments, targets, plan);
	assert(planResult == Snapshot::kSuccess);
	assert(plan.attachment != 0 && plan.readback == 0 && plan.twoPass == false);
	assert(plan.operations[0].targetSpan == plan.attachment
		&& plan.operations[1].targetSpan == plan.attachment);
	assert(plan.spans[plan.attachment].kind == Snapshot::kRenderTarget
		&& plan.spans[plan.attachment].gpuWrites);

	CtsAttachmentBuildContext source = {};
	source.staged = &staged;
	source.plan = &plan;
	source.targets = targets;
	source.frozenCommand = clientCommand;
	source.commandBytes = sizeof(kN100CtsTriangleListBatch);
	source.commandGpu = view.sourceGpuAddress;
	memcpy(source.vertexProgram, vertexProgram, sizeof(vertexProgram));
	memcpy(source.fragmentPrograms, fragmentPrograms, sizeof(fragmentPrograms));
	void* ownerAddress = NULL;
	assert(posix_memalign(&ownerAddress, 4096, plan.imageMappingBytes) == 0);
	memset(ownerAddress, 0xa5, plan.imageMappingBytes);
	Snapshot::StagedDrawPlan shortRecheck = {};
	Snapshot::OwnerImage shortImage = {};
	const Snapshot::SampledResourceView empty = {};
	assert(Snapshot::BuildStagedDraw(clientCommand, staged, vertexShader,
		fragments, targets, empty, plan, shortRecheck, 87,
		UINT64_C(0x7f000000), ownerAddress, plan.imageMappingBytes - 4096,
		CopyCtsAttachmentRange, RevalidateCtsAttachmentImage, &source, shortImage)
		== Snapshot::kInvalidArgument);
	assert(shortImage.cpuBase == NULL && shortImage.resourceCount == 0);
	for (size_t i = 0; i < plan.imageMappingBytes; ++i)
		assert(((const uint8_t*)ownerAddress)[i] == 0xa5);
	Snapshot::StagedDrawPlan recheck = {};
	Snapshot::OwnerImage image = {};
	const auto built = Snapshot::BuildStagedDraw(clientCommand,
		staged, vertexShader, fragments, targets, empty, plan, recheck,
		88, UINT64_C(0x80000000), ownerAddress, plan.imageMappingBytes,
		CopyCtsAttachmentRange, RevalidateCtsAttachmentImage, &source, image);
	assert(built == Snapshot::kSuccess && source.revalidated);
	assert(image.lifetimeToken == 88 && image.resourceCount + 1 == plan.spanCount);
	assert(image.resources[plan.attachment - 1].kind == Snapshot::kRenderTarget
		&& image.resources[plan.attachment - 1].gpuWrites);
	for (size_t i = 0; i < image.resources[plan.attachment - 1].byteSize; ++i)
		assert(((const uint8_t*)image.resources[plan.attachment - 1].ownerCpu)[i] == 0);
	const uint8_t frozenCommandByte = ((const uint8_t*)image.cpuBase)[4];
	const uint8_t frozenVertexByte = ((const uint8_t*)image.resources[
		plan.operations[1].vertexProgram - 1].ownerCpu)[0];
	const uint8_t frozenFragmentByte = ((const uint8_t*)image.resources[
		plan.operations[1].fragmentProgram - 1].ownerCpu)[0];
	clientCommand[1] ^= 0x20;
	source.vertexProgram[0] ^= 0x40;
	source.fragmentPrograms[1][0] ^= 0x80;
	assert(((const uint8_t*)image.cpuBase)[4] == frozenCommandByte);
	assert(((const uint8_t*)image.resources[
		plan.operations[1].vertexProgram - 1].ownerCpu)[0] == frozenVertexByte);
	assert(((const uint8_t*)image.resources[
		plan.operations[1].fragmentProgram - 1].ownerCpu)[0] == frozenFragmentByte);
	clientCommand[1] ^= 0x20;
	source.vertexProgram[0] ^= 0x40;
	source.fragmentPrograms[1][0] ^= 0x80;

	auto* ownerCommand = static_cast<uint32_t*>(image.cpuBase);
	const auto& drawPsKernel = staged.operations[1].sourceLocations.pixelKernelPointer[0];
	assert(drawPsKernel.valid && drawPsKernel.segmentIndex == 0);
	const size_t drawPsFlags = drawPsKernel.dwordOffset + 2;
	assert(drawPsFlags >= 3 && ownerCommand[drawPsFlags - 3] == 0x7820000a);
	const uint32_t savedPsFlags = ownerCommand[drawPsFlags];
	ownerCommand[drawPsFlags] = (savedPsFlags & ~(UINT32_C(0xff) << 18))
		| (UINT32_C(9) << 18);
	assert(!RevalidateCtsAttachmentImage(&source, image, ownerCommand, image.commandBytes));
	ownerCommand[drawPsFlags] = savedPsFlags;

	uint8_t* surfaceHeap = (uint8_t*)image.resources[plan.surfaceHeap - 1].ownerCpu;
	uint8_t* attachmentDescriptor = surfaceHeap + plan.attachmentDescriptorOffset;
	const uint32_t savedAddressLow = ReadDword(attachmentDescriptor + 32);
	const uint32_t savedAddressHigh = ReadDword(attachmentDescriptor + 36);
	WriteDword(attachmentDescriptor, 8, savedAddressLow ^ 64);
	assert(!RevalidateCtsAttachmentImage(&source, image,
		(const uint32_t*)image.cpuBase, image.commandBytes));
	WriteDword(attachmentDescriptor, 8, savedAddressLow);
	WriteDword(attachmentDescriptor, 9, savedAddressHigh);
	source.revalidated = false;
	assert(RevalidateCtsAttachmentImage(&source, image,
		(const uint32_t*)image.cpuBase, image.commandBytes));

	Analyzer::StagedDrawAnalysis relocated = {};
	const Analyzer::BatchView copied = {image.gpuBase, ownerCommand, image.commandBytes};
	assert(Analyzer::AnalyzeStagedDraw(copied, CheckTwoPassOwnerRange, &image,
		workspace, relocated, NULL, Analyzer::RenderStageState::kBtpAlignment32Byte,
		NULL, NULL, image.resources[plan.scratch - 1].ownerGpu) == Analyzer::Success);
	auto validate = [&](const Snapshot::OwnerImage& candidate,
		const Snapshot::StagedDrawPlan& layout, const Analyzer::StagedDrawAnalysis& before,
		const Analyzer::StagedDrawAnalysis& after) {
		return Snapshot::ValidateStagedRelocations(candidate, layout, before, after, targets);
	};
	assert(validate(image, plan, staged, relocated));
	auto malformedPlan = plan;
	const uint8_t outside = (uint8_t)(image.resourceCount + 1);
	assert(staged.operations[1].fetchRangeCount != 0);
	const uint8_t invalidSpans[] = {0, outside, UINT8_MAX};
	for (uint8_t invalid : invalidSpans) {
		malformedPlan.operations[1].vertexProgram = invalid;
		assert(!validate(image, malformedPlan, staged, relocated));
		malformedPlan = plan;
		malformedPlan.operations[1].vertexFetch[0] = invalid;
		assert(!validate(image, malformedPlan, staged, relocated));
		malformedPlan = plan;
	}
	malformedPlan.operations[0].vertexProgram = plan.operations[1].vertexProgram;
	assert(!validate(image, malformedPlan, staged, relocated));
	malformedPlan = plan;
	malformedPlan.spanCount = Snapshot::kMaxResources + 1;
	assert(!validate(image, malformedPlan, staged, relocated));
	auto malformedImage = image;
	malformedImage.resourceCount = malformedPlan.spanCount - 1;
	assert(!validate(malformedImage, malformedPlan, staged, relocated));
	malformedImage.resourceCount = SIZE_MAX;
	assert(!validate(malformedImage, plan, staged, relocated));

	assert(plan.scratch == plan.spanCount - 1);
	malformedPlan = plan;
	malformedImage = image;
	--malformedPlan.spans[plan.scratch].mappingBytes;
	--malformedImage.resources[plan.scratch - 1].mappingBytes;
	--malformedPlan.imageMappingBytes;
	--malformedImage.imageMappingBytes;
	assert(!validate(malformedImage, malformedPlan, staged, relocated));
	malformedPlan = plan;
	malformedImage = image;
	malformedPlan.imageMappingBytes += 4096;
	malformedImage.imageMappingBytes += 4096;
	assert(!validate(malformedImage, malformedPlan, staged, relocated));
	malformedPlan = plan;
	malformedImage = image;
	++malformedPlan.imageBytes;
	++malformedImage.imageBytes;
	assert(!validate(malformedImage, malformedPlan, staged, relocated));
	malformedImage = image;
	malformedImage.lifetimeToken = 0;
	assert(!validate(malformedImage, plan, staged, relocated));

	assert(plan.attachment > 1 && plan.spans[plan.attachment - 1].kind == Snapshot::kOwnerPadding);
	auto* padding = (uint8_t*)image.resources[plan.attachment - 2].ownerCpu;
	assert(*padding == 0);
	*padding = 1;
	assert(!validate(image, plan, staged, relocated));
	*padding = 0;
	const uint8_t heaps[] = {plan.surfaceHeap, plan.dynamicHeap};
	for (uint8_t span : heaps) {
		malformedImage = image;
		const auto& originalRange = image.resources[span - 1];
		void* duplicate = malloc(originalRange.mappingBytes);
		assert(duplicate != NULL);
		memcpy(duplicate, originalRange.ownerCpu, originalRange.mappingBytes);
		malformedImage.resources[span - 1].ownerCpu = duplicate;
		assert(!validate(malformedImage, plan, staged, relocated));
		free(duplicate);
	}
	auto malformedBefore = staged;
	auto malformedAfter = relocated;
	malformedBefore.scratchWrites.count = malformedAfter.scratchWrites.count
		= Analyzer::kMaxScratchWrites + 1;
	assert(!validate(image, plan, malformedBefore, malformedAfter));
	malformedBefore.scratchWrites.count = malformedAfter.scratchWrites.count = 0;
	assert(!validate(image, plan, malformedBefore, malformedAfter));
	malformedBefore = staged;
	malformedAfter = relocated;
	malformedBefore.operations[1].fetchRangeCount = malformedAfter.operations[1].fetchRangeCount
		= Analyzer::Geometry::kMaxVertexBindings + 1;
	assert(!validate(image, plan, malformedBefore, malformedAfter));
	malformedBefore = staged;
	malformedBefore.operations[1].vertexBufferCount = Analyzer::Geometry::kMaxVertexBindings + 1;
	assert(!validate(image, plan, malformedBefore, relocated));

	memset(ownerAddress, 0xa5, plan.imageMappingBytes);
	Snapshot::StagedDrawPlan failedRecheck = {};
	Snapshot::OwnerImage failedImage = {};
	// The supplied proof differs from the copied VS only in RAW effects.
	auto rawEffects = vertexEffects;
	Snapshot::ShaderSpan rawShader = vertexShader;
	rawShader.effects = &rawEffects;
	for (unsigned trial = 0; trial < 2; ++trial) {
		rawEffects.vertexRawReadSendCount = trial == 0 ? 3 : 0;
		rawEffects.vertexRawReadBtiMask = trial == 1 ? UINT16_C(1) << 3 : 0;
		source.revalidated = false;
		assert(Snapshot::BuildStagedDraw(clientCommand, staged, rawShader, fragments,
			targets, empty, plan, failedRecheck, 89, UINT64_C(0x81000000),
			ownerAddress, plan.imageMappingBytes, CopyCtsAttachmentRange,
			RevalidateCtsAttachmentImage, &source, failedImage) == Snapshot::kInvalidProof);
		assert(!source.revalidated && failedImage.cpuBase == NULL && failedImage.resourceCount == 0);
	}
	source.failTargetCopy = true;
	assert(Snapshot::BuildStagedDraw(clientCommand, staged,
		vertexShader, fragments, targets, empty, plan, failedRecheck,
		89, UINT64_C(0x81000000), ownerAddress, plan.imageMappingBytes,
		CopyCtsAttachmentRange, RevalidateCtsAttachmentImage, &source, failedImage)
		== Snapshot::kCopyFailed);
	assert(failedImage.cpuBase == NULL && failedImage.resourceCount == 0);
	for (size_t i = 0; i < plan.imageMappingBytes; ++i)
		assert(((const uint8_t*)ownerAddress)[i] == 0);

	memset(ownerAddress, 0xa5, plan.imageMappingBytes);
	Snapshot::StagedDrawPlan disagreementRecheck = {};
	Snapshot::OwnerImage disagreementImage = {};
	source.failTargetCopy = false;
	source.disagreeAfterCopy = true;
	source.revalidated = false;
	assert(Snapshot::BuildStagedDraw(clientCommand, staged,
		vertexShader, fragments, targets, empty, plan, disagreementRecheck,
		90, UINT64_C(0x82000000), ownerAddress, plan.imageMappingBytes,
		CopyCtsAttachmentRange, RevalidateCtsAttachmentImage, &source,
		disagreementImage) == Snapshot::kRevalidationFailed);
	assert(!source.revalidated && disagreementImage.cpuBase == NULL
		&& disagreementImage.resourceCount == 0);
	for (size_t i = 0; i < plan.imageMappingBytes; ++i)
		assert(((const uint8_t*)ownerAddress)[i] == 0);
	free(ownerAddress);
}

static void
TestTwoPassSynchronizationSitesFollowOperationOrder()
{
	Analyzer::StagedDrawAnalysis staged = {};
	staged.twoPass = true;
	staged.count = 4;
	const size_t operationOffsets[4] = {100, 200, 300, 400};
	for (size_t i = 0; i < 4; ++i) {
		staged.operations[i].captured = true;
		staged.operations[i].sourceLocations.primitivePacket = {true, 0,
			operationOffsets[i]};
	}
	staged.clearFlush = {true, 0, 150};
	staged.renderFlush = {true, 0, 250};
	staged.samplerInvalidate = {true, 0, 260};
	staged.secondClearFlush = {true, 0, 350};
	staged.secondRenderFlush = {true, 0, 450};
	staged.terminalDisable = {true, 0, 460};
	assert(Snapshot::ValidateTwoPassSynchronizationOrder(staged, 2048));

	// A second geometry command in the same render pass must precede the
	// render flush. This packet has no independent clear or readback.
	auto overlay = staged;
	overlay.additionalSceneDraws = 1;
	overlay.count = 5;
	overlay.operations[4] = staged.operations[3];
	overlay.operations[3] = staged.operations[2];
	overlay.operations[2] = staged.operations[1];
	overlay.operations[2].sourceLocations.primitivePacket.dwordOffset = 220;
	assert(overlay.TriangleIndex() == 1 && overlay.LastSceneDrawIndex() == 2);
	assert(overlay.SecondClearIndex() == 3 && overlay.SecondTriangleIndex() == 4);
	assert(overlay.ReadbackIndex() == 5 && overlay.ExpectedCount() == 5);
	assert(Snapshot::ValidateTwoPassSynchronizationOrder(overlay, 2048));
	overlay.operations[2].sourceLocations.primitivePacket.dwordOffset = 251;
	assert(!Snapshot::ValidateTwoPassSynchronizationOrder(overlay, 2048));
	overlay.additionalSceneDraws = 255;
	assert(!Snapshot::ValidateTwoPassSynchronizationOrder(overlay, 2048));

	Analyzer::StagedDrawAnalysis beforeSceneDraw = staged;
	beforeSceneDraw.clearFlush.dwordOffset = 210;
	assert(!Snapshot::ValidateTwoPassSynchronizationOrder(beforeSceneDraw, 2048));
	Analyzer::StagedDrawAnalysis invalidateBeforeFlush = staged;
	invalidateBeforeFlush.samplerInvalidate.dwordOffset = 249;
	assert(!Snapshot::ValidateTwoPassSynchronizationOrder(invalidateBeforeFlush, 2048));
	Analyzer::StagedDrawAnalysis presentFlushAfterDraw = staged;
	presentFlushAfterDraw.secondClearFlush.dwordOffset = 410;
	assert(!Snapshot::ValidateTwoPassSynchronizationOrder(presentFlushAfterDraw, 2048));

	staged.twoPassReadback = true;
	staged.count = 5;
	staged.operations[4].captured = true;
	staged.operations[4].sourceLocations.primitivePacket = {true, 0, 480};
	staged.readbackInvalidate = {true, 0, 460};
	staged.readbackFlush = {true, 0, 487};
	staged.terminalDisable = {true, 0, 505};
	assert(Snapshot::ValidateTwoPassSynchronizationOrder(staged, 2048));
	auto earlyCopy = staged;
	earlyCopy.operations[4].sourceLocations.primitivePacket.dwordOffset = 455;
	assert(!Snapshot::ValidateTwoPassSynchronizationOrder(earlyCopy, 2048));
	auto missingFlush = staged;
	missingFlush.readbackFlush.valid = false;
	assert(!Snapshot::ValidateTwoPassSynchronizationOrder(missingFlush, 2048));
	auto crossSegment = staged;
	crossSegment.readbackInvalidate.segmentIndex = 1;
	assert(!Snapshot::ValidateTwoPassSynchronizationOrder(crossSegment, 2048));

}

static void
TestTwoPassSurfaceDescriptorsFollowOperationTables()
{
	Snapshot::StagedDrawPlan plan = {};
	plan.twoPass = true;
	plan.sampled.pairCount = 1;
	plan.sampled.payloadCount = 1;
	plan.sampled.payloads[0].surfaceBlockOffset = 64;
	plan.sampled.targetSurfaceBlockOffset = 128;
	size_t surfaceBytes = 0;
	Analyzer::StagedDrawAnalysis staged = {};
	staged.twoPass = true;
	staged.count = staged.ExpectedCount();
	assert(Snapshot::LayoutTwoPassSurfaceDescriptors(plan, staged, 192, surfaceBytes));
	assert(plan.attachmentDescriptorOffset == 192);
	assert(plan.sceneDrawDescriptorOffset == 256);
	assert(plan.presentClearDescriptorOffset == 320);
	assert(plan.readbackDescriptorOffset == 384);
	assert(plan.sampledTextureDescriptorOffset == 448);
	assert(plan.sampled.payloads[0].surfaceBlockOffset == 448);
	assert(plan.sampled.targetSurfaceBlockOffset == 384);
	assert(plan.sampled.surfaceBlockBytes == 512 && surfaceBytes == 512);
	const uint32_t expectedTargets[] = {192, 256, 320, 384};
	for (size_t i = 0; i < 4; ++i) {
		assert(plan.operations[i].targetDescriptorOffset == expectedTargets[i]);
		assert(plan.operations[i].sampledDescriptorOffset == (i == 3 ? 448u : 0u));
	}
	staged.twoPassReadback = true;
	staged.count = staged.ExpectedCount();
	assert(Snapshot::LayoutTwoPassSurfaceDescriptors(plan, staged, 320, surfaceBytes));
	assert(plan.attachmentDescriptorOffset == 320 && plan.sceneDrawDescriptorOffset == 384);
	assert(plan.presentClearDescriptorOffset == 448 && plan.readbackDescriptorOffset == 512);
	assert(plan.sampledTextureDescriptorOffset == 576);
	assert(plan.operations[4].targetDescriptorOffset == 640);
	assert(plan.operations[4].sampledDescriptorOffset == 704);
	assert(surfaceBytes == 768);
	assert(!Snapshot::LayoutTwoPassSurfaceDescriptors(plan, staged, 3840, surfaceBytes));

	staged.sceneDepthClear = true;
	staged.additionalSceneDraws = 2;
	staged.count = staged.ExpectedCount();
	const size_t first = staged.TriangleIndex();
	staged.operations[first].sourceLocations.pixelBindingTablePointer = {true, 0, 400};
	staged.operations[first + 1].sourceLocations.pixelBindingTablePointer = {true, 0, 400};
	staged.operations[first + 2].sourceLocations.pixelBindingTablePointer = {true, 0, 501};
	assert(!Snapshot::LayoutTwoPassSurfaceDescriptors(plan, staged, 256, surfaceBytes));
	assert(Snapshot::LayoutTwoPassSurfaceDescriptors(plan, staged, 320, surfaceBytes));
	assert(plan.operations[0].targetDescriptorOffset == 0);
	assert(plan.operations[first].targetDescriptorOffset == plan.sceneDrawDescriptorOffset);
	assert(plan.operations[first + 1].targetDescriptorOffset == plan.sceneDrawDescriptorOffset);
	assert(plan.operations[first + 2].targetDescriptorOffset == surfaceBytes - 64);
	assert(plan.operations[staged.SecondTriangleIndex()].sampledDescriptorOffset
		== plan.sampledTextureDescriptorOffset);
	assert(plan.operations[staged.ReadbackIndex()].sampledDescriptorOffset
		== plan.sampledPresentDescriptorOffset);

	plan.sceneInputSampled.enabled = true;
	for (unsigned readback = 0; readback < 2; ++readback) {
		staged.twoPassReadback = readback != 0;
		staged.count = staged.ExpectedCount();
		assert(Snapshot::LayoutTwoPassSurfaceDescriptors(plan, staged, 320, surfaceBytes));
		assert(plan.sceneInputSampled.surfaceBlockBytes == surfaceBytes);
		const uint32_t lastSample = readback ? plan.sampledPresentDescriptorOffset
			: plan.sceneInputTextureDescriptorOffset;
		assert(plan.operations[first + 2].targetDescriptorOffset > lastSample);
	}

}

static void
TestInheritedPacketRelocations()
{
	const uint32_t frozen[] = {32, 0xffff0000, 1, 0};
	uint32_t copied[4];
	memcpy(copied, frozen, sizeof(frozen));
	Snapshot::StagedCommandPatches patches(frozen, copied, sizeof(copied));
	static uint32_t longSource[Analyzer::kMaxDwords] = {};
	static uint32_t longCopy[Analyzer::kMaxDwords] = {};
	Snapshot::StagedCommandPatches large(longSource, longCopy, sizeof(longCopy));
	const Analyzer::SourceLocation last = {true, 0, Analyzer::kMaxDwords - 1};
	assert(large.Word(last, 0, 1));
	assert(large.Word(last, 0, 1));
	assert(!large.Word(last, 0, 2));
	assert(!large.Address(last, 0, 8));
	const Analyzer::SourceLocation table = {true, 0, 0};
	const Analyzer::SourceLocation address = {true, 0, 1};
	assert(patches.Table(table, 32, 96));
	assert(patches.Table(table, 32, 96));
	assert(!patches.Table(table, 96, 96));
	assert(!patches.Table(table, 32, 128));
	assert(patches.Address(address, UINT64_C(0x1ffff0000), UINT64_C(0x200001000)));
	assert(!patches.Address(address, UINT64_C(0x1ffff0000), UINT64_C(0x300002000)));
	assert(copied[1] == 0x1000 && copied[2] == 2);
	assert(patches.Address(address, UINT64_C(0x1ffff0000), UINT64_C(0x200001000)));
	copied[2] = 9;
	assert(!patches.Address(address, UINT64_C(0x1ffff0000), UINT64_C(0x200001000)));
}

static void
TestPatchesOnlyAlignedSamplerPointerAndDynamicHeapSizeFields()
{
	uint32_t words[] = {UINT32_C(0x782f0000), UINT32_C(0x00000280),
		UINT32_C(0x00004001)};
	const Analyzer::SourceLocation samplerPointer = {true, 0, 1};
	const Analyzer::SourceLocation dynamicSize = {true, 0, 2};
	assert(Snapshot::PatchSamplerStatePointer(words, sizeof(words),
		samplerPointer, 0x280, 0x40));
	assert(words[1] == 0x40);
	assert(Snapshot::PatchStateHeapSize(words, sizeof(words), dynamicSize,
		4, 1));
	assert(words[2] == UINT32_C(0x00001001));

	words[1] = 0x41;
	assert(!Snapshot::PatchSamplerStatePointer(words, sizeof(words),
		samplerPointer, 0x40, 0x80));
	assert(words[1] == 0x41);
	words[2] = UINT32_C(0x00001000); // Missing SBA size modify-enable.
	assert(!Snapshot::PatchStateHeapSize(words, sizeof(words), dynamicSize,
		1, 2));
	assert(words[2] == UINT32_C(0x00001000));
}

static Resolver::OwnerRange
MakeSampleOwner(uint64_t handle, uint64_t address, size_t bytes,
	uint64_t base, size_t allocationBytes)
{
	Resolver::OwnerRange owner = {};
	owner.handle = handle;
	owner.clientOwned = true;
	owner.allocationBase = base;
	owner.allocationBytes = allocationBytes;
	owner.requestedAddress = address;
	owner.requestedBytes = bytes;
	owner.offset = address - base;
	return owner;
}

static void
SetSampleRecord(Resolver::RangeRecord& record, Resolver::RangeKind kind,
	uint16_t index, uint64_t address, size_t bytes, size_t stagingOffset,
	const Resolver::OwnerRange& owner)
{
	record = {kind, index, address, bytes, stagingOffset, owner};
}

static bool
RevalidateSampledOwnerImage(void*, const Snapshot::OwnerImage& image,
	const uint32_t* words, size_t commandBytes)
{
	if (commandBytes != 28 * sizeof(uint32_t) || image.resourceCount != 8
		|| words[6] != UINT32_C(0x00001001) || words[9] != 0
		|| words[10] != 64 || words[11] != 0)
		return false;
	const Snapshot::ResourceRange* surface = NULL;
	const Snapshot::ResourceRange* dynamic = NULL;
	const Snapshot::ResourceRange* target = NULL;
	const Snapshot::ResourceRange* payloads[2] = {NULL, NULL};
	size_t payloadCount = 0;
	for (size_t i = 0; i < image.resourceCount; ++i) {
		const Snapshot::ResourceRange& range = image.resources[i];
		if (range.kind == Snapshot::kSurfaceState)
			surface = &range;
		else if (range.kind == Snapshot::kDynamicState)
			dynamic = &range;
		else if (range.kind == Snapshot::kSampledImage) {
			if (payloadCount < 2)
				payloads[payloadCount] = &range;
			++payloadCount;
		} else if (range.kind == Snapshot::kRenderTarget)
			target = &range;
	}
	if (surface == NULL || dynamic == NULL || target == NULL
		|| payloadCount != 2 || payloads[0] == NULL || payloads[1] == NULL
		|| surface->gpuWrites || dynamic->gpuWrites || target->gpuWrites != true
		|| payloads[0]->gpuWrites || payloads[1]->gpuWrites
		|| (words[2] & ~UINT32_C(0xfff)) != (uint32_t)surface->ownerGpu
		|| words[3] != (uint32_t)(surface->ownerGpu >> 32)
		|| (words[4] & ~UINT32_C(0xfff)) != (uint32_t)dynamic->ownerGpu
		|| words[5] != (uint32_t)(dynamic->ownerGpu >> 32))
		return false;
	const uint8_t* heap = (const uint8_t*)surface->ownerCpu;
	const uint32_t offsetA = ReadDword(heap + 2 * 4);
	const uint32_t offsetB = ReadDword(heap + 9 * 4);
	if ((offsetA & 63) != 0 || (offsetB & 63) != 0)
		return false;
	const uint8_t* descriptorA = heap + offsetA;
	const uint8_t* descriptorB = heap + offsetB;
	const uint64_t baseA = ((uint64_t)ReadDword(descriptorA + 36) << 32)
		| ReadDword(descriptorA + 32);
	const uint64_t baseB = ((uint64_t)ReadDword(descriptorB + 36) << 32)
		| ReadDword(descriptorB + 32);
	if (baseA != payloads[0]->ownerGpu || baseB != payloads[1]->ownerGpu)
		return false;
	const uint8_t* dynamicBytes = (const uint8_t*)dynamic->ownerCpu;
	return ReadDword(dynamicBytes + 3 * 16 + 8) == 256 + 3 * 64
		&& ReadDword(dynamicBytes + 5 * 16 + 8) == 256 + 5 * 64;
}

static const Snapshot::ResourceRange*
FindTestResource(const Snapshot::OwnerImage& image, Snapshot::ResourceKind kind)
{
	for (size_t i = 0; i < image.resourceCount; ++i) {
		if (image.resources[i].kind == kind)
			return &image.resources[i];
	}
	return NULL;
}

static bool
RevalidateFragmentSampledOwnerImage(void*, const Snapshot::OwnerImage& image,
	const uint32_t* words, size_t commandBytes)
{
	if (commandBytes != 28 * sizeof(uint32_t) || image.resourceCount != 7
		|| words[9] != 0 || words[10] != 0 || words[24] != 0)
		return false;
	const Snapshot::ResourceRange* vertex = NULL;
	const Snapshot::ResourceRange* fragment = NULL;
	const Snapshot::ResourceRange* surface = NULL;
	const Snapshot::ResourceRange* dynamic = NULL;
	const Snapshot::ResourceRange* sampledImage = NULL;
	const Snapshot::ResourceRange* target = NULL;
	for (size_t i = 0; i < image.resourceCount; ++i) {
		const Snapshot::ResourceRange& range = image.resources[i];
		if (range.kind == Snapshot::kVertexShader)
			vertex = &range;
		else if (range.kind == Snapshot::kFragmentShader)
			fragment = &range;
		else if (range.kind == Snapshot::kSurfaceState)
			surface = &range;
		else if (range.kind == Snapshot::kDynamicState)
			dynamic = &range;
		else if (range.kind == Snapshot::kSampledImage)
			sampledImage = &range;
		else if (range.kind == Snapshot::kRenderTarget)
			target = &range;
		if (range.kind != Snapshot::kRenderTarget && range.gpuWrites)
			return false;
	}
	if (vertex == NULL || fragment == NULL || surface == NULL || dynamic == NULL
		|| sampledImage == NULL || target == NULL || !target->gpuWrites
		|| sampledImage->ownerGpu == target->ownerGpu)
		return false;
	const uint64_t surfaceGpu = ((uint64_t)words[3] << 32)
		| (words[2] & ~UINT32_C(0xfff));
	const uint64_t dynamicGpu = ((uint64_t)words[5] << 32)
		| (words[4] & ~UINT32_C(0xfff));
	if (surfaceGpu != surface->ownerGpu || dynamicGpu != dynamic->ownerGpu
		|| words[6] != UINT32_C(0x1001)
		|| words[8] != (uint32_t)(fragment->ownerGpu - image.gpuBase))
		return false;
	const uint8_t* heap = (const uint8_t*)surface->ownerCpu;
	const uint32_t sampledOffset = ReadDword(heap + 2 * sizeof(uint32_t));
	const uint32_t targetOffset = ReadDword(heap + 3 * sizeof(uint32_t));
	if (sampledOffset == targetOffset || sampledOffset == 0
		|| targetOffset == 0 || (sampledOffset & 63) != 0
		|| (targetOffset & 63) != 0
		|| sampledOffset > surface->byteSize
		|| Surface::kRenderSurfaceStateBytes
			> surface->byteSize - sampledOffset
		|| targetOffset > surface->byteSize
		|| Surface::kRenderSurfaceStateBytes
			> surface->byteSize - targetOffset)
		return false;
	const uint8_t* sampledDescriptor = heap + sampledOffset;
	const uint8_t* targetDescriptor = heap + targetOffset;
	const uint64_t sampledBase = ((uint64_t)ReadDword(sampledDescriptor + 36)
		<< 32) | ReadDword(sampledDescriptor + 32);
	const uint64_t targetBase = ((uint64_t)ReadDword(targetDescriptor + 36)
		<< 32) | ReadDword(targetDescriptor + 32);
	const uint8_t* dynamicBytes = (const uint8_t*)dynamic->ownerCpu;
	return sampledBase == sampledImage->ownerGpu
		&& targetBase == target->ownerGpu
		&& ReadDword(dynamicBytes + 3 * 16 + 8) == 256 + 3 * 64;
}

static void
TestBuildsSampledVertexStateIntoBoundedOwnerImage()
{
	Analyzer::Analysis analysis = {};
	SourceMemory memory = {};
	EncodeVertexShader(memory.vertexShader);
	EncodeSampledVertexShader(memory.sampledVertexShader,
		memory.vertexShader + 16);
	EncodeFragmentShader(memory.fragmentShader);
	WriteDword(memory.tableEntry, 0x240);
	EncodeSurface(memory.surfaceState, UINT64_C(0x300000));
	for (size_t i = 0; i < sizeof(memory.sampledDataA); ++i) {
		memory.sampledDataA[i] = (uint8_t)(i ^ 0x61);
		memory.sampledDataB[i] = (uint8_t)(i ^ 0x92);
	}

	analysis.drawCount = 1;
	analysis.fetchRangeCount = 1;
	analysis.drawState.captured = true;
	analysis.drawState.singleDirectDraw = true;
	analysis.drawState.stateBaseAddress.knownBaseMask =
		Analyzer::StateBaseAddressState::kInstructionBase
		| Analyzer::StateBaseAddressState::kSurfaceStateBase
		| Analyzer::StateBaseAddressState::kDynamicStateBase;
	analysis.drawState.stateBaseAddress.knownSizeMask =
		Analyzer::StateBaseAddressState::kDynamicStateSize;
	analysis.drawState.stateBaseAddress.values.instruction.address =
		UINT64_C(0x100000);
	analysis.drawState.stateBaseAddress.values.surfaceState.address =
		UINT64_C(0x200000);
	analysis.drawState.stateBaseAddress.values.dynamicState.address =
		UINT64_C(0x600000);
	analysis.drawState.stateBaseAddress.values.dynamicState.modifyEnable = true;
	analysis.drawState.stateBaseAddress.values.dynamicStateSizeUnits = 1;
	analysis.drawState.stateBaseAddress.values.dynamicStateSizeModifyEnable = true;
	Analyzer::RenderStageState::State& stages = analysis.drawState.renderStages;
	stages.vertex.stateKnown = true;
	stages.vertex.enabled = true;
	stages.vertex.kernelStartPointer = 0x300;
	stages.vertex.bindingTableEntryCount = 16;
	stages.vertex.bindingTablePointerKnown = true;
	stages.vertex.bindingTablePointerOffset = 0x40;
	stages.vertex.samplerPointerKnown = true;
	stages.vertex.samplerStatePointerOffset = 0x200;
	stages.pixel.stateKnown = true;
	stages.pixel.active = true;
	stages.pixel.dispatchEnabled[0] = true;
	stages.pixel.kernelStartPointer[0] = 0x200;
	stages.pixel.bindingTablePointerKnown = true;
	stages.pixel.bindingTablePointerOffset = 0x100;
	stages.pixel.bindingTableEntryCount = 8;
	analysis.drawState.sourceLocations.sbaInstruction = {true, 0, 0};
	analysis.drawState.sourceLocations.sbaSurface = {true, 0, 2};
	analysis.drawState.sourceLocations.sbaDynamicState = {true, 0, 4};
	analysis.drawState.sourceLocations.sbaDynamicStateSize = {true, 0, 6};
	analysis.drawState.sourceLocations.vertexKernelPointer = {true, 0, 7};
	analysis.drawState.sourceLocations.pixelKernelPointer[0] = {true, 0, 8};
	analysis.drawState.sourceLocations.vertexBindingTablePointer = {true, 0, 9};
	analysis.drawState.sourceLocations.pixelBindingTablePointer = {true, 0, 10};
	analysis.drawState.sourceLocations.vertexSamplerPointer = {true, 0, 11};
	analysis.drawState.directDraw = {false, 0, 0, 3, 0, 0};
	analysis.drawState.vertexBufferCount = 1;
	analysis.drawState.vertexBuffers[0] = {0, UINT64_C(0x400000), 128,
		{true, 0, 12}, {true, 0, 14}};
	analysis.drawState.fetchRangeCount = 1;
	analysis.drawState.fetchRanges[0] = {0, UINT64_C(0x400010), 16};

	Effects::Analysis vertexEffects = {};
	assert(Effects::AnalyzeVertex(memory.sampledVertexShader,
		sizeof(memory.sampledVertexShader), vertexEffects) == Effects::Success);
	assert(vertexEffects.samplerIndexMaskByBindingTable[2] == (1U << 3));
	assert(vertexEffects.samplerIndexMaskByBindingTable[9] == (1U << 5));
	Effects::Analysis fragmentEffects = {};
	assert(Effects::Analyze(memory.fragmentShader, sizeof(memory.fragmentShader),
		fragmentEffects) == Effects::Success);
	Snapshot::ShaderSpan vertexShader = {&vertexEffects, UINT64_C(0x100300),
		sizeof(memory.sampledVertexShader), true};
	Snapshot::ShaderSpan fragmentShader = {&fragmentEffects,
		UINT64_C(0x100200), sizeof(memory.fragmentShader), true};
	Validator::ShaderEvidence evidence = {&fragmentEffects,
		UINT64_C(0x100200), sizeof(memory.fragmentShader), true};
	Validator::Metadata metadata;
	assert(Validator::Resolve(analysis, evidence, CopyTargetState, ResolveTarget,
		&memory, metadata) == Validator::kSuccess);

	uint32_t command[28] = {UINT32_C(0x100011), 0,
		UINT32_C(0x200011), 0, UINT32_C(0x600011), 0,
		UINT32_C(0x00001001), UINT32_C(0x300), UINT32_C(0x200),
		UINT32_C(0x40), UINT32_C(0x100), UINT32_C(0x200),
		UINT32_C(0x400000), 0, 128, UINT32_C(0x500000), 0, 8,
		UINT32_C(0x7b000808), UINT32_C(1) << 8, 3, 1, 1, 0, 0, 0, 0,
		UINT32_C(0x05000000)};
	Resolver::RangeRecord records[10] = {};
	SetSampleRecord(records[0], Resolver::kBindingTableEntryRange, 2,
		UINT64_C(0x200048), 4, 0,
		MakeSampleOwner(1, UINT64_C(0x200048), 4, UINT64_C(0x200000), 4096));
	SetSampleRecord(records[1], Resolver::kBindingTableEntryRange, 9,
		UINT64_C(0x200064), 4, 4,
		MakeSampleOwner(1, UINT64_C(0x200064), 4, UINT64_C(0x200000), 4096));
	SetSampleRecord(records[2], Resolver::kSurfaceStateRange, 2,
		UINT64_C(0x2002c0), 64, 8,
		MakeSampleOwner(1, UINT64_C(0x2002c0), 64, UINT64_C(0x200000), 4096));
	SetSampleRecord(records[3], Resolver::kSurfaceStateRange, 9,
		UINT64_C(0x200300), 64, 72,
		MakeSampleOwner(1, UINT64_C(0x200300), 64, UINT64_C(0x200000), 4096));
	SetSampleRecord(records[4], Resolver::kSamplerStateRange, 3,
		UINT64_C(0x600230), 16, 136,
		MakeSampleOwner(2, UINT64_C(0x600230), 16, UINT64_C(0x600000), 4096));
	SetSampleRecord(records[5], Resolver::kSamplerStateRange, 5,
		UINT64_C(0x600250), 16, 152,
		MakeSampleOwner(2, UINT64_C(0x600250), 16, UINT64_C(0x600000), 4096));
	SetSampleRecord(records[6], Resolver::kBorderStateRange, 3,
		UINT64_C(0x600400), 16, 168,
		MakeSampleOwner(2, UINT64_C(0x600400), 16, UINT64_C(0x600000), 4096));
	SetSampleRecord(records[7], Resolver::kBorderStateRange, 5,
		UINT64_C(0x600440), 16, 184,
		MakeSampleOwner(2, UINT64_C(0x600440), 16, UINT64_C(0x600000), 4096));
	SetSampleRecord(records[8], Resolver::kImagePayloadRange, 2,
		UINT64_C(0x700000), 4096, Resolver::kNoStagingOffset,
		MakeSampleOwner(3, UINT64_C(0x700000), 4096, UINT64_C(0x700000), 4096));
	SetSampleRecord(records[9], Resolver::kImagePayloadRange, 9,
		UINT64_C(0x710000), 4096, Resolver::kNoStagingOffset,
		MakeSampleOwner(4, UINT64_C(0x710000), 4096, UINT64_C(0x710000), 4096));
	Resolver::SampledPair pairs[2] = {{2, 3, 0, 2, 4, 6, 8},
		{9, 5, 1, 3, 5, 7, 9}};
	Resolver::Output resolverOutput = {pairs, 2, 2, records, 10, 10, 200,
		true, Resolver::kVertexStage, UINT64_C(0x100300),
		sizeof(memory.sampledVertexShader)};
	uint8_t staged[200] = {};
	WriteDword(staged + 0, 0x2c0);
	WriteDword(staged + 4, 0x300);
	EncodeSurface(staged + 8, UINT64_C(0x700000));
	EncodeSurface(staged + 72, UINT64_C(0x710000));
	WriteDword(staged + 72, (ReadDword(staged + 72)
		& ~(UINT32_C(0x3ff) << 18))
		| (uint32_t)Surface::kFormatR8G8B8A8UnormSrgb << 18);
	const uint32_t sampler3[] = {(1U << 14) | (1U << 17) | (1U << 20)
		| (2U << 27) | (1U << 30), 0, 0x400, 2U | (1U << 3)};
	const uint32_t sampler5[] = {sampler3[0] & ~(UINT32_C(7) << 14),
		0, 0x440, sampler3[3]};
	for (size_t i = 0; i < 4; ++i) {
		WriteDword(staged + 136 + i * 4, sampler3[i]);
		WriteDword(staged + 152 + i * 4, sampler5[i]);
	}
	for (size_t i = 168; i < 200; ++i)
		staged[i] = (uint8_t)i;
	Resolver::StageInput stageInput = {};
	stageInput.stage = Resolver::kVertexStage;
	stageInput.stageActive = true;
	stageInput.shader.analysis = &vertexEffects;
	stageInput.shader.stage = Resolver::kVertexStage;
	stageInput.shader.commandKernelStart = UINT64_C(0x100300);
	stageInput.shader.metadataKernelStart = UINT64_C(0x100300);
	stageInput.shader.programBytes = sizeof(memory.sampledVertexShader);
	stageInput.shader.hasExactTrustedSpan = true;
	stageInput.surfaceStateBaseKnown = true;
	stageInput.surfaceStateBase = UINT64_C(0x200000);
	stageInput.dynamicStateBaseKnown = true;
	stageInput.dynamicStateBase = UINT64_C(0x600000);
	stageInput.dynamicStateSizeKnown = true;
	stageInput.dynamicStateBytes = 4096;
	stageInput.bindingTablePointerKnown = true;
	stageInput.bindingTablePointerOffset = 0x40;
	stageInput.bindingTableEntryCountKnown = true;
	stageInput.bindingTableEntryCount = 16;
	stageInput.samplerPointerKnown = true;
	stageInput.samplerPointerOffset = 0x200;
	stageInput.samplerCountBucketKnown = true;
	stageInput.samplerCountBucket = 0;
	stageInput.btpAlignmentBytes = 32;
	Snapshot::SampledResourceView sampledView = {
		&stageInput, &resolverOutput, staged, sizeof(staged)};
	Analyzer::Analysis missingDynamicSize = analysis;
	missingDynamicSize.drawState.stateBaseAddress.knownSizeMask = 0;
	Snapshot::DrawPlan rejectedSizePlan = {};
	assert(Snapshot::PlanDraw(UINT64_C(0x8000), sizeof(command), 1,
		missingDynamicSize, vertexShader, fragmentShader, metadata,
		sampledView, rejectedSizePlan) == Snapshot::kInvalidProof);

	Snapshot::DrawPlan plan = {};
	assert(Snapshot::PlanDraw(UINT64_C(0x8000), sizeof(command), 1, analysis,
		vertexShader, fragmentShader, metadata, sampledView, plan)
		== Snapshot::kSuccess);
	assert(plan.sampled.pairCount == 2 && plan.sampled.payloadCount == 2);
	assert(plan.sampled.payloads[0].surface.format
		== Surface::kFormatR8G8B8A8Unorm);
	assert(plan.sampled.payloads[1].surface.format
		== Surface::kFormatR8G8B8A8UnormSrgb);
	assert(plan.sampled.samplers[3].sampler.minFilter
		!= plan.sampled.samplers[5].sampler.minFilter);
	uint8_t ownerImage[64 * 1024] __attribute__((aligned(4096))) = {};
	Snapshot::OwnerImage image = {};
	Snapshot::SampledSnapshot sampledRecheck;
	Snapshot::Result built = Snapshot::BuildDraw(command, sizeof(command), UINT64_C(0x8000), 1,
		plan, analysis, vertexShader, fragmentShader, metadata, sampledView, 99,
		UINT64_C(0x800000), ownerImage, sizeof(ownerImage), CopyDrawRange,
		RevalidateSampledOwnerImage, &memory, image, sampledRecheck);
	assert(built == Snapshot::kSuccess);
	assert(image.resourceCount == 8
		&& image.imageMappingBytes == plan.imageMappingBytes);
	assert(!image.resources[5].gpuWrites && !image.resources[6].gpuWrites
		&& image.resources[7].gpuWrites);
	Analyzer::Analysis relocatedAnalysis = analysis;
	const Snapshot::ResourceRange* relocatedSurface = FindTestResource(image,
		Snapshot::kSurfaceState);
	const Snapshot::ResourceRange* relocatedDynamic = FindTestResource(image,
		Snapshot::kDynamicState);
	const Snapshot::ResourceRange* relocatedVertex = FindTestResource(image,
		Snapshot::kVertexShader);
	const Snapshot::ResourceRange* relocatedFragment = FindTestResource(image,
		Snapshot::kFragmentShader);
	assert(relocatedSurface != NULL && relocatedDynamic != NULL
		&& relocatedVertex != NULL && relocatedFragment != NULL);
	auto& relocatedSba = relocatedAnalysis.drawState.stateBaseAddress.values;
	relocatedSba.instruction.address = image.gpuBase;
	relocatedSba.surfaceState.address = relocatedSurface->ownerGpu;
	relocatedSba.dynamicState.address = relocatedDynamic->ownerGpu;
	relocatedSba.dynamicStateSizeUnits = (uint32_t)
		((plan.sampled.dynamicBlockBytes + 4095) / 4096);
	Analyzer::RenderStageState::VertexState& relocatedVertexState =
		relocatedAnalysis.drawState.renderStages.vertex;
    relocatedVertexState.kernelStartPointer = relocatedVertex->ownerGpu
		- image.gpuBase;
	relocatedVertexState.bindingTablePointerOffset =
		plan.sampled.vertexTableOffset;
	relocatedVertexState.samplerStatePointerOffset = 0;
	Analyzer::RenderStageState::PixelState& relocatedPixelState =
		relocatedAnalysis.drawState.renderStages.pixel;
	relocatedPixelState.kernelStartPointer[0] = relocatedFragment->ownerGpu
		- image.gpuBase;
	relocatedPixelState.bindingTablePointerOffset =
		plan.sampled.pixelTableOffset;
	assert(Snapshot::ValidateSampledRelocations(image, plan, metadata,
		relocatedAnalysis));
	const uint32_t savedBorderOffset = ReadDword(
		(const uint8_t*)relocatedDynamic->ownerCpu + 3 * 16 + 8);
	WriteDword((uint8_t*)relocatedDynamic->ownerCpu + 3 * 16 + 8,
		(uint32_t)plan.sampled.dynamicBlockBytes);
	assert(!Snapshot::ValidateSampledRelocations(image, plan, metadata,
		relocatedAnalysis));
	WriteDword((uint8_t*)relocatedDynamic->ownerCpu + 3 * 16 + 8,
		savedBorderOffset);
	const uint32_t savedEntry = ReadDword((const uint8_t*)
		relocatedSurface->ownerCpu + plan.sampled.vertexTableOffset + 2 * 4);
	WriteDword((uint8_t*)relocatedSurface->ownerCpu
		+ plan.sampled.vertexTableOffset + 2 * 4, savedEntry + 64);
	assert(!Snapshot::ValidateSampledRelocations(image, plan, metadata,
		relocatedAnalysis));
	WriteDword((uint8_t*)relocatedSurface->ownerCpu
		+ plan.sampled.vertexTableOffset + 2 * 4, savedEntry);

	Resolver::Output invalidOutput = resolverOutput;
	Resolver::SampledPair invalidPairs[2] = {pairs[0], pairs[1]};
	invalidOutput.pairs = invalidPairs;
	invalidPairs[0].imagePayloadRecord = 99;
	Snapshot::SampledResourceView invalidView = sampledView;
	invalidView.output = &invalidOutput;
	Snapshot::DrawPlan rejectedPlan = {};
	assert(Snapshot::PlanDraw(UINT64_C(0x8000), sizeof(command), 1, analysis,
		vertexShader, fragmentShader, metadata, invalidView, rejectedPlan)
		== Snapshot::kInvalidProof);
	invalidOutput = resolverOutput;
	invalidOutput.pairCapacity = 1;
	invalidView = sampledView;
	invalidView.output = &invalidOutput;
	assert(Snapshot::PlanDraw(UINT64_C(0x8000), sizeof(command), 1, analysis,
		vertexShader, fragmentShader, metadata, invalidView, rejectedPlan)
		== Snapshot::kInvalidProof);

	invalidOutput = resolverOutput;
	invalidView = sampledView;
	invalidView.input = &stageInput;
	stageInput.bindingTablePointerOffset = 0x60;
	assert(Snapshot::PlanDraw(UINT64_C(0x8000), sizeof(command), 1, analysis,
		vertexShader, fragmentShader, metadata, invalidView, rejectedPlan)
		== Snapshot::kInvalidProof);
	stageInput.bindingTablePointerOffset = 0x40;
	stageInput.btpAlignmentBytes = 64;
	assert(Snapshot::PlanDraw(UINT64_C(0x8000), sizeof(command), 1, analysis,
		vertexShader, fragmentShader, metadata, sampledView, rejectedPlan)
		== Snapshot::kInvalidProof);
	stageInput.btpAlignmentBytes = 32;
	stageInput.samplerPointerOffset = 0xfc0;
	assert(Snapshot::PlanDraw(UINT64_C(0x8000), sizeof(command), 1, analysis,
		vertexShader, fragmentShader, metadata, sampledView, rejectedPlan)
		== Snapshot::kInvalidProof);
	stageInput.samplerPointerOffset = 0x200;
	const size_t savedSamplerStagingOffset = records[4].stagingOffset;
	records[4].stagingOffset = records[5].stagingOffset;
	assert(Snapshot::PlanDraw(UINT64_C(0x8000), sizeof(command), 1, analysis,
		vertexShader, fragmentShader, metadata, sampledView, rejectedPlan)
		== Snapshot::kInvalidProof);
	records[4].stagingOffset = savedSamplerStagingOffset;
	const size_t savedSamplerAllocationBytes = records[4].owner.allocationBytes;
	records[4].owner.allocationBytes = 2048;
	assert(Snapshot::PlanDraw(UINT64_C(0x8000), sizeof(command), 1, analysis,
		vertexShader, fragmentShader, metadata, sampledView, rejectedPlan)
		== Snapshot::kInvalidProof);
	records[4].owner.allocationBytes = savedSamplerAllocationBytes;
	const uint32_t savedSamplerFilter = ReadDword(staged + 136);
	WriteDword(staged + 136, (savedSamplerFilter & ~(UINT32_C(7) << 14))
		| (UINT32_C(3) << 14));
	assert(Snapshot::PlanDraw(UINT64_C(0x8000), sizeof(command), 1, analysis,
		vertexShader, fragmentShader, metadata, sampledView, rejectedPlan)
		== Snapshot::kInvalidProof);
	WriteDword(staged + 136, savedSamplerFilter);

	const uint8_t savedSurfaceByte[8] = {
		staged[8 + 32], staged[8 + 33], staged[8 + 34], staged[8 + 35],
		staged[8 + 36], staged[8 + 37], staged[8 + 38], staged[8 + 39]};
	WriteDword(staged + 8 + 32, (uint32_t)metadata.Target().requestedAddress);
	WriteDword(staged + 8 + 36,
		(uint32_t)(metadata.Target().requestedAddress >> 32));
	Resolver::RangeRecord aliasRecord = records[8];
	SetSampleRecord(records[8], Resolver::kImagePayloadRange, 2,
		metadata.Target().requestedAddress, 4096,
		Resolver::kNoStagingOffset,
		MakeSampleOwner(metadata.Target().handle,
			metadata.Target().requestedAddress, 4096,
			metadata.Target().allocationBase,
			metadata.Target().allocationBytes));
	assert(Snapshot::PlanDraw(UINT64_C(0x8000), sizeof(command), 1, analysis,
		vertexShader, fragmentShader, metadata, sampledView, rejectedPlan)
		== Snapshot::kInvalidProof);
	records[8] = aliasRecord;
	memcpy(staged + 8 + 32, savedSurfaceByte, sizeof(savedSurfaceByte));

	EncodeSampledFragmentShader(memory.sampledFragmentShader);
	Effects::Analysis sampledFragmentEffects = {};
	assert(Effects::Analyze(memory.sampledFragmentShader,
		sizeof(memory.sampledFragmentShader), sampledFragmentEffects)
		== Effects::Success);
	assert(sampledFragmentEffects.samplerIndexMaskByBindingTable[2]
		== (1U << 3));
	assert(sampledFragmentEffects.renderTargetBindingMask == (1U << 3));
	Effects::Analysis plainVertexEffects = {};
	assert(Effects::AnalyzeVertex(memory.vertexShader,
		sizeof(memory.vertexShader), plainVertexEffects) == Effects::Success);
	Snapshot::ShaderSpan plainVertexShader = {&plainVertexEffects,
		UINT64_C(0x100100), sizeof(memory.vertexShader), true};
	stages.vertex.kernelStartPointer = 0x100;
	stages.pixel.kernelStartPointer[0] = 0x400;
	stages.pixel.samplerPointerKnown = true;
	stages.pixel.samplerStatePointerOffset = 0x200;
	analysis.drawState.sourceLocations.pixelSamplerPointer = {true, 0, 24};
	command[7] = 0x100;
	command[8] = 0x400;
	command[24] = 0x200;
	Snapshot::ShaderSpan sampledFragmentShader = {&sampledFragmentEffects,
		UINT64_C(0x100400), sizeof(memory.sampledFragmentShader), true};
	Validator::ShaderEvidence sampledEvidence = {&sampledFragmentEffects,
		UINT64_C(0x100400), sizeof(memory.sampledFragmentShader), true};
	Validator::Metadata sampledMetadata;
	assert(Validator::Resolve(analysis, sampledEvidence, CopyTargetState,
		ResolveTarget, &memory, sampledMetadata) == Validator::kSuccess);
	assert(sampledMetadata.BindingTableIndex() == 3);
	Resolver::RangeRecord fragmentRecords[5] = {};
	SetSampleRecord(fragmentRecords[0], Resolver::kBindingTableEntryRange, 2,
		UINT64_C(0x200108), 4, 0,
		MakeSampleOwner(1, UINT64_C(0x200108), 4, UINT64_C(0x200000), 4096));
	SetSampleRecord(fragmentRecords[1], Resolver::kSurfaceStateRange, 2,
		UINT64_C(0x2002c0), 64, 4,
		MakeSampleOwner(1, UINT64_C(0x2002c0), 64, UINT64_C(0x200000), 4096));
	SetSampleRecord(fragmentRecords[2], Resolver::kSamplerStateRange, 3,
		UINT64_C(0x600230), 16, 68,
		MakeSampleOwner(2, UINT64_C(0x600230), 16, UINT64_C(0x600000), 4096));
	SetSampleRecord(fragmentRecords[3], Resolver::kBorderStateRange, 3,
		UINT64_C(0x600400), 16, 84,
		MakeSampleOwner(2, UINT64_C(0x600400), 16, UINT64_C(0x600000), 4096));
	SetSampleRecord(fragmentRecords[4], Resolver::kImagePayloadRange, 2,
		UINT64_C(0x700000), 4096, Resolver::kNoStagingOffset,
		MakeSampleOwner(3, UINT64_C(0x700000), 4096, UINT64_C(0x700000), 4096));
	Resolver::SampledPair fragmentPair = {2, 3, 0, 1, 2, 3, 4};
	Resolver::Output fragmentOutput = {&fragmentPair, 1, 1, fragmentRecords,
		5, 5, 100, true, Resolver::kFragmentStage, UINT64_C(0x100400),
		sizeof(memory.sampledFragmentShader)};
	uint8_t fragmentStaging[100] = {};
	WriteDword(fragmentStaging, 0x2c0);
	EncodeSurface(fragmentStaging + 4, UINT64_C(0x700000));
	memcpy(fragmentStaging + 68, staged + 136, 16);
	memcpy(fragmentStaging + 84, staged + 168, 16);
	Resolver::StageInput fragmentInput = {};
	fragmentInput.stage = Resolver::kFragmentStage;
	fragmentInput.stageActive = true;
	fragmentInput.shader.analysis = &sampledFragmentEffects;
	fragmentInput.shader.stage = Resolver::kFragmentStage;
	fragmentInput.shader.commandKernelStart = UINT64_C(0x100400);
	fragmentInput.shader.metadataKernelStart = UINT64_C(0x100400);
	fragmentInput.shader.programBytes = sizeof(memory.sampledFragmentShader);
	fragmentInput.shader.hasExactTrustedSpan = true;
	fragmentInput.validatedRenderTargetKnown = true;
	fragmentInput.validatedRenderTargetBindingTableIndex = 3;
	const Validator::OwnerRange& targetOwner = sampledMetadata.Target();
	fragmentInput.validatedRenderTargetOwner = MakeSampleOwner(
		targetOwner.handle, targetOwner.requestedAddress,
		targetOwner.requestedBytes, targetOwner.allocationBase,
		targetOwner.allocationBytes);
	fragmentInput.surfaceStateBaseKnown = true;
	fragmentInput.surfaceStateBase = UINT64_C(0x200000);
	fragmentInput.dynamicStateBaseKnown = true;
	fragmentInput.dynamicStateBase = UINT64_C(0x600000);
	fragmentInput.dynamicStateSizeKnown = true;
	fragmentInput.dynamicStateBytes = 4096;
	fragmentInput.bindingTablePointerKnown = true;
	fragmentInput.bindingTablePointerOffset = 0x100;
	fragmentInput.bindingTableEntryCountKnown = true;
	fragmentInput.bindingTableEntryCount = 8;
	fragmentInput.samplerPointerKnown = true;
	fragmentInput.samplerPointerOffset = 0x200;
	fragmentInput.samplerCountBucketKnown = true;
	fragmentInput.btpAlignmentBytes = 32;
	Snapshot::SampledResourceView fragmentView = {
		&fragmentInput, &fragmentOutput, fragmentStaging,
		sizeof(fragmentStaging)};
	Snapshot::DrawPlan fragmentPlan = {};
	assert(Snapshot::PlanDraw(UINT64_C(0x8000), sizeof(command), 1, analysis,
		plainVertexShader, sampledFragmentShader, sampledMetadata, fragmentView,
		fragmentPlan) == Snapshot::kSuccess);
	uint8_t fragmentOwnerImage[64 * 1024] __attribute__((aligned(4096))) = {};
	Snapshot::OwnerImage fragmentImage = {};
	Snapshot::Result fragmentBuild = Snapshot::BuildDraw(command,
		sizeof(command), UINT64_C(0x8000), 1,
		fragmentPlan, analysis, plainVertexShader, sampledFragmentShader,
		sampledMetadata, fragmentView, 99, UINT64_C(0x800000),
		fragmentOwnerImage, sizeof(fragmentOwnerImage), CopyDrawRange,
		RevalidateFragmentSampledOwnerImage, &memory, fragmentImage, sampledRecheck);
	assert(fragmentBuild == Snapshot::kSuccess);
}


static void
TestTwoPassBuilderRejectsMissingFrozenCommandAtomically()
{
	Analyzer::StagedDrawAnalysis staged = {};
	staged.twoPass = true;
	Snapshot::ShaderSpan vertexShaders[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	Snapshot::ShaderSpan fragmentShaders[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	Validator::Metadata targets[Analyzer::StagedDrawAnalysis::kMaxOperationCount];
	Snapshot::SampledResourceView sampled = {};
	Snapshot::StagedDrawPlan plan = {};
	plan.twoPass = true;
	plan.imageMappingBytes = 4096;
	Snapshot::StagedDrawPlan recheck = {};
	uint8_t destination[4096] __attribute__((aligned(4096)));
	memset(destination, 0xa5, sizeof(destination));
	Snapshot::OwnerImage image = {};
	image.lifetimeToken = 123;
	assert(Snapshot::BuildStagedTwoPassDraw(NULL, staged, vertexShaders,
		fragmentShaders, targets, sampled, plan, recheck, 123,
		UINT64_C(0x900000), destination, sizeof(destination), CopyDrawRange,
		RevalidateOwnerImage, NULL, image) == Snapshot::kInvalidArgument);
	assert(image.cpuBase == NULL && image.gpuBase == 0 && image.resourceCount == 0
		&& image.lifetimeToken == 0);
	for (size_t i = 0; i < sizeof(destination); ++i)
		assert(destination[i] == 0xa5);
}


struct TwoPassBuildContext {
	uint64_t commandGpu;
	size_t commandBytes;
	uint64_t vertexAddress[4];
	uint64_t fragmentAddress[4];
	const uint8_t* vertexBytes[4];
	size_t vertexByteCount[4];
	const uint8_t* fragmentBytes[4];
	size_t fragmentByteCount[4];
	uint64_t sceneAddress;
	uint64_t presentAddress;
	uint64_t externalSampleAddress;
	size_t externalSampleBytes;
	uint8_t scene[262144];
	uint8_t present[262144];
	uint8_t externalSample[262144];
	uint64_t failCopyAddress;
	bool failCopy;
	uint64_t corruptCopyAddress;
	bool corruptCopy;
	size_t corruptCommandDword;
	bool corruptCommand;
	bool sawChangedInterpolation;
	bool sawCommandCopy;
	bool revalidated;
	bool forceAnalyzerDisagreement;
	const Snapshot::StagedDrawPlan* plan;
	const Analyzer::StagedDrawAnalysis* staged;
	const Validator::Metadata* targets;
	Analyzer::Workspace workspace;
};

static bool
CopyTwoPassBuildRange(void* context, uint64_t address, size_t bytes,
	void* destination)
{
	TwoPassBuildContext& source = *(TwoPassBuildContext*)context;
	if (address == source.commandGpu && bytes == source.commandBytes) {
		source.sawCommandCopy = true;
		return false;
	}
	if (source.staged->cpsPointer.valid && address == source.staged->cpsAddress
		&& bytes == IntelN100Gen12CpsGroup::kGroupBytes) {
		const uint8_t entry[32] = {0x80, 0x10, 0x80};
		for (size_t i = 0; i < bytes; i += sizeof(entry))
			memcpy((uint8_t*)destination + i, entry, sizeof(entry));
		return true;
	}
	if (source.failCopy && address == source.failCopyAddress)
		return false;
	for (size_t clear = 0; clear < 2; ++clear) {
		const size_t operation = clear == 0 ? 0 : 2;
		const auto& draw = source.staged->operations[operation];
		for (size_t fetchIndex = 0; fetchIndex < draw.fetchRangeCount; ++fetchIndex) {
			const auto& fetch = draw.fetchRanges[fetchIndex];
			if (fetch.binding != 0)
				continue;
			const Analyzer::VertexBufferSource* buffer = NULL;
			for (size_t bufferIndex = 0; bufferIndex < draw.vertexBufferCount;
				++bufferIndex) {
				if (draw.vertexBuffers[bufferIndex].binding == fetch.binding) {
					buffer = &draw.vertexBuffers[bufferIndex];
					break;
				}
			}
			if (buffer == NULL || address != buffer->gpuAddress)
				continue;
			const uint64_t prefix = fetch.gpuAddress - buffer->gpuAddress;
			if (prefix > bytes || 9 * sizeof(uint32_t) > bytes - prefix)
				continue;
			const auto& footprint = source.targets[operation].RenderFootprint().y64k;
			const float widthFloat = (float)footprint.width;
			const float heightFloat = (float)footprint.height;
			uint32_t widthBits;
			uint32_t heightBits;
			memcpy(&widthBits, &widthFloat, sizeof(widthBits));
			memcpy(&heightBits, &heightFloat, sizeof(heightBits));
			const uint32_t fullScreen[] = {
				widthBits, heightBits, 0,
				0, heightBits, 0,
				0, 0, 0};
			memset(destination, 0, bytes);
			memcpy((uint8_t*)destination + prefix, fullScreen, sizeof(fullScreen));
			return true;
		}
	}
	for (size_t i = 0; i < 4; ++i) {
		if (address == source.vertexAddress[i] && bytes == source.vertexByteCount[i]
			&& bytes != 0) {
			memcpy(destination, source.vertexBytes[i], bytes);
			return true;
		}
		if (address == source.fragmentAddress[i] && bytes == source.fragmentByteCount[i]
			&& bytes != 0) {
			memcpy(destination, source.fragmentBytes[i], bytes);
			if (source.corruptCopy && address == source.corruptCopyAddress)
				((uint8_t*)destination)[0] ^= 1;
			return true;
		}
	}
	if (address == source.sceneAddress && bytes == sizeof(source.scene)) {
		memcpy(destination, source.scene, bytes);
		return true;
	}
	if (address == source.presentAddress && bytes == sizeof(source.present)) {
		memcpy(destination, source.present, bytes);
		return true;
	}
	if (source.externalSampleBytes != 0
		&& address == source.externalSampleAddress
		&& bytes == source.externalSampleBytes) {
		memcpy(destination, source.externalSample, bytes);
		return true;
	}
	memset(destination, 0, bytes);
	return true;
}

static bool
AllowTwoPassFixtureRanges(void*, uint64_t, size_t)
{
	return true;
}

static bool
CheckTwoPassOwnerRange(void* context, uint64_t address, size_t bytes)
{
	const Snapshot::OwnerImage& image = *(const Snapshot::OwnerImage*)context;
	for (size_t i = 0; i < image.resourceCount; ++i) {
		const Snapshot::ResourceRange& range = image.resources[i];
		if (address >= range.ownerGpu && address - range.ownerGpu <= range.byteSize
			&& bytes <= range.byteSize - (address - range.ownerGpu))
			return true;
	}
	return false;
}

static bool
RevalidateTwoPassOwnerImage(void* context, const Snapshot::OwnerImage& image,
	const uint32_t* command, size_t commandBytes)
{
	TwoPassBuildContext& validation = *(TwoPassBuildContext*)context;
	if (validation.corruptCommand) {
		((uint32_t*)image.cpuBase)[validation.corruptCommandDword] ^= 1;
	}
	Analyzer::StagedDrawAnalysis relocated = {};
	if (validation.plan->sceneInputSampled.enabled) {
		const Snapshot::ResourceRange& input = image.resources[
			validation.plan->sceneInputTexture - 1];
		if (input.sourceGpu != validation.externalSampleAddress
			|| input.sourceBytes != validation.externalSampleBytes
			|| input.ownerCpu == NULL
			|| memcmp(input.ownerCpu, validation.externalSample,
				validation.externalSampleBytes) != 0)
			return false;
	}
	const Analyzer::BatchView view = {image.gpuBase, command, commandBytes};
	const uint64_t scratch = image.resources[validation.plan->scratch - 1].ownerGpu;
	if (Analyzer::AnalyzeStagedTwoPassDraw(view, CheckTwoPassOwnerRange,
		(void*)&image, validation.workspace, relocated, NULL,
		Analyzer::RenderStageState::kBtpAlignment32Byte, NULL, NULL, scratch)
		!= Analyzer::Success)
		return false;
	if (validation.corruptCommand) {
		validation.sawChangedInterpolation = relocated.operations[3].renderStages.sbe
			.constantInterpolationEnable
			!= validation.staged->operations[3].renderStages.sbe
				.constantInterpolationEnable;
	}
	if (validation.forceAnalyzerDisagreement)
		relocated.operations[3].rectangleClear = true;
	validation.revalidated = Snapshot::ValidateStagedTwoPassRelocations(image,
		*validation.plan, *validation.staged, relocated,
		*(const Validator::Metadata (*)[Analyzer::StagedDrawAnalysis::kMaxOperationCount])validation.targets);
	return validation.revalidated;
}


static void
TestTwoPassReadbackTargets(const Validator::Metadata* firstFour,
	const Analyzer::StagedDrawAnalysis& staged, const Snapshot::SampledResourceView& presentSample)
{
	Validator::Metadata targets[5] = {firstFour[0], firstFour[1], firstFour[2], firstFour[3], {}};
	Analyzer::Analysis copy = {};
	assert(staged.GetOperation(3, copy));
	copy.drawState.singleDirectDraw = false;
	copy.rectangleCopy.valid = true;
	copy.drawCount = 1;
	auto& pixel = copy.drawState.renderStages.pixel;
	pixel.bindingTableEntryCount = 2;
	pixel.kernelStartPointer[0] += 0x400;
	copy.drawState.renderStages.sbe.outputAttributeCount = 2;
	const uint64_t shaderGpu = copy.drawState.stateBaseAddress.values.instruction.address
		+ pixel.kernelStartPointer[0];
	// The load_lz instruction is from the qualified V52 BLORP readback shader.
	uint8_t program[32] = {0x31, 0x90, 0x03, 0x00, 0x00, 0x00, 0x24, 0x7c,
		0x0c, 0x05, 0x02, 0x20, 0x14, 0x07, 0xe8, 0x00};
	EncodeFragmentShader(program + 16, 0);
	Effects::Analysis effects = {};
	assert(Effects::Analyze(program, sizeof(program), effects) == Effects::Success);
	assert(effects.usesSamplerLoadLz);
	Validator::ShaderEvidence shader = {&effects, shaderGpu, sizeof(program), true};
	TwoPassTargetContext context = {};
	Resolver::StageInput input = *presentSample.input;
	input.shader = {&effects, Resolver::kFragmentStage, shaderGpu, shaderGpu, sizeof(program), true};
	input.bindingTableEntryCount = 2;
	input.samplerCountBucket = 1;
	auto assignDestination = [&](uint64_t address, uint64_t handle, uint64_t allocationBase) {
		MakeTwoPassTargetContext(context, input.surfaceStateBase, address, handle,
			pixel.bindingTablePointerOffset, 0x100);
		WriteDword(context.surfaceState, ReadDword(context.surfaceState) & ~(3U << 12));
		WriteDword(context.surfaceState + 20, 0x100);
		context.allocationBase = allocationBase;
		assert(Validator::Resolve(copy, shader, CopyTwoPassTargetState,
			ResolveTwoPassTarget, &context, targets[4]) == Validator::kSuccess);
		const auto& owner = targets[4].Target();
		input.validatedRenderTargetOwner = MakeSampleOwner(handle, address, context.targetBytes,
			owner.allocationBase, owner.allocationBytes);
	};
	const uint64_t destination = 0x42000000;
	assignDestination(destination, 24, destination);
	Resolver::RangeRecord records[5];
	memcpy(records, presentSample.output->records, sizeof(records));
	const auto& present = targets[3].Target();
	records[4].address = present.requestedAddress;
	records[4].owner = MakeSampleOwner(present.handle, present.requestedAddress, present.requestedBytes,
		present.allocationBase, present.allocationBytes);
	Resolver::Output output = *presentSample.output;
	output.records = records;
	output.shaderKernelStart = shaderGpu;
	output.shaderProgramBytes = sizeof(program);
	uint8_t bytes[100];
	memcpy(bytes, presentSample.staging, sizeof(bytes));
	memcpy(bytes + 4, targets[3].SurfaceStateBytes(), 64);
	Snapshot::SampledResourceView readback = {&input, &output, bytes, sizeof(bytes)};
	uint32_t positions[] = {0x43800000, 0x43800000, 0, 0, 0x43800000, 0, 0, 0, 0};
	uint32_t constants[] = {0, 0, 0, 0, 0x3f800000, 0x3f000000, 0x3f800000, 0x3f000000, 0, 0, 0, 0};
	auto valid = [&]() {
		return TargetChain::ValidateTwoPassReadback(targets, presentSample, readback,
			(const uint8_t*)positions, sizeof(positions), (const uint8_t*)constants, sizeof(constants));
	};
	assert(valid());
	for (size_t i = 0; i <= 2; i += 2) {
		assignDestination(destination, targets[i].Target().handle, destination);
		assert(!valid());
		const uint64_t overlap = targets[i].Target().requestedAddress + 65536;
		assignDestination(overlap, 24, overlap);
		assert(!valid());
		// The payloads are disjoint but their enclosing VM allocations overlap.
		assignDestination(destination, 24, overlap);
		assert(!valid());
	}
	assignDestination(destination, 24, destination);
	++constants[5];
	assert(!valid());
	--constants[5];
	++positions[0];
	assert(!valid());
	--positions[0];
	++output.shaderKernelStart;
	assert(!valid());
	--output.shaderKernelStart;
	++output.shaderProgramBytes;
	assert(!valid());
	--output.shaderProgramBytes;
	effects.usesSamplerLoadLz = false;
	assert(!valid());
	effects.usesSamplerLoadLz = true;
	++input.validatedRenderTargetOwner.handle;
	assert(!valid());
	--input.validatedRenderTargetOwner.handle;
	++records[4].owner.handle;
	assert(!valid());
	--records[4].owner.handle;
	output.recordCount = 4;
	assert(!valid());
	output.recordCount = 5;
	Resolver::SampledPair pair = *output.pairs;
	output.pairs = &pair;
	pair.borderStateRecord = pair.samplerStateRecord;
	assert(!valid());
	pair = *presentSample.output->pairs;
	input.shader.hasExactTrustedSpan = false;
	assert(!valid());
	input.shader.hasExactTrustedSpan = true;
	const uint16_t samplerMask = effects.samplerIndexMaskByBindingTable[1];
	effects.samplerIndexMaskByBindingTable[1] = 2;
	assert(!valid());
	effects.samplerIndexMaskByBindingTable[1] = samplerMask;
	bytes[4] ^= 1;
	assert(!valid());
	bytes[4] ^= 1;
	assert(valid());
}

static void
TestBuildsCapturedTwoPassOwnerImageFromFrozenCommand(bool inheritScissor,
	bool shiftedBindless = false, bool combinedClearBarrier = false)
{
	const uint64_t commandGpu = UINT64_C(0x0000ffffffea3000);
	const uint64_t scratchGpu = UINT64_C(0x0000fffffffb0000);
	uint32_t clientCommand[2048];
	assert(sizeof(kN100Rm001R8TwoPassBatch) <= sizeof(clientCommand));
	memcpy(clientCommand, kN100Rm001R8TwoPassBatch,
		sizeof(kN100Rm001R8TwoPassBatch));
	if (combinedClearBarrier) {
		const size_t sites[] = {287, 756};
		for (size_t site : sites) {
			assert(clientCommand[site] == 0x7a000004 && clientCommand[site + 1] == 0x1002);
			clientCommand[site] = 0x7a000204;
			clientCommand[site + 1] = 0x00103003;
		}
	}
	const size_t commandBytes = sizeof(kN100Rm001R8TwoPassBatch);
	uint32_t frozenCommand[sizeof(kN100Rm001R8TwoPassBatch) / sizeof(uint32_t)];
	memcpy(frozenCommand, clientCommand, commandBytes);
	Analyzer::BatchView view = {commandGpu, frozenCommand, commandBytes};
	Analyzer::Workspace workspace = {};
	Analyzer::StagedDrawAnalysis staged = {};
	assert(Analyzer::AnalyzeStagedTwoPassDraw(view, AllowTwoPassFixtureRanges, NULL,
		workspace, staged, NULL,
		Analyzer::RenderStageState::kBtpAlignment32Byte, NULL, NULL, scratchGpu)
		== Analyzer::Success);
	if (shiftedBindless) {
		// Synthetic planner input derived from V77's observed mapping; this is
		// not a full replay of its retained 3,760-byte command batch. The table
		// BO starts at 0xc0000000. SBA uses 0xc0040000 after
		// its 0x40000 table offset; BTE2 then reaches bindless state at
		// 0x140000040 through the ordinary Gen12 offset field.
		for (size_t i = 0; i < staged.count; ++i) {
			Analyzer::StateBaseAddressState& sba = staged.operations[i].stateBaseAddress;
			sba.values.surfaceState.address = UINT64_C(0xc0040000);
			sba.values.bindlessSurface.address = UINT64_C(0x140000000);
			sba.values.bindlessSurfaceSizeRaw = 1;
			sba.knownBaseMask |= Analyzer::StateBaseAddressState::kBindlessSurfaceBase;
			sba.bindlessSurfaceSizeKnown = true;
		}
		staged.operations[3].renderStages.pixel.bindingTablePointerOffset = 0x60;
	}

	const auto scissor = Snapshot::DrawDynamicPolicy::kScissor;
	if (inheritScissor) {
		const size_t scenePointer = staged.operations[1].dynamicState.references[scissor]
			.location.dwordOffset;
		const size_t presentPointer = staged.operations[3].dynamicState.references[scissor]
			.location.dwordOffset;
		assert(frozenCommand[scenePointer - 1] == Snapshot::DrawDynamicPolicy::Describe(scissor).packet);
		assert(frozenCommand[presentPointer - 1] == frozenCommand[scenePointer - 1]);
		frozenCommand[presentPointer] |= 1;
		assert(Analyzer::AnalyzeStagedTwoPassDraw(view, AllowTwoPassFixtureRanges, NULL,
			workspace, staged, NULL, Analyzer::RenderStageState::kBtpAlignment32Byte,
			NULL, NULL, scratchGpu) == Analyzer::MalformedPacket);
		// MI_NOOP replaces the omitted presentation scissor packet at the same offsets.
		frozenCommand[presentPointer - 1] = frozenCommand[presentPointer] = 0;
		const uint32_t sceneOffset = frozenCommand[scenePointer];
		frozenCommand[scenePointer - 1] = frozenCommand[scenePointer] = 0;
		assert(Analyzer::AnalyzeStagedTwoPassDraw(view, AllowTwoPassFixtureRanges, NULL,
			workspace, staged, NULL, Analyzer::RenderStageState::kBtpAlignment32Byte,
			NULL, NULL, scratchGpu) == Analyzer::IncompleteState);
		frozenCommand[scenePointer - 1] = Snapshot::DrawDynamicPolicy::Describe(scissor).packet;
		frozenCommand[scenePointer] = sceneOffset;
		assert(Analyzer::AnalyzeStagedTwoPassDraw(view, AllowTwoPassFixtureRanges, NULL,
			workspace, staged, NULL, Analyzer::RenderStageState::kBtpAlignment32Byte,
			NULL, NULL, scratchGpu) == Analyzer::Success);
		assert(staged.operations[3].dynamicState.references[scissor].location.dwordOffset
			== scenePointer);
		memcpy(clientCommand, frozenCommand, commandBytes);
	}

	SourceMemory memory = {};
	uint8_t vertexProgram[16] = {};
	EncodeTwoPassVertexUrbShader(vertexProgram);
	EncodeFragmentShader(memory.fragmentShader, 0);
	if (shiftedBindless) {
		EncodeSamplerSend(memory.sampledFragmentShader, 2, 0);
		EncodeFragmentShader(memory.sampledFragmentShader + 16, 0);
	} else
		EncodeTwoPassSampledFragmentShader(memory.sampledFragmentShader);
	Effects::Analysis vertexEffect = {};
	assert(Effects::AnalyzeVertex(vertexProgram, sizeof(vertexProgram),
		vertexEffect) == Effects::Success);
	Effects::Analysis fragmentEffects[4] = {};
	assert(Effects::Analyze(memory.fragmentShader, sizeof(memory.fragmentShader),
		fragmentEffects[0]) == Effects::Success);
	assert(Effects::Analyze(memory.fragmentShader, sizeof(memory.fragmentShader),
		fragmentEffects[1]) == Effects::Success);
	assert(Effects::Analyze(memory.fragmentShader, sizeof(memory.fragmentShader),
		fragmentEffects[2]) == Effects::Success);
	assert(Effects::Analyze(memory.sampledFragmentShader,
		sizeof(memory.sampledFragmentShader), fragmentEffects[3]) == Effects::Success);

	Snapshot::ShaderSpan vertexShaders[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	Snapshot::ShaderSpan fragmentShaders[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
	Validator::Metadata targets[Analyzer::StagedDrawAnalysis::kMaxOperationCount];
	TwoPassTargetContext targetContexts[4] = {};
	const uint64_t sceneAddress = UINT64_C(0x40000000);
	const uint64_t presentAddress = UINT64_C(0x41000000);
	TwoPassBuildContext source = {};
	source.commandGpu = commandGpu;
	source.commandBytes = commandBytes;
	source.sceneAddress = sceneAddress;
	source.presentAddress = presentAddress;
	for (size_t i = 0; i < staged.count; ++i) {
		Analyzer::Analysis operation = {};
		assert(staged.GetOperation(i, operation));
		assert(!operation.uploadedTextureSample);
		const uint64_t instructionBase =
			operation.drawState.stateBaseAddress.values.instruction.address;
		const uint64_t fragmentAddress = instructionBase
			+ operation.drawState.renderStages.pixel.kernelStartPointer[0];
		const size_t fragmentBytes = i == 3
			? sizeof(memory.sampledFragmentShader) : sizeof(memory.fragmentShader);
		fragmentShaders[i] = {&fragmentEffects[i], fragmentAddress,
			fragmentBytes, true};
		source.fragmentAddress[i] = fragmentAddress;
		source.fragmentBytes[i] = i == 3
			? memory.sampledFragmentShader : memory.fragmentShader;
		source.fragmentByteCount[i] = fragmentBytes;
		if (i == 1 || i == 3) {
			const uint64_t vertexAddress = instructionBase
				+ operation.drawState.renderStages.vertex.kernelStartPointer;
			vertexShaders[i] = {&vertexEffect, vertexAddress,
				sizeof(vertexProgram), true};
			source.vertexAddress[i] = vertexAddress;
			source.vertexBytes[i] = vertexProgram;
			source.vertexByteCount[i] = sizeof(vertexProgram);
		}
		const size_t targetIndex = i < 2 ? 0 : 2;
		const uint64_t targetAddress = i < 2 ? sceneAddress : presentAddress;
		const uint64_t surfaceBase =
			operation.drawState.stateBaseAddress.values.surfaceState.address;
		const uint64_t tableOffset =
			operation.drawState.renderStages.pixel.bindingTablePointerOffset;
		MakeTwoPassTargetContext(targetContexts[i], surfaceBase, targetAddress,
			20 + targetIndex, tableOffset, 0x100);
		Validator::ShaderEvidence evidence = {&fragmentEffects[i], fragmentAddress,
			fragmentBytes, true};
		assert(Validator::Resolve(operation, evidence, CopyTwoPassTargetState,
			ResolveTwoPassTarget, &targetContexts[i], targets[i]) == Validator::kSuccess);
	}

	Resolver::RangeRecord records[5] = {};
	const uint64_t sampleSurfaceBase =
		staged.operations[3].stateBaseAddress.values.surfaceState.address;
	const uint64_t sampleDynamicBase =
		staged.operations[3].stateBaseAddress.values.dynamicState.address;
	const uint64_t sampleBtp = staged.operations[3].renderStages.pixel.bindingTablePointerOffset;
	const uint64_t samplerPointer =
		staged.operations[3].renderStages.pixel.samplerStatePointerOffset;
	const uint8_t sampledBti = shiftedBindless ? 2 : 1;
	const uint32_t sampledBtp = shiftedBindless ? 0x60 : (uint32_t)sampleBtp;
	const uint64_t tableEntryAddress = sampleSurfaceBase + sampledBtp
		+ (uint64_t)sampledBti * sizeof(uint32_t);
	const uint64_t sampledSurfaceAddress = shiftedBindless
		? UINT64_C(0x140000040) : sampleSurfaceBase + 0x2c0;
	SetSampleRecord(records[0], Resolver::kBindingTableEntryRange, sampledBti,
		tableEntryAddress, 4, 0,
		MakeSampleOwner(shiftedBindless ? 5 : 31, tableEntryAddress, 4,
			shiftedBindless ? UINT64_C(0xc0000000) : sampleSurfaceBase,
			shiftedBindless ? 2 * 1024 * 1024 : 4096));
	SetSampleRecord(records[1], Resolver::kSurfaceStateRange, sampledBti,
		sampledSurfaceAddress, Surface::kRenderSurfaceStateBytes, 4,
		MakeSampleOwner(shiftedBindless ? 4 : 31, sampledSurfaceAddress,
			Surface::kRenderSurfaceStateBytes,
			shiftedBindless ? UINT64_C(0x140000000) : sampleSurfaceBase,
			shiftedBindless ? 2 * 1024 * 1024 : 4096));
	SetSampleRecord(records[2], Resolver::kSamplerStateRange, 0,
		sampleDynamicBase + samplerPointer, 16, 68,
		MakeSampleOwner(32, sampleDynamicBase + samplerPointer, 16,
			sampleDynamicBase, 4096));
	SetSampleRecord(records[3], Resolver::kBorderStateRange, 0,
		sampleDynamicBase + 0x540, 16, 84,
		MakeSampleOwner(32, sampleDynamicBase + 0x540, 16,
			sampleDynamicBase, 4096));
	SetSampleRecord(records[4], Resolver::kImagePayloadRange, shiftedBindless ? 2 : 1,
		sceneAddress, sizeof(source.scene), Resolver::kNoStagingOffset,
		MakeSampleOwner(20, sceneAddress, sizeof(source.scene),
			sceneAddress, sizeof(source.scene)));
	Resolver::SampledPair pair = {sampledBti, 0, 0, 1, 2, 3, 4};
	Resolver::Output output = {&pair, 1, 1, records, 5, 5, 100, true,
		Resolver::kFragmentStage, fragmentShaders[3].gpuAddress,
		fragmentShaders[3].byteSize};
	uint8_t sampleStaging[100] = {};
	WriteDword(sampleStaging, shiftedBindless ? UINT32_C(0x7ffc0040) : 0x2c0);
	EncodeYsRgba8Surface(sampleStaging + 4, sceneAddress);
	Surface::SurfaceState sampledSurfaceState = {};
	Surface::SurfaceFootprint sampledSurfaceFootprint = {};
	assert(Surface::Decode(sampleStaging + 4, 64, sampledSurfaceState));
	assert(Surface::ComputeFootprint(sampledSurfaceState, sampledSurfaceFootprint));
	const uint32_t sampler[4] = {
		(1U << 14) | (1U << 17) | (1U << 20) | (2U << 27) | (1U << 30),
		0, 0x540, 2U | (1U << 3)};
	for (size_t i = 0; i < 4; ++i)
		WriteDword(sampleStaging + 68 + i * 4, sampler[i]);
	for (size_t i = 0; i < 16; ++i)
		sampleStaging[84 + i] = (uint8_t)(i + 1);
	Resolver::StageInput input = {};
	input.stage = Resolver::kFragmentStage;
	input.stageActive = true;
	input.shader.analysis = &fragmentEffects[3];
	input.shader.stage = Resolver::kFragmentStage;
	input.shader.commandKernelStart = fragmentShaders[3].gpuAddress;
	input.shader.metadataKernelStart = fragmentShaders[3].gpuAddress;
	input.shader.programBytes = fragmentShaders[3].byteSize;
	input.shader.hasExactTrustedSpan = true;
	input.validatedRenderTargetKnown = true;
	input.validatedRenderTargetBindingTableIndex = targets[3].BindingTableIndex();
	const Validator::OwnerRange& presentOwner = targets[3].Target();
	input.validatedRenderTargetOwner = MakeSampleOwner(presentOwner.handle,
		presentOwner.requestedAddress, presentOwner.requestedBytes,
		presentOwner.allocationBase, presentOwner.allocationBytes);
	input.surfaceStateBaseKnown = true;
	input.surfaceStateBase = sampleSurfaceBase;
	if (shiftedBindless) {
		// Independent resolver witness for the live 64-byte heap anchor;
		// the allocation extent is the VM_BIND-sized 2 MiB pool mapping.
		input.bindlessHeapOwner = MakeSampleOwner(4, UINT64_C(0x140000000),
			64, UINT64_C(0x140000000), 2 * 1024 * 1024);
	}
	input.dynamicStateBaseKnown = true;
	input.dynamicStateBase = sampleDynamicBase;
	input.dynamicStateSizeKnown = true;
	input.dynamicStateBytes = 4096;
	input.bindingTablePointerKnown = true;
	input.bindingTablePointerOffset = sampledBtp;
	input.bindingTableEntryCountKnown = true;
	input.bindingTableEntryCount =
		staged.operations[3].renderStages.pixel.bindingTableEntryCount;
	input.samplerPointerKnown = true;
	input.samplerPointerOffset = samplerPointer;
	input.samplerCountBucketKnown = true;
	input.samplerCountBucket = staged.operations[3].renderStages.pixel.samplerPrefetchCount;
	input.btpAlignmentBytes = 32;
	Snapshot::SampledResourceView sampled = {&input, &output, sampleStaging,
		sizeof(sampleStaging)};
	assert(Snapshot::ValidateTwoPassFetchRangeShape(staged));
	assert(Snapshot::ValidateTwoPassSynchronizationOrder(staged, commandBytes));
	assert(Snapshot::ValidateTwoPassSbaShape(staged));
	assert(TargetChain::ValidateTwoPass(targets[0], targets[1], targets[2],
		targets[3], output, sampleStaging, sizeof(sampleStaging)));
	if (!shiftedBindless)
		TestTwoPassReadbackTargets(targets, staged, sampled);

	Snapshot::StagedDrawPlan plan = {};
	Snapshot::StagedPlanDiagnostic planDiagnostic = Snapshot::kStagedPlanDiagnosticNone;
	const auto planResult = Snapshot::PlanStagedTwoPassDraw(commandGpu, commandBytes,
		staged, vertexShaders, fragmentShaders, targets, sampled, plan, NULL,
		&planDiagnostic);
	if (shiftedBindless)
		fprintf(stderr, "V77 shifted-base plan=%d diagnostic=%u\n",
			(int)planResult, (unsigned)planDiagnostic);
	assert(planResult == Snapshot::kSuccess
		&& planDiagnostic == Snapshot::kStagedPlanDiagnosticNone);
	if (shiftedBindless) {
		const Resolver::OwnerRange validHeapOwner = input.bindlessHeapOwner;
		input.bindlessHeapOwner.handle = 5;
		Snapshot::StagedDrawPlan rejected = {};
		Snapshot::StagedPlanDiagnostic rejectedDiagnostic = Snapshot::kStagedPlanDiagnosticNone;
		assert(Snapshot::PlanStagedTwoPassDraw(commandGpu, commandBytes, staged,
			vertexShaders, fragmentShaders, targets, sampled, rejected, NULL,
			&rejectedDiagnostic) == Snapshot::kInvalidProof);
		assert(rejectedDiagnostic == Snapshot::kStagedPlanDiagnosticSampledTableSurface);
		input.bindlessHeapOwner = validHeapOwner;
		for (size_t i = 0; i < staged.count; ++i)
			staged.operations[i].stateBaseAddress.values.bindlessSurfaceSizeRaw = 0;
		rejected = {};
		rejectedDiagnostic = Snapshot::kStagedPlanDiagnosticNone;
		assert(Snapshot::PlanStagedTwoPassDraw(commandGpu, commandBytes, staged,
			vertexShaders, fragmentShaders, targets, sampled, rejected, NULL,
			&rejectedDiagnostic) == Snapshot::kInvalidProof);
		assert(rejectedDiagnostic == Snapshot::kStagedPlanDiagnosticSampledTableSurface);
		return;
	}
	// RM002's first scene draw samples an external texture; the later
	// presentation draw samples the scene attachment. Keep these as two
	// independently resolved views and ensure the external payload is planned
	// as a read-only owner-image span.
	const size_t firstSceneDraw = staged.TriangleIndex();
	const size_t sceneSampleDraw = staged.SecondTriangleIndex();
	uint32_t externalCommand[2048] = {};
	assert(staged.operations[firstSceneDraw].sourceLocations.primitivePacket.valid);
	const size_t samplerInsertDword = staged.operations[firstSceneDraw]
		.sourceLocations.primitivePacket.dwordOffset - 1;
	const size_t externalCommandBytes = commandBytes + 2 * sizeof(uint32_t);
	assert(externalCommandBytes <= sizeof(externalCommand));
	memcpy(externalCommand, frozenCommand, samplerInsertDword * sizeof(uint32_t));
	externalCommand[samplerInsertDword] = UINT32_C(0x782f0000);
	externalCommand[samplerInsertDword + 1] = staged.operations[sceneSampleDraw]
		.renderStages.pixel.samplerStatePointerOffset;
	memcpy(externalCommand + samplerInsertDword + 2,
		frozenCommand + samplerInsertDword,
		commandBytes - samplerInsertDword * sizeof(uint32_t));
	Analyzer::Workspace externalWorkspace = {};
	Analyzer::StagedDrawAnalysis externalStaged = {};
	const Analyzer::BatchView externalBatch = {commandGpu, externalCommand,
		externalCommandBytes};
	assert(Analyzer::AnalyzeStagedTwoPassDraw(externalBatch,
		AllowTwoPassFixtureRanges, NULL, externalWorkspace, externalStaged, NULL,
		Analyzer::RenderStageState::kBtpAlignment32Byte, NULL, NULL, scratchGpu)
		== Analyzer::Success);
	assert(externalStaged.operations[firstSceneDraw].sourceLocations.pixelSamplerPointer.valid
		&& externalStaged.operations[sceneSampleDraw].sourceLocations.pixelSamplerPointer.valid
		&& externalStaged.operations[firstSceneDraw].sourceLocations.pixelSamplerPointer.dwordOffset
			!= externalStaged.operations[sceneSampleDraw].sourceLocations.pixelSamplerPointer.dwordOffset);
	const auto& inputKernel = externalStaged.operations[firstSceneDraw]
		.sourceLocations.pixelKernelPointer[0];
	assert(inputKernel.valid && inputKernel.dwordOffset >= 1);
	const size_t inputPixelState = inputKernel.dwordOffset - 1;
	const uint32_t samplerCountMask = UINT32_C(7) << 27;
	const uint32_t bindingCountMask = UINT32_C(0xff) << 18;
	externalCommand[inputPixelState + 3] =
		(externalCommand[inputPixelState + 3] & ~(samplerCountMask | bindingCountMask))
		| (UINT32_C(1) << 27) | (UINT32_C(2) << 18);
	externalWorkspace = {};
	externalStaged = {};
	assert(Analyzer::AnalyzeStagedTwoPassDraw(externalBatch,
		AllowTwoPassFixtureRanges, NULL, externalWorkspace, externalStaged, NULL,
		Analyzer::RenderStageState::kBtpAlignment32Byte, NULL, NULL, scratchGpu)
		== Analyzer::Success);
	uint8_t sceneInputFragment[32] = {};
	EncodeTwoPassSampledFragmentShader(sceneInputFragment);
	Effects::Analysis sceneInputEffects = {};
	assert(Effects::Analyze(sceneInputFragment, sizeof(sceneInputFragment),
		sceneInputEffects) == Effects::Success);
	Snapshot::ShaderSpan sceneInputFragments[
		Analyzer::StagedDrawAnalysis::kMaxOperationCount];
	memcpy(sceneInputFragments, fragmentShaders, sizeof(sceneInputFragments));
	sceneInputFragments[firstSceneDraw] = {&sceneInputEffects,
		fragmentShaders[firstSceneDraw].gpuAddress, sizeof(sceneInputFragment), true};
	Analyzer::StagedDrawAnalysis sceneInputStaged = externalStaged;
	const uint64_t inputAddress = UINT64_C(0x42000000);
	const uint64_t inputSurfaceBase = sceneInputStaged.operations[firstSceneDraw]
		.stateBaseAddress.values.surfaceState.address;
	const uint64_t inputDynamicBase = sceneInputStaged.operations[firstSceneDraw]
		.stateBaseAddress.values.dynamicState.address;
	const uint64_t inputTablePointer = sceneInputStaged.operations[firstSceneDraw]
		.renderStages.pixel.bindingTablePointerOffset;
	const uint64_t inputSamplerPointer = sceneInputStaged.operations[firstSceneDraw]
		.renderStages.pixel.samplerStatePointerOffset;
	uint8_t sceneInputStaging[100] = {};
	WriteDword(sceneInputStaging, 0x400);
	EncodeCapturedYMajorRgba8Texture(sceneInputStaging + 4, inputAddress);
	memcpy(sceneInputStaging + 68, sampleStaging + 68, 32);
	Resolver::RangeRecord sceneInputRecords[5] = {};
	SetSampleRecord(sceneInputRecords[0], Resolver::kBindingTableEntryRange, 1,
		inputSurfaceBase + inputTablePointer + 4, 4, 0,
		MakeSampleOwner(33, inputSurfaceBase + inputTablePointer + 4, 4,
			inputSurfaceBase, 4096));
	SetSampleRecord(sceneInputRecords[1], Resolver::kSurfaceStateRange, 1,
		inputSurfaceBase + 0x400, Surface::kRenderSurfaceStateBytes, 4,
		MakeSampleOwner(33, inputSurfaceBase + 0x400,
			Surface::kRenderSurfaceStateBytes, inputSurfaceBase, 4096));
	SetSampleRecord(sceneInputRecords[2], Resolver::kSamplerStateRange, 0,
		inputDynamicBase + inputSamplerPointer, 16, 68,
		MakeSampleOwner(32, inputDynamicBase + inputSamplerPointer, 16,
			inputDynamicBase, 4096));
	SetSampleRecord(sceneInputRecords[3], Resolver::kBorderStateRange, 0,
		inputDynamicBase + 0x540, 16, 84,
		MakeSampleOwner(32, inputDynamicBase + 0x540, 16,
			inputDynamicBase, 4096));
	Surface::SurfaceState externalSurface = {};
	Surface::SurfaceFootprint externalFootprint = {};
	assert(Surface::Decode(sceneInputStaging + 4, Surface::kRenderSurfaceStateBytes,
		externalSurface));
	assert(Surface::ComputeFootprint(externalSurface, externalFootprint));
	assert(!externalSurface.y64k && externalSurface.tileMode == Surface::kTileYMajor
		&& externalSurface.width == 64 && externalSurface.height == 64
		&& externalSurface.rowPitchBytes == 256
		&& externalSurface.baseAddress == inputAddress);
	const size_t inputBytes = (size_t)externalFootprint.mainImageBytes;
	SetSampleRecord(sceneInputRecords[4], Resolver::kImagePayloadRange, 1,
		inputAddress, inputBytes, Resolver::kNoStagingOffset,
		MakeSampleOwner(40, inputAddress, inputBytes, inputAddress, inputBytes));
	Resolver::SampledPair sceneInputPair = {1, 0, 0, 1, 2, 3, 4};
	Resolver::Output sceneInputOutput = {&sceneInputPair, 1, 1,
		sceneInputRecords, 5, 5, 100, true, Resolver::kFragmentStage,
		sceneInputFragments[firstSceneDraw].gpuAddress,
		sceneInputFragments[firstSceneDraw].byteSize};
	Resolver::StageInput sceneInput = input;
	sceneInput.shader.analysis = &sceneInputEffects;
	sceneInput.shader.commandKernelStart = sceneInputFragments[firstSceneDraw].gpuAddress;
	sceneInput.shader.metadataKernelStart = sceneInputFragments[firstSceneDraw].gpuAddress;
	sceneInput.shader.programBytes = sceneInputFragments[firstSceneDraw].byteSize;
	sceneInput.validatedRenderTargetBindingTableIndex = targets[firstSceneDraw].BindingTableIndex();
	const Validator::OwnerRange& sceneTargetOwner = targets[firstSceneDraw].Target();
	sceneInput.validatedRenderTargetOwner = MakeSampleOwner(sceneTargetOwner.handle,
		sceneTargetOwner.requestedAddress, sceneTargetOwner.requestedBytes,
		sceneTargetOwner.allocationBase, sceneTargetOwner.allocationBytes);
	sceneInput.surfaceStateBase = inputSurfaceBase;
	sceneInput.dynamicStateBase = inputDynamicBase;
	sceneInput.bindingTablePointerOffset = (uint32_t)inputTablePointer;
	sceneInput.bindingTableEntryCount = 2;
	sceneInput.samplerPointerOffset = (uint32_t)inputSamplerPointer;
	Snapshot::SampledResourceView sceneInputView = {&sceneInput,
		&sceneInputOutput, sceneInputStaging, sizeof(sceneInputStaging)};
	Snapshot::StagedDrawPlan sceneInputPlan = {};
	const auto sceneInputPlanResult = Snapshot::PlanStagedTwoPassDraw(commandGpu, externalCommandBytes,
		sceneInputStaged, vertexShaders, sceneInputFragments, targets, sampled,
		sceneInputPlan, NULL, &planDiagnostic, NULL, &sceneInputView);
	assert(sceneInputPlanResult == Snapshot::kSuccess);
	assert(planDiagnostic == Snapshot::kStagedPlanDiagnosticNone
		&& sceneInputPlan.sceneInputSampled.payloadCount == 1
		&& sceneInputPlan.sceneInputTexture != 0
		&& sceneInputPlan.spans[sceneInputPlan.sceneInputTexture].kind
			== Snapshot::kSampledImage
		&& sceneInputPlan.spans[sceneInputPlan.sceneInputTexture].sourceGpu == inputAddress
		&& sceneInputPlan.spans[sceneInputPlan.sceneInputTexture].sourceBytes == inputBytes
		&& inputBytes == UINT32_C(64) * 64 * 4
		&& (sceneInputPlan.spans[sceneInputPlan.sceneInputTexture].imageOffset % 4096) == 0
		&& sceneInputPlan.operations[firstSceneDraw].sampledDescriptorOffset
			== sceneInputPlan.sceneInputTextureDescriptorOffset);
	Snapshot::StagedDrawPlan missingSceneInputPlan = {};
	assert(Snapshot::PlanStagedTwoPassDraw(commandGpu, externalCommandBytes,
		sceneInputStaged, vertexShaders, sceneInputFragments, targets, sampled,
		missingSceneInputPlan, NULL, &planDiagnostic) == Snapshot::kInvalidProof);
	assert(planDiagnostic == Snapshot::kStagedPlanDiagnosticSampledSnapshot);
	Resolver::RangeRecord badSceneInputRecords[5];
	memcpy(badSceneInputRecords, sceneInputRecords, sizeof(badSceneInputRecords));
	badSceneInputRecords[4].owner = MakeSampleOwner(targets[firstSceneDraw].Target().handle,
		inputAddress, inputBytes, targets[firstSceneDraw].Target().allocationBase,
		targets[firstSceneDraw].Target().allocationBytes);
	Resolver::Output badSceneInputOutput = sceneInputOutput;
	badSceneInputOutput.records = badSceneInputRecords;
	Snapshot::SampledResourceView badSceneInputView = {&sceneInput,
		&badSceneInputOutput, sceneInputStaging, sizeof(sceneInputStaging)};
	Snapshot::StagedDrawPlan aliasedSceneInputPlan = {};
	assert(Snapshot::PlanStagedTwoPassDraw(commandGpu, externalCommandBytes,
		sceneInputStaged, vertexShaders, sceneInputFragments, targets, sampled,
		aliasedSceneInputPlan, NULL, &planDiagnostic, NULL,
		&badSceneInputView) == Snapshot::kInvalidProof);

	source.plan = &plan;
	source.staged = &staged;
	source.targets = targets;
	Snapshot::StagedDrawPlan recheck = {};
	static uint8_t ownerBytes[2 * 1024 * 1024] __attribute__((aligned(4096)));
	memset(ownerBytes, 0, sizeof(ownerBytes));
	Snapshot::OwnerImage image = {};
	// The client command may change after the immutable snapshot is captured.
	clientCommand[32] ^= UINT32_C(0x100);
	assert(memcmp(clientCommand, frozenCommand, commandBytes) != 0);
	const auto buildResult = Snapshot::BuildStagedTwoPassDraw(frozenCommand, staged,
		vertexShaders, fragmentShaders, targets, sampled, plan, recheck, 71,
		UINT64_C(0x80000000), ownerBytes, sizeof(ownerBytes),
		CopyTwoPassBuildRange, RevalidateTwoPassOwnerImage, &source, image);
	if (buildResult != Snapshot::kSuccess)
		fprintf(stderr, "two-pass build failed: %d; revalidated=%d commandCopy=%d\n",
			buildResult, source.revalidated, source.sawCommandCopy);
	assert(buildResult == Snapshot::kSuccess);
	assert(!source.sawCommandCopy && source.revalidated
		&& image.commandBytes == commandBytes
		&& memcmp(ownerBytes, frozenCommand, commandBytes) != 0
		&& image.lifetimeToken == 71);

	Analyzer::StagedDrawAnalysis verified = {};
	const Analyzer::BatchView ownerView = {image.gpuBase,
		(const uint32_t*)image.cpuBase, image.commandBytes};
	assert(Analyzer::AnalyzeStagedTwoPassDraw(ownerView, CheckTwoPassOwnerRange,
		&image, source.workspace, verified, NULL,
		Analyzer::RenderStageState::kBtpAlignment32Byte, NULL, NULL,
		image.resources[plan.scratch - 1].ownerGpu) == Analyzer::Success);
	assert(Snapshot::ValidateStagedTwoPassRelocations(image, plan, staged, verified, targets));
	if (inheritScissor) {
		const auto& scene = verified.operations[1].dynamicState.references[scissor];
		const auto& present = verified.operations[3].dynamicState.references[scissor];
		assert(scene.location.valid && present.location.valid
			&& scene.location.dwordOffset == present.location.dwordOffset
			&& scene.address == present.address
			&& present.address != staged.operations[3].dynamicState.references[scissor].address);
		return;
	}
	assert(inputBytes <= sizeof(source.externalSample));
	source.externalSampleAddress = inputAddress;
	source.externalSampleBytes = inputBytes;
	for (size_t i = 0; i < inputBytes; ++i)
		source.externalSample[i] = (uint8_t)((i * 29 + 0x37) & 0xff);
	source.fragmentBytes[firstSceneDraw] = sceneInputFragment;
	source.fragmentByteCount[firstSceneDraw] = sizeof(sceneInputFragment);
	source.plan = &sceneInputPlan;
	source.staged = &sceneInputStaged;
	source.commandBytes = externalCommandBytes;
	source.workspace = externalWorkspace;
	source.revalidated = false;
	source.sawCommandCopy = false;
	static uint8_t externalOwnerBytes[2 * 1024 * 1024]
		__attribute__((aligned(4096)));
	memset(externalOwnerBytes, 0, sizeof(externalOwnerBytes));
	Snapshot::StagedDrawPlan externalRecheck = {};
	Snapshot::OwnerImage externalImage = {};
	const auto externalBuild = Snapshot::BuildStagedTwoPassDraw(externalCommand,
		sceneInputStaged, vertexShaders, sceneInputFragments, targets, sampled,
		sceneInputPlan, externalRecheck, 72, UINT64_C(0x81000000),
		externalOwnerBytes, sizeof(externalOwnerBytes), CopyTwoPassBuildRange,
		RevalidateTwoPassOwnerImage, &source, externalImage, NULL, NULL, NULL,
		&sceneInputView);
	assert(externalBuild == Snapshot::kSuccess && source.revalidated
		&& !source.sawCommandCopy);
	Snapshot::ResourceRange& externalImageResource =
		externalImage.resources[sceneInputPlan.sceneInputTexture - 1];
	assert(externalImageResource.sourceGpu == inputAddress
		&& externalImageResource.sourceBytes == inputBytes
		&& memcmp(externalImageResource.ownerCpu, source.externalSample,
			inputBytes) == 0);
	((uint8_t*)externalImageResource.ownerCpu)[0] ^= 0x80;
	assert(!RevalidateTwoPassOwnerImage(&source, externalImage,
		(const uint32_t*)externalImage.cpuBase, externalImage.commandBytes));
	((uint8_t*)externalImageResource.ownerCpu)[0] ^= 0x80;
	assert(RevalidateTwoPassOwnerImage(&source, externalImage,
		(const uint32_t*)externalImage.cpuBase, externalImage.commandBytes));
	source.plan = &plan;
	source.staged = &staged;
	source.commandBytes = commandBytes;
	source.workspace = {};
	source.externalSampleBytes = 0;
	source.fragmentBytes[firstSceneDraw] = memory.fragmentShader;
	source.fragmentByteCount[firstSceneDraw] = sizeof(memory.fragmentShader);
	source.sawCommandCopy = false;

	bool foundPadding = false;
	for (size_t i = 0; i < plan.spanCount; ++i) {
		const auto& span = plan.spans[i];
		if (span.kind != Snapshot::kOwnerPadding)
			continue;
		foundPadding = true;
		assert(!span.gpuWrites && span.sourceGpu == 0 && span.sourceBytes == 0
			&& span.imageOffset + span.mappingBytes == plan.spans[plan.attachment].imageOffset
			&& span.mappingBytes != 0);
		uint8_t* padding = (uint8_t*)image.cpuBase + span.imageOffset;
		for (size_t byte = 0; byte < span.mappingBytes; ++byte)
			assert(padding[byte] == 0);
		padding[span.mappingBytes / 2] = 1;
		assert(!Snapshot::ValidateStagedTwoPassRelocations(image, plan, staged,
			verified, targets));
		padding[span.mappingBytes / 2] = 0;
	}
	assert(foundPadding);
	++verified.operations[1].vertexUrbEntryBytes;
	assert(!Snapshot::ValidateStagedTwoPassRelocations(image, plan, staged, verified, targets));
	--verified.operations[1].vertexUrbEntryBytes;
	verified.cpsSync.valid = !verified.cpsSync.valid;
	assert(!Snapshot::ValidateStagedTwoPassRelocations(image, plan, staged, verified, targets));
	verified.cpsSync = staged.cpsSync;
	auto wrongImage = image;
	wrongImage.commandBytes -= sizeof(uint32_t);
	assert(!Snapshot::ValidateStagedTwoPassRelocations(wrongImage, plan, staged, verified, targets));
	wrongImage = image;
	wrongImage.resources[plan.attachment - 1].ownerCpu = image.resources[plan.readback - 1].ownerCpu;
	assert(!Snapshot::ValidateStagedTwoPassRelocations(wrongImage, plan, staged, verified, targets));
	// Insert the analyzer's qualified constant coarse-pixel state immediately
	// before the first triangle. The owner heap must keep its 16 entries apart
	// from push constants, sampler state, and other dynamic state.
	const uint32_t cpsPackets[] = {0x7a000004, 0x00020000, 0, 0, 0, 0, 0x78220000, 0xe00};
	uint32_t cpsCommand[sizeof(frozenCommand) / sizeof(uint32_t) + 8];
	const size_t firstTriangleWord = staged.operations[1].sourceLocations.primitivePacket.dwordOffset;
	memcpy(cpsCommand, frozenCommand, firstTriangleWord * sizeof(uint32_t));
	memcpy(cpsCommand + firstTriangleWord, cpsPackets, sizeof(cpsPackets));
	memcpy(cpsCommand + firstTriangleWord + 8, frozenCommand + firstTriangleWord,
		commandBytes - firstTriangleWord * sizeof(uint32_t));
	const Analyzer::BatchView cpsView = {commandGpu, cpsCommand, sizeof(cpsCommand)};
	Analyzer::StagedDrawAnalysis cpsStaged = {};
	assert(Analyzer::AnalyzeStagedTwoPassDraw(cpsView, AllowTwoPassFixtureRanges, NULL,
		workspace, cpsStaged, NULL, Analyzer::RenderStageState::kBtpAlignment32Byte,
		NULL, NULL, scratchGpu) == Analyzer::Success);
	assert(cpsStaged.cpsPointer.valid);
	Snapshot::StagedDrawPlan cpsPlan = {};
	assert(Snapshot::PlanStagedTwoPassDraw(commandGpu, sizeof(cpsCommand), cpsStaged,
		vertexShaders, fragmentShaders, targets, sampled, cpsPlan) == Snapshot::kSuccess);
	assert(cpsPlan.cpsOffset >= plan.spans[plan.dynamicHeap].logicalBytes);
	source.plan = &cpsPlan;
	source.staged = &cpsStaged;
	source.commandBytes = sizeof(cpsCommand);
	Snapshot::OwnerImage cpsImage = {};
	assert(Snapshot::BuildStagedTwoPassDraw(cpsCommand, cpsStaged, vertexShaders,
		fragmentShaders, targets, sampled, cpsPlan, recheck, 72, UINT64_C(0x80000000),
		ownerBytes, sizeof(ownerBytes), CopyTwoPassBuildRange, RevalidateTwoPassOwnerImage,
		&source, cpsImage) == Snapshot::kSuccess);
	uint8_t* cpsBytes = (uint8_t*)cpsImage.resources[cpsPlan.dynamicHeap - 1].ownerCpu
		+ cpsPlan.cpsOffset;
	assert(IntelN100Gen12CpsGroup::Validate(cpsBytes, IntelN100Gen12CpsGroup::kGroupBytes));
	cpsBytes[0] ^= 1;
	assert(!RevalidateTwoPassOwnerImage(&source, cpsImage, (const uint32_t*)cpsImage.cpuBase,
		cpsImage.commandBytes));
	source.plan = &plan;
	source.staged = &staged;
	source.commandBytes = commandBytes;

	auto invalidFirstPass = staged;
	invalidFirstPass.operations[0].rectangleClear = false;
	planDiagnostic = Snapshot::kStagedPlanDiagnosticNone;
	Snapshot::StagedDrawPlan rejectedPlan = {};
	assert(Snapshot::PlanStagedTwoPassDraw(commandGpu, commandBytes,
		invalidFirstPass, vertexShaders, fragmentShaders, targets, sampled,
		rejectedPlan, NULL, &planDiagnostic) == Snapshot::kInvalidProof);
	assert(planDiagnostic == Snapshot::kStagedPlanDiagnosticOperationState);
	auto invalidSecondPass = staged;
	invalidSecondPass.operations[2].captured = false;
	assert(Snapshot::PlanStagedTwoPassDraw(commandGpu, commandBytes,
		invalidSecondPass, vertexShaders, fragmentShaders, targets, sampled,
		rejectedPlan) == Snapshot::kInvalidProof);
	auto overlappingPush = staged;
	bool changedPush = false;
	for (size_t i = 0; i < overlappingPush.count && !changedPush; ++i) {
		for (auto& push : overlappingPush.operations[i].pushConstants) {
			if (!push.valid || changedPush)
				continue;
			for (size_t active = 0; active < Policy::kSlotCount && !changedPush; ++active) {
				const auto range = push.packet.ranges[active];
				if (range.bytes == 0)
					continue;
				for (auto& unused : push.packet.ranges) {
					if (unused.bytes == 0) {
						unused = {range.address, range.bytes + 32};
						changedPush = true;
						break;
					}
				}
			}
		}
	}
	assert(changedPush && Snapshot::PlanStagedTwoPassDraw(commandGpu, commandBytes,
		overlappingPush, vertexShaders, fragmentShaders, targets, sampled, rejectedPlan)
			== Snapshot::kInvalidRange);
	Validator::Metadata wrongOwnerTargets[Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {targets[0], targets[1],
		targets[0], targets[3]};
	assert(Snapshot::PlanStagedTwoPassDraw(commandGpu, commandBytes, staged,
		vertexShaders, fragmentShaders, wrongOwnerTargets, sampled,
		rejectedPlan) == Snapshot::kInvalidProof);

	Snapshot::ShaderSpan invalidShader[Analyzer::StagedDrawAnalysis::kMaxOperationCount];
	memcpy(invalidShader, fragmentShaders, sizeof(invalidShader));
	invalidShader[1].effects = NULL;
	planDiagnostic = Snapshot::kStagedPlanDiagnosticNone;
	assert(Snapshot::PlanStagedTwoPassDraw(commandGpu, commandBytes, staged,
		vertexShaders, invalidShader, targets, sampled, rejectedPlan, NULL,
		&planDiagnostic) == Snapshot::kInvalidProof);
	assert(planDiagnostic == Snapshot::kStagedPlanDiagnosticShaderOperation);

	auto aliasedDynamicState = staged;
	bool madeDynamicAlias = false;
	for (size_t operation = 0; operation < aliasedDynamicState.count && !madeDynamicAlias;
		++operation) {
		for (size_t first = 0; first < Snapshot::DrawDynamicPolicy::kCount && !madeDynamicAlias;
			++first) {
			const auto& firstReference = aliasedDynamicState.operations[operation]
				.dynamicState.references[first];
			if (!firstReference.location.valid)
				continue;
			for (size_t second = first + 1;
				second < Snapshot::DrawDynamicPolicy::kCount && !madeDynamicAlias;
				++second) {
				auto& secondReference = aliasedDynamicState.operations[operation]
					.dynamicState.references[second];
				if (!secondReference.location.valid
					|| firstReference.address == secondReference.address
					|| Snapshot::DrawDynamicPolicy::Describe((Snapshot::DrawDynamicPolicy::Kind)first).bytes
						!= Snapshot::DrawDynamicPolicy::Describe((Snapshot::DrawDynamicPolicy::Kind)second).bytes)
					continue;
				secondReference.address = firstReference.address;
				madeDynamicAlias = true;
			}
		}
	}
	assert(madeDynamicAlias);
	planDiagnostic = Snapshot::kStagedPlanDiagnosticNone;
	assert(Snapshot::PlanStagedTwoPassDraw(commandGpu, commandBytes,
		aliasedDynamicState, vertexShaders, fragmentShaders, targets, sampled,
		rejectedPlan, NULL, &planDiagnostic) == Snapshot::kInvalidProof);
	assert(planDiagnostic == Snapshot::kStagedPlanDiagnosticDynamicOverlap);

	bool madeOverlap = false;
	auto overlappingSources = staged;
	for (size_t operation = 0; operation < overlappingSources.count && !madeOverlap;
		++operation) {
		for (size_t kind = 0; kind < Snapshot::DrawDynamicPolicy::kCount && !madeOverlap;
			++kind) {
			const auto& dynamic = overlappingSources.operations[operation]
				.dynamicState.references[kind];
			if (!dynamic.location.valid)
				continue;
			for (size_t other = 0; other < overlappingSources.count && !madeOverlap; ++other) {
				for (size_t stage = 0; stage < 2 && !madeOverlap; ++stage) {
					auto& push = overlappingSources.operations[other].pushConstants[stage];
					if (!push.valid)
						continue;
					for (size_t slot = 0; slot < Analyzer::PushConstantPolicy::kSlotCount;
						++slot) {
						auto& range = push.packet.ranges[slot];
						if (range.bytes != 0) {
							range.address = dynamic.address;
							madeOverlap = true;
							break;
						}
					}
				}
			}
		}
	}
	assert(madeOverlap);
	assert(Snapshot::PlanStagedTwoPassDraw(commandGpu, commandBytes,
		overlappingSources, vertexShaders, fragmentShaders, targets, sampled,
		rejectedPlan) == Snapshot::kInvalidRange);

	uint8_t corruptedSampleStaging[sizeof(sampleStaging)];
	memcpy(corruptedSampleStaging, sampleStaging, sizeof(sampleStaging));
	WriteDword(corruptedSampleStaging + 4 + 32, UINT32_C(0x40001000));
	Snapshot::SampledResourceView corruptedSampled = sampled;
	corruptedSampled.staging = corruptedSampleStaging;
	planDiagnostic = Snapshot::kStagedPlanDiagnosticNone;
	assert(Snapshot::PlanStagedTwoPassDraw(commandGpu, commandBytes, staged,
		vertexShaders, fragmentShaders, targets, corruptedSampled, rejectedPlan, NULL,
		&planDiagnostic)
		== Snapshot::kInvalidProof);
	assert(planDiagnostic == Snapshot::kStagedPlanDiagnosticInputShape);

	Resolver::StageInput invalidSampledShader = *sampled.input;
	invalidSampledShader.shader.analysis = NULL;
	Snapshot::SampledResourceView invalidSampledShaderView = sampled;
	invalidSampledShaderView.input = &invalidSampledShader;
	planDiagnostic = Snapshot::kStagedPlanDiagnosticNone;
	assert(Snapshot::PlanStagedTwoPassDraw(commandGpu, commandBytes, staged,
		vertexShaders, fragmentShaders, targets, invalidSampledShaderView,
		rejectedPlan, NULL, &planDiagnostic) == Snapshot::kInvalidProof);
	assert(planDiagnostic == Snapshot::kStagedPlanDiagnosticSampledShaderStage);

	Resolver::RangeRecord changedRecords[Resolver::kMaxRangeRecords];
	Resolver::SampledPair changedPairs[Resolver::kMaxSampledPairs];
	memcpy(changedPairs, sampled.output->pairs,
		sampled.output->pairCount * sizeof(changedPairs[0]));
	Resolver::Output changedOutput = *sampled.output;
	changedOutput.pairs = changedPairs;
	changedPairs[0].bindingTableEntryRecord = changedPairs[0].samplerStateRecord;
	Snapshot::SampledResourceView changedTableView = sampled;
	changedTableView.output = &changedOutput;
	planDiagnostic = Snapshot::kStagedPlanDiagnosticNone;
	assert(Snapshot::PlanStagedTwoPassDraw(commandGpu, commandBytes, staged,
		vertexShaders, fragmentShaders, targets, changedTableView, rejectedPlan,
		NULL, &planDiagnostic) == Snapshot::kInvalidProof);
	assert(planDiagnostic == Snapshot::kStagedPlanDiagnosticSampledTableSurface);

	memcpy(changedRecords, sampled.output->records,
		sampled.output->recordCount * sizeof(changedRecords[0]));
	changedOutput = *sampled.output;
	changedOutput.records = changedRecords;
	const uint16_t rangeRecord = changedOutput.pairs[0].samplerStateRecord;
	changedRecords[rangeRecord].owner.requestedBytes++;
	Snapshot::SampledResourceView changedPayloadView = sampled;
	changedPayloadView.output = &changedOutput;
	planDiagnostic = Snapshot::kStagedPlanDiagnosticNone;
	assert(Snapshot::PlanStagedTwoPassDraw(commandGpu, commandBytes, staged,
		vertexShaders, fragmentShaders, targets, changedPayloadView, rejectedPlan,
		NULL, &planDiagnostic) == Snapshot::kInvalidProof);
	assert(planDiagnostic == Snapshot::kStagedPlanDiagnosticSampledPayloadRange);

	memcpy(changedRecords, sampled.output->records,
		sampled.output->recordCount * sizeof(changedRecords[0]));
	memcpy(changedPairs, sampled.output->pairs,
		sampled.output->pairCount * sizeof(changedPairs[0]));
	changedOutput = *sampled.output;
	changedOutput.records = changedRecords;
	changedOutput.pairs = changedPairs;
	changedPairs[0].samplerStateRecord = changedPairs[0].borderStateRecord;
	Snapshot::SampledResourceView changedSamplerView = sampled;
	changedSamplerView.output = &changedOutput;
	planDiagnostic = Snapshot::kStagedPlanDiagnosticNone;
	assert(Snapshot::PlanStagedTwoPassDraw(commandGpu, commandBytes, staged,
		vertexShaders, fragmentShaders, targets, changedSamplerView, rejectedPlan,
		NULL, &planDiagnostic) == Snapshot::kInvalidProof);
	assert(planDiagnostic == Snapshot::kStagedPlanDiagnosticSampledSamplerBorder);

	assert(plan.imageMappingBytes > 4096);
	static uint8_t truncatedOwner[2 * 1024 * 1024] __attribute__((aligned(4096)));
	memset(truncatedOwner, 0x5a, sizeof(truncatedOwner));
	Snapshot::OwnerImage truncatedImage = {};
	Snapshot::StagedDrawPlan truncatedRecheck = {};
	assert(Snapshot::BuildStagedTwoPassDraw(frozenCommand, staged,
		vertexShaders, fragmentShaders, targets, sampled, plan, truncatedRecheck,
		71, UINT64_C(0x81000000), truncatedOwner, plan.imageMappingBytes - 4096,
		CopyTwoPassBuildRange, RevalidateTwoPassOwnerImage, &source,
		truncatedImage) == Snapshot::kInvalidArgument);
	assert(truncatedImage.cpuBase == NULL && truncatedImage.resourceCount == 0
		&& truncatedOwner[0] == 0x5a);

	static uint8_t failedOwner[2 * 1024 * 1024] __attribute__((aligned(4096)));
	Snapshot::OwnerImage failedImage = {};
	Snapshot::StagedDrawPlan failedRecheck = {};
	memset(failedOwner, 0xa5, sizeof(failedOwner));
	source.failCopy = true;
	source.failCopyAddress = source.fragmentAddress[3];
	assert(Snapshot::BuildStagedTwoPassDraw(frozenCommand, staged,
		vertexShaders, fragmentShaders, targets, sampled, plan, failedRecheck,
		71, UINT64_C(0x82000000), failedOwner, sizeof(failedOwner),
		CopyTwoPassBuildRange, RevalidateTwoPassOwnerImage, &source,
		failedImage) == Snapshot::kCopyFailed);
	source.failCopy = false;
	assert(failedImage.cpuBase == NULL && failedImage.resourceCount == 0
		&& failedImage.lifetimeToken == 0);
	for (size_t i = 0; i < plan.imageMappingBytes; ++i)
		assert(failedOwner[i] == 0);

	memset(failedOwner, 0xa5, sizeof(failedOwner));
	Snapshot::StagedDrawPlan disagreementRecheck = {};
	Snapshot::OwnerImage disagreementImage = {};
	source.forceAnalyzerDisagreement = true;
	source.revalidated = false;
	assert(Snapshot::BuildStagedTwoPassDraw(frozenCommand, staged,
		vertexShaders, fragmentShaders, targets, sampled, plan, disagreementRecheck,
		71, UINT64_C(0x83000000), failedOwner, sizeof(failedOwner),
		CopyTwoPassBuildRange, RevalidateTwoPassOwnerImage, &source,
		disagreementImage) == Snapshot::kRevalidationFailed);
	source.forceAnalyzerDisagreement = false;
	assert(!source.revalidated && disagreementImage.cpuBase == NULL
		&& disagreementImage.resourceCount == 0);
	for (size_t i = 0; i < plan.imageMappingBytes; ++i)
		assert(failedOwner[i] == 0);

	// A post-copy command mutation can remain syntactically valid and pass the
	// analyzer while changing SBE interpolation semantics. The owner-image
	// verifier must compare this decoded state to the frozen first analysis and
	// fail the whole build atomically.
	size_t interpolationPacket = staged.operations[3].sourceLocations
		.primitivePacket.dwordOffset;
	while (interpolationPacket != 0
		&& frozenCommand[interpolationPacket] != UINT32_C(0x781f0004))
		--interpolationPacket;
	assert(frozenCommand[interpolationPacket] == UINT32_C(0x781f0004));
	const size_t interpolationDword = interpolationPacket + 3;
	assert(frozenCommand[interpolationDword]
		== staged.operations[3].renderStages.sbe.constantInterpolationEnable);
	memset(failedOwner, 0xa5, sizeof(failedOwner));
	Snapshot::StagedDrawPlan interpolationRecheck = {};
	Snapshot::OwnerImage interpolationImage = {};
	source.corruptCommand = true;
	source.corruptCommandDword = interpolationDword;
	source.sawChangedInterpolation = false;
	source.revalidated = false;
	const auto interpolationResult = Snapshot::BuildStagedTwoPassDraw(frozenCommand,
		staged, vertexShaders, fragmentShaders, targets, sampled, plan,
		interpolationRecheck, 71, UINT64_C(0x85000000), failedOwner,
		sizeof(failedOwner), CopyTwoPassBuildRange, RevalidateTwoPassOwnerImage,
		&source, interpolationImage);
	source.corruptCommand = false;
	assert(interpolationResult == Snapshot::kRevalidationFailed
		&& source.sawChangedInterpolation && !source.revalidated
		&& interpolationImage.cpuBase == NULL && interpolationImage.resourceCount == 0);
	for (size_t i = 0; i < plan.imageMappingBytes; ++i)
		assert(failedOwner[i] == 0);

	memset(failedOwner, 0xa5, sizeof(failedOwner));
	Snapshot::StagedDrawPlan corruptRecheck = {};
	Snapshot::OwnerImage corruptImage = {};
	source.corruptCopy = true;
	source.corruptCopyAddress = source.fragmentAddress[3];
	assert(Snapshot::BuildStagedTwoPassDraw(frozenCommand, staged,
		vertexShaders, fragmentShaders, targets, sampled, plan, corruptRecheck,
		71, UINT64_C(0x84000000), failedOwner, sizeof(failedOwner),
		CopyTwoPassBuildRange, RevalidateTwoPassOwnerImage, &source,
		corruptImage) == Snapshot::kInvalidProof);
	source.corruptCopy = false;
	assert(corruptImage.cpuBase == NULL && corruptImage.resourceCount == 0);
	for (size_t i = 0; i < plan.imageMappingBytes; ++i)
		assert(failedOwner[i] == 0);
}

static void
TestRm006PrimitiveLocationComparison()
{
	using Locations = Analyzer::SourceLocations;
	using Site = Analyzer::SourceLocation;
	Site Locations::* fields[] = {&Locations::vfTopology, &Locations::primitivePacket,
		&Locations::primitiveControl, &Locations::primitiveVertexCount,
		&Locations::primitiveFirstVertex, &Locations::primitiveInstanceCount,
		&Locations::primitiveFirstInstance, &Locations::primitiveBaseVertex};
	for (auto field : fields) {
		Locations original = {}, copied = {};
		original.*field = copied.*field = {true, 0, 1252};
		auto& site = copied.*field;
		// Reproduce the compiler-dependent padding observed for operation 6.
		if (offsetof(Site, segmentIndex) > sizeof(bool))
			memset(reinterpret_cast<unsigned char*>(&site) + sizeof(bool), 0xa5,
				offsetof(Site, segmentIndex) - sizeof(bool));
		assert(Snapshot::SamePrimitiveLocations(original, copied));
		++site.dwordOffset;
		assert(!Snapshot::SamePrimitiveLocations(original, copied));
		--site.dwordOffset;
		++site.segmentIndex;
		assert(!Snapshot::SamePrimitiveLocations(original, copied));
		--site.segmentIndex;
		site.valid = false;
		assert(!Snapshot::SamePrimitiveLocations(original, copied));
	}
}

int
main()
{
	TestRm006PrimitiveLocationComparison();
	TestRm006FrozenRawPayloadLayoutAndRelocation();
	TestRm006RawPlanKeepsThreeOperationViewsDistinctAndLeaseBound();
	TestBuildsCompleteRelocatedOneDrawImage();
	TestTwoPassStagingCannotUseTheSingleTargetOwnerPlan();
	TestTwoPassWorkloadCannotUseTheSingleRenderTargetPlan();
	TestCtsTriangleListPlansOnePrivateAttachment();
	TestTwoPassSynchronizationSitesFollowOperationOrder();
	TestTwoPassSurfaceDescriptorsFollowOperationTables();
	TestBuildsSampledVertexStateIntoBoundedOwnerImage();
	TestInheritedPacketRelocations();
	TestPatchesOnlyAlignedSamplerPointerAndDynamicHeapSizeFields();
	TestTwoPassBuilderRejectsMissingFrozenCommandAtomically();
	TestBuildsCapturedTwoPassOwnerImageFromFrozenCommand(false);
	TestBuildsCapturedTwoPassOwnerImageFromFrozenCommand(true);
	TestBuildsCapturedTwoPassOwnerImageFromFrozenCommand(false, true);
	TestBuildsCapturedTwoPassOwnerImageFromFrozenCommand(false, false, true);
	return 0;
}
