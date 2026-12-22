// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12FrameInterpolation.h"
#include "IntelN100Gen12FullscreenEffects.h"
#include "IntelN100Gen12FullscreenVertex.h"

// Additional stage linkage rules. These require the instruction forms,
// resource extents and execution dependencies proved by the frame decoders.
// None of these predicates authorizes a standalone shader.
class IntelN100Gen12LinkedShaderPolicy {
public:
	static bool Indexed(const IntelN100Gen12FrameInterpolation::Report& link,
		const uint8_t* code, size_t bytes)
	{
		// Two perspective planes consume X and Y only. Z/W may be
		// unwritten only because the fragment program has no such read.
		if (!link.indexedDraws || link.missingConsumed || (link.missing & ~0xc00u)
			|| link.enabled != 0xf00 || link.consumed != 0x300
			|| !link.u.UsesComponent(0) || !link.v.UsesComponent(1)
			|| link.pixelPushMask != 2 || link.vertexPushMask != 255
			|| link.vertexChannels != 15 || link.color.binding
			|| link.sample.binding != 2 || link.sample.sampler)
			return false;
		return IndexedVertex(link.payload, code, bytes);
	}

	// Common position and UV formulas for the indexed and tinted paths.
	// The caller separately checks the PS push mask, SBE and sampler.
	static bool IndexedVertex(const IntelN100Gen12VertexArithmetic::Inputs (&payload)[12],
		const uint8_t* code, size_t bytes)
	{
		// Each position and varying has its own vertex channel and
		// offset/scale pair. Header and fixed Z/W have no input reads.
		for (unsigned i = 0; i < 10; ++i) {
			const unsigned channel = (i & 1) + (i >= 8 ? 2 : 0);
			const bool variable = i == 4 || i == 5 || i == 8 || i == 9;
			const auto& input = payload[i];
			if (input.vertexChannels != (variable ? 1u << channel : 0)
				|| input.pushedDwords != (variable ? 5u << ((channel & 1) + (i >= 8 ? 4 : 0)) : 0))
				return false;
		}
		// A union of push masks alone loses MAD operand order. Prove
		// which offset and scale enter each accumulator and direct MAD.
		if (!code || !bytes || bytes % 16)
			return false;
		enum Constant : uint8_t { Other, Zero, One, Two };
		Constant literal[128] = {};
		for (size_t off = 0; off < bytes; off += 16) {
			const auto* p = code + off;
			uint32_t imm;
			memcpy(&imm, p + 12, 4);
			if (p[0] == 0x31) {
				// The first split payload includes the four VUE header
				// dwords, then clip XY, fixed depth zero and W one.
				if (!p[4]) {
					const unsigned base = p[13];
					if (base > 120 || literal[base + 6] != Zero || literal[base + 7] != One)
						return false;
					for (unsigned i = 0; i < 4; ++i) {
						if (literal[base + i] != Zero)
							return false;
					}
				}
				continue;
			}
			if (p[0] == 1 || (p[0] == 0x61 && p[2] == 4))
				continue;
			const bool grf = p[0] != 0x5b || p[6] != 0;
			if (grf) {
				if (p[7] >= 128)
					return false;
				literal[p[7]] = Other;
			}
			if (p[0] == 0x61 && p[5] != 2) {
				if (p[2] == 0 && imm == 0x40000000)
					literal[p[7]] = Two;
				else if (p[2] == 3 && (!imm || imm == 0x3f800000))
					literal[p[7]] = imm ? One : Zero;
			} else if (p[0] == 0x40) {
				if (p[9] != 2 || imm != 0xbf800000 || (p[8] != 0x44 && p[8] != 0x64))
					return false;
			} else if (p[0] == 0x48) {
				if (p[9] != 2 || p[8] != 0x24 || imm != 0x40000000)
					return false;
			} else if (p[0] == 0x5b) {
				if (p[4] == 0xa8) {
					if (p[13] != 2 || p[12] != 4 || p[15] >= 128 || literal[p[15]] != Two)
						return false;
				} else if (p[6] == 0) {
					const bool y = p[7] == 32;
					if (p[9] == 2 || p[13] != 2 || p[12] != (y ? 0x64 : 0x44)
						|| p[15] != (y ? 4 : 3))
						return false;
				} else if (p[15] < 5 || p[15] > 6 || p[9] != 2 || p[13] != 2
					|| p[8] != (p[15] == 5 ? 0x84 : 0xa4) || p[12] != p[8] + 64)
					return false;
			}
		}
		return true;
	}

	static bool Clear(const uint8_t* code, size_t bytes)
	{
		// No push GRFs. Broadcast each flat attribute's constant term
		// once, in any producer order, into the split RGBA payload.
		if (!code || bytes != 5 * 16)
			return false;
		uint32_t w[5][4];
		memcpy(w, code, sizeof(w));
		const auto& send = w[4];
		if (send[0] != 0x00030132 || send[1] != 4
			|| (send[2] & 0xffff00ff) != 0x5800000c
			|| (send[3] & 0xffff00ff) != 0x00c4001c)
			return false;
		const unsigned red = (send[2] >> 8) & 255, gba = (send[3] >> 8) & 255;
		if (red < 112 || red >= 128 || gba < 112 || gba > 125
			|| (red >= gba && red < gba + 3))
			return false;
		unsigned written = 0;
		for (unsigned i = 0; i < 4; ++i) {
			const auto& mov = w[i];
			const unsigned dst = mov[1] >> 24;
			if (mov[0] != 0x00030061 || (mov[1] & 0xffffff) != 0x050660 || mov[3]
				|| (dst != red && (dst < gba || dst >= gba + 3)))
				return false;
			const unsigned channel = dst == red ? 0 : 1 + dst - gba;
			const unsigned reg = 2 + channel / 2, scalar = 3 + 4 * (channel % 2);
			if (mov[2] != ((reg << 8) | (scalar << 5) | 4))
				return false;
			written |= 1u << channel;
		}
		return written == 15;
	}

	static bool PositionIndex(const uint8_t* code, size_t bytes)
	{
		// InspectLinked already bounds the A64 address independently
		// of r7. Additionally prove the signed modulo-three expression
		// feeding that clamp, allowing the allocator to reuse GRFs.
		if (!code || bytes != 27 * 16)
			return false;
		enum Value : uint8_t { Unknown, Base, Vertex, Index, High, Sign, Quotient,
			Product, Remainder, Adjusted, Selected };
		Value value[256] = {};
		value[2] = Base;
		value[4] = Vertex;
		bool zero = false, nonnegative = false;
		for (unsigned i = 0; i < 17; ++i) {
			const auto* p = code + i * 16;
			const auto a = value[p[9]], b = value[p[13]];
			uint32_t imm;
			memcpy(&imm, p + 12, sizeof(imm));
			auto& dest = value[p[7]];
			switch (p[0]) {
				case 0x61:
					dest = Unknown;
					break;
				case 0x40:
					if (p[5] == 0x86 && a == Remainder && imm == 3)
						dest = Adjusted;
					else if (p[11] == 0x16 && a == Index && b == Product) {
						dest = Remainder;
						zero = true;
					} else if (p[5] == 6 && p[11] == 6 && a == Vertex && b == Base)
						dest = Index;
					else if (p[5] == 6 && p[11] == 6 && a == High && b == Sign)
						dest = Quotient;
					else
						return false;
					break;
				case 0x41:
					if (a == Index) {
						IntelN100Gen12FullscreenVertex::SignedMulHigh pair;
						if (!IntelN100Gen12FullscreenVertex::DecodeSignedMulHigh(p, bytes - i * 16, pair)
							|| pair.multiplier != 0x55555556)
							return false;
						value[pair.destination] = High;
						++i;
					} else if (a == Quotient && imm == 0x00030003)
						dest = Product;
					else
						return false;
					break;
				case 0x68:
					if (a != High || imm != 31)
						return false;
					dest = Sign;
					break;
				case 0x70:
					if (!zero || a != Index || imm)
						return false;
					nonnegative = true;
					break;
				case 0x62:
					if (!nonnegative || a != Remainder || b != Adjusted)
						return false;
					dest = Selected;
					break;
				default:
					return false;
			}
		}
		return value[7] == Selected;
	}

	static bool FullscreenPixel(const uint8_t* code, size_t bytes)
	{
		IntelN100Gen12FullscreenEffects::Report report;
		return IntelN100Gen12FullscreenEffects::Inspect(code, bytes, report)
			&& report.push == 0xffe && report.reciprocal == 3 && report.sine == 2
			&& report.sourceWaits == 3 && report.destinationWaits == 6
			&& PixelFlow(code, bytes);
	}

private:
	// Track the two coordinate expressions separately. The instruction
	// decoder has checked all regions, tokens, ordered waits and branches.
	// A union of push reads does not prove e.g. that X uses width.
	static bool PixelFlow(const uint8_t* code, size_t bytes)
	{
		enum Role : uint8_t {
			None, Time, Strength, Width, Height, OriginX, OriginY, Scale,
			Left, Top, SpanX, SpanY, Right, Bottom, InvW, InvH, InvScale,
			X, Y, CenterX, CenterY, LocalX, LocalY, U, V, PhaseX, PhaseY,
			AngleX, AngleY, WaveX, WaveY, OffsetX, OffsetY, DistanceX, DistanceY,
			FalloffX, FalloffY, WeightX, WeightY, WarpedU, WarpedV,
			ScaledU, ScaledV, PixelX, PixelY, UpperX, UpperY, LowerX, LowerY,
			ClampedX, ClampedY, Half, Two
		};
		Role r[34] = {}, literal[2] = {}, before[34] = {};
		const Role push[] = {None, Time, Strength, Width, Height, OriginX,
			OriginY, Scale, Left, Top, SpanX, SpanY};
		auto read = [&](unsigned operand, unsigned reg) {
			if ((operand & 31) == 4) {
				const unsigned sub = operand >> 5;
				if (reg == 3)
					return sub < 2 ? literal[sub] : None;
				if (reg == 4 || (reg == 5 && sub < 4))
					return push[(reg - 4) * 8 + sub];
			}
			return reg < 34 ? r[reg] : None;
		};
		unsigned tests = 0;
		bool branch = false, joined = false;
		for (size_t off = 0; off < bytes; off += 16) {
			const uint8_t* p = code + off;
			const unsigned dst = p[7];
			uint32_t imm;
			memcpy(&imm, p + 12, 4);
			const Role a = read(p[8], p[9]), b = read(p[12], p[13]);
			const Role c = read(p[14], p[15]);
			Role result = None;
			if (p[0] == 1 || (p[0] == 0x40 && p[2] == 4))
				continue;
			if (p[0] == 0x31)
				return joined && r[24] == ClampedX && r[25] == ClampedY;
			if (p[0] == 0x22) {
				if (tests != 31 || joined)
					return false;
				memcpy(before, r, sizeof(r));
				branch = true;
				continue;
			}
			if (p[0] == 0x25) {
				for (unsigned j = 0; j < 34; ++j) {
					if (r[j] == WarpedU && before[j] == U)
						r[j] = U;
					else if (r[j] == WarpedV && before[j] == V)
						r[j] = V;
					else if (r[j] != before[j] || r[j] == U || r[j] == V)
						r[j] = None;
				}
				branch = false;
				joined = true;
				continue;
			}
			if (p[0] == 0x70) {
				if (branch || joined || bool(tests) != bool(p[3]))
					return false;
				if (p[5] == 0x8a && p[11] == 0x3a && !imm && a == Time)
					tests |= 1;
				else if (p[5] == 10 && p[11] == 0x5a && !p[15]) {
					if (a == Left && b == LocalX)
						tests |= 2;
					else if (a == LocalX && b == Right)
						tests |= 4;
					else if (a == Top && b == LocalY)
						tests |= 8;
					else if (a == LocalY && b == Bottom)
						tests |= 16;
					else
						return false;
				} else
					return false;
				continue;
			}
			if (dst >= 34)
				return false;
			if (p[0] == 0x61) {
				if (dst == 3) {
					if (!branch || (p[6] >> 5) > 1 || (imm != 0x3f000000 && imm != 0x40000000))
						return false;
					literal[p[6] >> 5] = imm == 0x3f000000 ? Half : Two;
					continue;
				}
				result = dst == 33 ? X : dst == 32 ? Y : None;
				if (dst < 2)
					continue;
			} else if (p[0] == 0x38) {
				if (!branch && a == Width)
					result = InvW;
				if (!branch && a == Height)
					result = InvH;
				if (joined && a == Scale)
					result = InvScale;
				if (branch && a == AngleX)
					result = WaveX;
				if (branch && a == AngleY)
					result = WaveY;
			} else if (p[0] == 0x40) {
				if (p[5] == 10 && !p[15]) {
					if (a == Left && b == SpanX)
						result = Right;
					if (a == Top && b == SpanY)
						result = Bottom;
				} else if (p[5] == 10 && p[15] == 2) {
					if (a == CenterX && b == OriginX)
						result = LocalX;
					if (a == CenterY && b == OriginY)
						result = LocalY;
				} else if (p[5] == 0x8a && imm == 0x3f000000) {
					if (a == X)
						result = CenterX;
					if (a == Y)
						result = CenterY;
				} else if (p[5] == 0x8a && imm == 0xbf000000) {
					if (a == Width)
						result = UpperX;
					if (a == Height)
						result = UpperY;
				}
			} else if (p[0] == 0x41) {
				if (p[5] == 10 && !p[15]) {
					if (a == LocalX && b == InvW)
						result = U;
					if (a == LocalY && b == InvH)
						result = V;
					if (a == U && b == InvScale)
						result = ScaledU;
					if (a == V && b == InvScale)
						result = ScaledV;
					if (a == ScaledU && b == Width)
						result = PixelX;
					if (a == ScaledV && b == Height)
						result = PixelY;
				} else if (branch && p[5] == 0x8a) {
					// Frequency and amplitude are shader immediates.
					if (a == V)
						result = PhaseX;
					if (a == U)
						result = PhaseY;
					if (a == WaveX)
						result = OffsetX;
					if (a == WaveY)
						result = OffsetY;
				} else if (branch && p[5] == 0xba && imm == 0x40000000) {
					if (a == DistanceX)
						result = FalloffX;
					if (a == DistanceY)
						result = FalloffY;
				}
			} else if (p[0] == 0x5b && branch) {
				if (p[5] == 42 && c == Half) {
					if (a == LocalX && b == Width)
						result = DistanceX;
					if (a == LocalY && b == Height)
						result = DistanceY;
				} else if (p[5] == 10 && b == Time && c == Two) {
					if (a == PhaseX)
						result = AngleX;
					if (a == PhaseY)
						result = AngleY;
				} else if (p[5] == 2 && a == Strength) {
					if (b == FalloffX && c == InvW)
						result = WeightX;
					if (b == FalloffY && c == InvH)
						result = WeightY;
				} else if (p[5] == 10) {
					if (a == U && b == WeightX && c == OffsetX)
						result = WarpedU;
					if (a == V && b == WeightY && c == OffsetY)
						result = WarpedV;
				}
			} else if (p[0] == 0x62 && joined) {
				if (p[5] == 0x8a && p[11] == 0x4a && !imm) {
					if (a == PixelX)
						result = LowerX;
					if (a == PixelY)
						result = LowerY;
				} else if (p[5] == 10 && !p[15] && p[11] == 0x5a) {
					if (a == LowerX && b == UpperX)
						result = ClampedX;
					if (a == LowerY && b == UpperY)
						result = ClampedY;
				}
			}
			if (result == None)
				return false;
			r[dst] = result;
		}
		return false;
	}
};
