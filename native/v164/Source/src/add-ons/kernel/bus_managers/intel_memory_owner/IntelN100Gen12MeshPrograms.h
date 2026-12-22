// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12MeshBindings.h"
#include "IntelN100Gen12MeshFragments.h"
#include "IntelN100Gen12RenderStageState.h"
#include "IntelN100Gen12MeshLink.h"
#include "IntelN100Gen12RenderStreamAnalyzer.h"

// For an immutable primary after structural mesh and material checks.
// Program boundaries and fragment effects alone cannot authorize dispatch.
class IntelN100Gen12MeshPrograms {
	using Policy = IntelN100Gen12ShaderEffectPolicy;
	using SBA = IntelN100Gen12StateBaseAddressDecoder;
	using Stage = IntelN100Gen12RenderStageState;
	using Link = IntelN100Gen12MeshLink;
	using V = IntelN100Gen12MeshVertices;
	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
	using F = IntelN100Gen12MeshFragments;
	using B = IntelN100Gen12MeshBindings;
public:
	enum { HeapBytes = 65536, MaxPrograms = HeapBytes / 64 };
	struct Program {
		Policy::Stage stage;
		size_t offset, bytes, extent;
		bool literal;
		F::Report effect;
		V::Report vertex;
	};
	struct Draw {
		uint16_t vertex, pixel;
	};
	Program programs[MaxPrograms];
	Draw draws[B::MaxDraws];
	uint8_t heap[HeapBytes];
	size_t used, committed;

	template<class Composite, class Copy>
	bool Inspect(const uint32_t* w, size_t n, const B& bindings,
		const Composite& c, uint64_t base, Copy copy)
	{
		used = committed = 0;
		if (!w || n < 35 || n > B::MaxDwords || !base || base > (UINT64_C(1) << 47) - HeapBytes
			|| !bindings.committed || bindings.committed > B::MaxDraws)
			return false;
		memset(heap, 0, sizeof(heap));
		Stage::State state = {};
		Stage::PixelInputs inputs = {};
		uint32_t wm = ~0u;
		bool haveInputs = false;
		uint32_t topology = 0;
		size_t draw = 0;
		unsigned push = 0;
		size_t entry = 0;
		uint32_t slots = 0, vertexInput = 0;
		uint32_t control = 0, dispatch = 0;
		for (size_t i = 35; i < n;) {
			const uint32_t h = w[i];
			const size_t length = !h || h == 0x680b0000 || h == 0x05000000 ? 1 : 2 + (h & 255);
			if (length > n - i)
				return false;
			if (h == 0x78580001) {
				size_t consumed;
				if (Analyzer::DecodeVertexAllocation(w + i, n - i, entry, consumed)
						!= Analyzer::Success || !consumed || consumed > n - i)
					return false;
				i += consumed;
				continue;
			}
			if (h == 0x784b0000)
				topology = w[i + 1];
			if (h == 0x78140000)
				wm = w[i + 1];
			if (h == 0x784f0000) {
				if (Stage::DecodePixelInputs(w + i, length, inputs) != Stage::Success)
					return false;
				haveInputs = true;
			}
			if (h == 0x781f0004 || h == 0x78510009 || h == 0x781b0007
				|| h == 0x781d0009 || h == 0x78110008) {
				size_t decoded = 0;
				if (Stage::ApplyPacket(w + i, length, Stage::kBtpAlignment32Byte,
						state, decoded) != Stage::Success || decoded != length)
					return false;
			}
			if (h == 0x78100007 || h == 0x7820000a) {
				size_t decoded = 0;
				if (w[i + 4] || w[i + 5] || Stage::ApplyPacket(w + i, length,
						Stage::kBtpAlignment32Byte, state, decoded) != Stage::Success || decoded != length)
					return false;
				if (h == 0x7820000a) {
					push = 0;
					control = w[i + 6];
					dispatch = w[i + 7];
				} else {
					slots = 0;
					vertexInput = w[i + 6];
					if (w[i + 8] || w[i + 7] != (state.vertex.enabled ? 0x88400405u : 0u)
						|| (!state.vertex.enabled && vertexInput))
						return false;
				}
			}
			if ((h & 0xffff0000) == 0x786d0000) {
				if (h & 0x1000)
					push = 0;
				if (h & 0x100)
					slots = 0;
			}
			if (h == 0x78150409)
				slots = w[i + 2];
			if (h == 0x78170409)
				push = w[i + 2] >> 16;
			if (h == 0x7b000005 || h == 0x7b000808) {
				const bool points = topology == 1;
				if (draw >= bindings.committed || bindings.draws[draw].word != i
					|| bindings.draws[draw].points != points
					|| (h == 0x7b000005 ? topology != 15 : (!points && topology != 4))
					|| (points && push))
					return false;
				const auto& v = state.vertex;
				const auto& p = state.pixel;
				const bool depth = !draw || i == c.ui.depthClear;
				const bool clear = i == c.warpClear || i == c.ui.colorClear;
				if (!v.stateKnown || !p.stateKnown || v.enabled != (!clear && !depth)
					|| p.active == depth || (v.enabled && !v.simd8DispatchEnabled)
					|| p.dualSimd8Enabled || p.dispatchEnabled[1] || p.dispatchEnabled[2]
					|| (!v.enabled && v.kernelStartPointer) || (!p.active && p.kernelStartPointer[0]))
					return false;
				for (unsigned k = 1; k < 3; ++k) {
					const auto ptr = p.kernelStartPointer[k];
					if (ptr && ptr != p.kernelStartPointer[0])
						return false;
				}
				auto& d = draws[draw];
				d = {B::None, B::None};
				if (v.enabled && !Load(base, v.kernelStartPointer, Policy::kVertexStage,
						i == c.warp, entry, copy, d.vertex))
					return false;
				if (v.enabled) {
					const auto& vs = programs[d.vertex].vertex;
					if (vertexInput != (vs.kind == V::Model ? 0x201000u : 0x200800u)
						|| entry < vs.urbBytes || slots != ((vs.slot3Bytes / 32 << 16) | (vs.slot2Bytes / 32)))
						return false;
				}
				if (p.active) {
					if (!Load(base, p.kernelStartPointer[0], Policy::kFragmentStage,
							false, 0, copy, d.pixel))
						return false;
					const auto& effect = programs[d.pixel].effect;
					if ((effect.kind == F::Clear) != clear || (effect.kind == F::Warp) != (i == c.warp)
						|| (effect.kind == F::Postprocess) != (i == c.post)
						|| !Matches(effect, p.bindingTableEntryCount, push, control, dispatch))
						return false;
				}
				const auto* vs = v.enabled ? &programs[d.vertex] : nullptr;
				Link::Report link;
				if (!haveInputs || !Link::Inspect(state, inputs, wm, vs ? vs->vertex : V::Report{},
						p.active ? programs[d.pixel].effect : F::Report{},
						vs ? heap + vs->offset : nullptr, vs ? vs->extent : 0, entry, link, points))
					return false;
				++draw;
			}
			i += length;
		}
		if (draw != bindings.committed)
			return false;
		committed = draw;
		return true;
	}

	// Keep all kernel start offsets. Copy only inspected ranges and update
	// the fullscreen vertex program's two absolute address immediates.
	// The caller owns separate private storage and publishes only on success.
	bool Relocate(uint64_t base, uint8_t* dst, size_t capacity,
		uint32_t* packet, size_t count) const
	{
		if (!committed || committed > B::MaxDraws || !used || used > MaxPrograms
			|| !base || base % 4096 || base > (UINT64_C(1) << 47) - HeapBytes
			|| !dst || capacity < HeapBytes || !packet || count < 22)
			return false;
		SBA::State state;
		size_t consumed;
		if (SBA::Decode(packet, count, state, consumed) != SBA::Success || consumed != 22
			|| !state.instruction.modifyEnable || !state.instructionSizeModifyEnable
			|| state.instructionSizeUnits < HeapBytes / 4096)
			return false;
		memset(dst, 0, HeapBytes);
		bool patched = false;
		for (size_t i = 0; i < used; ++i) {
			const auto& p = programs[i];
			if (p.offset >= HeapBytes || p.offset % 64 || !p.bytes
				|| p.extent > HeapBytes - p.offset || p.bytes > p.extent
				|| p.extent - p.bytes != (p.literal ? 64u : 0u))
				return false;
			auto* code = dst + p.offset;
			memcpy(code, heap + p.offset, p.extent);
			if (!p.literal)
				continue;
			if (patched || p.vertex.kind != V::Warp || p.bytes != 432)
				return false;
			const size_t positions = p.offset + p.bytes + 16;
			const uint64_t literal = base + positions;
			const uint32_t hi = uint32_t(literal >> 32), lo = uint32_t(literal);
			if (lo > UINT32_MAX - 47 || !IntelN100Gen12FullscreenVertex::Inspect(
					code, p.bytes, state.instruction.address + positions, 48))
				return false;
			memcpy(code + 28, &hi, 4);
			memcpy(code + 44, &lo, 4);
			V::Report v;
			if (!V::Inspect(code, p.extent, p.vertex.urbBytes, literal, v) || v.kind != V::Warp)
				return false;
			patched = true;
		}
		if (!patched)
			return false;
		uint32_t relocated[22];
		memcpy(relocated, packet, sizeof(relocated));
		const size_t index = SBA::kInstructionBaseDword;
		relocated[index] = uint32_t(base) | (packet[index] & 4095);
		relocated[index + 1] = uint32_t(base >> 32);
		relocated[SBA::kInstructionSizeDword] = HeapBytes | 1;
		if (SBA::Decode(relocated, 22, state, consumed) != SBA::Success
			|| state.instruction.address != base || state.instructionSizeUnits != HeapBytes / 4096)
			return false;
		memcpy(packet, relocated, sizeof(relocated));
		return true;
	}

private:
	static bool Matches(const F::Report& effect, unsigned entries, unsigned push,
		uint32_t control, uint32_t dispatch)
	{
		if (entries != 1 + 2 * effect.samplerCount || effect.samplerCount > 2
			|| (push < 4 && (effect.pushMask >> (8 * push))))
			return false;
		for (unsigned i = 0; i < effect.samplerCount; ++i) {
			if (effect.binding[i] != 1 + effect.samplerCount + i)
				return false;
		}
		return dispatch == (effect.kind == F::Clear ? 0x20000u : 0x40000u)
			&& control == (effect.pushMask ? 0x1f800801u : 0x1f800001u);
	}

	template<class Copy>
	bool Load(uint64_t base, uint64_t offset, Policy::Stage stage, bool literal,
		size_t entry, Copy& copy, uint16_t& index)
	{
		if (offset >= HeapBytes || offset % 64)
			return false;
		size_t limit = HeapBytes;
		for (size_t i = 0; i < used; ++i) {
			const auto& prior = programs[i];
			if (offset == prior.offset) {
				index = uint16_t(i);
				return prior.stage == stage && prior.literal == literal;
			}
			if (prior.offset > offset && prior.offset < limit)
				limit = prior.offset;
			if (prior.offset < offset && offset < prior.offset + prior.extent)
				return false;
		}
		if (used >= MaxPrograms)
			return false;
		uint8_t* code = heap + offset;
		size_t size = 0;
		for (;;) {
			if (size / 16 >= Policy::kMaxInstructionCount || limit - offset - size < 16
				|| !copy(base + offset + size, 16, code + size))
				return false;
			const auto* ins = code + size;
			if (ins[3] & 32)
				return false;
			size += 16;
			const unsigned op = ins[0] & 127;
			if ((op == 49 || op == 50) && (ins[4] & 4))
				break;
		}
		size_t end;
		if (Policy::LocateProgramEnd(code, size, stage, end) != Policy::Success || end != size)
			return false;
		auto& p = programs[used];
		p = {stage, size_t(offset), size, size, literal, {}, {}};
		if (stage == Policy::kFragmentStage && !F::Inspect(code, size, p.effect))
			return false;
		if (literal) {
			if (limit - offset - size < 64 || !copy(base + offset + size, 64, code + size))
				return false;
			p.extent += 64;
		}
		if (stage == Policy::kVertexStage && !V::Inspect(code, p.extent, entry,
				literal ? base + offset + size + 16 : 0, p.vertex))
			return false;
		index = uint16_t(used++);
		return true;
	}
};
