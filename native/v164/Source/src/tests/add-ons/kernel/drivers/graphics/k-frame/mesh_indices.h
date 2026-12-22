// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>

// Q2-053 vk_common.c fan and strip generation, modeled from source.
// Neither prefix was read back on the physical machine.
static inline void
ModelMeshIndices(uint8_t* dst, bool strip)
{
	const unsigned triangles = strip ? 19 : 13;
	for (unsigned t = 0; t < triangles; ++t) {
		const bool reverse = strip && (t & 1);
		const unsigned a = strip ? t : 0;
		const unsigned triple[] = {reverse ? t + 2 : a, t + 1, reverse ? a : t + 2};
		for (unsigned v : triple) {
			*dst++ = uint8_t(v);
			*dst++ = uint8_t(v >> 8);
		}
	}
}

// Two modeled RAW buffer views in the same allocation as the external
// push inputs, outside their direct read ranges.
static inline void
ModelMeshRaw(uint8_t* dst, uint32_t uniform)
{
	const uint32_t d[16] = {0x87fd4000, 0x60000000, uniform ? 0x7007fu : 63u,
		0, 0, 0, 0, 0, uniform ? uniform : 0xfe820000u,
		0xffffeffe, 0, uniform ? 1024u : 64u};
	for (unsigned i = 0; i < sizeof(d); ++i)
		dst[i] = reinterpret_cast<const uint8_t*>(d)[i];
}

// Assign a separate descriptor to each active VS table in the fixture.
// Slot 3 of the recorded vertex push packet supplies the modeled base.
struct ModelMeshViews {
	uint32_t bases[2048] = {};

	bool Build(const uint32_t* words, size_t count)
	{
		unsigned table = 0, address = 0;
		for (size_t i = 35; i < count;) {
			const auto h = words[i];
			const size_t length = !h || h == 0x680b0000 || h == 0x05000000
				? 1 : 2 + (h & 255);
			if (length > count - i)
				return false;
			if (h == 0x78260000)
				table = words[i + 1] / 32;
			if (h == 0x78150409)
				address = words[i + 9];
			if (h == 0x7b000808 && table) {
				if (table >= 2048 || !address || (bases[table] && bases[table] != address))
					return false;
				bases[table] = address;
			}
			i += length;
		}
		return true;
	}
};
