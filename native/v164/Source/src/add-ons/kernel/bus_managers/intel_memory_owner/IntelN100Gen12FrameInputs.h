// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12FrameFetch.h"

// Direct buffers only. Call with an immutable command snapshot, a serialized
// VM and separate heap workspace. No draw can be published from this alone.
template<class VM>
class IntelN100Gen12FrameInputs {
public:
	using Fetch = IntelN100Gen12FrameFetch;
	using Run = Fetch::History::Run;
	using Range = typename VM::ClientRange;
	struct Input {
		Range range;
		uint8_t data[64];
	};
	struct Output {
		Fetch::Plan plan;
		Run::Record records[Run::MaxRecords];
		Fetch::Bounds bounds;
		Range attachments[4];
		Range scratch;
		Input index;
		Input vertices[9];
		Input constants[2 * Run::MaxRecords];
		Input fullscreen;
		size_t committed;
	};

	static bool Capture(const VM& vm, uint64_t lease, const uint32_t* words,
		size_t count, uint64_t scratch, Output& out)
	{
		out.committed = 0;
		if (!lease || !vm.RootLeaseAllowsAccess(lease)
			|| !Fetch::Describe(words, count, scratch, out.records, Run::MaxRecords, out.plan)
			|| !Resolve(vm, lease, scratch, 8, true, out.scratch))
			return false;
		const auto& history = out.plan.history;
		for (size_t i = 0; i < 4; ++i) {
			const auto& pair = history.passes[i / 2].attachments;
			const auto& plane = (i % 2) ? pair.stencil : pair.depth;
			auto& r = out.attachments[i];
			if (!Resolve(vm, lease, plane.base, plane.bytes, true, r)
				|| Alias(r, out.scratch))
				return false;
			for (size_t j = 0; j < i; ++j) {
				if (Alias(r, out.attachments[j]))
					return false;
			}
		}

		const auto& ib = out.plan.required;
		if (!Read(vm, lease, out, ib.gpuAddress, ib.byteSize, out.index)
			|| !Fetch::ResolveIndices(out.plan, ib.gpuAddress, out.index.data,
				ib.byteSize, out.bounds))
			return false;
		size_t slot = 0;
		for (const auto& stage : out.plan.stages) {
			for (size_t j = 0; j < stage.activeSlots; ++j) {
				const auto& b = stage.slots[j].binding;
				if (slot >= 9 || !Read(vm, lease, out, b.gpuAddress,
						b.byteSize, out.vertices[slot++]))
					return false;
			}
		}
		// The nonindexed draw is preceded by a two-unit PS constant packet,
		// CONSTANT_ALL, sampler, binding table and drawing rectangle.
		if (slot != 9 || history.nonIndexed < 21)
			return false;
		const uint32_t* p = words + history.nonIndexed - 21;
		if (p[0] != 0x78170409 || p[2] != 0x20000)
			return false;
		for (size_t j = 1; j < 9; ++j) {
			if (j != 2 && p[j])
				return false;
		}
		const uint64_t ps = p[9] | (uint64_t(p[10]) << 32);
		if ((ps & 31) || (ps >> 48) != ((ps >> 47 & 1) ? 65535u : 0u)
			|| !Read(vm, lease, out, ps & UINT64_C(0xffffffffffff), 64, out.fullscreen))
			return false;
		for (size_t i = 0; i < history.indexedCount; ++i) {
			if (!Read(vm, lease, out, out.records[i].vs, 32, out.constants[i*2])
				|| !Read(vm, lease, out, out.records[i].ps, 32, out.constants[i*2+1]))
				return false;
		}
		if (!vm.RootLeaseAllowsAccess(lease))
			return false;
		out.committed = history.indexedCount;
		return true;
	}

private:
	template<class> friend class IntelN100Gen12FrameTables;
	template<class> friend class IntelN100Gen12FrameSolidInputs;
	template<class> friend class IntelN100Gen12FrameUniforms;
	template<class> friend class IntelN100Gen12MeshFetch;
	template<class> friend class IntelN100Gen12MeshImage;
	template<class> friend class IntelN100Gen12FrameMaterials;
	template<class> friend class IntelN100Gen12FrameState;
	template<class> friend class IntelN100Gen12FramePrograms;
	static bool Alias(const Range& a, const Range& b)
	{
		return a.handle == b.handle && a.offset < b.offset + b.requestedBytes
			&& b.offset < a.offset + a.requestedBytes;
	}

	static bool Same(const Range& a, const Range& b)
	{
		return a.handle == b.handle && a.allocationBase == b.allocationBase
			&& a.allocationBytes == b.allocationBytes && a.offset == b.offset
			&& a.requestedAddress == b.requestedAddress
			&& a.requestedBytes == b.requestedBytes;
	}

	static bool Resolve(const VM& vm, uint64_t lease, uint64_t address,
		size_t bytes, bool writes, Range& r)
	{
		const uint64_t limit = UINT64_C(1) << 48;
		Range checked = {};
		return address && bytes && address < limit && bytes <= limit - address
			&& vm.ResolveClientRangeForSnapshot(lease, address, bytes, writes, r)
			&& r.handle && r.requestedAddress == address && r.requestedBytes == bytes
			&& r.allocationBase <= address && r.allocationBytes <= limit - r.allocationBase
			&& address - r.allocationBase == r.offset && r.offset < r.allocationBytes
			&& bytes <= r.allocationBytes - r.offset
			&& vm.ResolveClientBufferRangeForSnapshot(lease, r.handle, r.offset,
				bytes, writes, checked) && Same(r, checked);
	}

	static bool Read(const VM& vm, uint64_t lease, const Output& out,
		uint64_t address, size_t bytes, Input& dest)
	{
		Range copied = {};
		if (bytes > sizeof(dest.data)
			|| !Resolve(vm, lease, address, bytes, false, dest.range)
			|| Alias(dest.range, out.scratch))
			return false;
		for (const auto& attachment : out.attachments) {
			if (Alias(dest.range, attachment))
				return false;
		}
		return vm.CopyClientRangeForSnapshot(lease, address, bytes, dest.data, copied)
			&& Same(dest.range, copied) && vm.RootLeaseAllowsAccess(lease);
	}
};
