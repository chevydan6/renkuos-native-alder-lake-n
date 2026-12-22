// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12MeshMaterials.h"

// Immutable external texture inputs only. The world and warp colors are
// produced within the frame and must never be seeded from this snapshot.
class IntelN100Gen12MeshTextures {
	using B = IntelN100Gen12MeshBindings;
	using M = IntelN100Gen12MeshMaterials;
	using V = IntelN100Gen12FrameView;
public:
	enum { Alignment = 65536 };
	struct Span {
		uint64_t handle, address;
		size_t bytes, offset, surface;
	};
	Span spans[B::MaxSurfaces];
	uint8_t descriptors[B::MaxSurfaces][64];
	uint16_t slots[B::MaxSurfaces];
	size_t used, bytes, committed;
	bool planned;

	bool Plan(const B& bindings, const M& materials, size_t capacity)
	{
		planned = false;
		used = bytes = committed = 0;
		memset(slots, 0xff, sizeof(slots));
		if (!bindings.committed || bindings.committed != materials.committed
			|| bindings.surfaceCount > B::MaxSurfaces)
			return false;
		for (size_t i = 0; i < bindings.surfaceCount; ++i) {
			const auto& e = materials.entries[i];
			if (e.role != V::Sampled || !e.externalRead)
				continue;
			const auto& r = e.range;
			V::Range check;
			if (!e.handle || !V::Decode(bindings.surfaces[i].bytes, 64, V::Sampled, check)
				|| check.address != r.address || check.bytes != r.bytes)
				return false;
			size_t k = 0;
			for (; k < used; ++k) {
				const auto& a = spans[k];
				if (a.address + a.bytes <= r.address || r.address + r.bytes <= a.address)
					continue;
				if (a.handle != e.handle || a.address != r.address || a.bytes != r.bytes
					|| memcmp(bindings.surfaces[a.surface].bytes, bindings.surfaces[i].bytes, 64))
					return false;
				break;
			}
			if (k == used) {
				if (r.bytes > capacity - bytes)
					return false;
				const auto padding = (Alignment - (r.bytes % Alignment)) % Alignment;
				if (padding > capacity - bytes - r.bytes)
					return false;
				spans[used++] = {e.handle, r.address, size_t(r.bytes), bytes, i};
				memcpy(descriptors[k], bindings.surfaces[i].bytes, 64);
				bytes += r.bytes + padding;
			}
			slots[i] = uint16_t(k);
		}
		planned = used != 0;
		return planned;
	}

	// Heap storage is fresh, separate and budgeted by the owner. The
	// caller discards the entire destination on any failed copy.
	template<class Copy>
	bool Freeze(uint8_t* dst, size_t capacity, Copy copy)
	{
		committed = 0;
		if (!planned || !dst || !used || !bytes || bytes > capacity || used > B::MaxSurfaces)
			return false;
		for (size_t i = 0; i < used; ++i) {
			const auto& a = spans[i];
			const size_t end = i + 1 == used ? bytes : spans[i + 1].offset;
			if (end > bytes || a.offset >= end || !a.bytes || a.bytes > end - a.offset
				|| !copy(a, dst + a.offset))
				return false;
			memset(dst + a.offset + a.bytes, 0, end - a.offset - a.bytes);
		}
		committed = used;
		return true;
	}

	// Only rewrite the base of a validated external view. The owner proves
	// allocation placement and binding separately before GPU publication.
	bool Relocate(const B& bindings, size_t surface, uint64_t base, size_t capacity,
		uint8_t (&out)[64]) const
	{
		const uint64_t limit = UINT64_C(1) << 47;
		if (!planned || !committed || committed != used || used > B::MaxSurfaces
			|| !bindings.committed || surface >= bindings.surfaceCount || surface >= B::MaxSurfaces
			|| slots[surface] >= used || !base || base % Alignment || base >= limit
			|| capacity < bytes || bytes > limit - base)
			return false;
		const auto& a = spans[slots[surface]];
		if (a.offset >= bytes || a.bytes > bytes - a.offset || a.offset % Alignment)
			return false;
		uint8_t data[64];
		const auto* original = descriptors[slots[surface]];
		if (memcmp(original, bindings.surfaces[surface].bytes, sizeof(data)))
			return false;
		memcpy(data, original, sizeof(data));
		V::Range range;
		if (!V::Decode(data, sizeof(data), V::Sampled, range)
			|| range.address != a.address || range.bytes != a.bytes)
			return false;
		const uint64_t address = base + a.offset;
		memcpy(data + 32, &address, sizeof(address));
		if (!V::Decode(data, sizeof(data), V::Sampled, range)
			|| range.address != address || range.bytes != a.bytes)
			return false;
		memcpy(out, data, sizeof(data));
		return true;
	}
};
