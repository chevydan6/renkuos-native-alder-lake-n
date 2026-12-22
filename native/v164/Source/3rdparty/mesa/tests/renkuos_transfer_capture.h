/* SPDX-License-Identifier: MIT */
#ifndef RENKUOS_TRANSFER_CAPTURE_H
#define RENKUOS_TRANSFER_CAPTURE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Diagnostic-only capture of the reviewed GFX120 transfer primary.
 * The walker accepts only its known packet headers and exact packet lengths,
 * permits at most 128 KiB and 1 through 128 draws, then reads six records per
 * draw in kind order 0 through 5. Each record is at most 128 bytes. This does not
 * authorize or submit commands.
 *
 * The callback sees 1-based draw ordinals. Kind 2 reads two binding-table
 * entries. Kinds 4 and 5 are resolved from those entries using the surface
 * state base address. A false callback result stops capture and propagates.
 */
static inline bool
renkuos_capture_transfers(const uint32_t *words, size_t bytes,
	bool (*read)(void *, unsigned, unsigned, uint64_t, uint32_t, void *),
	void *ctx)
{
	struct renkuos_transfer_draw {
		uint64_t vertex[2];
		uint32_t vertex_bytes[2];
		uint64_t binding_table;
		uint64_t sampler;
		unsigned seen;
	};

	static const struct {
		uint32_t header;
		uint8_t dwords;
	} packets[] = {
		{UINT32_C(0x05000000), 1}, {UINT32_C(0x00000000), 1},
		{UINT32_C(0x7a000004), 6}, {UINT32_C(0x7a000204), 6},
		{UINT32_C(0x7a000404), 6}, {UINT32_C(0x69041310), 1},
		{UINT32_C(0x61010014), 22}, {UINT32_C(0x79000002), 4},
		{UINT32_C(0x78080007), 9}, {UINT32_C(0x78090007), 9},
		{UINT32_C(0x78090009), 11}, {UINT32_C(0x680b0000), 1},
		{UINT32_C(0x784a0000), 2}, {UINT32_C(0x78560001), 3},
		{UINT32_C(0x78490001), 3}, {UINT32_C(0x780c0000), 2},
		{UINT32_C(0x784b0000), 2}, {UINT32_C(0x78580001), 3},
		{UINT32_C(0x78590001), 3}, {UINT32_C(0x785a0001), 3},
		{UINT32_C(0x785b0001), 3}, {UINT32_C(0x78240000), 2},
		{UINT32_C(0x784d0000), 2}, {UINT32_C(0x780e0000), 2},
		{UINT32_C(0x784e0002), 4}, {UINT32_C(0x78710002), 4},
		{UINT32_C(0x782f0000), 2}, {UINT32_C(0x780d0000), 2},
		{UINT32_C(0x78180000), 2}, {UINT32_C(0x78100007), 9},
		{UINT32_C(0x781b0007), 9}, {UINT32_C(0x781c0003), 5},
		{UINT32_C(0x781d0009), 11}, {UINT32_C(0x781e0003), 5},
		{UINT32_C(0x78110008), 10}, {UINT32_C(0x78120002), 4},
		{UINT32_C(0x78130002), 4}, {UINT32_C(0x78500003), 5},
		{UINT32_C(0x781f0004), 6}, {UINT32_C(0x78140000), 2},
		{UINT32_C(0x7820000a), 12}, {UINT32_C(0x784f0000), 2},
		{UINT32_C(0x78230000), 2}, {UINT32_C(0x786c0004), 6},
		{UINT32_C(0x786d1f00), 2}, {UINT32_C(0x78260000), 2},
		{UINT32_C(0x78270000), 2}, {UINT32_C(0x78280000), 2},
		{UINT32_C(0x78290000), 2}, {UINT32_C(0x782a0000), 2},
		{UINT32_C(0x78050006), 8}, {UINT32_C(0x78060006), 8},
		{UINT32_C(0x78070003), 5}, {UINT32_C(0x78040001), 3},
		{UINT32_C(0x7b000005), 7}
	};

	const size_t kMaxBytes = 128 * 1024;
	const size_t kMinDraws = 1;
	const size_t kMaxDraws = 128;
	const uint64_t kAddressLimit = UINT64_C(1) << 48;
	const unsigned kVertex0Seen = 1u << 0;
	const unsigned kVertex1Seen = 1u << 1;
	const unsigned kBindingSeen = 1u << 2;
	const unsigned kSamplerSeen = 1u << 3;
	const unsigned kRequiredSeen = kVertex0Seen | kVertex1Seen
		| kBindingSeen | kSamplerSeen;
	struct renkuos_transfer_draw plan[128] = {0};
	struct renkuos_transfer_draw current = {0};
	uint64_t surface_base = 0;
	uint64_t dynamic_base = 0;
	unsigned draw_count = 0;
	bool have_sba = false;
	bool ended = false;

	if (words == NULL || read == NULL || bytes == 0
		|| bytes > kMaxBytes || (bytes & 3) != 0
		|| ((uintptr_t)words & (sizeof(uint32_t) - 1)) != 0)
		return false;

	const size_t dword_count = bytes / sizeof(uint32_t);
	for (size_t i = 0; i < dword_count;) {
		const uint32_t header = words[i];
		size_t packet_dwords = 0;
		for (size_t p = 0; p < sizeof(packets) / sizeof(packets[0]); ++p) {
			if (packets[p].header == header) {
				packet_dwords = packets[p].dwords;
				break;
			}
		}
		if (packet_dwords == 0 || packet_dwords > dword_count - i)
			return false;

		if (header == UINT32_C(0x05000000)) {
			if (i + 1 != dword_count || draw_count < kMinDraws
				|| draw_count > kMaxDraws
				|| current.seen != 0 || !have_sba)
				return false;
			ended = true;
			i += packet_dwords;
			break;
		}

		if (header == UINT32_C(0x61010014)) {
			if (have_sba || draw_count != 0 || current.seen != 0)
				return false;
			if ((words[i + 4] & 1) == 0 || (words[i + 6] & 1) == 0
				|| (words[i + 4] & UINT32_C(0x0000080e)) != 0
				|| (words[i + 6] & UINT32_C(0x0000080e)) != 0
				|| (words[i + 4] & UINT32_C(0x000007f0)) == 0
				|| (words[i + 6] & UINT32_C(0x000007f0)) == 0)
				return false;
			uint64_t raw_surface = ((uint64_t)words[i + 5] << 32)
				| (words[i + 4] & UINT32_C(0xfffff000));
			uint64_t raw_dynamic = ((uint64_t)words[i + 7] << 32)
				| (words[i + 6] & UINT32_C(0xfffff000));
			const uint64_t surface_upper = (raw_surface >> 47) & 1
				? UINT64_C(0xffff) : 0;
			const uint64_t dynamic_upper = (raw_dynamic >> 47) & 1
				? UINT64_C(0xffff) : 0;
			if ((raw_surface >> 48) != surface_upper
				|| (raw_dynamic >> 48) != dynamic_upper)
				return false;
			surface_base = raw_surface & (kAddressLimit - UINT64_C(0x1000));
			dynamic_base = raw_dynamic & (kAddressLimit - UINT64_C(0x1000));
			if (surface_base == 0 || dynamic_base == 0)
				return false;
			have_sba = true;
		} else if (header == UINT32_C(0x78080007)) {
			if (!have_sba || current.seen != 0)
				return false;
			const uint32_t info0 = words[i + 1];
			const uint32_t info1 = words[i + 5];
			const uint64_t address0 = ((uint64_t)words[i + 3] << 32)
				| words[i + 2];
			const uint64_t address1 = ((uint64_t)words[i + 7] << 32)
				| words[i + 6];
			const uint32_t size0 = words[i + 4];
			const uint32_t size1 = words[i + 8];
			if (((info0 >> 26) & 0x3f) != 0
				|| ((info1 >> 26) & 0x3f) != 1
				|| (info0 & (UINT32_C(1) << 13)) != 0
				|| (info1 & (UINT32_C(1) << 13)) != 0
				|| size0 == 0 || size0 > 128 || size1 == 0 || size1 > 128
				|| (address0 & 3) != 0 || (address1 & 3) != 0
				|| address0 >= kAddressLimit || size0 > kAddressLimit - address0
				|| address1 >= kAddressLimit || size1 > kAddressLimit - address1)
				return false;
			current.vertex[0] = address0;
			current.vertex[1] = address1;
			current.vertex_bytes[0] = size0;
			current.vertex_bytes[1] = size1;
			current.seen = kVertex0Seen | kVertex1Seen;
		} else if (header == UINT32_C(0x782a0000)) {
			const uint32_t pointer = words[i + 1];
			if (!have_sba || current.seen & kBindingSeen
				|| (pointer & UINT32_C(0xffe0001f)) != 0)
				return false;
			const uint64_t offset = pointer & UINT32_C(0x001fffe0);
			if (offset > kAddressLimit - surface_base
				|| 8 > kAddressLimit - (surface_base + offset))
				return false;
			current.binding_table = surface_base + offset;
			current.seen |= kBindingSeen;
		} else if (header == UINT32_C(0x782f0000)) {
			const uint32_t pointer = words[i + 1];
			if (!have_sba || current.seen & kSamplerSeen
				|| (pointer & 31) != 0)
				return false;
			const uint64_t offset = pointer & UINT32_C(0xffffffe0);
			if (offset > kAddressLimit - dynamic_base
				|| 16 > kAddressLimit - (dynamic_base + offset))
				return false;
			current.sampler = dynamic_base + offset;
			current.seen |= kSamplerSeen;
		} else if (header == UINT32_C(0x7b000005)) {
			if (!have_sba || current.seen != kRequiredSeen
				|| draw_count >= kMaxDraws)
				return false;
			plan[draw_count++] = current;
			current = (struct renkuos_transfer_draw){0};
		}

		i += packet_dwords;
	}
	if (!ended || draw_count < kMinDraws || draw_count > kMaxDraws)
		return false;

	for (unsigned d = 0; d < draw_count; ++d) {
		uint8_t table[8];
		uint32_t entries[2];
		uint64_t surface[2];
		uint8_t record[128];
		if (plan[d].vertex_bytes[0] > sizeof(record)
			|| !read(ctx, 0, d + 1, plan[d].vertex[0],
				plan[d].vertex_bytes[0], record)
			|| plan[d].vertex_bytes[1] > sizeof(record)
			|| !read(ctx, 1, d + 1, plan[d].vertex[1],
				plan[d].vertex_bytes[1], record)
			|| !read(ctx, 2, d + 1, plan[d].binding_table,
				(uint32_t)sizeof(table), table)
			|| !read(ctx, 3, d + 1, plan[d].sampler, 16, record))
			return false;
		entries[0] = (uint32_t)table[0] | ((uint32_t)table[1] << 8)
			| ((uint32_t)table[2] << 16) | ((uint32_t)table[3] << 24);
		entries[1] = (uint32_t)table[4] | ((uint32_t)table[5] << 8)
			| ((uint32_t)table[6] << 16) | ((uint32_t)table[7] << 24);
		for (unsigned e = 0; e < 2; ++e) {
			const uint64_t offset = entries[e] & UINT32_C(0xffffffc0);
			if ((entries[e] & UINT32_C(0x3f)) != 0
				|| offset > kAddressLimit - surface_base
				|| 64 > kAddressLimit - (surface_base + offset))
				return false;
			surface[e] = surface_base + offset;
		}
		if (!read(ctx, 4, d + 1, surface[0], 64, record)
			|| !read(ctx, 5, d + 1, surface[1], 64, record))
			return false;
	}
	return true;
}

#endif
