// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12FrameTables.h"
#include "IntelN100Gen12FrameView.h"

// Host planning only. Preserve overlap among vertex RAW views and the
// corresponding direct constants. This does not validate shader behavior.
// Use fresh, non-aliasing heap storage with a serialized VM throughout.
template<class VM>
class IntelN100Gen12FrameUniforms {
public:
	using Tables = IntelN100Gen12FrameTables<VM>;
	using Direct = typename Tables::Direct;
	using Range = typename Direct::Range;
	using View = IntelN100Gen12FrameView;
	enum { Stride = 256, Span = 1024 };
	struct Output {
		typename Tables::Output tables;
		Range range;
		uint8_t bytes[(Tables::Max - 1) * Stride + Span];
		size_t committed;
	};

	static bool Capture(const VM& vm, uint64_t lease, const uint32_t* words,
		size_t count, uint64_t scratch, Output& out)
	{
		out.committed = 0;
		auto& t = out.tables;
		if (!Tables::Capture(vm, lease, words, count, scratch, t)
			|| !t.committed || t.committed > Tables::Max)
			return false;
		const size_t size = (t.committed - 1) * Stride + Span;
		const uint64_t base = t.direct.constants[0].range.requestedAddress;
		if (!Direct::Resolve(vm, lease, base, size, false, out.range)
			|| Direct::Alias(out.range, t.direct.scratch))
			return false;
		for (const auto& plane : t.direct.attachments) {
			if (Direct::Alias(out.range, plane))
				return false;
		}
		for (size_t i = 0; i < t.committed; ++i) {
			const size_t slot = t.vs[i].surface[1];
			const auto& c = t.direct.constants[2 * i].range;
			View::Range r = {};
			if (slot >= t.surfacesUsed
				|| !View::Decode(t.surfaces[slot].data, 64, View::Uniform, r)
				|| r.address != base + i * Stride || r.bytes != Span
				|| c.handle != out.range.handle || c.requestedAddress != r.address
				|| c.requestedBytes != 32 || c.offset != out.range.offset + i * Stride)
				return false;
		}
		Range copied = {};
		if (!vm.CopyClientRangeForSnapshot(lease, base, size, out.bytes, copied)
			|| !Direct::Same(out.range, copied))
			return false;
		for (size_t i = 0; i < t.committed; ++i) {
			if (memcmp(out.bytes + i * Stride, t.direct.constants[2 * i].data, 32))
				return false;
		}
		if (!vm.RootLeaseAllowsAccess(lease))
			return false;
		out.committed = t.committed;
		return true;
	}
};
