// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12LinkedShaderPolicy.h"

// Offline analysis of SIMD8 outputs only. Caller establishes the dispatch,
// r1 URB handle, push slots, VF layout, SBE/PS consumption and allocation.
// No authorization to execute or to follow any pointer from these bytes.
class IntelN100Gen12MeshVertices {
	using Policy = IntelN100Gen12ShaderEffectPolicy;
	using Link = IntelN100Gen12LinkedShaderPolicy;
	using Full = IntelN100Gen12FullscreenVertex;
	using Arithmetic = IntelN100Gen12VertexArithmetic;
public:
	enum Kind { Unknown, Quad, Colored, Model, Lightmap, Sky, Warp, Postprocess, Point };
	struct Report {
		Kind kind;
		// Byte counts include padding. Channel bits are relative to the
		// first vertex input, defined bits to VUE dword 0, push bits to r2.
		unsigned slot2Bytes, slot3Bytes, vertexChannels, urbBytes, defined;
		uint64_t pushMask;
	};

	static bool Inspect(const uint8_t* code, size_t bytes, size_t entryBytes,
		uint64_t positionBase, Report& out)
	{
		out = {};
		size_t end;
		if (!entryBytes || !code || Policy::LocateProgramEnd(code, bytes,
				Policy::kVertexStage, end) != Policy::Success)
			return false;
		Report r = {};
		if (end != bytes) {
			Full::Effects effects;
			// The A64 literal is part of the immutable snapshot. Caller
			// computes its expected address, never from an untrusted MOV.
			const uint8_t pad[16] = {};
			if (end != 432 || bytes != 496 || !positionBase
				|| memcmp(code + end, pad, 16) || !Link::PositionIndex(code, end)
				|| !Full::InspectLinked(code, end, positionBase, 48, entryBytes, effects))
				return false;
			r = {Warp, 0, 0, 0, 32, 0xff, 0};
		} else {
			IntelN100Gen12MeshVertices d{};
			d.code = code;
			d.n = unsigned(bytes / 16);
			switch (d.n) {
				case 21: {
					Arithmetic::Effects e;
					size_t exact;
					if (!Arithmetic::FindSpan(code, bytes, entryBytes, e, exact)
						|| exact != bytes || e.missingPayload != 0xc00
						|| e.pushedDwords != 255 || e.vertexChannels != 15)
						return false;
					r = {Quad, 0, 32, 15, 48, 0x3ff, 255};
					break;
				}
				case 20:
					if (!d.Post())
						return false;
					r = {Postprocess, 0, 0, 0, 48, 0x3ff, 0};
					break;
				case 34:
					if (!d.Sprite())
						return false;
					r = {Point, 64, 32, 127, 48, 0xfff, 0x7fffff};
					break;
				case 27:
					if (!d.Color())
						return false;
					r = {Colored, 64, 32, 31, 64, 0xf3ff, 0xfffff};
					break;
				case 112:
					if (!d.WarpedUV())
						return false;
					r = {Colored, 64, 96, 31, 64, 0xf3ff, (UINT64_C(1) << 38) - 1};
					break;
				case 96:
					if (!d.Transform(Sky))
						return false;
					r = {Sky, 64, 64, 31, 48, 0x3ff, 0xffffffff};
					break;
				case 101:
					if (!d.Transform(Lightmap))
						return false;
					r = {Lightmap, 64, 96, 127, 80, 0x133ff, UINT64_C(0x1ffffffff)};
					break;
				case 103:
					if (!d.Transform(Model))
						return false;
					r = {Model, 64, 96, 511, 80, 0x13fff, UINT64_C(0x1ffffffff)};
					break;
				default:
					return false;
			}
		}
		if (entryBytes < r.urbBytes)
			return false;
		out = r;
		return true;
	}

private:
	const uint8_t* code;
	unsigned n;

	bool Op(unsigned i, uint32_t a, uint32_t b, uint32_t c, uint32_t d) const
	{
		uint32_t w[4];
		if (i >= n)
			return false;
		memcpy(w, code + i*16, 16);
		return w[0] == a && w[1] == b && w[2] == c && w[3] == d;
	}
	static unsigned Vec(unsigned reg) { return reg < 128 ? reg * 256 + 5 : (reg - 96) * 256 + 1; }
	static unsigned Dst(unsigned reg) { return Vec(reg) << 16; }
	static unsigned Tri(unsigned reg) { return Dst(reg) - 0x10000; }
	static unsigned Scalar(unsigned reg) { return (reg << 8) | 4; }
	bool Sync(unsigned i, unsigned distance) const
	{
		return Op(i, 0x80000001 | distance << 8, 0x10000, 0, 0);
	}

	bool Header(unsigned i, unsigned base) const
	{
		for (unsigned c = 0; c < 4; ++c)
			if (!Op(i+c, 0x30061, Dst(base+c) | 0x4220, 0, 0))
				return false;
		return true;
	}
	bool Handle(unsigned i) const
	{
		return Op(i, 0x80030061, Dst(127) | 0x220, 0x460105, 0);
	}
	bool Copy(unsigned i, unsigned dst, unsigned src) const
	{
		return Op(i, 0x30061, Dst(dst) | 0x220, 0x460000 | Vec(src), 0);
	}

	// Split URB writes: header+clip, optional eight varying dwords,
	// terminal four or eight dwords. Only defined components may be read.
	bool Finish(unsigned i, unsigned base, bool middle, bool color = false,
		unsigned token = 0) const
	{
		if (!Op(i++, 0x39031 | (token << 8), 0, 0x600e010c, 0x02000044 | base << 8))
			return false;
		if (middle && (!Sync(i++, 0x30) || !Op(i++, 0x34131, 0, 0x604e010c,
				0x02000044 | ((base+8) << 8))))
			return false;
		return i+3 == n && Sync(i, 1) && Op(i+1, 0x80040061, 0x20014aa0, 0, 0)
			&& Op(i+2, 0x30131, 4, middle ? 0x608e7f0c : 0x604e7f0c,
				color ? 0x02007744 : 0x02007b24);
	}

	bool Post() const
	{
		Policy::Analysis effects;
		if (Policy::AnalyzeVertex(code, n*16, effects) != Policy::Success
			|| effects.urbWriteCount != 2 || effects.urbWriteEndBytes != 48
			|| effects.urbDynamicSlotOffset || effects.vertexRawReadSendCount
			|| !Op(0, 0x30040, Dst(0) | 0x660, 0x6460405, 0x460205)
			|| !Op(1, 0x80000061, Dst(13) | 0x4660, 0, 0x40000000))
			return false;
		// Constant header, Z=0 and W=1, XY derived from the same two
		// indexed bit tests as the UV channels in r123 and r124.
		for (unsigned i = 0; i < 6; ++i)
			if (!Op(2+i, 0x30061, Dst(5+i+(i>=4 ? 2 : 0)) | 0x4660, 0,
					i == 5 ? 0x3f800000 : 0))
				return false;
		return Handle(8) && Op(9, 0x30769, Dst(2) | 0x8660, 0x2460005, 1)
			&& Op(10, 0x30065, Dst(4) | 0x8220, 0x2460005, 2)
			&& Op(11, 0x30265, Dst(3) | 0x8220, 0x2460205, 2)
			&& Op(12, 0x30261, Dst(124) | 0x6a0, 0x460405, 0)
			&& Op(13, 0x30261, Dst(123) | 0x6a0, 0x460305, 0)
			&& Sync(14, 2)
			&& Op(15, 0x3005b, Tri(10) | 0x41a0, 0xa0abc00, 0xd047c05)
			&& Op(16, 0x3025b, Tri(9) | 0x41a0, 0xa0abc00, 0xd047b05)
			&& Op(17, 0x39031, 0, 0x600e010c, 0x02000544)
			&& Sync(18, 7) && Op(19, 0x30131, 4, 0x604e7f0c, 0x02007b24);
	}

	// XYZ in r5..7, RGBA in r8..11. Transform with r2..3, then
	// attenuate and clamp the point size using r4.0..6 and clip W.
	bool Sprite() const
	{
		const unsigned z[] = {20, 21, 129, 128};
		const unsigned y[] = {22, 23, 129, 128};
		for (unsigned c = 0; c < 4; ++c) {
			if (!Start(c, z[c], 0x384 + 32*c, 0x304 + 32*c, 7)
				|| !Step(13+c, y[c], z[c], 0x284 + 32*c, 6)
				|| !Op(9+c, 0x30061, Dst(123+c) | 0x660, 0x460000 | Vec(8+c), 0))
				return false;
		}
		for (unsigned c = 0; c < 3; ++c) {
			if (!Op(5+c, 0x30061, Dst(12+c) | 0x4220, 0, 0))
				return false;
		}
		if (!Op(4, 0x80030041, Dst(28) | 0xaa0, 0xa000424, 0x404) || !Handle(8)
			|| !Step(17, 16, 22, 0x204, 5, 4) || !Step(18, 17, 23, 0x224, 5, 4)
			|| !Step(19, 19, 128, 0x264, 5) || !Step(20, 18, 129, 0x244, 5))
			return false;
		// Reciprocal and square root have separate scoreboards. Each
		// multiply waits for the associated math result before use.
		if (!Op(21, 0x3025b, Tri(128) | 0x2a0, 0xa0a0484, 0x04a41305)
			|| !Op(22, 0x30041, Dst(24) | 0xaa0, 0xa0004c4, 0x461305)
			|| !Op(23, 0x30148, Dst(25) | 0xaa0, 0xa461305, 0x461805)
			|| !Op(24, 0x39038, Dst(26) | 0xaa0, 0x1a461905, 0x460001)
			|| !Op(25, 0x32041, Dst(27) | 0xaa0, 0xa000424, 0x461a05)
			|| !Op(26, 0x39138, Dst(29) | 0xaa0, 0x4a461b05, 0x460001)
			|| !Op(27, 0x32141, Dst(128) | 0xaa0, 0xa001c04, 0x461d05)
			|| !Op(28, 0x30162, Dst(128) | 0xaa0, 0x4a462001, 0x444)
			|| !Op(29, 0x30162, Dst(15) | 0xaa0, 0x5a462001, 0x464))
			return false;
		// Header (including size) and clip position, then RGBA at DW8.
		return Op(30, 0x39231, 0, 0x600e010c, 0x02000c44) && Sync(31, 1)
			&& Op(32, 0x80040061, 0x20014aa0, 0, 0)
			&& Op(33, 0x30131, 4, 0x604e7f0c, 0x02007b24);
	}

	// Evaluate four homogeneous components in Z, Y, X order. The
	// fourth component uses implicit MAC via acc0, the third uses acc1.
	bool Step(unsigned i, unsigned dst, unsigned prev, unsigned scale,
		unsigned channel, unsigned distance = 0) const
	{
		if (prev == 128)
			return Op(i, 0x30048, Dst(dst) | 0xaa0, 0xa460000 | Vec(channel), scale);
		return Op(i, 0x3005b | distance << 8, Tri(dst) | 0xaa8,
			0xa0a0000 | Vec(prev), (scale << 16) | Vec(channel));
	}
	bool Start(unsigned i, unsigned dst, unsigned offset, unsigned scale, unsigned z) const
	{
		return Op(i, 0x3005b, Tri(dst) | 0x2a0, 0xa0a0000 | offset, (scale << 16) | Vec(z));
	}

	bool Color() const
	{
		const unsigned first[] = {0,10,129,128}, second[] = {11,12,129,128};
		const unsigned order[] = {19,20,22,21};
		if (!Header(4, 13) || !Copy(8, 119, 8) || !Copy(9, 120, 9) || !Handle(14))
			return false;
		for (unsigned c = 0; c < 4; ++c) {
			const unsigned k = c*32;
			if (!Start(c, first[c], 0x384+k, 0x304+k, 7)
				|| !Op(10+c, 0x30061, Dst(123+c) | 0x220, 0x404+k, 0)
				|| !Step(15+c, second[c], first[c], 0x284+k, 6)
				|| !Step(order[c], 17+c, second[c], 0x204+k, 5, c<2 ? 4 : 0))
				return false;
		}
		return Finish(23, 13, false, true);
	}

	// Each VP * model entry is a multiply followed by three MADs.
	// Carry its actual producer through the four stages.
	bool MatrixTerm(unsigned index, unsigned stage, unsigned j, unsigned reg,
		unsigned& value) const
	{
		const unsigned vp = 0x204 + (3-stage)*128 + (j%4)*32;
		const unsigned object = 0x404 + (j/4)*128 + (3-stage)*32;
		if (stage == 0) {
			if (!Op(index, 0x80030041, Dst(reg) | 0xaa0, 0xa000000 | vp, object))
				return false;
		} else if (!Op(index, 0x8003005b, Tri(reg) | 0x2a0,
			0x02020000 | value, (vp << 16) | object))
			return false;
		value = Scalar(reg);
		return true;
	}

	// XYZ, UV in r7..11. VP and model occupy r2..5, followed by
	// RGBA, time and scroll in the first six dwords of r6.
	bool WarpedUV() const
	{
		// Scale the opposite coordinate by 3.28 and add twice time.
		// Separate scoreboard tokens protect the two SIMD8 sine results.
		if (!Op(16, 0x30041, Dst(128) | 0x8aa0, 0xa460b05, 0x4051eb85)
			|| !Op(17, 0x30041, Dst(91) | 0x8aa0, 0xa460a05, 0x4051eb85)
			|| !Op(18, 0x80000061, Dst(95) | 0x4660, 0, 0x40000000)
			|| !Header(19, 12) || !Handle(27)
			|| !Op(44, 0x30048, Dst(90) | 0x8aa0, 0xa000684, 0x40000000)
			|| !Op(45, 0x3005b, Tri(92) | 0xaa8, 0x2025b05, 0x5f040684)
			|| !Op(57, 0x80000061, 0x5f254660, 0, 0x3d4ccccd)
			|| !Op(62, 0x34038, Dst(24) | 0xaa0, 0x6a465a05, 0x460001)
			|| !Op(64, 0x34138, Dst(94) | 0xaa0, 0x6a465c05, 0x460001)
			// Add 0.05 * sine to each coordinate, then scroll U.
			|| !Op(79, 0x3205b, Tri(128) | 0xaa8, 0xa0a0a05, 0x5f241805)
			|| !Op(81, 0x3215b, Tri(120) | 0xaa8, 0xa0a0b05, 0x5f245e05)
			|| !Op(87, 0x30640, Dst(119) | 0xaa0, 0xa462001, 0x6a4))
			return false;

		// The transform is interleaved with the UV work. Use r20..83
		// except r24 (sine result), with r93 as the remaining temporary.
		unsigned matrix[16] = {};
		uint64_t used = 0;
		const unsigned first[] = {0, 28, 46, 65};
		for (unsigned stage = 0; stage < 4; ++stage) {
			unsigned i = first[stage];
			for (unsigned j = 0; j < 16; ++j) {
				if (i == 57 || i == 62 || i == 79 || i == 81)
					++i;
				const unsigned reg = code[i*16+7];
				if (reg == 24 || (reg != 93 && (reg < 20 || reg > 83)))
					return false;
				const uint64_t bit = UINT64_C(1) << (reg == 93 ? 4 : reg-20);
				if ((used & bit) || !MatrixTerm(i++, stage, j, reg, matrix[j]))
					return false;
				used |= bit;
			}
		}

		const unsigned z[] = {84, 85, 86, 129};
		const unsigned y[] = {87, 88, 89, 129};
		for (unsigned c = 0; c < 4; ++c) {
			const unsigned i = 83 + 2*c + (c >= 2);
			if (!Op(23+c, 0x30061, Dst(123+c) | 0x220, 0x604 + 32*c, 0)
				|| !Sync(i, c == 3 ? 5 : 6)
				|| !Start(i+1, z[c], matrix[12+c], matrix[8+c], 9)
				|| !Sync(92+2*c, c < 2 ? 5 : 4)
				|| !Step(93+2*c, y[c], z[c], matrix[4+c], 8)
				|| !Sync(100+2*c, 4) || !Step(101+2*c, 16+c, y[c], matrix[c], 7))
				return false;
		}
		// URB header and position, then UV.xy, padding and RGBA.
		return Finish(108, 12, false, true, 2);
	}

	bool Transform(Kind kind) const
	{
		const bool sky = kind == Sky, model = kind == Model;
		const unsigned base = sky ? 11 : model ? 16 : 14;
		const unsigned x = sky ? 6 : 7;
		const unsigned first = sky ? 19 : base + 16;
		unsigned i = 20;
		if (!Header(16, base))
			return false;
		for (unsigned c = 0; c < (sky ? 2u : model ? 6u : 4u); ++c) {
			const unsigned dst = sky ? 123+c : base+8+c+(!model && c>=2 ? 2 : 0);
			if (!Copy(i++, dst, x+3+c))
				return false;
		}
		// r6.0 is the model textured flag or the lightmap factor.
		if ((!sky && !Op(i++, 0x30061, Dst(123) | 0x220, 0x604, 0)) || !Handle(i++))
			return false;

		// Column-major VP * model. Each stage uses a fresh direct GRF
		// disjoint from payloads. Keep actual producer numbers to permit
		// register renaming while verifying every multiplicand and sum.
		unsigned matrix[16] = {};
		uint64_t used = 0;
		for (unsigned stage = 0; stage < 4; ++stage) {
			for (unsigned j = 0; j < 16; ++j) {
				const unsigned index = stage ? i++ : j;
				const unsigned reg = code[index*16+7];
				if (reg < first || reg >= first+64 || (used & (UINT64_C(1) << (reg-first))))
					return false;
				used |= UINT64_C(1) << (reg-first);
				if (!MatrixTerm(index, stage, j, reg, matrix[j]))
					return false;
			}
		}

		const unsigned tmp = first+64;
		const unsigned z[] = {tmp,tmp+1,129,128};
		const unsigned y[] = {tmp+2,tmp+3,129,128};
		for (unsigned c = 0; c < 4; ++c)
			if (!Sync(i++, 4) || !Start(i++, z[c], matrix[12+c], matrix[8+c], x+2))
				return false;
		for (unsigned c = 0; c < 4; ++c)
			if ((c != 3 && !Sync(i++, c == 2 ? 3 : 4))
				|| !Step(i++, y[c], z[c], matrix[4+c], x+1))
				return false;
		const unsigned order[] = {0,3,1,2};
		for (unsigned c : order) {
			if ((c < 2 && !Sync(i++, 4+c)) || !Step(i++, base+4+c, y[c], matrix[c], x))
				return false;
		}
		return Finish(i, base, !sky);
	}
};
