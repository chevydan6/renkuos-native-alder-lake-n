// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12FrameUniforms.h"
#include "IntelN100Gen12FrameSolidInputs.h"
#include "IntelN100Gen12FramePassTables.h"
#include "IntelN100Gen12DrawDynamicState.h"

// Offline L frame resource replay. No shader or GPU authorization. A serialized
// owner VM and a fresh non-aliasing heap Output are required. Only the
// outer committed count authorizes inspection of a completed snapshot.
template<class VM>
class IntelN100Gen12FrameMaterials {
public:
	using Pass = IntelN100Gen12FramePassTables;
	using Uniforms = IntelN100Gen12FrameUniforms<VM>;
	using Tables = typename Uniforms::Tables;
	using Direct = typename Tables::Direct;
	using Range = typename Direct::Range;
	using View = IntelN100Gen12FrameView;
	enum { FirstBytes = 475136, FirstMapping = (FirstBytes + 65535) & ~65535,
		SecondBytes = 94208, SharedBytes = 262144, MaxRuns = 3 };
	using Solid = IntelN100Gen12FrameSolidInputs<VM>;
	using Dynamic = IntelN100Gen12DrawDynamicState;
	struct Fixed {
		Range range;
		size_t word;
		uint8_t data[68];
	};
	struct Output {
		Fixed fixed[19];
		typename Solid::Output solid;
		typename Uniforms::Output uniforms;
		typename Pass::Output early;
		typename Pass::History::Run::Record work[Tables::Max];
		Range target, images[MaxRuns], firstTarget, fullscreenImage;
		typename Direct::Input records[Pass::RecordCount], fullscreenRaw, border;
		IntelN100Gen12FrameStorage fullscreenBytes;
		typename Direct::Input indirect[MaxRuns + 1];
		bool ys[MaxRuns];
		uint8_t sampled[FirstBytes + SharedBytes];
		size_t committed;
	};

	// Count transitions before allocating the private table heap. Adjacent
	// draws may inherit both pointers. A sampler-only change cannot be
	// represented by our single-definition binding table builder.
	static size_t Runs(const typename Pass::History::Run::Record* records, size_t count)
	{
		if (!records || !count || count > Tables::Max)
			return 0;
		size_t runs = 1;
		for (size_t i = 1; i < count; ++i) {
			if (records[i].psTable != records[i - 1].psTable)
				++runs;
			else if (records[i].sampler != records[i - 1].sampler)
				return 0;
		}
		return runs;
	}

	// Preserve the two read-only VM segments. Put the largest tile hull
	// in its own segment and pack the others in material order.
	static size_t TailBytes(size_t runs)
	{
		return runs == 2 ? SecondBytes : runs == MaxRuns ? SharedBytes : 0;
	}

	static bool Span(const Output& out, size_t i, size_t& offset, size_t& bytes)
	{
		offset = bytes = 0;
		const size_t runs = out.uniforms.tables.materialsUsed;
		const size_t tail = TailBytes(runs);
		if (!tail || i >= runs)
			return false;
		size_t largest = 0;
		for (size_t j = 0; j < runs; ++j) {
			const auto size = out.images[j].requestedBytes;
			if (!size || size % 4096 || size > FirstBytes)
				return false;
			if (size > out.images[largest].requestedBytes)
				largest = j;
		}
		size_t used = 0;
		for (size_t j = 0; j < runs; ++j) {
			if (j == largest)
				continue;
			// Both pools start on a 64 KiB boundary. Preserve this
			// alignment for Ys views after smaller Yf or Y0 images.
			if (out.ys[j])
				used = (used + 65535) & ~size_t(65535);
			if (used > tail)
				return false;
			if (j == i)
				offset = FirstBytes + used;
			const size_t size = out.images[j].requestedBytes;
			if (size > tail - used)
				return false;
			used += size;
		}
		bytes = out.images[i].requestedBytes;
		return true;
	}

	static bool CheckMaterialRuns(const typename Tables::Output& t)
	{
		if (!TailBytes(t.materialsUsed) || t.committed < 2 || t.committed > Tables::Max
			|| t.direct.committed != t.committed)
			return false;
		const auto* records = t.direct.records;
		unsigned material = 0;
		for (size_t i = 0; i < t.committed; ++i) {
			if (i && (records[i].psTable != records[i - 1].psTable
					|| records[i].sampler != records[i - 1].sampler)) {
				if (material + 1 >= t.materialsUsed || records[i].psTable == records[i - 1].psTable)
					return false;
				++material;
			}
			const auto& m = t.materials[material];
			const uint64_t table = m.ps.entries.range.requestedAddress;
			const uint64_t sampler = m.sampler.range.requestedAddress;
			if (t.materialIndex[i] != material
				|| table < t.tableBase || table - t.tableBase != records[i].psTable
				|| sampler < t.dynamicBase || sampler - t.dynamicBase != records[i].sampler)
				return false;
		}
		return material + 1 == t.materialsUsed;
	}

	static bool Capture(const VM& vm, uint64_t lease, const uint32_t* words,
		size_t count, uint64_t scratch, const Pass::Record (&records)[Pass::RecordCount],
		const Pass::Mapping* maps, size_t mapCount, Output& out)
	{
		out.committed = 0;
		auto& t = out.uniforms.tables;
		if (!Uniforms::Capture(vm, lease, words, count, scratch, out.uniforms)
			|| !CheckMaterialRuns(t))
			return false;
		// Both indexed runs reuse one color target and VS descriptor.
		const size_t vertex = t.vs[0].surface[0];
		for (size_t i = 0; i < t.committed; ++i) {
			if (t.vs[i].surface[0] != vertex)
				return false;
		}
		if (!Indirect(vm, lease, t, vertex, out.indirect[0]))
			return false;
		for (size_t i = 0; i < t.materialsUsed; ++i) {
			const auto& ps = t.materials[i].ps;
			View::Range color = {}, image = {};
			Range target = {};
			if (!Decode(t, ps.surface[0], View::Color, color)
				|| !Direct::Resolve(vm, lease, color.address, color.bytes, true, target)
				|| (i && !Direct::Same(target, out.target))
				|| !Indirect(vm, lease, t, ps.surface[1], out.indirect[i+1])
				|| !Decode(t, ps.surface[2], View::Sampled, image)
				|| !Direct::Resolve(vm, lease, image.address, image.bytes, false, out.images[i]))
				return false;
			uint32_t mode;
			memcpy(&mode, t.surfaces[ps.surface[2]].data + 20, sizeof(mode));
			out.ys[i] = (mode >> 18) == 2;
			out.target = target;
		}
		out.solid.committed = false;
		if (t.direct.plan.history.solid.present) {
			auto& s = out.solid;
			if (!Solid::Capture(vm, lease, words, count, t, s)
				|| !Direct::Same(s.target, out.target)
				|| !Direct::Same(s.indirect.range, out.indirect[0].range)
				|| memcmp(s.indirect.data, out.indirect[0].data, 64)
				|| memcmp(s.bytes, out.uniforms.bytes + t.committed * Uniforms::Stride,
					Uniforms::Span - Uniforms::Stride))
				return false;
		}
		if (!Pass::Decode(words, count, scratch, out.work, Tables::Max, records,
				Pass::RecordCount, maps, mapCount, out.early)
			|| !JoinEarly(vm, lease, records, out)
			|| !ReadDynamic(vm, lease, words, count, out) || !Disjoint(out)
			|| (out.solid.committed && !Solid::Disjoint(out.solid, out.firstTarget))
			|| !ConsistentBorders(out))
			return false;

		// Do not copy any image payload until both passes agree on all
		// target and input ranges. No partial copy commits this plan.
		memset(out.sampled, 0, FirstBytes + TailBytes(t.materialsUsed));
		Range fullscreen = {};
		if (!out.fullscreenBytes.Resize(out.fullscreenImage.requestedBytes)
			|| !vm.CopyClientRangeForSnapshot(lease, out.fullscreenImage.requestedAddress,
				out.fullscreenImage.requestedBytes, out.fullscreenBytes.Data(), fullscreen)
			|| !Direct::Same(out.fullscreenImage, fullscreen))
			return false;
		for (size_t i = 0; i < t.materialsUsed; ++i) {
			size_t offset, bytes;
			if (!Span(out, i, offset, bytes))
				return false;
			const auto& r = out.images[i];
			Range copied = {};
			if (!vm.CopyClientRangeForSnapshot(lease, r.requestedAddress,
					bytes, out.sampled + offset, copied)
				|| !Direct::Same(r, copied))
				return false;
		}
		if (!vm.RootLeaseAllowsAccess(lease))
			return false;
		out.committed = t.committed;
		return true;
	}

private:
	// ANV 0076 records only the first blend entry. Read all eight from
	// the VM. The host fixture models the seven unobserved entries.
	static bool ReadDynamic(const VM& vm, uint64_t lease, const uint32_t* words,
		size_t count, Output& out)
	{
		const auto& d = out.uniforms.tables.direct;
		const size_t stop = d.plan.history.indexedBegin;
		typename Tables::SBA::State state = {};
		size_t used = 0;
		if (count < 35 || stop > count
			|| Tables::SBA::Decode(words + 13, count - 13, state, used) != Tables::SBA::Success)
			return false;
		const uint64_t base = state.dynamicState.address;
		const uint64_t extent = uint64_t(state.dynamicStateSizeUnits) << 12;
		size_t n = 0;
		for (size_t i = 0; i < stop;) {
			const uint32_t h = words[i];
			const size_t length = h == 0x680b0000 || h == 0x69041310 ? 1 : 2 + (h & 255);
			if (length > stop - i)
				return false;
			const auto kind = Dynamic::Identify(h);
			if (kind != Dynamic::kCount) {
				const auto desc = Dynamic::Describe(kind);
				const uint32_t ptr = words[i+1];
				const uint32_t offset = ptr & ~(desc.alignment - 1);
				if (n >= 19 || (ptr & (desc.alignment - 1)) != desc.flags
					|| offset > extent || desc.bytes > extent - offset)
					return false;
				auto& f = out.fixed[n];
				f.word = i;
				Range copied = {};
				if (desc.bytes > sizeof(f.data)
					|| !Direct::Resolve(vm, lease, base + offset, desc.bytes, false, f.range)
					|| f.range.handle != out.border.range.handle
					|| Direct::Alias(f.range, d.scratch)
					|| !vm.CopyClientRangeForSnapshot(lease, base + offset, desc.bytes, f.data, copied)
					|| !Direct::Same(f.range, copied))
					return false;
				for (const auto& plane : d.attachments) {
					if (Direct::Alias(f.range, plane))
						return false;
				}
				for (size_t j = 0; j < n; ++j) {
					const auto& a = out.fixed[j];
					if (Direct::Alias(a.range, f.range) && (!Direct::Same(a.range, f.range)
						|| words[a.word] != h || memcmp(a.data, f.data, desc.bytes)))
						return false;
				}
				uint32_t blend = 0;
				if (kind == Dynamic::kBlend) {
					// BLORP clears emit PS_BLEND after the pointer.
					if (i + 3 < stop && words[i+2] == 0x784d0000)
						blend = words[i+3];
					else if (i >= 2 && words[i-2] == 0x784d0000)
						blend = words[i-1];
					else
						return false;
				}
				if (!Dynamic::ValidateForDraw(kind, f.data, desc.bytes,
						kind == Dynamic::kBlend, blend))
					return false;
				++n;
			}
			i += length;
		}
		return n == 19 && vm.RootLeaseAllowsAccess(lease);
	}

	// Re-read each of the five early tables and their referenced states
	// from the same lease. Logged records alone do not establish ownership.
	static bool JoinEarly(const VM& vm, uint64_t lease, const Pass::Record* records,
		Output& out)
	{
		const auto& d = out.uniforms.tables.direct;
		for (size_t i = 0; i < Pass::RecordCount; ++i) {
			const auto& r = records[i];
			auto& input = out.records[i];
			if (!Direct::Read(vm, lease, d, r.address, r.bytes, input)
				|| input.range.handle != r.handle || memcmp(input.data, r.data, r.bytes))
				return false;
		}
		const auto& s = out.early.surfaces;
		const auto matches = [](const Pass::Surface& surface, const Range& r) {
			return surface.handle == r.handle && surface.offset == r.offset
				&& surface.range.address == r.requestedAddress
				&& surface.range.bytes == r.requestedBytes;
		};
		if (!matches(s[6], out.target)
			|| !Direct::Resolve(vm, lease, s[1].range.address, s[1].range.bytes,
				true, out.firstTarget)
			|| !matches(s[1], out.firstTarget) || !matches(s[2], out.firstTarget)
			|| !Direct::Read(vm, lease, d, s[3].range.address, 64, out.fullscreenRaw)
			|| !matches(s[3], out.fullscreenRaw.range)
			|| !Direct::Read(vm, lease, d, out.early.borderAddress, 16, out.border)
			|| out.border.range.handle != out.records[4].range.handle
			|| !Direct::Resolve(vm, lease, s[4].range.address, s[4].range.bytes,
				false, out.fullscreenImage) || !matches(s[4], out.fullscreenImage))
			return false;
		return true;
	}

	// The fullscreen and indexed samplers in L share a border record.
	// Compare every pair, including the case where only two share it.
	static bool ConsistentBorders(const Output& out)
	{
		const auto& materials = out.uniforms.tables.materials;
		const typename Direct::Input* borders[] = {
			&out.border, &materials[0].border, &materials[1].border, &materials[2].border
		};
		for (size_t i = 0; i <= out.uniforms.tables.materialsUsed; ++i) {
			const auto& a = *borders[i];
			for (size_t j = 0; j < i; ++j) {
				const auto& b = *borders[j];
				if (Direct::Alias(a.range, b.range)
					&& (!Direct::Same(a.range, b.range)
						|| memcmp(a.data, b.data, Tables::Sampler::kBorderColorStateBytes)))
					return false;
			}
		}
		return true;
	}

	static bool Decode(const typename Tables::Output& t, size_t index,
		View::Role role, View::Range& r)
	{
		return index < t.surfacesUsed
			&& View::Decode(t.surfaces[index].data, 64, role, r, false,
				role == View::Color ? t.direct.plan.history.extent : IntelN100Gen12FrameExtent{256, 256});
	}

	static bool Indirect(const VM& vm, uint64_t lease, const typename Tables::Output& t,
		size_t index, typename Direct::Input& result)
	{
		View::Range r = {};
		return Decode(t, index, View::Indirect, r)
			&& Direct::Read(vm, lease, t.direct, r.address, r.bytes, result);
	}

	static bool Disjoint(const Output& out)
	{
		const auto& t = out.uniforms.tables;
		const auto& d = t.direct;
		const Range* added[] = {&out.target, &out.images[0], &out.images[1],
			&out.indirect[0].range, &out.indirect[1].range, &out.indirect[2].range,
			&out.firstTarget, &out.fullscreenImage, &out.fullscreenRaw.range,
			&out.images[2], &out.indirect[3].range};
		const size_t count = 5 + 2 * t.materialsUsed;
		for (size_t i = 0; i < count; ++i) {
			const auto* a = added[i];
			for (size_t j = 0; j < count; ++j) {
				const auto* b = added[j];
				if (a != b && Direct::Alias(*a, *b))
					return false;
			}
			for (const auto& plane : d.attachments) {
				if (Direct::Alias(*a, plane))
					return false;
			}
			for (const auto& f : out.fixed) {
				if (Direct::Alias(*a, f.range))
					return false;
			}
			for (const auto& r : out.records) {
				if (Direct::Alias(*a, r.range))
					return false;
			}
			if (Direct::Alias(*a, out.border.range) || Direct::Alias(*a, d.scratch) || Direct::Alias(*a, out.uniforms.range)
				|| Direct::Alias(*a, d.index.range) || Direct::Alias(*a, d.fullscreen.range))
				return false;
			for (const auto& v : d.vertices) {
				if (Direct::Alias(*a, v.range))
					return false;
			}
			for (size_t i = 0; i < t.committed; ++i) {
				if (Direct::Alias(*a, d.constants[2*i+1].range)
					|| Direct::Alias(*a, t.vs[i].entries.range))
					return false;
			}
			for (size_t i = 0; i < t.surfacesUsed; ++i) {
				if (Direct::Alias(*a, t.surfaces[i].range))
					return false;
			}
			for (size_t i = 0; i < t.materialsUsed; ++i) {
				const auto& m = t.materials[i];
				if (Direct::Alias(*a, m.ps.entries.range) || Direct::Alias(*a, m.sampler.range)
					|| Direct::Alias(*a, m.border.range))
					return false;
			}
		}
		return true;
	}
};
