// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12MeshTextures.h"
#include "IntelN100Gen12MeshRelocation.h"

// Rebuild ordinary 32-byte binding tables, direct surface descriptors
// and the PS indirect payloads. Inputs are frozen under the same lease.
// Caller provides disjoint owner allocations, validates SBA and applies
// the new surface-state base. No bindless or dispatch authorization.
class IntelN100Gen12MeshSurfaceHeap {
	using B = IntelN100Gen12MeshBindings;
	using M = IntelN100Gen12MeshMaterials;
	using T = IntelN100Gen12MeshTextures;
	using R = IntelN100Gen12MeshRelocation;
	using V = IntelN100Gen12FrameView;
public:
	enum { TableBytes = B::MaxTables * 32, Capacity = TableBytes + 128 * B::MaxSurfaces };
	struct Layout {
		uint64_t base, textureBase;
		size_t textureCapacity;
		uint64_t targets[3];
	};
	size_t committed;

	static size_t Required(const B& b, const M& m)
	{
		if (!b.committed || b.committed > B::MaxDraws || b.committed != m.committed
			|| !b.tableCount || b.tableCount > B::MaxTables
			|| !b.surfaceCount || b.surfaceCount > B::MaxSurfaces)
			return 0;
		size_t bytes = TableBytes + b.surfaceCount * 64;
		for (size_t i = 0; i < b.surfaceCount; ++i) {
			if (m.entries[i].role == V::Indirect)
				bytes += 64;
		}
		return bytes;
	}

	// Resolve returns the current lease-checked source handle. The RAW
	// VS views are captured by MeshSources, not by MeshMaterials. On
	// failure discard the whole destination, including partial writes.
	template<class Resolve>
	bool Pack(const B& b, const M& m, const T& textures, const R& relocation,
		const Layout& layout, Resolve resolve, uint8_t* dst, size_t capacity)
	{
		committed = 0;
		const size_t required = Required(b, m);
		if (!dst || !required || required > capacity || !textures.committed
			|| textures.committed != textures.used || textures.bytes > layout.textureCapacity
			|| !CheckLayout(m, layout, capacity))
			return false;
		memset(dst, 0, required);
		size_t tail = TableBytes + b.surfaceCount * 64;
		size_t tables = 0, written = 0;
		for (size_t i = 0; i < B::MaxTables; ++i) {
			const auto& table = b.tables[i];
			const unsigned count = table.count;
			if (!count)
				continue;
			if (count != 1 && count != 2 && count != 3 && count != 5)
				return false;
			++tables;
			for (unsigned j = 0; j < count; ++j) {
				const unsigned id = table.slots[j];
				if (id >= b.surfaceCount)
					return false;
				const auto& entry = m.entries[id];
				const bool vertex = count == 2;
				// Untouched material entries have no handle. Distinguish
				// them from depth-clear null targets by table and decoding.
				V::Role role;
				if (vertex) {
					if (entry.handle || entry.role != V::Null)
						return false;
					role = j ? V::Uniform : V::Indirect;
				} else if (!j) {
					role = count == 1 && !entry.handle ? V::Null : V::Color;
				} else
					role = j <= count / 2 ? V::Indirect : V::Sampled;
				if (!vertex && role != entry.role)
					return false;
				const bool internal = role == V::Sampled && !entry.externalRead;
				const auto size = role == V::Sampled && !internal
					? IntelN100Gen12FrameExtent{256, 256} : m.extent;
				const uint32_t offset = TableBytes + 64 * id;
				memcpy(dst + 32*i + 4*j, &offset, sizeof(offset));
				auto* desc = dst + offset;
				// All decoded roles have nonzero surface-type bits in DW0.
				// Repeated references must retain the same descriptor role.
				if (desc[3]) {
					V::Range check;
					if (!V::Decode(desc, 64, role, check, internal, size))
						return false;
					continue;
				}
				const auto& original = b.surfaces[id].bytes;
				V::Range src;
				if (!V::Decode(original, 64, role, src, internal, size))
					return false;
				uint8_t data[64];
				memcpy(data, original, 64);
				uint64_t address = 0;
				if (vertex) {
					const uint64_t handle = resolve(src.address, src.bytes);
					if (!handle || !relocation.Lookup(handle, src.address, src.bytes, address)
						|| !Separate(layout, capacity, address, src.bytes, m.extent.RgbaOrDepth().Bytes()))
						return false;
				} else if (src.address != entry.range.address || src.bytes != entry.range.bytes
					|| (role != V::Null && !entry.handle))
					return false;
				else if (role == V::Indirect) {
					if (!entry.externalRead || required - tail < 64 || src.bytes != 64)
						return false;
					address = layout.base + tail;
					memcpy(dst + tail, m.indirectBytes[id], 64);
					tail += 64;
				} else if (role == V::Sampled && entry.externalRead) {
					const auto k = textures.slots[id];
					if (k >= textures.used || k >= B::MaxSurfaces
						|| textures.spans[k].handle != entry.handle
						|| !textures.Relocate(b, id, layout.textureBase, layout.textureCapacity, data))
						return false;
					address = layout.textureBase + textures.spans[k].offset;
				} else if (role != V::Null) {
					if (entry.externalRead)
						return false;
					const unsigned limit = role == V::Sampled ? 2 : 3;
					for (unsigned k = 0; k < limit; ++k) {
						const auto& target = m.targets[k];
						if (target.handle == entry.handle && target.range.address == src.address
							&& target.range.bytes == src.bytes)
							address = layout.targets[k];
					}
					if (!address)
						return false;
				}
				memcpy(data + 32, &address, sizeof(address));
				V::Range check;
				if (!V::Decode(data, 64, role, check, internal, size)
					|| check.address != address || check.bytes != src.bytes || !data[3])
					return false;
				memcpy(desc, data, 64);
				++written;
			}
		}
		if (tables != b.tableCount || written != b.surfaceCount || tail != required)
			return false;
		committed = required;
		return true;
	}

private:
	static bool Fits(uint64_t base, size_t bytes)
	{
		const uint64_t limit = UINT64_C(1) << 47;
		return base && bytes && base < limit && bytes <= limit - base;
	}
	static bool Overlap(uint64_t a, size_t n, uint64_t b, size_t m)
	{
		return a < b + m && b < a + n;
	}
	static bool Separate(const Layout& l, size_t capacity, uint64_t address, size_t bytes,
		size_t targetBytes)
	{
		if (!Fits(address, bytes) || Overlap(l.base, capacity, address, bytes)
			|| Overlap(l.textureBase, l.textureCapacity, address, bytes))
			return false;
		for (unsigned i = 0; i < 3; ++i)
			if (Overlap(l.targets[i], targetBytes, address, bytes))
				return false;
		return true;
	}
	static bool CheckLayout(const M& m, const Layout& l, size_t capacity)
	{
		if (!m.extent.FitsFrame() || l.base % 4096 || !Fits(l.base, capacity) || l.textureBase % T::Alignment
			|| !Fits(l.textureBase, l.textureCapacity)
			|| Overlap(l.base, capacity, l.textureBase, l.textureCapacity))
			return false;
		for (unsigned i = 0; i < 3; ++i) {
			const auto& a = m.targets[i];
			const auto base = l.targets[i];
			const auto n = a.range.bytes;
			if (!a.handle || a.role != V::Color || n != m.extent.RgbaOrDepth().Bytes()
				|| base % 4096 || !Fits(base, n) || Overlap(base, n, l.base, capacity)
				|| Overlap(base, n, l.textureBase, l.textureCapacity))
				return false;
			for (unsigned j = 0; j < i; ++j)
				if (Overlap(base, n, l.targets[j], n) || a.range.address == m.targets[j].range.address)
					return false;
		}
		return true;
	}
};
