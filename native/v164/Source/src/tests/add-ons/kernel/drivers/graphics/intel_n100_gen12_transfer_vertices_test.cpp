// SPDX-License-Identifier: MIT
#include <assert.h>
#include <string.h>

#include "IntelN100Gen12TransferVertices.h"


static uint32_t
Bits(float value)
{
	uint32_t bits;
	memcpy(&bits, &value, sizeof(bits));
	return bits;
}


int
main()
{
	using Vertices = IntelN100Gen12TransferVertices;
	for (unsigned n = 1; n <= 16384; n++) {
		const unsigned y = n == 1 ? 1 : n / 2;
		const float scale = float(n) / float(y);
		Vertices v = {{Bits(1), Bits(y), 0, 0, Bits(y)},
			{0, 0, 0, 0, Bits(2), Bits(1), Bits(scale), Bits(scale / 2)}};
		assert(v.Matches(2, n, 1, 1));
		v.attributes[6] ^= 1;
		assert(!v.Matches(2, n, 1, 1));
	}

	for (uint32_t x = 0; x < 16384; ++x) {
		const uint32_t y = 16383 - x;
		Vertices region = {{Bits(x + 1), Bits(y + 1), 0, Bits(x), Bits(y + 1),
			0, Bits(x), Bits(y), 0},
			{0, 0, 0, 0, Bits(1), Bits(.5f - x), Bits(1), Bits(.5f - y)}};
		uint32_t left, top;
		assert(region.MatchesRegion(1, 1, 16384, 16384, left, top));
		assert(left == x && top == y);
		assert(!region.MatchesRegion(1, 1, x, 16384, left, top));
		assert(!region.MatchesRegion(1, 1, 16384, y, left, top));
		region.attributes[5] ^= 1;
		assert(!region.MatchesRegion(1, 1, 16384, 16384, left, top));
		region.attributes[5] ^= 1;
		region.position[6] = Bits(x + .5f);
		assert(!region.MatchesRegion(1, 1, 16384, 16384, left, top));
	}

	Vertices copy = {{Bits(2), Bits(8), 0, 0, Bits(8)},
		{0, 0, 0, 0, Bits(1), Bits(.5), Bits(1), Bits(.5)}};
	assert(copy.Matches(8, 8, 0, 4));
	assert(copy.Matches(4, 8, 0, 2));
	assert(!copy.Matches(9, 8, 0, 4));
	assert(!copy.Matches(8, 8, 1, 4));
	assert(!copy.Matches(8, 8, 0, 0));
	assert(!copy.Matches(1, 1, 1, 1));
	for (unsigned i = 0; i < 25; i++) {
		Vertices changed = copy;
		(i < 9 ? changed.position[i] : changed.attributes[i - 9]) ^= 1;
		assert(!changed.Matches(8, 8, 0, 4));
	}
	return 0;
}
