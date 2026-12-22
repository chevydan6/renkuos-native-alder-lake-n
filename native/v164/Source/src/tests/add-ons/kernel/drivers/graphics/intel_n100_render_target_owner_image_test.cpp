// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include <IntelN100Gen12RenderTargetValidator.h>

using Validator = IntelN100Gen12RenderTargetValidator;
using Surface = IntelN100Gen12SampledSurfaceState;
using Effects = IntelN100Gen12ShaderEffectPolicy;
using Analyzer = IntelN100Gen12RenderStreamAnalyzer;

struct SourceMemory {
	uint8_t entry[4];
	uint8_t surface[Surface::kRenderSurfaceStateBytes];
};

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
EncodeSurface(uint8_t* bytes, uint64_t baseAddress)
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
	WriteDword(bytes + 32, (uint32_t)baseAddress);
	WriteDword(bytes + 36, (uint32_t)(baseAddress >> 32));
}

static void
EncodeLinearSurface(uint8_t* bytes, uint64_t baseAddress, uint32_t width,
	uint32_t height, uint32_t pitch)
{
	memset(bytes, 0, Surface::kRenderSurfaceStateBytes);
	WriteDword(bytes + 0, UINT32_C(1) << 14 | UINT32_C(1) << 16
		| UINT32_C(199) << 18 | UINT32_C(1) << 29);
	WriteDword(bytes + 4, ((height + 3) / 4) | UINT32_C(96) << 24
		| UINT32_C(1) << 31);
	WriteDword(bytes + 8, (width - 1) | ((height - 1) << 16));
	WriteDword(bytes + 12, pitch - 1);
	WriteDword(bytes + 20, UINT32_C(0x100));
	WriteDword(bytes + 28, UINT32_C(0x09770000));
	WriteDword(bytes + 32, (uint32_t)baseAddress);
	WriteDword(bytes + 36, (uint32_t)(baseAddress >> 32));
}

static bool
CopySourceState(void* context, uint64_t address, size_t bytes,
	void* destination, Validator::OwnerRange& owner)
{
	SourceMemory& memory = *(SourceMemory*)context;
	const uint8_t* source = NULL;
	if (address == UINT64_C(0x20010c) && bytes == sizeof(memory.entry))
		source = memory.entry;
	else if (address == UINT64_C(0x200240)
		&& bytes == sizeof(memory.surface))
		source = memory.surface;
	else
		return false;
	memcpy(destination, source, bytes);
	owner = {1, true, address, bytes, address, bytes, 0};
	return true;
}

static bool
ResolveSourceTarget(void*, uint64_t address, size_t bytes,
	Validator::OwnerRange& owner)
{
	if (address != UINT64_C(0x300000) || bytes != 4096)
		return false;
	owner = {2, true, address, bytes, address, bytes, 0};
	return true;
}

static bool
ResolveLinearSourceTarget(void*, uint64_t address, size_t bytes,
	Validator::OwnerRange& owner)
{
	if (address != UINT64_C(0x300004) || bytes != 512)
		return false;
	owner = {2, true, address, bytes, address, bytes, 0};
	return true;
}

struct Fixture {
	Analyzer::Analysis sourceDraw;
	Effects::Analysis effects;
	Effects::Analysis vertexEffects;
	SourceMemory sourceMemory;
	Validator::Metadata sourceMetadata;
	Analyzer::Analysis ownerDraw;
	Validator::ShaderEvidence ownerVertexShader;
	Validator::ShaderEvidence ownerShader;
	alignas(4096) uint8_t image[8 * 4096];
	Validator::OwnerImageSpan spans[7];
	Validator::OwnerImageView view;
};

static void
Initialize(Fixture& f)
{
	f = {};
	f.sourceDraw.drawState.captured = true;
	f.sourceDraw.drawState.singleDirectDraw = true;
	f.sourceDraw.drawState.stateBaseAddress.knownBaseMask =
		Analyzer::StateBaseAddressState::kSurfaceStateBase
		| Analyzer::StateBaseAddressState::kInstructionBase;
	f.sourceDraw.drawState.stateBaseAddress.values.instruction.address =
		UINT64_C(0x100000);
	f.sourceDraw.drawState.stateBaseAddress.values.surfaceState.address =
		UINT64_C(0x200000);
	f.sourceDraw.drawState.renderStages.pixel.stateKnown = true;
	f.sourceDraw.drawState.renderStages.pixel.active = true;
	f.sourceDraw.drawState.renderStages.pixel.dispatchEnabled[0] = true;
	f.sourceDraw.drawState.renderStages.pixel.kernelStartPointer[0] = 0x200;
	f.sourceDraw.drawState.renderStages.pixel.bindingTablePointerKnown = true;
	f.sourceDraw.drawState.renderStages.pixel.bindingTablePointerOffset = 0x100;
	f.sourceDraw.drawState.renderStages.pixel.bindingTableEntryCount = 8;
	f.sourceDraw.drawCount = 1;
	f.effects.stage = Effects::kFragmentStage;
	f.effects.instructionCount = 1;
	f.effects.renderTargetWriteCount = 1;
	f.effects.renderTargetBindingMask = UINT32_C(1) << 3;
	f.vertexEffects.stage = Effects::kVertexStage;
	f.vertexEffects.instructionCount = 1;
	f.sourceMemory = {};
	WriteDword(f.sourceMemory.entry, UINT32_C(0x240));
	EncodeSurface(f.sourceMemory.surface, UINT64_C(0x300000));
	Validator::ShaderEvidence sourceEvidence = {
		&f.effects, UINT64_C(0x100200), 16, true};
	assert(Validator::Resolve(f.sourceDraw, sourceEvidence, CopySourceState,
		ResolveSourceTarget, &f.sourceMemory, f.sourceMetadata)
		== Validator::kSuccess);

	f.ownerDraw.drawState.captured = true;
	f.ownerDraw.drawState.singleDirectDraw = true;
	f.ownerDraw.drawState.stateBaseAddress.knownBaseMask =
		Analyzer::StateBaseAddressState::kInstructionBase
		| Analyzer::StateBaseAddressState::kSurfaceStateBase;
	f.ownerDraw.drawState.stateBaseAddress.values.instruction.address =
		UINT64_C(0x800000);
	f.ownerDraw.drawState.stateBaseAddress.values.surfaceState.address =
		UINT64_C(0x804000);
	f.ownerDraw.drawState.renderStages.pixel.stateKnown = true;
	f.ownerDraw.drawState.renderStages.pixel.active = true;
	f.ownerDraw.drawState.renderStages.pixel.dispatchEnabled[0] = true;
	f.ownerDraw.drawState.renderStages.pixel.kernelStartPointer[0] = 0x2000;
	f.ownerDraw.drawState.renderStages.pixel.bindingTablePointerKnown = true;
	f.ownerDraw.drawState.renderStages.pixel.bindingTablePointerOffset = 0;
	f.ownerDraw.drawState.renderStages.pixel.bindingTableEntryCount = 8;
	f.ownerDraw.drawState.renderStages.vertex.stateKnown = true;
	f.ownerDraw.drawState.renderStages.vertex.enabled = true;
	f.ownerDraw.drawState.renderStages.vertex.kernelStartPointer = 0x1000;
	f.ownerDraw.drawCount = 1;
	f.ownerVertexShader = {&f.vertexEffects, UINT64_C(0x801000), 16, true};
	f.ownerShader = {&f.effects, UINT64_C(0x802000), 16, true};
	f.ownerDraw.fetchRangeCount = 1;
	f.ownerDraw.drawState.fetchRangeCount = 1;
	f.ownerDraw.drawState.fetchRanges[0] = {
		0, UINT64_C(0x803010), 16};

	for (size_t i = 0; i < 7; ++i) {
		f.spans[i] = {100 + i, UINT64_C(0x800000) + i * 4096,
			f.image + i * 4096, 4096, 4096, i == 6, i == 0};
	}
	f.spans[0].byteSize = 48;
	memcpy(f.image + 4 * 4096 + 12, f.sourceMemory.entry, 4);
	WriteDword(f.image + 4 * 4096 + 12, UINT32_C(0x1000));
	memcpy(f.image + 5 * 4096, f.sourceMemory.surface,
		Surface::kRenderSurfaceStateBytes);
	WriteDword(f.image + 5 * 4096 + 32, UINT32_C(0x806000));
	WriteDword(f.image + 6 * 4096, UINT32_C(0xabcdef01));
	f.view = {f.image, UINT64_C(0x800000), 7 * 4096, 7 * 4096,
		48, 4096, 99,
		f.spans, 7};
}

static Validator::Result
ResolveOwner(Fixture& f, Validator::Metadata& result)
{
	return Validator::ResolveOwnerImage(f.ownerDraw, f.ownerVertexShader,
		f.ownerShader,
		f.sourceMetadata, f.view, 99, result);
}

static void
TestValidOwnerImageProducesTypedOwnerMetadata()
{
	Fixture f;
	Initialize(f);
	Validator::Metadata ownerMetadata;
	assert(ResolveOwner(f, ownerMetadata) == Validator::kSuccess);
	assert(ownerMetadata.BindingTableIndex() == 3);
	assert(ownerMetadata.BindingTableAddress() == UINT64_C(0x80400c));
	assert(ownerMetadata.SurfaceStateAddress() == UINT64_C(0x805000));
	assert(ownerMetadata.Surface().baseAddress == UINT64_C(0x806000));
	assert(ownerMetadata.Footprint().mainImageBytes == 4096);
	assert(!ownerMetadata.Target().clientOwned);
	assert(!ownerMetadata.SurfaceOwner().clientOwned);
}

static void
TestRejectsAlteredDescriptorBytes()
{
	Fixture f;
	Initialize(f);
	WriteDword(f.image + 5 * 4096, ReadDword(f.image + 5 * 4096)
		^ (UINT32_C(1) << 18));
	Validator::Metadata result;
	assert(ResolveOwner(f, result) == Validator::kMetadataMismatch);
}

static void
TestRejectsStateOutOfImageOrWritableStatePermissions()
{
	Fixture f;
	Initialize(f);
	f.view.spanCount = 5;
	Validator::Metadata result;
	assert(ResolveOwner(f, result) == Validator::kOwnerImageInvalid);
	Initialize(f);
	f.view.lifetimeToken = 98;
	assert(ResolveOwner(f, result) == Validator::kOwnerImageInvalid);
	Initialize(f);
	f.spans[4].gpuWritable = true;
	assert(ResolveOwner(f, result) == Validator::kOwnerImagePermission);
}

static void
TestRejectsUndersizedOrReadOnlyTarget()
{
	Fixture f;
	Initialize(f);
	f.spans[6].byteSize = 2048;
	f.spans[6].mappingBytes = 4096;
	f.view.imageBytes = 6 * 4096 + 2048;
	Validator::Metadata result;
	assert(ResolveOwner(f, result) == Validator::kOwnerTargetTooSmall);
	Initialize(f);
	f.spans[6].byteSize = 4096 + 64;
	f.spans[6].mappingBytes = 8192;
	f.view.imageBytes = 6 * 4096 + 4096 + 64;
	f.view.imageMappingBytes += 4096;
	assert(ResolveOwner(f, result) == Validator::kOwnerTargetTooSmall);
	Initialize(f);
	f.spans[6].gpuWritable = false;
	assert(ResolveOwner(f, result) == Validator::kOwnerImagePermission);
}

static void
TestRelocatesAndRevalidatesLinearTargetDescriptorAndExactWritableSpan()
{
	Fixture f;
	Initialize(f);
	EncodeLinearSurface(f.sourceMemory.surface, UINT64_C(0x300004), 10, 5, 64);
	Validator::ShaderEvidence sourceEvidence = {
		&f.effects, UINT64_C(0x100200), 16, true};
	assert(Validator::Resolve(f.sourceDraw, sourceEvidence, CopySourceState,
		ResolveLinearSourceTarget, &f.sourceMemory, f.sourceMetadata)
		== Validator::kSuccess);
	assert(f.sourceMetadata.RenderFootprint().layout
		== Validator::kLinearRgba8Target);
	assert(f.sourceMetadata.Target().requestedBytes == 512);
	uint8_t relocatedDescriptor[Surface::kRenderSurfaceStateBytes];
	memcpy(relocatedDescriptor, f.sourceMemory.surface,
		sizeof(relocatedDescriptor));
	WriteDword(relocatedDescriptor + 32, UINT32_C(0x806000));
	assert(Validator::ValidateRelocatedTargetDescriptor(f.sourceMetadata,
		relocatedDescriptor, sizeof(relocatedDescriptor), UINT64_C(0x806000),
		512));
	assert(!Validator::ValidateRelocatedTargetDescriptor(f.sourceMetadata,
		relocatedDescriptor, sizeof(relocatedDescriptor), UINT64_C(0x806000),
		511));
	WriteDword(relocatedDescriptor + 12, 67);
	assert(!Validator::ValidateRelocatedTargetDescriptor(f.sourceMetadata,
		relocatedDescriptor, sizeof(relocatedDescriptor), UINT64_C(0x806000),
		512));

	memcpy(f.image + 5 * 4096, f.sourceMemory.surface,
		Surface::kRenderSurfaceStateBytes);
	WriteDword(f.image + 5 * 4096 + 32, UINT32_C(0x806000));
	f.spans[6].gpuAddress = UINT64_C(0x806000);
	f.spans[6].byteSize = 512;
	f.view.imageBytes = 6 * 4096 + 512;
	Validator::Metadata ownerMetadata;
	assert(ResolveOwner(f, ownerMetadata) == Validator::kSuccess);
	assert(ownerMetadata.RenderFootprint().layout
		== Validator::kLinearRgba8Target);
	assert(ownerMetadata.Target().requestedAddress == UINT64_C(0x806000));
	assert(ownerMetadata.Target().requestedBytes == 512);

	WriteDword(f.image + 5 * 4096 + 12, 67);
	assert(ResolveOwner(f, ownerMetadata) == Validator::kMetadataMismatch);
}

int
main()
{
	TestValidOwnerImageProducesTypedOwnerMetadata();
	TestRejectsAlteredDescriptorBytes();
	TestRejectsStateOutOfImageOrWritableStatePermissions();
	TestRejectsUndersizedOrReadOnlyTarget();
	TestRelocatesAndRevalidatesLinearTargetDescriptorAndExactWritableSpan();
	return 0;
}
