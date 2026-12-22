// SPDX-License-Identifier: MIT
#include "IntelN100Gen12MeshVertices.h"
#include "IntelN100Gen12MeshFragments.h"
#include "IntelN100Gen12MeshSources.h"
#include <assert.h>
#include <stdio.h>
#include <utility>

static void
CheckWorkspace()
{
	using Sources = IntelN100Gen12MeshSources;
	static Sources s;
	const uint64_t base = 0x400000000;
	const size_t size = Sources::MaxBytes / Sources::MaxRanges;
	static_assert(Sources::MaxRanges * size == Sources::MaxBytes);
	auto fill = [&](size_t extra) {
		s.Reset();
		for (unsigned i = 0; i < Sources::MaxRanges; ++i)
			assert(s.Add(1, base + i*512, size + (i+1 == Sources::MaxRanges ? extra : 0)));
	};
	fill(0);
	assert(!s.Add(1, base + Sources::MaxRanges*512, size));
	assert(!s.Add(2, base, size));
	size_t copied = 0;
	auto copy = [&](const Sources::Span& span, uint8_t* target) {
		assert(target == s.data + copied && span.address == base + (copied / size)*512);
		assert(span.bytes == size && span.handle == 1);
		memset(target, (copied / size) & 255, span.bytes);
		copied += size;
		return true;
	};
	assert(s.Freeze(copy) && s.bytes == Sources::MaxBytes && copied == s.bytes);
	assert(s.data[0] == 0 && s.data[s.bytes-1] == 255);
	// An overlapping uniform can still merge two ranges at capacity.
	fill(0);
	assert(s.Add(1, base, 768) && s.used == Sources::MaxRanges - 1);
	assert(s.Add(1, base + Sources::MaxRanges*512, size));
	// Exceeding the aggregate byte budget by one skips the last copy.
	fill(1);
	copied = 0;
	assert(!s.Freeze(copy) && !s.bytes && copied == Sources::MaxBytes - size);
	s.Reset();
	assert(!s.Add(1, base, Sources::MaxBytes + 1));
	assert(s.Add(1, base, Sources::MaxBytes));
	assert(!s.Add(1, base + Sources::MaxBytes, 1));
	puts("PASS mesh workspace exact limits, merge, alias and overflow");
}

// Use the independently reconstructed instruction heap. Offsets select
// test inputs only. Production inspection receives no shader identities.
int main(int argc, char** argv)
{
	CheckWorkspace();
	using V = IntelN100Gen12MeshVertices;
	using F = IntelN100Gen12MeshFragments;
	assert(argc == 2);
	FILE* f = fopen(argv[1], "rb");
	uint8_t heap[65536];
	assert(f && fread(heap, 1, sizeof(heap), f) == sizeof(heap));
	assert(fgetc(f) == EOF && !fclose(f));
	auto* code = heap + 0x31c0;
	const size_t bytes = 1792;
	V::Report v;
	F::Report p;
	assert(F::Inspect(heap + 0x38c0, 592, p) && p.kind == F::Colored && p.pushMask == 2);
	assert(V::Inspect(code, bytes, 64, 0, v));
	assert(v.kind == V::Colored && v.slot2Bytes == 64 && v.slot3Bytes == 96
		&& v.vertexChannels == 31 && v.urbBytes == 64 && v.defined == 0xf3ff
		&& v.pushMask == (UINT64_C(1) << 38) - 1);
	assert(!V::Inspect(code, bytes, 63, 0, v));
	assert(!V::Inspect(code, bytes - 16, 64, 0, v));
	assert(!V::Inspect(code, bytes + 16, 64, 0, v));
	for (size_t i = 0; i < bytes * 8; ++i) {
		code[i / 8] ^= 1u << (i % 8);
		assert(!V::Inspect(code, bytes, 64, 0, v) && v.kind == V::Unknown);
		code[i / 8] ^= 1u << (i % 8);
	}
	// Rename two matrix products and restore their matching consumers.
	for (unsigned i = 1; i < 16; ++i) {
		std::swap(code[7], code[i*16+7]);
		assert(!V::Inspect(code, bytes, 64, 0, v));
		std::swap(code[28*16+9], code[(28+i)*16+9]);
		assert(V::Inspect(code, bytes, 64, 0, v));
	}
	// Even consistent renames cannot clobber inputs, sine results,
	// clip position, other matrix entries or the URB handle.
	for (uint8_t reg : {6, 7, 16, 24, 93, 94, 119, 127}) {
		code[7] = code[28*16+9] = reg;
		assert(!V::Inspect(code, bytes, 64, 0, v));
	}
	puts("PASS warped UV, color linkage, register renaming and 14336 bit mutations");
}
