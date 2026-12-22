// SPDX-License-Identifier: MIT
#include <assert.h>
#include <initializer_list>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <IntelN100Gen12RenderTargetValidator.h>

using Validator = IntelN100Gen12RenderTargetValidator;
using SurfacePolicy = IntelN100Gen12SampledSurfaceState;
using YsSurfacePolicy = IntelN100Gen12Y64KRgba8RenderTarget;
using LinearSurfacePolicy = IntelN100Gen12LinearRgba8RenderTarget;
using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;
using Analyzer = IntelN100Gen12RenderStreamAnalyzer;

using OwnerRange = Validator::OwnerRange;

struct FakeMemory {
	uint8_t bindingTableEntry[4];
	uint8_t surfaceState[SurfacePolicy::kRenderSurfaceStateBytes];
	uint64_t tableAddress;
	uint64_t surfaceStateAddress;
	uint64_t targetAddress;
	uint64_t targetBytes;
	bool foreignTable;
	bool foreignSurface;
	bool foreignTarget;
};

static void
WriteDword(uint8_t* bytes, uint32_t value)
{
	bytes[0] = value & 0xff;
	bytes[1] = (value >> 8) & 0xff;
	bytes[2] = (value >> 16) & 0xff;
	bytes[3] = (value >> 24) & 0xff;
}


static void
WriteSurfaceDword(uint8_t* bytes, unsigned index, uint32_t value)
{
	WriteDword(bytes + index * 4, value);
}


static uint32_t
ReadSurfaceDword(const uint8_t* bytes, unsigned index)
{
	const uint8_t* p = bytes + index * 4;
	return uint32_t(p[0]) | (uint32_t(p[1]) << 8)
		| (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}


static void
EncodeSupportedSurface(uint8_t* bytes, uint64_t baseAddress)
{
	memset(bytes, 0, SurfacePolicy::kRenderSurfaceStateBytes);
	const uint32_t d0 = (uint32_t)SurfacePolicy::kTileYMajor << 12
		| UINT32_C(2) << 14 | UINT32_C(1) << 16
		| (uint32_t)SurfacePolicy::kFormatR8G8B8A8Unorm << 18
		| UINT32_C(1) << 28 | (uint32_t)SurfacePolicy::kSurfaceType2D << 29;
	const uint32_t d1 = UINT32_C(8) | UINT32_C(96) << 24
		| UINT32_C(1) << 31;
	const uint32_t d2 = UINT32_C(31) | (UINT32_C(31) << 16);
	const uint32_t d3 = UINT32_C(127);
	const uint32_t d5 = UINT32_C(1) << 8;
	const uint32_t d7 = UINT32_C(4) << 16 | UINT32_C(5) << 19
		| UINT32_C(6) << 22 | UINT32_C(7) << 25;
	WriteSurfaceDword(bytes, 0, d0);
	WriteSurfaceDword(bytes, 1, d1);
	WriteSurfaceDword(bytes, 2, d2);
	WriteSurfaceDword(bytes, 3, d3);
	WriteSurfaceDword(bytes, 5, d5);
	WriteSurfaceDword(bytes, 7, d7);
	WriteSurfaceDword(bytes, 8, (uint32_t)baseAddress);
	WriteSurfaceDword(bytes, 9, (uint32_t)(baseAddress >> 32));
}


static void
EncodeCapturedYMajorUint4TransferTarget(uint8_t* bytes)
{
	static const uint32_t kCapturedDwords[16] = {
		UINT32_C(0x20097000), UINT32_C(0xe0000002), UINT32_C(0x00070001),
		UINT32_C(0x0000007f), UINT32_C(0), UINT32_C(0x00000100),
		UINT32_C(0), UINT32_C(0x09770000), UINT32_C(0xfcc00000),
		UINT32_C(0xffffeffe), UINT32_C(0), UINT32_C(0), UINT32_C(0),
		UINT32_C(0), UINT32_C(0), UINT32_C(0)
	};
	for (unsigned i = 0; i < 16; ++i)
		WriteSurfaceDword(bytes, i, kCapturedDwords[i]);
}

static void
EncodeYsRgba8RenderTarget(uint8_t* bytes, uint64_t encodedBase,
	uint32_t width = 256, uint32_t height = 256, uint32_t pitch = 1024)
{
	memset(bytes, 0, SurfacePolicy::kRenderSurfaceStateBytes);
	const uint32_t d0 = (uint32_t)SurfacePolicy::kTileYMajor << 12
		| UINT32_C(1) << 14 | UINT32_C(1) << 16
		| (uint32_t)SurfacePolicy::kFormatR8G8B8A8Unorm << 18
		| (uint32_t)SurfacePolicy::kSurfaceType2D << 29;
	const uint32_t d1 = UINT32_C(64) | UINT32_C(96) << 24
		| UINT32_C(1) << 31;
	const uint32_t d2 = (width - 1) | ((height - 1) << 16);
	const uint32_t d3 = pitch - 1;
	WriteSurfaceDword(bytes, 0, d0);
	WriteSurfaceDword(bytes, 1, d1);
	WriteSurfaceDword(bytes, 2, d2);
	WriteSurfaceDword(bytes, 3, d3);
	WriteSurfaceDword(bytes, 5, UINT32_C(0x00080100));
	WriteSurfaceDword(bytes, 7, UINT32_C(0x09770000));
	WriteSurfaceDword(bytes, 8, (uint32_t)encodedBase);
	WriteSurfaceDword(bytes, 9, (uint32_t)(encodedBase >> 32));
}


static void
EncodeLinearRgba8Target(uint8_t* bytes, uint64_t baseAddress,
	uint32_t width, uint32_t height, uint32_t pitch)
{
	memset(bytes, 0, SurfacePolicy::kRenderSurfaceStateBytes);
	const uint32_t d0 = UINT32_C(1) << 14 | UINT32_C(1) << 16
		| UINT32_C(199) << 18 | UINT32_C(1) << 29;
	const uint32_t d1 = ((height + 3) / 4) | UINT32_C(96) << 24
		| UINT32_C(1) << 31;
	const uint32_t d2 = (width - 1) | ((height - 1) << 16);
	WriteSurfaceDword(bytes, 0, d0);
	WriteSurfaceDword(bytes, 1, d1);
	WriteSurfaceDword(bytes, 2, d2);
	WriteSurfaceDword(bytes, 3, pitch - 1);
	WriteSurfaceDword(bytes, 5, UINT32_C(0x100));
	WriteSurfaceDword(bytes, 7, UINT32_C(0x09770000));
	WriteSurfaceDword(bytes, 8, (uint32_t)baseAddress);
	WriteSurfaceDword(bytes, 9, (uint32_t)(baseAddress >> 32));
}


static void
SetOwner(OwnerRange& owner, uint64_t address, size_t bytes, bool clientOwned)
{
	owner.handle = 11;
	owner.clientOwned = clientOwned;
	owner.allocationBase = address;
	owner.allocationBytes = bytes;
	owner.requestedAddress = address;
	owner.requestedBytes = bytes;
	owner.offset = 0;
}


static bool
CopyRange(void* context, uint64_t address, size_t bytes, void* destination,
	OwnerRange& owner)
{
	FakeMemory& memory = *(FakeMemory*)context;
	if (address == memory.tableAddress && bytes == sizeof(uint32_t)) {
		memcpy(destination, memory.bindingTableEntry, bytes);
		SetOwner(owner, address, bytes, !memory.foreignTable);
		return true;
	}
	if (address == memory.surfaceStateAddress
		&& bytes == SurfacePolicy::kRenderSurfaceStateBytes) {
		memcpy(destination, memory.surfaceState, bytes);
		SetOwner(owner, address, bytes, !memory.foreignSurface);
		return true;
	}
	return false;
}


static bool
ResolveWriteRange(void* context, uint64_t address, size_t bytes,
	OwnerRange& owner)
{
	FakeMemory& memory = *(FakeMemory*)context;
	if (address != memory.targetAddress)
		return false;
	owner.handle = 22;
	owner.clientOwned = !memory.foreignTarget;
	owner.allocationBase = memory.targetAddress;
	owner.allocationBytes = memory.targetBytes;
	owner.requestedAddress = address;
	owner.requestedBytes = bytes;
	owner.offset = 0;
	return true;
}


static void
Initialize(Analyzer::Analysis& draw, ShaderPolicy::Analysis& shader,
	FakeMemory& memory)
{
	draw = {};
	draw.drawState.captured = true;
	draw.drawState.singleDirectDraw = true;
	draw.drawState.stateBaseAddress.knownBaseMask =
		Analyzer::StateBaseAddressState::kSurfaceStateBase
		| Analyzer::StateBaseAddressState::kInstructionBase;
	draw.drawState.stateBaseAddress.values.instruction.address =
		UINT64_C(0x1ff000);
	draw.drawState.stateBaseAddress.values.surfaceState.address =
		UINT64_C(0x100000);
	draw.drawState.renderStages.pixel.stateKnown = true;
	draw.drawState.renderStages.pixel.active = true;
	draw.drawState.renderStages.pixel.dispatchEnabled[0] = true;
	draw.drawState.renderStages.pixel.kernelStartPointer[0] = 0x1000;
	draw.drawState.renderStages.pixel.bindingTablePointerKnown = true;
	draw.drawState.renderStages.pixel.bindingTablePointerOffset = 0x100;
	draw.drawState.renderStages.pixel.bindingTableEntryCount = 8;

	shader = {};
	shader.stage = ShaderPolicy::kFragmentStage;
	shader.instructionCount = 1;
	shader.renderTargetWriteCount = 1;
	shader.renderTargetBindingMask = UINT32_C(1) << 3;

	memory = {};
	memory.tableAddress = UINT64_C(0x10010c);
	memory.surfaceStateAddress = UINT64_C(0x100240);
	memory.targetAddress = UINT64_C(0x300000);
	memory.targetBytes = 4096;
	WriteDword(memory.bindingTableEntry, 0x240);
	EncodeSupportedSurface(memory.surfaceState, memory.targetAddress);
}


static Validator::Result
ResolveWithEvidence(Analyzer::Analysis& draw,
	ShaderPolicy::Analysis& shader, FakeMemory& memory,
	Validator::Metadata& metadata, bool hasExactTrustedSpan,
	uint64_t kernelStart)
{
	Validator::ShaderEvidence evidence = {
		&shader, kernelStart, 16, hasExactTrustedSpan
	};
	return Validator::Resolve(draw, evidence, CopyRange, ResolveWriteRange,
		&memory, metadata);
}


static Validator::Result
Resolve(Analyzer::Analysis& draw, ShaderPolicy::Analysis& shader,
	FakeMemory& memory, Validator::Metadata& metadata)
{
	return ResolveWithEvidence(draw, shader, memory, metadata, true,
		UINT64_C(0x200000));
}


static void
TestResolvesOneFragmentRenderTargetToACompleteWritableAllocation()
{
	Analyzer::Analysis draw;
	ShaderPolicy::Analysis shader;
	FakeMemory memory;
	Initialize(draw, shader, memory);
	Validator::Metadata metadata;
	assert(Resolve(draw, shader, memory, metadata) == Validator::kSuccess);
	assert(metadata.BindingTableIndex() == 3);
	assert(metadata.SurfaceStateAddress() == memory.surfaceStateAddress);
	assert(metadata.Target().requestedAddress == memory.targetAddress);
	assert(metadata.Target().requestedBytes == 4096);
	assert(metadata.Footprint().mainImageBytes == 4096);
}


static void
TestCapturedYMajorUint4IsAcceptedOnlyByTransferResolve()
{
	Analyzer::Analysis draw;
	ShaderPolicy::Analysis shader;
	FakeMemory memory;
	Initialize(draw, shader, memory);
	draw.drawState.singleDirectDraw = false;
	draw.drawCount = 1;
	draw.rectangleCopy.valid = true;
	draw.textureUpload = false;
	draw.drawState.renderStages.sbe.stateKnown = true;
	draw.drawState.renderStages.sbe.outputAttributeCount = 3;
	draw.drawState.renderStages.pixel.bindingTableEntryCount = 2;
	shader.renderTargetBindingMask = 1;
	shader.samplerSendCount = 1;
	shader.uniquePairCount = 1;
	shader.bindingTableCount = 1;
	shader.samplerIndexMask = 1;
	shader.samplerIndexMaskByBindingTable[1] = 1;
	shader.usesSamplerLoadLz = true;
	memory.tableAddress = UINT64_C(0x100100);
	memory.targetAddress = UINT64_C(0xeffefcc00000);
	memory.targetBytes = 4096;
	WriteDword(memory.bindingTableEntry, UINT32_C(0x240));
	EncodeCapturedYMajorUint4TransferTarget(memory.surfaceState);

	SurfacePolicy::SurfaceState surface = {};
	SurfacePolicy::SurfaceFootprint footprint = {};
	assert(!SurfacePolicy::Decode(memory.surfaceState,
		SurfacePolicy::kRenderSurfaceStateBytes, surface));
	assert(!SurfacePolicy::ComputeFootprint(surface, footprint));
	assert(SurfacePolicy::DecodeTransferTarget(memory.surfaceState,
		SurfacePolicy::kRenderSurfaceStateBytes, surface));
	assert(SurfacePolicy::ComputeTransferTargetFootprint(surface, footprint));

	Validator::Metadata metadata;
	assert(Resolve(draw, shader, memory, metadata) == Validator::kUnsupportedSurface);
	Validator::ShaderEvidence evidence = {&shader, UINT64_C(0x200000), 16, true};
	assert(Validator::ResolveTransfer(draw, evidence, CopyRange,
		ResolveWriteRange, &memory, metadata) == Validator::kSuccess);
	assert(metadata.Surface().format == SurfacePolicy::kFormatR32G32B32A32Uint);
	assert(metadata.Footprint().bytesPerPixel == 16);
	assert(metadata.Footprint().minimumRowPitchBytes == 32);
	assert(metadata.Footprint().paddedHeightRows == 32);
	assert(metadata.Footprint().mainImageBytes == 4096);
	assert(metadata.Target().requestedAddress == memory.targetAddress);
	assert(metadata.Target().requestedBytes == 4096);

	WriteSurfaceDword(memory.surfaceState, 9, UINT32_C(0xfffeeffe));
	assert(Validator::ResolveTransfer(draw, evidence, CopyRange,
		ResolveWriteRange, &memory, metadata) == Validator::kUnsupportedSurface);
	WriteSurfaceDword(memory.surfaceState, 9, UINT32_C(0xffffeffe));

	memory.targetBytes = 4095;
	assert(Validator::ResolveTransfer(draw, evidence, CopyRange,
		ResolveWriteRange, &memory, metadata) == Validator::kUndersizedAllocation);
	memory.targetBytes = 4096;
	memory.foreignTarget = true;
	assert(Validator::ResolveTransfer(draw, evidence, CopyRange,
		ResolveWriteRange, &memory, metadata) == Validator::kInvalidOwnerRange);
}


static void
TestResolvesBoundedLinearRgba8RenderTarget()
{
	Analyzer::Analysis draw;
	ShaderPolicy::Analysis shader;
	FakeMemory memory;
	Initialize(draw, shader, memory);
	memory.targetAddress = UINT64_C(0x300004);
	memory.targetBytes = 512;
	EncodeLinearRgba8Target(memory.surfaceState, memory.targetAddress,
		10, 5, 64);
	Validator::Metadata metadata;
	assert(Resolve(draw, shader, memory, metadata) == Validator::kSuccess);
	assert(metadata.RenderFootprint().layout == Validator::kLinearRgba8Target);
	assert(metadata.Target().requestedAddress == memory.targetAddress);
	assert(metadata.Target().requestedBytes == 512);
	assert(metadata.RenderFootprint().linearRgba8.bytes == 512);

	memory.targetBytes = 511;
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUndersizedAllocation);
}


static void
TestResolvesV52YsRgba8RenderTargetToItsExactAllocation()
{
	Analyzer::Analysis draw;
	ShaderPolicy::Analysis shader;
	FakeMemory memory;
	Initialize(draw, shader, memory);
	memory.targetAddress = UINT64_C(0xeffefffb0000);
	memory.targetBytes = 262144;
	EncodeYsRgba8RenderTarget(memory.surfaceState,
		UINT64_C(0xffffeffefffb0000));
	YsSurfacePolicy::Footprint decodedYs = {};
	assert(YsSurfacePolicy::DecodeAndCompute(memory.surfaceState,
		sizeof(memory.surfaceState), decodedYs));
	assert(decodedYs.bytes == 262144);
	assert(!YsSurfacePolicy::DecodeAndCompute(memory.surfaceState,
		sizeof(memory.surfaceState) - 1, decodedYs));
	EncodeYsRgba8RenderTarget(memory.surfaceState,
		UINT64_C(0xffffeffefffb0000));
	Validator::Metadata metadata;
	assert(Resolve(draw, shader, memory, metadata) == Validator::kSuccess);
	assert(metadata.RenderFootprint().layout == Validator::kYMajor64KTarget);
	assert(metadata.RenderFootprint().y64k.width == 256);
	assert(metadata.RenderFootprint().y64k.height == 256);
	assert(metadata.RenderFootprint().y64k.rowPitchBytes == 1024);
	assert(metadata.RenderFootprint().y64k.bytes == 262144);
	assert(metadata.Target().requestedAddress == memory.targetAddress);
	assert(metadata.Target().requestedBytes == memory.targetBytes);
	assert(metadata.RenderFootprint().BaseAlignment() == 65536);

	// The validator supports a one-layer array view only when its descriptor
	// proves that the selected layer and array range remain bounded.
	WriteSurfaceDword(memory.surfaceState, 0,
		ReadSurfaceDword(memory.surfaceState, 0) | (UINT32_C(1) << 28));
	assert(!YsSurfacePolicy::DecodeAndCompute(memory.surfaceState,
		sizeof(memory.surfaceState), decodedYs));
	assert(Resolve(draw, shader, memory, metadata) == Validator::kSuccess);
	WriteSurfaceDword(memory.surfaceState, 4, 1);
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedSurface);
	WriteSurfaceDword(memory.surfaceState, 4, 0);
	WriteSurfaceDword(memory.surfaceState, 0,
		ReadSurfaceDword(memory.surfaceState, 0) & ~(UINT32_C(1) << 28));
	WriteSurfaceDword(memory.surfaceState, 7, UINT32_C(0x09771000));
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedSurface);
	WriteSurfaceDword(memory.surfaceState, 7, UINT32_C(0x09770000));
	assert(Resolve(draw, shader, memory, metadata) == Validator::kSuccess);
	uint8_t relocated[SurfacePolicy::kRenderSurfaceStateBytes];
	memcpy(relocated, memory.surfaceState, sizeof(relocated));
	const uint64_t ownerTarget = UINT64_C(0x1000000000);
	WriteSurfaceDword(relocated, 8, (uint32_t)ownerTarget);
	WriteSurfaceDword(relocated, 9, (uint32_t)(ownerTarget >> 32));
	assert(Validator::ValidateRelocatedTargetDescriptor(metadata, relocated,
		sizeof(relocated), ownerTarget, 262144));
	assert(!Validator::ValidateRelocatedTargetDescriptor(metadata, relocated,
		sizeof(relocated), ownerTarget + 4096, 262144));
	assert(!Validator::ValidateRelocatedTargetDescriptor(metadata, relocated,
		sizeof(relocated), ownerTarget, 262143));
	WriteSurfaceDword(relocated, 3, UINT32_C(1279)); // 1280B: not tile-pitch aligned.
	assert(!Validator::ValidateRelocatedTargetDescriptor(metadata, relocated,
		sizeof(relocated), ownerTarget, 262144));

	memory.targetBytes -= 1;
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUndersizedAllocation);

	Initialize(draw, shader, memory);
	memory.targetAddress = UINT64_C(0xeffefffb0000);
	memory.targetBytes = 262144;
	EncodeYsRgba8RenderTarget(memory.surfaceState,
		UINT64_C(0xffffeffefffb0000), 255, 256, 1024);
	assert(Resolve(draw, shader, memory, metadata) == Validator::kSuccess);
	assert(metadata.RenderFootprint().y64k.bytes == 262144);

	// Padded single-level Ys view emitted by ANV for a 320 x 240 target.
	memory.targetAddress = UINT64_C(0xeffefbc00000);
	memory.targetBytes = 1536 * 256;
	EncodeYsRgba8RenderTarget(memory.surfaceState,
		UINT64_C(0xffffeffefbc00000), 320, 240, 1536);
	assert(Resolve(draw, shader, memory, metadata) == Validator::kSuccess);
	const auto& ys = metadata.RenderFootprint().y64k;
	assert(ys.width == 320 && ys.height == 240 && ys.rowPitchBytes == 1536);
	assert(ys.paddedHeightRows == 256 && ys.bytes == memory.targetBytes);
	memcpy(relocated, memory.surfaceState, sizeof(relocated));
	WriteSurfaceDword(relocated, 8, (uint32_t)ownerTarget);
	WriteSurfaceDword(relocated, 9, (uint32_t)(ownerTarget >> 32));
	assert(Validator::ValidateRelocatedTargetDescriptor(metadata, relocated,
		sizeof(relocated), ownerTarget, memory.targetBytes));
	assert(!Validator::ValidateRelocatedTargetDescriptor(metadata, relocated,
		sizeof(relocated), ownerTarget, 1536 * 240));
	memory.targetBytes--;
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUndersizedAllocation);
	memory.targetBytes++;
	WriteSurfaceDword(memory.surfaceState, 1, UINT32_C(0xe000003c));
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedSurface);
	WriteSurfaceDword(memory.surfaceState, 1, UINT32_C(0xe0000040));
	WriteSurfaceDword(memory.surfaceState, 3, 1023);
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedSurface);

	EncodeYsRgba8RenderTarget(memory.surfaceState,
		UINT64_C(0xffffeffefbc00000), 1920, 1080, 7680);
	WriteSurfaceDword(memory.surfaceState, 1, UINT32_C(0xe0000120));
	memory.targetBytes = 7680 * 1152;
	assert(Resolve(draw, shader, memory, metadata) == Validator::kSuccess);
	assert(metadata.RenderFootprint().y64k.bytes == memory.targetBytes);

	Initialize(draw, shader, memory);
	memory.targetAddress = UINT64_C(0xeffefffb0000);
	memory.targetBytes = 262144;
	EncodeYsRgba8RenderTarget(memory.surfaceState,
		UINT64_C(0xffffeffefffb0000));
	WriteSurfaceDword(memory.surfaceState, 1,
		UINT32_C(63) | UINT32_C(96) << 24 | UINT32_C(1) << 31);
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedSurface);

	Initialize(draw, shader, memory);
	memory.targetAddress = UINT64_C(0xeffefffb0000);
	memory.targetBytes = 262144;
	EncodeYsRgba8RenderTarget(memory.surfaceState,
		UINT64_C(0xffffeffefffb0000));
	WriteSurfaceDword(memory.surfaceState, 5, UINT32_C(0x00050100));
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedSurface);

	Initialize(draw, shader, memory);
	memory.targetAddress = UINT64_C(0xeffefffb0000);
	memory.targetBytes = 262144;
	EncodeYsRgba8RenderTarget(memory.surfaceState,
		UINT64_C(0xffffeffefffb0000));
	WriteSurfaceDword(memory.surfaceState, 6, 1); // Auxiliary surface state.
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedSurface);

	Initialize(draw, shader, memory);
	memory.targetAddress = UINT64_C(0xeffefffb0000);
	memory.targetBytes = 262144;
	EncodeYsRgba8RenderTarget(memory.surfaceState,
		UINT64_C(0xffffeffefffb0000));
	WriteSurfaceDword(memory.surfaceState, 7, UINT32_C(0x49770000));
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedSurface);

	Initialize(draw, shader, memory);
	memory.targetAddress = UINT64_C(0xeffefffb0000);
	memory.targetBytes = 262144;
	EncodeYsRgba8RenderTarget(memory.surfaceState,
		UINT64_C(0xffffeffefffb0000));
	WriteSurfaceDword(memory.surfaceState, 14, 1); // Reserved high descriptor dword.
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedSurface);

	Initialize(draw, shader, memory);
	memory.targetAddress = UINT64_C(0xeffefffb0000);
	memory.targetBytes = 262144;
	EncodeYsRgba8RenderTarget(memory.surfaceState,
		UINT64_C(0xffffeffefffb0000), 256, 255, 1024);
	assert(Resolve(draw, shader, memory, metadata) == Validator::kSuccess);
	assert(metadata.RenderFootprint().y64k.paddedHeightRows == 256);

	Initialize(draw, shader, memory);
	memory.targetAddress = UINT64_C(0xeffefffb0000);
	memory.targetBytes = 262144;
	EncodeYsRgba8RenderTarget(memory.surfaceState,
		UINT64_C(0xffffeffefffb0000), 256, 256, 1280);
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedSurface);

	Initialize(draw, shader, memory);
	memory.targetAddress = UINT64_C(0xeffefffb0000);
	memory.targetBytes = 262144;
	EncodeYsRgba8RenderTarget(memory.surfaceState,
		UINT64_C(0xffffeffefffb0004));
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedSurface);

	Initialize(draw, shader, memory);
	memory.targetAddress = UINT64_C(0xeffefffb0000);
	memory.targetBytes = 262144;
	EncodeYsRgba8RenderTarget(memory.surfaceState,
		UINT64_C(0x0001effefffb0000)); // Not canonical sign extension.
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedSurface);

	Initialize(draw, shader, memory);
	memory.targetAddress = UINT64_C(0xffffffffffff0000)
		& (Validator::kGpuAddressLimitExclusive - 1);
	memory.targetBytes = 262144;
	EncodeYsRgba8RenderTarget(memory.surfaceState,
		UINT64_C(0xffffffffffff0000));
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedSurface);
}


static void
TestResolvesCapturedSingleLayerYsRenderTarget()
{
	Analyzer::Analysis draw;
	ShaderPolicy::Analysis shader;
	FakeMemory memory;
	Validator::Metadata metadata;
	Initialize(draw, shader, memory);
	memory.targetAddress = UINT64_C(0xeffeffa00000);
	memory.targetBytes = 786432;
	EncodeYsRgba8RenderTarget(memory.surfaceState,
		UINT64_C(0xffffeffeffa00000), 512, 384, 2048);
	WriteSurfaceDword(memory.surfaceState, 0,
		ReadSurfaceDword(memory.surfaceState, 0) | UINT32_C(1) << 28);
	WriteSurfaceDword(memory.surfaceState, 1,
		(ReadSurfaceDword(memory.surfaceState, 1) & ~UINT32_C(0x7fff))
			| UINT32_C(96));
	assert(Resolve(draw, shader, memory, metadata) == Validator::kSuccess);
	assert(metadata.RenderFootprint().layout == Validator::kYMajor64KTarget);
	assert(metadata.RenderFootprint().BaseAddress() == memory.targetAddress);
	assert(metadata.Target().requestedBytes == memory.targetBytes);
	WriteSurfaceDword(memory.surfaceState, 3,
		ReadSurfaceDword(memory.surfaceState, 3) | UINT32_C(1) << 21);
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedSurface);
}


static void
TestResolvesCanonicalLinearTargetAndRejectsInvalidHighBits()
{
	Analyzer::Analysis draw;
	ShaderPolicy::Analysis shader;
	FakeMemory memory;
	Initialize(draw, shader, memory);
	memory.targetAddress = UINT64_C(0xeffefffb0000);
	memory.targetBytes = 262144;
	EncodeLinearRgba8Target(memory.surfaceState, UINT64_C(0xffffeffefffb0000),
		256, 256, 1024);
	Validator::Metadata metadata;
	assert(Resolve(draw, shader, memory, metadata) == Validator::kSuccess);
	assert(metadata.RenderFootprint().BaseAddress() == memory.targetAddress);
	WriteDword(memory.surfaceState + 36, UINT32_C(0xfffeeffe));
	Validator::ShaderEvidence evidence = {&shader, UINT64_C(0x200000), 16, true};
	Validator::RejectedSurface rejected;
	assert(Validator::Resolve(draw, evidence, CopyRange, ResolveWriteRange,
		&memory, metadata, &rejected) == Validator::kUnsupportedSurface);
	assert(rejected.gpuAddress == memory.surfaceStateAddress);
	assert(rejected.dwords[8] == UINT32_C(0xfffb0000));
	assert(rejected.dwords[9] == UINT32_C(0xfffeeffe));
	WriteDword(memory.surfaceState + 36, UINT32_C(0xffff6ffe));
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedSurface);
}


static void
TestRejectsIllegalLinearTargetFootprintsButKeepsYTargetPath()
{
	Analyzer::Analysis draw;
	ShaderPolicy::Analysis shader;
	FakeMemory memory;
	Validator::Metadata metadata;
	Initialize(draw, shader, memory);
	assert(Resolve(draw, shader, memory, metadata) == Validator::kSuccess);
	assert(metadata.RenderFootprint().layout == Validator::kYMajorTarget);

	Initialize(draw, shader, memory);
	EncodeLinearRgba8Target(memory.surfaceState, memory.targetAddress,
		17, 4, 67);
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedSurface);

	Initialize(draw, shader, memory);
	EncodeLinearRgba8Target(memory.surfaceState, memory.targetAddress,
		17, 4, 68);
	WriteSurfaceDword(memory.surfaceState, 7, UINT32_C(0x49770000));
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedSurface);

	Initialize(draw, shader, memory);
	EncodeLinearRgba8Target(memory.surfaceState, memory.targetAddress,
		17, 4, 68);
	WriteSurfaceDword(memory.surfaceState, 6, 1);
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedSurface);
}


static void
TestRejectsAbsentOrMultipleRenderTargets()
{
	Analyzer::Analysis draw;
	ShaderPolicy::Analysis shader;
	FakeMemory memory;
	Validator::Metadata metadata;
	Initialize(draw, shader, memory);
	shader.renderTargetWriteCount = 0;
	shader.renderTargetBindingMask = 0;
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kInvalidShaderEffect);
	Initialize(draw, shader, memory);
	shader.renderTargetBindingMask |= UINT32_C(1) << 4;
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kMultipleRenderTargets);
}


static void
TestRejectsUnsupportedBindingIndexAndMisalignedEntry()
{
	Analyzer::Analysis draw;
	ShaderPolicy::Analysis shader;
	FakeMemory memory;
	Validator::Metadata metadata;
	Initialize(draw, shader, memory);
	shader.renderTargetBindingMask = UINT32_C(1) << 8;
	draw.drawState.renderStages.pixel.bindingTableEntryCount = 9;
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedBindingTableIndex);
	Initialize(draw, shader, memory);
	WriteDword(memory.bindingTableEntry, 0x241);
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kInvalidDescriptor);
}


static void
TestRejectsUnsupportedSurfaceAndUndersizedOrForeignTarget()
{
	Analyzer::Analysis draw;
	ShaderPolicy::Analysis shader;
	FakeMemory memory;
	Validator::Metadata metadata;
	Initialize(draw, shader, memory);
	WriteSurfaceDword(memory.surfaceState, 0,
		(UINT32_C(320) << 18) | (UINT32_C(3) << 29)
		| (UINT32_C(3) << 12) | (UINT32_C(2) << 14)
		| (UINT32_C(1) << 16) | (UINT32_C(1) << 28));
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUnsupportedSurface);

	Initialize(draw, shader, memory);
	memory.targetBytes = 4095;
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kUndersizedAllocation);

	Initialize(draw, shader, memory);
	memory.foreignTarget = true;
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kInvalidOwnerRange);
}


static void
TestRejectsStaleDescriptorOwnerAndOverflowingHeapAddress()
{
	Analyzer::Analysis draw;
	ShaderPolicy::Analysis shader;
	FakeMemory memory;
	Validator::Metadata metadata;
	Initialize(draw, shader, memory);
	memory.foreignSurface = true;
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kInvalidOwnerRange);

	Initialize(draw, shader, memory);
	draw.drawState.stateBaseAddress.values.surfaceState.address =
		(UINT64_C(1) << 48) - 16;
	assert(Resolve(draw, shader, memory, metadata)
		== Validator::kInvalidAddress);
}


static void
TestRequiresExactShaderEvidenceForAEnabledPixelKernel()
{
	Analyzer::Analysis draw;
	ShaderPolicy::Analysis shader;
	FakeMemory memory;
	Validator::Metadata metadata;
	Initialize(draw, shader, memory);
	assert(ResolveWithEvidence(draw, shader, memory, metadata, false,
		UINT64_C(0x200000)) == Validator::kIncompleteDrawState);
	assert(ResolveWithEvidence(draw, shader, memory, metadata, true,
		UINT64_C(0x200100)) == Validator::kIncompleteDrawState);
	assert(ResolveWithEvidence(draw, shader, memory, metadata, true,
		UINT64_C(0x1000)) == Validator::kIncompleteDrawState);
	draw.drawState.stateBaseAddress.knownBaseMask &=
		~Analyzer::StateBaseAddressState::kInstructionBase;
	assert(Resolve(draw, shader, memory, metadata) == Validator::kIncompleteDrawState);
}


// Captured RM005 scene descriptors. The allocation callbacks model a live lease.
struct MrtFixture {
	uint32_t entries[2] = {0x3ffb3040, 0x3ffb3080};
	uint32_t surfaces[2][16] = {
		{0x331d7000, 0xe0000060, 0x017f01ff, 0x7ff, 0, 0x80100, 0,
			0x09770000, 0xfbe00000, 0xffffeffe},
		{0x331d7000, 0xe0000060, 0x017f01ff, 0x7ff, 0, 0x80100, 0,
			0x09770000, 0xfbec0000, 0xffffeffe}
	};
	size_t imageBytes = 2 * 786432;
	bool foreignSecond = false;
};

static OwnerRange
MrtRange(uint64_t handle, uint64_t base, size_t span, uint64_t addr, size_t bytes)
{
	return {handle, true, base, span, addr, bytes, addr - base};
}

static bool
CopyMrtState(void* context, uint64_t addr, size_t bytes, void* dst, OwnerRange& owner)
{
	const MrtFixture& fixture = *(const MrtFixture*)context;
	for (unsigned i = 0; i < 2; ++i) {
		if (addr == UINT64_C(0xc0050040) + 4 * i && bytes == 4) {
			owner = MrtRange(65, 0xc0000000, 0x60000, addr, bytes);
			WriteDword((uint8_t*)dst, fixture.entries[i]);
			return true;
		}
		if (addr == UINT64_C(0x100003040) + 64 * i && bytes == 64) {
			owner = MrtRange(63, UINT64_C(0x100000000), 0x4000, addr, bytes);
			for (unsigned j = 0; j < 16; ++j)
				WriteSurfaceDword((uint8_t*)dst, j, fixture.surfaces[i][j]);
			return true;
		}
	}
	return false;
}

static bool
ResolveMrtImage(void* context, uint64_t addr, size_t bytes, OwnerRange& owner)
{
	const MrtFixture& fixture = *(const MrtFixture*)context;
	const uint64_t base = UINT64_C(0xeffefbe00000);
	if (addr != base && addr != base + 786432)
		return false;
	owner = MrtRange(86, base, fixture.imageBytes, addr, bytes);
	owner.clientOwned = addr == base || !fixture.foreignSecond;
	return true;
}

static void
TestResolvesCapturedDualColorTargets()
{
	Analyzer::Analysis draw;
	ShaderPolicy::Analysis shader;
	FakeMemory unused;
	Initialize(draw, shader, unused);
	draw.drawState.stateBaseAddress.values.surfaceState.address = 0xc0050000;
	draw.drawState.renderStages.pixel.bindingTablePointerOffset = 0x40;
	draw.drawState.renderStages.pixel.bindingTableEntryCount = 2;
	shader.instructionCount = 2;
	shader.renderTargetWriteCount = 2;
	shader.renderTargetBindingMask = 3;
	Validator::ShaderEvidence evidence = {&shader, 0x200000, 32, true};
	MrtFixture fixture;
	Validator::Metadata first, second;
	auto resolve = [&]() {
		return Validator::ResolveDualColorTargets(draw, evidence, CopyMrtState,
			ResolveMrtImage, &fixture, first, second);
	};
	assert(resolve() == Validator::kSuccess);
	assert(first.Target().handle == 86 && second.Target().handle == 86);
	assert(first.Target().offset == 0 && second.Target().offset == 786432);
	assert(first.Target().requestedBytes == 786432 && second.Target().requestedBytes == 786432);
	assert(Validator::Resolve(draw, evidence, CopyMrtState, ResolveMrtImage,
		&fixture, first) == Validator::kMultipleRenderTargets);
	fixture.foreignSecond = true;
	assert(resolve() == Validator::kInvalidOwnerRange);
	assert(first.Target().handle == 0 && second.Target().handle == 0);
	fixture.foreignSecond = false;
	--fixture.imageBytes;
	assert(resolve() == Validator::kUndersizedAllocation);
	++fixture.imageBytes;
	fixture.surfaces[1][8] = fixture.surfaces[0][8];
	assert(resolve() == Validator::kMetadataMismatch);
	assert(first.Target().handle == 0 && second.Target().handle == 0);
	fixture = MrtFixture();
	fixture.entries[1] = fixture.entries[0];
	assert(resolve() == Validator::kMetadataMismatch);
	fixture = MrtFixture();
	shader.renderTargetWriteCount = 1;
	assert(resolve() == Validator::kInvalidShaderEffect);
}

static void
TestLinearUintClearTarget()
{
	Analyzer::Analysis draw = {};
	ShaderPolicy::Analysis shader = {};
	FakeMemory memory = {};
	Initialize(draw, shader, memory);
	draw.drawState.singleDirectDraw = false;
	draw.drawCount = 1;
	draw.rectangleClear.valid = draw.drawState.rectangleClear = true;
	draw.drawState.renderStages.pixel.bindingTableEntryCount = 1;
	shader.renderTargetBindingMask = 1;
	memory.tableAddress -= 12;
	Validator::Metadata metadata;
	auto resolve = [&]() {
		return ResolveWithEvidence(draw, shader, memory, metadata, true, 0x200000);
	};
	for (uint32_t width : {1u, 17u, 256u, 1025u}) {
		const size_t bytes = width * 16;
		memory.targetBytes = bytes;
		EncodeLinearRgba8Target(memory.surfaceState, memory.targetAddress, width, 1, bytes);
		WriteSurfaceDword(memory.surfaceState, 0, 0x20094000);
		assert(resolve() == Validator::kSuccess);
		assert(metadata.RenderFootprint().MainImageBytes() == bytes);
		assert(metadata.Target().requestedBytes == bytes);
		uint8_t relocated[64];
		memcpy(relocated, memory.surfaceState, sizeof(relocated));
		WriteSurfaceDword(relocated, 8, 0x400000);
		assert(Validator::ValidateRelocatedTargetDescriptor(metadata, relocated,
			sizeof(relocated), 0x400000, bytes));
		WriteSurfaceDword(relocated, 8, 0x400010);
		assert(!Validator::ValidateRelocatedTargetDescriptor(metadata, relocated,
			sizeof(relocated), 0x400010, bytes));
		WriteSurfaceDword(relocated, 8, 0x400000);
		WriteSurfaceDword(relocated, 3, bytes + 15);
		assert(!Validator::ValidateRelocatedTargetDescriptor(metadata, relocated,
			sizeof(relocated), 0x400000, bytes));
		memory.targetBytes--;
		assert(resolve() == Validator::kUndersizedAllocation);
		memory.targetBytes++;
		memory.foreignTarget = true;
		assert(resolve() == Validator::kInvalidOwnerRange);
		memory.foreignTarget = false;
		WriteSurfaceDword(memory.surfaceState, 3, bytes + 15);
		assert(resolve() == Validator::kUnsupportedSurface);
		WriteSurfaceDword(memory.surfaceState, 3, bytes - 1);
		WriteSurfaceDword(memory.surfaceState, 2, (width - 1) | 0x10000);
		assert(resolve() == Validator::kUnsupportedSurface);
	}
	WriteSurfaceDword(memory.surfaceState, 2, 1024);
	draw.rectangleClear.valid = draw.drawState.rectangleClear = false;
	draw.drawState.singleDirectDraw = true;
	assert(resolve() == Validator::kUnsupportedSurface);
}


static void
TestShortLinearCopyTarget()
{
	Analyzer::Analysis draw = {};
	ShaderPolicy::Analysis shader = {};
	FakeMemory memory = {};
	Initialize(draw, shader, memory);
	draw.drawState.singleDirectDraw = false;
	draw.drawCount = 1;
	draw.rectangleCopy.valid = true;
	draw.drawState.renderStages.pixel.bindingTableEntryCount = 2;
	draw.drawState.renderStages.sbe.stateKnown = true;
	draw.drawState.renderStages.sbe.outputAttributeCount = 2;
	shader.renderTargetBindingMask = 1;
	shader.instructionCount = 15;
	shader.usesSamplerLoadLz = true;
	shader.samplerSendCount = shader.uniquePairCount = shader.bindingTableCount = 1;
	shader.samplerIndexMask = shader.samplerIndexMaskByBindingTable[1] = 1;
	memory.tableAddress -= 12;
	memory.targetAddress = 0x300010;
	memory.targetBytes = 64;
	EncodeLinearRgba8Target(memory.surfaceState, memory.targetAddress, 4, 1, 64);
	WriteSurfaceDword(memory.surfaceState, 0, 0x20094000);
	Validator::Metadata metadata;
	Validator::ShaderEvidence evidence = {&shader, 0x200000, 240, true};
	auto resolve = [&]() {
		return Validator::Resolve(draw, evidence, CopyRange, ResolveWriteRange, &memory, metadata);
	};
	assert(resolve() == Validator::kSuccess);
	assert(metadata.RenderFootprint().layout == Validator::kShortLinearCopyUintTarget);
	assert(metadata.RenderFootprint().MainImageBytes() == 64);
	assert(metadata.Target().requestedBytes == 64 && metadata.Target().requestedAddress == 0x300010);
	assert(metadata.RenderFootprint().BaseAlignment() == 4096);
	uint8_t relocated[64];
	memcpy(relocated, memory.surfaceState, 64);
	WriteSurfaceDword(relocated, 8, 0x400000);
	assert(Validator::ValidateRelocatedTargetDescriptor(metadata, relocated, 64, 0x400000, 64));
	assert(!Validator::ValidateRelocatedTargetDescriptor(metadata, relocated, 64, 0x400000, 4096));
	WriteSurfaceDword(relocated, 8, 0x400010);
	assert(!Validator::ValidateRelocatedTargetDescriptor(metadata, relocated, 64, 0x400010, 64));
	WriteSurfaceDword(relocated, 8, 0x400000);
	WriteSurfaceDword(relocated, 3, 79);
	assert(!Validator::ValidateRelocatedTargetDescriptor(metadata, relocated, 64, 0x400000, 64));
	memory.targetBytes = 63;
	assert(resolve() == Validator::kUndersizedAllocation);
	memory.targetBytes = 64;
	memory.foreignTarget = true;
	assert(resolve() == Validator::kInvalidOwnerRange);
	memory.foreignTarget = false;
	draw.drawState.renderStages.sbe.outputAttributeCount = 3;
	assert(resolve() == Validator::kUnsupportedSurface);
	draw.drawState.renderStages.sbe.outputAttributeCount = 2;
	evidence.programBytes = 224;
	assert(resolve() == Validator::kInvalidShaderEffect);
	assert(metadata.Target().handle == 0);
}

int
main()
{
	TestLinearUintClearTarget();
	TestShortLinearCopyTarget();
	TestCapturedYMajorUint4IsAcceptedOnlyByTransferResolve();
	TestResolvesOneFragmentRenderTargetToACompleteWritableAllocation();
	TestResolvesBoundedLinearRgba8RenderTarget();
	TestResolvesV52YsRgba8RenderTargetToItsExactAllocation();
	TestResolvesCapturedSingleLayerYsRenderTarget();
	TestResolvesCapturedDualColorTargets();
	TestResolvesCanonicalLinearTargetAndRejectsInvalidHighBits();
	TestRejectsIllegalLinearTargetFootprintsButKeepsYTargetPath();
	TestRejectsAbsentOrMultipleRenderTargets();
	TestRejectsUnsupportedBindingIndexAndMisalignedEntry();
	TestRejectsUnsupportedSurfaceAndUndersizedOrForeignTarget();
	TestRejectsStaleDescriptorOwnerAndOverflowingHeapAddress();
	TestRequiresExactShaderEvidenceForAEnabledPixelKernel();
	return 0;
}
