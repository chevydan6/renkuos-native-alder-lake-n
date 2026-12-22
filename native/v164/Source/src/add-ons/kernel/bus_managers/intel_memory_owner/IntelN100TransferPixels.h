// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "IntelN100Gen12TransferMip.h"

// Private evidence only. Never use these checksums to authorize a submission.
// The record owns no mappings and expires with the captured completion.
struct IntelN100TransferPixels {
	using Mip = IntelN100Gen12TransferMip;
	Mip::Image image;
	uint64_t input;
	uint64_t sourceAllocation, targetAllocation;
	uint64_t sourceOffset, targetOffset;

	static uint64_t Linear(const uint8_t* bytes, size_t count)
	{
		uint64_t h = UINT64_C(14695981039346656037);
		for (size_t i = 0; i < count; ++i)
			h = (h ^ bytes[i]) * UINT64_C(1099511628211);
		return h;
	}

	// Gfx12 legacy Y tiling, 128 bytes per tile row, 16-byte columns.
	// Hash logical texels in row order, excluding padding and other levels.
	bool Level(const void* owner, size_t bytes, uint32_t level, uint64_t& hash) const
	{
		if (!owner || image.bytes != bytes || level >= image.levels || level >= 15
			|| !image.width || !image.height || image.width > 16384 || image.height > 16384
			|| !image.pitch || (image.pitch % 128) || uint64_t(image.width) * image.height > 16384)
			return false;
		const auto* data = static_cast<const uint8_t*>(owner);
		const auto minify = [](uint32_t value, unsigned i) {
			return (value >> i) ? value >> i : 1u;
		};
		const uint32_t x0 = level < 2 ? 0 : (minify(image.width, 1) + 7) & ~7u;
		uint32_t y0 = level ? (image.height + 3) & ~3u : 0;
		for (uint32_t i = 2; i < level; ++i)
			y0 += (minify(image.height, i) + 3) & ~3u;
		uint64_t h = UINT64_C(14695981039346656037);
		const uint32_t end = (x0 + minify(image.width, level)) * 4;
		if (end > image.pitch)
			return false;
		for (uint32_t y = y0; y < y0 + minify(image.height, level); ++y) {
			for (uint32_t x = x0 * 4; x < end; ++x) {
				const uint64_t offset = uint64_t(y & ~31u) * image.pitch
					+ (x / 128) * 4096 + ((x % 128) / 16) * 512 + (y % 32) * 16 + x % 16;
				if (offset >= bytes)
					return false;
				h = (h ^ data[offset]) * UINT64_C(1099511628211);
			}
		}
		hash = h;
		return true;
	}
};
