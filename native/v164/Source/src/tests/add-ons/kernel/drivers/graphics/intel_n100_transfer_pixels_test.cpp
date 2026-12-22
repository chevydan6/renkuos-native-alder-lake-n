// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include "IntelN100TransferPixels.h"

int main()
{
	IntelN100TransferPixels probe = {};
	probe.image = {0x100000, 28672, 101, 25, 512, 7};
	static uint8_t backing[28672];
	const unsigned origins[][2] = {{0,0}, {0,28}, {56,28}, {56,36}, {56,40}, {56,44}, {56,48}};
	for (unsigned level = 0; level < 7; ++level) {
		const unsigned w = 101u >> level;
		const unsigned h = level < 5 ? 25u >> level : 1;
		uint8_t linear[101 * 25 * 4];
		for (unsigned y = 0; y < h; ++y) {
			for (unsigned x = 0; x < w * 4; ++x) {
				const unsigned column = x + origins[level][0] * 4;
				const unsigned row = y + origins[level][1];
				const unsigned tile = (row / 32) * 4 + column / 128;
				const unsigned slot = (column & 15) | ((row & 31) << 4) | ((column & 112) << 5);
				const uint8_t value = uint8_t(x + y * 73 + level);
				backing[tile * 4096 + slot] = linear[y * w * 4 + x] = value;
			}
		}
		uint64_t actual;
		assert(probe.Level(backing, sizeof(backing), level, actual));
		assert(actual == probe.Linear(linear, w * h * 4));
		assert(!probe.Level(backing, sizeof(backing) - 1, level, actual));
		assert(!probe.Level(NULL, sizeof(backing), level, actual));
	}
	uint64_t hash;
	assert(!probe.Level(backing, sizeof(backing), 7, hash));
	probe.image.bytes = 24576;
	assert(!probe.Level(backing, 24576, 2, hash));
}
