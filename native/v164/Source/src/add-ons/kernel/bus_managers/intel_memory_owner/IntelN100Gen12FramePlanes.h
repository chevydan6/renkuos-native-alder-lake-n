// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12FrameInputs.h"
#include <string.h>

// Host-only, partial relocation. Caller supplies a separate immutable source,
// heap workspace and two reserved, disjoint owner slots in a low VA arena.
// No mapping, visibility, copyback or execution is implied. Other addresses
// in the returned command stream still belong to the source address space.
template<class VM>
class IntelN100Gen12FramePlanes {
public:
	using Inputs = IntelN100Gen12FrameInputs<VM>;
	using History = typename Inputs::Fetch::History;
	using State = typename History::Rebind::State;
	struct Slot {
		uint64_t base, bytes;
	};
	struct Workspace {
		typename Inputs::Output inputs;
		typename History::Run::Record work[History::Run::MaxRecords];
		uint32_t words[History::Run::MaxCommands];
		size_t committed;
	};

	static bool Relocate(const VM& vm, uint64_t lease, const uint32_t* source,
		size_t count, uint64_t scratch, const Slot (&slots)[2], Workspace& out)
	{
		out.committed = 0;
		if (!source || !count || count > History::Run::MaxCommands)
			return false;
		memcpy(out.words, source, count * sizeof(uint32_t));
		if (!Inputs::Capture(vm, lease, out.words, count, scratch, out.inputs))
			return false;
		if (!Patch(out.inputs, out.words, count, scratch, slots, out.work)
			|| !vm.RootLeaseAllowsAccess(lease))
			return false;
		out.committed = count;
		return true;
	}

private:
	template<class> friend class IntelN100Gen12FrameImages;

	// Only for callers holding this same command copy and its fresh capture.
	static bool Patch(const typename Inputs::Output& inputs, uint32_t* words,
		size_t count, uint64_t scratch, const Slot (&slots)[2],
		typename History::Run::Record* work)
	{
		const auto& original = inputs.plan.history;
		for (unsigned i = 0; i < 2; ++i) {
			const auto& pass = original.passes[i];
			const auto& a = pass.attachments;
			const Slot& s = slots[i];
			const uint64_t limit = State::kGpuLimit / 2;
			if (!s.base || s.base >= limit || s.base % State::kBaseAlignment
				|| s.bytes > limit - s.base || a.depth.bytes > s.bytes
				|| a.stencil.bytes > s.bytes - a.depth.bytes
				|| (scratch < s.base + s.bytes && s.base < scratch + 8))
				return false;
		}
		if (slots[0].base < slots[1].base + slots[1].bytes
			&& slots[1].base < slots[0].base + slots[0].bytes)
			return false;
		for (unsigned i = 0; i < 2; ++i) {
			const auto& p = original.passes[i];
			const uint64_t depth = slots[i].base;
			// Clear and later draw reference the same private D32 plane.
			// Only the rebind uses S8. Keep the clear's null stencil.
			const typename State::Pair pair = {p.attachments.depth, p.attachments.stencil};
			if (p.rebind > count || !State::RelocatePair(words + p.rebind, count - p.rebind,
					pair, depth, pair.depth.bytes, depth + pair.depth.bytes, pair.stencil.bytes,
					&original.extent))
				return false;
			Store(words + p.depthSetup + 2, depth);
		}
		typename History::Result check;
		if (!History::Parse(words, count, scratch, work,
				History::Run::MaxRecords, check, true) || check.indexedCount != inputs.committed)
			return false;
		for (unsigned i = 0; i < 2; ++i) {
			const auto& a = check.passes[i].attachments;
			if (a.depth.base != slots[i].base
				|| a.stencil.base != slots[i].base + original.passes[i].attachments.depth.bytes)
				return false;
		}
		return true;
	}

	static void Store(uint32_t* p, uint64_t address)
	{
		p[0] = uint32_t(address);
		p[1] = uint32_t(address >> 32);
	}
};
