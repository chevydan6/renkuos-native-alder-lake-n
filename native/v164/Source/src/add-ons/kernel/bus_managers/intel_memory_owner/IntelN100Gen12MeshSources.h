// SPDX-License-Identifier: MIT
#pragma once

#include "IntelN100Gen12FrameView.h"
#include "IntelN100Gen12FrameFetch.h"
#include "IntelN100Gen12MeshBindings.h"
#include "IntelN100Gen12PushConstantPolicy.h"
#include "IntelN100Gen12StateBaseAddressDecoder.h"

// A lease-local plan for vertex fetches and direct push inputs. Keep
// overlapping uses of the same allocation backed by a single frozen copy.
// Discard the entire workspace on failure. This is not an execution image.
class IntelN100Gen12MeshSources {
	using Push = IntelN100Gen12PushConstantPolicy;
	using SBA = IntelN100Gen12StateBaseAddressDecoder;

public:
	// Disjoint push prefixes are collected before larger uniform views
	// merge them. Bound this intermediate count independently of the
	// frozen byte budget. Frame preparation charges sizeof(Workspace).
	// The aggregate includes vertex fetches, direct constants and all
	// merged RAW views. The heap workspace and the packed owner image
	// are charged independently before allocation.
	enum { MaxRanges = 4096, MaxBytes = 512 * 1024 };
	struct Span {
		uint64_t handle, address;
		size_t bytes, offset;
	};
	Span spans[MaxRanges];
	uint8_t data[MaxBytes];
	size_t used, bytes, packets;

	void Reset()
	{
		used = bytes = packets = 0;
	}

	// Keep sorted disjoint intervals. Do not fill gaps or merge distinct
	// allocations, even when their GPU addresses are adjacent.
	bool Add(uint64_t handle, uint64_t address, size_t size)
	{
		const uint64_t limit = UINT64_C(1) << 48;
		if (!handle || !address || address >= limit || !size || size > limit - address
			|| size > MaxBytes)
			return false;
		uint64_t end = address + size;
		size_t first = 0;
		while (first < used) {
			const Span& a = spans[first];
			const uint64_t stop = a.address + a.bytes;
			if (stop > address || (stop == address && a.handle == handle))
				break;
			++first;
		}
		size_t after = first;
		while (after < used) {
			const Span& a = spans[after];
			if (a.address > end || (a.address == end && a.handle != handle))
				break;
			if (a.handle != handle)
				return false;
			if (a.address < address)
				address = a.address;
			if (a.address + a.bytes > end)
				end = a.address + a.bytes;
			++after;
		}
		if (end - address > MaxBytes)
			return false;
		if (first == after) {
			if (used == MaxRanges)
				return false;
			for (size_t k = used; k > first; --k)
				spans[k] = spans[k - 1];
			++used;
		} else if (after > first + 1) {
			for (size_t k = after; k < used; ++k)
				spans[first + 1 + k - after] = spans[k];
			used -= after - first - 1;
		}
		spans[first] = {handle, address, size_t(end - address), 0};
		return true;
	}

	// The caller has already checked packet order through batch end.
	// Decode slots 2/3 individually, including external user uniforms.
	template<class Resolve>
	bool Constants(const uint32_t* w, size_t count, Resolve resolve)
	{
		SBA::State state;
		size_t consumed = 0;
		if (!w || count < 35 || SBA::Decode(w + 13, count - 13, state, consumed) != SBA::Success
			|| consumed != 22 || !state.dynamicState.modifyEnable
			|| !state.dynamicStateSizeModifyEnable || !state.dynamicStateSizeUnits)
			return false;
		const uint64_t base = state.dynamicState.address;
		const uint64_t length = uint64_t(state.dynamicStateSizeUnits) << 12;
		const uint64_t heap = resolve(base, 1);
		if (!heap)
			return false;
		const Push::ExternalSourceResolver external = {
			[](void* ctx, uint64_t addr, size_t size) -> uint64_t {
				return (*static_cast<Resolve*>(ctx))(addr, size);
			}, &resolve
		};
		size_t clears = 0;
		for (size_t i = 35; i < count;) {
			const uint32_t op = w[i];
			const size_t n = !op || op == 0x680b0000 || op == 0x05000000
				? 1 : 2 + (op & 255);
			if (n > count - i)
				return false;
			// Each clear consumes three positions and one constant attribute.
			// Freeze these under the same lease and alias checks as pushes.
			if (op == 0x78080007) {
				if (clears >= 4 || !ClearLayout(w, count, i, clears % 2)
					|| w[i + 1] != 0x0204400c || w[i + 4] != 36
					|| w[i + 5] != 0x06044000 || w[i + 8] != (clears % 2 ? 32u : 16u))
					return false;
				for (size_t j = i + 2; j <= i + 6; j += 4) {
					uint64_t address;
					const size_t bytes = w[j + 2];
					if (!IntelN100Gen12FrameFetch::Address(w + j, bytes, address)
						|| address < base || address - base > length || bytes > length - (address - base)
						|| resolve(address, bytes) != heap || !Add(heap, address, bytes))
						return false;
				}
				++clears;
			}
			if (op == 0x78150409 || op == 0x78170409) {
				Push::Packet p;
				if (!Push::Decode(w + i, n, Push::kMocs, base, length, p, &external)
					|| p.ranges[0].bytes || p.ranges[1].bytes || !p.ranges[3].bytes
					|| (p.stage == Push::Pixel && p.ranges[2].bytes))
					return false;
				for (unsigned k = 2; k < 4; ++k) {
					const auto& r = p.ranges[k];
					if (!r.bytes)
						continue;
					const uint64_t id = p.externalHandles[k] ? p.externalHandles[k] : heap;
					if (id != resolve(r.address, r.bytes) || !Add(id, r.address, r.bytes))
						return false;
				}
				++packets;
			}
			i += n;
		}
		return packets != 0 && clears == 4;
	}

	// ClearState fixes the packet order. Verify both component fetches
	// and the per-element divisors before trusting the two VB lengths.
	static bool ClearLayout(const uint32_t* words, size_t count, size_t start, bool color)
	{
		// Keep the absolute dword parity when inspecting source and relocated
		// commands. Padding can only follow a complete packet.
		using Run = IntelN100Gen12IndexedRun;
		const size_t elements = color ? 7 : 5;
		const size_t slots = color ? 3 : 2;
		if (!words || start >= count || count - start < 9 || words[start] != 0x78080007)
			return false;
		size_t i = Run::AlignPacket(words, count, start + 9);
		if (count - i < elements
			|| !IntelN100Gen12FrameFetch::Elements(words + i, false, false, color))
			return false;
		i = Run::AlignPacket(words, count, i + elements);
		if (i == count || words[i] != 0x680b0000)
			return false;
		i = Run::AlignPacket(words, count, i + 1);
		if (count - i < 2 || words[i] != 0x784a0000 || words[i + 1] != 0xa0000000)
			return false;
		i = Run::AlignPacket(words, count, i + 2);
		if (count - i < 3 || words[i] != 0x78560001 || words[i + 1] || words[i + 2])
			return false;
		for (size_t slot = 0; slot < slots; ++slot) {
			i = Run::AlignPacket(words, count, i + 3);
			if (count - i < 3 || words[i] != 0x78490001 || words[i + 1] != slot
				|| words[i + 2])
				return false;
		}
		return true;
	}

	// Captured two-entry tables are exclusively vertex tables. Merge the
	// complete RAW views with the push and vertex spans before copying.
	// These ranges do not establish program linkage or authorize dispatch.
	template<class Resolve>
	bool VertexViews(const IntelN100Gen12MeshBindings& b, const uint32_t* words,
		size_t count, Resolve resolve)
	{
		using View = IntelN100Gen12FrameView;
		if (!words || !b.committed || b.committed > b.MaxDraws || b.surfaceCount > b.MaxSurfaces)
			return false;
		for (const auto& table : b.tables) {
			if (table.count != 2)
				continue;
			for (unsigned i = 0; i < 2; ++i) {
				const unsigned k = table.slots[i];
				View::Range r;
				if (k >= b.surfaceCount || !View::Decode(b.surfaces[k].bytes, 64,
						i ? View::Uniform : View::Indirect, r))
					return false;
				const uint64_t handle = resolve(r.address, r.bytes);
				if (!handle || !Add(handle, r.address, r.bytes))
					return false;
			}
		}
		// Constants has checked packet encoding, address form and lease.
		// The active RAW uniform view and pushed prefix must name the
		// same input, even if the table or constant survived a state change.
		for (size_t i = 0; i < b.committed; ++i) {
			const auto& draw = b.draws[i];
			if (draw.vertex == b.None)
				continue;
			const size_t word = draw.vertexPush;
			if (draw.vertex >= b.MaxTables || draw.word >= count || word >= draw.word
				|| draw.word - word < Push::kPacketDwords || words[word] != 0x78150409)
				return false;
			const auto& table = b.tables[draw.vertex];
			View::Range r;
			if (table.count != 2 || table.slots[1] >= b.surfaceCount
				|| !View::Decode(b.surfaces[table.slots[1]].bytes, 64, View::Uniform, r))
				return false;
			const uint64_t encoded = words[word + 9] | (uint64_t(words[word + 10]) << 32);
			const size_t bytes = (words[word + 2] >> 16) * Push::kBytes;
			if (!bytes || bytes > r.bytes || r.address != (encoded & ((UINT64_C(1) << 48) - 1)))
				return false;
		}
		return true;
	}

	template<class Copy>
	bool Freeze(Copy copy)
	{
		size_t offset = 0;
		bytes = 0;
		for (size_t i = 0; i < used; ++i) {
			auto& a = spans[i];
			if (a.bytes > MaxBytes - offset || !copy(a, data + offset))
				return false;
			a.offset = offset;
			offset += a.bytes;
		}
		bytes = offset;
		return bytes != 0;
	}
};
