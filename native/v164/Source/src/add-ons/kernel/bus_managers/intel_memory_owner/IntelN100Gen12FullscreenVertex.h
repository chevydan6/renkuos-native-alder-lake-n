// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12ShaderEffectPolicy.h"
#include <stdint.h>
#include <string.h>

// Offline dataflow inspection for a bounded SIMD8 literal read. Assumes
// little-endian Gen12, ordinary active-lane semantics and one ordered pipe.
// No conclusion about the value of the vertex ID or validity of the program.
class IntelN100Gen12FullscreenVertex {
public:
	// Mesa brw_lower_mulh_inst emits a SIMD8 low-word MUL into acc0
	// followed immediately by MACH on the same signed dword source.
	// Decode the pair together. Readiness and reserved GRFs depend on
	// the surrounding program and remain the caller's responsibility.
	struct SignedMulHigh {
		unsigned source, destination;
		int32_t multiplier;
	};

	static bool DecodeSignedMulHigh(const uint8_t* code, size_t bytes, SignedMulHigh& out)
	{
		out = {};
		uint32_t pair[8];
		if (!code || bytes < sizeof(pair))
			return false;
		memcpy(pair, code, sizeof(pair));
		const unsigned source = (pair[2] >> 8) & 255;
		const unsigned destination = pair[5] >> 24;
		if (pair[0] != 0x00030741 || pair[1] != 0x20018660
			|| (pair[2] & 0xffff00ff) != 0x01460005 || source >= 128
			|| pair[4] != 0x00030049 || (pair[5] & 0xffffff) != 0x058662
			|| destination >= 128 || pair[6] != (0x06460005u | (source << 8))
			|| pair[3] != uint32_t(uint16_t(pair[7])) * 0x10001u)
			return false;
		out = {source, destination, int32_t(pair[7])};
		return true;
	}

	struct Effects {
		uint64_t literalBase;
		size_t literalBytes, urbEnd;
	};

	// Inspect the linked literal read and decode the terminal write against
	// this draw's URB allocation. Never export a partial Policy::Analysis
	// for the program, since the A64 read is outside its resource model.
	static bool InspectLinked(const uint8_t* code, size_t bytes, uint64_t base,
		size_t span, size_t entryBytes, Effects& out)
	{
		out = {};
		if (!entryBytes || !Inspect(code, bytes, base, span))
			return false;
		using Policy = IntelN100Gen12ShaderEffectPolicy;
		Policy::Analysis write = {};
		write.stage = Policy::kVertexStage;
		Policy::VertexRawReadState raw = {};
		Policy::VertexHandles handles = {};
		// Inspect proved the intact r1 copy and all eight payload GRFs.
		handles.live[127] = true;
		if (Policy::AnalyzeSend(code + bytes - 16, false, write.stage, true, write,
				handles, raw, false) != Policy::Success || write.urbWriteCount != 1
			|| write.urbEotWriteCount != 1 || write.urbWriteEndBytes != 32
			|| !Policy::FitsVertexUrbEntry(write, entryBytes))
			return false;
		out = {base, 48, write.urbWriteEndBytes};
		return true;
	}

	static bool Inspect(const uint8_t* code, size_t bytes, uint64_t base, size_t span)
	{
		if (!code || bytes != 432 || span < 48 || base % 16
			|| base > (1ULL << 47) - 48 || uint32_t(base) > UINT32_MAX - 47)
			return false;
		uint32_t ins[27][4];
		memcpy(ins, code, sizeof(ins));
		auto matches = [&](unsigned i, uint32_t op, uint32_t dst, uint32_t a, uint32_t b) {
			return ins[i][0] == op && ins[i][1] == dst && ins[i][2] == a && ins[i][3] == b;
		};

		// Unmasked dword broadcasts to r8 and r9. The prefix must be
		// straight-line, with no implicit alternate instruction boundaries.
		if (!matches(1, 0x80030061, 0x08054660, 0, uint32_t(base >> 32))
			|| !matches(2, 0x80030061, 0x09054660, 0, uint32_t(base)))
			return false;
		// Track initialized direct GRFs. System values arrive in r2/r4.
		// The handle in r1 must be copied intact before arithmetic reuses r1.
		// Zero means undefined, one means payload, otherwise instruction
		// index plus two. The three NoMask copies are reserved and never
		// available to prefix arithmetic. Only masked GRFs need tracking.
		uint8_t known[128] = {};
		known[2] = known[4] = 1;
		int readyThrough = -1;
		bool handle = false, flag = false;
		SignedMulHigh pair = {};
		bool accumulator = false;
		for (unsigned i = 0; i < 17; ++i) {
			if (i == 1 || i == 2)
				continue;
			const uint32_t op = ins[i][0], dst = ins[i][1];
			const uint32_t a = ins[i][2], b = ins[i][3];
			const unsigned reg = dst >> 24;
			const uint32_t form = dst & 0xffffff;
			// All permitted prefix operations advance the same Gfx12.0
			// ordered pipe. A distance d waits through instruction i-d.
			// Beyond ten instructions Mesa retires the dependency.
			const unsigned distance = (op >> 8) & 255;
			const int cutoff = int(i) - int(distance ? distance : 11);
			if (cutoff > readyThrough)
				readyThrough = cutoff;
			auto ready = [&](unsigned r) {
				return int(known[r]) - 2 <= readyThrough;
			};
			auto reads = [&](uint32_t src, uint32_t region) {
				const unsigned r = (src >> 8) & 255;
				return (src & 0xffff00ff) == region && r < 128 && known[r] && ready(r);
			};
			if (op == 0x00030741 && dst == 0x20018660) {
				const auto* prefix = reinterpret_cast<const uint8_t*>(ins);
				if (i < 3 || i == 16 || accumulator
					|| !DecodeSignedMulHigh(prefix + 16 * i, sizeof(ins) - 16 * i, pair)
					|| !known[pair.source] || !ready(pair.source))
					return false;
				accumulator = true;
				continue;
			}
			if (op == 0x11030070 && dst == 0x00018660) {
				if (!flag || !reads(a, 0x46460005))
					return false;
				continue;
			}
			// Reserve the header, handle and both broadcast halves. Header
			// writes are zero-valued MOVs, one per SIMD8 output channel.
			if (reg >= 128 || !ready(reg) || reg == 8 || reg == 9 || (reg == 1 && !handle))
				return false;
			if (reg == 127) {
				if (handle || op != 0x80030061 || form != 0x050220 || a != 0x00460105 || b)
					return false;
				handle = true;
				continue;
			}
			if (reg >= 119) {
				if (reg > 122 || op != 0x00030061 || form != 0x054220 || a || b)
					return false;
			} else if (op == 0x00030049 && form == 0x058662) {
				if (!accumulator || reg != pair.destination || !ready(pair.source))
					return false;
				accumulator = false;
			} else if (op == 0x00030168 && form == 0x058220) {
				if (!reads(a, 0x02460005) || b > 31)
					return false;
			} else if (op == 0x00030141 && form == 0x058660) {
				if (!reads(a, 0x05460005) || (b >> 16) != uint16_t(b))
					return false;
			} else if (op == 0x00030240 && form == 0x058660) {
				if (!reads(a, 0x06460005))
					return false;
			} else if ((op == 0x00030040 || op == 0x00030140) && form == 0x050660) {
				if (reads(a, 0x16460005) && reads(b, 0x02460005))
					flag = true;
				else if (!reads(a, 0x06460005) || !reads(b, 0x00460005))
					return false;
			} else if (op == 0x01030162 && form == 0x050220) {
				if (!flag || !reads(a, 0x02460005) || !reads(b, 0x00460005))
					return false;
			} else
				return false;
			known[reg] = uint8_t(i + 2);
		}
		if (accumulator || !handle || !known[7] || !known[119] || !known[120]
			|| !known[121] || !known[122])
			return false;

		// r7 is arbitrary. A 32-bit shift leaves four low bits zero.
		// Unsigned SEL.LT bounds every offset to one of {0,16,32}.
		if (!matches(17, 0x00030169, 0x0a058660, 0x02460705, 4)
			|| !matches(18, 0x00030162, 0x0b058220, 0x52460a05, 32))
			return false;
		// Broadcast low + offset cannot carry. Interleave low and
		// broadcast high dwords at stride two across r13 and r14.
		auto sync = [&](unsigned i) { return matches(i, 0x80000101, 0x00010000, 0, 0); };
		if (!sync(19) || !matches(20, 0x00030040, 0x0c050660, 0x06000904, 0x00460b05)
			|| !matches(21, 0x00030161, 0x0d060220, 0x00340c05, 0)
			|| !sync(22) || !matches(23, 0x00030061, 0x0d260220, 0x00000804, 0))
			return false;
		// A64 XYZW 16 bytes per lane, response r123..126, $0.dst,
		// then URB write with header r127 and data r119..126.
		return matches(24, 0x00039031, 0x7b240000, 0xc1fa0d14, 0x01180000)
			&& matches(25, 0x80042061, 0x20014aa0, 0, 0)
			&& matches(26, 0x00030131, 0x00000004, 0x600e7f0c, 0x02007744);
	}
};
