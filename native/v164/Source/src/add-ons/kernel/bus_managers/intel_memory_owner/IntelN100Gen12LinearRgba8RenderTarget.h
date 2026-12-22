// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_LINEAR_RGBA8_RENDER_TARGET_H
#define INTEL_N100_GEN12_LINEAR_RGBA8_RENDER_TARGET_H

#include <stddef.h>
#include <stdint.h>

// Narrow GFX120 linear render-target layout policy. This describes descriptor
// bytes and a main-image range; callers must resolve the range to a writable
// owner allocation and hold its VM lease through retirement.
class IntelN100Gen12LinearRgba8RenderTarget {
public:
	static const size_t kStateBytes = 64;
	static const uint64_t kGpuLimit = UINT64_C(1) << 48;
	static const uint32_t kMaxWidth = 16384;
	static const uint32_t kMaxHeight = 16384;
	static const uint32_t kMaxPitch = 1u << 18;
	static const uint64_t kMaxSurfaceBytes = UINT64_C(1) << 44;

	struct Footprint {
		uint32_t width;
		uint32_t height;
		uint32_t rowPitchBytes;
		uint64_t baseAddress;
		uint64_t bytes;
	};

	static bool DecodeAndCompute(const uint8_t* bytes, size_t size,
		Footprint& output)
	{
		output = {};
		if (bytes == NULL || size != kStateBytes)
			return false;
		uint32_t d[16];
		for (unsigned i = 0; i < 16; ++i)
			d[i] = ReadDword(bytes, i);

		// GFX120 RENDER_SURFACE_STATE: linear tile mode, HALIGN_4,
		// VALIGN_4, R8G8B8A8_UNORM format 199, 2D. All dword 0 low
		// controls are off.
		if ((d[0] & UINT32_C(0x00000fff)) != 0
			|| ((d[0] >> 12) & 3) != 0
			|| ((d[0] >> 14) & 3) != 1
			|| ((d[0] >> 16) & 3) != 1
			|| ((d[0] >> 18) & 0x3ff) != 199
			|| ((d[0] >> 29) & 7) != 1)
			return false;

		const uint32_t width = (d[2] & 0x3fff) + 1;
		const uint32_t height = ((d[2] >> 16) & 0x3fff) + 1;
		const uint32_t pitch = (d[3] & 0x3ffff) + 1;
		const uint32_t qpitch = d[1] & 0x7fff;
		if (width > kMaxWidth || height > kMaxHeight || pitch > kMaxPitch)
			return false;
		const uint32_t physicalHeight = Align4(height);
		if (pitch < uint64_t(width) * 4 || (pitch & 3) != 0
			|| qpitch != physicalHeight / 4)
			return false;

		// One sample/layer, base LOD 0, no auxiliary or clear-color state,
		// exact RGBA selectors. ISL may vary SurfaceArray for its workaround.
		const uint32_t mocs = (d[1] >> 24) & 0x7f;
		if ((d[1] & UINT32_C(0x00078000)) != 0 || mocs == 0
			|| (d[1] & UINT32_C(0x80000000)) == 0
			|| (d[2] & UINT32_C(0xc000c000)) != 0
			|| (d[3] & UINT32_C(0xfff80000)) != 0
			|| d[4] != 0 || d[5] != UINT32_C(0x00000100)
			|| d[6] != 0 || (d[7] & UINT32_C(0xf0000fff)) != 0
			|| (d[7] & UINT32_C(0x0fff0000)) != UINT32_C(0x09770000)
			|| d[10] != 0 || d[11] != 0 || d[12] != 0
			|| d[13] != 0 || d[14] != 0 || d[15] != 0)
			return false;

		const uint64_t encodedBase = uint64_t(d[8]) | (uint64_t(d[9]) << 32);
		// ANV packs canonical GPU addresses into the 64-bit descriptor.
		// Leased VM ranges use the corresponding unsigned 48-bit address.
		if (encodedBase >= kGpuLimit && (encodedBase >> 47) != UINT64_C(0x1ffff))
			return false;
		const uint64_t base = encodedBase & (kGpuLimit - 1);
		const uint64_t footprintBytes = uint64_t(pitch) * physicalHeight;
		if ((base & 3) != 0
			|| footprintBytes == 0 || footprintBytes > kMaxSurfaceBytes
			|| footprintBytes > kGpuLimit - base)
			return false;
		output = {width, height, pitch, base, footprintBytes};
		return true;
	}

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

	static uint32_t Align4(uint32_t value)
	{
		return (value + 3) & ~UINT32_C(3);
	}
};

#endif
