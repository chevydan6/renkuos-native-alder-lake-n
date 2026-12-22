// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_TEXTURE_UPLOAD_LAYOUT_H
#define INTEL_N100_GEN12_TEXTURE_UPLOAD_LAYOUT_H

#include "IntelN100Gen12Geometry.h"
#include "IntelN100Gen12TypedReadPolicy.h"

// The generated two-by-two acceptance texture is uploaded through a 64-bit
// UINT view and sampled through an RGBA8 view of the same Y0 tile. Both views
// cover eight logical bytes per row. Y0 stores 128-byte rows in 32-row tiles.
class IntelN100Gen12TextureUploadLayout {
public:
	using Layout = IntelN100Gen12TypedReadPolicy;

	struct Surface {
		const uint8_t* state;
		size_t stateBytes;
		uint64_t allocationId;
		uint64_t allocationBase;
		uint64_t allocationBytes;
	};

	static constexpr size_t kY0TileBytes = 4096;

	static bool Validate(const Surface& staging, const Surface& target,
		const Surface& sampled, const uint8_t* positions, size_t positionBytes,
		const uint8_t* constants, size_t constantBytes)
	{
		Layout::SurfaceRead source = {};
		Layout::SurfaceRead write = {};
		Layout::SurfaceRead read = {};
		if (staging.allocationId == 0 || target.allocationId == 0
			|| staging.allocationId == target.allocationId
			|| target.allocationId != sampled.allocationId
			|| target.allocationBase != sampled.allocationBase
			|| target.allocationBytes != sampled.allocationBytes
			|| !Layout::ValidateSurface(staging.state, staging.stateBytes,
				Layout::kLinearR16G16B16A16Uint, staging.allocationBase,
				staging.allocationBytes, source)
			|| source.width != 1 || source.height != 2 || source.rowPitchBytes != 8
			|| !DecodeUploadTarget(target.state, target.stateBytes, write)
			|| !DecodeSampledView(sampled.state, sampled.stateBytes, read)
			|| write.baseAddress != read.baseAddress
			|| !Layout::ValidateAllocation(write, target.allocationBase, target.allocationBytes)
			|| (source.baseAddress < write.baseAddress + write.requiredBytes
				&& write.baseAddress < source.baseAddress + source.requiredBytes)
			|| !IntelN100Gen12Geometry::ValidateFullScreenRectangle(positions,
				positionBytes, 1, 2)
			|| !IntelN100Gen12Geometry::ValidateIdentityCopyConstants(constants,
				constantBytes, false))
			return false;
		return true;
	}

	static bool DecodeUploadTarget(const uint8_t* descriptor, size_t size,
		Layout::SurfaceRead& output)
	{
		return DecodeY0(descriptor, size, 1, UINT32_C(0x220d7000), output);
	}

	static bool DecodeSampledView(const uint8_t* descriptor, size_t size,
		Layout::SurfaceRead& output)
	{
		return DecodeY0(descriptor, size, 2, UINT32_C(0x231d7000), output);
	}

private:
	static bool DecodeY0(const uint8_t* bytes, size_t size, uint32_t width,
		uint32_t first, Layout::SurfaceRead& output)
	{
		output = {};
		if (bytes == NULL || size != Layout::kSurfaceStateBytes)
			return false;
		// 2D, one sample, base LOD zero, no array or auxiliary surface, no
		// offsets, HALIGN/VALIGN 4 and identity swizzle. Width is in texels.
		const uint32_t required[] = {first, 0xe0000001, 0x00010000 | (width - 1),
			0x0000007f, 0, 0x00000100, 0, 0x09770000};
		for (size_t i = 0; i < 8; ++i) {
			if (ReadDword(bytes, i) != required[i])
				return false;
		}
		for (size_t i = 10; i < 16; ++i) {
			if (ReadDword(bytes, i) != 0)
				return false;
		}
		const uint64_t encoded = uint64_t(ReadDword(bytes, 8))
			| (uint64_t(ReadDword(bytes, 9)) << 32);
		const uint64_t limit = Layout::kGpuAddressLimit;
		if (encoded >= limit && (encoded >> 47) != UINT64_C(0x1ffff))
			return false;
		const uint64_t address = encoded & (limit - 1);
		if ((address & (kY0TileBytes - 1)) != 0 || address > limit - kY0TileBytes)
			return false;
		output = {address, kY0TileBytes, width, 2, 128};
		return true;
	}

	static uint32_t ReadDword(const uint8_t* bytes, size_t index)
	{
		const uint8_t* word = bytes + index * sizeof(uint32_t);
		return uint32_t(word[0]) | (uint32_t(word[1]) << 8)
			| (uint32_t(word[2]) << 16) | (uint32_t(word[3]) << 24);
	}
};

#endif // INTEL_N100_GEN12_TEXTURE_UPLOAD_LAYOUT_H
