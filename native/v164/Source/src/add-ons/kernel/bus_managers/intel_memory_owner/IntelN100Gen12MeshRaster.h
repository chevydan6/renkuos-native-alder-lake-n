// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12FrameHistory.h"
#include "IntelN100Gen12DrawDynamicState.h"
#include "IntelN100Gen12PrimitiveDecoder.h"
#include "IntelN100Gen12VfTopologyDecoder.h"

// Companion to the mesh fetch, shader and dynamic-state checks. The opening
// rectangle must not supply the mesh's inherited state. Require a fresh
// primitive setup, then keep each validated field across program changes.
// No allocation, image contents or execution authorization is established.
class IntelN100Gen12MeshRaster {
	using History = IntelN100Gen12FrameHistory;
	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
	using Depth = IntelN100Gen12DepthAttachmentState;
	using Topology = IntelN100Gen12VfTopologyDecoder;
	using Primitive = IntelN100Gen12PrimitiveDecoder;
	using Dynamic = IntelN100Gen12DrawDynamicState;
	using Stage = IntelN100Gen12RenderStageState;
public:
	struct Report {
		size_t begin, end, indexed, direct, blended;
	};

	static bool Inspect(const uint32_t* words, size_t count, uint64_t scratch,
		size_t expectedEnd, Report& out)
	{
		out = {};
		History::Pass pass;
		if (!words || count < 35 || expectedEnd >= count
			|| !History::BeginDepthMesh(words, count, scratch, pass)
			|| !History::MeshRenderFlushDwords(words, count, expectedEnd, scratch))
			return false;
		IntelN100Gen12MeshRaster state{};
		const auto start = pass.rebind + pass.attachments.dwords;
		for (size_t i = start; i < expectedEnd;) {
			const auto* p = words + i;
			size_t n = !*p || *p == 0x680b0000 ? 1 : 2 + (*p & 255);
			if (n > expectedEnd - i || !state.Apply(p, n))
				return false;
			i += n;
		}
		if (state.rectangle || (!state.result.indexed && !state.result.direct))
			return false;
		state.result.begin = start;
		state.result.end = expectedEnd;
		out = state.result;
		return true;
	}

private:
	enum Flag {
		Clip, Setup, Raster, Multisample, Mask, Access, Bounds, Replication,
		PrimitiveType, Cut, Pixel, Wm, Blend, Te, Streamout, Sbe, Count
	};
	unsigned known, dynamic, attributes;
	bool rectangle, blended, discard;
	bool pointClip, pointSetup, points, sprite;
	Report result;

	bool Fixed(const uint32_t* p, size_t n, Flag flag)
	{
		if (Analyzer::ValidateFixedFunctionPacket(p, n, false) != Analyzer::Success)
			return false;
		known |= 1u << flag;
		return true;
	}

	bool Apply(const uint32_t* p, size_t n)
	{
		// Only an exact MI_NOOP can intervene before the primitive.
		if (rectangle && *p != 0 && *p != 0x7b000808)
			return false;
		const auto kind = Dynamic::Identify(*p);
		if (kind != Dynamic::kCount) {
			const auto desc = Dynamic::Describe(kind);
			if ((p[1] & (desc.alignment - 1)) != desc.flags)
				return false;
			dynamic |= 1u << kind;
			return true;
		}
		switch (*p) {
			case 0x78120002:
				// Ordinary D3D clipping, layer/viewport zero, no clip distances.
				pointClip = p[2] == 0xc4000001;
				return Fixed(p, n, Clip) && p[1] == 0x40400
					&& (pointClip || p[2] == 0xd4000001) && p[3] == 0x3ffe0;
			case 0x78130002:
				pointSetup = p[3] == 0x02004008;
				return Fixed(p, n, Setup) && p[1] == 0x80402 && !p[2]
					&& (pointSetup || p[3] == 0x02004808);
			case 0x78500003:
				// Keep culling, face orientation, scissoring, fill and
				// depth clipping consistent with the original mesh state.
				return Fixed(p, n, Raster) && p[1] == 0x04831003;
			case 0x780d0000:
				known |= 1u << Multisample;
				return !p[1];
			case 0x78180000:
				return Fixed(p, n, Mask) && p[1] == 0xffff;
			case 0x784e0002: {
				known |= 1u << Access;
				return Depth::DecodeMeshAccess(p, n);
			}
			case 0x78710002:
				return Fixed(p, n, Bounds) && !p[2] && !p[3];
			case 0x786c0004:
				return Fixed(p, n, Replication);
			case 0x781c0003:
				return Fixed(p, n, Te);
			case 0x781e0003:
				return Fixed(p, n, Streamout);
			case 0x784b0000: {
				uint32_t topology;
				if (Topology::Decode(p, n, topology) != Topology::Success)
					return false;
				known |= 1u << PrimitiveType;
				points = topology == 1;
				return points || topology == 4;
			}
			case 0x780c0200:
				known |= 1u << Cut;
				return p[1] == 0xffff;
			case 0x78140000:
				return Fixed(p, n, Wm) && p[1] == 0x80000840;
			case 0x784f0000: {
				Stage::PixelInputs inputs;
				if (Stage::DecodePixelInputs(p, n, inputs) != Stage::Success
					|| !inputs.valid || !inputs.attributes || inputs.sourceW || inputs.sourceDepth)
					return false;
				known |= 1u << Pixel;
				discard = inputs.killsPixel;
				return true;
			}
			case 0x781f0004:
				attributes = (p[1] >> 22) & 63;
				sprite = p[2] == 1;
				known |= 1u << Sbe;
				return p[2] <= 1 && attributes >= 1 && attributes <= 3;
			case 0x784d0000:
				// The colored path uses shared alpha. MeshDynamic checks
				// its matching blend record, including inactive attachments.
				blended = p[1] == 0x6398e600;
				known |= 1u << Blend;
				return blended || (p[1] == 0x4398e600 && Dynamic::ValidatePsBlend(p[1]));
			case 0x786d1000:
				return p[1] == 4 && Analyzer::ValidateFixedFunctionPacket(p, n, false)
					== Analyzer::Success;
			case 0x79000002:
				rectangle = true;
				return !p[1] && p[2] == 0xffffffff && !p[3];
			case 0x7b000808: {
				Primitive::Draw draw;
				if (!rectangle || known != (1u << Count)-1 || dynamic != (1u << Dynamic::kCount)-1
					|| !Dynamic::MeshBlendMatches(attributes, blended)
					|| discard != (attributes < 3)
					|| Primitive::Decode(p, n, draw) != Primitive::Success
					|| draw.instanceCount != 1 || draw.firstInstance)
					return false;
				const auto& g = draw.geometry;
				const unsigned vertices = g.indexed ? g.indexCount : g.vertexCount;
				// CLIP, SF and topology are independent inherited state.
				// A transition must be complete before the next primitive.
				if (!vertices || pointClip != points || pointSetup != points
					|| (points ? (g.indexed || !sprite || !blended) : vertices % 3 != 0))
					return false;
				rectangle = false;
				if (g.indexed)
					++result.indexed;
				else
					++result.direct;
				if (blended)
					++result.blended;
				return true;
			}
			// These packets require the companion mesh validators. Do not
			// accept other state changes, commands, rebinds or early flushes.
			case 0: case 0x680b0000: case 0x78080003: case 0x780a0003:
			case 0x78090003: case 0x78090005: case 0x78490001: case 0x784a0000:
			case 0x78560001: case 0x78550003: case 0x78150409: case 0x78170409:
			case 0x78100007: case 0x7820000a: case 0x78510009: case 0x78260000:
			case 0x782f0000: case 0x782a0000: case 0x781b0007: case 0x781d0009:
			case 0x78110008: case 0x78580001: case 0x78590001: case 0x785a0001:
			case 0x785b0001:
				return true;
			default:
				return false;
		}
	}
};
