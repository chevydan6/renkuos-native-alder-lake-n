// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_SAMPLER_STATE_H
#define INTEL_N100_GEN12_SAMPLER_STATE_H

#include <stddef.h>
#include <stdint.h>


// Decodes the GFX120 SAMPLER_STATE subset emitted for ordinary normalized
// sampled images by Mesa 26.3.0 ANV.  Border addressing is excluded, but ANV
// still supplies a border-state pointer in each sampler.  Therefore both
// validation and decoding require the dynamic-heap bound and check the full
// 16-byte Gen12 border state at its 64-byte alignment.
// Field meanings and values follow gen120.xml and genX_init_state.c in Mesa
// 26.3.0; this subset does not admit an exact captured sampler profile.
class IntelN100Gen12SamplerState {
public:
	enum FilterMode {
		kFilterNearest = 0,
		kFilterLinear = 1,
		kFilterAnisotropic = 2,
		kFilterMonochrome = 6
	};

	enum MipFilterMode {
		kMipFilterNone = 0,
		kMipFilterNearest = 1,
		kMipFilterLinear = 3
	};

	enum AddressMode {
		kAddressWrap = 0,
		kAddressMirror = 1,
		kAddressClamp = 2,
		kAddressCube = 3,
		kAddressClampBorder = 4,
		kAddressMirrorOnce = 5,
		kAddressHalfBorder = 6,
		kAddressMirror101 = 7
	};

	static const size_t kSamplerStateBytes = 16;
	static const uint32_t kBorderColorAlignment = 64;
	static const uint32_t kBorderColorStateBytes = 16;
	static const uint16_t kMaxAnvLodU4_8 = 14 * 256;
	static const uint8_t kLodPreClampOgl = 2;

	struct SamplerState {
		uint8_t minFilter;
		uint8_t magFilter;
		uint8_t mipFilter;
		uint8_t addressU;
		uint8_t addressV;
		uint8_t addressW;
		uint16_t minLodU4_8;
		uint16_t maxLodU4_8;
		int16_t lodBiasS4_8;
		uint8_t anisotropicAlgorithm;
		uint8_t shadowFunction;
		uint8_t chromaKeyMode;
		uint8_t chromaKeyIndex;
		bool chromaKeyEnabled;
		bool gather4Enabled;
		bool unnormalizedCoordinates;
		uint8_t maximumAnisotropy;
		uint32_t borderColorOffset;
		uint8_t coarseLodQualityMode;
		uint8_t lodPreClampMode;
		uint8_t textureBorderColorMode;
		uint8_t cubeSurfaceControlMode;
		uint8_t lodClampMagnificationMode;
		uint8_t srgbDecodeMode;
		bool samplerDisabled;
		bool cpsLodCompensationEnabled;
		bool returnFilterWeightForNullTexels;
		bool returnFilterWeightForBorderTexels;
		bool reductionTypeEnabled;
		uint8_t reductionType;
		uint8_t trilinearFilterQuality;
		bool minRoundingU;
		bool magRoundingU;
		bool minRoundingV;
		bool magRoundingV;
		bool minRoundingW;
		bool magRoundingW;
		bool lowQualityLodCalculation;
		bool lowQualityFilter;
	};

	static bool Decode(const uint8_t* bytes, size_t size,
		uint64_t dynamicHeapBytes, SamplerState& state)
	{
		return DecodeControls(bytes, size, dynamicHeapBytes, false, state);
	}

	// Offline inspection only. The caller must independently check the
	// single-level 2D view and shader message. Ordinary Decode and Validate
	// still require normalized coordinates.
	static bool InspectPixelNearest(const uint8_t* bytes, size_t size,
		uint64_t dynamicHeapBytes, SamplerState& state)
	{
		return DecodeControls(bytes, size, dynamicHeapBytes, true, state);
	}

	static bool Validate(const SamplerState& state, uint64_t dynamicHeapBytes)
	{
		if (!ValidateControls(state, false)
			|| !ValidateBorderColorRange(state, dynamicHeapBytes))
			return false;
		return true;
	}

	static bool ValidateBorderColorRange(const SamplerState& state,
		uint64_t heapBytes)
	{
		if (state.borderColorOffset % kBorderColorAlignment != 0
			|| heapBytes < kBorderColorStateBytes)
			return false;
		return (uint64_t)state.borderColorOffset
			<= heapBytes - kBorderColorStateBytes;
	}

private:
	static bool DecodeControls(const uint8_t* bytes, size_t size,
		uint64_t dynamicHeapBytes, bool pixel, SamplerState& state)
	{
		if (bytes == NULL || size != kSamplerStateBytes)
			return false;

		const uint32_t d0 = ReadDword(bytes, 0);
		const uint32_t d1 = ReadDword(bytes, 1);
		const uint32_t d2 = ReadDword(bytes, 2);
		const uint32_t d3 = ReadDword(bytes, 3);

		if ((d2 & (UINT32_C(1) << 4)) != 0
			|| (d3 & UINT32_C(0xfa000000)) != 0)
			return false;

		const uint8_t minFilter = (d0 >> 14) & 0x7;
		const uint8_t magFilter = (d0 >> 17) & 0x7;
		const uint8_t mipFilter = (d0 >> 20) & 0x3;
		const uint8_t lodPreClampMode = (d0 >> 27) & 0x3;
		if (!IsFilterEncoding(minFilter) || !IsFilterEncoding(magFilter)
			|| !IsMipFilterEncoding(mipFilter)
			|| (lodPreClampMode != 0 && lodPreClampMode != kLodPreClampOgl))
			return false;

		const uint16_t rawBias = (d0 >> 1) & 0x1fff;
		SamplerState decoded = {};
		decoded.anisotropicAlgorithm = d0 & 0x1;
		decoded.lodBiasS4_8 = (rawBias & 0x1000)
			? (int16_t)(rawBias | 0xe000) : (int16_t)rawBias;
		decoded.minFilter = minFilter;
		decoded.magFilter = magFilter;
		decoded.mipFilter = mipFilter;
		decoded.coarseLodQualityMode = (d0 >> 22) & 0x1f;
		decoded.lodPreClampMode = lodPreClampMode;
		decoded.textureBorderColorMode = (d0 >> 29) & 0x1;
		decoded.cpsLodCompensationEnabled = ((d0 >> 30) & 0x1) != 0;
		decoded.samplerDisabled = ((d0 >> 31) & 0x1) != 0;
		decoded.cubeSurfaceControlMode = d1 & 0x1;
		decoded.shadowFunction = (d1 >> 1) & 0x7;
		decoded.chromaKeyMode = (d1 >> 4) & 0x1;
		decoded.chromaKeyIndex = (d1 >> 5) & 0x3;
		decoded.chromaKeyEnabled = ((d1 >> 7) & 0x1) != 0;
		decoded.maxLodU4_8 = (d1 >> 8) & 0xfff;
		decoded.minLodU4_8 = (d1 >> 20) & 0xfff;
		decoded.lodClampMagnificationMode = d2 & 0x1;
		decoded.srgbDecodeMode = (d2 >> 1) & 0x1;
		decoded.returnFilterWeightForNullTexels = ((d2 >> 2) & 0x1) != 0;
		decoded.returnFilterWeightForBorderTexels = ((d2 >> 3) & 0x1) != 0;
		decoded.gather4Enabled = ((d2 >> 5) & 0x1) != 0;
		decoded.borderColorOffset = d2 & UINT32_C(0xffffffc0);
		decoded.addressW = d3 & 0x7;
		decoded.addressV = (d3 >> 3) & 0x7;
		decoded.addressU = (d3 >> 6) & 0x7;
		decoded.reductionTypeEnabled = ((d3 >> 9) & 0x1) != 0;
		decoded.unnormalizedCoordinates = ((d3 >> 10) & 0x1) != 0;
		decoded.trilinearFilterQuality = (d3 >> 11) & 0x3;
		decoded.minRoundingW = ((d3 >> 13) & 0x1) != 0;
		decoded.magRoundingW = ((d3 >> 14) & 0x1) != 0;
		decoded.minRoundingV = ((d3 >> 15) & 0x1) != 0;
		decoded.magRoundingV = ((d3 >> 16) & 0x1) != 0;
		decoded.minRoundingU = ((d3 >> 17) & 0x1) != 0;
		decoded.magRoundingU = ((d3 >> 18) & 0x1) != 0;
		decoded.maximumAnisotropy = (d3 >> 19) & 0x7;
		decoded.reductionType = (d3 >> 22) & 0x3;
		decoded.lowQualityLodCalculation = ((d3 >> 24) & 0x1) != 0;
		decoded.lowQualityFilter = ((d3 >> 26) & 0x1) != 0;

		if (!ValidateControls(decoded, pixel)
			|| !ValidateBorderColorRange(decoded, dynamicHeapBytes))
			return false;
		state = decoded;
		return true;
	}

	static bool ValidateControls(const SamplerState& state, bool pixel)
	{
		if ((state.minFilter != kFilterNearest
				&& state.minFilter != kFilterLinear)
			|| (state.magFilter != kFilterNearest
				&& state.magFilter != kFilterLinear)
			|| (state.mipFilter != kMipFilterNearest
				&& state.mipFilter != kMipFilterLinear)
			|| !IsSupportedAddressMode(state.addressU)
			|| !IsSupportedAddressMode(state.addressV)
			|| !IsSupportedAddressMode(state.addressW)
			|| state.minLodU4_8 > state.maxLodU4_8
			|| state.minLodU4_8 > kMaxAnvLodU4_8
			|| state.maxLodU4_8 > kMaxAnvLodU4_8
			|| state.lodBiasS4_8 < -4096 || state.lodBiasS4_8 > 4095)
			return false;

		if (state.anisotropicAlgorithm != 0
			|| state.maximumAnisotropy != 0
			|| state.shadowFunction != 0
			|| state.chromaKeyMode != 0 || state.chromaKeyIndex != 0
			|| state.chromaKeyEnabled || state.gather4Enabled
			|| state.unnormalizedCoordinates != pixel)
			return false;

		if (pixel && (state.minFilter != kFilterNearest
				|| state.magFilter != kFilterNearest || state.mipFilter != kMipFilterNearest
				|| state.lodBiasS4_8 || state.minLodU4_8 || state.maxLodU4_8
				|| state.addressU != kAddressClamp || state.addressV != kAddressClamp
				|| state.addressW != kAddressClamp || state.cubeSurfaceControlMode != 1
				|| state.minRoundingU || state.minRoundingV || state.minRoundingW
				|| state.magRoundingU || state.magRoundingV || state.magRoundingW))
			return false;

		if (state.coarseLodQualityMode != 0
			|| state.lodPreClampMode != kLodPreClampOgl
			|| state.textureBorderColorMode != 0
			|| state.cubeSurfaceControlMode > 1
			|| state.samplerDisabled
			|| state.lodClampMagnificationMode != 0
			|| state.srgbDecodeMode != 0
			|| !state.cpsLodCompensationEnabled)
			return false;

		if (state.returnFilterWeightForNullTexels
			|| state.returnFilterWeightForBorderTexels
			|| state.reductionTypeEnabled || state.reductionType != 0
			|| state.trilinearFilterQuality != 0
			|| state.lowQualityLodCalculation || state.lowQualityFilter)
			return false;

		return true;
	}

	static uint32_t ReadDword(const uint8_t* bytes, unsigned index)
	{
		const unsigned offset = index * 4;
		return (uint32_t)bytes[offset]
			| ((uint32_t)bytes[offset + 1] << 8)
			| ((uint32_t)bytes[offset + 2] << 16)
			| ((uint32_t)bytes[offset + 3] << 24);
	}

	static bool IsFilterEncoding(uint8_t value)
	{
		return value == kFilterNearest || value == kFilterLinear
			|| value == kFilterAnisotropic || value == kFilterMonochrome;
	}

	static bool IsMipFilterEncoding(uint8_t value)
	{
		return value == kMipFilterNone || value == kMipFilterNearest
			|| value == kMipFilterLinear;
	}

	static bool IsSupportedAddressMode(uint8_t value)
	{
		return value == kAddressWrap || value == kAddressMirror
			|| value == kAddressClamp || value == kAddressMirrorOnce;
	}
};

#endif // INTEL_N100_GEN12_SAMPLER_STATE_H
