// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_SAMPLED_SURFACE_STATE_H
#define INTEL_N100_GEN12_SAMPLED_SURFACE_STATE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "IntelN100Gen12Y64KRgba8RenderTarget.h"


// Decodes the GFX120 RENDER_SURFACE_STATE subset used for simple sampled
// images. The supported layouts are single-sample, single-level, one-layer
// 2D Y0 surfaces, the exact GFX120 RGBA8 ICL_Ys singleton render-target view,
// and one transfer-only Y-major UINT4 target. Layout and overfetch rules
// follow Mesa 26.3.0 gen120.xml and ISL.
class IntelN100Gen12SampledSurfaceState {
public:
	enum SurfaceFormat {
		kFormatB8G8R8A8Unorm = 192,
		kFormatB8G8R8A8UnormSrgb = 193,
		kFormatR8G8B8A8Unorm = 199,
		kFormatR8G8B8A8UnormSrgb = 200,
		kFormatR8G8Unorm = 262,
		kFormatR8Unorm = 320,
		kFormatR32G32B32A32Uint = 2
	};

	enum SurfaceType {
		kSurfaceType2D = 1,
		kSurfaceType3D = 2
	};

	enum TileMode {
		kTileLinear = 0,
		kTileXMajor = 2,
		kTileYMajor = 3
	};

	enum AuxiliaryMode {
		kAuxNone = 0,
		kAuxCcsE = 5
	};

	static const size_t kRenderSurfaceStateBytes = 64;
	static const uint32_t kYTileWidthBytes = 128;
	static const uint32_t kYTileHeightRows = 32;
	static const uint32_t kBaseAddressAlignment = 4096;
	static const uint32_t kMaxSurfaceWidth = 16384;
	static const uint32_t kMaxSurfaceHeight = 16384;
	static const uint32_t kMaxSurfacePitchBytes = 262144;
	// Mesa 26.3.0 ISL's GFX12 texture policy uses MOCS index 48 (raw field 96).
	static const uint32_t kInternalTextureMocs = 96;
	static const uint64_t kGpuAddressLimitExclusive = UINT64_C(1) << 48;
	static const uint32_t kSamplerImageAlignmentRows = 4;
	static const uint32_t kQPitchEncodingRows = 4;
	static const uint32_t kPhysicalTileBytes = 4096;

	struct SurfaceState {
		uint16_t format;
		uint8_t surfaceType;
		uint8_t tileMode;
		bool y64k;
		uint8_t horizontalAlignmentPixels;
		uint8_t verticalAlignmentRows;
		uint8_t renderCacheReadWriteMode;
		bool samplerL2BypassModeDisable;
		bool surfaceArrayEnabled;
		uint32_t width;
		uint32_t height;
		uint32_t rowPitchBytes;
		uint8_t sampleCount;
		uint8_t mipLevelCount;
		uint8_t viewBaseMipLevel;
		uint8_t viewMipLevels;
		uint8_t mipTailStartLevel;
		uint8_t baseMipLevel;
		uint8_t surfaceMinLod;
		// GFX120 SurfaceQPitch, encoded in four-row units.
		uint16_t qPitch;
		uint8_t mocs;
		bool unormPathInColorPipe;
		uint16_t resourceMinLodU4_8;
		uint8_t shaderChannelRed;
		uint8_t shaderChannelGreen;
		uint8_t shaderChannelBlue;
		uint8_t shaderChannelAlpha;
		bool depthStencilResource;
		bool nullProbingEnabled;
		bool standardTilingModeExtensions;
		uint8_t tileAddressMappingMode;
		uint8_t tiledResourceMode;
		uint8_t auxiliaryMode;
		uint64_t auxiliaryBaseAddress;
		bool memoryCompressionEnabled;
		bool clearValueAddressEnabled;
		uint64_t clearValueAddress;
		uint64_t baseAddress;
		uint8_t encodedBytes[kRenderSurfaceStateBytes];
	};

	struct SurfaceFootprint {
		uint32_t bytesPerPixel;
		uint32_t minimumRowPitchBytes;
		uint32_t tileWidthBytes;
		uint32_t tileHeightRows;
		// ISL sampler row alignment before the physical Y0 tile rounding.
		uint32_t samplerPaddedHeightRows;
		// Complete Y0 tile-rounded height used by the allocation estimate.
		uint32_t paddedHeightRows;
		// Padding beyond rowPitchBytes * height, already included in
		// mainImageBytes, including the tail field below.  Do not add this
		// field to mainImageBytes again.
		uint64_t physicalSamplerPaddingBytes;
		// Detail of physicalSamplerPaddingBytes: ISL's separately appended,
		// tile-rounded last-row overfetch padding.
		uint64_t physicalSamplerTailPaddingBytes;
		// Complete conservative allocation size: tile rounding and tail
		// overfetch are both included.
		uint64_t mainImageBytes;
	};

	static bool Decode(const uint8_t* bytes, size_t size, SurfaceState& state)
	{
		return DecodeImpl(bytes, size, state, false);
	}

	// Transfer-only decode for the captured GFX120 Y-major UINT4 destination.
	// Ordinary render-target and sampled views continue to use Decode().
	static bool DecodeTransferTarget(const uint8_t* bytes, size_t size,
		SurfaceState& state)
	{
		return DecodeImpl(bytes, size, state, true)
			&& IsTransferUint4Target(state);
	}

private:
	static bool DecodeImpl(const uint8_t* bytes, size_t size,
		SurfaceState& state, bool allowYMajorUint4)
	{
		if (bytes == NULL || size != kRenderSurfaceStateBytes)
			return false;

		uint32_t d[16];
		for (unsigned i = 0; i < 16; ++i)
			d[i] = ReadDword(bytes, i);

		// Unsupported named controls and reserved bits must remain zero.  This
		// subset rejects controls for cube, media, multisample, auxiliary, or
		// clear-color views.  SurfaceArray is handled below because both ANV
		// one-layer encodings are valid.
		// These masks follow the named GenXML fields.  Dword 0's low twelve
		// bits are defined controls; this subset requires them all to be zero.
		// Dword 1's mask rejects sample-tap, double-fetch, and corner-texel
		// controls plus reserved bit 16.  Dword 3's depth field must be zero
		// for this 2D surface.  Dwords 2 and 7 use reserved-bit masks only.
		const uint32_t kDword0UnsupportedControls = UINT32_C(0x00000fff);
		const uint32_t kDword1UnsupportedControls = UINT32_C(0x00068000);
		const uint32_t kDword1ReservedMask = UINT32_C(0x00010000);
		const uint32_t kDword2ReservedMask = UINT32_C(0x4000c000);
		const uint32_t kDword3UnsupportedDepth = UINT32_C(0xffe00000);
		const uint32_t kDword7ReservedMask = UINT32_C(0x3000f000);
		const uint32_t kDword7UnsupportedCompressionMode = UINT32_C(0x80000000);
		if ((d[0] & kDword0UnsupportedControls) != 0
			|| (d[1] & kDword1UnsupportedControls) != 0
			|| (d[1] & kDword1ReservedMask) != 0
			|| (d[2] & kDword2ReservedMask) != 0
			|| (d[3] & kDword3UnsupportedDepth) != 0
			|| d[4] != 0
			|| (d[5] != UINT32_C(0x00000100)
				&& d[5] != UINT32_C(0x00080100))
			|| d[6] != 0
			|| (d[7] & kDword7ReservedMask) != 0
			|| (d[7] & kDword7UnsupportedCompressionMode) != 0
			|| d[10] != 0 || d[11] != 0 || d[12] != 0 || d[13] != 0
			|| d[14] != 0 || d[15] != 0)
			return false;

		const uint8_t tileEncoding = (d[0] >> 12) & 0x3;
		const uint8_t horizontalEncoding = (d[0] >> 14) & 0x3;
		const uint8_t verticalEncoding = (d[0] >> 16) & 0x3;
		const uint8_t surfaceType = (d[0] >> 29) & 0x7;
		const uint8_t sampleEncoding = (d[4] >> 3) & 0x7;
		if ((tileEncoding != 0 && tileEncoding != 2 && tileEncoding != 3)
			|| horizontalEncoding == 0 || verticalEncoding == 0
			|| surfaceType == 6 || surfaceType > 7 || sampleEncoding > 4)
			return false;

		static const uint8_t kAlignmentPixels[] = {0, 4, 8, 16};
		static const uint8_t kSampleCounts[] = {1, 2, 4, 8, 16};
		SurfaceState decoded = {};
		decoded.format = (d[0] >> 18) & 0x3ff;
		decoded.surfaceType = surfaceType;
		decoded.tileMode = tileEncoding;
		decoded.horizontalAlignmentPixels =
			kAlignmentPixels[horizontalEncoding];
		decoded.verticalAlignmentRows = kAlignmentPixels[verticalEncoding];
		decoded.renderCacheReadWriteMode = (d[0] >> 8) & 1;
		decoded.samplerL2BypassModeDisable = ((d[0] >> 9) & 1) != 0;
		decoded.surfaceArrayEnabled = ((d[0] >> 28) & 1) != 0;
		decoded.qPitch = d[1] & 0x7fff;
		decoded.baseMipLevel = (d[1] >> 19) & 0x1f;
		decoded.mocs = (d[1] >> 24) & 0x7f;
		decoded.unormPathInColorPipe = ((d[1] >> 31) & 1) != 0;
		decoded.width = (d[2] & 0x3fff) + 1;
		decoded.height = ((d[2] >> 16) & 0x3fff) + 1;
		decoded.depthStencilResource = ((d[2] >> 31) & 1) != 0;
		decoded.rowPitchBytes = (d[3] & 0x3ffff) + 1;
		decoded.nullProbingEnabled = ((d[3] >> 18) & 1) != 0;
		decoded.standardTilingModeExtensions = ((d[3] >> 19) & 1) != 0;
		decoded.tileAddressMappingMode = (d[3] >> 20) & 1;
		decoded.sampleCount = kSampleCounts[sampleEncoding];
		decoded.mipLevelCount = (d[5] & 0xf) + 1;
		decoded.surfaceMinLod = (d[5] >> 4) & 0xf;
		decoded.viewBaseMipLevel = decoded.surfaceMinLod;
		decoded.viewMipLevels = decoded.mipLevelCount;
		decoded.mipTailStartLevel = (d[5] >> 8) & 0xf;
		decoded.tiledResourceMode = (d[5] >> 18) & 0x3;
		decoded.y64k = decoded.tiledResourceMode == 2;
		decoded.resourceMinLodU4_8 = d[7] & 0xfff;
		decoded.shaderChannelAlpha = (d[7] >> 16) & 0x7;
		decoded.shaderChannelBlue = (d[7] >> 19) & 0x7;
		decoded.shaderChannelGreen = (d[7] >> 22) & 0x7;
		decoded.shaderChannelRed = (d[7] >> 25) & 0x7;
		decoded.memoryCompressionEnabled = ((d[7] >> 30) & 1) != 0;
		decoded.auxiliaryMode = d[6] & 0x7;
		decoded.auxiliaryBaseAddress =
			(uint64_t)(d[10] & UINT32_C(0xfffff000))
			| ((uint64_t)d[11] << 32);
		decoded.clearValueAddressEnabled = ((d[10] >> 10) & 1) != 0;
		decoded.clearValueAddress = (uint64_t)d[12]
			| ((uint64_t)d[13] << 32);
		const uint64_t encodedBase = (uint64_t)d[8] | ((uint64_t)d[9] << 32);
		// Gen12 may store an upper-half 48-bit PPGTT address with its sign
		// extension. Keep the encoded descriptor for owner-image comparison,
		// but use the 48-bit address for footprint and ownership checks.
		if (encodedBase >= kGpuAddressLimitExclusive
			&& (encodedBase >> 47) != UINT64_C(0x1ffff))
			return false;
		decoded.baseAddress = encodedBase & (kGpuAddressLimitExclusive - 1);
		memcpy(decoded.encodedBytes, bytes, sizeof(decoded.encodedBytes));

		if (!ValidateImpl(decoded, allowYMajorUint4))
			return false;
		state = decoded;
		return true;
	}

public:
	static bool Validate(const SurfaceState& state)
	{
		return ValidateImpl(state, false);
	}

private:
	static bool ValidateImpl(const SurfaceState& state, bool allowYMajorUint4)
	{
		if (state.format == kFormatR32G32B32A32Uint
			&& (!allowYMajorUint4 || state.tileMode != kTileYMajor
				|| state.tiledResourceMode != 0))
			return false;
		if (state.y64k) {
			IntelN100Gen12Y64KRgba8RenderTarget::Footprint y64k = {};
			return state.tileMode == kTileYMajor
				&& state.tiledResourceMode == 2
				&& state.format == kFormatR8G8B8A8Unorm
				&& state.mocs == kInternalTextureMocs
				&& state.sampleCount == 1 && state.mipLevelCount == 1
				&& state.viewBaseMipLevel == 0 && state.viewMipLevels == 1
				&& state.mipTailStartLevel == 1 && state.baseMipLevel == 0
				&& state.surfaceMinLod == 0
				&& state.baseAddress % IntelN100Gen12Y64KRgba8RenderTarget::kBaseAlignment == 0
				&& IntelN100Gen12Y64KRgba8RenderTarget::DecodeSingletonView(
					state.encodedBytes, kRenderSurfaceStateBytes, y64k)
				&& y64k.width == state.width && y64k.height == state.height
				&& y64k.rowPitchBytes == state.rowPitchBytes
				&& y64k.baseAddress == state.baseAddress;
		}
		if (state.tiledResourceMode != 0)
			return false;
		uint32_t bytesPerPixel = 0;
		if (!GetBytesPerPixel(state.format, bytesPerPixel, allowYMajorUint4))
			return false;

		const uint8_t expectedHorizontalAlignment = bytesPerPixel == 4 ? 8 : 4;
		// Retained RM002 capture uses the ordinary, non-ICL_Ys Y-major layout
		// with HALIGN_4 for RGBA8. Keep the stricter expected alignment for the
		// other formats while accepting this observed GFX120 descriptor form.
		const bool horizontalAlignmentValid =
			state.horizontalAlignmentPixels == expectedHorizontalAlignment
			|| (state.format == kFormatR8G8B8A8Unorm && state.horizontalAlignmentPixels == 4);
		uint32_t samplerPaddedHeightRows;
		if (!AlignUp(state.height, kSamplerImageAlignmentRows,
				samplerPaddedHeightRows))
			return false;
		const uint16_t expectedQPitch =
			(uint16_t)(samplerPaddedHeightRows / kQPitchEncodingRows);
		uint64_t minimumRowPitchBytes;
		if (state.surfaceType != kSurfaceType2D
			|| state.tileMode != kTileYMajor
			|| !horizontalAlignmentValid
			|| state.verticalAlignmentRows != 4
			|| state.renderCacheReadWriteMode != 0
			|| state.samplerL2BypassModeDisable
			|| state.width == 0 || state.width > kMaxSurfaceWidth
			|| state.height == 0 || state.height > kMaxSurfaceHeight
			|| state.sampleCount != 1
			|| state.mipLevelCount != 1 || state.viewBaseMipLevel != 0
			|| state.viewMipLevels != 1 || state.mipTailStartLevel != 1
			|| state.baseMipLevel != 0 || state.surfaceMinLod != 0
			|| state.qPitch != expectedQPitch
			|| state.resourceMinLodU4_8 != 0
			|| state.rowPitchBytes == 0
			|| state.rowPitchBytes > kMaxSurfacePitchBytes
			|| state.rowPitchBytes % kYTileWidthBytes != 0
			|| state.mocs != kInternalTextureMocs
			|| !state.unormPathInColorPipe
			|| !ValidShaderChannel(state.shaderChannelRed)
			|| !ValidShaderChannel(state.shaderChannelGreen)
			|| !ValidShaderChannel(state.shaderChannelBlue)
			|| !ValidShaderChannel(state.shaderChannelAlpha)
			|| state.depthStencilResource || state.nullProbingEnabled
			|| state.standardTilingModeExtensions
			|| state.tileAddressMappingMode != 0
			|| state.tiledResourceMode != 0
			|| state.auxiliaryMode != kAuxNone
			|| state.auxiliaryBaseAddress != 0
			|| state.memoryCompressionEnabled
			|| state.clearValueAddressEnabled || state.clearValueAddress != 0
			|| !IsSupportedGpuAddress(state.baseAddress)
			|| state.baseAddress % kBaseAddressAlignment != 0
			|| !CheckedMultiply(state.width, bytesPerPixel,
				minimumRowPitchBytes)
			|| minimumRowPitchBytes > state.rowPitchBytes)
			return false;

		return true;
	}

public:
	static bool ComputeFootprint(const SurfaceState& state,
		SurfaceFootprint& footprint)
	{
		return ComputeFootprintImpl(state, footprint, false);
	}

	static bool ComputeTransferTargetFootprint(const SurfaceState& state,
		SurfaceFootprint& footprint)
	{
		return IsTransferUint4Target(state)
			&& ComputeFootprintImpl(state, footprint, true);
	}

private:
	static bool ComputeFootprintImpl(const SurfaceState& state,
		SurfaceFootprint& footprint, bool allowYMajorUint4)
	{
		if (state.y64k) {
			footprint = {};
			if (!ValidateImpl(state, allowYMajorUint4))
				return false;
			IntelN100Gen12Y64KRgba8RenderTarget::Footprint y64k = {};
			if (!IntelN100Gen12Y64KRgba8RenderTarget::DecodeSingletonView(
					state.encodedBytes, kRenderSurfaceStateBytes, y64k)
				|| y64k.bytes < uint64_t(y64k.rowPitchBytes) * y64k.height)
				return false;
			SurfaceFootprint computed = {};
			computed.bytesPerPixel = 4;
			computed.minimumRowPitchBytes = y64k.width * 4;
			computed.tileWidthBytes = IntelN100Gen12Y64KRgba8RenderTarget::kTileWidthBytes;
			computed.tileHeightRows = IntelN100Gen12Y64KRgba8RenderTarget::kTileHeightRows;
			computed.samplerPaddedHeightRows = y64k.height;
			computed.paddedHeightRows = y64k.paddedHeightRows;
			computed.physicalSamplerPaddingBytes = y64k.bytes
				- uint64_t(y64k.rowPitchBytes) * y64k.height;
			computed.mainImageBytes = y64k.bytes;
			footprint = computed;
			return true;
		}
		if (!ValidateImpl(state, allowYMajorUint4))
			return false;

		uint32_t bytesPerPixel;
		uint64_t minimumRowPitchBytes;
		uint32_t samplerPaddedHeightRows;
		uint32_t paddedHeightRows;
		uint32_t rowAlignmentBytes;
		uint32_t alignedRowPitchBytes;
		uint64_t rowAlignmentBytes64;
		uint64_t tilePaddedBytes;
		uint64_t logicalPitchBytes;
		uint64_t physicalSamplerPaddingBytes;
		uint64_t physicalSamplerTailPaddingBytes;
		uint64_t mainImageBytes;
		uint64_t endAddress;
		if (!GetBytesPerPixel(state.format, bytesPerPixel, allowYMajorUint4)
			|| !CheckedMultiply(state.width, bytesPerPixel,
				minimumRowPitchBytes)
			|| minimumRowPitchBytes > UINT32_MAX
			|| !AlignUp(state.height, kSamplerImageAlignmentRows,
				samplerPaddedHeightRows)
			|| !AlignUp(samplerPaddedHeightRows, kYTileHeightRows,
				paddedHeightRows)
			|| !CheckedMultiply(state.rowPitchBytes, state.height,
				logicalPitchBytes)
			|| !CheckedMultiply(state.rowPitchBytes, paddedHeightRows,
				tilePaddedBytes)
			|| !CheckedMultiply(state.horizontalAlignmentPixels,
				bytesPerPixel, rowAlignmentBytes64)
			|| rowAlignmentBytes64 > UINT32_MAX)
			return false;
		rowAlignmentBytes = (uint32_t)rowAlignmentBytes64;
		if (!AlignUp(state.rowPitchBytes, rowAlignmentBytes,
				alignedRowPitchBytes))
			return false;
		const uint64_t lastRowPaddingBytes =
			alignedRowPitchBytes - state.rowPitchBytes;
		if (!AlignUp64(lastRowPaddingBytes, kPhysicalTileBytes,
				physicalSamplerTailPaddingBytes)
			|| tilePaddedBytes < logicalPitchBytes
			|| !CheckedAdd(tilePaddedBytes - logicalPitchBytes,
				physicalSamplerTailPaddingBytes, physicalSamplerPaddingBytes)
			|| !CheckedAdd(logicalPitchBytes,
				physicalSamplerPaddingBytes, mainImageBytes)
			|| !CheckedAdd(state.baseAddress, mainImageBytes, endAddress)
			|| endAddress > kGpuAddressLimitExclusive)
			return false;

		SurfaceFootprint computed = {};
		computed.bytesPerPixel = bytesPerPixel;
		computed.minimumRowPitchBytes = (uint32_t)minimumRowPitchBytes;
		computed.tileWidthBytes = kYTileWidthBytes;
		computed.tileHeightRows = kYTileHeightRows;
		computed.samplerPaddedHeightRows = samplerPaddedHeightRows;
		computed.paddedHeightRows = paddedHeightRows;
		computed.physicalSamplerPaddingBytes = physicalSamplerPaddingBytes;
		computed.physicalSamplerTailPaddingBytes =
			physicalSamplerTailPaddingBytes;
		computed.mainImageBytes = mainImageBytes;
		footprint = computed;
		return true;
	}

public:
	static bool FitsAllocation(const SurfaceState& state,
		uint64_t allocationBase, uint64_t allocationBytes)
	{
		return FitsAllocationImpl(state, allocationBase, allocationBytes,
			false);
	}

	static bool FitsTransferTargetAllocation(const SurfaceState& state,
		uint64_t allocationBase, uint64_t allocationBytes)
	{
		return IsTransferUint4Target(state)
			&& FitsAllocationImpl(state, allocationBase, allocationBytes, true);
	}

private:
	static bool FitsAllocationImpl(const SurfaceState& state,
		uint64_t allocationBase, uint64_t allocationBytes,
		bool allowYMajorUint4)
	{
		SurfaceFootprint footprint = {};
		if (allocationBase >= kGpuAddressLimitExclusive
			|| allocationBytes == 0
			|| allocationBytes > kGpuAddressLimitExclusive - allocationBase
			|| !ComputeFootprintImpl(state, footprint, allowYMajorUint4)
			|| state.baseAddress < allocationBase)
			return false;

		const uint64_t offset = state.baseAddress - allocationBase;
		return offset <= allocationBytes
			&& footprint.mainImageBytes <= allocationBytes - offset;
	}

private:
	static bool IsTransferUint4Target(const SurfaceState& state)
	{
		return state.format == kFormatR32G32B32A32Uint
			&& state.tileMode == kTileYMajor && state.tiledResourceMode == 0;
	}

	static uint32_t ReadDword(const uint8_t* bytes, unsigned index)
	{
		const unsigned offset = index * 4;
		return (uint32_t)bytes[offset]
			| ((uint32_t)bytes[offset + 1] << 8)
			| ((uint32_t)bytes[offset + 2] << 16)
			| ((uint32_t)bytes[offset + 3] << 24);
	}

	static bool GetBytesPerPixel(uint16_t format, uint32_t& bytesPerPixel,
		bool allowYMajorUint4 = false)
	{
		switch (format) {
			case kFormatR32G32B32A32Uint:
				if (!allowYMajorUint4)
					return false;
				bytesPerPixel = 16;
				return true;
			case kFormatR8Unorm:
				bytesPerPixel = 1;
				return true;

			case kFormatR8G8Unorm:
				bytesPerPixel = 2;
				return true;

			case kFormatB8G8R8A8Unorm:
			case kFormatB8G8R8A8UnormSrgb:
			case kFormatR8G8B8A8Unorm:
			case kFormatR8G8B8A8UnormSrgb:
				bytesPerPixel = 4;
				return true;

			default:
				return false;
		}
	}

	static bool ValidShaderChannel(uint8_t channel)
	{
		return channel == 0 || channel == 1
			|| (channel >= 4 && channel <= 7);
	}

	static bool IsSupportedGpuAddress(uint64_t address)
	{
		return address < kGpuAddressLimitExclusive;
	}

	static bool CheckedMultiply(uint64_t a, uint64_t b, uint64_t& result)
	{
		if (b != 0 && a > UINT64_MAX / b)
			return false;
		result = a * b;
		return true;
	}

	static bool CheckedAdd(uint64_t a, uint64_t b, uint64_t& result)
	{
		if (a > UINT64_MAX - b)
			return false;
		result = a + b;
		return true;
	}

	static bool AlignUp(uint32_t value, uint32_t alignment, uint32_t& result)
	{
		if (alignment == 0 || value > UINT32_MAX - (alignment - 1))
			return false;
		result = ((value + alignment - 1) / alignment) * alignment;
		return true;
	}

	static bool AlignUp64(uint64_t value, uint32_t alignment, uint64_t& result)
	{
		if (alignment == 0 || value > UINT64_MAX - (alignment - 1))
			return false;
		result = ((value + alignment - 1) / alignment) * alignment;
		return true;
	}
};

#endif // INTEL_N100_GEN12_SAMPLED_SURFACE_STATE_H
