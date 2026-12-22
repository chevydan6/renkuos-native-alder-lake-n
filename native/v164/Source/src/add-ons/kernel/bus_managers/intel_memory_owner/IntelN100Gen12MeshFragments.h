// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12LinkedShaderPolicy.h"
#include "IntelN100Gen12ModelEffects.h"

// Offline inspection of scheduled SIMD8 fragments only. Does not establish
// dispatch, VS/SBE coefficient linkage, push sources, image contents, depth,
// sampler modes or ownership. Binding array index is the sampler number.
// pushMask counts scalar dwords relative to the first pushed GRF (r4).
class IntelN100Gen12MeshFragments {
	using P = IntelN100Gen12ShaderEffectPolicy;
	using Linked = IntelN100Gen12LinkedShaderPolicy;
public:
	enum Kind { Unknown, Clear, Basic, Sky, Tinted, Colored, Model, Lightmap, Warp, Postprocess, Point };
	struct Report {
		Kind kind;
		unsigned pushMask, samplerCount;
		unsigned binding[2];
	};

	static bool Inspect(const uint8_t* code, size_t bytes, Report& out)
	{
		out = {};
		size_t end;
		if (!code || !bytes || bytes % 16 || bytes > P::kMaxInstructionCount * 16
			|| P::LocateProgramEnd(code, bytes, P::kFragmentStage, end) != P::Success
			|| end != bytes)
			return false;
		IntelN100Gen12ModelEffects::Report model;
		if (Linked::Clear(code, bytes))
			out = {Clear, 0, 0, {}};
		else if (IntelN100Gen12ModelEffects::Inspect(code, bytes, model))
			out = {Model, 0, 1, {model.conditional.binding}};
		else if (Linked::FullscreenPixel(code, bytes))
			out = {Warp, 0xffe, 1, {2}};
		else {
			IntelN100Gen12MeshFragments decoder{};
			decoder.code = code;
			decoder.count = bytes / 16;
			switch (decoder.count) {
				case 23:
					if (!decoder.Light())
						return false;
					out = {Lightmap, 0, 2, {3, 4}};
					break;
				case 26:
					if (!decoder.Sprite())
						return false;
					out = {Point, 0, 0, {}};
					break;
				case 27: {
					const Kind kind = decoder.Quad();
					if (!kind)
						return false;
					out = {kind, kind == Tinted ? 0x72u : 2u, 1, {2}};
					break;
				}
				case 37:
					if (!decoder.VertexColor())
						return false;
					out = {Colored, 2, 1, {2}};
					break;
				case 35:
					if (!decoder.Post())
						return false;
					out = {Postprocess, 0x7e, 1, {2}};
					break;
				default:
					return false;
			}
		}
		return true;
	}

private:
	const uint8_t* code;
	unsigned count;
	uint8_t tokens[8];
	unsigned allocated;

	// Fixed ordered distances. SBIDs may be renamed, but simultaneous
	// operations must never alias and all waits use their producer's ID.
	bool Issue(unsigned i, unsigned role)
	{
		const unsigned id = code[16 * i + 1] & 15;
		if (allocated & (1u << id))
			return false;
		allocated |= 1u << id;
		tokens[role] = uint8_t(id);
		return true;
	}

	bool Op(unsigned i, uint32_t a, uint32_t b, uint32_t c, uint32_t d) const
	{
		uint32_t w[4];
		if (i >= count)
			return false;
		memcpy(w, code + 16 * i, sizeof(w));
		return w[0] == a && w[1] == b && w[2] == c && w[3] == d;
	}

	// Direct GRFs 0..127, or acc0/acc1 represented by 128 and 129.
	static unsigned Vec(unsigned reg) { return reg < 128 ? reg * 256 + 5 : (reg - 96) * 256 + 1; }
	static unsigned Dst(unsigned reg) { return Vec(reg) << 16; }
	static unsigned Tri(unsigned reg) { return (Vec(reg) - 1) << 16; }
	static unsigned Wait(unsigned roleToken, unsigned distance = 0)
	{
		return ((distance ? 0x80 + distance * 16 : 0x20) | roleToken) << 8;
	}

	// Each interpolated scalar occupies a half-GRF. First compute
	// origin + dy*r3, then accumulate dx*r2 via MAD or implicit MAC.
	bool Origin(unsigned i, unsigned tmp, unsigned base) const
	{
		return Op(i, 0x3005b, Tri(tmp) | 0x02a0, 0x02020060 + base, 0x03050020 + base);
	}
	bool Plane(unsigned i, unsigned dst, unsigned tmp, unsigned base, unsigned distance) const
	{
		if (tmp == 128)
			return Op(i, 0x30048, Dst(dst) | 0x0aa0, 0x0a000000 | base, 0x00460205);
		return Op(i, 0x3005b | (distance << 8), Tri(dst) | 0x0aa8,
			0x02020000 | Vec(tmp), 0x02050000 | base);
	}

	bool Sample(unsigned i, unsigned id, unsigned distance, unsigned u, unsigned v,
		unsigned response, unsigned bti, bool pixel = false)
	{
		if (!Issue(i, id))
			return false;
		const unsigned sb = distance ? 0x80 + distance * 16 : 0x40;
		return Op(i, 0x30031 | ((sb | tokens[id]) << 8), 0x240000 | (response << 24),
			0x2000000c | (u << 8) | (bti << 17) | (id << 25),
			(pixel ? 0xe0000cu : 0x80000cu) | (v << 8));
	}

	bool End(unsigned i, unsigned distance, bool masked) const
	{
		return i + 2 == count && Op(i, 0x80040061 | (distance << 8), 0x20014aa0, 0, 0)
			&& Op(i + 1, masked ? 0x01830132 : 0x00030132, 4, 0x58007c24, 0xc40000);
	}

	// SIMD8 point sprite. Start with the dispatch mask, interpolate
	// generated XY from r4, then discard lanes outside the unit circle.
	// Only the two HALTs can change control flow. Both target sync.allwr.
	bool Sprite() const
	{
		if (!Op(0, 0x80000061, 0x31010110, 0x1e4, 0)
			|| !Origin(1, 129, 0x404) || !Origin(2, 128, 0x484)
			|| !Op(3, 0x80000061, Dst(11) | 0x4660, 0, 0x40000000)
			|| !Plane(4, 129, 129, 0x404, 2) || !Plane(5, 128, 128, 0x484, 0)
			|| !Op(6, 0x80000101, 0x10000, 0, 0))
			return false;
		for (unsigned c = 0; c < 2; ++c) {
			if (!Op(7+c, 0x3005b, Tri(c) | 0x41a0, 0x0a0abc00, 0x0b040000 | Vec(128+c)))
				return false;
		}
		if (!Op(9, 0x30241, Dst(128) | 0xaa0, 0x0a460005, 0x00460005)
			|| !Op(10, 0x30248, Dst(128) | 0xaa0, 0x0a460105, 0x00460105)
			|| !Op(11, 0x30170, Dst(4) | 0x8aa0, 0x3a462001, 0x3f800000)
			|| !Op(12, 0x01830170, 0x18660, 0x16460405, 0)
			|| !Op(13, 0x1683002a, 0xc000, 10*16, 10*16))
			return false;
		// Attribute one supplies RGBA in r6:r7. Split RT0 payload
		// uses r127 for red and r124..126 for the remaining channels.
		const unsigned tmp[] = {5, 8, 9, 10};
		for (unsigned c = 0; c < 4; ++c) {
			const unsigned base = 0x604 + 128*c;
			if (!Origin(14+c, tmp[c], base)
				|| !Plane(18+c, c ? 123+c : 127, tmp[c], base, 4))
				return false;
		}
		return Op(22, 0x3002a, 0xc000, 16, 16)
			&& Op(23, 0x30001, 0x10000, 0x30000000, 0)
			&& Op(24, 0x80040161, 0x20014aa0, 0, 0)
			&& Op(25, 0x01830132, 4, 0x58007f0c, 0xc47c1c);
	}

	bool Light()
	{
		P::Analysis a;
		if (P::Analyze(code, count * 16, a) != P::Success || a.samplerSendCount != 2
			|| a.samplerIndexMaskByBindingTable[3] != 1 || a.samplerIndexMaskByBindingTable[4] != 2
			|| a.renderTargetWriteCount != 1 || a.renderTargetBindingMask != 1)
			return false;
		const unsigned tmp[] = {0, 5, 9, 129, 128};
		const unsigned dst[] = {1, 7, 12, 22, 17};
		const unsigned plane[] = {0x404, 0x484, 0x604, 0x684, 0x804};
		for (unsigned c = 0; c < 5; ++c) {
			if (!Origin(c, tmp[c], plane[c])
				|| !Plane(5+c, dst[c], tmp[c], plane[c], c < 3 ? 5 : 4))
				return false;
		}
		// r17 is the viewLightmaps factor. r64 is one minus the factor.
		if (!Sample(10, 0, 1, 1, 7, 8, 3)
			|| !Op(11, 0x30140, Dst(64) | 0xaaa0, 0x0a461105, 0x3f800000)
			|| !Sample(12, 1, 3, 12, 22, 13, 4))
			return false;
		for (unsigned c = 0; c < 4; ++c) {
			const unsigned temp = c == 3 ? 128 : 19+c;
			const unsigned wait0 = c ? 0 : Wait(tokens[0], 1);
			const unsigned wait1 = c ? 0x400 : Wait(tokens[1], 4);
			const unsigned light = Vec(13+c);
			if (!Op(13+c, 0x3005b | wait0, Tri(temp) | 0xaa8, 0x0a0a1105,
					(Vec(8+c) << 16) | Vec(64))
				|| !Op(17+c, 0x30041 | wait1, Dst(124+c) | 0xaa0,
					0x0a460000 | (c == 3 ? Vec(temp) : light),
					0x00460000 | (c == 3 ? light : Vec(temp))))
				return false;
		}
		return End(21, 1, false);
	}

	// RGB pow via three LOG2, scalar multipliers and three EXP2 operations.
	// LOG2 with a distance is used where the RGB inputs were just written.
	bool Gamma(unsigned log, unsigned mul, unsigned exp, unsigned input,
		unsigned work, unsigned stride, unsigned output, unsigned push, unsigned distance)
	{
		for (unsigned c = 0; c < 3; ++c) {
			const unsigned tmp = work + c * stride;
			const unsigned sb = distance ? 0x80 + (distance-c) * 16 : 0x40;
			if (!Issue(log+c, 1+c)
				|| !Op(log+c, 0x30038 | ((sb | tokens[1+c]) << 8), Dst(tmp) | 0xaa0,
					0x2a460000 | Vec(input + (stride == 3 ? 3*c : c)), 0x460001)
				|| !Op(mul+c, 0x30041 | Wait(tokens[1+c]), Dst(tmp+1) | 0xaa0,
					0x0a460000 | Vec(tmp), push)
				|| !Issue(exp+c, 4+c)
				|| !Op(exp+c, 0x30038 | Wait(tokens[4+c], 3-c), Dst(output+c) | 0xaa0,
					0x3a460000 | Vec(tmp+1), 0x460001))
				return false;
		}
		return true;
	}

	bool Sync(unsigned start) const
	{
		for (unsigned c = 0; c < 3; ++c) {
			if (!Op(start+c, 0x80000001 | Wait(tokens[4+c]), 0x10000, 0, 0))
				return false;
		}
		return true;
	}

	Kind Quad()
	{
		P::AlphaDiscard discard;
		const bool tint = code[6*16+9] == 15;
		const unsigned join = tint ? 24 : 21;
		const unsigned u = tint ? 15 : 12;
		if (P::InspectAlphaDiscard(code, count*16, 6, join, discard) != P::Success
			|| (discard.reference != 0x3f2a7efa && (tint || discard.reference))
			|| !Origin(1, 129, 0x504) || !Origin(2, 128, 0x584)
			|| !Plane(3, u, 129, 0x504, 1) || !Plane(4, u+1, 128, 0x584, 0)
			|| !Op(5, 0x80000101, 0x10000, 0, 0)
			|| !Sample(6, 0, 0, u, u+1, 0, 2)
			|| !Op(13, 0x30061, Dst(127) | 0x220, 0x460305, 0)
			|| !Gamma(10, 14, 17, 0, 6, 2, tint ? 12 : 124, 0x424, 0)
			|| !End(25, tint ? 1 : 4, true))
			return Unknown;
		if (!tint)
			return !Sync(22) ? Unknown : discard.reference ? Basic : Sky;
		for (unsigned c = 0; c < 3; ++c) {
			if (!Op(20+c, 0x30041 | Wait(tokens[4+c]), Dst(124+c) | 0xaa0,
					0x0a460000 | Vec(12+c), 0x484 + c*32))
				return Unknown;
		}
		return Tinted;
	}

	bool VertexColor()
	{
		// The discard comparison uses texture alpha times interpolated
		// vertex alpha, so the simpler Quad discard helper cannot apply.
		if (!Op(0, 0x80000061, 0x31010110, 0x1e4, 0)
			|| !Origin(1, 0, 0x504) || !Origin(2, 6, 0x584) || !Origin(3, 128, 0x884)
			|| !Plane(4, 1, 0, 0x504, 3) || !Plane(5, 9, 6, 0x584, 3)
			|| !Plane(6, 128, 128, 0x884, 0) || !Sample(7, 0, 2, 1, 9, 10, 2)
			|| !Op(8, 0x30041 | Wait(tokens[0], 1), Dst(127) | 0xaa0, 0xa462001, 0x460d05)
			|| !Op(9, 0x30170, Dst(21) | 0x8aa0, 0x5a467f05, 0)
			|| !Op(10, 0x01830170, 0x18660, 0x16461505, 0)
			|| !Op(11, 0x1683002a, 0xc000, (31-11)*16, (31-11)*16))
			return false;
		for (unsigned c = 0; c < 3; ++c) {
			const unsigned tmp = c == 2 ? 129 : 14+c*2;
			const unsigned color = c == 2 ? 129 : tmp+1;
			const unsigned base = 0x704+c*128;
			if (!Origin(12+c, tmp, base) || !Plane(15+c, color, tmp, base, 3)
				|| !Op(18+c, 0x30341, Dst(18+c) | 0xaa0,
					0x0a460000 | (c == 2 ? Vec(color) : Vec(10+c)),
					0x00460000 | (c == 2 ? Vec(10+c) : Vec(color))))
				return false;
		}
		return Gamma(21, 24, 27, 18, 22, 2, 124, 0x424, 3)
			&& Op(30, 0x3002a, 0xc000, 16, 16)
			&& Op(31, 0x30001, 0x10000, 0x30000000, 0)
			&& Sync(32) && End(35, 4, true);
	}

	bool Post()
	{
		P::PixelSample s;
		if (!Origin(0, 129, 0x504) || !Origin(1, 128, 0x584)
			|| !Op(2, 0x80430070, Dst(1) | 0x8aa0, 0x3a000424, 0)
			|| !Op(3, 0x80000101, 0x10000, 0, 0)
			|| !Op(4, 0x30061, 0x10660, 0x20000104, 0)
			|| !Plane(5, 129, 129, 0x504, 3) || !Plane(6, 128, 128, 0x584, 0)
			|| !Op(7, 0x3015b, Tri(15) | 0x2a0, 0xa0a04c4, 0x04842001)
			|| !Op(8, 0x3005b, Tri(14) | 0x2a0, 0xa0a04a4, 0x04642101)
			|| P::DecodePixelSample(code+9*16, 16, s) != P::Success
			|| !Sample(9, 0, 1, 14, 15, 0, 2, true)
			|| !Op(10, 0x01030022, 0xc000, (29-10)*16, (25-10)*16)
			|| !Op(14, 0x30061, Dst(127) | 0x4220, 0, 0x3f800000)
			|| !Gamma(15, 18, 21, 5, 6, 3, 124, 0x444, 4)
			|| !Op(24, 0x30024, 0xc000, (29-24)*16, (29-24)*16)
			|| !Op(25, 0x30061 | Wait(tokens[0], 5), Dst(127) | 0x220, 0x460305, 0))
			return false;
		// Both arms wait on the same sample. The else moves also wait
		// for any conflicting EXP destinations before the final join.
		for (unsigned c = 0; c < 3; ++c) {
			if (!Op(11+c, 0x30041 | (c ? 0 : Wait(tokens[0])), Dst(5+3*c) | 0x8aa0,
					0x0a460000 | Vec(c), 0x3fc00000)
				|| !Op(26+c, 0x30061 | Wait(tokens[4+c]), Dst(124+c) | 0x220,
					0x00460000 | Vec(c), 0))
				return false;
		}
		return Op(29, 0x30025, 0x4000, 0, 16) && Sync(30) && End(33, 2, false);
	}
};
