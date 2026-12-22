// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12DrawDynamicState.h"
#include "IntelN100Gen12IndexedRun.h"
#include "IntelN100Gen12MeshMaterials.h"

// Offline packing of fixed graphics state, PS samplers and border records.
// Source primary, bindings and material snapshots must share one lease.
// Copy must check the dynamic allocation, exclusions and range identity.
// Caller supplies private buffers and handles SBA, push and scratch separately.
class IntelN100Gen12MeshDynamic {
	using B = IntelN100Gen12MeshBindings;
	using M = IntelN100Gen12MeshMaterials;
	using S = IntelN100Gen12MeshSamplers;
	using D = IntelN100Gen12DrawDynamicState;
	using SBA = IntelN100Gen12StateBaseAddressDecoder;
public:
	size_t committed;

	// The caller has walked complete packets up to this pointer. Only a
	// decoded PS_BLEND can supply the preceding control, never a payload
	// that happens to look like a header. Prefer the following control on
	// clears, retaining the original ordering rule.
	static bool BlendControl(const uint32_t* w, size_t n, size_t pointer,
		size_t preceding, uint32_t& control)
	{
		using Run = IntelN100Gen12IndexedRun;
		if (!w || pointer >= n || n - pointer < 2 || D::Identify(w[pointer]) != D::kBlend)
			return false;
		const size_t next = Run::AlignPacket(w, n, pointer + 2);
		if (n - next >= 2 && w[next] == 0x784d0000)
			control = w[next + 1];
		else if (preceding < pointer && pointer - preceding >= 2
			&& w[preceding] == 0x784d0000
			&& Run::AlignPacket(w, n, preceding + 2) == pointer)
			control = w[preceding + 1];
		else
			return false;
		return true;
	}

	static size_t Required(const uint32_t* w, size_t n, const B& b, const M& m)
	{
		if (!w || n < 35 || n > B::MaxDwords || !b.committed || b.committed > B::MaxDraws
			|| b.committed != m.committed || !b.samplerCount || b.samplerCount > B::MaxSamplers
			|| !m.borderCount || m.borderCount > 2 * B::MaxSamplers
			|| !b.surfaceCount || b.surfaceCount > B::MaxSurfaces)
			return 0;
		size_t bytes = m.borderCount * 64 + b.samplerCount * 32;
		for (size_t i = 35; i < n;) {
			const size_t length = Length(w[i]);
			if (length > n-i)
				return 0;
			const auto kind = D::Identify(w[i]);
			if (kind != D::kCount)
				bytes += Slot(kind);
			i += length;
		}
		return bytes;
	}

	// Only the dynamic pointer dwords in a pre-existing private command
	// copy are changed. Discard both destinations on any error.
	template<class Copy>
	bool Pack(const uint32_t* w, size_t n, const B& b, const M& m, Copy copy,
		uint32_t* output, uint8_t* heap, size_t capacity)
	{
		committed = 0;
		const size_t bytes = Required(w, n, b, m);
		SBA::State state;
		size_t used = 0;
		if (!bytes || !heap || !output || output == w || capacity < bytes
			|| SBA::Decode(w+13, 22, state, used) != SBA::Success || used != 22
			|| !state.dynamicState.modifyEnable || !state.dynamicState.address
			|| !state.dynamicStateSizeModifyEnable || !state.dynamicStateSizeUnits)
			return false;
		const uint64_t base = state.dynamicState.address;
		const uint64_t extent = uint64_t(state.dynamicStateSizeUnits) << 12;
		const size_t samplerBase = bytes - b.samplerCount*32;
		const size_t borderBase = samplerBase - m.borderCount*64;
		memset(heap, 0, bytes);
		for (size_t j = 0; j < m.borderCount; ++j) {
			const auto& border = m.borders[j];
			if (border.offset % 64 || uint64_t(border.offset) + 16 > extent)
				return false;
			for (size_t k = 0; k < j; ++k)
				if (m.borders[k].offset == border.offset)
					return false;
			for (size_t k = 0; k < b.samplerCount; ++k) {
				const auto& sampler = b.samplers[k];
				if (sampler.count < 1 || sampler.count > 2
					|| Overlap(border.offset, 16, sampler.offset, 16 * sampler.count))
					return false;
			}
			memcpy(heap + borderBase + j*64, border.bytes, 16);
		}
		size_t cursor = 0, draw = 0, nextSampler = 0;
		uint32_t blend = 0, attributes = 0;
		unsigned known = 0, sampler = B::None;
		size_t psBlend = n;
		bool pixelActive = false;
		const uint8_t* indirect = nullptr;
		for (size_t i = 35; i < n;) {
			const uint32_t h = w[i];
			const auto kind = D::Identify(h);
			if (kind != D::kCount || h == 0x782f0000) {
				if (output[i] != h || output[i+1] != w[i+1])
					return false;
			}
			if (kind != D::kCount) {
				const auto desc = D::Describe(kind);
				const uint32_t ptr = w[i+1];
				const uint32_t offset = ptr & ~(desc.alignment-1);
				if ((ptr ^ offset) != desc.flags || uint64_t(offset) + desc.bytes > extent
					|| cursor + Slot(kind) > borderBase
					|| !copy(base + offset, desc.bytes, heap + cursor)
					|| !Consistent(w, i, offset, kind, b, m, heap, cursor))
					return false;
				if (kind == D::kBlend) {
					// Both pointer/control orders occur. Validate the selected
					// pair once complete, and again for every inheriting draw.
					uint32_t control;
					indirect = heap + cursor;
					if (!BlendControl(w, n, i, psBlend, control) || !Blend(indirect, control))
						return false;
				} else if (!D::Validate(kind, heap + cursor, desc.bytes))
					return false;
				known |= 1u << kind;
				output[i+1] = uint32_t(cursor) | desc.flags;
				cursor += Slot(kind);
			} else if (h == 0x784d0000) {
				psBlend = i;
				blend = w[i+1];
				if (blend != Shared && !D::ValidatePsBlend(blend))
					return false;
			} else if (h == 0x781f0004)
				attributes = (w[i+1] >> 22) & 63;
			else if (h == 0x7820000a) {
				pixelActive = (w[i+6] & 7) != 0;
				sampler = B::None;
			} else if (h == 0x782f0000) {
				size_t id = 0;
				while (id < b.samplerCount && b.samplers[id].offset != w[i+1])
					++id;
				if (id >= b.samplerCount || id > nextSampler || draw >= b.committed
					|| b.draws[draw].sampler != id)
					return false;
				sampler = unsigned(id);
				if (id == nextSampler)
					++nextSampler;
				output[i+1] = uint32_t(samplerBase + 32*id);
			} else if (h == 0x7b000005 || h == 0x7b000808) {
				if (draw >= b.committed || b.draws[draw].word != i)
					return false;
				const auto& d = b.draws[draw++];
				if (d.pixel >= B::MaxTables || d.sampler != sampler)
					return false;
				const auto& t = b.tables[d.pixel];
				const bool rectangle = h == 0x7b000005;
				const unsigned minimum = (1u << D::kColorCalc) | (1u << D::kCcViewport);
				if ((known & minimum) != minimum || (rectangle || d.points) != (t.count == 1)
					|| (d.points && (rectangle || attributes != 2 || sampler != B::None))
					|| (rectangle && sampler != B::None))
					return false;
				const bool psKnown = psBlend != n;
				if ((pixelActive && (!indirect || !psKnown || !(blend & (1u << 30))))
					|| (indirect && (!psKnown || !Blend(indirect, blend))))
					return false;
				if (!rectangle) {
					if (known != (1u << D::kCount)-1 || !pixelActive
						// Fullscreen programs without interpolants must remain opaque.
						|| (attributes == 0 ? D::BlendEnabled(psKnown, blend)
							: !D::MeshBlendMatches(attributes, D::BlendEnabled(psKnown, blend)))
						|| (!d.points && !Sample(b, m, t, sampler, extent, heap, bytes,
							borderBase, samplerBase)))
						return false;
				} else if (D::BlendEnabled(psKnown, blend))
					return false;
			}
			i += Length(h);
		}
		if (draw != b.committed || cursor != borderBase || nextSampler != b.samplerCount)
			return false;
		committed = bytes;
		return true;
	}

private:
	enum : uint32_t { Shared = 0x6398e600 };
	static bool Blend(const uint8_t* data, uint32_t control)
	{
		if (control != Shared)
			return D::ValidateForDraw(D::kBlend, data, 68, true, control);
		// FrameSolidInputs::ValidateBlend: same factors for alpha and
		// RGB. The independent-alpha equation is a different contract.
		const uint32_t expected[17] = {0, 0x8e607300, 0x6000000b};
		return !memcmp(data, expected, sizeof(expected));
	}
	static size_t Length(uint32_t h)
	{
		return !h || h == 0x680b0000 || h == 0x05000000 ? 1 : 2+(h & 255);
	}
	static size_t Slot(D::Kind kind)
	{
		return (D::Describe(kind).bytes + 63u) & ~63u;
	}
	static bool Overlap(uint64_t a, size_t n, uint64_t b, size_t m)
	{
		return a < b+m && b < a+n;
	}
	static bool Consistent(const uint32_t* w, size_t stop, unsigned offset, D::Kind kind,
		const B& b, const M& m, const uint8_t* heap, size_t cursor)
	{
		const size_t bytes = D::Describe(kind).bytes;
		for (size_t j = 0; j < b.samplerCount; ++j)
			if (Overlap(offset, bytes, b.samplers[j].offset, 16*b.samplers[j].count))
				return false;
		for (size_t j = 0; j < m.borderCount; ++j)
			if (Overlap(offset, bytes, m.borders[j].offset, 16))
				return false;
		size_t pos = 0;
		for (size_t i = 35; i < stop; i += Length(w[i])) {
			const auto k = D::Identify(w[i]);
			if (k == D::kCount)
				continue;
			const auto desc = D::Describe(k);
			const unsigned a = w[i+1] & ~(desc.alignment-1);
			if (Overlap(offset, bytes, a, desc.bytes)
				&& (offset != a || kind != k || memcmp(heap+pos, heap+cursor, bytes)))
				return false;
			pos += Slot(k);
		}
		return true;
	}

	static bool Sample(const B& b, const M& m, const B::Table& t, unsigned id,
		uint64_t extent, uint8_t* heap, size_t bytes, size_t borderBase, size_t samplerBase)
	{
		if (id >= b.samplerCount || (t.count != 3 && t.count != 5))
			return false;
		const auto& block = b.samplers[id];
		const unsigned count = t.count / 2;
		const unsigned size = 16*count;
		if (block.count != count || block.offset % 32 || uint64_t(block.offset)+size > extent)
			return false;
		const unsigned slot = t.slots[1+count];
		if (slot >= b.surfaceCount || m.entries[slot].role != IntelN100Gen12FrameView::Sampled)
			return false;
		const auto mode = count == 2 ? S::Lightmap
			: m.entries[slot].externalRead ? S::Normalized : S::Pixel;
		S::Report state;
		uint32_t offsets[2] = {};
		if (!S::Decode(block.bytes, size, mode, extent, state))
			return false;
		for (unsigned j = 0; j < count; ++j) {
			size_t k = 0;
			while (k < m.borderCount && m.borders[k].offset != state.states[j].borderColorOffset)
				++k;
			if (k == m.borderCount)
				return false;
			offsets[j] = uint32_t(borderBase + 64*k);
		}
		return S::Relocate(block.bytes, size, mode, extent, offsets, bytes,
			heap + samplerBase + id*32, 32);
	}
};
