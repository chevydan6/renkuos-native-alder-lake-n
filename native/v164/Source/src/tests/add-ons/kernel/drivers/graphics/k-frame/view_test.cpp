// SPDX-License-Identifier: MIT
#include "IntelN100Gen12FrameView.h"
#include <assert.h>
#include <initializer_list>
#include <stdio.h>

using View = IntelN100Gen12FrameView;

int main()
{
	unsigned counts[5] = {};
	uint64_t previous = 0;
	for (unsigned i = 0; i < 1205; ++i) {
		uint64_t h[3];
		uint8_t raw[64];
		assert(fread(h, sizeof(h), 1, stdin) == 1);
		assert(fread(raw, sizeof(raw), 1, stdin) == 1);
		assert(h[0] <= View::Sampled);
		const auto role = View::Role(h[0]);
		View::Range r = {};
		assert(View::Decode(raw, sizeof(raw), role, r));
		++counts[role];
		View::Range single = {};
		assert(View::Decode(raw, sizeof(raw), role, single, true)
			== (role == View::Sampled && counts[role] == 1));
		if (role == View::Null) {
			assert(!r.address && !r.bytes && !View::Fits(r, 0, 4096));
		} else {
			assert(View::Fits(r, h[1], h[2]));
			assert(View::Fits(r, r.address, r.bytes));
			assert(!View::Fits(r, r.address, r.bytes - 1));
			assert(!View::Fits(r, r.address + 1, r.bytes));
			assert(!View::Fits(r, r.address, UINT64_MAX));
			if (role == View::Uniform) {
				assert(r.bytes == 1024 && (!previous || previous + 256 == r.address));
				previous = r.address;
			}
			if (role == View::Sampled) {
				const uint64_t sizes[] = {262144, 475136, 94208};
				assert(counts[role] <= 3 && r.bytes == sizes[counts[role]-1]);
				printf("sample %u offset %llu bytes %llu\n", counts[role],
					(unsigned long long)(r.address - h[1]), (unsigned long long)r.bytes);
			}
		}
		assert(!View::Decode(raw, 63, role, r) && !r.bytes && !r.address);
		for (unsigned byte : {0u, 20u, 32u, 39u, 60u}) {
			raw[byte] ^= 1;
			assert(!View::Decode(raw, sizeof(raw), role, r));
			assert(!r.bytes && !r.address);
			raw[byte] ^= 1;
		}
	}
	assert(fgetc(stdin) == EOF && !ferror(stdin));
	assert(counts[View::Null] == 2 && counts[View::Color] == 5
		&& counts[View::Sampled] == 3 && counts[View::Uniform] == 596
		&& counts[View::Indirect] == 599);
	puts("1205 frame references checked against recorded binds");
}
