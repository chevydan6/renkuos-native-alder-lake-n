// SPDX-License-Identifier: MIT
#pragma once

#include "IntelN100Gen12FrameHistory.h"
#include "IntelN100Gen12Geometry.h"

// K frame direct input intervals. The caller supplies immutable commands,
// a nonaliasing records buffer and, separately, the owner's frozen IB bytes.
// No VM ownership, indirect memory, shader, or rendering proof is implied.
class IntelN100Gen12FrameFetch {
public:
	using History = IntelN100Gen12FrameHistory;
	using G = IntelN100Gen12Geometry;

	struct Buffer {
		G::VertexBuffer binding;
		size_t addressWord;
	};
	struct Stage {
		size_t firstDrawWord;
		size_t draws;
		size_t activeSlots;
		Buffer slots[2];
	};
	struct Plan {
		History::Result history;
		Stage stages[6]; // depth, color, no fetch, depth, color, indexed
		G::IndexBuffer index;
		G::IndexSnapshotRange required;
		size_t indexAddressWord;
	};
	struct Bounds {
		uint32_t minimum, maximum;
		G::FetchRange vertices;
	};

	// All draws of the indexed run have the same direct inputs. The 64 B
	// vertex binding is an upper bound until ResolveIndices succeeds.
	static bool Describe(const uint32_t* w, size_t n, uint64_t scratch,
		History::Run::Record* records, size_t capacity, Plan& plan)
	{
		plan = {};
		if (Fill(w, n, scratch, records, capacity, plan))
			return true;
		plan = {};
		return false;
	}

private:
	// Fill the caller's cleared workspace directly. Describe discards all
	// partially decoded fields on failure.
	static bool Fill(const uint32_t* w, size_t n, uint64_t scratch,
		History::Run::Record* records, size_t capacity, Plan& out)
	{
		auto& h = out.history;
		if (!History::Parse(w, n, scratch, records, capacity, h, true))
			return false;
		const size_t stop[] = {h.passes[0].depthClear, h.passes[0].colorClear,
			h.nonIndexed, h.passes[1].depthClear, h.passes[1].colorClear, h.indexedBegin};
		size_t i = 0;
		for (size_t phase = 0; phase < 6; ++phase) {
			Stage& stage = out.stages[phase];
			const bool noFetch = phase == 2;
			const bool indexed = phase == 5;
			const bool color = phase == 1 || phase == 4;
			stage.firstDrawWord = indexed ? records[0].drawWord : stop[phase];
			stage.draws = indexed ? h.indexedCount : 1;
			size_t instancing = 0;
			bool elements = false, buffers = false;
			while (i < stop[phase]) {
				const uint32_t* p = w + i;
				const uint32_t header = p[0];
				const size_t len = header == 0x680b0000 || header == 0x69041310
					? 1 : 2 + (header & 255);
				if (len > stop[phase] - i)
					return false;
				switch (header) {
					case 0x78080003:
					case 0x78080007:
						if (buffers || noFetch || len != (indexed ? 5u : 9u)
							|| !Slot(p + 1, i + 2, 0, indexed ? 16 : 12,
								indexed ? 64 : 36, stage.slots[0])
							|| (!indexed && !Slot(p + 5, i + 6, 1, 0,
								color ? 32 : 16, stage.slots[1])))
							return false;
						stage.activeSlots = indexed ? 1 : 2;
						buffers = true;
						break;
					case 0x78090001:
					case 0x78090003:
					case 0x78090005:
						if (elements || !Elements(p, noFetch, indexed, color))
							return false;
						elements = true;
						break;
					case 0x78490001:
						if (p[1] != instancing || p[2] != uint32_t(indexed))
							return false;
						++instancing;
						break;
					case 0x784a0000:
						if (p[1] != (indexed ? 0x60024002u : noFetch ? 0x6000c000u : 0xa0000000u))
							return false;
						break;
					case 0x78560001:
						if (p[1] != (indexed ? 0x30020002u : noFetch ? 0x30008000u : 0)
							|| p[2] != (indexed ? 3u : noFetch ? 1u : 0))
							return false;
						break;
					case 0x78550003:
						if (p[1] != (indexed ? 0x33u : 0xfu) || p[2] || p[3] || p[4])
							return false;
						break;
				}
				i += len;
			}
			if (!elements || buffers == noFetch
				|| instancing != (color ? 3u : noFetch ? 1u : 2u))
				return false;
			if (!indexed && !noFetch && !CheckClear(stage, color))
				return false;
		}

		const uint32_t* ib = w + h.indexBuffer;
		out.indexAddressWord = h.indexBuffer + 2;
		out.index = {0, ib[4], 4};
		if (ib[1] != 0xa04 || ib[4] != 24 || !Address(ib + 2, 24, out.index.gpuAddress)
			|| G::GetIndexSnapshotRange(IndexedDraw(), &out.index, out.required) != G::Success)
			return false;
		const auto& slot = out.stages[5].slots[0].binding;
		if (slot.gpuAddress < out.required.gpuAddress + out.required.byteSize
			&& out.required.gpuAddress < slot.gpuAddress + slot.byteSize)
			return false;
		return true;
	}

public:
	// Require the exact 6 x little-endian uint32 snapshot from Describe.
	// Repeated and sparse indices are allowed. Report the enclosing range.
	static bool ResolveIndices(const Plan& plan, uint64_t address,
		const uint8_t* snapshot, size_t bytes, Bounds& bounds)
	{
		bounds = {};
		const auto& slot = plan.stages[5].slots[0].binding;
		if (!snapshot || bytes != 24 || plan.required.byteSize != bytes
			|| plan.required.gpuAddress != address || address != plan.index.gpuAddress
			|| !address || plan.index.byteSize != bytes || plan.index.indexSize != 4
			|| slot.binding != 0 || slot.byteSize != 64 || slot.stride != 16
			|| !slot.gpuAddress || !plan.history.indexedCount)
			return false;
		const G::VertexElement elements[] = {{0, 0, 8, 4}, {0, 8, 8, 4}};
		G::Plan inputs;
		if (G::Analyze(IndexedDraw(), &plan.index, snapshot, bytes, &slot, 1,
			elements, 2, inputs) != G::Success || inputs.vertexRangeCount != 1)
			return false;
		bounds = {inputs.minimumVertex, inputs.maximumVertex, inputs.vertexRanges[0]};
		return true;
	}

private:
	static G::Draw IndexedDraw() { return {true, 0, 0, 0, 6, 0}; }

	template<class> friend class IntelN100Gen12MeshFetch;
	friend class IntelN100Gen12MeshSources;
	friend class IntelN100Gen12MeshInputPackets;

	static bool Address(const uint32_t* words, size_t length, uint64_t& result)
	{
		const uint64_t raw = words[0] | uint64_t(words[1]) << 32;
		const uint64_t limit = UINT64_C(1) << 48;
		result = raw & (limit - 1);
		return result && !(result & 3) && length <= limit - result
			&& (raw < limit || (raw >> 47) == 0x1ffff);
	}

	static bool Slot(const uint32_t* p, size_t word, uint32_t id,
		uint32_t stride, uint32_t size, Buffer& out)
	{
		out = {{id, 0, size, stride}, word};
		return p[0] == (0x02044000u | id << 26 | stride) && p[3] == size
			&& Address(p + 1, size, out.binding.gpuAddress);
	}

	static bool Elements(const uint32_t* p, bool noFetch, bool indexed, bool color)
	{
		// The nonindexed pass leaves the old buffers bound but uses a
		// constant-only element. No source components reference slot 31.
		if (noFetch)
			return p[0] == 0x78090001 && p[1] == 0x7e870000 && p[2] == 0x22220000;
		if (indexed)
			return p[0] == 0x78090003 && p[1] == 0x02850000 && p[2] == 0x11230000
				&& p[3] == 0x02850008 && p[4] == 0x11230000;
		return p[0] == (color ? 0x78090005u : 0x78090003u)
			&& p[1] == 0x06000000 && p[2] == 0x12220000
			&& p[3] == 0x02400000 && p[4] == 0x11130000
			&& (!color || (p[5] == 0x06000010 && p[6] == 0x11110000));
	}

	static bool CheckClear(const Stage& stage, bool color)
	{
		const G::VertexBuffer buffers[] = {stage.slots[0].binding, stage.slots[1].binding};
		const G::VertexElement elements[] = {{1, 0, 16, 4}, {0, 0, 12, 4}, {1, 16, 16, 4}};
		G::Plan inputs;
		if (G::Analyze({false, 0, 3, 0, 0, 0}, NULL, NULL, 0, buffers, 2,
			elements, color ? 3 : 2, inputs) != G::Success || inputs.vertexRangeCount != 2)
			return false;
		for (size_t j = 0; j < 2; ++j) {
			const auto& range = inputs.vertexRanges[j];
			if (range.binding != j || range.gpuAddress != buffers[j].gpuAddress
				|| range.byteSize != buffers[j].byteSize)
				return false;
		}
		return true;
	}
};
