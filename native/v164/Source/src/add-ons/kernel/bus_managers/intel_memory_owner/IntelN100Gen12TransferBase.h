// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_TRANSFER_BASE_H
#define INTEL_N100_GEN12_TRANSFER_BASE_H

#include <stddef.h>
#include <stdint.h>

// Strict descriptor-shape checks for the observed J base-copy transfer.
// Success reports only an address and conservative byte extent. It does not
// establish allocation ownership, permissions, shader behavior, or submission
// safety; callers must perform those checks independently.
class IntelN100Gen12TransferBase {
public:
	static const uint32_t kMaxDimension = 16384;
	static const uint32_t kY0TileRowBytes = 128;
	static const uint32_t kY0TileHeightRows = 32;
	static const uint32_t kPageBytes = 4096;
	static const uint64_t kGpuAddressLimit = UINT64_C(1) << 48;

	// Decode one tightly packed, linear 2D source. rgba8 selects the captured
	// R8G8B8A8_UNORM shape; false selects R16G16B16A16_UINT. The complete
	// logical source byte interval is returned in bytes.
	static bool DecodeSource(const uint32_t (&words)[16], bool rgba8,
		uint64_t& address, uint64_t& bytes)
	{
		address = 0;
		bytes = 0;

		const uint32_t bytesPerPixel = rgba8 ? 4 : 8;
		const uint32_t expectedDword0 = rgba8
			? UINT32_C(0x231d4000) : UINT32_C(0x220d4000);
		const uint32_t width = (words[2] & UINT32_C(0x3fff)) + 1;
		const uint32_t height = ((words[2] >> 16) & UINT32_C(0x3fff)) + 1;
		uint64_t rowBytes;
		uint64_t length;
		uint64_t base;
		uint64_t qPitch;
		if (words[0] != expectedDword0
			|| (words[2] & UINT32_C(0xc000c000)) != 0
			|| width == 0 || width > kMaxDimension
			|| height == 0 || height > kMaxDimension
			|| !CheckedMultiply(width, bytesPerPixel, rowBytes)
			|| rowBytes > UINT32_MAX
			|| words[3] != rowBytes - 1
			|| !ComputeQPitch(height, qPitch)
			|| words[1] != (UINT32_C(0xe0000000) | (uint32_t)qPitch)
			|| words[4] != 0 || words[5] != UINT32_C(0x00000100)
			|| words[6] != 0 || words[7] != UINT32_C(0x09770000)
			|| !DecodeAddress(words[8], words[9], base)
			|| (base & 3) != 0
			|| !CheckedMultiply(rowBytes, height, length)
			|| length == 0 || length > SIZE_MAX
			|| length > kGpuAddressLimit - base)
			return false;

		for (size_t i = 10; i < 16; ++i) {
			if (words[i] != 0)
				return false;
		}

		address = base;
		bytes = length;
		return true;
	}

	// Decode the observed single-level Y0 tiled R16G16B16A16_UINT target.
	// Returned bytes cover the full 128-byte-row by 32-row tile-rounded span.
	static bool DecodeUint16Target(const uint32_t (&words)[16],
		uint64_t& address, uint64_t& bytes)
	{
		address = 0;
		bytes = 0;

		const uint32_t width = (words[2] & UINT32_C(0x3fff)) + 1;
		const uint32_t height = ((words[2] >> 16) & UINT32_C(0x3fff)) + 1;
		uint64_t logicalRowBytes;
		uint64_t expectedPitch;
		uint64_t qPitch;
		uint64_t paddedHeight;
		uint64_t length;
		uint64_t base;
		if (words[0] != UINT32_C(0x220d7000)
			|| (words[2] & UINT32_C(0xc000c000)) != 0
			|| width == 0 || width > kMaxDimension
			|| height == 0 || height > kMaxDimension
			|| !CheckedMultiply(width, 8, logicalRowBytes)
			|| !AlignUp(logicalRowBytes, kY0TileRowBytes, expectedPitch)
			|| expectedPitch == 0 || expectedPitch > UINT32_C(0x40000)
			|| words[3] != expectedPitch - 1
			|| !ComputeQPitch(height, qPitch)
			|| words[1] != (UINT32_C(0xe0000000) | (uint32_t)qPitch)
			|| words[4] != 0 || words[5] != UINT32_C(0x00000100)
			|| words[6] != 0 || words[7] != UINT32_C(0x09770000)
			|| !DecodeAddress(words[8], words[9], base)
			|| (base & (kPageBytes - 1)) != 0
			|| !AlignUp(height, kY0TileHeightRows, paddedHeight)
			|| !CheckedMultiply(expectedPitch, paddedHeight, length)
			|| length == 0 || length > SIZE_MAX
			|| length > kGpuAddressLimit - base)
			return false;

		for (size_t i = 10; i < 16; ++i) {
			if (words[i] != 0)
				return false;
		}

		address = base;
		bytes = length;
		return true;
	}

private:
	static bool DecodeAddress(uint32_t low, uint32_t high, uint64_t& address)
	{
		const uint64_t raw = uint64_t(low) | (uint64_t(high) << 32);
		const uint64_t mask = kGpuAddressLimit - 1;
		const uint64_t decoded = raw & mask;
		const uint64_t canonical = (decoded & (UINT64_C(1) << 47)) != 0
			? decoded | ~mask : decoded;
		if (raw >= kGpuAddressLimit && raw != canonical)
			return false;
		if (decoded == 0)
			return false;
		address = decoded;
		return true;
	}

	static bool ComputeQPitch(uint32_t height, uint64_t& qPitch)
	{
		uint64_t aligned;
		if (!AlignUp(height, 4, aligned))
			return false;
		qPitch = aligned / 4;
		return qPitch <= UINT32_C(0x7fff);
	}

	static bool AlignUp(uint64_t value, uint32_t alignment, uint64_t& result)
	{
		const uint64_t mask = alignment - 1;
		if (alignment == 0 || value > UINT64_MAX - mask)
			return false;
		result = (value + mask) & ~mask;
		return true;
	}

	static bool CheckedMultiply(uint64_t left, uint64_t right,
		uint64_t& result)
	{
		if (right != 0 && left > UINT64_MAX / right)
			return false;
		result = left * right;
		return true;
	}
};

#endif // INTEL_N100_GEN12_TRANSFER_BASE_H
