// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_FRAGMENT_LIGHTING_POLICY_H
#define INTEL_N100_GEN12_FRAGMENT_LIGHTING_POLICY_H

#include <stddef.h>
#include <stdint.h>

// Gen12 native SIMD8 fragment arithmetic emitted by Mesa for the RM006 light.
// A vector spans one complete direct GRF or thread-local acc0/acc1. A scalar
// broadcast occupies one aligned dword of a direct GRF. The source region
// byte is part of the encoding and must agree with that addressing mode.
class IntelN100Gen12FragmentLightingPolicy {
public:
	static bool Vector(uint8_t operand, uint8_t number)
	{
		return (operand == 5 && number < 128)
			|| (operand == 1 && (number == 0x20 || number == 0x21));
	}

	static bool Scalar(uint8_t operand, uint8_t number)
	{
		return (operand & 31) == 4 && number < 128;
	}

	static bool FloatSource(uint8_t operand, uint8_t number, uint8_t region)
	{
		return (region == 0x46 && Vector(operand, number))
			|| (region == 0 && Scalar(operand, number));
	}

	// mov.eq (8) null:d src<2>:w writes f0.0 for a subsequent predicated
	// select. Eight signed words at stride two fit in a single direct GRF.
	static bool SignFlag(const uint8_t* ins)
	{
		return ins[0] == 0x61 && ins[1] <= 7 && ins[2] == 3 && ins[3] == 0
			&& ins[4] == 0x60 && ins[5] == 5 && ins[6] == 1 && ins[7] == 0
			&& ins[8] == 6 && ins[9] < 128 && ins[10] == 0x56 && ins[11] == 0x10
			&& ins[12] == 0 && ins[13] == 0 && ins[14] == 0 && ins[15] == 0;
	}

	static bool FloatAlu(const uint8_t* ins, bool waited = false)
	{
		// Saturation lives at bit 34 on ALU instructions. For a SEND the
		// same bit is EOT. Only these arithmetic opcodes may enter here.
		if (ins[2] != 3 || (ins[3] != 0 && ins[3] != 0x80))
			return false;
		if (ins[1] > 7 && !waited)
			return false;
		if (ins[0] == 0x5b)
			return Mad(ins);
		if (ins[0] != 0x40 && ins[0] != 0x41 && ins[0] != 0x62)
			return false;

		const bool saturate = ins[4] == 0xa4;
		if ((!saturate && ins[4] != 0xa0) || !Vector(ins[6], ins[7])
			|| !FloatSource(ins[8], ins[9], ins[10]))
			return false;
		if (ins[3] != 0 && (ins[6] != 5 || ins[10] != 0))
			return false;

		if (ins[5] == 0x8a || ins[5] == 0xaa) {
			// F32 literal SRC1 consumes no register or additional storage.
			const uint32_t literal = uint32_t(ins[12]) | uint32_t(ins[13]) << 8
				| uint32_t(ins[14]) << 16 | uint32_t(ins[15]) << 24;
			if (ins[0] == 0x62)
				return (literal == 0x3a83126f || literal == 0x38d1b717
						|| literal == 0xba83126f) && ins[3] == 0 && ins[5] == 0x8a
					&& (ins[11] == 0x4a || (!saturate && ins[11] == 0x5a));
			if (ins[0] == 0x40)
				return literal == 0x3f800000 && ins[3] == 0 && ins[11] == 0x0a
					&& ((saturate && ins[8] == 1) || (!saturate && ins[6] == 1));
			return !saturate && ins[5] == 0x8a && ins[11] == 0x0a;
		}

		return !saturate && ins[3] == 0 && ins[0] != 0x62
			&& (ins[5] == 0x0a || ins[5] == 0x2a) && ins[11] == 0x0a
			&& FloatSource(ins[12], ins[13], ins[14]) && ins[15] == 0;
	}

	// Decode one native SIMD8 F32 unary MATH. The unmasked scalar
	// broadcast and vector LOG use SBID set alone. Other vectors combine
	// SBID set with a nonzero register distance. This describes operands
	// only. Callers must establish register definitions and token lifetime.
	enum Function { kInv = 1, kLog = 2, kExp = 3, kRsq = 5, kSin = 6 };
	struct UnaryMath {
		Function function;
		uint8_t source, channel, destination, token, distance;
		bool broadcast;
	};

	static bool DecodeUnary(const uint8_t* ins, size_t bytes, UnaryMath& out)
	{
		out = {};
		if (!ins || bytes != 16 || ins[0] != 0x38 || ins[2] != 3
			|| ins[4] != 0xa0 || ins[5] != 0x0a || ins[6] != 5 || ins[7] >= 128
			|| ins[9] >= 128 || ins[12] != 1 || ins[13] || ins[14] != 0x46 || ins[15])
			return false;
		const unsigned mode = ins[1] >> 4;
		const bool broadcast = ins[3] == 0x80;
		if (broadcast) {
			if (mode != 4 || !Scalar(ins[8], ins[9]) || ins[10] || ins[11] != 0x1a)
				return false;
		} else {
			if (ins[3] || ins[8] != 5 || ins[10] != 0x46)
				return false;
			if (ins[11] == 0x2a) {
				if (mode != 4)
					return false;
			} else if (mode < 9 || (ins[11] != 0x1a && ins[11] != 0x3a
				&& ins[11] != 0x5a && ins[11] != 0x6a))
				return false;
		}
		out.function = Function(ins[11] >> 4);
		out.source = ins[9];
		out.channel = ins[8] >> 5;
		out.destination = ins[7];
		out.token = ins[1] & 15;
		out.distance = mode == 4 ? 0 : mode & 7;
		out.broadcast = broadcast;
		return true;
	}

	struct Token {
		bool live;
		uint8_t source;
		uint8_t destination;
	};

	struct MathState {
		Token tokens[16];
		unsigned liveCount;
		bool used;
		uint16_t sourcesReleased;

		// A source wait permits overwriting that input. The destination
		// and token remain busy until a destination wait. A consuming
		// instruction may ignore its own validated destination wait only.
		bool CanAccess(unsigned reg, bool write, unsigned ignore = 16) const
		{
			if (reg >= 128)
				return false;
			for (unsigned i = 0; i < 16; ++i) {
				const Token& t = tokens[i];
				if (!t.live || i == ignore)
					continue;
				if (reg == t.destination || (write && reg == t.source
						&& !(sourcesReleased & (1u << i))))
					return false;
			}
			return true;
		}

		bool Issue(const UnaryMath& op)
		{
			if (op.token >= 16 || tokens[op.token].live || !CanAccess(op.source, false)
				|| !CanAccess(op.destination, true))
				return false;
			tokens[op.token] = {true, op.source, op.destination};
			sourcesReleased &= ~(1u << op.token);
			++liveCount;
			used = true;
			return true;
		}

		bool Wait(unsigned control)
		{
			const unsigned index = control & 15;
			const unsigned bit = 1u << index;
			if (!tokens[index].live || !liveCount)
				return false;
			if (control >> 4 == 3 && !(sourcesReleased & bit)) {
				sourcesReleased |= bit;
				return true;
			}
			if (control >> 4 != 2)
				return false;
			sourcesReleased &= ~bit;
			tokens[index].live = false;
			--liveCount;
			return true;
		}
	};

	// INV/RSQ are asynchronous on Gen12. Accept a destination wait on its
	// actual consuming MUL and reject overlapping reads or writes until then.
	// Only fully decoded SIMD8 F32 instructions may overlap a live token.
	static bool TrackMath(const uint8_t* ins, MathState& state, bool& waited)
	{
		waited = false;
		const bool math = ins[0] == 0x38;
		if (!math && state.liveCount == 0)
			return !state.used || (ins[1] & 0xf0) != 0x20;
		uint8_t inputs[3] = {};
		unsigned count = 0;
		uint8_t destination = 0xff;
		const unsigned tokenIndex = ins[1] & 15;
		if (math) {
			// Ordinary lighting tracks only masked vector INV/RSQ.
			UnaryMath op;
			return DecodeUnary(ins, 16, op) && !op.broadcast
				&& (op.function == kInv || op.function == kRsq) && state.Issue(op);
		} else {
			if (!MathWindowOperands(ins, destination, inputs, count))
				return false;
			if ((ins[1] & 0xf0) == 0x20) {
				const Token& t = state.tokens[tokenIndex];
				if (!t.live || ins[0] != 0x41)
					return false;
				for (unsigned j = 0; j < count; ++j)
					waited |= inputs[j] == t.destination;
				if (!waited)
					return false;
			} else if (ins[1] > 7)
				return false;
		}
		const unsigned ignore = waited ? tokenIndex : 16;
		if (destination != 0xff && !state.CanAccess(destination, true, ignore))
			return false;
		for (unsigned j = 0; j < count; ++j) {
			if (!state.CanAccess(inputs[j], false, ignore))
				return false;
		}
		return !waited || state.Wait(ins[1]);
	}

private:
	static bool MathWindowOperands(const uint8_t* ins, uint8_t& destination,
		uint8_t inputs[3], unsigned& count)
	{
		if (ins[2] != 3 || ins[3] != 0)
			return false;
		if (ins[0] == 0x5b) {
			const bool broadcasts = ins[4] == 0xa0 && ins[5] == 2
				&& ins[10] == 2 && ins[11] == 2
				&& Scalar(ins[8], ins[9]) && Scalar(ins[12], ins[13]);
			const bool vectors = ins[4] == 0xa8 && ins[5] == 0x0a
				&& ins[10] == 0x0a && ins[11] == 0x0a && ins[8] == 5
				&& ins[9] < 128 && ins[12] == 5 && ins[13] < 128;
			if ((!broadcasts && !vectors) || ins[6] != 4 || ins[7] >= 128
				|| ins[14] != 5 || ins[15] >= 128)
				return false;
			destination = ins[7];
			inputs[count++] = ins[9];
			inputs[count++] = ins[13];
			inputs[count++] = ins[15];
			return true;
		}
		if (ins[0] != 0x40 && ins[0] != 0x41 && ins[0] != 0x62)
			return false;
		if ((ins[4] != 0xa0 && ins[4] != 0xa4) || !Vector(ins[6], ins[7])
			|| !FloatSource(ins[8], ins[9], ins[10]))
			return false;
		if (ins[6] == 5)
			destination = ins[7];
		if (ins[8] != 1)
			inputs[count++] = ins[9];
		if (ins[5] == 0x8a || ins[5] == 0xaa)
			return true;
		if ((ins[5] != 0x0a && ins[5] != 0x2a)
			|| !FloatSource(ins[12], ins[13], ins[14]))
			return false;
		if (ins[12] != 1)
			inputs[count++] = ins[13];
		return true;
	}

	static bool Mad(const uint8_t* ins)
	{
		if (ins[4] != 0xa0)
			return false;
		if (ins[5] == 0x41 && ins[6] == 4 && ins[7] < 128) {
			// SRC0 is an F16 literal; SRC1/SRC2 are F32. Ternary
			// horizontal stride and vertical-stride fields differ from ADD.
			const unsigned regions = ins[10] & ~0x20;
			if (ins[3] == 0x80)
				return regions == 2 && ins[11] == 2
					&& Scalar(ins[12], ins[13]) && Scalar(ins[14], ins[15]);
			return regions == 0x0a && ins[11] == 0x0a && ins[12] == 5
				&& ins[13] < 128 && ins[14] == 5 && ins[15] < 128;
		}
		// acc:f = scalar:f + acc:f * scalar:f, all sources direct.
		return ins[3] == 0 && ins[5] == 2 && ins[6] == 0
			&& (ins[7] == 0x20 || ins[7] == 0x21) && Scalar(ins[8], ins[9])
			&& ins[10] == 0x0a && ins[11] == 0x0a && ins[12] == 1
			&& (ins[13] == 0x20 || ins[13] == 0x21) && Scalar(ins[14], ins[15]);
	}
};

#endif
