// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_Y64K_RGBA8_RENDER_TARGET_H
#define INTEL_N100_GEN12_Y64K_RGBA8_RENDER_TARGET_H

#include <stddef.h>
#include <stdint.h>

// Narrow GFX120 ICL_Ys render-target footprint policy for one 2D
// R8G8B8A8_UNORM level and layer. Sampled Y0 surfaces use the separate
// IntelN100Gen12SampledSurfaceState policy.
class IntelN100Gen12Y64KRgba8RenderTarget {
public:
	static const size_t kStateBytes = 64;
	static const uint64_t kGpuLimit = UINT64_C(1) << 48;
	static const uint32_t kTileWidthBytes = 512;
	static const uint32_t kTileHeightRows = 128;
	static const uint32_t kBaseAlignment = 65536;
	static const uint32_t kMaxWidth = 16384;
	static const uint32_t kMaxHeight = 16384;
	static const uint32_t kMaxPitch = 1u << 18;
	static const uint64_t kMaxSurfaceBytes = UINT64_C(1) << 44;
	struct Footprint {
		uint32_t width;
		uint32_t height;
		uint32_t rowPitchBytes;
		uint32_t paddedHeightRows;
		uint64_t baseAddress;
		uint64_t bytes;
	};

	static bool DecodeAndCompute(const uint8_t* bytes, size_t size,
		Footprint& output)
	{
		return Decode(bytes, size, false, output);
	}

	// Render targets may expose a one-layer array view. The same descriptor
	// validation below still requires the base layer, array size, mip range,
	// depth, and QPitch fields to describe exactly one visible 2D layer.
	static bool DecodeSingletonView(const uint8_t* bytes, size_t size,
		Footprint& output)
	{
		return Decode(bytes, size, true, output);
	}

private:
	static bool Decode(const uint8_t* bytes, size_t size, bool allowSingletonArray,
		Footprint& output)
	{
		output = {};
		if (bytes == NULL || size != kStateBytes)
			return false;
		uint32_t d[16];
		for (unsigned i = 0; i < 16; ++i)
			d[i] = ReadDword(bytes, i);

		// GFX120 descriptor: YMAJOR with 64KB tiled-resource mode (ISL ICL_Ys),
		// HALIGN_4/VALIGN_4, RGBA8 UNORM, 2D, one layer, one mip, one sample.
		if ((d[0] & UINT32_C(0x00000fff)) != 0
			|| (!allowSingletonArray && (d[0] & UINT32_C(0x10000000)) != 0)
			|| ((d[0] >> 12) & 3) != 3
			|| ((d[0] >> 14) & 3) != 1
			|| ((d[0] >> 16) & 3) != 1
			|| ((d[0] >> 18) & 0x3ff) != 199
			|| ((d[0] >> 29) & 7) != 1)
			return false;

		const uint32_t width = (d[2] & 0x3fff) + 1;
		const uint32_t height = ((d[2] >> 16) & 0x3fff) + 1;
		const uint32_t pitch = (d[3] & 0x3ffff) + 1;
		const uint32_t qpitch = d[1] & 0x7fff;
		// Width and height describe visible pixels. Pitch and QPitch cover
		// whole Ys tiles, including partial tiles at the right and bottom.
		const uint32_t paddedHeight = AlignUp(height, kTileHeightRows);
		if (width > kMaxWidth || height > kMaxHeight || pitch > kMaxPitch
			|| pitch < uint64_t(width) * 4
			|| (pitch % kTileWidthBytes) != 0
			|| qpitch != paddedHeight / 4)
			return false;

		const uint32_t mocs = (d[1] >> 24) & 0x7f;
		if ((d[1] & UINT32_C(0x00ff8000)) != 0 || mocs == 0
			|| (d[1] & UINT32_C(0x80000000)) == 0
			|| (d[2] & UINT32_C(0xc000c000)) != 0
			|| (d[3] & UINT32_C(0xfffc0000)) != 0
			|| d[4] != 0 || d[5] != UINT32_C(0x00080100)
			|| d[6] != 0 || d[7] != UINT32_C(0x09770000)
			|| d[10] != 0 || d[11] != 0 || d[12] != 0
			|| d[13] != 0 || d[14] != 0 || d[15] != 0)
			return false;

		const uint64_t encodedBase = uint64_t(d[8]) | (uint64_t(d[9]) << 32);
		if (encodedBase >= kGpuLimit
			&& (encodedBase >> 47) != UINT64_C(0x1ffff))
			return false;
		const uint64_t base = encodedBase & (kGpuLimit - 1);
		const uint64_t tileRows = paddedHeight / kTileHeightRows;
		const uint64_t tileColumns = pitch / kTileWidthBytes;
		uint64_t tileCount;
		uint64_t footprintBytes;
		if ((base & (kBaseAlignment - 1)) != 0
			|| !CheckedMultiply(tileRows, tileColumns, tileCount)
			|| !CheckedMultiply(tileCount, kBaseAlignment, footprintBytes)
			|| footprintBytes == 0 || footprintBytes > kMaxSurfaceBytes
			|| footprintBytes > kGpuLimit - base)
			return false;

		output = {width, height, pitch, paddedHeight, base, footprintBytes};
		return true;
	}

	public:
	static bool FitsAllocation(const Footprint& footprint,
		uint64_t allocationBase, uint64_t allocationBytes)
	{
		if (footprint.bytes == 0 || footprint.baseAddress >= kGpuLimit
			|| footprint.bytes > kGpuLimit - footprint.baseAddress
			|| allocationBase >= kGpuLimit || allocationBytes == 0
			|| allocationBytes > kGpuLimit - allocationBase
			|| footprint.baseAddress < allocationBase)
			return false;
		const uint64_t offset = footprint.baseAddress - allocationBase;
		return offset <= allocationBytes
			&& footprint.bytes <= allocationBytes - offset;
	}

	private:
	static uint32_t ReadDword(const uint8_t* bytes, unsigned index)
	{
		const unsigned offset = index * 4;
		return uint32_t(bytes[offset]) | (uint32_t(bytes[offset + 1]) << 8)
			| (uint32_t(bytes[offset + 2]) << 16)
			| (uint32_t(bytes[offset + 3]) << 24);
	}

	static uint32_t AlignUp(uint32_t value, uint32_t alignment)
	{
		return (value + alignment - 1) & ~(alignment - 1);
	}

	static bool CheckedMultiply(uint64_t left, uint64_t right,
		uint64_t& result)
	{
		if (left != 0 && right > UINT64_MAX / left)
			return false;
		result = left * right;
		return true;
	}
};

#endif
