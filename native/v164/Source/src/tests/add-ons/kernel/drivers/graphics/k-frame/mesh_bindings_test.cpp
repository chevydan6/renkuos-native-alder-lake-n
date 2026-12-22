// SPDX-License-Identifier: MIT
#include "IntelN100Gen12MeshBindings.h"
#include <assert.h>
#include <vector>

using Bindings = IntelN100Gen12MeshBindings;

// Structural capture only. The preceding stream validator owns packet order.
int main()
{
	static Bindings b;
	const uint32_t sba[] = {
		0x61010014, 0x41, 0, 0x40000, 0xc0040041, 0, 0xc0000041, 3,
		0x41, 0, 0x41, 3, 0xc0000001, 0xfffff001, 0xfffff001, 0xc0000001,
		0x40000041, 1, 0xfffff000, 0x41, 0, 0
	};
	std::vector<uint32_t> w(Bindings::MaxDwords + 1);
	memcpy(w.data() + 13, sba, sizeof(sba));
	w[35] = 0x7820000a;
	w[38] = 1 << 18;
	w[47] = 0x782a0000;
	w[49] = 0x7b000005;
	unsigned reads = 0;
	bool available = true;
	auto resolve = [](uint64_t addr, size_t) -> uint64_t {
		return addr == 0xc0040000 ? 1 : addr == 0x3c0000000 ? 2 : 0;
	};
	auto copy = [&](uint64_t handle, uint64_t addr, size_t size, void* dst) {
		assert(handle == 1 && addr == 0xc0040000 && size == 4);
		++reads;
		memset(dst, 0, size);
		return available;
	};
	auto capture = [&](size_t n) { return b.Capture(w.data(), n, resolve, copy); };
	assert(capture(32768) && capture(32769));
	assert(b.committed == 1 && b.draws[0].vertexPush == UINT32_MAX);
	for (size_t i : {65535u, 65536u, 200000u}) {
		w[i] = 0x78150409;
		w[i + 11] = 0x7b000005;
		assert(capture(Bindings::MaxDwords) && b.committed == 2);
		assert(b.draws[1].word == i + 11 && b.draws[1].vertexPush == i);
		assert(!capture(i + 17) && !b.committed);
		w[i] = w[i + 11] = 0;
	}
	reads = 0;
	assert(!capture(w.size()) && !reads && !b.committed);
	available = false;
	assert(!capture(32769) && reads == 1 && !b.committed);
	available = true;
	for (size_t i = 1; i <= Bindings::MaxDraws; ++i)
		w[49 + 7 * i] = 0x7b000005;
	assert(capture(49 + 7 * Bindings::MaxDraws) && b.committed == Bindings::MaxDraws);
	assert(!capture(56 + 7 * Bindings::MaxDraws) && !b.committed);
}
