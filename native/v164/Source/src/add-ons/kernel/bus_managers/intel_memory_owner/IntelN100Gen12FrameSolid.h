// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include <stdint.h>

// Terminal indexed quad with a new vertex stream, shaders and blend state.
// This checks command structure only. Consumers must verify the program,
// vertex/index data, constant contents and indirect state before use.
class IntelN100Gen12FrameSolid {
public:
	struct Record {
		bool present;
		size_t begin, end, vertexWord, vsWord, psWord, blendWord;
		size_t constantWord, vsTableWord, psTableWord, drawWord;
		uint64_t vertex, constant;
		uint32_t vs, ps, blend, vsTable, psTable;
	};

	enum { Words = 79 };

	// end is exclusive, immediately before the final flush sequence.
	static bool Decode(const uint32_t* w, size_t end, Record& out)
	{
		out = {};
		if (!w || end < Words)
			return false;
		const size_t b = end - Words;
		const uint32_t* p = w + b;
		Record r = {};
		r.begin = b;
		r.end = end;
		r.vertexWord = b + 2;
		r.vsWord = b + 16;
		r.psWord = b + 25;
		r.blendWord = b + 47;
		r.constantWord = b + 57;
		r.vsTableWord = b + 62;
		r.psTableWord = b + 64;
		r.drawWord = b + 69;
		r.vs = w[r.vsWord];
		r.ps = w[r.psWord];
		r.blend = w[r.blendWord] & ~1u;
		r.vsTable = w[r.vsTableWord];
		r.psTable = w[r.psTableWord];
		if (!Address(w + r.vertexWord, 4, r.vertex)
			|| !Address(w + r.constantWord, 32, r.constant)
			|| ((r.vs | r.ps | r.blend) & 63)
			|| ((r.vsTable | r.psTable) & 0xffff001f))
			return false;

		// Validate all fixed fields, including the inactive PS kernel
		// pointers that must track the same relocated instruction offset.
		if (!Match(p, 0x78080003, 0x2044008, p[2], p[3], 32)
			|| !Match(p + 5, 0x784a0000, 0x60014001,
				0x78560001, 0x30010001, 2, 0x78550003, 3, 0, 0, 0)
			|| !Match(p + 15, 0x78100007, r.vs, 0, 0x80000, 0, 0,
				0x200800, 0x88400405, 0)
			|| !Match(p + 24, 0x7820000a, r.ps, 0, 0x40040000, 0, 0,
				0x1f800001, 0x40000, r.ps, 0, r.ps, 0)
			|| !Match(p + 36, 0x784f0000, 0x80000100,
				0x78090001, 0x2850000, 0x11230000, 0x78490001, 0, 1,
				0x784d0000, 0x6398e600, 0x78240000, r.blend | 1u)
			|| !Match(p + 48, 0x78150409, 0, 0x10000, 0, 0, 0, 0, 0, 0,
				p[57], p[58], 0x786d1000, 4)
			|| !Match(p + 61, 0x78260000, r.vsTable, 0x782a0000, r.psTable,
				0x79000002, 0, 0xffffffff, 0)
			|| !Match(p + 69, 0x7b000808, 0x100, 6, 0, 1, 0, 0, 0, 0, 0))
			return false;
		r.present = true;
		out = r;
		return true;
	}

private:
	static bool Address(const uint32_t* p, uint32_t alignment, uint64_t& address)
	{
		const uint64_t raw = p[0] | (uint64_t(p[1]) << 32);
		address = raw & UINT64_C(0xffffffffffff);
		return address && !(address & (alignment - 1))
			&& address <= (UINT64_C(1) << 48) - 32
			&& (raw >> 48) == ((address >> 47) ? 65535u : 0u);
	}

	template<class... Args>
	static bool Match(const uint32_t* p, Args... values)
	{
		const uint32_t expected[] = {uint32_t(values)...};
		for (uint32_t value : expected) {
			if (*p++ != value)
				return false;
		}
		return true;
	}
};
