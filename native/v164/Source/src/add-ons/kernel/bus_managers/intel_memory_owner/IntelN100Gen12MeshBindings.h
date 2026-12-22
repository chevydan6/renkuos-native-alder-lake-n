// SPDX-License-Identifier: MIT
#pragma once

#include "IntelN100Gen12RenderStreamAnalyzer.h"
#include "IntelN100Gen12StateBaseAddressDecoder.h"
#include <string.h>

// Structural snapshot of the active VS/PS tables at each primitive.
// Call after validating the complete command history. These records do
// not authorize shader access, define surface roles or prove image bytes.
class IntelN100Gen12MeshBindings {
	using SBA = IntelN100Gen12StateBaseAddressDecoder;

public:
	// The primary can outgrow its initial arena. Bound draw records separately.
	static const size_t MaxDwords = IntelN100Gen12RenderStreamAnalyzer::kMaxDwords;
	enum { None = 0xffff, MaxTables = 2048, MaxDraws = 32768 / 7,
		MaxSamplers = 1024, MaxSurfaces = 2048 };
	struct Table {
		uint16_t count;
		uint16_t slots[5];
	};
	struct Surface {
		uint32_t offset;
		uint8_t bytes[64];
	};
	struct Sampler {
		uint32_t offset;
		uint32_t count;
		uint8_t bytes[32];
	};
	struct Draw {
		uint32_t word;
		uint16_t vertex, pixel, sampler;
		uint32_t vertexPush;
		bool points;
	};

	Table tables[MaxTables];
	Sampler samplers[MaxSamplers];
	Surface surfaces[MaxSurfaces];
	Draw draws[MaxDraws];
	size_t tableCount, samplerCount, surfaceCount, committed;

	// Resolve and copy callbacks check the live lease, bounds, exclusions
	// and copy identity. Only committed draws may be consumed.
	template<class Resolve, class Copy>
	bool Capture(const uint32_t* w, size_t n, Resolve resolve, Copy copy)
	{
		committed = tableCount = samplerCount = surfaceCount = 0;
		memset(tables, 0, sizeof(tables));
		SBA::State state;
		size_t consumed = 0;
		if (!w || n < 35 || n > MaxDwords
			|| SBA::Decode(w + 13, n - 13, state, consumed) != SBA::Success
			|| consumed != 22 || !state.surfaceState.modifyEnable
			|| !state.dynamicState.modifyEnable || !state.dynamicStateSizeModifyEnable)
			return false;
		const uint64_t base = state.surfaceState.address;
		const uint64_t dynamic = state.dynamicState.address;
		const uint64_t limit = uint64_t(state.dynamicStateSizeUnits) << 12;
		const uint64_t bt = resolve(base, 1), ds = resolve(dynamic, 1);
		if (!base || !dynamic || !bt || !ds || bt == ds || !limit)
			return false;
		unsigned vs = 0, ps = 0;
		bool points = false;
		uint16_t vertex = None, pixel = None, sampler = None;
		uint32_t vertexPush = UINT32_MAX;
		size_t used = 0;
		for (size_t i = 35; i < n;) {
			const uint32_t h = w[i];
			const size_t len = !h || h == 0x680b0000 || h == 0x05000000
				? 1 : 2 + (h & 255);
			if (len > n - i)
				return false;
			if (h == 0x784b0000) {
				points = w[i + 1] == 1;
			} else if (h == 0x78150409) {
				vertexPush = uint32_t(i);
			} else if (h == 0x78100007) {
				vs = (w[i + 3] >> 18) & 255;
				vertex = None;
				if (vs && vs != 2)
					return false;
			} else if (h == 0x7820000a) {
				ps = (w[i + 3] >> 18) & 255;
				pixel = sampler = None;
				if (ps != 1 && ps != 3 && ps != 5)
					return false;
			} else if (h == 0x78260000 || h == 0x782a0000) {
				const bool isVS = h == 0x78260000;
				const unsigned count = isVS ? vs : ps;
				const uint32_t offset = w[i + 1];
				if ((offset & 0xffff001f) || (!count && (!isVS || offset)))
					return false;
				if (count) {
					const uint16_t slot = offset / 32;
					Table& t = tables[slot];
					if (!t.count) {
						uint32_t entries[5] = {};
						if (resolve(base + offset, count * 4) != bt
							|| !copy(bt, base + offset, count * 4, entries))
							return false;
						for (unsigned j = 0; j < count; ++j) {
							const uint32_t entry = entries[j];
							if (!entry) {
								t.slots[j] = None;
								continue;
							}
							if (entry & 63)
								return false;
							size_t k = 0;
							while (k < surfaceCount && surfaces[k].offset != entry)
								++k;
							if (k == surfaceCount) {
								const uint64_t handle = resolve(base + entry, 64);
								if (k == MaxSurfaces || !handle || handle == ds || handle == bt
									|| !copy(handle, base + entry, 64, surfaces[k].bytes))
									return false;
								surfaces[k].offset = entry;
								++surfaceCount;
							}
							t.slots[j] = uint16_t(k);
						}
						++tableCount;
						t.count = count;
					}
					if (t.count != count)
						return false;
					(isVS ? vertex : pixel) = slot;
				}
			} else if (h == 0x782f0000) {
				// Supported sampled layouts have one target followed by
				// one or two indirect/sampled pairs. Linked code must
				// independently prove these sampler indices before use.
				const uint32_t offset = w[i + 1];
				const unsigned count = ps / 2;
				const unsigned bytes = 16 * count;
				if (!count || (offset & 31) || offset >= limit || bytes > limit - offset
					|| resolve(dynamic + offset, bytes) != ds)
					return false;
				size_t k = 0;
				while (k < samplerCount && samplers[k].offset != offset)
					++k;
				if (k == samplerCount) {
					if (k == MaxSamplers || !copy(ds, dynamic + offset, bytes, samplers[k].bytes))
						return false;
					samplers[k].offset = offset;
					samplers[k].count = count;
					++samplerCount;
				}
				if (samplers[k].count != count)
					return false;
				sampler = uint16_t(k);
			} else if (h == 0x7b000808 || h == 0x7b000005) {
				if (used == MaxDraws || (vs && vertex == None) || pixel == None
					|| (ps > 1 && sampler == None)
					|| (points && (h != 0x7b000808 || vs != 2 || ps != 1 || sampler != None)))
					return false;
				draws[used++] = {uint32_t(i), vertex, pixel, sampler, vertexPush, points};
			}
			i += len;
		}
		committed = used;
		return used != 0;
	}
};
