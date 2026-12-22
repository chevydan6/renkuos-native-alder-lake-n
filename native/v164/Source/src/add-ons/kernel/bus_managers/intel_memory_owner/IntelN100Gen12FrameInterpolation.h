// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12FrameFetch.h"
#include "IntelN100Gen12RenderStageState.h"
#include "IntelN100Gen12VertexArithmetic.h"
#include "IntelN100Gen12ShaderEffectPolicy.h"

// Offline channel accounting for a SIMD8 perspective texture pass. The
// enabled SBE channels and the channels actually read by fragment instructions
// are separate observations. Neither constitutes permission to execute.
class IntelN100Gen12FrameInterpolation {
public:
	using History = IntelN100Gen12FrameHistory;
	using Stage = IntelN100Gen12RenderStageState;
	using Vertex = IntelN100Gen12VertexArithmetic;
	// Scalar indices relative to r5.0 in the two coefficient GRFs.
	// The union of reads alone loses both the coordinate and the term.
	struct Plane {
		uint8_t origin, delta1, delta2;

		bool UsesComponent(unsigned component) const
		{
			return component < 4 && origin == 4 * component + 3
				&& delta1 == 4 * component && delta2 == 4 * component + 1;
		}
	};

	struct Report {
		Plane u, v;
		Vertex::Inputs payload[12];
		size_t indexedDraws;
		uint16_t enabled, consumed, missing, missingConsumed;
		uint8_t coefficients[2];
		uint8_t vertexPushMask, pixelPushMask, vertexChannels;
		uint32_t alphaReferenceBits;
		IntelN100Gen12ShaderEffectPolicy::PixelSample sample;
		IntelN100Gen12ShaderEffectPolicy::MaskedColorWrite color;
	};

	static bool Inspect(const uint32_t* words, size_t count, uint64_t scratch,
		History::Run::Record* workspace, size_t capacity, const uint8_t* vs,
		size_t vsBytes, const uint8_t* fs, size_t fsBytes, Report& out,
		uint64_t vsOffset = 0x200, uint64_t psOffset = 0x380)
	{
		IntelN100Gen12FrameFetch::Plan fetch;
		return Inspect(fetch, words, count, scratch, workspace, capacity,
			vs, vsBytes, fs, fsBytes, out, vsOffset, psOffset);
	}

	static bool Inspect(IntelN100Gen12FrameFetch::Plan& fetch,
		const uint32_t* words, size_t count, uint64_t scratch,
		History::Run::Record* workspace, size_t capacity, const uint8_t* vs,
		size_t vsBytes, const uint8_t* fs, size_t fsBytes, Report& out,
		uint64_t vsOffset = 0x200, uint64_t psOffset = 0x380)
	{
		out = {};
		const auto& h = fetch.history;
		Vertex::Effects effects;
		size_t exact;
		if (!IntelN100Gen12FrameFetch::Describe(words, count, scratch, workspace, capacity, fetch)
			|| !CheckStages(words, h, vsOffset, psOffset) || !fs || fsBytes != 27 * 16
			|| !Vertex::FindSpan(vs, vsBytes, h.indexedEntryBytes, effects, exact)
			|| exact != vsBytes)
			return false;
		Report result = {};
		result.indexedDraws = h.indexedCount;
		result.enabled = 0xf00;
		result.missing = effects.missingPayload;
		result.vertexPushMask = effects.pushedDwords;
		result.vertexChannels = effects.vertexChannels;
		memcpy(result.payload, effects.payload, sizeof(result.payload));
		if (!Fragment(fs, result))
			return false;
		result.missingConsumed = result.consumed & result.missing;
		out = result;
		return true;
	}

	// Inspect the same command snapshot for vertex elements, VS
	// dispatch, push ranges and pixel consumers. A missing header,
	// clip position or consumed varying invalidates the entire link.
	// The caller must still verify backing bytes for every binding.
	static bool InspectLinked(const uint32_t* words, size_t count, uint64_t scratch,
		History::Run::Record* workspace, size_t capacity, const uint8_t* vs,
		size_t vsBytes, const uint8_t* fs, size_t fsBytes, Report& out,
		uint64_t vsOffset = 0x200, uint64_t psOffset = 0x380)
	{
		IntelN100Gen12FrameFetch::Plan fetch;
		return InspectLinked(fetch, words, count, scratch, workspace, capacity,
			vs, vsBytes, fs, fsBytes, out, vsOffset, psOffset);
	}

	static bool InspectLinked(IntelN100Gen12FrameFetch::Plan& fetch,
		const uint32_t* words, size_t count, uint64_t scratch,
		History::Run::Record* workspace, size_t capacity, const uint8_t* vs,
		size_t vsBytes, const uint8_t* fs, size_t fsBytes, Report& out,
		uint64_t vsOffset = 0x200, uint64_t psOffset = 0x380)
	{
		out = {};
		Report link;
		if (!Inspect(fetch, words, count, scratch, workspace, capacity, vs, vsBytes, fs, fsBytes,
				link, vsOffset, psOffset)
			|| (link.missing & 0xff) || link.missingConsumed || (link.consumed & ~link.enabled))
			return false;
		out = link;
		return true;
	}

private:
	static bool CheckStages(const uint32_t* w, const History::Result& h,
		uint64_t vsOffset, uint64_t psOffset)
	{
		// One identity-swizzled attribute in the second 32-byte URB
		// block. PS contains the header, mask, one perspective pair
		// and a single 32-byte push range verified by IndexedRun.
		Stage::State state = {};
		IntelN100Gen12RenderStreamAnalyzer::VertexWindows windows = {};
		size_t used = 0;
		unsigned seen = 0;
		for (size_t i = h.passes[1].rebind + h.passes[1].attachments.dwords;
			i < h.indexedBegin;) {
			const uint32_t op = w[i];
			const size_t n = op == 0x680b0000 || op == 0x69041310 ? 1 : 2 + (op & 255);
			if (n > h.indexedBegin - i)
				return false;
			const bool intermediate = op == 0x781b0007 || op == 0x781d0009 || op == 0x78110008;
			if (intermediate || op == 0x781f0004 || op == 0x78510009 || op == 0x7820000a
				|| op == 0x78100007) {
				if (Stage::ApplyPacket(w+i, n, Stage::kBtpAlignment32Byte, state, used)
					!= Stage::Success || used != n)
					return false;
				if (intermediate || op == 0x78510009) {
					for (size_t j = 1; j < n; ++j) {
						if (w[i+j])
							return false;
					}
				}
				if (op == 0x78100007) {
					windows.Set(w[i+6], w[i+8]);
					if (!state.vertex.simd8DispatchEnabled || !windows.HasSingleInputBlock())
						return false;
				}
				if (op == 0x7820000a && (w[i+6] != 0x1f800801 || w[i+7] != 0x40000))
					return false;
				++seen;
			} else if (op == 0x784f0000 || op == 0x78140000) {
				if (w[i+1] != (op == 0x784f0000 ? 0x90000100u : 0x80000840u))
					return false;
				++seen;
			}
			i += n;
		}
		const auto& s = state.sbe;
		return seen == 9 && windows.HasSingleInputBlock() && windows.Fits(h.indexedEntryBytes, s)
			&& Stage::ValidateForDraw(state)
			&& state.hull.stateKnown && !state.hull.enabled
			&& state.domain.stateKnown && !state.domain.enabled
			&& state.geometry.stateKnown && !state.geometry.enabled
			&& s.stateKnown && s.attributeSwizzleEnable && state.sbeSwiz.stateKnown
			&& s.vertexUrbEntryReadOffset == 1 && s.vertexUrbEntryReadLength == 1
			&& s.outputAttributeCount == 1 && s.constantInterpolationEnable == 0
			&& (s.activeComponentFormats & 3) == 3
			&& state.vertex.enabled && state.vertex.kernelStartPointer == vsOffset
			&& state.pixel.active && state.pixel.kernelStartPointer[0] == psOffset;
	}

	// brw_compile_fs.cpp remap_attr_reg maps each pair of channels
	// to one GRF on GFX120. Their plane coefficients occupy 16 bytes
	// each. Exclude the third, unused scalar of each coefficient set.
	static bool Coefficient(uint16_t src, Report& r, uint8_t& scalar)
	{
		const unsigned grf = src >> 8;
		const unsigned component = (src >> 5) & 7;
		if ((src & 31) != 4 || grf < 5 || grf > 6 || component % 4 == 2)
			return false;
		scalar = uint8_t((grf - 5) * 8 + component);
		r.coefficients[grf-5] |= uint8_t(1u << component);
		r.consumed |= uint16_t(1u << (8 + 2 * (grf-5) + component / 4));
		return true;
	}

	static bool Fragment(const uint8_t* bytes, Report& r)
	{
		uint32_t w[27][4];
		memcpy(w, bytes, sizeof(w));
		auto form = [&](size_t i, uint32_t op, uint32_t dst, uint32_t a, uint32_t b) {
			return w[i][0] == op && w[i][1] == dst && w[i][2] == a && w[i][3] == b;
		};
		using Policy = IntelN100Gen12ShaderEffectPolicy;
		Policy::AlphaDiscard discard;
		if (Policy::InspectAlphaDiscard(bytes, sizeof(w), 6, 21, discard) != Policy::Success
			|| discard.sample.binding != 2 || discard.sample.sampler
			|| discard.sample.u != 12 || discard.sample.v != 13
			|| discard.sample.distance || discard.color.source != 124 || discard.color.binding)
			return false;
		r.sample = discard.sample;
		r.color = discard.color;
		r.alphaReferenceBits = discard.reference;
		// Two plane MADs, then two X/Y accumulations.
		for (unsigned i = 1; i <= 2; ++i) {
			Plane& plane = i == 1 ? r.u : r.v;
			if (w[i][0] != 0x0003005b || w[i][1] != (i == 1 ? 0x210002a0u : 0x200002a0u)
				|| w[i][2] >> 16 != 0x0202 || w[i][3] >> 16 != 0x0305
				|| !Coefficient(uint16_t(w[i][2]), r, plane.origin)
				|| !Coefficient(uint16_t(w[i][3]), r, plane.delta2))
				return false;
		}
		if (!form(3, 0x0003015b, 0x0c040aa8, 0x02022101, w[3][3])
			|| (w[3][3] >> 16) != 0x0205 || !Coefficient(uint16_t(w[3][3]), r, r.u.delta1)
			|| !form(4, 0x00030048, 0x0d050aa0, w[4][2], 0x00460205)
			|| (w[4][2] >> 16) != 0x0a00 || !Coefficient(uint16_t(w[4][2]), r, r.v.delta1)
			|| !form(5, 0x80000101, 0x10000, 0, 0))
			return false;
		if (!form(13, 0x00030061, 0x7f050220, 0x00460305, 0))
			return false;
		// For each surviving channel, LOG writes a whole active-lane
		// result before the matching token wait and multiply. In
		// particular r6 is no longer the second attribute GRF then.
		using Lighting = IntelN100Gen12FragmentLightingPolicy;
		Lighting::MathState math = {};
		for (unsigned c = 0; c < 3; ++c) {
			Lighting::UnaryMath op;
			if (!Lighting::DecodeUnary(bytes + (10+c)*16, 16, op)
				|| op.function != Lighting::kLog || op.source != c
				|| op.destination != 6 + 2*c || !math.Issue(op))
				return false;
		}
		if (!math.CanAccess(3, false) || !math.CanAccess(127, true))
			return false;
		for (unsigned c = 0; c < 3; ++c) {
			bool waited;
			const auto* mul = bytes + (14+c)*16;
			if (!form(14+c, 0x32041 + ((mul[1] & 15u) << 8), 0x07050aa0 + (c<<25),
					0x0a460605 + (c<<9), 0x424)
				|| !Lighting::TrackMath(mul, math, waited) || !waited)
				return false;
			// The scalar multiplier comes from the sole pixel push GRF.
			r.pixelPushMask |= uint8_t(1u << (mul[12] >> 5));
		}
		if (math.liveCount)
			return false;
		for (unsigned c = 0; c < 3; ++c) {
			Lighting::UnaryMath op;
			if (!Lighting::DecodeUnary(bytes + (17+c)*16, 16, op)
				|| op.function != Lighting::kExp || op.source != 7 + 2*c
				|| op.destination != 124+c || op.distance != 3-c || !math.Issue(op))
				return false;
		}
		// The HALT paths reconverge before the explicit destination
		// waits. Prove the path that actually issued the three EXPs.
		for (unsigned c = 0; c < 3; ++c) {
			const unsigned token = bytes[(22+c)*16 + 1] & 15;
			if (!form(22+c, 0x80002001 + (token << 8), 0x10000, 0, 0)
				|| math.tokens[token].destination != 124+c || !math.Wait(0x20 | token))
				return false;
		}
		if (math.liveCount)
			return false;
		return form(25, 0x80040461, 0x20014aa0, 0, 0);
	}
};
