// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#include <IntelN100Gen12SamplerState.h>

using SamplerPolicy = IntelN100Gen12SamplerState;


static SamplerPolicy::SamplerState
MakeSampler()
{
	SamplerPolicy::SamplerState state = {};
	state.minFilter = SamplerPolicy::kFilterNearest;
	state.magFilter = SamplerPolicy::kFilterNearest;
	state.mipFilter = SamplerPolicy::kMipFilterNearest;
	state.addressU = SamplerPolicy::kAddressWrap;
	state.addressV = SamplerPolicy::kAddressClamp;
	state.addressW = SamplerPolicy::kAddressMirrorOnce;
	state.lodPreClampMode = SamplerPolicy::kLodPreClampOgl;
	state.cpsLodCompensationEnabled = true;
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
EncodeSampler(const SamplerPolicy::SamplerState& state, uint8_t* bytes)
{
	const uint32_t d0 = (uint32_t)state.anisotropicAlgorithm
		| (((uint16_t)state.lodBiasS4_8 & 0x1fff) << 1)
		| (uint32_t)state.minFilter << 14
		| (uint32_t)state.magFilter << 17
		| (uint32_t)state.mipFilter << 20
		| (uint32_t)state.coarseLodQualityMode << 22
		| (uint32_t)state.lodPreClampMode << 27
		| (uint32_t)state.textureBorderColorMode << 29
		| (state.cpsLodCompensationEnabled ? UINT32_C(1) << 30 : 0)
		| (state.samplerDisabled ? UINT32_C(1) << 31 : 0);
	const uint32_t d1 = (uint32_t)state.cubeSurfaceControlMode
		| (uint32_t)state.shadowFunction << 1
		| (uint32_t)state.chromaKeyMode << 4
		| (uint32_t)state.chromaKeyIndex << 5
		| (state.chromaKeyEnabled ? UINT32_C(1) << 7 : 0)
		| (uint32_t)state.maxLodU4_8 << 8
		| (uint32_t)state.minLodU4_8 << 20;
	const uint32_t d2 = (uint32_t)state.lodClampMagnificationMode
		| (uint32_t)state.srgbDecodeMode << 1
		| (state.returnFilterWeightForNullTexels ? UINT32_C(1) << 2 : 0)
		| (state.returnFilterWeightForBorderTexels ? UINT32_C(1) << 3 : 0)
		| (state.gather4Enabled ? UINT32_C(1) << 5 : 0)
		| state.borderColorOffset;
	const uint32_t d3 = (uint32_t)state.addressW
		| (uint32_t)state.addressV << 3
		| (uint32_t)state.addressU << 6
		| (state.reductionTypeEnabled ? UINT32_C(1) << 9 : 0)
		| (state.unnormalizedCoordinates ? UINT32_C(1) << 10 : 0)
		| (uint32_t)state.trilinearFilterQuality << 11
		| (state.minRoundingW ? UINT32_C(1) << 13 : 0)
		| (state.magRoundingW ? UINT32_C(1) << 14 : 0)
		| (state.minRoundingV ? UINT32_C(1) << 15 : 0)
		| (state.magRoundingV ? UINT32_C(1) << 16 : 0)
		| (state.minRoundingU ? UINT32_C(1) << 17 : 0)
		| (state.magRoundingU ? UINT32_C(1) << 18 : 0)
		| (uint32_t)state.maximumAnisotropy << 19
		| (uint32_t)state.reductionType << 22
		| (state.lowQualityLodCalculation ? UINT32_C(1) << 24 : 0)
		| (state.lowQualityFilter ? UINT32_C(1) << 26 : 0);

	WriteDword(bytes, 0, d0);
	WriteDword(bytes, 1, d1);
	WriteDword(bytes, 2, d2);
	WriteDword(bytes, 3, d3);
}


static void
TestTypedNearestAndLinearSamplerModesAreAccepted()
{
	SamplerPolicy::SamplerState state = MakeSampler();
	assert(SamplerPolicy::Validate(state, 4096));

	state.minFilter = SamplerPolicy::kFilterLinear;
	state.magFilter = SamplerPolicy::kFilterLinear;
	state.mipFilter = SamplerPolicy::kMipFilterLinear;
	assert(SamplerPolicy::Validate(state, 4096));
}


static void
TestRejectsSamplerModesOutsideTheSupportedSubset()
{
	SamplerPolicy::SamplerState state = MakeSampler();
	state.minFilter = SamplerPolicy::kFilterAnisotropic;
	assert(!SamplerPolicy::Validate(state, 4096));

	state = MakeSampler();
	state.anisotropicAlgorithm = 1;
	assert(!SamplerPolicy::Validate(state, 4096));

	state = MakeSampler();
	state.maximumAnisotropy = 1;
	assert(!SamplerPolicy::Validate(state, 4096));

	state = MakeSampler();
	state.shadowFunction = 1;
	assert(!SamplerPolicy::Validate(state, 4096));

	state = MakeSampler();
	state.reductionTypeEnabled = true;
	assert(!SamplerPolicy::Validate(state, 4096));

	state = MakeSampler();
	state.gather4Enabled = true;
	assert(!SamplerPolicy::Validate(state, 4096));

	state = MakeSampler();
	state.unnormalizedCoordinates = true;
	assert(!SamplerPolicy::Validate(state, 4096));

	state = MakeSampler();
	state.addressU = SamplerPolicy::kAddressClampBorder;
	assert(!SamplerPolicy::Validate(state, 4096));

	state = MakeSampler();
	state.mipFilter = SamplerPolicy::kMipFilterNone;
	assert(!SamplerPolicy::Validate(state, 4096));
}


static void
TestLodBoundsMustBeOrderedAndWithinGfx120SamplerRange()
{
	SamplerPolicy::SamplerState state = MakeSampler();
	state.minLodU4_8 = 256;
	state.maxLodU4_8 = 512;
	assert(SamplerPolicy::Validate(state, 4096));

	state.maxLodU4_8 = 255;
	assert(!SamplerPolicy::Validate(state, 4096));

	state = MakeSampler();
	state.maxLodU4_8 = SamplerPolicy::kMaxAnvLodU4_8 + 1;
	assert(!SamplerPolicy::Validate(state, 4096));
}


static void
TestRejectsAnvUnsupportedAndInvalidTypedControls()
{
	SamplerPolicy::SamplerState state = MakeSampler();
	state.cpsLodCompensationEnabled = false;
	assert(!SamplerPolicy::Validate(state, 4096));

	state = MakeSampler();
	state.lodPreClampMode = 0;
	assert(!SamplerPolicy::Validate(state, 4096));

	state = MakeSampler();
	state.textureBorderColorMode = 1;
	assert(!SamplerPolicy::Validate(state, 4096));

	state = MakeSampler();
	state.samplerDisabled = true;
	assert(!SamplerPolicy::Validate(state, 4096));

	state = MakeSampler();
	state.chromaKeyEnabled = true;
	assert(!SamplerPolicy::Validate(state, 4096));

	state = MakeSampler();
	state.reductionType = 1;
	assert(!SamplerPolicy::Validate(state, 4096));
}


static void
TestBorderColorPointerRangeCoversTheWholeGen12State()
{
	SamplerPolicy::SamplerState state = MakeSampler();
	state.borderColorOffset = 64;
	assert(SamplerPolicy::Validate(state, 80));
	assert(!SamplerPolicy::Validate(state, 79));
	assert(SamplerPolicy::ValidateBorderColorRange(state, 80));
	assert(!SamplerPolicy::ValidateBorderColorRange(state, 79));
	state.borderColorOffset = 65;
	assert(!SamplerPolicy::Validate(state, 256));
	assert(!SamplerPolicy::ValidateBorderColorRange(state, 256));
	state.borderColorOffset = 0;
	assert(!SamplerPolicy::Validate(state, 15));
	assert(!SamplerPolicy::ValidateBorderColorRange(state, 15));
}


static void
TestDecodeAcceptsValidStateAndPreservesOutputOnFailure()
{
	SamplerPolicy::SamplerState source = MakeSampler();
	source.minFilter = SamplerPolicy::kFilterLinear;
	source.magFilter = SamplerPolicy::kFilterLinear;
	source.mipFilter = SamplerPolicy::kMipFilterLinear;
	source.minLodU4_8 = 64;
	source.maxLodU4_8 = 768;
	uint8_t bytes[SamplerPolicy::kSamplerStateBytes];
	EncodeSampler(source, bytes);

	SamplerPolicy::SamplerState decoded = {};
	assert(SamplerPolicy::Decode(bytes, sizeof(bytes), 4096, decoded));
	assert(decoded.minFilter == SamplerPolicy::kFilterLinear);
	assert(decoded.maxLodU4_8 == 768);
	assert(SamplerPolicy::Validate(decoded, 4096));

	decoded.minFilter = 77;
	assert(!SamplerPolicy::Decode(bytes, sizeof(bytes) - 1, 4096, decoded));
	assert(decoded.minFilter == 77);
}


static void
TestDecodeRejectsReservedBitsAndUnknownEnumValues()
{
	SamplerPolicy::SamplerState source = MakeSampler();
	uint8_t validBytes[SamplerPolicy::kSamplerStateBytes];
	EncodeSampler(source, validBytes);
	const struct DwordBit {
		unsigned dword;
		uint32_t bit;
	} rejected[] = {
		{2, UINT32_C(1) << 4}, {3, UINT32_C(1) << 31},
		{3, UINT32_C(1) << 25}
	};
	for (size_t i = 0; i < sizeof(rejected) / sizeof(rejected[0]); ++i) {
		uint8_t bytes[SamplerPolicy::kSamplerStateBytes];
		for (unsigned j = 0; j < sizeof(bytes); ++j)
			bytes[j] = validBytes[j];
		const unsigned offset = rejected[i].dword * 4;
		uint32_t dword = bytes[offset] | ((uint32_t)bytes[offset + 1] << 8)
			| ((uint32_t)bytes[offset + 2] << 16)
			| ((uint32_t)bytes[offset + 3] << 24);
		WriteDword(bytes, rejected[i].dword, dword | rejected[i].bit);
		SamplerPolicy::SamplerState decoded = {};
		decoded.minFilter = 99;
	assert(!SamplerPolicy::Decode(bytes, sizeof(bytes), 4096, decoded));
		assert(decoded.minFilter == 99);
	}

	uint8_t invalidEnum[SamplerPolicy::kSamplerStateBytes];
	EncodeSampler(source, invalidEnum);
	WriteDword(invalidEnum, 0, UINT32_C(3) << 14);
	SamplerPolicy::SamplerState decoded = {};
	decoded.magFilter = 88;
	assert(!SamplerPolicy::Decode(invalidEnum, sizeof(invalidEnum), 4096, decoded));
	assert(decoded.magFilter == 88);
}


static void
TestDecodeRequiresTheAlignedBorderStateToFitTheHeap()
{
	SamplerPolicy::SamplerState source = MakeSampler();
	source.borderColorOffset = SamplerPolicy::kBorderColorAlignment;
	uint8_t bytes[SamplerPolicy::kSamplerStateBytes];
	EncodeSampler(source, bytes);
	SamplerPolicy::SamplerState decoded = {};
	decoded.minFilter = 55;
	assert(SamplerPolicy::Decode(bytes, sizeof(bytes), 80, decoded));
	assert(decoded.borderColorOffset == 64);

	decoded.minFilter = 55;
	assert(!SamplerPolicy::Decode(bytes, sizeof(bytes), 79, decoded));
	assert(decoded.minFilter == 55);

	source.borderColorOffset = 65;
	EncodeSampler(source, bytes);
	assert(!SamplerPolicy::Decode(bytes, sizeof(bytes), 256, decoded));
	assert(decoded.minFilter == 55);
}


int
main()
{
	TestTypedNearestAndLinearSamplerModesAreAccepted();
	TestRejectsSamplerModesOutsideTheSupportedSubset();
	TestLodBoundsMustBeOrderedAndWithinGfx120SamplerRange();
	TestRejectsAnvUnsupportedAndInvalidTypedControls();
	TestBorderColorPointerRangeCoversTheWholeGen12State();
	TestDecodeAcceptsValidStateAndPreservesOutputOnFailure();
	TestDecodeRejectsReservedBitsAndUnknownEnumValues();
	TestDecodeRequiresTheAlignedBorderStateToFitTheHeap();
	return 0;
}
