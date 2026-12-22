// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12MeshBindings.h"
#include "IntelN100Gen12MeshSamplers.h"
#include "IntelN100Gen12FrameView.h"

// Track the three color targets through the composite. The caller proves
// command history, ownership and lease identity. No shader approval here.
class IntelN100Gen12MeshMaterials {
	using B = IntelN100Gen12MeshBindings;
	using S = IntelN100Gen12MeshSamplers;
	using V = IntelN100Gen12FrameView;
public:
	struct Entry {
		V::Range range;
		uint64_t handle;
		V::Role role;
		bool externalRead;
	};
	struct Border {
		uint32_t offset;
		uint8_t bytes[16];
	};
	Entry entries[B::MaxSurfaces], targets[3];
	Border borders[B::MaxSamplers * 2];
	uint8_t indirectBytes[B::MaxSurfaces][64];
	size_t borderCount, committed;
	IntelN100Gen12FrameExtent extent;

	template<class Composite, class Resolve, class CopyBorder, class Read>
	bool Check(const B& b, const Composite& c, uint64_t heapBytes,
		Resolve resolve, CopyBorder copyBorder, Read read)
	{
		committed = borderCount = 0;
		const auto& depthPlane = c.ui.attachments.depth;
		extent = {depthPlane.width, depthPlane.height};
		memset(targets, 0, sizeof(targets));
		memset(entries, 0, sizeof(entries));
		if (!extent.FitsFrame() || !b.committed || b.committed > B::MaxDraws || b.surfaceCount > B::MaxSurfaces
			|| b.samplerCount > B::MaxSamplers)
			return false;
		unsigned links = 0, clears = 0;
		for (size_t i = 0; i < b.committed; ++i) {
			const auto& d = b.draws[i];
			if (d.pixel >= B::MaxTables)
				return false;
			const auto& t = b.tables[d.pixel];
			const bool depth = !i || d.word == c.ui.depthClear;
			const bool clear = depth || d.word == c.warpClear || d.word == c.ui.colorClear;
			const bool fullscreen = d.word == c.warp || d.word == c.post;
			const unsigned pass = d.word < c.warpClear ? 0 : d.word < c.ui.depthClear ? 1 : 2;
			// Direct point sprites write the world color without sampling.
			if ((d.points && (clear || pass != 0 || d.sampler != B::None))
				|| ((clear || d.points) ? t.count != 1 : (t.count != 3 && t.count != 5))
				|| (t.count == 5 && pass != 0))
				return false;
			const auto slot = t.slots[0];
			if (!Record(b, slot, depth ? V::Null : V::Color, resolve))
				return false;
			if (!depth) {
				const auto& color = entries[slot];
				if (!targets[pass].handle)
					targets[pass] = color;
				if (!Same(targets[pass], color))
					return false;
			}
			if (clear) {
				++clears;
				continue;
			}
			if (d.points)
				continue;
			if (d.sampler >= b.samplerCount)
				return false;
			const auto& sampler = b.samplers[d.sampler];
			const auto mode = fullscreen ? S::Pixel : t.count == 5 ? S::Lightmap : S::Normalized;
			S::Report state;
			if (sampler.count != t.count / 2
				|| !S::Decode(sampler.bytes, 16 * sampler.count, mode, heapBytes, state))
				return false;
			for (unsigned j = 0; j < state.count; ++j) {
				const auto view = t.slots[1 + state.count + j];
				const auto indirect = t.slots[1 + j];
				if (!Record(b, indirect, V::Indirect, resolve)
					|| !Record(b, view, V::Sampled, resolve, fullscreen))
					return false;
				entries[indirect].externalRead = true;
				if (fullscreen) {
					V::Range single;
					if (!pass || !Same(targets[pass - 1], entries[view])
						|| !V::Decode(b.surfaces[view].bytes, 64, V::Sampled, single, true, extent))
						return false;
					links |= 1u << pass;
				} else
					entries[view].externalRead = true;
				const uint32_t offset = state.states[j].borderColorOffset;
				size_t k = 0;
				while (k < borderCount && borders[k].offset != offset)
					++k;
				if (k == borderCount) {
					if (k == B::MaxSamplers * 2 || !copyBorder(offset, borders[k].bytes))
						return false;
					borders[k].offset = offset;
					++borderCount;
				}
			}
		}
		if (links != 6 || clears != 4 || !targets[2].handle)
			return false;
		for (unsigned i = 0; i < 3; ++i) {
			for (unsigned j = 0; j < i; ++j) {
				if (Overlap(targets[i], targets[j]))
					return false;
			}
			for (size_t j = 0; j < b.surfaceCount; ++j) {
				if (entries[j].externalRead && Overlap(targets[i], entries[j]))
					return false;
			}
		}
		// Distinct records may reference one indirect backing, disjoint from images.
		for (size_t i = 0; i < b.surfaceCount; ++i) {
			const auto& e = entries[i];
			if (e.role != V::Indirect)
				continue;
			size_t prior = i;
			for (size_t j = 0; j < b.surfaceCount; ++j) {
				const auto& other = entries[j];
				if (j == i || !Overlap(e, other))
					continue;
				if (other.role != V::Indirect || !Same(e, other))
					return false;
				if (j < prior)
					prior = j;
			}
			if (prior < i)
				memcpy(indirectBytes[i], indirectBytes[prior], 64);
			else if (!read(e, indirectBytes[i]))
				return false;
		}
		committed = b.committed;
		return true;
	}

private:
	static bool Same(const Entry& a, const Entry& b)
	{
		return a.handle && a.handle == b.handle && a.range.address == b.range.address
			&& a.range.bytes == b.range.bytes;
	}

	static bool Overlap(const Entry& a, const Entry& b)
	{
		return a.handle && a.handle == b.handle && a.range.address < b.range.address + b.range.bytes
			&& b.range.address < a.range.address + a.range.bytes;
	}

	template<class Resolve>
	bool Record(const B& b, unsigned slot, V::Role role, Resolve resolve, bool fullscreen = false)
	{
		if (slot >= b.surfaceCount)
			return false;
		auto& e = entries[slot];
		if (e.handle)
			return e.role == role;
		// Only the two internal composite reads share the framebuffer
		// dimensions. Material textures keep their own mip layout.
		const auto size = role == V::Sampled && !fullscreen
			? IntelN100Gen12FrameExtent{256, 256} : extent;
		if (!V::Decode(b.surfaces[slot].bytes, 64, role, e.range, fullscreen, size))
			return false;
		if (role == V::Null)
			return true;
		e.role = role;
		e.handle = resolve(e.range.address, e.range.bytes, role);
		return e.handle != 0;
	}
};
