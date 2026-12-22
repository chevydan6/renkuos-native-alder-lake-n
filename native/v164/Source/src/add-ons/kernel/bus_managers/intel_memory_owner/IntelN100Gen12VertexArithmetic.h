// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12ShaderEffectPolicy.h"

// SIMD8 vertex effect inspection. Requires separate proof that
// r2 carries eight pushed dwords and r3 onward carry the declared channels.
// No raw memory messages, indirect operands or branch instructions.
// The register proof is for active lanes. It does not certify scheduling.
class IntelN100Gen12VertexArithmetic {
public:
	using Policy = IntelN100Gen12ShaderEffectPolicy;
	// Per URB dword, track input reads through scalar broadcasts and
	// both accumulators. These masks do not describe arithmetic values.
	struct Inputs {
		uint8_t pushedDwords, vertexChannels;
	};
	struct Effects {
		size_t instructions, writes, endBytes;
		uint8_t pushedDwords, vertexChannels;
		// One bit per output dword. Structural recognition alone is
		// insufficient when any payload channel has no known writer.
		uint16_t missingPayload;
		Inputs payload[12];
	};

	// Exact fixture inspection. It reports missing channels even when
	// a consumer would subsequently reject the program.
	static bool Inspect(const uint8_t* p, size_t bytes, Effects& result)
	{
		return Scan(p, bytes, 0, result);
	}

	// Bound the executed prefix by the snapshot and the first vertex
	// EOT. Callers still have to prove the payload and consumed outputs.
	static bool FindSpan(const uint8_t* p, size_t available, size_t entryBytes,
		Effects& result, size_t& exactBytes)
	{
		result = {};
		exactBytes = 0;
		size_t bytes;
		if (!entryBytes || Policy::LocateProgramEnd(p, available, Policy::kVertexStage, bytes)
				!= Policy::Success || !Scan(p, bytes, entryBytes, result))
			return false;
		exactBytes = bytes;
		return true;
	}

	// A two-component vertex fetch leaves r5 and r6 free for temporaries.
	// This contract additionally permits direct push broadcasts into
	// the varying payload. The solid linker checks the component order.
	static bool InspectSolid(const uint8_t* p, size_t bytes, size_t entryBytes, Effects& result)
	{
		result = {};
		size_t exact;
		return entryBytes && Policy::LocateProgramEnd(p, bytes, Policy::kVertexStage, exact)
				== Policy::Success && exact == bytes && Scan(p, bytes, entryBytes, result, true);
	}

private:
	static bool Scan(const uint8_t* p, size_t bytes, size_t entryBytes, Effects& result,
		bool solid = false)
	{
		result = {};
		if (!p || !bytes || bytes % 16 || bytes / 16 > Policy::kMaxInstructionCount)
			return false;
		IntelN100Gen12VertexArithmetic state{};
		state.analysis.stage = Policy::kVertexStage;
		state.handles.live[1] = true;
		state.lastChannel = solid ? 4 : 6;
		for (size_t i = 0; i < bytes; i += 16) {
			uint32_t d[4];
			memcpy(d, p+i, sizeof(d));
			if (!state.Apply(p+i, d, i+16 == bytes))
				return false;
		}
		const auto& a = state.analysis;
		if (a.urbWriteCount != 2 || a.urbEotWriteCount != 1 || a.urbDynamicSlotOffset
			|| a.urbWriteEndBytes != 48 || !Policy::FitsVertexUrbEntry(a, entryBytes))
			return false;
		result = {bytes/16, a.urbWriteCount, a.urbWriteEndBytes, state.push, state.channels, state.missing, {}};
		memcpy(result.payload, state.payload, sizeof(result.payload));
		return true;
	}

	Policy::VertexHandles handles;
	Policy::VertexRawReadState raw;
	Policy::Analysis analysis;
	struct Register {
		uint8_t push;
		uint8_t channels : 4;
		uint8_t scalar : 1;
		uint8_t vector : 1;
	};
	Register registers[128];
	Inputs inputs, accumulators[2], payload[12];

	void Merge(Inputs source)
	{
		inputs.pushedDwords |= source.pushedDwords;
		inputs.vertexChannels |= source.vertexChannels;
	}

	unsigned pendingAcc, readyAcc;
	enum { Computing, Sent, Ordered, Cleared } phase;
	uint8_t push, channels, lastChannel;
	uint16_t missing;

	// Gfx12.0 has one ordered ALU pipe. Mirror the ten-instruction
	// window in Mesa brw_lower_scoreboard.cpp (ordered_dependency_swsb).
	// These ALU encodings carry no RegDist. Reject recent GRF reads
	// and rewrites until a NoMask @1 or enough intervening work.
	uint8_t recent[10]; // GRF plus one, zero for no GRF destination
	unsigned next;

	bool Recent(unsigned reg) const
	{
		for (uint8_t encoded : recent) {
			if (encoded == reg + 1)
				return true;
		}
		return false;
	}

	void Record(uint8_t encoded)
	{
		recent[next] = encoded;
		next = (next + 1) % sizeof(recent);
	}

	bool Scalar(unsigned reg, unsigned dword)
	{
		if (reg == 2) {
			push |= uint8_t(1u << dword);
			inputs.pushedDwords |= uint8_t(1u << dword);
			return true;
		}
		if (reg >= 128 || dword != 0 || !registers[reg].scalar || Recent(reg))
			return false;
		Merge({registers[reg].push, registers[reg].channels});
		return true;
	}

	bool Channel(unsigned reg)
	{
		if (reg < 3 || reg > lastChannel)
			return false;
		channels |= uint8_t(1u << (reg-3));
		inputs.vertexChannels |= uint8_t(1u << (reg-3));
		return true;
	}

	bool Apply(const uint8_t* p, const uint32_t (&d)[4], bool last)
	{
		// RegDist @1 orders prior in-order producers. It does not release
		// a SEND token. Neither split write returns a response, and no
		// instruction after the first may overwrite a GRF or reuse its SBID.
		if (d[0] == 0x80000101 && d[1] == 0x10000 && !d[2] && !d[3]) {
			if (phase == Sent)
				phase = Ordered;
			else if (phase == Computing && pendingAcc) {
				memset(recent, 0, sizeof(recent));
				readyAcc |= pendingAcc;
				pendingAcc = 0;
			} else
				return false;
			return true;
		}
		// Wa_14010017096 clears both accumulator halves before EOT.
		// The final SEND below also requires @1 (Wa_14013672992).
		if (phase == Ordered && d[0] == 0x80040061 && d[1] == 0x20014aa0
			&& !d[2] && !d[3]) {
			phase = Cleared;
			readyAcc = 0;
			return true;
		}
		if (d[0] == 0x00039031 || d[0] == 0x00030131) {
			// Split SIMD8 URB messages. First 8 dwords at offset 0,
			// then 4 at vec4 offset 2. Report unwritten payloads.
			const bool first = !analysis.urbWriteCount;
			const unsigned data = p[13], length = first ? 8 : 4;
			if (phase != (first ? Computing : Cleared) || pendingAcc || readyAcc
				|| last == first || data > 128 - length || d[1] != (first ? 0u : 4u)
				|| d[0] != (first ? 0x00039031u : 0x00030131u)
				|| (d[2] & 0xffff00ff) != (first ? 0x600e000cu : 0x604e000cu)
				|| (d[3] & 0xffff00ff) != (first ? 0x02000044u : 0x02000024u))
				return false;
			for (unsigned i = 0; i < length; ++i) {
				const unsigned index = (first ? 0 : 8) + i;
				const auto& reg = registers[data + i];
				if (reg.vector)
					payload[index] = {reg.push, reg.channels};
				else
					missing |= uint16_t(1u << index);
			}
			if (first)
				phase = Sent;
			return Policy::AnalyzeSend(p, false, Policy::kVertexStage, last,
				analysis, handles, raw, false) == Policy::Success;
		}
		if (phase != Computing)
			return false;
		const unsigned dst = p[7];
		const uint32_t form = d[1] & 0xffffff;
		const bool mad = d[0] == 0x0003005b;
		const bool accumulator = mad && form == 0x0002a0;
		if (!accumulator && (dst >= 128 || (dst >= 1 && dst <= lastChannel) || Recent(dst)))
			return false;
		inputs = {};
		bool scalar = false, copy = false;
		if (d[0] == 0x80030040 || d[0] == 0x00030048) {
			// The vertex subset has no source modifier or flag write.
			Policy::FloatBroadcast operand;
			if ((p[4] & 7) || (p[11] & 0xf0)
				|| !Policy::DecodeFloatBroadcast(p, operand) || operand.negate
				|| operand.source == dst || !Scalar(operand.source, operand.channel)
				|| (d[0] == 0x00030048 && !(readyAcc & 1)))
				return false;
			if (d[0] == 0x00030048) {
				Merge(accumulators[0]);
				readyAcc &= ~1u;
			}
		} else if (d[0] == 0x80000061 && form == 0x054660 && !d[2]) {
			scalar = true;
		} else if (d[0] == 0x80030061 && form == 0x050220
			&& d[2] == 0x00460105 && !d[3]) {
			copy = true;
		} else if (lastChannel == 4 && d[0] == 0x80030061 && form == 0x050220
			&& (d[2] & ~0xe0u) == 0x204 && !d[3]) {
			if (!Scalar(2, p[8] >> 5))
				return false;
		} else if (mad && (form == 0x0402a0 || accumulator)) {
			if (!Policy::VertexBroadcastMadSources(p)
				|| (!accumulator && (dst == p[9] || dst == p[13] || dst == p[15]))
				|| !Scalar(p[9], p[8] >> 5) || !Scalar(p[13], p[12] >> 5)
				|| !Channel(p[15]))
				return false;
			if (accumulator) {
				if (dst != 32 && dst != 33)
					return false;
				const unsigned bit = 1u << (dst - 32);
				if ((pendingAcc | readyAcc) & bit)
					return false;
				accumulators[dst - 32] = inputs;
				pendingAcc |= bit;
				Record(0);
				return true;
			}
		} else if (mad && form == 0x040aa8) {
			if (d[2] != 0x02022101 || !(readyAcc & 2) || (d[3] & 0x00ff001f) != 0x00040004
				|| dst == p[13] || dst == p[15]
				|| !Scalar(p[13], p[12] >> 5) || !Scalar(p[15], 0))
				return false;
			Merge(accumulators[1]);
			readyAcc &= ~2u;
		} else if (d[0] != 0x00030061 || (form != 0x054220 && form != 0x054660) || d[2])
			return false;
		// A vector broadcast ADD defines lane zero as well. Other
		// masked vector writes cannot supply a later scalar broadcast.
		Record(dst + 1);
		handles.live[dst] = copy;
		registers[dst] = {inputs.pushedDwords, inputs.vertexChannels,
			scalar || d[0] == 0x80030040, !scalar && !copy};
		return true;
	}
};
