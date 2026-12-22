// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12FrameData.h"

// Offline binding-table reconstruction for an immutable frame capture.
// Only the ordinary surface-state base is relocated. Bindless addressing,
// dynamic state, shader access and execution require independent proof.
template<class VM>
class IntelN100Gen12FrameSurfaceHeap {
public:
	using Data = IntelN100Gen12FrameData<VM>;
	using Pass = typename Data::Pass;
	using Slot = typename Data::Slot;
	using SBA = typename Pass::SBA;
	using History = typename Pass::History;
	enum { TableBytes = 65536, Capacity = TableBytes + (7 + 2 * Data::Max + 12) * 64 };
	struct Workspace {
		typename Data::Workspace data;
		uint8_t heap[Capacity];
		size_t committed;
	};

	static bool Rebuild(const VM& vm, uint64_t lease, const uint32_t* source,
		size_t count, uint64_t scratch, const typename Pass::Record (&records)[Pass::RecordCount],
		const typename Pass::Mapping* maps, size_t mapCount, const typename Data::Images::Layout& layout,
		Slot data, Slot surface, Workspace& out)
	{
		out.committed = 0;
		const uint64_t limit = UINT64_C(1) << 47;
		if (!surface.base || surface.base % 4096 || surface.base >= limit
			|| surface.bytes > limit - surface.base || surface.bytes < TableBytes
			|| !Data::Relocate(vm, lease, source, count, scratch, records, maps, mapCount,
				layout, data, out.data))
			return false;
		return WriteTables(vm, lease, count, scratch, records, layout, data, surface, out);
	}

private:
	// Keep relocation temporaries out of the nested capture call chain.
	static bool WriteTables(const VM& vm, uint64_t lease, size_t count, uint64_t scratch,
		const typename Pass::Record (&records)[Pass::RecordCount],
		const typename Data::Images::Layout& layout, Slot data, Slot surface, Workspace& out)
	{
		const Slot used[] = {layout.depthStencil[0], layout.depthStencil[1], layout.color[0],
			layout.color[1], layout.sampled[0], layout.sampled[1], layout.sampled[2],
			{scratch, 8}, data};
		for (const auto& s : used) {
			if (s.base < surface.base + surface.bytes && surface.base < s.base + s.bytes)
				return false;
		}
		auto& images = out.data.images;
		auto* words = images.words;
		auto& capture = images.capture;
		const auto& t = capture.uniforms.tables;
		memset(out.heap, 0, sizeof(out.heap));
		Builder builder{out.heap, surface.bytes, TableBytes};
		// Retain validated table offsets. A table slot may be defined only
		// once. Repeated draws inherit the last PS table in IndexedRun.
		if (!builder.Add(words[records[0].word + 1], capture.records[1].data)
			|| !builder.Add(words[records[2].word + 1], images.clear[0].bytes)
			|| !builder.Add(words[records[5].word + 1], images.fullscreenColor.bytes,
				out.data.indirect[0].bytes, images.fullscreenSample.bytes)
			|| !builder.Add(words[records[9].word + 1], capture.records[10].data)
			|| !builder.Add(words[records[11].word + 1], images.clear[1].bytes))
			return false;
		for (size_t i = 0; i < t.committed; ++i) {
			const auto& r = t.direct.records[i];
			if (!builder.Add(r.vsTable, out.data.indirect[1].bytes, out.data.uniform[i].bytes))
				return false;
			const unsigned j = t.materialIndex[i];
			if ((!i || j != t.materialIndex[i - 1])
				&& !builder.Add(r.psTable, images.indexedColor[j].bytes,
					out.data.indirect[2 + j].bytes, images.indexedSample[j].bytes))
				return false;
		}
		const auto& solid = t.direct.plan.history.solid;
		if (solid.present && (!builder.Add(solid.vsTable, out.data.indirect[1].bytes,
				out.data.solidUniform.bytes)
			|| !builder.Add(solid.psTable, images.indexedColor[0].bytes)))
			return false;
		auto* packet = words + 13;
		packet[4] = uint32_t(surface.base) | (packet[4] & 4095);
		packet[5] = uint32_t(surface.base >> 32);
		typename SBA::State s;
		size_t consumed;
		typename History::Result check;
		if (SBA::Decode(packet, 22, s, consumed) != SBA::Success
			|| !s.surfaceState.modifyEnable || s.surfaceState.address != surface.base
			|| !History::Parse(words, count, scratch, capture.work, Data::Max, check, true)
			|| check.indexedCount != t.committed || !vm.RootLeaseAllowsAccess(lease))
			return false;
		out.committed = builder.next;
		return true;
	}

	struct Builder {
		uint8_t* heap;
		uint64_t available;
		size_t next;

		bool Add(uint32_t offset, const uint8_t* first,
			const uint8_t* second = nullptr, const uint8_t* third = nullptr)
		{
			if (offset >= TableBytes || offset % 32)
				return false;
			uint32_t prior;
			memcpy(&prior, heap + offset, 4);
			if (prior)
				return false;
			const uint8_t* views[] = {first, second, third};
			for (unsigned i = 0; i < 3 && views[i]; ++i) {
				if (next + 64 > Capacity || next + 64 > available)
					return false;
				const uint32_t entry = uint32_t(next);
				memcpy(heap + offset + i * 4, &entry, 4);
				memcpy(heap + next, views[i], 64);
				next += 64;
			}
			return true;
		}
	};
};
