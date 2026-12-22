// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12MeshFetch.h"
#include "IntelN100Gen12MeshDynamic.h"
#include "IntelN100Gen12MeshInputPackets.h"
#include "IntelN100Gen12MeshSurfaceHeap.h"

// Assemble only from the same immutable primary and live lease used for
// mesh preflight. No caller may bind or publish a partially built image.
template<class VM>
class IntelN100Gen12MeshImage {
	using Fetch = IntelN100Gen12MeshFetch<VM>;
	using Work = typename Fetch::Workspace;
	using Inputs = IntelN100Gen12FrameInputs<VM>;
	using Range = typename VM::ClientRange;
	using Packets = IntelN100Gen12MeshInputPackets;
	using Tables = IntelN100Gen12MeshSurfaceHeap;
	using History = IntelN100Gen12FrameHistory;
	using SBA = IntelN100Gen12StateBaseAddressDecoder;
	using Fixed = IntelN100Gen12MeshDynamic;
	using Depth = IntelN100Gen12DepthAttachmentState;
public:
	enum Part { Command, Null, Code, Scratch, Surface, Dynamic, Data,
		WorldDepth, WorldStencil, UiDepth, UiStencil, World, Warp, Final, Textures, Count };
	struct Plan {
		uint64_t base;
		size_t bytes;
		typename VM::OwnerImageSegment parts[Count];
		uint64_t Address(size_t i) const { return base + parts[i].imageOffset; }
	};
	Plan plan;
	IntelN100Gen12MeshRelocation map;
	Tables tables;
	Fixed fixed;
	IntelN100Gen12MeshPrograms verified;
	Range colors[3];

	bool Layout(const VM& vm, uint64_t lease, size_t count, const Work& work,
		const uint32_t* primary, size_t limit)
	{
		plan = {};
		if (count < 35 || count > IntelN100Gen12MeshBindings::MaxDwords || !work.textures.planned
			|| !work.programs.committed || work.programs.committed != work.bindings.committed
			|| !work.materials.committed || !limit || limit > UINT32_MAX)
			return false;
		const auto extent = work.materials.extent;
		if (!extent.FitsFrame())
			return false;
		const size_t rgba = extent.RgbaOrDepth().Bytes();
		const size_t s8 = extent.Stencil().Bytes();
		const size_t sizes[Count] = {
			count * 4, 64, sizeof(work.programs.heap), 8,
			Tables::Required(work.bindings, work.materials),
			Fixed::Required(primary, count, work.bindings, work.materials), Packets::Required(work),
			rgba, s8, rgba, s8, rgba, rgba, rgba, work.textures.bytes
		};
		size_t total = 0;
		for (size_t i = 0; i < Count; ++i) {
			if (!sizes[i] || sizes[i] > limit - total)
				return false;
			auto& part = plan.parts[i];
			part.command = i == Command;
			part.gpuWrites = i == Scratch || i == WorldDepth || i == UiDepth
				|| i == World || i == Warp || i == Final;
			part.imageOffset = total;
			part.logicalBytes = sizes[i];
			part.mappingBytes = (sizes[i] + 4095) & ~size_t(4095);
			total += part.mappingBytes;
			if (total > limit)
				return false;
		}
		if (!vm.FindOwnerRangeForLease(lease, total, 65536, plan.parts[WorldDepth].imageOffset,
				plan.base) || plan.Address(Textures) % 65536)
			return false;
		plan.bytes = total;
		return true;
	}

	bool Assemble(const VM& vm, uint64_t lease, const uint32_t* primary, size_t count,
		Work& work, uint8_t* dst, size_t capacity)
	{
		if (!plan.bytes || !primary || !dst || capacity != plan.bytes
			|| !vm.RootLeaseAllowsAccess(lease) || count != plan.parts[Command].logicalBytes / 4)
			return false;
		memset(dst, 0, capacity);
		auto at = [&](size_t i) { return dst + plan.parts[i].imageOffset; };
		auto* words = reinterpret_cast<uint32_t*>(dst);
		memcpy(words, primary, count * 4);
		if (!Fetch::FreezeTextures(vm, lease, work, at(Textures), plan.parts[Textures].logicalBytes)
			|| !Packets::Pack(work, words, count, plan.Address(Data), at(Data),
				plan.parts[Data].logicalBytes, map)
			|| !work.programs.Relocate(plan.Address(Code), at(Code), plan.parts[Code].logicalBytes,
				words + 13, count - 13))
			return false;
		auto resolve = [&](uint64_t address, size_t bytes) -> uint64_t {
			Range r;
			return Inputs::Resolve(vm, lease, address, bytes, false, r) ? r.handle : 0;
		};
		const Tables::Layout layout = {plan.Address(Surface), plan.Address(Textures),
			work.textures.bytes, {plan.Address(World), plan.Address(Warp), plan.Address(Final)}};
		if (!tables.Pack(work.bindings, work.materials, work.textures, map, layout, resolve,
				at(Surface), plan.parts[Surface].logicalBytes))
			return false;
		const auto& t = work.bindings.tables[work.bindings.draws[0].pixel];
		if (t.count != 1 || t.slots[0] >= work.bindings.surfaceCount
			|| work.materials.entries[t.slots[0]].role != IntelN100Gen12FrameView::Null)
			return false;
		memcpy(at(Null), work.bindings.surfaces[t.slots[0]].bytes, 64);
		auto initialize = [&](size_t i, const Range& r) {
			Range copy;
			return r.requestedBytes == plan.parts[i].logicalBytes
				&& vm.CopyClientRangeForSnapshot(lease, r.requestedAddress, r.requestedBytes, at(i), copy)
				&& Inputs::Same(r, copy);
		};
		for (size_t i = 0; i < 3; ++i) {
			const auto& target = work.materials.targets[i];
			if (!Inputs::Resolve(vm, lease, target.range.address, target.range.bytes, true, colors[i])
				|| colors[i].handle != target.handle || !initialize(World + i, colors[i]))
				return false;
		}
		History::Pass first;
		const uint64_t scratch = work.excluded[0].requestedAddress;
		if (!History::BeginDepthMesh(primary, count, scratch, first))
			return false;
		for (size_t i = 0; i < 2; ++i) {
			const auto& pass = i ? work.composite.ui : first;
			const size_t depth = WorldDepth + 2*i;
			const size_t source = i ? 4 : 1;
			const Depth::Pair pair = {pass.attachments.depth, pass.attachments.stencil};
			if (pass.rebind >= count || pass.depthSetup > count - 4
				|| !initialize(depth, work.excluded[source])
				|| !initialize(depth + 1, work.excluded[source + 1])
				|| !Depth::RelocatePair(words + pass.rebind, count - pass.rebind, pair,
					plan.Address(depth), pair.depth.bytes, plan.Address(depth + 1), pair.stencil.bytes,
					&work.materials.extent))
				return false;
			const uint64_t base = plan.Address(depth);
			memcpy(words + pass.depthSetup + 2, &base, 8);
		}
		if (!PackDynamic(vm, lease, primary, count, work, words, at(Dynamic))
			|| !Bases(words + 13))
			return false;
		size_t writes = 0, clears = 0;
		const uint64_t relocated = plan.Address(Scratch);
		for (size_t i = 35; i < count;) {
			const uint32_t h = words[i];
			const size_t n = !h || h == 0x680b0000 || h == 0x05000000 ? 1 : 2 + (h & 255);
			if (n > count - i)
				return false;
			if (h == 0x78080007) {
				if (clears >= 4 || !IntelN100Gen12MeshSources::ClearLayout(words, count, i, clears % 2))
					return false;
				++clears;
			}
			if ((h == 0x7a000004 || h == 0x7a000204) && (words[i + 2] || words[i + 3])) {
				using Validator = IntelN100Gen12BatchValidator;
				if (!Validator::IsPipeControlScratchWrite(words + i, n, scratch))
					return false;
				memcpy(words + i + 2, &relocated, 8);
				if (!Validator::IsPipeControlScratchWrite(words + i, n, relocated))
					return false;
				++writes;
			}
			i += n;
		}
		const uint64_t code = plan.Address(Code);
		auto read = [&](uint64_t address, size_t n, uint8_t* bytes) {
			if (address < code || n > sizeof(verified.heap) || address - code > sizeof(verified.heap) - n)
				return false;
			memcpy(bytes, at(Code) + (address - code), n);
			return true;
		};
		IntelN100Gen12MeshRaster::Report raster;
		return writes == 13 && clears == 4
			&& IntelN100Gen12MeshRaster::Inspect(words, count, relocated, work.raster.end, raster)
			&& raster.direct == work.raster.direct && raster.indexed == work.raster.indexed
			&& raster.blended == work.raster.blended
			&& Packets::Verify(work, primary, words, count, plan.Address(Data), at(Data),
				plan.parts[Data].logicalBytes, map)
			&& verified.Inspect(words, count, work.bindings, work.composite, code, read)
			&& verified.used == work.programs.used
			&& !memcmp(verified.heap, at(Code), sizeof(verified.heap))
			&& vm.RootLeaseAllowsAccess(lease);
	}

private:
	bool PackDynamic(const VM& vm, uint64_t lease, const uint32_t* primary, size_t count,
		const Work& work, uint32_t* words, uint8_t* dst)
	{
		SBA::State state;
		size_t consumed;
		Range heap;
		if (SBA::Decode(primary + 13, 22, state, consumed) != SBA::Success
			|| !Inputs::Resolve(vm, lease, state.dynamicState.address, 1, false, heap))
			return false;
		auto copy = [&](uint64_t a, size_t n, uint8_t* data) {
			Range r, read;
			if (!Inputs::Resolve(vm, lease, a, n, false, r) || r.handle != heap.handle)
				return false;
			for (size_t j = 0; j < work.excludedCount; ++j) {
				if (Inputs::Alias(r, work.excluded[j]))
					return false;
			}
			for (size_t j = 0; j < work.sources.used; ++j) {
				const auto& s = work.sources.spans[j];
				if (a < s.address + s.bytes && s.address < a + n)
					return false;
			}
			for (size_t j = 0; j < work.used; ++j) {
				const auto& s = work.prefixes[j];
				if (a < s.address + s.bytes && s.address < a + n)
					return false;
			}
			return vm.CopyClientRangeForSnapshot(lease, a, n, data, read) && Inputs::Same(r, read);
		};
		return fixed.Pack(primary, count, work.bindings, work.materials, copy,
			words, dst, plan.parts[Dynamic].logicalBytes);
	}

	bool Bases(uint32_t* packet) const
	{
		const uint64_t tableBase = plan.Address(Surface);
		const uint64_t dynamicBase = plan.Address(Dynamic);
		const uint64_t nullBase = plan.Address(Null);
		const size_t dynamicBytes = plan.parts[Dynamic].mappingBytes + plan.parts[Data].mappingBytes;
		packet[4] = uint32_t(tableBase) | (packet[4] & 4095);
		packet[5] = uint32_t(tableBase >> 32);
		packet[6] = uint32_t(dynamicBase) | (packet[6] & 4095);
		packet[7] = uint32_t(dynamicBase >> 32);
		const size_t inactive[] = {1, 8, 19};
		for (size_t index : inactive) {
			packet[index] = (packet[index] & 0x7f0) | 1;
			packet[index + 1] = 0;
		}
		packet[12] = packet[14] = 1;
		packet[13] = uint32_t(dynamicBytes) | 1;
		packet[16] = uint32_t(nullBase) | (packet[16] & 0x7f0) | 1;
		packet[17] = uint32_t(nullBase >> 32);
		packet[18] = packet[21] = 0;
		SBA::State state;
		size_t used;
		return SBA::Decode(packet, 22, state, used) == SBA::Success && used == 22
			&& state.generalState.modifyEnable && !state.generalState.address
			&& state.generalStateSizeModifyEnable && !state.generalStateSizeUnits
			&& state.indirectObject.modifyEnable && !state.indirectObject.address
			&& state.indirectObjectSizeModifyEnable && !state.indirectObjectSizeUnits
			&& state.bindlessSurface.modifyEnable && state.bindlessSurface.address == nullBase
			&& !state.bindlessSurfaceSizeRaw && state.bindlessSampler.modifyEnable
			&& !state.bindlessSampler.address && !state.bindlessSamplerSizeRaw
			&& state.surfaceState.modifyEnable && state.surfaceState.address == tableBase
			&& state.dynamicState.modifyEnable && state.dynamicState.address == dynamicBase
			&& state.dynamicStateSizeModifyEnable && state.dynamicStateSizeUnits == dynamicBytes / 4096
			&& state.instruction.modifyEnable && state.instruction.address == plan.Address(Code)
			&& state.instructionSizeModifyEnable && state.instructionSizeUnits == 16;
	}
};
