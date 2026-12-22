// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_TRANSFER_VERTICES_H
#define INTEL_N100_GEN12_TRANSFER_VERTICES_H

#include <stdint.h>

class IntelN100Gen12TransferVertices {
public:
	uint32_t position[9];
	uint32_t attributes[16];

	// Exact nonnegative integral binary32 positions and unit-step source
	// sampling at pixel centers. No floating-point operations in the kernel.
	bool MatchesRegion(uint32_t w, uint32_t h, uint32_t width, uint32_t height,
		uint32_t& x, uint32_t& y) const
	{
		if (!w || !h || w > width || h > height || width > 16384 || height > 16384
			|| !Origin(position[6], x) || !Origin(position[7], y)
			|| x > width - w || y > height - h)
			return false;
		const uint32_t right = Ratio(x + w, 1), bottom = Ratio(y + h, 1);
		const uint32_t rect[] = {right, bottom, 0, position[6], bottom, 0,
			position[6], position[7], 0};
		for (unsigned i = 0; i < 9; ++i) {
			if (position[i] != rect[i])
				return false;
		}
		const uint32_t coeff[] = {0x3f800000, Bias(x), 0x3f800000, Bias(y)};
		for (unsigned i = 0; i < 12; ++i) {
			if (attributes[i] != (i >= 4 && i < 8 ? coeff[i - 4] : 0))
				return false;
		}
		return true;
	}

	bool Matches(uint32_t width, uint32_t height, uint32_t level,
		uint32_t pack) const
	{
		if (!width || !height || width > 65536 || height > 16384
			|| level > 16 || (pack != 1 && pack != 2 && pack != 4)
			|| width % pack != 0 || (level && pack != 1))
			return false;
		uint32_t x = width / pack, y = height;
		uint32_t sx = x, sy = y;
		for (uint32_t i = 0; i < level; i++) {
			sx = x;
			sy = y;
			if (x == 1 && y == 1)
				return false;
			x = x > 1 ? x >> 1 : 1;
			y = y > 1 ? y >> 1 : 1;
		}
		const uint32_t b = Ratio(y, 1);
		const uint32_t rect[9] = {Ratio(x, 1), b, 0, 0, b, 0, 0, 0, 0};
		for (unsigned i = 0; i < 9; i++) {
			if (position[i] != rect[i])
				return false;
		}
		const uint32_t u = Ratio(sx, x), v = Ratio(sy, y);
		const uint32_t half = 1u << 23;
		const uint32_t coeff[4] = {u, u - half, v, v - half};
		for (unsigned i = 0; i < (pack == 1 ? 12u : 16u); i++) {
			if (attributes[i] != (i >= 4 && i < 8 ? coeff[i - 4] : 0))
				return false;
		}
		return true;
	}

private:
	static bool Origin(uint32_t bits, uint32_t& value)
	{
		value = 0;
		if (!bits)
			return true;
		if (bits < 0x3f800000 || bits >= 0x46800000)
			return false;
		value = (0x800000 | (bits & 0x7fffff)) >> (150 - (bits >> 23));
		return Ratio(value, 1) == bits;
	}

	static uint32_t Bias(uint32_t origin)
	{
		// 0.5 - origin. Halve the exact odd integer by reducing its exponent.
		return origin ? (0x80000000u | (Ratio(2 * origin - 1, 1) - 0x800000))
			: 0x3f000000;
	}

	// Encode ratios >= 1 as binary32 using integer round-to-nearest-even.
	static uint32_t Ratio(uint32_t n, uint32_t d)
	{
		uint32_t exponent = 127;
		while (n >= d * 2) {
			d *= 2;
			exponent++;
		}
		const uint64_t scaled = uint64_t(n) << 23;
		uint32_t bits = uint32_t(scaled / d);
		const uint32_t twice = uint32_t(scaled % d) * 2;
		if (twice > d || (twice == d && (bits & 1)))
			bits++;
		return ((exponent - 1) << 23) + bits;
	}
};

#endif
