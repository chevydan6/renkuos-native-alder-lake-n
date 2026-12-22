// SPDX-License-Identifier: MIT
#pragma once

#include "IntelN100Gen12FrameTables.h"
#include "IntelN100Gen12FrameView.h"

// Extend a committed indexed prefix, on the same serialized lease and
// immutable commands. Surface indices refer to the shared table cache.
// This establishes input extents, not the behavior of the linked shaders.
template<class VM>
class IntelN100Gen12FrameSolidInputs {
public:
	using Tables = IntelN100Gen12FrameTables<VM>;
	using Direct = typename Tables::Direct;
	using Range = typename Direct::Range;
	using Input = typename Direct::Input;
	using View = IntelN100Gen12FrameView;
	using Solid = IntelN100Gen12FrameSolid;
	struct Fixed {
		Range range;
		uint8_t data[68];
	};
	struct Output {
		typename Tables::Table vs, ps;
		Input vertex, constant, indirect;
		Range uniform, target;
		uint8_t bytes[1024];
		Fixed blend;
		bool committed;
	};

	static bool Capture(const VM& vm, uint64_t lease, const uint32_t* words,
		size_t count, typename Tables::Output& t, Output& out)
	{
		out.committed = false;
		const size_t used = t.surfacesUsed;
		if (!lease || !vm.RootLeaseAllowsAccess(lease) || !words || count < 35
			|| count > Direct::Run::MaxCommands || !t.committed || t.committed > Tables::Max
			|| !used || used > Tables::Max * 5 || !t.materialsUsed
			|| t.materialsUsed > t.committed || t.direct.committed != t.committed
			|| !Read(vm, lease, words, count, t, out) || !vm.RootLeaseAllowsAccess(lease)) {
			t.surfacesUsed = used;
			return false;
		}
		out.committed = true;
		return true;
	}

	// Check an external writable range against all newly captured reads.
	// The caller must also check the shared surface cache and ensure the
	// prefix uniform snapshot agrees in the overlapping 768 bytes.
	static bool Disjoint(const Output& o, const Range& r)
	{
		return !Direct::Alias(r, o.vs.entries.range) && !Direct::Alias(r, o.ps.entries.range)
			&& !Direct::Alias(r, o.vertex.range) && !Direct::Alias(r, o.uniform)
			&& !Direct::Alias(r, o.indirect.range) && !Direct::Alias(r, o.blend.range);
	}

	static bool ValidateBlend(const uint8_t* data, size_t bytes)
	{
		// PS_BLEND 0x6398e600 uses shared SRC_ALPHA / INV_SRC_ALPHA.
		// ADD, all channels writable, UNORM clamps, disabled logic op COPY.
		const uint32_t expected[17] = {0, 0x8e607300, 0x6000000b};
		return data && bytes == sizeof(expected) && !memcmp(data, expected, bytes);
	}

private:
	static bool Copy(const VM& vm, uint64_t lease, const typename Direct::Output& d,
		uint64_t address, size_t bytes, Range& r, uint8_t* dest)
	{
		Range copied = {};
		if (!Direct::Resolve(vm, lease, address, bytes, false, r)
			|| Direct::Alias(r, d.scratch))
			return false;
		for (const auto& plane : d.attachments) {
			if (Direct::Alias(r, plane))
				return false;
		}
		return vm.CopyClientRangeForSnapshot(lease, address, bytes, dest, copied)
			&& Direct::Same(r, copied);
	}

	static bool Read(const VM& vm, uint64_t lease, const uint32_t* words,
		size_t count, typename Tables::Output& t, Output& o)
	{
		const auto& d = t.direct;
		const auto& h = d.plan.history;
		const auto& s = h.solid;
		typename Tables::SBA::State state = {};
		size_t consumed = 0;
		size_t terminal;
		if (!s.present || !IntelN100Gen12IndexedRun::TerminalStart(words, count, terminal)
			|| s.end != terminal || s.begin != h.indexedEnd
			|| s.end - s.begin != Solid::Words || h.indexedCount != t.committed
			|| d.bounds.maximum > 3 || d.index.range.requestedBytes != 24
			|| Tables::SBA::Decode(words + 13, count - 13, state, consumed) != Tables::SBA::Success
			|| !state.surfaceState.modifyEnable || !state.dynamicState.modifyEnable
			|| !state.dynamicStateSizeModifyEnable || !t.dynamicBase || !t.tableBase
			|| state.surfaceState.address != t.tableBase
			|| state.dynamicState.address != t.dynamicBase)
			return false;
		const uint64_t extent = uint64_t(state.dynamicStateSizeUnits) << 12;
		if (s.blend > extent || sizeof(o.blend.data) > extent - s.blend
			|| !Copy(vm, lease, d, t.dynamicBase + s.blend, sizeof(o.blend.data),
				o.blend.range, o.blend.data)
			|| o.blend.range.handle != t.materials[0].sampler.range.handle
			|| !ValidateBlend(o.blend.data, sizeof(o.blend.data))
			|| !Direct::Read(vm, lease, d, s.vertex, 32, o.vertex)
			|| !Direct::Read(vm, lease, d, s.constant, 32, o.constant)
			|| !Tables::ReadTable(vm, lease, t, t.tableBase, s.vsTable, 2, o.vs)
			|| !Tables::ReadTable(vm, lease, t, t.tableBase, s.psTable, 1, o.ps)
			|| o.vs.entries.range.handle != t.vs[0].entries.range.handle
			|| o.ps.entries.range.handle != t.vs[0].entries.range.handle)
			return false;

		View::Range indirect = {}, uniform = {}, color = {};
		const auto& first = d.constants[0].range;
		if (o.vs.surface[0] != t.vs[0].surface[0]
			|| o.ps.surface[0] != t.materials[0].ps.surface[0]
			|| !View::Decode(t.surfaces[o.vs.surface[0]].data, 64, View::Indirect, indirect)
			|| !View::Decode(t.surfaces[o.vs.surface[1]].data, 64, View::Uniform, uniform)
			|| !View::Decode(t.surfaces[o.ps.surface[0]].data, 64, View::Color, color, false, h.extent)
			|| !Direct::Read(vm, lease, d, indirect.address, 64, o.indirect)
			|| uniform.address != s.constant || uniform.bytes != sizeof(o.bytes)
			|| s.constant != first.requestedAddress + t.committed * 256
			|| !Copy(vm, lease, d, uniform.address, sizeof(o.bytes), o.uniform, o.bytes)
			|| o.uniform.handle != first.handle || o.uniform.offset != first.offset + t.committed * 256
			|| o.constant.range.handle != o.uniform.handle || o.constant.range.offset != o.uniform.offset
			|| memcmp(o.constant.data, o.bytes, 32)
			|| !Direct::Resolve(vm, lease, color.address, color.bytes, true, o.target)
			|| !Disjoint(o, o.target) || Direct::Alias(o.target, d.scratch)
			|| Direct::Alias(o.target, d.index.range))
			return false;
		for (const auto& plane : d.attachments) {
			if (Direct::Alias(o.target, plane))
				return false;
		}
		for (size_t i = 0; i < t.surfacesUsed; ++i) {
			if (Direct::Alias(o.target, t.surfaces[i].range))
				return false;
		}
		return true;
	}
};
