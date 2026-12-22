// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12FrameExtent.h"
#include "IntelN100Gen12TransferMip.h"
#include "IntelN100Gen12TransferYf.h"
#include <string.h>

// Host storage preflight for the captured GFX120 frame. The descriptor alone
// cannot establish shader access, contents or permission to execute.
class IntelN100Gen12FrameView {
public:
	enum Role { Null, Indirect, Uniform, Color, Sampled };
	struct Range {
		uint64_t address;
		uint64_t bytes;
	};

	static bool Decode(const uint8_t* data, size_t length, Role role, Range& out,
		bool requireSingleLevel = false, IntelN100Gen12FrameExtent extent = {256, 256})
	{
		out = {};
		uint32_t d[16];
		if (!extent.Valid() || !data || length != sizeof(d) || (requireSingleLevel && role != Sampled))
			return false;
		memcpy(d, data, sizeof(d));
		const uint64_t raw = (uint64_t(d[9]) << 32) | d[8];
		const uint64_t half = UINT64_C(1) << 47;
		const uint64_t base = raw & (2 * half - 1);
		if (raw != (base < half ? base : base | ~(2 * half - 1)))
			return false;
		if (role == Null) {
			const uint32_t empty[16] = {0xf31c3000, 0x04000000,
				((extent.height - 1) << 16) | (extent.width - 1)};
			return memcmp(d, empty, sizeof(d)) == 0;
		}
		if (!base)
			return false;
		uint64_t bytes = 0;
		if (role == Uniform || role == Indirect) {
			// RAW count uses 7 width bits followed by height bits.
			// The 1024-byte views overlap at a 256-byte stride.
			const bool uniform = role == Uniform;
			const uint32_t expected[16] = {0x87fd4000, 0x60000000,
				uniform ? 0x0007007fu : 0x3fu, 0, 0, 0, 0, 0, d[8], d[9], 0,
				uniform ? 1024u : 64u};
			if (memcmp(d, expected, sizeof(d)) || base % (uniform ? 256 : 64))
				return false;
			bytes = d[11];
		} else if (role == Color || role == Sampled) {
			if (base % 4096 || !ImageBytes(d, role, bytes, requireSingleLevel, extent))
				return false;
		} else
			return false;
		if (!bytes || bytes > (base < half ? half : 2 * half) - base)
			return false;
		out = {base, bytes};
		return true;
	}

	static bool Fits(const Range& r, uint64_t base, uint64_t size)
	{
		const uint64_t limit = UINT64_C(1) << 48;
		return r.bytes && base < limit && size <= limit - base
			&& r.address >= base && r.address - base < size
			&& r.bytes <= size - (r.address - base);
	}

private:
	static bool ImageBytes(uint32_t (&d)[16], Role role, uint64_t& bytes,
		bool requireSingleLevel, IntelN100Gen12FrameExtent extent)
	{
		const auto plane = extent.RgbaOrDepth();
		const uint32_t single[16] = {0x231d7000, 0xe0000000 | plane.QPitch(),
			((extent.height - 1) << 16) | (extent.width - 1), plane.pitch - 1,
			0, 0x00080100, 0, 0x09770000, d[8], d[9]};
		if (!memcmp(d, single, sizeof(d))) {
			// A 128 x 128 RGBA Ys tile occupies 64 KiB.
			if (d[8] & 0xffff)
				return false;
			bytes = plane.Bytes();
			return true;
		}
		if (requireSingleLevel || role != Sampled)
			return false;
		if (d[0] == 0x231d7000)
			return IntelN100Gen12TransferYf::DecodeView(d, bytes);
		// Full Y0 view starting at zero. Project to the first mip pair
		// for validation of all levels, QPitch and tile rounding.
		const uint32_t levels = (d[5] & 15) + 1;
		if (levels < 2 || d[5] != ((levels << 8) | (levels - 1)))
			return false;
		d[5] = levels << 8;
		uint32_t next[16];
		memcpy(next, d, sizeof(next));
		next[5] |= 0x11;
		IntelN100Gen12TransferMip::Pair pair = {};
		if (!IntelN100Gen12TransferMip::Decode(d, next, pair)
			|| pair.image.levels != levels)
			return false;
		bytes = pair.image.bytes;
		return true;
	}
};
