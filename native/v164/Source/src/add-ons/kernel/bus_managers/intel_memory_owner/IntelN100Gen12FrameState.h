// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12FrameSurfaceHeap.h"
#include "IntelN100Gen12FramePrograms.h"
#include "IntelN100Gen12FrameInterpolation.h"
#include "IntelN100Gen12FullscreenEffects.h"

// Diagnostic host assembly only. No executable mappings or shader approval.
// Keep the entire reservation disjoint from images, data and incoming scratch.
// Reserve one null bindless surface. No bindless shader access is established.
// VM lookups require the caller to hold the serialized lease throughout.
template<class VM>
class IntelN100Gen12FrameState {
public:
	using Surface = IntelN100Gen12FrameSurfaceHeap<VM>;
	using Programs = IntelN100Gen12FramePrograms<VM>;
	using Slot = typename Surface::Slot;
	using Pass = typename Surface::Pass;
	using SBA = typename Surface::SBA;
	using Dynamic = IntelN100Gen12DrawDynamicState;
	using Sampler = IntelN100Gen12SamplerState;
	enum { Page = 4096, Code = Page, Scratch = Code + Programs::HeapBytes,
		Tables = Scratch + Page, SolidBlend = 2432, Samplers = 2560, Border = 2816, FullscreenPush = Border + 64 };
	using Extent = IntelN100Gen12FrameExtent;
	struct Backing {
		IntelN100Gen12FrameStorage depthStencil[2], color[2];
		uint8_t scratch[Page];
	};
	struct Workspace {
		typename Surface::Workspace surface;
		typename Pass::Record early[Pass::RecordCount];
		// Two state bases, seven descriptors and up to five resources.
		typename Pass::Mapping maps[2 + 2 * Pass::ViewCount];
		size_t mapCount;
		typename Programs::Output programs;
		uint8_t dynamic[Page], nullPage[Page];
		Backing backing;
		uint64_t lease, commandAddress;
		size_t committed;
	};

	static bool Assemble(const VM& vm, uint64_t lease, const uint32_t* source,
		size_t count, uint64_t scratch,
		const typename Surface::Data::Images::Layout& layout, Slot data, Slot arena,
		Workspace& out)
	{
		out.committed = 0;
		out.lease = out.commandAddress = 0;
		out.mapCount = 0;
		const Slot slots[] = {layout.depthStencil[0], layout.depthStencil[1], layout.color[0],
			layout.color[1], layout.sampled[0], layout.sampled[1], layout.sampled[2], data, arena};
		for (const auto& slot : slots) {
			if (!vm.OwnerRangeAvailableForLease(lease, slot.base, slot.bytes))
				return false;
		}
		// Derive the first tables and referenced states from the same
		// serialized lease as the rest of the frame. Rebuild independently
		// rechecks the data and its aliases against the active attachments.
		using Direct = IntelN100Gen12FrameInputs<VM>;
		// These roles describe observed use, not ANV allocation metadata.
		// All references into the same allocation must agree on its role.
		auto* maps = out.maps;
		size_t mapCount = 0;
		auto find = [&](uint64_t address, uint64_t bytes, typename Pass::Pool role)
			-> const typename Pass::Mapping* {
			typename Direct::Range r = {};
			if (bytes > SIZE_MAX || !Direct::Resolve(vm, lease, address, size_t(bytes), false, r)
				|| r.handle > UINT32_MAX || !r.allocationBase)
				return NULL;
			for (size_t i = 0; i < mapCount; ++i) {
				const auto& m = maps[i];
				if (r.handle == m.handle)
					return m.address == r.allocationBase && m.bytes == r.allocationBytes
						&& m.pool == role ? &m : NULL;
				if (r.allocationBase < m.address + m.bytes && m.address < r.allocationBase + r.allocationBytes)
					return NULL;
			}
			if (mapCount == sizeof(out.maps) / sizeof(out.maps[0]))
				return NULL;
			maps[mapCount] = {r.allocationBase, r.allocationBytes, uint32_t(r.handle), role};
			return &maps[mapCount++];
		};
		auto read = [&](typename Pass::Record& r, const typename Pass::Mapping& map) {
			typename Direct::Range range = {}, copied = {};
			return Direct::Resolve(vm, lease, r.address, r.bytes, false, range)
				&& range.handle == map.handle && range.allocationBase == map.address
				&& range.allocationBytes == map.bytes
				&& vm.CopyClientRangeForSnapshot(lease, r.address, r.bytes, r.data, copied)
				&& Direct::Same(range, copied);
		};
		auto& capture = out.surface.data.images.capture;
		if (arena.bytes < Tables + Page || !vm.RootLeaseAllowsAccess(lease)
			|| !Pass::Capture(source, count, scratch, capture.work, Pass::History::Run::MaxRecords,
				out.early, capture.early, read, find)
			|| !Surface::Rebuild(vm, lease, source, count, scratch, out.early, maps, mapCount,
				layout, data, arena, out.surface) || out.surface.committed > arena.bytes - Tables - Page)
			return false;

		// Owner image binding requires a read-only command at offset zero.
		// Advance the state bases past the entire page-rounded command.
		const size_t commandBytes = (count * sizeof(uint32_t) + Page - 1) & ~size_t(Page - 1);
		if (commandBytes > arena.bytes - Tables - Page - out.surface.committed)
			return false;
		// The nested checks bound every slot and every supplied mapping.
		for (const auto& slot : slots) {
			for (size_t i = 0; i < mapCount; ++i) {
				if (slot.base < maps[i].address + maps[i].bytes
					&& maps[i].address < slot.base + slot.bytes)
					return false;
			}
		}
		return FinishState(vm, lease, count, scratch, layout, data, arena, commandBytes, mapCount, out);
	}

private:
	// Keep relocation temporaries out of the nested capture call chain.
	static bool FinishState(const VM& vm, uint64_t lease, size_t count, uint64_t scratch,
		const typename Surface::Data::Images::Layout& layout, Slot data, Slot arena,
		size_t commandBytes, size_t mapCount, Workspace& out)
	{
		const uint64_t commandAddress = arena.base;
		arena.base += commandBytes;
		arena.bytes -= commandBytes;
		auto& images = out.surface.data.images;
		auto* words = images.words;
		const auto& c = images.capture;
		memset(out.dynamic, 0, Page);
		size_t next = 0;
		for (const auto& f : c.fixed) {
			const auto desc = Dynamic::Describe(Dynamic::Identify(words[f.word]));
			if (!desc.bytes || desc.bytes > 128 || desc.bytes != f.range.requestedBytes
				|| next + 128 > Samplers)
				return false;
			memcpy(out.dynamic + next, f.data, desc.bytes);
			words[f.word + 1] = uint32_t(next) | desc.flags;
			next += 128;
		}

		const auto& solid = c.uniforms.tables.direct.plan.history.solid;
		if (solid.present) {
			static_assert(SolidBlend + 68 <= Samplers, "solid blend overlaps samplers");
			if (next > SolidBlend || !c.solid.committed || solid.blendWord >= count)
				return false;
			memcpy(out.dynamic + SolidBlend, c.solid.blend.data, sizeof(c.solid.blend.data));
			words[solid.blendWord] = SolidBlend | 1u;
		}
		const auto& materials = c.uniforms.tables.materials;
		const auto& shared = c.border;
		memcpy(out.dynamic + Border, shared.data, 16);
		for (size_t j = 0; j < c.uniforms.tables.materialsUsed; ++j) {
			const auto& m = materials[j];
			if (m.border.range.requestedAddress != shared.range.requestedAddress
				|| m.border.range.handle != shared.range.handle || memcmp(m.border.data, shared.data, 16))
				return false;
		}
		const uint64_t relocatedScratch = arena.base + Scratch;
		unsigned samplers = 0, writes = 0;
		for (size_t i = 0; i < count - 1;) {
			const uint32_t h = words[i];
			const size_t length = h == 0 || h == 0x680b0000 || h == 0x69041310
				? 1 : 2 + (h & 255);
			if (length > count - 1 - i)
				return false;
			if (h == 0x782f0000) {
				if (samplers > c.uniforms.tables.materialsUsed)
					return false;
				const auto& input = samplers ? materials[samplers - 1].sampler : c.records[4];
				const uint32_t offset = Samplers + 64 * samplers;
				auto* dest = out.dynamic + offset;
				memcpy(dest, input.data, 16);
				const uint32_t border = Border;
				memcpy(dest + 8, &border, 4);
				Sampler::SamplerState state;
				if (!(samplers ? Sampler::Decode(dest, 16, Page, state)
					: Sampler::InspectPixelNearest(dest, 16, Page, state))
					|| state.borderColorOffset != Border)
					return false;
				words[i + 1] = offset;
				++samplers;
			}
			if ((h == 0x7a000004 || h == 0x7a000204)
				&& IntelN100Gen12BatchValidator::IsPipeControlScratchWrite(words + i, length, scratch)) {
				memcpy(words + i + 2, &relocatedScratch, 8);
				++writes;
			}
			i += length;
		}
		if (samplers != 1 + c.uniforms.tables.materialsUsed || writes != 12)
			return false;
		// Recheck each clear's own flush after rewriting scratch. The
		// setup write immediately before an extended flush is insufficient.
		using Rebind = IntelN100Gen12DepthStencilRebind;
		const auto& history = c.uniforms.tables.direct.plan.history;
		// Place fixed state on the final arena page. Its immediate read-only
		// continuation holds both indexed push ranges and the overlapping
		// uniform views. Never span code, scratch or an unmapped gap.
		const uint64_t dynamicBase = arena.base + arena.bytes - Page;
		const size_t dynamicBytes = Page + ((out.surface.data.committed + Page - 1)
			& ~size_t(Page - 1));
		if (data.base != dynamicBase + Page || (data.bytes < dynamicBytes - Page)
			|| dynamicBytes > UINT32_MAX)
			return false;
		static_assert(FullscreenPush + 64 <= Page, "fullscreen constants must fit");
		if (history.nonIndexed < 21 || history.nonIndexed >= count)
			return false;
		const auto& fullscreen = c.uniforms.tables.direct.fullscreen;
		auto* push = words + history.nonIndexed - 21;
		if (fullscreen.range.requestedBytes != 64)
			return false;
		const uint64_t pushAddress = dynamicBase + FullscreenPush;
		memcpy(out.dynamic + FullscreenPush, fullscreen.data, 64);
		memcpy(push + 9, &pushAddress, 8);
		using Push = IntelN100Gen12PushConstantPolicy;
		Push::Packet decoded;
		if (!Push::Decode(push, 11, Push::kMocs, dynamicBase, Page, decoded)
			|| decoded.stage != Push::Pixel || decoded.ranges[3].address != pushAddress
			|| decoded.ranges[3].bytes != 64)
			return false;
		for (const auto& pass : history.passes) {
			const size_t flush = pass.attachments.clearFlush;
			const auto expected = flush < pass.rebind ? Rebind::ClearFlush : Rebind::ExtendedFlush;
			if (flush <= pass.depthClear || flush >= count
				|| Rebind::DecodeSync(words + flush, count - flush, relocatedScratch) != expected)
				return false;
		}
		auto* packet = words + 13;
		const uint64_t tableBase = arena.base + Tables;
		packet[4] = uint32_t(tableBase) | (packet[4] & 4095);
		packet[5] = uint32_t(tableBase >> 32);
		packet[6] = uint32_t(dynamicBase) | (packet[6] & 4095);
		packet[7] = uint32_t(dynamicBase >> 32);
		// Do not retain the incoming general/indirect ranges or bindless
		// pool. On GFX120 a raw bindless surface size of zero denotes one
		// 64-byte record. Use the separately validated null color descriptor.
		const uint64_t nullBase = arena.base;
		memset(out.nullPage, 0, Page);
		memcpy(out.nullPage, c.records[1].data, 64);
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
		if (!Programs::Discover(vm, lease, words, count, relocatedScratch,
				arena.base + Code, out.programs))
			return false;
		memcpy(packet, out.programs.basePacket, sizeof(out.programs.basePacket));
		typename SBA::State state;
		size_t used;
		if (SBA::Decode(packet, 22, state, used) != SBA::Success
			|| !state.generalState.modifyEnable || state.generalState.address
			|| !state.generalStateSizeModifyEnable || state.generalStateSizeUnits
			|| !state.indirectObject.modifyEnable || state.indirectObject.address
			|| !state.indirectObjectSizeModifyEnable || state.indirectObjectSizeUnits
			|| !state.bindlessSurface.modifyEnable || state.bindlessSurface.address != nullBase
			|| state.bindlessSurfaceSizeRaw || !state.bindlessSampler.modifyEnable
			|| state.bindlessSampler.address || state.bindlessSamplerSizeRaw
			|| !state.surfaceState.modifyEnable || !state.dynamicState.modifyEnable
			|| !state.dynamicStateSizeModifyEnable || !state.instruction.modifyEnable
			|| !state.instructionSizeModifyEnable || state.instructionSizeUnits != Programs::HeapBytes / Page
			|| state.surfaceState.address != tableBase || state.dynamicState.address != dynamicBase
			|| state.dynamicStateSizeUnits != dynamicBytes / Page || state.instruction.address != arena.base + Code
			|| !vm.RootLeaseAllowsAccess(lease))
			return false;
		const auto& reference = out.programs.uploads;
		if (!DisjointProgramSources(out)
			|| !CheckPassPrograms(out.programs.heap, sizeof(out.programs.heap), arena.base + Code,
				layout, out)
			|| !CheckIndexedSamples(words, count, relocatedScratch, reference, layout, data, out)
			|| !CheckPushPackets(words, count, state, history.nonIndexed, out.programs.work,
				c.uniforms.tables.committed))
			return false;
		// Use the same capture as the relocated state. Do not assume the
		// clears cover every tile, or that S8 can be initialized to zero.
		const auto& planes = c.uniforms.tables.direct.attachments;
		if (!history.extent.FitsFrame())
			return false;
		const size_t rgba = history.extent.RgbaOrDepth().Bytes();
		const size_t s8 = history.extent.Stencil().Bytes();
		for (size_t i = 0; i < 2; ++i) {
			const auto& depth = planes[i * 2];
			const auto& stencil = planes[i * 2 + 1];
			const auto& color = i ? c.target : c.firstTarget;
			if (layout.depthStencil[i].bytes != rgba + s8 || layout.color[i].bytes != rgba
				|| !out.backing.depthStencil[i].Resize(rgba + s8)
				|| !out.backing.color[i].Resize(rgba)
				|| !Initialize(vm, lease, depth, out.backing.depthStencil[i].Data(), rgba)
				|| !Initialize(vm, lease, stencil, out.backing.depthStencil[i].Data() + rgba, s8)
				|| !Initialize(vm, lease, color, out.backing.color[i].Data(), rgba))
				return false;
		}
		memset(out.backing.scratch, 0, Page);
		if (!vm.RootLeaseAllowsAccess(lease))
			return false;
		out.commandAddress = commandAddress;
		out.lease = lease;
		out.mapCount = mapCount;
		out.committed = count;
		return true;
	}

public:
	// The staged bytes are private, but taking them from a resource
	// modified by this frame would lose the original dependencies.
	static bool DisjointProgramSources(const Workspace& out)
	{
		using Direct = IntelN100Gen12FrameInputs<VM>;
		const auto& c = out.surface.data.images.capture;
		const auto& d = c.uniforms.tables.direct;
		if (out.programs.committed != Programs::Count || !c.committed)
			return false;
		for (size_t i = 0; i < out.programs.ProgramCount(); ++i) {
			const auto& source = i < Programs::Count ? out.programs.original[i]
				: out.programs.solidOriginal[i - Programs::Count];
			if (Direct::Alias(source, c.firstTarget) || Direct::Alias(source, c.target)
				|| Direct::Alias(source, d.scratch))
				return false;
			for (const auto& plane : d.attachments) {
				if (Direct::Alias(source, plane))
					return false;
			}
		}
		return true;
	}

	// A heap bound alone cannot identify a draw's constants. Match each
	// packet to the independently checked ranges, without a client resolver.
	static bool CheckPushPackets(const uint32_t* words, size_t count, const typename SBA::State& state,
		size_t fullscreen, const IntelN100Gen12IndexedRun::Record* records, size_t draws)
	{
		using Push = IntelN100Gen12PushConstantPolicy;
		const uint64_t base = state.dynamicState.address;
		const uint64_t bytes = uint64_t(state.dynamicStateSizeUnits) * Page;
		if (!words || !records || !draws || draws > IntelN100Gen12IndexedRun::MaxRecords
			|| fullscreen < 21 || fullscreen >= count || !state.dynamicState.modifyEnable
			|| !state.dynamicStateSizeModifyEnable)
			return false;
		auto matches = [&](size_t word, bool vertex, uint64_t addr, size_t size) {
			return Push::MatchSlot3(words, count, word, base, bytes,
				vertex ? Push::Vertex : Push::Pixel, addr, size);
		};
		if (!matches(fullscreen - 12, false, base + FullscreenPush, 64))
			return false;
		for (size_t i = 0; i < draws; ++i) {
			const auto& r = records[i];
			if (!matches(r.vsAddressWord, true, r.vs, 32)
				|| !matches(r.psAddressWord, false, r.ps, 32))
				return false;
		}
		return true;
	}

	// Bound all program spans before inspecting the relocated
	// fullscreen pair and clear shader. The indexed pair is linked separately.
	static bool CheckPassPrograms(const uint8_t* heap, size_t bytes, uint64_t address,
		const typename Surface::Data::Images::Layout& layout, const Workspace& out)
	{
		if (!heap || !address || address > (UINT64_C(1) << 47) - Programs::HeapBytes
			|| out.programs.committed != Programs::Count || bytes != Programs::HeapBytes)
			return false;
		for (size_t i = 0; i < Programs::Count; ++i) {
			const auto& u = out.programs.uploads[i];
			if (!u.length || (u.offset % 64) || u.offset >= bytes
				|| u.length > bytes - u.offset)
				return false;
			for (size_t j = 0; j < i; ++j) {
				const auto& v = out.programs.uploads[j];
				if (u.offset < v.offset + v.length && v.offset < u.offset + u.length)
					return false;
			}
		}
		const auto& uploads = out.programs.uploads;
		const auto& vertex = uploads[2];
		const auto& clear = uploads[4];
		const uint8_t pad[16] = {};
		using Policy = IntelN100Gen12ShaderEffectPolicy;
		Policy::Analysis effects;
		size_t exact;
		IntelN100Gen12FullscreenVertex::Effects vertexEffects;
		const auto& history = out.surface.data.images.capture.uniforms.tables.direct.plan.history;
		return history.solid.present == out.programs.solidDraw
			&& Programs::CheckSolid(heap, bytes, out.programs)
			&& vertex.length == Programs::CodeBytes + sizeof(pad) + Programs::PositionBytes
			&& IntelN100Gen12FullscreenVertex::InspectLinked(heap + vertex.offset, Programs::CodeBytes,
				address + vertex.offset + Programs::CodeBytes + sizeof(pad), Programs::PositionBytes,
				history.fullscreenEntryBytes, vertexEffects)
			&& !memcmp(heap + vertex.offset + Programs::CodeBytes, pad, sizeof(pad))
			&& Policy::FindProgramSpan(heap + clear.offset, clear.length, Policy::kFragmentStage,
				effects, exact) == Policy::Success && exact == clear.length
			&& effects.renderTargetWriteCount == 1 && effects.renderTargetBindingMask == 1
			&& !effects.samplerSendCount && CheckFullscreen(heap, uploads[3], layout, out);
	}

private:
	// Capture proved the active dispatch, coordinate payload and program
	// extent. Resolve the SAMPLE and terminal color write in that draw's table.
	static bool CheckFullscreen(const uint8_t* heap, const typename Programs::Upload& pixel,
		const typename Surface::Data::Images::Layout& layout, const Workspace& out)
	{
		using View = IntelN100Gen12FrameView;
		using Effects = IntelN100Gen12FullscreenEffects;
		const auto& program = out.programs;
		const auto& surface = out.surface;
		const auto table = program.fullscreenTable;
		Effects::Report effects;
		Sampler::SamplerState sampler;
		if (program.fullscreenSampler != Samplers || table % 32 || table >= Surface::TableBytes
			|| surface.committed < Surface::TableBytes + 64 || surface.committed > sizeof(surface.heap)
			|| !Effects::Inspect(heap + pixel.offset, pixel.length, effects)
			|| effects.sample.binding >= 3 || effects.sample.sampler
			|| !Sampler::InspectPixelNearest(out.dynamic + Samplers, 16, Page, sampler)
			|| sampler.borderColorOffset != Border)
			return false;
		auto matches = [&](unsigned binding, View::Role role, const Slot& expected) {
			uint32_t descriptor;
			memcpy(&descriptor, surface.heap + table + binding * 4, 4);
			View::Range range;
			return descriptor >= Surface::TableBytes && !(descriptor % 64)
				&& descriptor <= surface.committed - 64
				&& View::Decode(surface.heap + descriptor, 64, role, range, role == View::Sampled,
					surface.data.images.capture.uniforms.tables.direct.plan.history.extent)
				&& range.address == expected.base && range.bytes == expected.bytes;
		};
		return matches(effects.sample.binding, View::Sampled, layout.sampled[0])
			&& matches(0, View::Color, layout.color[0]);
	}

	// Called only after Programs::Discover has bounded and relocated the
	// programs. Read the final tables using the decoded sampler message.
	static bool CheckIndexedSamples(const uint32_t* words, size_t count, uint64_t scratch,
		const typename Programs::Upload (&reference)[Programs::Count],
		const typename Surface::Data::Images::Layout& layout, Slot data, Workspace& out)
	{
		using Interpolation = IntelN100Gen12FrameInterpolation;
		auto& program = out.programs;
		Interpolation::Report link;
		return Interpolation::InspectLinked(out.surface.data.fetchScratch, words, count, scratch,
				program.work, Interpolation::History::Run::MaxRecords,
				program.heap + reference[0].offset, reference[0].length,
				program.heap + reference[1].offset, reference[1].length, link,
				reference[0].offset, reference[1].offset)
			&& CheckIndexedBindings(link, program.work, layout, data, out);
	}

public:
	// Both the assembled and bound command streams must select the
	// captured filters. A different valid sampler changes the pixels.
	static bool CheckIndexedBindings(const IntelN100Gen12FrameInterpolation::Report& link,
		const typename Programs::History::Run::Record* records,
		const typename Surface::Data::Images::Layout& layout, Slot data, const Workspace& out)
	{
		using View = IntelN100Gen12FrameView;
		const auto& capture = out.surface.data.images.capture;
		const auto& tables = capture.uniforms.tables;
		if (link.indexedDraws < 2 || link.indexedDraws != tables.committed
			|| !Surface::Data::CheckConstants(out.surface.data, data, records, link.indexedDraws)
			|| link.color.binding >= 3 || link.sample.binding >= 3 || link.sample.sampler
			|| !Surface::Data::Images::Materials::CheckMaterialRuns(tables)
			|| out.surface.committed < Surface::TableBytes + 64
			|| out.surface.committed > sizeof(out.surface.heap))
			return false;
		if (capture.border.range.requestedAddress != capture.early.borderAddress
			|| capture.border.range.requestedBytes != Sampler::kBorderColorStateBytes
			|| memcmp(out.dynamic + Border, capture.border.data, Sampler::kBorderColorStateBytes))
			return false;
		for (unsigned index = 0; index <= tables.materialsUsed; ++index) {
			const auto& source = index
				? tables.materials[index - 1].sampler : capture.records[4];
			const auto* relocated = out.dynamic + Samplers + 64 * index;
			// Only the aligned border pointer in DW2 changes during relocation.
			const uint32_t border = Border;
			if (source.range.requestedBytes != Sampler::kSamplerStateBytes
				|| source.range.handle != capture.border.range.handle
				|| memcmp(source.data + 8, &capture.early.sampler.borderColorOffset, 4)
				|| memcmp(relocated, source.data, 8) || memcmp(relocated + 8, &border, 4)
				|| memcmp(relocated + 12, source.data + 12, 4))
				return false;
			if (!index)
				continue; // CheckFullscreen decodes the unnormalized sampler.
			const auto& shared = tables.materials[index - 1].border;
			Sampler::SamplerState controls;
			if (shared.range.requestedAddress != capture.border.range.requestedAddress
				|| shared.range.handle != capture.border.range.handle
				|| shared.range.requestedBytes != Sampler::kBorderColorStateBytes
				|| memcmp(shared.data, capture.border.data, Sampler::kBorderColorStateBytes)
				|| !Sampler::Decode(relocated, Sampler::kSamplerStateBytes, Page, controls))
				return false;
		}
		for (size_t i = 0; i < link.indexedDraws; ++i) {
			const auto& r = records[i];
			const size_t m = tables.materialIndex[i];
			if (r.psTable != tables.direct.records[i].psTable
				|| r.psTable >= Surface::TableBytes || r.psTable % 32
				|| r.sampler != Samplers + (m + 1) * 64)
				return false;
			Slot slot;
			if (!Surface::Data::Images::SampleSlot(capture, layout, m, slot))
				return false;
			uint32_t descriptor;
			memcpy(&descriptor, out.surface.heap + r.psTable + 4 * link.sample.binding, 4);
			uint32_t target;
			memcpy(&target, out.surface.heap + r.psTable + 4 * link.color.binding, 4);
			View::Range color;
			if (target < Surface::TableBytes || target % 64
				|| target > out.surface.committed - 64
				|| !View::Decode(out.surface.heap + target, 64, View::Color, color, false,
					capture.uniforms.tables.direct.plan.history.extent)
				|| color.address != layout.color[1].base || color.bytes > layout.color[1].bytes
				|| color.bytes != out.surface.data.images.capture.target.requestedBytes)
				return false;
			View::Range sampled;
			if (descriptor < Surface::TableBytes || descriptor % 64
				|| descriptor > out.surface.committed - 64
				|| !View::Decode(out.surface.heap + descriptor, 64, View::Sampled, sampled)
				|| sampled.address != slot.base || sampled.bytes > slot.bytes
				|| sampled.bytes != out.surface.data.images.capture.images[m].requestedBytes)
				return false;
		}
		return CheckSolidBindings(layout, data, out);
	}

private:
	static bool CheckSolidBindings(const typename Surface::Data::Images::Layout& layout,
		Slot data, const Workspace& out)
	{
		using Data = typename Surface::Data;
		using Solid = typename Data::Images::Materials::Solid;
		using View = IntelN100Gen12FrameView;
		const auto& payload = out.surface.data;
		const auto& c = payload.images.capture;
		const auto& original = c.uniforms.tables.direct.plan.history.solid;
		if (original.present != c.solid.committed || original.present != out.programs.solidDraw)
			return false;
		if (!original.present)
			return true;
		IntelN100Gen12FrameSolid::Record r;
		const auto offset = Data::Vertex + c.committed * Data::Uniforms::Stride;
		size_t terminal;
		if (!IntelN100Gen12IndexedRun::TerminalStart(payload.images.words, payload.images.committed, terminal)
			|| terminal != original.end
			|| !IntelN100Gen12FrameSolid::Decode(payload.images.words, terminal, r)
			|| r.begin != original.begin || r.vs != original.vs || r.ps != original.ps
			|| r.vsTable != original.vsTable || r.psTable != original.psTable
			|| r.blend != SolidBlend || !Solid::ValidateBlend(out.dynamic + SolidBlend, 68)
			|| r.vertex != data.base + Data::SolidVertex || r.constant != data.base + offset
			|| offset + Data::Uniforms::Span > payload.committed
			|| memcmp(payload.bytes + offset, c.solid.bytes, Data::Uniforms::Span)
			|| memcmp(payload.bytes + Data::SolidVertex, c.solid.vertex.data, 32))
			return false;
		auto match = [&](uint32_t entry, View::Role role, uint64_t base, uint64_t size) {
			if (entry > Surface::TableBytes - 4)
				return false;
			uint32_t descriptor;
			memcpy(&descriptor, out.surface.heap + entry, 4);
			View::Range range;
			return descriptor >= Surface::TableBytes && !(descriptor % 64)
				&& descriptor <= out.surface.committed - 64
				&& View::Decode(out.surface.heap + descriptor, 64, role, range, false,
					c.uniforms.tables.direct.plan.history.extent)
				&& range.address == base && range.bytes == size;
		};
		return match(r.vsTable, View::Indirect, data.base + Data::Indirect + 64, 64)
			&& match(r.vsTable + 4, View::Uniform, r.constant, Data::Uniforms::Span)
			&& match(r.psTable, View::Color, layout.color[1].base, c.target.requestedBytes);
	}

	static bool Initialize(const VM& vm, uint64_t lease, const typename VM::ClientRange& r,
		uint8_t* bytes, size_t length)
	{
		typename VM::ClientRange copy = {};
		return r.requestedBytes == length
			&& vm.CopyClientRangeForSnapshot(lease, r.requestedAddress, length, bytes, copy)
			&& r.handle == copy.handle && r.requestedAddress == copy.requestedAddress
			&& r.requestedBytes == copy.requestedBytes && r.offset == copy.offset
			&& r.allocationBase == copy.allocationBase && r.allocationBytes == copy.allocationBytes;
	}
};
