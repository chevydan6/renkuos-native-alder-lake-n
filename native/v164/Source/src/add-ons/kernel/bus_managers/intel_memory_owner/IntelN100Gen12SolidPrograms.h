// SPDX-License-Identifier: MIT
#pragma once

#include "IntelN100Gen12VertexArithmetic.h"

// SIMD8 indexed solid rectangle. The caller proves a two-channel float
// vertex input, one pushed GRF and an identity-routed perspective vec4.
// No sampler, PS push data or other memory operands are used.
class IntelN100Gen12SolidPrograms {
public:
	static bool Vertex(const uint8_t* code, size_t bytes, size_t entryBytes)
	{
		using Vertex = IntelN100Gen12VertexArithmetic;
		Vertex::Effects effects;
		if (!Vertex::InspectSolid(code, bytes, entryBytes, effects)
			|| effects.missingPayload || effects.vertexChannels != 3 || effects.pushedDwords != 255)
			return false;

		// The common scanner established operand types, register bounds,
		// accumulator dependencies, live URB handles and split SEND ranges.
		// Now track the actual expressions, not just unions of input masks.
		enum Value : uint8_t {
			Unknown, Zero, One, Two, BiasX, BiasY, ClipX, ClipY, Red, Green, Blue, Alpha
		};
		Value reg[128] = {};
		for (size_t i = 0; i < bytes; i += 16) {
			const uint8_t* p = code + i;
			uint32_t imm;
			memcpy(&imm, p + 12, sizeof(imm));
			unsigned dst = p[7];
			if (p[0] == 0x31) {
				const Value* payload = reg + p[13];
				if (p[4]) {
					for (unsigned c = 0; c < 4; ++c) {
						if (payload[c] != Red + c)
							return false;
					}
				} else {
					for (unsigned c = 0; c < 4; ++c) {
						if (payload[c] != Zero)
							return false;
					}
					if (payload[4] != ClipX || payload[5] != ClipY
						|| payload[6] != Zero || payload[7] != One)
						return false;
				}
			} else if (p[0] == 0x61 && p[2] != 4) {
				if (p[5] == 2) {
					// The only other register MOV copies r1's handle vector.
					reg[dst] = Unknown;
					if (p[9] == 2) {
						if ((p[8] >> 5) < 4)
							return false;
						reg[dst] = Value(Red + (p[8] >> 5) - 4);
					}
				} else if (p[2] == 0 && imm == 0x40000000)
					reg[dst] = Two;
				else if (p[2] == 3 && (imm == 0 || imm == 0x3f800000))
					reg[dst] = imm ? One : Zero;
				else
					return false;
			} else if (p[0] == 0x40) {
				if (p[9] != 2 || (p[8] != 0x44 && p[8] != 0x64) || imm != 0xbf800000)
					return false;
				reg[dst] = p[8] == 0x44 ? BiasX : BiasY;
			} else if (p[0] == 0x5b && !p[6]) {
				// acc = (scale - 1) + scale * vertex
				const bool y = dst == 32;
				if (p[8] != 4 || p[9] >= 128 || reg[p[9]] != (y ? BiasY : BiasX)
					|| p[13] != 2 || p[12] != (y ? 0x64 : 0x44) || p[15] != (y ? 4 : 3))
					return false;
			} else if (p[0] == 0x5b) {
				// Final X MAD consumes acc1. Y MAC consumes acc0.
				if (p[4] != 0xa8 || p[13] != 2 || p[12] != 4
					|| p[15] >= 128 || reg[p[15]] != Two)
					return false;
				reg[dst] = ClipX;
			} else if (p[0] == 0x48) {
				if (p[9] != 2 || p[8] != 0x24 || imm != 0x40000000)
					return false;
				reg[dst] = ClipY;
			}
		}
		return true;
	}

	static bool Pixel(const uint8_t* code, size_t bytes)
	{
		using P = IntelN100Gen12ShaderEffectPolicy;
		P::Analysis effects;
		size_t exact;
		uint32_t ins[10][4];
		if (!code || bytes != sizeof(ins) || P::FindProgramSpan(code, bytes, P::kFragmentStage,
				effects, exact) != P::Success || exact != bytes || effects.samplerSendCount
			|| effects.renderTargetWriteCount != 1 || effects.renderTargetBindingMask != 1)
			return false;
		memcpy(ins, code, bytes);
		auto form = [&](unsigned i, uint32_t op, uint32_t dst, uint32_t a, uint32_t b) {
			return ins[i][0] == op && ins[i][1] == dst && ins[i][2] == a && ins[i][3] == b;
		};
		// Perspective deltas in r2,r3. With no PS push GRF the four
		// planes start at r4; each occupies half a register. First form
		// origin + dY * r3, then add dX * r2, in RGBA order.
		for (unsigned c = 0; c < 4; ++c) {
			const uint32_t base = 0x0404 + c * 128;
			const uint32_t temp = c < 2 ? (c << 24) | 0x0402a0
				: ((35 - c) << 24) | 0x0002a0;
			if (!form(c, 0x0003005b, temp, 0x02020000 + base + 96, 0x03050000 + base + 32))
				return false;
			if (c == 3) {
				// MAC implicitly reads acc0.
				if (!form(7, 0x00030048, 0x7f050aa0, 0x0a000000 + base, 0x00460205))
					return false;
			} else {
				const uint32_t src = c < 2 ? (c << 8) | 5 : 0x2101;
				const uint32_t wait = c < 2 ? 4 : 3;
				if (!form(4 + c, 0x0003005b | (wait << 8), 0x7c040aa8 + (c << 24),
						0x02020000 | src, 0x02050000 + base))
					return false;
			}
		}
		// Ordered accumulator clear and unpredicated SIMD8 RT0 EOT,
		// consuming the four channel vectors just defined in r124..127.
		return form(8, 0x80040161, 0x20014aa0, 0, 0)
			&& form(9, 0x00030132, 4, 0x58007c24, 0x00c40000);
	}
};
