// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12StateBaseAddressDecoder.h"
#include "IntelN100ShaderDigest.h"
#include "IntelN100Gen12ShaderEffectPolicy.h"
#include "IntelN100Gen12FrameHistory.h"
#include "IntelN100Gen12SolidPrograms.h"
#include "IntelN100Gen12FrameInputs.h"
#include "IntelN100Gen12FullscreenVertex.h"
#include "IntelN100Gen12RenderStreamAnalyzer.h"
#include "IntelN100Gen12RenderStageState.h"
#include <string.h>

// Program discovery and relocation on an immutable command snapshot and
// serialized VM lease. Capture adds an independent fixture comparison.
// Neither discovery nor digest equality permits dispatch.
template<class VM>
class IntelN100Gen12FramePrograms {
public:
	using History = IntelN100Gen12FrameHistory;
	using Stage = IntelN100Gen12RenderStageState;
	using SBA = IntelN100Gen12StateBaseAddressDecoder;
	using Range = typename VM::ClientRange;
	enum { Count = 5, HeapBytes = 0x6000, Vertex = 0x4e40,
		CodeBytes = 432, Positions = 0x5000, PositionBytes = 48 };
	struct Upload {
		uint32_t offset, length;
		uint8_t digest[32];
	};
	struct Dispatch {
		size_t draws[Count];
		Upload uploads[Count];
		// The mandatory five remain the fixture ABI. A terminal solid
		// draw adds a separately linked VS and PS in the same pool.
		bool solidDraw;
		size_t solidEntryBytes;
		Upload solid[2];

		size_t ProgramCount() const { return Count + (solidDraw ? 2 : 0); }
		const Upload& Program(size_t i) const { return i < Count ? uploads[i] : solid[i - Count]; }
		Upload& Program(size_t i) { return i < Count ? uploads[i] : solid[i - Count]; }

		uint32_t fullscreenTable, fullscreenSampler, clearTable[2];
	};
	struct Output : Dispatch {
		History::Run::Record work[History::Run::MaxRecords];
		Range original[Count], solidOriginal[2];
		uint8_t heap[HeapBytes];
		uint32_t basePacket[22];
		size_t committed;
	};

	// Preserve all instruction-relative offsets. The fullscreen VS builds
	// an absolute pointer in two MOV immediates. Its A64 read at byte 384
	// can access 16-byte vectors at offsets 0, 16 and 32 in the literal tail.
	static bool Capture(const VM& vm, uint64_t lease, const uint32_t* words,
		size_t count, uint64_t scratch, const Upload (&reference)[Count], uint64_t destination, Output& out)
	{
		if (!Discover(vm, lease, words, count, scratch, destination, out))
			return false;
		if (out.solidDraw) {
			// The five-program reference cannot attest an additional pair.
			out.committed = 0;
			return false;
		}
		for (size_t i = 0; i < Count; ++i) {
			const auto& a = out.uploads[i];
			const auto& b = reference[i];
			if (a.offset != b.offset || a.length != b.length || memcmp(a.digest, b.digest, sizeof(a.digest))) {
				out.committed = 0;
				return false;
			}
		}
		return true;
	}

	// Resolve active stage pointers without an upload log. A digest is
	// source provenance only. No program is authorized by discovery.
	static bool Discover(const VM& vm, uint64_t lease, const uint32_t* words,
		size_t count, uint64_t scratch, uint64_t destination, Output& out)
	{
		out.committed = 0;
		if (!destination || destination % 4096 || destination > (UINT64_C(1) << 47) - HeapBytes
			|| !ReadSources(vm, lease, words, count, scratch, destination, out))
			return false;
		const auto* packet = words + 13;
		size_t used = 0;
		const size_t positions = out.uploads[2].offset + CodeBytes + 16;
		uint8_t* code = out.heap + out.uploads[2].offset;
		const uint64_t literal = destination + positions;
		const uint32_t hi = uint32_t(literal >> 32), lo = uint32_t(literal);
		if (lo > UINT32_MAX - (PositionBytes - 1))
			return false;
		memcpy(code + 28, &hi, 4);
		memcpy(code + 44, &lo, 4);
		if (!IntelN100Gen12FullscreenVertex::Inspect(code, CodeBytes, literal, PositionBytes))
			return false;
		memcpy(out.basePacket, packet, sizeof(out.basePacket));
		auto& p = out.basePacket;
		p[SBA::kInstructionBaseDword] = uint32_t(destination)
			| (p[SBA::kInstructionBaseDword] & 4095);
		p[SBA::kInstructionBaseDword + 1] = uint32_t(destination >> 32);
		p[SBA::kInstructionSizeDword] = HeapBytes | 1;
		SBA::State relocated = {};
		if (SBA::Decode(p, 22, relocated, used) != SBA::Success
			|| relocated.instruction.address != destination
			|| relocated.instructionSizeUnits != HeapBytes / 4096
			|| !vm.RootLeaseAllowsAccess(lease))
			return false;
		out.committed = Count;
		if (!CheckSolid(out.heap, sizeof(out.heap), out)) {
			out.committed = 0;
			return false;
		}
		return true;
	}

	// Check all seven executable spans together. The two added kernels
	// are position independent and may not overlap the fullscreen literal.
	static bool CheckSolid(const uint8_t* heap, size_t bytes, const Output& out)
	{
		if (!heap || bytes != HeapBytes || out.committed != Count)
			return false;
		if (!out.solidDraw)
			return !out.solidEntryBytes && !out.solid[0].length && !out.solid[1].length;
		if (out.solidEntryBytes < 64)
			return false;
		for (size_t i = 0; i < out.ProgramCount(); ++i) {
			const auto& u = out.Program(i);
			if (!u.length || (u.offset & 63) || u.offset >= bytes || u.length > bytes - u.offset)
				return false;
			for (size_t j = 0; j < i; ++j) {
				const auto& v = out.Program(j);
				if (u.offset < v.offset + v.length && v.offset < u.offset + u.length)
					return false;
			}
		}
		using Solid = IntelN100Gen12SolidPrograms;
		const auto& vs = out.solid[0];
		const auto& ps = out.solid[1];
		return Solid::Vertex(heap + vs.offset, vs.length, out.solidEntryBytes)
			&& Solid::Pixel(heap + ps.offset, ps.length);
	}

	// Check the captured bytes independently of the linked program
	// checks. Only the fullscreen position pointer was relocated. Its
	// two immediates must already match the private address in InspectLinked.
	using VertexCopy = uint8_t[CodeBytes + 16 + PositionBytes];
	static bool MatchSourceBytes(const uint8_t* heap, size_t bytes, const Output& out,
		VertexCopy& vertex)
	{
		if (!heap || bytes != HeapBytes || out.committed != Count)
			return false;
		for (size_t i = 0; i < out.ProgramCount(); ++i) {
			const auto& u = out.Program(i);
			const auto& source = i < Count ? out.original[i] : out.solidOriginal[i - Count];
			if (!u.length || u.offset >= bytes || u.length > bytes - u.offset
				|| source.requestedBytes != u.length)
				return false;
			const uint8_t* code = heap + u.offset;
			if (i == 2) {
				if (u.length != sizeof(vertex)
					|| source.requestedAddress > (UINT64_C(1) << 47) - sizeof(vertex))
					return false;
				const uint64_t literal = source.requestedAddress + CodeBytes + 16;
				const uint32_t hi = uint32_t(literal >> 32), lo = uint32_t(literal);
				memcpy(vertex, code, sizeof(vertex));
				memcpy(vertex + 28, &hi, 4);
				memcpy(vertex + 44, &lo, 4);
				code = vertex;
			}
			uint8_t digest[32];
			if (!IntelN100ShaderDigest::Sha256(code, u.length, digest)
				|| memcmp(digest, u.digest, sizeof(digest)))
				return false;
		}
		return true;
	}

	// Reconstruct stage selections from the bound stream independently
	// of the retained discovery metadata. The records and history must
	// have been parsed from these same words.
	static bool MatchDispatch(const uint32_t* words, size_t count, const History::Result& history,
		const History::Run::Record* records, const Output& retained)
	{
		Dispatch actual = {};
		if (!words || !count || !records || history.indexedCount > History::Run::MaxRecords
			|| retained.committed != Count || !JoinDraws(words, count, history, records, actual)
			|| actual.solidDraw != retained.solidDraw || actual.solidEntryBytes != retained.solidEntryBytes
			|| actual.solid[0].offset != retained.solid[0].offset
			|| actual.solid[1].offset != retained.solid[1].offset
			|| actual.clearTable[0] != retained.clearTable[0]
			|| actual.clearTable[1] != retained.clearTable[1]
			|| actual.fullscreenTable != retained.fullscreenTable
			|| actual.fullscreenSampler != retained.fullscreenSampler)
			return false;
		for (size_t i = 0; i < Count; ++i) {
			if (actual.draws[i] != retained.draws[i]
				|| actual.uploads[i].offset != retained.uploads[i].offset)
				return false;
		}
		return true;
	}

private:
	static bool ReadSources(const VM& vm, uint64_t lease, const uint32_t* words,
		size_t count, uint64_t scratch, uint64_t destination, Output& out)
	{
		out.committed = 0;
		History::Result history;
		if (!History::Parse(words, count, scratch, out.work, History::Run::MaxRecords, history, true)
			|| count < 35 || !JoinDraws(words, count, history, out.work, out))
			return false;
		const auto* packet = words + 13;
		SBA::State old = {};
		size_t used = 0;
		const uint64_t half = UINT64_C(1) << 47;
		if (!lease || !vm.RootLeaseAllowsAccess(lease) || !packet
			|| SBA::Decode(packet, count - 13, old, used) != SBA::Success || used != 22
			|| !old.instruction.modifyEnable || !old.instructionSizeModifyEnable
			|| !old.instruction.address || old.instruction.address > half - HeapBytes
			|| uint64_t(old.instructionSizeUnits) * 4096 < HeapBytes)
			return false;
		const uint64_t base = old.instruction.address;
		Range pool = {};
		using Direct = IntelN100Gen12FrameInputs<VM>;
		if (!Direct::Resolve(vm, lease, base, HeapBytes, false, pool)
			|| (base < destination + HeapBytes && destination < base + HeapBytes))
			return false;
		memset(out.heap, 0, sizeof(out.heap));
		for (size_t i = 0; i < out.ProgramCount(); ++i) {
			auto& p = out.Program(i);
			auto& source = i < Count ? out.original[i] : out.solidOriginal[i - Count];
			size_t limit = HeapBytes;
			for (size_t j = 0; j < out.ProgramCount(); ++j) {
				const size_t next = out.Program(j).offset;
				if (i != j && next == p.offset)
					return false;
				if (next > p.offset && next < limit)
					limit = next;
			}
			using Policy = IntelN100Gen12ShaderEffectPolicy;
			const auto stage = i == 0 || i == 2 || i == Count
				? Policy::kVertexStage : Policy::kFragmentStage;
			auto* code = out.heap + p.offset;
			// Copy up to the first native EOT, never through another
			// kernel. Resolve the full span against the same allocation.
			size_t size = 0;
			auto append = [&](size_t bytes) {
				Range r = {};
				if (bytes > limit - p.offset - size
					|| !vm.CopyClientRangeForSnapshot(lease, base + p.offset + size,
						bytes, code + size, r) || r.handle != pool.handle
					|| r.allocationBase != pool.allocationBase || r.allocationBytes != pool.allocationBytes
					|| r.offset != pool.offset + p.offset + size
					|| r.requestedAddress != base + p.offset + size || r.requestedBytes != bytes)
					return false;
				size += bytes;
				return true;
			};
			for (;;) {
				if (size / 16 >= Policy::kMaxInstructionCount || !append(16))
					return false;
				const auto* ins = code + size - 16;
				if (ins[3] & 32)
					return false;
				const unsigned op = ins[0] & 127;
				if ((op == 49 || op == 50) && (ins[4] & 4))
					break;
			}
			size_t end;
			if (Policy::LocateProgramEnd(code, size, stage, end) != Policy::Success || end != size)
				return false;
			if (i == 2 && (size != CodeBytes || !append(16 + PositionBytes)))
				return false;
			if (!Direct::Resolve(vm, lease, base + p.offset, size, false, source)
				|| source.handle != pool.handle || source.allocationBase != pool.allocationBase
				|| source.allocationBytes != pool.allocationBytes || source.offset != pool.offset + p.offset
				|| !IntelN100ShaderDigest::Sha256(code, size, p.digest))
				return false;
			p.length = uint32_t(size);
		}
		const uint8_t pad[16] = {};
		const size_t positions = out.uploads[2].offset + CodeBytes + sizeof(pad);
		uint8_t* code = out.heap + out.uploads[2].offset;
		if (!IntelN100Gen12FullscreenVertex::Inspect(code, CodeBytes, base + positions, PositionBytes)
			|| memcmp(code + CodeBytes, pad, 16))
			return false;
		return vm.RootLeaseAllowsAccess(lease);
	}

	static bool JoinDraws(const uint32_t* w, size_t n, const History::Result& h,
		const History::Run::Record* records, Dispatch& out)
	{
		Stage::State state = {};
		memset(out.draws, 0, sizeof(out.draws));
		out.solidDraw = false;
		out.solidEntryBytes = 0;
		memset(out.solid, 0, sizeof(out.solid));
		auto bind = [&](size_t index, uint64_t offset) {
			if (offset >= HeapBytes || (offset & 63)
				|| (out.draws[index] && out.uploads[index].offset != offset))
				return false;
			out.uploads[index].offset = uint32_t(offset);
			return true;
		};
		size_t draw = 0;
		bool pixelCoordinates = false, fullscreenWm = false;
		bool clearDispatch = false, clearWm = false, perspective = false;
		for (size_t i = 0; i < n - 1;) {
			const uint32_t op = w[i];
			const size_t length = op == 0 || op == 0x680b0000 || op == 0x69041310
				? 1 : 2 + (op & 255);
			if (length > n - 1 - i)
				return false;
			// This offline plan has no shader scratch allocation, tessellation,
			// geometry or stream-output buffers. Check every stage update.
			if ((op == 0x78100007 || op == 0x7820000a) && (w[i+4] || w[i+5]))
				return false;
			if (op == 0x781b0007 || op == 0x781c0003 || op == 0x781d0009
				|| op == 0x78110008 || op == 0x781e0003) {
				for (size_t j = 1; j < length; ++j) {
					if (w[i+j])
						return false;
				}
			}
			const bool solidSetup = h.solid.present && i >= h.passes[1].rebind
				&& (op == 0x781f0004 || op == 0x78510009);
			if (solidSetup && op == 0x78510009) {
				for (size_t j = 1; j < length; ++j) {
					if (w[i+j])
						return false;
				}
			}
			if (solidSetup || op == 0x78100007 || op == 0x7820000a || op == 0x78260000
				|| op == 0x782a0000 || op == 0x782f0000) {
				size_t decoded = 0;
				if (Stage::ApplyPacket(w + i, length, Stage::kBtpAlignment32Byte,
						state, decoded) != Stage::Success || decoded != length)
					return false;
			}
			if (op == 0x7820000a) {
				pixelCoordinates = w[i+6] == 0x1f800801 && w[i+7] == 0x40000;
				// The color clears have no push data and start at r2.
				clearDispatch = w[i+6] == 0x1f800001 && w[i+7] == 0x20000;
			}
			if (op == 0x78140000) {
				fullscreenWm = w[i+1] == 0x80000040;
				clearWm = w[i+1] == 0;
				perspective = w[i+1] == 0x80000840;
			}
			if (op == 0x78100007 && state.vertex.enabled) {
				// Both SIMD8 kernels start after the thread header and URB
				// handles. Indexed draws add one push GRF before attributes.
				// Fullscreen draws take system values directly. Neither
				// program provides clip or cull distances.
				IntelN100Gen12RenderStreamAnalyzer::VertexWindows windows;
				windows.Set(w[i+6], w[i+8]);
				if (!windows.HasSingleInputBlock())
					return false;
			}
			if (op == 0x7b000005 || op == 0x7b000808) {
				const bool solid = h.solid.present && i == h.solid.drawWord;
				const bool indexed = i >= h.indexedBegin && !solid;
				const bool full = i == h.nonIndexed;
				const bool clear = i == h.passes[0].colorClear || i == h.passes[1].colorClear;
				const auto& v = state.vertex;
				const auto& f = state.pixel;
				if (!v.stateKnown || !f.stateKnown || v.accessesUav
					|| v.samplerPrefetchCount || f.samplerPrefetchCount
					|| v.enabled != (indexed || full || solid) || (v.enabled && !v.simd8DispatchEnabled)
					|| f.active != (indexed || full || clear || solid) || f.dualSimd8Enabled
					|| f.dispatchEnabled[1] || f.dispatchEnabled[2]
					|| !v.bindingTablePointerKnown || !f.bindingTablePointerKnown
					|| v.bindingTableEntryCount != (indexed || solid ? 2 : 0)
					|| f.bindingTableEntryCount != (indexed || full ? 3 : 1))
					return false;
				// Rebase only the captured programs. Disabled VS and PS have
				// no program. Unused SIMD variants may be zero or mirror the
				// sole active kernel, whose offset is checked per draw below.
				if ((!v.enabled && v.kernelStartPointer)
					|| (!f.active && f.kernelStartPointer[0]))
					return false;
				for (unsigned variant = 1; variant < 3; ++variant) {
					const uint64_t address = f.kernelStartPointer[variant];
					if (address && address != f.kernelStartPointer[0])
						return false;
				}
				if (solid) {
					// The terminal packet has no sampler access or PS push.
					// Its SBE and WM are inherited from the indexed prefix.
					const auto& r = h.solid;
					const auto& s = state.sbe;
					if (!Stage::ValidateForDraw(state) || !s.stateKnown || !state.sbeSwiz.stateKnown
						|| !s.attributeSwizzleEnable || s.vertexUrbEntryReadOffset != 1
						|| s.vertexUrbEntryReadLength != 1 || s.outputAttributeCount != 1
						|| s.constantInterpolationEnable || (s.activeComponentFormats & 3) != 3
						|| draw != h.indexedCount + 5 || !perspective || h.indexedEntryBytes < 64
						|| r.vs >= HeapBytes || r.ps >= HeapBytes || ((r.vs | r.ps) & 63)
						|| r.vs != v.kernelStartPointer || r.ps != f.kernelStartPointer[0]
						|| r.vsTable != v.bindingTablePointerOffset
						|| r.psTable != f.bindingTablePointerOffset)
						return false;
					out.solidDraw = true;
					out.solidEntryBytes = h.indexedEntryBytes;
					out.solid[0].offset = r.vs;
					out.solid[1].offset = r.ps;
				} else if (indexed) {
					if (!bind(0, v.kernelStartPointer) || !bind(1, f.kernelStartPointer[0])
						|| draw < 5 || draw - 5 >= h.indexedCount)
						return false;
					const auto& r = records[draw - 5];
					if (r.drawWord != i || r.vsTable != v.bindingTablePointerOffset
						|| r.psTable != f.bindingTablePointerOffset
						|| !f.samplerPointerKnown || r.sampler != f.samplerStatePointerOffset)
						return false;
					++out.draws[0];
					++out.draws[1];
				} else if (full) {
					if (!bind(2, v.kernelStartPointer) || !bind(3, f.kernelStartPointer[0])
						|| !f.samplerPointerKnown || !pixelCoordinates || !fullscreenWm)
						return false;
					out.fullscreenTable = f.bindingTablePointerOffset;
					out.fullscreenSampler = f.samplerStatePointerOffset;
					++out.draws[2];
					++out.draws[3];
				} else if (clear) {
					if (!clearDispatch || !clearWm || !bind(4, f.kernelStartPointer[0]))
						return false;
					out.clearTable[i == h.passes[1].colorClear] = f.bindingTablePointerOffset;
					++out.draws[4];
				}
				++draw;
			}
			i += length;
		}
		return out.solidDraw == h.solid.present && draw == h.indexedCount + 5 + size_t(out.solidDraw)
			&& out.draws[0] == h.indexedCount
			&& out.draws[2] == 1 && out.draws[4] == 2;
	}
};
