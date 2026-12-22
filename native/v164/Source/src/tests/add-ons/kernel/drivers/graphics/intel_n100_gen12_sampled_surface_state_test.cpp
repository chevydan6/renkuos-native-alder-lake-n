// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <IntelN100Gen12SampledSurfaceState.h>

using SurfacePolicy = IntelN100Gen12SampledSurfaceState;


static SurfacePolicy::SurfaceState
MakeSurface(uint16_t format, uint32_t width, uint32_t height,
	uint32_t rowPitchBytes)
{
	SurfacePolicy::SurfaceState state = {};
	state.format = format;
	state.surfaceType = SurfacePolicy::kSurfaceType2D;
	state.tileMode = SurfacePolicy::kTileYMajor;
	state.horizontalAlignmentPixels = format == 192 || format == 193
		|| format == 199 || format == 200 ? 8 : 4;
	state.verticalAlignmentRows = 4;
	state.surfaceArrayEnabled = true;
	state.width = width;
	state.height = height;
	state.rowPitchBytes = rowPitchBytes;
	state.qPitch = (uint16_t)(((height + 3) / 4));
	state.sampleCount = 1;
	state.mipLevelCount = 1;
	state.viewMipLevels = 1;
	state.mipTailStartLevel = 1;
	state.mocs = SurfacePolicy::kInternalTextureMocs;
	state.unormPathInColorPipe = true;
	state.shaderChannelRed = 4;
	state.shaderChannelGreen = 5;
	state.shaderChannelBlue = 6;
	state.shaderChannelAlpha = 7;
	state.auxiliaryMode = SurfacePolicy::kAuxNone;
	state.baseAddress = UINT64_C(0x10000);
	return state;
}


static void
WriteDword(uint8_t* bytes, unsigned index, uint32_t value)
{
	const unsigned offset = index * 4;
	bytes[offset] = value & 0xff;
	bytes[offset + 1] = (value >> 8) & 0xff;
	bytes[offset + 2] = (value >> 16) & 0xff;
	bytes[offset + 3] = (value >> 24) & 0xff;
}


static void
EncodeSurface(const SurfacePolicy::SurfaceState& state, uint8_t* bytes)
{
	memset(bytes, 0, SurfacePolicy::kRenderSurfaceStateBytes);
	const uint32_t horizontalEncoding =
		state.horizontalAlignmentPixels == 4 ? 1 : 2;
	const uint32_t d0 = (uint32_t)state.tileMode << 12
		| horizontalEncoding << 14 | UINT32_C(1) << 16
		| (uint32_t)state.format << 18
		| (state.surfaceArrayEnabled ? UINT32_C(1) << 28 : 0)
		| (uint32_t)state.surfaceType << 29;
	const uint32_t d1 = state.qPitch | (uint32_t)state.mocs << 24
		| (state.unormPathInColorPipe ? UINT32_C(1) << 31 : 0);
	const uint32_t d2 = (state.width - 1)
		| ((state.height - 1) << 16);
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


static void
TestSurfaceFootprintIncludesYTilePaddingAndRowPitch()
{
	SurfacePolicy::SurfaceState state = MakeSurface(199, 65, 33, 512);
	SurfacePolicy::SurfaceFootprint footprint = {};
	assert(SurfacePolicy::ComputeFootprint(state, footprint));
	assert(footprint.bytesPerPixel == 4);
	assert(footprint.minimumRowPitchBytes == 260);
	assert(footprint.tileWidthBytes == 128);
	assert(footprint.tileHeightRows == 32);
	assert(footprint.samplerPaddedHeightRows == 36);
	assert(footprint.paddedHeightRows == 64);
	assert(footprint.physicalSamplerPaddingBytes == UINT64_C(15872));
	assert(footprint.mainImageBytes == UINT64_C(32768));
}


static void
TestCapturedRm002NonTileYsYMajorTexture()
{
	uint8_t descriptor[SurfacePolicy::kRenderSurfaceStateBytes] = {};
	WriteDword(descriptor, 0, UINT32_C(0x331d7000));
	WriteDword(descriptor, 1, UINT32_C(0xe0000010));
	WriteDword(descriptor, 2, UINT32_C(0x003f003f));
	WriteDword(descriptor, 3, UINT32_C(0x000000ff));
	WriteDword(descriptor, 5, UINT32_C(0x00000100));
	WriteDword(descriptor, 7, UINT32_C(0x09770000));
	WriteDword(descriptor, 8, UINT32_C(0xfbec0000));
	WriteDword(descriptor, 9, UINT32_C(0xffffeffe));
	SurfacePolicy::SurfaceState state = {};
	SurfacePolicy::SurfaceFootprint footprint = {};
	assert(SurfacePolicy::Decode(descriptor, sizeof(descriptor), state));
	assert(SurfacePolicy::ComputeFootprint(state, footprint));
	assert(!state.y64k && state.tileMode == SurfacePolicy::kTileYMajor
		&& state.horizontalAlignmentPixels == 4 && state.width == 64
		&& state.height == 64 && state.rowPitchBytes == 256
		&& state.baseAddress == UINT64_C(0xeffefbec0000)
		&& state.baseAddress % SurfacePolicy::kBaseAddressAlignment == 0
		&& footprint.mainImageBytes == UINT64_C(16384));
	state.format = SurfacePolicy::kFormatB8G8R8A8Unorm;
	assert(!SurfacePolicy::Validate(state));
}


static void
TestCommonUncompressedFormatsUseTheSameTiledFootprintRules()
{
	struct FormatCase {
		uint16_t format;
		uint32_t bytesPerPixel;
	};
	const FormatCase formats[] = {
		{320, 1}, {262, 2}, {192, 4}, {193, 4},
		{199, 4}, {200, 4}
	};
	for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); ++i) {
		SurfacePolicy::SurfaceState state = MakeSurface(
			formats[i].format, 9, 7, 128);
		SurfacePolicy::SurfaceFootprint footprint = {};
		assert(SurfacePolicy::ComputeFootprint(state, footprint));
		assert(SurfacePolicy::Validate(state));
		assert(footprint.bytesPerPixel == formats[i].bytesPerPixel);
		assert(footprint.minimumRowPitchBytes == 9 * formats[i].bytesPerPixel);
		assert(footprint.samplerPaddedHeightRows == 8);
		assert(footprint.paddedHeightRows == 32);
		assert(footprint.physicalSamplerPaddingBytes == UINT64_C(3200));
		assert(footprint.physicalSamplerTailPaddingBytes == 0);
		assert(footprint.mainImageBytes == UINT64_C(4096));
	}
}


static void
TestRejectsSamplerFormatsWithUnmodeledPhysicalOverfetch()
{
	const uint16_t threeByteFormats[] = {403, 404, 405, 406, 456, 457};
	for (size_t i = 0; i < sizeof(threeByteFormats)
			/ sizeof(threeByteFormats[0]); ++i) {
		SurfacePolicy::SurfaceState state = MakeSurface(
			threeByteFormats[i], 9, 7, 128);
		SurfacePolicy::SurfaceFootprint footprint = {};
		assert(!SurfacePolicy::Validate(state));
		assert(!SurfacePolicy::ComputeFootprint(state, footprint));
	}
}


static void
TestGpuAddressRangeMustRemainInTheOwnersUnsigned48BitDomain()
{
	SurfacePolicy::SurfaceState state = MakeSurface(199, 16, 8, 128);
	SurfacePolicy::SurfaceFootprint footprint = {};
	state.baseAddress = (UINT64_C(1) << 48) - 4096;
	assert(SurfacePolicy::ComputeFootprint(state, footprint));

	state = MakeSurface(199, 16, 33, 128);
	state.baseAddress = (UINT64_C(1) << 48) - 4096;
	assert(!SurfacePolicy::ComputeFootprint(state, footprint));

	state = MakeSurface(199, 16, 8, 128);
	state.baseAddress = UINT64_C(1) << 48;
	assert(!SurfacePolicy::ComputeFootprint(state, footprint));
	state.baseAddress = UINT64_C(0xffff800000000000);
	assert(!SurfacePolicy::ComputeFootprint(state, footprint));
}


static void
TestAcceptsBothAnvOneLayerSurfaceArrayPaths()
{
	SurfacePolicy::SurfaceState arrayEnabled = MakeSurface(199, 65, 33, 512);
	SurfacePolicy::SurfaceState arrayDisabled = arrayEnabled;
	arrayDisabled.surfaceArrayEnabled = false;
	SurfacePolicy::SurfaceFootprint enabledFootprint = {};
	SurfacePolicy::SurfaceFootprint disabledFootprint = {};
	assert(SurfacePolicy::Validate(arrayEnabled));
	assert(SurfacePolicy::Validate(arrayDisabled));
	assert(SurfacePolicy::ComputeFootprint(arrayEnabled, enabledFootprint));
	assert(SurfacePolicy::ComputeFootprint(arrayDisabled, disabledFootprint));
	assert(enabledFootprint.mainImageBytes == disabledFootprint.mainImageBytes);
	assert(enabledFootprint.samplerPaddedHeightRows
		== disabledFootprint.samplerPaddedHeightRows);
	assert(arrayEnabled.qPitch == arrayDisabled.qPitch);

	uint8_t bytes[SurfacePolicy::kRenderSurfaceStateBytes];
	EncodeSurface(arrayEnabled, bytes);
	SurfacePolicy::SurfaceState decoded = {};
	assert(SurfacePolicy::Decode(bytes, sizeof(bytes), decoded));
	assert(decoded.surfaceArrayEnabled);
	EncodeSurface(arrayDisabled, bytes);
	assert(SurfacePolicy::Decode(bytes, sizeof(bytes), decoded));
	assert(!decoded.surfaceArrayEnabled);
}


static void
TestRejectsNonTileAlignedOrShortPitch()
{
	SurfacePolicy::SurfaceState state = MakeSurface(199, 33, 8, 128);
	SurfacePolicy::SurfaceFootprint footprint = {};
	assert(!SurfacePolicy::ComputeFootprint(state, footprint));

	state = MakeSurface(199, 32, 8, 256);
	state.rowPitchBytes = 255;
	assert(!SurfacePolicy::ComputeFootprint(state, footprint));
}


static void
TestRejectsUnknownCompressedAndUnsupportedFormats()
{
	const uint16_t formats[] = {63, 201, 203, 321, 390, 511, 512, UINT16_MAX};
	for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); ++i) {
		SurfacePolicy::SurfaceState state = MakeSurface(formats[i], 16, 8, 128);
		SurfacePolicy::SurfaceFootprint footprint = {};
		assert(!SurfacePolicy::ComputeFootprint(state, footprint));
	}
}


static void
TestRejectsUnsupportedLayoutAndResourceControls()
{
	SurfacePolicy::SurfaceState state = MakeSurface(199, 16, 8, 128);
	SurfacePolicy::SurfaceFootprint footprint = {};

	state.tileMode = SurfacePolicy::kTileXMajor;
	assert(!SurfacePolicy::ComputeFootprint(state, footprint));
	state = MakeSurface(199, 16, 8, 128);
	state.surfaceType = SurfacePolicy::kSurfaceType3D;
	assert(!SurfacePolicy::ComputeFootprint(state, footprint));
	state = MakeSurface(199, 16, 8, 128);
	state.sampleCount = 4;
	assert(!SurfacePolicy::ComputeFootprint(state, footprint));
	state = MakeSurface(199, 16, 8, 128);
	state.qPitch++;
	assert(!SurfacePolicy::ComputeFootprint(state, footprint));
	state = MakeSurface(199, 16, 8, 128);
	state.auxiliaryMode = SurfacePolicy::kAuxCcsE;
	assert(!SurfacePolicy::ComputeFootprint(state, footprint));
	state = MakeSurface(199, 16, 8, 128);
	state.clearValueAddressEnabled = true;
	assert(!SurfacePolicy::ComputeFootprint(state, footprint));
	state = MakeSurface(199, 16, 8, 128);
	state.mocs = 0;
	assert(!SurfacePolicy::ComputeFootprint(state, footprint));
	state.mocs = 4;
	assert(!SurfacePolicy::ComputeFootprint(state, footprint));
}


static void
TestFootprintFailureDoesNotModifyOutput()
{
	SurfacePolicy::SurfaceState state = MakeSurface(390, 16, 8, 128);
	SurfacePolicy::SurfaceFootprint footprint = {};
	footprint.mainImageBytes = 77;
	footprint.minimumRowPitchBytes = 78;
	assert(!SurfacePolicy::ComputeFootprint(state, footprint));
	assert(footprint.mainImageBytes == 77);
	assert(footprint.minimumRowPitchBytes == 78);
}


static void
TestAllocationFitRequiresTheFullSurfaceRangeInsideOneOwnerAllocation()
{
	SurfacePolicy::SurfaceState state = MakeSurface(199, 65, 33, 512);
	const uint64_t allocationBase = UINT64_C(0x10000);
	assert(SurfacePolicy::FitsAllocation(state, allocationBase, 32768));
	assert(!SurfacePolicy::FitsAllocation(state, allocationBase, 32767));
	assert(!SurfacePolicy::FitsAllocation(state, allocationBase + 4096, 32768));

	state.baseAddress = allocationBase + 4096;
	assert(SurfacePolicy::FitsAllocation(state, allocationBase, 36864));
	assert(!SurfacePolicy::FitsAllocation(state, allocationBase, 36863));
	assert(!SurfacePolicy::FitsAllocation(state, allocationBase + 8192, 65536));
	assert(!SurfacePolicy::FitsAllocation(state, allocationBase, UINT64_MAX));
}


static void
TestDecodeAcceptsTypedGfx120SurfaceAndPreservesOutputOnFailure()
{
	SurfacePolicy::SurfaceState source = MakeSurface(199, 65, 33, 512);
	uint8_t bytes[SurfacePolicy::kRenderSurfaceStateBytes];
	EncodeSurface(source, bytes);

	SurfacePolicy::SurfaceState decoded = {};
	assert(SurfacePolicy::Decode(bytes, sizeof(bytes), decoded));
	assert(decoded.width == 65 && decoded.height == 33);
	assert(decoded.rowPitchBytes == 512);
	assert(decoded.format == 199);
	assert(decoded.surfaceArrayEnabled);
	assert(decoded.qPitch == 9);
	assert(decoded.baseAddress == source.baseAddress);
	assert(decoded.mocs == SurfacePolicy::kInternalTextureMocs);

	decoded.width = 777;
	assert(!SurfacePolicy::Decode(bytes, sizeof(bytes) - 1, decoded));
	assert(decoded.width == 777);
}


static void
TestDecodeRejectsEveryUnsupportedNamedControlAndReservedBit()
{
	SurfacePolicy::SurfaceState source = MakeSurface(199, 16, 8, 128);
	uint8_t validBytes[SurfacePolicy::kRenderSurfaceStateBytes];
	EncodeSurface(source, validBytes);
	const struct DwordBit {
		unsigned dword;
		uint32_t bit;
	} rejected[] = {
		{0, UINT32_C(1) << 0}, {0, UINT32_C(1) << 6},
		{0, UINT32_C(1) << 10}, {0, UINT32_C(1) << 11},
		{1, UINT32_C(1) << 15}, {1, UINT32_C(1) << 16},
		{1, UINT32_C(1) << 17}, {1, UINT32_C(1) << 18},
		{2, UINT32_C(1) << 14}, {2, UINT32_C(1) << 30},
		{3, UINT32_C(1) << 18}, {3, UINT32_C(1) << 19},
		{3, UINT32_C(1) << 20}, {3, UINT32_C(1) << 21},
		{4, UINT32_C(1) << 0}, {5, UINT32_C(1) << 12},
		{6, UINT32_C(1) << 3}, {7, UINT32_C(1) << 12},
		{7, UINT32_C(1) << 31},
		{10, UINT32_C(1) << 0}, {12, UINT32_C(1) << 0},
		{14, UINT32_C(1) << 0}, {15, UINT32_C(1) << 0}
	};

	for (size_t i = 0; i < sizeof(rejected) / sizeof(rejected[0]); ++i) {
		uint8_t bytes[SurfacePolicy::kRenderSurfaceStateBytes];
		memcpy(bytes, validBytes, sizeof(bytes));
		const unsigned offset = rejected[i].dword * 4;
		uint32_t dword = bytes[offset] | ((uint32_t)bytes[offset + 1] << 8)
			| ((uint32_t)bytes[offset + 2] << 16)
			| ((uint32_t)bytes[offset + 3] << 24);
		WriteDword(bytes, rejected[i].dword, dword | rejected[i].bit);

		SurfacePolicy::SurfaceState decoded = {};
		decoded.width = 1234;
		assert(!SurfacePolicy::Decode(bytes, sizeof(bytes), decoded));
		assert(decoded.width == 1234);
	}
}


static void
TestPhysicalV63CanonicalSurfaceAddress()
{
	// RAW_SURFACE at 0x140000040 in V63 acceptance.log.
	uint32_t words[16] = {0x231d7000, 0xe0000040, 0x00ff00ff, 0x3ff,
		0, 0x80100, 0, 0x09770000, 0xfff30000, 0xffffeffe};
	SurfacePolicy::SurfaceState decoded = {};
	SurfacePolicy::SurfaceFootprint footprint = {};
	assert(SurfacePolicy::Decode((uint8_t*)words, sizeof(words), decoded));
	assert(decoded.baseAddress == UINT64_C(0xeffefff30000));
	assert(SurfacePolicy::ComputeFootprint(decoded, footprint));
	assert(footprint.mainImageBytes == 262144);
	assert(SurfacePolicy::FitsAllocation(decoded, UINT64_C(0xeffefff30000), 262144));

	words[9] = 0x0000effe;
	assert(SurfacePolicy::Decode((uint8_t*)words, sizeof(words), decoded));
	assert(decoded.baseAddress == UINT64_C(0xeffefff30000));
	const uint32_t malformed[] = {0x0001effe, 0xfffeeffe, 0xffff7ffe};
	for (size_t i = 0; i < sizeof(malformed) / sizeof(malformed[0]); ++i) {
		words[9] = malformed[i];
		decoded.width = 777;
		assert(!SurfacePolicy::Decode((uint8_t*)words, sizeof(words), decoded));
		assert(decoded.width == 777);
	}
	words[8] = 0xffff0000;
	words[9] = 0xffffffff;
	assert(!SurfacePolicy::Decode((uint8_t*)words, sizeof(words), decoded));
}


int
main()
{
	TestCapturedRm002NonTileYsYMajorTexture();
	TestSurfaceFootprintIncludesYTilePaddingAndRowPitch();
	TestCommonUncompressedFormatsUseTheSameTiledFootprintRules();
	TestRejectsSamplerFormatsWithUnmodeledPhysicalOverfetch();
	TestGpuAddressRangeMustRemainInTheOwnersUnsigned48BitDomain();
	TestAcceptsBothAnvOneLayerSurfaceArrayPaths();
	TestRejectsNonTileAlignedOrShortPitch();
	TestRejectsUnknownCompressedAndUnsupportedFormats();
	TestRejectsUnsupportedLayoutAndResourceControls();
	TestFootprintFailureDoesNotModifyOutput();
	TestAllocationFitRequiresTheFullSurfaceRangeInsideOneOwnerAllocation();
	TestDecodeAcceptsTypedGfx120SurfaceAndPreservesOutputOnFailure();
	TestDecodeRejectsEveryUnsupportedNamedControlAndReservedBit();
	TestPhysicalV63CanonicalSurfaceAddress();
	return 0;
}
