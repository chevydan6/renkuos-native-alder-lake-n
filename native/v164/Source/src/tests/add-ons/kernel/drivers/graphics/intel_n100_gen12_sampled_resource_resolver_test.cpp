// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <IntelN100Gen12SampledResourceResolver.h>

using Resolver = IntelN100Gen12SampledResourceResolver;
using Surface = IntelN100Gen12SampledSurfaceState;
using Sampler = IntelN100Gen12SamplerState;
using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;

struct FakeBo {
	uint64_t handle;
	uint64_t base;
	size_t bytes;
	uint8_t* memory;
};

struct FakeOwner {
	FakeBo bos[3];
	size_t boCount;
	unsigned copyCalls;
	unsigned resolveCalls;
	bool failCopyAfterPartial;
	bool corruptOwner;
	bool corruptResolve;
	bool clientOwned;
	uint64_t mutateAfterCopyAddress;
	bool mutatedSource;
	uint64_t imageAddress;
};

static void
WriteDword(uint8_t* bytes, unsigned index, uint32_t value)
{
	const unsigned offset = index * 4;
	bytes[offset] = (uint8_t)value;
	bytes[offset + 1] = (uint8_t)(value >> 8);
	bytes[offset + 2] = (uint8_t)(value >> 16);
	bytes[offset + 3] = (uint8_t)(value >> 24);
}

static Surface::SurfaceState
MakeSurface(uint64_t address)
{
	Surface::SurfaceState state = {};
	state.format = Surface::kFormatR8G8B8A8Unorm;
	state.surfaceType = Surface::kSurfaceType2D;
	state.tileMode = Surface::kTileYMajor;
	state.horizontalAlignmentPixels = 8;
	state.verticalAlignmentRows = 4;
	state.surfaceArrayEnabled = true;
	state.width = 16;
	state.height = 16;
	state.rowPitchBytes = 128;
	state.qPitch = 4;
	state.sampleCount = 1;
	state.mipLevelCount = 1;
	state.viewMipLevels = 1;
	state.mipTailStartLevel = 1;
	state.mocs = Surface::kInternalTextureMocs;
	state.unormPathInColorPipe = true;
	state.shaderChannelRed = 4;
	state.shaderChannelGreen = 5;
	state.shaderChannelBlue = 6;
	state.shaderChannelAlpha = 7;
	state.auxiliaryMode = Surface::kAuxNone;
	state.baseAddress = address;
	return state;
}

static void
EncodeSurface(const Surface::SurfaceState& state, uint8_t* bytes)
{
	memset(bytes, 0, Surface::kRenderSurfaceStateBytes);
	const uint32_t horizontalEncoding =
		state.horizontalAlignmentPixels == 4 ? 1 : 2;
	const uint32_t d0 = (uint32_t)state.tileMode << 12
		| horizontalEncoding << 14 | UINT32_C(1) << 16
		| (uint32_t)state.format << 18
		| (state.surfaceArrayEnabled ? UINT32_C(1) << 28 : 0)
		| (uint32_t)state.surfaceType << 29;
	const uint32_t d1 = state.qPitch | (uint32_t)state.mocs << 24
		| (state.unormPathInColorPipe ? UINT32_C(1) << 31 : 0);
	const uint32_t d2 = (state.width - 1) | ((state.height - 1) << 16);
	const uint32_t d3 = state.rowPitchBytes - 1;
	const uint32_t d5 = (uint32_t)state.mipTailStartLevel << 8;
	const uint32_t d7 = (uint32_t)state.shaderChannelAlpha << 16
		| (uint32_t)state.shaderChannelBlue << 19
		| (uint32_t)state.shaderChannelGreen << 22
		| (uint32_t)state.shaderChannelRed << 25;
	WriteDword(bytes, 0, d0);
	WriteDword(bytes, 1, d1);
	WriteDword(bytes, 2, d2);
	WriteDword(bytes, 3, d3);
	WriteDword(bytes, 5, d5);
	WriteDword(bytes, 7, d7);
	WriteDword(bytes, 8, (uint32_t)state.baseAddress);
	WriteDword(bytes, 9, (uint32_t)(state.baseAddress >> 32));
}

static Sampler::SamplerState
MakeSampler(uint32_t borderOffset)
{
	Sampler::SamplerState state = {};
	state.minFilter = Sampler::kFilterNearest;
	state.magFilter = Sampler::kFilterNearest;
	state.mipFilter = Sampler::kMipFilterNearest;
	state.addressU = Sampler::kAddressWrap;
	state.addressV = Sampler::kAddressClamp;
	state.addressW = Sampler::kAddressMirrorOnce;
	state.lodPreClampMode = Sampler::kLodPreClampOgl;
	state.cpsLodCompensationEnabled = true;
	state.borderColorOffset = borderOffset;
	return state;
}

static void
EncodeSampler(const Sampler::SamplerState& state, uint8_t* bytes)
{
	const uint32_t d0 = (uint32_t)state.minFilter << 14
		| (uint32_t)state.magFilter << 17
		| (uint32_t)state.mipFilter << 20
		| (uint32_t)state.lodPreClampMode << 27
		| (state.cpsLodCompensationEnabled ? UINT32_C(1) << 30 : 0);
	const uint32_t d1 = (uint32_t)state.maxLodU4_8 << 8
		| (uint32_t)state.minLodU4_8 << 20;
	const uint32_t d2 = state.borderColorOffset;
	const uint32_t d3 = (uint32_t)state.addressW
		| (uint32_t)state.addressV << 3
		| (uint32_t)state.addressU << 6;
	WriteDword(bytes, 0, d0);
	WriteDword(bytes, 1, d1);
	WriteDword(bytes, 2, d2);
	WriteDword(bytes, 3, d3);
}

static bool
FindBo(FakeOwner* owner, uint64_t address, size_t bytes, FakeBo*& bo)
{
	for (size_t i = 0; i < owner->boCount; ++i) {
		FakeBo& candidate = owner->bos[i];
		if (address >= candidate.base
			&& address - candidate.base <= candidate.bytes
			&& bytes <= candidate.bytes - (size_t)(address - candidate.base)) {
			bo = &candidate;
			return true;
		}
	}
	return false;
}

static Resolver::OwnerRange
MakeOwnerRange(const FakeBo& bo, uint64_t address, size_t bytes)
{
	Resolver::OwnerRange range = {};
	range.handle = bo.handle;
	range.clientOwned = true;
	range.allocationBase = bo.base;
	range.allocationBytes = bo.bytes;
	range.requestedAddress = address;
	range.requestedBytes = bytes;
	range.offset = address - bo.base;
	return range;
}

static bool
CopyState(void* context, uint64_t address, size_t bytes, void* destination,
	Resolver::OwnerRange& range)
{
	FakeOwner* owner = static_cast<FakeOwner*>(context);
	owner->copyCalls++;
	FakeBo* bo = NULL;
	if (destination == NULL || !FindBo(owner, address, bytes, bo))
		return false;
	if (owner->failCopyAfterPartial) {
		memcpy(destination, bo->memory + (size_t)(address - bo->base),
			bytes > 1 ? bytes / 2 : bytes);
		return false;
	}
	memcpy(destination, bo->memory + (size_t)(address - bo->base), bytes);
	range = MakeOwnerRange(*bo, address, bytes);
	range.clientOwned = owner->clientOwned;
	if (address == owner->mutateAfterCopyAddress) {
		memset(bo->memory + (size_t)(address - bo->base), 0xff, bytes);
		owner->mutatedSource = true;
	}
	if (owner->corruptOwner)
		range.offset++;
	return true;
}

static bool
ResolveRead(void* context, uint64_t address, size_t bytes,
	Resolver::OwnerRange& range)
{
	FakeOwner* owner = static_cast<FakeOwner*>(context);
	owner->resolveCalls++;
	FakeBo* bo = NULL;
	if (!FindBo(owner, address, bytes, bo))
		return false;
	range = MakeOwnerRange(*bo, address, bytes);
	range.clientOwned = owner->clientOwned;
	if (owner->corruptResolve)
		range.allocationBytes = range.offset + bytes - 1;
	return true;
}

static void
SetShaderAnalysis(ShaderPolicy::Analysis& analysis, unsigned bti,
	uint16_t samplerMask)
{
	analysis = {};
	analysis.stage = ShaderPolicy::kFragmentStage;
	analysis.instructionCount = 1;
	analysis.samplerSendCount = 1;
	analysis.samplerIndexMask = samplerMask;
	analysis.samplerIndexMaskByBindingTable[bti] = samplerMask;
	analysis.uniquePairCount = 1;
	analysis.bindingTableCount = 1;
}

static Resolver::StageInput
MakeStageInput(ShaderPolicy::Analysis& analysis, uint64_t imageAddress)
{
	Resolver::StageInput input = {};
	input.stage = Resolver::kFragmentStage;
	input.stageActive = true;
	input.shader.analysis = &analysis;
	input.shader.stage = Resolver::kFragmentStage;
	input.shader.commandKernelStart = UINT64_C(0x510000);
	input.shader.metadataKernelStart = UINT64_C(0x510000);
	input.shader.programBytes = 16;
	input.shader.hasExactTrustedSpan = true;
	input.surfaceStateBaseKnown = true;
	input.surfaceStateBase = UINT64_C(0x300000);
	input.dynamicStateBaseKnown = true;
	input.dynamicStateBase = UINT64_C(0x200000);
	input.dynamicStateSizeKnown = true;
	input.dynamicStateBytes = 4096;
	input.bindingTablePointerKnown = true;
	input.bindingTablePointerOffset = 0x100;
	input.bindingTableEntryCountKnown = true;
	input.bindingTableEntryCount = 8;
	input.samplerPointerKnown = true;
	input.samplerPointerOffset = 0x200;
	input.samplerCountBucketKnown = true;
	input.samplerCountBucket = 0; // Valid ANV prefetch encoding; not a length.
	input.btpAlignmentBytes = 32;
	(void)imageAddress;
	return input;
}

static void
InitOutput(Resolver::Output& output, Resolver::SampledPair* pairs,
	size_t pairCapacity, Resolver::RangeRecord* records, size_t recordCapacity)
{
	output = {};
	output.pairs = pairs;
	output.pairCapacity = pairCapacity;
	output.records = records;
	output.recordCapacity = recordCapacity;
}

static void
SetUpValidOwner(FakeOwner& owner, uint8_t* descriptor, size_t descriptorBytes,
	uint8_t* dynamic, size_t dynamicBytes, uint8_t* image, size_t imageBytes)
{
	owner = {};
	owner.bos[0] = {1, UINT64_C(0x300000), descriptorBytes, descriptor};
	owner.bos[1] = {2, UINT64_C(0x200000), dynamicBytes, dynamic};
	owner.bos[2] = {3, UINT64_C(0x400000), imageBytes, image};
	owner.boCount = 3;
	owner.clientOwned = true;
	owner.imageAddress = UINT64_C(0x400000);
}

static void
TestUnseenDescriptorResolvesAcrossSeparateOwnerBosWithZeroPrefetchBucket()
{
	uint8_t descriptor[4096] = {};
	uint8_t dynamic[4096] = {};
	uint8_t image[8192] = {};
	const uint64_t imageAddress = UINT64_C(0x400000);
	const uint64_t surfaceStateAddress = UINT64_C(0x300400);
	WriteDword(descriptor + 0x100, 2, 0x400);
	Surface::SurfaceState surface = MakeSurface(imageAddress);
	EncodeSurface(surface, descriptor + 0x400);
	Sampler::SamplerState sampler = MakeSampler(64);
	EncodeSampler(sampler, dynamic + 0x200 + 3 * 16);
	memset(dynamic + 64, 0x5a, Sampler::kBorderColorStateBytes);

	FakeOwner owner;
	SetUpValidOwner(owner, descriptor, sizeof(descriptor), dynamic,
		sizeof(dynamic), image, sizeof(image));
	ShaderPolicy::Analysis analysis = {};
	SetShaderAnalysis(analysis, 2, 1U << 3);
	Resolver::StageInput input = MakeStageInput(analysis, imageAddress);
	Resolver::SampledPair pairs[Resolver::kMaxSampledPairs] = {};
	Resolver::RangeRecord records[Resolver::kMaxRangeRecords] = {};
	Resolver::Output output = {};
	InitOutput(output, pairs, Resolver::kMaxSampledPairs, records,
		Resolver::kMaxRangeRecords);
	uint8_t staging[16384];
	memset(staging, 0xa5, sizeof(staging));

	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kSuccess);
	assert(output.pairCount == 1);
	assert(output.recordCount == 5);
	assert(output.stageKnown && output.stage == Resolver::kFragmentStage);
	assert(output.shaderKernelStart == UINT64_C(0x510000)
		&& output.shaderProgramBytes == 16);
	assert(owner.copyCalls == 4);
	assert(owner.resolveCalls == 1);
	assert(pairs[0].bindingTableIndex == 2 && pairs[0].samplerIndex == 3);
	assert(records[pairs[0].imagePayloadRecord].kind
		== Resolver::kImagePayloadRange);
	assert(records[pairs[0].imagePayloadRecord].owner.handle == 3);
	assert(records[pairs[0].imagePayloadRecord].address == imageAddress);
	assert(records[pairs[0].imagePayloadRecord].byteCount == 4096);
	assert(records[pairs[0].imagePayloadRecord].stagingOffset
		== Resolver::kNoStagingOffset);
	assert(records[pairs[0].surfaceStateRecord].address == surfaceStateAddress);
	assert(output.stagedByteCount == 4 + 64 + 16 + 16);
}

static void
TestLoadLzAuthorizationRemainsOffWithoutFullCopyProof()
{
	FakeOwner owner = {};
	ShaderPolicy::Analysis analysis = {};
	SetShaderAnalysis(analysis, 2, 1U << 3);
	analysis.usesSamplerLoadLz = true;
	Resolver::StageInput input = MakeStageInput(analysis, UINT64_C(0x400000));
	Resolver::SampledPair pairs[Resolver::kMaxSampledPairs] = {};
	Resolver::RangeRecord records[Resolver::kMaxRangeRecords] = {};
	Resolver::Output output = {};
	InitOutput(output, pairs, Resolver::kMaxSampledPairs, records,
		Resolver::kMaxRangeRecords);
	uint8_t staging[16384];
	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kInvalidShaderAnalysis);
	assert(owner.copyCalls == 0 && owner.resolveCalls == 0);
}

static void
TestResolvesDistinctRgSurfaceAndLinearSamplerConfiguration()
{
	uint8_t descriptor[4096] = {};
	uint8_t dynamic[4096] = {};
	uint8_t image[8192] = {};
	const uint64_t imageAddress = UINT64_C(0x400000);
	const uint64_t surfaceStateAddress = UINT64_C(0x300800);
	WriteDword(descriptor + 0x100, 4, 0x800);
	Surface::SurfaceState surface = MakeSurface(imageAddress);
	surface.format = Surface::kFormatR8G8Unorm;
	surface.horizontalAlignmentPixels = 4;
	surface.width = 32;
	surface.height = 8;
	surface.rowPitchBytes = 128;
	surface.qPitch = 2;
	EncodeSurface(surface, descriptor + 0x800);
	Sampler::SamplerState sampler = MakeSampler(128);
	sampler.minFilter = Sampler::kFilterLinear;
	sampler.magFilter = Sampler::kFilterLinear;
	sampler.mipFilter = Sampler::kMipFilterLinear;
	sampler.addressU = Sampler::kAddressMirror;
	sampler.addressV = Sampler::kAddressWrap;
	sampler.addressW = Sampler::kAddressClamp;
	EncodeSampler(sampler, dynamic + 0x280 + 1 * 16);
	memset(dynamic + 128, 0x3c, Sampler::kBorderColorStateBytes);

	FakeOwner owner;
	SetUpValidOwner(owner, descriptor, sizeof(descriptor), dynamic,
		sizeof(dynamic), image, sizeof(image));
	ShaderPolicy::Analysis analysis = {};
	SetShaderAnalysis(analysis, 4, 1U << 1);
	Resolver::StageInput input = MakeStageInput(analysis, imageAddress);
	input.bindingTablePointerOffset = 0x100;
	input.bindingTableEntryCount = 8;
	input.samplerPointerOffset = 0x280;
	Resolver::SampledPair pairs[Resolver::kMaxSampledPairs] = {};
	Resolver::RangeRecord records[Resolver::kMaxRangeRecords] = {};
	Resolver::Output output = {};
	InitOutput(output, pairs, Resolver::kMaxSampledPairs, records,
		Resolver::kMaxRangeRecords);
	uint8_t staging[16384] = {};

	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kSuccess);
	assert(output.pairCount == 1 && output.recordCount == 5);
	assert(pairs[0].bindingTableIndex == 4 && pairs[0].samplerIndex == 1);
	assert(records[pairs[0].surfaceStateRecord].address == surfaceStateAddress);
	assert(records[pairs[0].imagePayloadRecord].address == imageAddress);
	Surface::SurfaceState decodedSurface = {};
	assert(Surface::Decode(staging
		+ records[pairs[0].surfaceStateRecord].stagingOffset,
		Surface::kRenderSurfaceStateBytes, decodedSurface));
	assert(decodedSurface.format == Surface::kFormatR8G8Unorm
		&& decodedSurface.width == 32 && decodedSurface.height == 8
		&& decodedSurface.qPitch == 2);
	Sampler::SamplerState decodedSampler = {};
	assert(Sampler::Decode(staging
		+ records[pairs[0].samplerStateRecord].stagingOffset,
		Sampler::kSamplerStateBytes, input.dynamicStateBytes, decodedSampler));
	assert(decodedSampler.minFilter == Sampler::kFilterLinear
		&& decodedSampler.mipFilter == Sampler::kMipFilterLinear
		&& decodedSampler.addressU == Sampler::kAddressMirror);
}

static void
TestAllowsSampledReadWithSeparatelyValidatedRenderTarget()
{
	uint8_t descriptor[4096] = {};
	uint8_t dynamic[4096] = {};
	uint8_t image[8192] = {};
	const uint64_t imageAddress = UINT64_C(0x400000);
	WriteDword(descriptor + 0x100, 2, 0x400);
	EncodeSurface(MakeSurface(imageAddress), descriptor + 0x400);
	EncodeSampler(MakeSampler(64), dynamic + 0x200 + 3 * 16);
	memset(dynamic + 64, 0x5a, Sampler::kBorderColorStateBytes);

	FakeOwner owner;
	SetUpValidOwner(owner, descriptor, sizeof(descriptor), dynamic,
		sizeof(dynamic), image, sizeof(image));
	ShaderPolicy::Analysis analysis = {};
	SetShaderAnalysis(analysis, 2, 1U << 3);
	analysis.instructionCount = 2;
	analysis.renderTargetWriteCount = 1;
	analysis.renderTargetBindingMask = UINT32_C(1) << 1;
	Resolver::StageInput input = MakeStageInput(analysis, imageAddress);
	input.validatedRenderTargetKnown = true;
	input.validatedRenderTargetBindingTableIndex = 1;
	input.validatedRenderTargetOwner = MakeOwnerRange(owner.bos[2],
		imageAddress + 4096, 4096);
	Resolver::SampledPair pairs[Resolver::kMaxSampledPairs] = {};
	Resolver::RangeRecord records[Resolver::kMaxRangeRecords] = {};
	Resolver::Output output = {};
	InitOutput(output, pairs, Resolver::kMaxSampledPairs, records,
		Resolver::kMaxRangeRecords);
	uint8_t staging[16384] = {};

	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kSuccess);
	assert(output.pairCount == 1 && pairs[0].bindingTableIndex == 2
		&& pairs[0].samplerIndex == 3);

	input.validatedRenderTargetOwner = {};
	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kInvalidOwnerRange);

	input.validatedRenderTargetOwner = MakeOwnerRange(owner.bos[2],
		imageAddress, 4096);
	memset(staging, 0xa5, sizeof(staging));
	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kAliasedImageAndRenderTarget);
	assert(output.pairCount == 0 && output.recordCount == 0
		&& output.stagedByteCount == 0);
	assert(records[0].byteCount == 0 && staging[0] == 0
		&& staging[99] == 0 && staging[100] == 0xa5);
}

static void
TestRejectsIncompleteOrMismatchedShaderAndClearsOutput()
{
	uint8_t descriptor[4096] = {};
	uint8_t dynamic[4096] = {};
	uint8_t image[4096] = {};
	FakeOwner owner;
	SetUpValidOwner(owner, descriptor, sizeof(descriptor), dynamic,
		sizeof(dynamic), image, sizeof(image));
	ShaderPolicy::Analysis analysis = {};
	SetShaderAnalysis(analysis, 2, 1U << 3);
	Resolver::StageInput input = MakeStageInput(analysis, UINT64_C(0x400000));
	input.shader.hasExactTrustedSpan = false;
	Resolver::SampledPair pairs[Resolver::kMaxSampledPairs];
	Resolver::RangeRecord records[Resolver::kMaxRangeRecords];
	memset(pairs, 0xa5, sizeof(pairs));
	memset(records, 0xa5, sizeof(records));
	Resolver::Output output = {};
	InitOutput(output, pairs, Resolver::kMaxSampledPairs, records,
		Resolver::kMaxRangeRecords);
	uint8_t staging[8192];
	memset(staging, 0xa5, sizeof(staging));
	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kIncompleteShaderSpan);
	assert(output.pairCount == 0 && output.recordCount == 0);
	assert(owner.copyCalls == 0 && owner.resolveCalls == 0);
	for (size_t i = 0; i < Resolver::kMaxSampledPairs; ++i)
		assert(pairs[i].bindingTableIndex == 0);
	for (size_t i = 0; i < Resolver::kMaxRangeRecords; ++i)
		assert(records[i].byteCount == 0);

	input.shader.hasExactTrustedSpan = true;
	input.shader.metadataKernelStart++;
	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kShaderStartMismatch);
	assert(owner.copyCalls == 0 && owner.resolveCalls == 0);

	input.shader.metadataKernelStart = input.shader.commandKernelStart;
	analysis.stage = ShaderPolicy::kVertexStage;
	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kShaderStageMismatch);
	assert(owner.copyCalls == 0 && owner.resolveCalls == 0);
	analysis.stage = ShaderPolicy::kFragmentStage;

	analysis.renderTargetWriteCount = 1;
	analysis.renderTargetBindingMask = 1;
	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kUnsupportedShaderEffect);
	assert(owner.copyCalls == 0 && owner.resolveCalls == 0);
}

static void
TestRejectsIndicesOutsideTypedSurfaceTableBeforeOwnerAccess()
{
	uint8_t descriptor[4096] = {};
	uint8_t dynamic[4096] = {};
	uint8_t image[4096] = {};
	FakeOwner owner;
	SetUpValidOwner(owner, descriptor, sizeof(descriptor), dynamic,
		sizeof(dynamic), image, sizeof(image));
	const unsigned unsupportedIndices[] = {240, 251};
	for (size_t i = 0; i < sizeof(unsupportedIndices)
			/ sizeof(unsupportedIndices[0]); i++) {
		ShaderPolicy::Analysis analysis = {};
		SetShaderAnalysis(analysis, unsupportedIndices[i], 1U << 3);
		Resolver::StageInput input = MakeStageInput(analysis,
			UINT64_C(0x400000));
		input.bindingTableEntryCount = 255;

		Resolver::SampledPair pairs[Resolver::kMaxSampledPairs];
		Resolver::RangeRecord records[Resolver::kMaxRangeRecords];
		Resolver::Output output = {};
		InitOutput(output, pairs, Resolver::kMaxSampledPairs, records,
			Resolver::kMaxRangeRecords);
		uint8_t staging[8192];
		memset(staging, 0xa5, sizeof(staging));
		assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner,
			staging, sizeof(staging), output) == Resolver::kInvalidDescriptor);
		assert(owner.copyCalls == 0 && owner.resolveCalls == 0);
		assert(output.pairCount == 0 && output.recordCount == 0);
	}
}

static void
TestFailureClearsPartialCopyAndAllOutputRecords()
{
	uint8_t descriptor[4096] = {};
	uint8_t dynamic[4096] = {};
	uint8_t image[4096] = {};
	FakeOwner owner;
	SetUpValidOwner(owner, descriptor, sizeof(descriptor), dynamic,
		sizeof(dynamic), image, sizeof(image));
	owner.failCopyAfterPartial = true;
	ShaderPolicy::Analysis analysis = {};
	SetShaderAnalysis(analysis, 2, 1U << 3);
	Resolver::StageInput input = MakeStageInput(analysis, UINT64_C(0x400000));
	Resolver::SampledPair pairs[Resolver::kMaxSampledPairs];
	Resolver::RangeRecord records[Resolver::kMaxRangeRecords];
	Resolver::Output output = {};
	InitOutput(output, pairs, Resolver::kMaxSampledPairs, records,
		Resolver::kMaxRangeRecords);
	uint8_t staging[8192];
	memset(staging, 0xa5, sizeof(staging));
	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kOwnerCopyFailed);
	assert(output.pairCount == 0 && output.recordCount == 0
		&& output.stagedByteCount == 0);
	for (size_t i = 0; i < Resolver::kMaxSampledPairs; ++i)
		assert(pairs[i].bindingTableIndex == 0);
	for (size_t i = 0; i < Resolver::kMaxRangeRecords; ++i)
		assert(records[i].byteCount == 0);
	assert(staging[0] == 0 && staging[1] == 0 && staging[2] == 0
		&& staging[3] == 0);
	assert(staging[4] == 0xa5);
}

static void
TestRejectsInconsistentOwnerIdentityAndOutputCapacity()
{
	uint8_t descriptor[4096] = {};
	uint8_t dynamic[4096] = {};
	uint8_t image[4096] = {};
	FakeOwner owner;
	SetUpValidOwner(owner, descriptor, sizeof(descriptor), dynamic,
		sizeof(dynamic), image, sizeof(image));
	owner.corruptOwner = true;
	ShaderPolicy::Analysis analysis = {};
	SetShaderAnalysis(analysis, 2, 1U << 3);
	Resolver::StageInput input = MakeStageInput(analysis, UINT64_C(0x400000));
	Resolver::SampledPair pairs[Resolver::kMaxSampledPairs];
	Resolver::RangeRecord records[Resolver::kMaxRangeRecords];
	Resolver::Output output = {};
	InitOutput(output, pairs, Resolver::kMaxSampledPairs, records,
		Resolver::kMaxRangeRecords);
	uint8_t staging[8192];
	memset(staging, 0xa5, sizeof(staging));
	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kInvalidOwnerRange);
	assert(output.pairCount == 0 && output.recordCount == 0);
	assert(staging[0] == 0 && staging[1] == 0 && staging[2] == 0
		&& staging[3] == 0);

	owner.corruptOwner = false;
	owner.clientOwned = false;
	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kInvalidOwnerRange);
	assert(output.pairCount == 0 && output.recordCount == 0);
	owner.clientOwned = true;
	InitOutput(output, pairs, 0, records, Resolver::kMaxRangeRecords);
	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kOutputCapacityExceeded);
	assert(owner.copyCalls == 2);

	owner.copyCalls = 0;
	InitOutput(output, pairs, Resolver::kMaxSampledPairs, records, 1);
	memset(staging, 0xa5, sizeof(staging));
	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kOutputCapacityExceeded);
	assert(owner.copyCalls == 1 && output.pairCount == 0
		&& output.recordCount == 0);
	assert(staging[0] == 0 && staging[3] == 0 && staging[4] == 0xa5);
}

static void
TestDeduplicatesSharedSurfaceAndReusesTheFirstCopiedBytes()
{
	uint8_t descriptor[4096] = {};
	uint8_t dynamic[4096] = {};
	uint8_t image[8192] = {};
	WriteDword(descriptor + 0x100, 2, 0x400);
	WriteDword(descriptor + 0x100, 4, 0x440);
	Surface::SurfaceState surface = MakeSurface(UINT64_C(0x400000));
	EncodeSurface(surface, descriptor + 0x400);
	EncodeSurface(surface, descriptor + 0x440);
	EncodeSampler(MakeSampler(64), dynamic + 0x200 + 3 * 16);
	EncodeSampler(MakeSampler(64), dynamic + 0x200 + 4 * 16);
	memset(dynamic + 64, 0x5a, Sampler::kBorderColorStateBytes);

	FakeOwner owner;
	SetUpValidOwner(owner, descriptor, sizeof(descriptor), dynamic,
		sizeof(dynamic), image, sizeof(image));
	owner.mutateAfterCopyAddress = UINT64_C(0x300400);
	ShaderPolicy::Analysis analysis = {};
	analysis.stage = ShaderPolicy::kFragmentStage;
	analysis.instructionCount = 3;
	analysis.samplerSendCount = 3;
	analysis.samplerIndexMask = (1U << 3) | (1U << 4);
	analysis.samplerIndexMaskByBindingTable[2] = (1U << 3) | (1U << 4);
	analysis.samplerIndexMaskByBindingTable[4] = 1U << 3;
	analysis.uniquePairCount = 3;
	analysis.bindingTableCount = 2;
	Resolver::StageInput input = MakeStageInput(analysis,
		UINT64_C(0x400000));
	input.bindingTableEntryCount = 8;
	Resolver::SampledPair pairs[Resolver::kMaxSampledPairs] = {};
	Resolver::RangeRecord records[Resolver::kMaxRangeRecords] = {};
	Resolver::Output output = {};
	InitOutput(output, pairs, Resolver::kMaxSampledPairs, records,
		Resolver::kMaxRangeRecords);
	uint8_t staging[16384] = {};
	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kSuccess);
	assert(output.pairCount == 3);
	assert(owner.copyCalls == 7);
	assert(owner.resolveCalls == 1);
	assert(owner.mutatedSource);
	assert(output.recordCount == 8);
	assert(pairs[0].surfaceStateRecord == pairs[1].surfaceStateRecord);
	assert(pairs[0].surfaceStateRecord != pairs[2].surfaceStateRecord);
	assert(pairs[0].samplerStateRecord == pairs[2].samplerStateRecord);
	assert(pairs[0].imagePayloadRecord == pairs[2].imagePayloadRecord);
	assert(records[pairs[0].surfaceStateRecord].owner.handle == 1);
	assert(records[pairs[0].samplerStateRecord].owner.handle == 2);
	assert(records[pairs[0].imagePayloadRecord].owner.handle == 3);
}

static void
TestRejectsUnknownBasesAndInconsistentResolvedImageRange()
{
	uint8_t descriptor[4096] = {};
	uint8_t dynamic[4096] = {};
	uint8_t image[8192] = {};
	WriteDword(descriptor + 0x100, 2, 0x400);
	EncodeSurface(MakeSurface(UINT64_C(0x400000)), descriptor + 0x400);
	EncodeSampler(MakeSampler(64), dynamic + 0x200 + 3 * 16);
	memset(dynamic + 64, 0x5a, Sampler::kBorderColorStateBytes);
	FakeOwner owner;
	SetUpValidOwner(owner, descriptor, sizeof(descriptor), dynamic,
		sizeof(dynamic), image, sizeof(image));
	ShaderPolicy::Analysis analysis = {};
	SetShaderAnalysis(analysis, 2, 1U << 3);
	Resolver::StageInput input = MakeStageInput(analysis,
		UINT64_C(0x400000));
	Resolver::SampledPair pairs[Resolver::kMaxSampledPairs];
	Resolver::RangeRecord records[Resolver::kMaxRangeRecords];
	Resolver::Output output = {};
	InitOutput(output, pairs, Resolver::kMaxSampledPairs, records,
		Resolver::kMaxRangeRecords);
	uint8_t staging[8192];
	memset(staging, 0xa5, sizeof(staging));
	input.dynamicStateBaseKnown = false;
	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kIncompleteStageState);
	assert(owner.copyCalls == 0 && owner.resolveCalls == 0);
	input.dynamicStateBaseKnown = true;
	input.dynamicStateSizeKnown = false;
	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kIncompleteStageState);
	input.dynamicStateSizeKnown = true;
	input.surfaceStateBaseKnown = false;
	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kIncompleteStageState);
	assert(owner.copyCalls == 0 && owner.resolveCalls == 0);
	input.surfaceStateBaseKnown = true;
	input.samplerCountBucketKnown = false;
	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kIncompleteStageState);
	input.samplerCountBucketKnown = true;
	input.stageActive = false;
	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kIncompleteStageState);
	input.stageActive = true;
	owner.corruptResolve = true;
	assert(Resolver::Resolve(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kInvalidOwnerRange);
	assert(output.pairCount == 0 && output.recordCount == 0);
	assert(staging[0] == 0 && staging[67] == 0 && staging[68] == 0xa5);
}

static void
TestShortLinearCopySource()
{
	uint8_t descriptor[4096] = {}, dynamic[4096] = {}, image[80] = {};
	WriteDword(descriptor + 0x100, 1, 0x400);
	uint8_t* state = descriptor + 0x400;
	WriteDword(state, 0, 0x20094000);
	WriteDword(state, 1, 0xe0000001);
	WriteDword(state, 2, 3);
	WriteDword(state, 3, 63);
	WriteDword(state, 5, 0x100);
	WriteDword(state, 7, 0x09770000);
	WriteDword(state, 8, 0x400010);
	WriteDword(dynamic + 0x200, 0, 0x24000);
	WriteDword(dynamic + 0x200, 2, 64);
	WriteDword(dynamic + 0x200, 3, 0x7e492);
	FakeOwner owner;
	SetUpValidOwner(owner, descriptor, sizeof(descriptor), dynamic,
		sizeof(dynamic), image, sizeof(image));
	ShaderPolicy::Analysis analysis = {};
	SetShaderAnalysis(analysis, 1, 1);
	analysis.instructionCount = 15;
	analysis.usesSamplerLoadLz = true;
	analysis.renderTargetWriteCount = analysis.renderTargetBindingMask = 1;
	Resolver::StageInput input = MakeStageInput(analysis, 0x400010);
	input.shader.programBytes = 240;
	input.bindingTableEntryCount = 2;
	input.samplerCountBucket = 1;
	input.validatedRenderTargetKnown = true;
	input.validatedRenderTargetOwner = {4, true, 0x500000, 96, 0x500020, 64, 32};
	Resolver::SampledPair pairs[1] = {};
	Resolver::RangeRecord records[5] = {};
	Resolver::Output output = {};
	InitOutput(output, pairs, 1, records, 5);
	uint8_t staging[128] = {};
	auto stage = [&](decltype(&Resolver::StageShortLinearCopySource) operation) {
		return operation(input, CopyState, ResolveRead, &owner, staging, sizeof(staging), output);
	};
	assert(stage(Resolver::StageLinearCopySource) == Resolver::kInvalidDescriptor);
	assert(stage(Resolver::StageTiledReadbackSource) == Resolver::kInvalidDescriptor);
	assert(stage(Resolver::StageShortLinearCopySource) == Resolver::kSuccess);
	const auto& read = records[pairs[0].imagePayloadRecord];
	assert(read.address == 0x400010 && read.byteCount == 64 && read.owner.offset == 16);
	assert(read.stagingOffset == Resolver::kNoStagingOffset && read.owner.handle == 3);
	assert(output.stagedByteCount == 100 && output.pairCount == 1 && output.recordCount == 5);
	owner.bos[2].bytes--;
	assert(stage(Resolver::StageShortLinearCopySource) == Resolver::kOwnerResolveFailed);
	assert(output.pairCount == 0 && output.recordCount == 0 && output.stagedByteCount == 0);
	owner.bos[2].bytes++;
	owner.corruptResolve = true;
	assert(stage(Resolver::StageShortLinearCopySource) == Resolver::kInvalidOwnerRange);
	owner.corruptResolve = false;
	input.validatedRenderTargetOwner.handle = 3;
	assert(stage(Resolver::StageShortLinearCopySource) == Resolver::kAliasedImageAndRenderTarget);
	input.validatedRenderTargetOwner = {4, true, 0x400000, 96, 0x400020, 64, 32};
	assert(stage(Resolver::StageShortLinearCopySource) == Resolver::kAliasedImageAndRenderTarget);
	// The aligned 4096-byte range is supported on its own, but its size
	// must equal the 64 bytes described by the source view.
	input.validatedRenderTargetOwner = {4, true, 0x500000, 4096, 0x500000, 4096, 0};
	assert(stage(Resolver::StageShortLinearCopySource) == Resolver::kInvalidDescriptor);
	assert(output.pairCount == 0 && output.recordCount == 0 && output.stagedByteCount == 0);
	input.validatedRenderTargetOwner = {4, true, 0x500000, 65, 0x500000, 65, 0};
	assert(stage(Resolver::StageShortLinearCopySource) == Resolver::kInvalidOwnerRange);
	assert(output.pairCount == 0 && output.recordCount == 0 && output.stagedByteCount == 0);
	input.validatedRenderTargetOwner = {4, true, 0x500000, 96, 0x500020, 64, 32};
	owner.mutateAfterCopyAddress = 0x300400;
	assert(stage(Resolver::StageShortLinearCopySource) == Resolver::kSuccess);
	const auto& surface = records[pairs[0].surfaceStateRecord];
	assert(owner.mutatedSource && state[0] == 0xff && staging[surface.stagingOffset] == 0);
}

// J draw 1. Preserve the source and sampler bytes. Model descriptor addresses,
// owner records, shader effects and the unobserved border color on the host.
static void
TestTransferUploadSource()
{
	uint8_t descriptor[4096] = {}, dynamic[4096] = {};
	WriteDword(descriptor + 0x100, 1, 0x400);
	const uint32_t src[16] = {0x20094000, 0xe0000002, 0x00070001, 0x1f,
		0, 0x100, 0, 0x09770000, 0xfd600000, 0xffffeffe};
	const uint32_t dst[16] = {0x20097000, 0xe0000002, 0x00070001, 0x7f,
		0, 0x100, 0, 0x09770000, 0xfcc00000, 0xffffeffe};
	const uint32_t sampler[] = {0x24000, 0, 0, 0x7e492};
	uint8_t* state = descriptor + 0x400;
	memcpy(state, src, sizeof(src));
	memcpy(dynamic + 0x200, sampler, sizeof(sampler));
	const uint64_t sourceBase = UINT64_C(0xeffefd600000);
	const uint64_t targetBase = UINT64_C(0xeffefcc00000);
	FakeOwner owner;
	SetUpValidOwner(owner, descriptor, sizeof(descriptor), dynamic, sizeof(dynamic), NULL, 0);
	owner.bos[2] = {105, sourceBase, 8388608, NULL};
	ShaderPolicy::Analysis analysis = {};
	SetShaderAnalysis(analysis, 1, 1);
	analysis.instructionCount = 21;
	analysis.usesSamplerLoadLz = true;
	analysis.renderTargetWriteCount = analysis.renderTargetBindingMask = 1;
	auto input = MakeStageInput(analysis, sourceBase);
	input.shader.commandKernelStart = input.shader.metadataKernelStart = UINT64_C(0x300005800);
	input.shader.programBytes = 336;
	input.bindingTableEntryCount = 2;
	input.samplerCountBucket = 1;
	input.validatedRenderTargetKnown = true;
	input.validatedRenderTargetOwner = {108, true, targetBase, 1048576, targetBase, 4096, 0};
	Surface::SurfaceState target = {};
	assert(Surface::DecodeTransferTarget((const uint8_t*)dst, sizeof(dst), target));
	Resolver::SampledPair pairs[1] = {};
	Resolver::RangeRecord records[5] = {};
	Resolver::Output output = {};
	InitOutput(output, pairs, 1, records, 5);
	uint8_t staging[128] = {};
	assert(Resolver::StageLinearCopySource(input, CopyState, ResolveRead, &owner, staging,
		sizeof(staging), output) == Resolver::kInvalidDescriptor);
	assert(!owner.resolveCalls && !output.recordCount && !output.pairCount);
	auto stage = [&]() {
		return Resolver::StageTransferUploadSource(input, target, CopyState, ResolveRead,
			&owner, staging, sizeof(staging), output);
	};
	assert(stage() == Resolver::kSuccess);
	auto& read = records[pairs[0].imagePayloadRecord];
	assert(read.address == sourceBase && read.byteCount == 256 && read.owner.handle == 105);
	owner.bos[2].bytes = 255;
	assert(stage() == Resolver::kOwnerResolveFailed);
	assert(!output.recordCount && !output.pairCount && !output.stagedByteCount);
	owner.bos[2].bytes = 512;
	WriteDword(state, 8, src[8] + 256);
	// The payload fits but the complete source page does not.
	assert(stage() == Resolver::kInvalidOwnerRange);
	assert(!output.recordCount && !output.pairCount && !output.stagedByteCount);
	owner.bos[2].bytes = 4096;
	WriteDword(state, 8, src[8] + 3844);
	assert(stage() == Resolver::kOwnerResolveFailed);
	owner.bos[2].bytes = 8191;
	assert(stage() == Resolver::kInvalidOwnerRange);
	owner.bos[2].bytes = 8192;
	assert(stage() == Resolver::kSuccess && read.owner.offset == 3844);
	WriteDword(state, 8, src[8] + 256);
	assert(stage() == Resolver::kSuccess && read.owner.offset == 256 && read.byteCount == 256);
	owner.corruptResolve = true;
	assert(stage() == Resolver::kInvalidOwnerRange);
	owner.corruptResolve = false;
	owner.bos[2].handle = 108;
	assert(stage() == Resolver::kAliasedImageAndRenderTarget);
	owner.bos[2].handle = 105;
	WriteDword(state, 3, 32);
	assert(stage() == Resolver::kInvalidDescriptor);
	WriteDword(state, 3, 31);
	WriteDword(state, 2, 0x60001);
	assert(stage() == Resolver::kInvalidDescriptor);
	WriteDword(state, 2, src[2]);
	WriteDword(state, 8, src[8] | 1);
	assert(stage() == Resolver::kInvalidDescriptor);
	WriteDword(state, 9, 0xffff);
	WriteDword(state, 8, 0xffffff80);
	assert(stage() == Resolver::kInvalidDescriptor);
	memcpy(state, src, sizeof(src));
	owner.mutateAfterCopyAddress = 0x300400;
	assert(stage() == Resolver::kSuccess);
	assert(owner.mutatedSource && staging[records[pairs[0].surfaceStateRecord].stagingOffset] == 0);
}

int
main()
{
	TestTransferUploadSource();
	TestShortLinearCopySource();
	TestUnseenDescriptorResolvesAcrossSeparateOwnerBosWithZeroPrefetchBucket();
	TestLoadLzAuthorizationRemainsOffWithoutFullCopyProof();
	TestAllowsSampledReadWithSeparatelyValidatedRenderTarget();
	TestResolvesDistinctRgSurfaceAndLinearSamplerConfiguration();
	TestRejectsIncompleteOrMismatchedShaderAndClearsOutput();
	TestRejectsIndicesOutsideTypedSurfaceTableBeforeOwnerAccess();
	TestFailureClearsPartialCopyAndAllOutputRecords();
	TestRejectsInconsistentOwnerIdentityAndOutputCapacity();
	TestDeduplicatesSharedSurfaceAndReusesTheFirstCopiedBytes();
	TestRejectsUnknownBasesAndInconsistentResolvedImageRange();
	return 0;
}
