// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12FrameMaterials.h"
#include "IntelN100Gen12FramePlanes.h"

// Offline relocation of image references in one captured snapshot. The caller
// reserves a separate low VA arena and nonaliasing heap workspace. Descriptor
// placement, binding tables, other addresses and actual storage remain external.
// Neither this partial batch nor the copied descriptors may be submitted.
template<class VM>
class IntelN100Gen12FrameImages {
public:
	using Materials = IntelN100Gen12FrameMaterials<VM>;
	using Pass = typename Materials::Pass;
	using Planes = IntelN100Gen12FramePlanes<VM>;
	using Slot = typename Planes::Slot;
	using View = IntelN100Gen12FrameView;
	using Input = typename Materials::Direct::Input;
	using Range = typename Materials::Range;
	struct Layout {
		Slot depthStencil[2], color[2], sampled[3];
	};
	struct Surface {
		Range descriptor;
		uint8_t bytes[64];
	};
	struct Workspace {
		typename Materials::Output capture;
		uint32_t words[Planes::History::Run::MaxCommands];
		Surface clear[2], fullscreenColor, fullscreenSample;
		Surface indexedColor[Materials::MaxRuns], indexedSample[Materials::MaxRuns];
		size_t committed;
	};

	static bool SampleSlot(const typename Materials::Output& c, const Layout& layout,
		size_t index, Slot& slot)
	{
		size_t offset, bytes;
		if (!Materials::Span(c, index, offset, bytes))
			return false;
		const Slot& pool = layout.sampled[offset ? 2 : 1];
		const size_t skip = offset ? offset - Materials::FirstBytes : 0;
		if (skip > pool.bytes || bytes > pool.bytes - skip || pool.base > UINT64_MAX - skip)
			return false;
		slot = {pool.base + skip, bytes};
		return true;
	}

	static bool Relocate(const VM& vm, uint64_t lease, const uint32_t* source,
		size_t count, uint64_t scratch, const typename Pass::Record (&records)[Pass::RecordCount],
		const typename Pass::Mapping* maps, size_t mapCount, const Layout& layout, Workspace& out)
	{
		out.committed = 0;
		if (!source || !count || count > Planes::History::Run::MaxCommands
			|| !Disjoint(layout, scratch))
			return false;
		memcpy(out.words, source, count * sizeof(uint32_t));
		auto& c = out.capture;
		if (!Materials::Capture(vm, lease, out.words, count, scratch, records, maps, mapCount, c))
			return false;
		const auto& tables = c.uniforms.tables;
		if (!Planes::Patch(tables.direct, out.words, count, scratch, layout.depthStencil, c.work))
			return false;

		// Early table order is checked by FramePassTables. Each clear
		// and every later write to that attachment share a single slot.
		const auto extent = tables.direct.plan.history.extent;
		if (!Move(c.records[3], View::Color, c.firstTarget, layout.color[0], out.clear[0], extent)
			|| !Move(c.records[6], View::Color, c.firstTarget, layout.color[0], out.fullscreenColor, extent)
			|| !Move(c.records[8], View::Sampled, c.fullscreenImage,
				layout.sampled[0], out.fullscreenSample, extent)
			|| !Move(c.records[12], View::Color, c.target, layout.color[1], out.clear[1], extent))
			return false;
		for (size_t i = 0; i < tables.materialsUsed; ++i) {
			const auto& ps = tables.materials[i].ps;
			Slot sample;
			if (!SampleSlot(c, layout, i, sample)
				|| !Move(tables.surfaces[ps.surface[0]], View::Color, c.target,
					layout.color[1], out.indexedColor[i], extent)
				|| !Move(tables.surfaces[ps.surface[2]], View::Sampled, c.images[i],
					sample, out.indexedSample[i]))
				return false;
		}
		if (!vm.RootLeaseAllowsAccess(lease))
			return false;
		out.committed = count;
		return true;
	}

private:
	template<class> friend class IntelN100Gen12FrameData;
	static bool Disjoint(const Layout& layout, uint64_t scratch)
	{
		const Slot slots[] = {layout.depthStencil[0], layout.depthStencil[1],
			layout.color[0], layout.color[1], layout.sampled[0], layout.sampled[1],
			layout.sampled[2], {scratch, 8}};
		const uint64_t limit = UINT64_C(1) << 47;
		if (!scratch || scratch > limit * 2 - 8)
			return false;
		for (size_t i = 0; i < 8; ++i) {
			const auto& s = slots[i];
			if (i < 7 && (!s.base || s.base % 4096 || s.base >= limit
				|| !s.bytes || s.bytes > limit - s.base))
				return false;
			for (size_t j = 0; j < i; ++j) {
				if (s.base < slots[j].base + slots[j].bytes && slots[j].base < s.base + s.bytes)
					return false;
			}
		}
		return true;
	}

	static bool Move(const Input& original, View::Role role, const Range& image,
		const Slot& slot, Surface& result, IntelN100Gen12FrameExtent extent = {256, 256})
	{
		View::Range r;
		if (original.range.requestedBytes != sizeof(result.bytes)
			|| !View::Decode(original.data, sizeof(result.bytes), role, r, false, extent)
			|| r.address != image.requestedAddress || r.bytes != image.requestedBytes
			|| r.bytes > slot.bytes)
			return false;
		result.descriptor = original.range;
		memcpy(result.bytes, original.data, sizeof(result.bytes));
		memcpy(result.bytes + 32, &slot.base, sizeof(slot.base));
		return View::Decode(result.bytes, sizeof(result.bytes), role, r, false, extent)
			&& r.address == slot.base && r.bytes == image.requestedBytes;
	}
};
