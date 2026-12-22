// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12ShaderEffectPolicy.h"
#include <stdint.h>
#include <string.h>

// Host diagnostic for a SIMD8 pixel program with one optional arithmetic
// block. The caller establishes r1 pixel coordinates and two pushed GRFs.
// Follow active-lane definitions, explicit token waits and ordered GRF
// and accumulator dependencies. Numerical results and dispatch are separate.
class IntelN100Gen12FullscreenEffects {
public:
	struct Report {
		uint16_t push;
		IntelN100Gen12ShaderEffectPolicy::PixelSample sample;
		unsigned reciprocal, sine, sourceWaits, destinationWaits;
	};

	static bool Inspect(const uint8_t* code, size_t bytes, Report& result)
	{
		result = {};
		if (!code || !bytes || bytes % 16 || bytes > 4096)
			return false;
		IntelN100Gen12FullscreenEffects state{};
		Definitions before{};
		Ordered skipped{};
		size_t join = 0;
		for (size_t offset = 0; offset < bytes; offset += 16) {
			const auto* p = code + offset;
			if (p[0] == 0x22) {
				const uint32_t distance = Word(p + 8);
				if (state.sampled || !state.flag || join || state.Pending() || Word(p) != 0x01030022
					|| Word(p + 4) != 0xc000 || distance != Word(p + 12)
					|| !distance || distance % 16 || distance >= bytes - offset)
					return false;
				join = offset + distance;
				before = state.known;
				state.ordered.Advance();
				skipped = state.ordered;
			} else if (p[0] == 0x25) {
				if (!join || offset != join || state.Pending() || Word(p) != 0x00030025
					|| Word(p + 4) != 0x4000 || Word(p + 8) || Word(p + 12) != 16)
					return false;
				// No ELSE. A register remains available after reconvergence
				// only if both the executing and skipping lanes define it.
				for (unsigned i = 0; i < 130; ++i)
					state.known.vector[i] &= before.vector[i];
				state.known.literal &= before.literal;
				state.known.uniform &= before.uniform;
				state.ordered.Merge(skipped);
				state.ordered.Advance();
				state.flag = false;
				join = 0;
			} else {
				state.ordered.Wait(p[1], p[3] == 0x80);
				if ((join && offset >= join) || !state.Apply(p, join != 0, offset + 16 == bytes))
					return false;
				// SEND and MATH use tokens. SYNC has no ordered destination.
				if (p[0] != 1 && p[0] != 0x31 && p[0] != 0x32 && p[0] != 0x38) {
					if (p[0] == 0x70)
						state.ordered.Advance();
					else if (!state.ordered.Write(p[7], p[3] == 0x80))
						return false;
				}
			}
		}
		if (join || state.Pending() || !state.ended)
			return false;
		result = state.report;
		return true;
	}

private:
	// Gfx12.0 has one ordered pipeline. Mirror the ten-instruction
	// dependency window in Mesa brw_lower_scoreboard.cpp. For this
	// subset the only ordered destinations are r0..31 and acc0..1.
	struct Ages {
		uint8_t age[34]; // zero means ready, otherwise distance to producer

		void Wait(unsigned distance)
		{
			for (auto& value : age) {
				if (value >= distance)
					value = 0;
			}
		}

		void Advance()
		{
			for (auto& value : age) {
				if (value && ++value > 10)
					value = 0;
			}
		}

		void Merge(const Ages& other)
		{
			for (unsigned i = 0; i < sizeof(age); ++i) {
				if (!age[i] || (other.age[i] && other.age[i] < age[i]))
					age[i] = other.age[i];
			}
		}
	};

	struct Ordered {
		Ages masked, unmasked;

		void Wait(unsigned control, bool noMask)
		{
			const unsigned distance = control >= 0x80 ? (control >> 4) & 7
				: control <= 7 ? control : 0;
			if (!distance)
				return;
			masked.Wait(distance);
			// Wa_1407528679 requires an unconditional wait for a
			// producer that executed with channel masking disabled.
			if (noMask)
				unmasked.Wait(distance);
		}

		void Advance()
		{
			masked.Advance();
			unmasked.Advance();
		}

		void Merge(const Ordered& other)
		{
			// Keep the youngest writer of each kind on either path.
			masked.Merge(other.masked);
			unmasked.Merge(other.unmasked);
		}

		bool Ready(unsigned reg) const
		{
			return reg < sizeof(masked.age) && !masked.age[reg] && !unmasked.age[reg];
		}

		bool Write(unsigned reg, bool noMask)
		{
			if (!Ready(reg))
				return false;
			Advance();
			(noMask ? unmasked : masked).age[reg] = 1;
			return true;
		}
	} ordered;

	struct Definitions {
		bool vector[130]; // r0..127, acc0, acc1
		uint8_t literal; // r3 scalar dwords
		uint32_t uniform; // known unmasked broadcasts in r6..31
	};
	Definitions known;
	IntelN100Gen12FragmentLightingPolicy::MathState math;
	bool samplePending, cleared;
	bool flag, coordinates, x, y, sampled, ended;
	Report report;

	static uint32_t Word(const uint8_t* p)
	{
		uint32_t value;
		memcpy(&value, p, 4);
		return value;
	}

	bool Pending() const
	{
		return math.liveCount || samplePending;
	}

	bool Wait(unsigned control)
	{
		if (samplePending) {
			// No ALU work intervenes between the sample and its wait.
			if (control != 0x25)
				return false;
			samplePending = false;
		} else if (!math.Wait(control))
			return false;
		if (control >> 4 == 3)
			++report.sourceWaits;
		else
			++report.destinationWaits;
		return true;
	}

	bool Read(unsigned operand, unsigned reg, bool scalar)
	{
		if (!ordered.Ready(reg))
			return false;
		if (scalar) {
			if ((operand & 31) != 4 || reg >= 32 || !math.CanAccess(reg, false))
				return false;
			const unsigned channel = operand >> 5;
			if (reg == 4 || reg == 5) {
				report.push |= 1u << ((reg - 4) * 8 + channel);
				return true;
			}
			if (reg == 3)
				return known.literal & (1u << channel);
			return known.uniform & (1u << reg);
		}
		if (operand == 1 && (reg == 32 || reg == 33))
			return known.vector[reg + 96];
		return operand == 5 && reg < 128 && known.vector[reg] && math.CanAccess(reg, false);
	}

	bool Write(unsigned operand, unsigned reg, bool uniform = false)
	{
		if (!uniform && operand == 1 && (reg == 32 || reg == 33)) {
			known.vector[reg + 96] = true;
			return true;
		}
		if (operand != 5 || reg < 6 || reg >= 32 || !math.CanAccess(reg, true))
			return false;
		known.vector[reg] = true;
		known.uniform &= ~(1u << reg);
		if (uniform)
			known.uniform |= 1u << reg;
		return true;
	}

	bool Math(const uint8_t* p, bool branch)
	{
		using Lighting = IntelN100Gen12FragmentLightingPolicy;
		Lighting::UnaryMath op;
		if (!Lighting::DecodeUnary(p, 16, op))
			return false;
		if (op.broadcast) {
			if (branch || op.function != Lighting::kInv || op.source != 4
				|| !Read(4 + 32 * op.channel, op.source, true))
				return false;
			++report.reciprocal;
		} else {
			if (op.function != Lighting::kSin || op.distance != 5 || !Read(5, op.source, false))
				return false;
			++report.sine;
		}
		return op.source != op.destination && ordered.Ready(op.destination)
			&& Write(5, op.destination, op.broadcast)
			&& math.Issue(op);
	}

	bool Mad(const uint8_t* p)
	{
		if (p[3] || p[1] > 7 || (p[6] != 0 && p[6] != 4))
			return false;
		const bool scalar0 = p[4] == 0xa0;
		const bool scalar1 = p[10] == 2;
		const bool scalar2 = (p[14] & 31) == 4;
		if ((!scalar0 && p[4] != 0xa8) || (scalar0 ? p[5] != 2 : p[5] != 10 && p[5] != 42)
			|| (!scalar1 && p[10] != 10) || p[11] != p[10])
			return false;
		return Read(p[8], p[9], scalar0) && Read(p[12], p[13], scalar1)
			&& Read(p[14], p[15], scalar2) && Write(p[6] + 1, p[7]);
	}

	bool Alu(const uint8_t* p, bool branch)
	{
		if (p[2] != 3)
			return false;
		if (p[0] == 0x5b)
			return Mad(p);
		if (p[0] == 0x70) {
			if ((p[3] != 0 && p[3] != 1 && p[3] != 0x81) || (p[3] && !flag)
				|| (p[3] == 0x81 && (branch || p[10] || p[5] != 0x8a))
				|| p[6] != 1 || p[7] || (p[11] != 0x5a && p[11] != 0x3a))
				return false;
			flag = true;
		} else if (p[0] == 0x62) {
			if (p[3] || (p[11] != 0x4a && p[11] != 0x5a))
				return false;
			// SEL tests its operands without writing f0.
		} else if ((p[0] != 0x40 && p[0] != 0x41) || p[11] != 10
			|| (p[3] && (p[3] != 0x80 || branch || p[10])))
			return false;
		if (p[4] != 0xa0 || (p[10] && p[10] != 0x46) || !Read(p[8], p[9], !p[10]))
			return false;
		if (p[5] == 10) {
			if ((p[14] && p[14] != 0x46) || (p[15] && p[15] != 2)
				|| (p[3] == 0x80 && p[14]) || !Read(p[12], p[13], !p[14]))
				return false;
		} else if (p[5] != 0x8a && p[5] != 0xba)
			return false;
		return p[0] == 0x70 || Write(p[6], p[7], p[3] == 0x80);
	}

	bool Apply(const uint8_t* p, bool branch, bool final)
	{
		const uint32_t a = Word(p), b = Word(p + 4), c = Word(p + 8), d = Word(p + 12);
		if (final) {
			ended = sampled && cleared && !Pending() && !branch && a == 0x00030132
				&& b == 4 && c == 0x58007c24 && d == 0x00c40000;
			return ended;
		}
		if (p[0] == 0x31) {
			// Split payload r24:r25. Only a wait and accumulator reset
			// may follow before EOT, so neither input can be clobbered.
			using Policy = IntelN100Gen12ShaderEffectPolicy;
			Policy::PixelSample sample;
			if (sampled || Pending() || branch
				|| Policy::DecodePixelSample(p, 16, sample) != Policy::Success
				|| sample.binding != 2 || sample.sampler || sample.distance != 1 || sample.token != 5
				|| sample.u != 24 || sample.v != 25 || sample.response != 124
				|| !known.vector[sample.u] || !known.vector[sample.v]
				|| !ordered.Ready(sample.u) || !ordered.Ready(sample.v))
				return false;
			report.sample = sample;
			sampled = samplePending = true;
			return true;
		}
		if (sampled) {
			// The sample response must be ready before clearing both
			// accumulator halves. Only the terminal write may follow.
			if (samplePending)
				return a == 0x80002501 && b == 0x10000 && !c && !d && Wait(p[1]);
			if (cleared || Pending() || a != 0x80040161 || b != 0x20014aa0 || c || d)
				return false;
			cleared = true;
			return true;
		}
		if (p[0] == 1)
			return p[2] == 0 && p[3] == 0x80 && b == 0x10000 && !c && !d
				&& (p[1] <= 7 || ((p[1] >> 4 == 2 || p[1] >> 4 == 3) && Wait(p[1])));
		if (p[0] == 0x38)
			return Math(p, branch);
		if (p[1] > 7) {
			const unsigned id = p[1] & 15;
			if (p[1] >> 4 == 2) {
				if (p[0] != 0x41 || p[8] != 5 || p[9] != math.tokens[id].destination)
					return false;
			} else if (p[1] >> 4 != 3 || p[0] != 0x40 || p[9] != math.tokens[id].source)
				return false;
			if (!Wait(p[1]))
				return false;
		}
		if (a == 0x80040040 && b == 0x02058110 && c == 0x04140144 && d == 0x11001010) {
			if (coordinates || branch)
				return false;
			coordinates = true;
			return true;
		}
		if (p[0] != 0x61)
			return Alu(p, branch);
		if (a == 0x80000061 && (b == 0x03054660 || b == 0x03254660) && !c) {
			known.literal |= 1u << (p[6] >> 5);
			return true;
		}
		if (!coordinates || branch || d || !ordered.Ready(p[9]))
			return false;
		if (a == 0x00030061 && b == 0x00050110 && c == 0x00440205) {
			x = true;
			return true;
		}
		if (a == 0x00030061 && b == 0x01050110 && c == 0x00440245) {
			y = true;
			return true;
		}
		return a == 0x00030261 && ((x && b == 0x210101a0 && c == 0x00460005 && Write(1, 33))
			|| (y && b == 0x200101a0 && c == 0x00460105 && Write(1, 32)));
	}
};
