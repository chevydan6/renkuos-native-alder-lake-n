// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12FrameInputs.h"
#include "IntelN100Gen12StateBaseAddressDecoder.h"
#include "IntelN100Gen12SamplerState.h"

// Offline discovery of the indirect records referenced by K's indexed run.
// A captured surface descriptor still requires typed resolution against its
// shader and backing before any draw or image write can be authorized.
template<class VM>
class IntelN100Gen12FrameTables {
public:
	using Direct = IntelN100Gen12FrameInputs<VM>;
	using Input = typename Direct::Input;
	using SBA = IntelN100Gen12StateBaseAddressDecoder;
	using Sampler = IntelN100Gen12SamplerState;
	enum { Max = Direct::Run::MaxRecords };
	struct Table {
		Input entries;
		uint16_t surface[3];
	};
	struct Material {
		Table ps;
		Input sampler;
		Input border;
	};
	struct Output {
		typename Direct::Output direct;
		Table vs[Max];
		Material materials[Max];
		uint16_t materialIndex[Max];
		Input surfaces[Max * 5];
		uint64_t tableBase, dynamicBase;
		size_t surfacesUsed, materialsUsed, committed;
	};

	// Requires fresh, nonaliasing heap workspace. Only committed entries
	// may be consulted. The surface cache is local to this lease and call.
	static bool Capture(const VM& vm, uint64_t lease, const uint32_t* words,
		size_t count, uint64_t scratch, Output& out)
	{
		out.committed = out.surfacesUsed = out.materialsUsed = 0;
		if (!Direct::Capture(vm, lease, words, count, scratch, out.direct))
			return false;
		typename SBA::State state = {};
		size_t consumed = 0;
		if (SBA::Decode(words + 13, count - 13, state, consumed) != SBA::Success
			|| !state.surfaceState.modifyEnable || !state.dynamicState.modifyEnable
			|| !state.dynamicStateSizeModifyEnable || !state.dynamicStateSizeUnits
			|| !state.surfaceState.address || !state.dynamicState.address)
			return false;
		const uint64_t tableBase = state.surfaceState.address;
		const uint64_t dynamicBase = state.dynamicState.address;
		typename Direct::Range dynamicHeap = {}, tableHeap = {};
		if (!Direct::Resolve(vm, lease, dynamicBase, 1, false, dynamicHeap)
			|| !Direct::Resolve(vm, lease, tableBase, 1, false, tableHeap))
			return false;
		const uint64_t mappedBytes = dynamicHeap.allocationBytes - dynamicHeap.offset;
		const uint64_t declaredBytes = uint64_t(state.dynamicStateSizeUnits) << 12;
		const uint64_t dynamicBytes = mappedBytes < declaredBytes ? mappedBytes : declaredBytes;
		const auto& h = out.direct.plan.history;
		unsigned vertex = 0, pixel = 0;
		for (size_t i = h.passes[1].rebind + h.passes[1].attachments.dwords;
			i < h.indexedBegin;) {
			const uint32_t header = words[i];
			const size_t n = header == 0x680b0000 || header == 0x69041310
				? 1 : 2 + (header & 255);
			if (n > h.indexedBegin - i)
				return false;
			if (header == 0x78100007)
				vertex = (words[i+3] >> 18) & 255;
			if (header == 0x7820000a)
				pixel = (words[i+3] >> 18) & 255;
			i += n;
		}
		if (vertex != 2 || pixel != 3)
			return false;
		for (size_t i = 0; i < h.indexedCount; ++i) {
			const auto& r = out.direct.records[i];
			if (!ReadTable(vm, lease, out, tableBase, r.vsTable, vertex, out.vs[i])
				|| out.vs[i].entries.range.handle != tableHeap.handle)
				return false;
			if (!i || r.psTable != out.direct.records[i-1].psTable
					|| r.sampler != out.direct.records[i-1].sampler) {
				auto& m = out.materials[out.materialsUsed];
				typename Sampler::SamplerState decoded = {};
				if (r.sampler > dynamicBytes
					|| Sampler::kSamplerStateBytes > dynamicBytes - r.sampler
					|| !ReadTable(vm, lease, out, tableBase, r.psTable, pixel, m.ps)
					|| m.ps.entries.range.handle != tableHeap.handle
					|| !Direct::Read(vm, lease, out.direct, dynamicBase + r.sampler,
						Sampler::kSamplerStateBytes, m.sampler)
					|| m.sampler.range.handle != dynamicHeap.handle
					|| !Sampler::Decode(m.sampler.data, Sampler::kSamplerStateBytes,
						dynamicBytes, decoded)
					|| !Direct::Read(vm, lease, out.direct, dynamicBase + decoded.borderColorOffset,
						Sampler::kBorderColorStateBytes, m.border)
					|| m.border.range.handle != dynamicHeap.handle)
					return false;
				++out.materialsUsed;
			}
			out.materialIndex[i] = uint16_t(out.materialsUsed - 1);
		}
		if (!vm.RootLeaseAllowsAccess(lease))
			return false;
		out.tableBase = tableBase;
		out.dynamicBase = dynamicBase;
		out.committed = h.indexedCount;
		return true;
	}

private:
	template<class> friend class IntelN100Gen12FrameSolidInputs;
	static bool ReadTable(const VM& vm, uint64_t lease, Output& out, uint64_t base,
		uint32_t offset, unsigned count, Table& result)
	{
		if (!Direct::Read(vm, lease, out.direct, base + offset, count * 4, result.entries))
			return false;
		for (unsigned i = 0; i < count; ++i) {
			const uint8_t* p = result.entries.data + i * 4;
			const uint32_t entry = uint32_t(p[0]) | uint32_t(p[1]) << 8
				| uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
			if (entry & 63)
				return false;
			const uint64_t address = base + entry;
			size_t slot = 0;
			while (slot < out.surfacesUsed
				&& out.surfaces[slot].range.requestedAddress != address)
				++slot;
			if (slot == out.surfacesUsed) {
				if (slot == Max * 5 || !Direct::Read(vm, lease, out.direct,
						address, 64, out.surfaces[slot]))
					return false;
				++out.surfacesUsed;
			}
			result.surface[i] = uint16_t(slot);
		}
		return true;
	}
};
