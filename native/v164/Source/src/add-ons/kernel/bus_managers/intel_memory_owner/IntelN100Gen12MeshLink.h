// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12MeshVertices.h"
#include "IntelN100Gen12MeshFragments.h"

// Offline interface check after decoding the selected programs and dispatch.
// The caller tracks inherited SBE, SWIZ, PS_EXTRA and WM state, validates
// system inputs and constant slots, and proves clear geometry separately.
class IntelN100Gen12MeshLink {
	using Stage = IntelN100Gen12RenderStageState;
	using V = IntelN100Gen12MeshVertices;
	using F = IntelN100Gen12MeshFragments;
public:
	struct Report {
		// VUE dword masks. enabled and missing include padding components
		// of a live SBE attribute; consumed excludes them.
		unsigned enabled, consumed, missing;
	};

	static bool Inspect(const Stage::State& state, const Stage::PixelInputs& inputs,
		uint32_t wm, const V::Report& vertex, const F::Report& fragment,
		const uint8_t* vs, size_t bytes, size_t entryBytes, Report& out, bool points)
	{
		out = {};
		const bool disabled = fragment.kind == F::Unknown;
		const bool clear = fragment.kind == F::Clear;
		const bool warp = fragment.kind == F::Warp;
		const bool fixed = disabled || clear;
		const bool discard = fragment.kind == F::Basic || fragment.kind == F::Tinted
			|| fragment.kind == F::Sky || fragment.kind == F::Colored || points;
		const auto& v = state.vertex;
		const auto& p = state.pixel;
		const auto& s = state.sbe;
		if (points != (fragment.kind == F::Point) || !entryBytes || !s.stateKnown
			|| !(fixed ? Stage::ValidateForDraw(state) : Stage::ValidateMeshDraw(state, points))
			|| !state.hull.stateKnown || state.hull.enabled
			|| !state.domain.stateKnown || state.domain.enabled
			|| !state.geometry.stateKnown || state.geometry.enabled
			|| !v.stateKnown || v.enabled == fixed || v.accessesUav
			|| (!fixed && (!v.simd8DispatchEnabled || !vs || !bytes))
			|| !p.stateKnown || p.active == disabled || p.dispatchEnabled[0] == disabled
			|| p.dualSimd8Enabled || p.dispatchEnabled[1] || p.dispatchEnabled[2]
			|| inputs.valid == disabled || inputs.attributes != (!disabled && !warp)
			|| inputs.sourceW != warp || inputs.sourceDepth != warp || inputs.killsPixel != discard
			|| wm != (fixed ? 0 : warp ? 0x80000040u : 0x80000840u))
			return false;

		unsigned attributes = 0, consumed = 0, flat = 0, push = 0;
		V::Kind kind = V::Unknown;
		switch (fragment.kind) {
			case F::Unknown:
				break;
			case F::Clear:
				attributes = flat = 1;
				consumed = 0xf00;
				break;
			case F::Basic:
			case F::Tinted: {
				kind = V::Quad;
				attributes = 1;
				consumed = 0x300;
				push = fragment.kind == F::Tinted ? 0x72 : 2;
				IntelN100Gen12VertexArithmetic::Effects e;
				size_t exact;
				if (!IntelN100Gen12VertexArithmetic::FindSpan(vs, bytes, entryBytes, e, exact)
					|| exact != bytes || e.vertexChannels != 15 || e.pushedDwords != 255
					|| e.missingPayload != 0xc00
					|| !IntelN100Gen12LinkedShaderPolicy::IndexedVertex(e.payload, vs, bytes))
					return false;
				break;
			}
			case F::Sky:
				kind = V::Sky;
				attributes = 1;
				consumed = 0x300;
				push = 2;
				break;
			case F::Colored:
				kind = V::Colored;
				attributes = 2;
				consumed = 0xf300; // UV.xy and RGBA
				push = 2;
				break;
			case F::Point:
				// Sprite coordinates replace attribute zero. The second
				// attribute reads RGBA from the first VUE slot after position.
				kind = V::Point;
				attributes = 2;
				consumed = 0xf00;
				break;
			case F::Model:
				kind = V::Model;
				attributes = 3;
				consumed = 0x13f00; // RGBA, UV.xy and flat textured.x
				flat = 4;
				break;
			case F::Lightmap:
				kind = V::Lightmap;
				attributes = 3;
				consumed = 0x13300; // UV.xy, lightmapUV.xy and viewLightmaps.x
				break;
			case F::Warp:
				kind = V::Warp;
				push = 0xffe;
				break;
			case F::Postprocess:
				kind = V::Postprocess;
				attributes = 1;
				consumed = 0x300;
				push = 0x7e;
				break;
			default:
				return false;
		}
		const unsigned offset = warp ? 0 : 1;
		const unsigned length = disabled ? 1 : (attributes + 1) / 2;
		if (vertex.kind != kind || fragment.pushMask != push || vertex.urbBytes > entryBytes
			|| s.outputAttributeCount != attributes || s.constantInterpolationEnable != flat
			|| s.vertexUrbEntryReadOffset != offset || s.vertexUrbEntryReadLength != length
			|| 32 * (offset + length) > entryBytes || s.attributeSwizzleEnable == fixed)
			return false;
		for (unsigned i = 0; i < attributes; ++i) {
			if (((s.activeComponentFormats >> (2*i)) & 3) != 3
				|| (!fixed && (!state.sbeSwiz.stateKnown || state.sbeSwiz.attributes[i] != (points ? 0 : i))))
				return false;
		}
		const unsigned enabled = ((1u << (points ? 4 : attributes*4)) - 1) << 8;
		// Rectangle clears use a fixed-function producer. Its clear value
		// is outside the VS diagnostic and must be checked by the caller.
		const unsigned missing = fixed ? 0 : enabled & ~vertex.defined;
		if ((consumed & ~enabled) || (missing & consumed)
			|| (!fixed && ((vertex.defined & 255) != 255 || vertex.urbBytes < 32
				|| (vertex.urbBytes < 128 && (vertex.defined >> (vertex.urbBytes/4))))))
			return false;
		out = {enabled, consumed, missing};
		return true;
	}
};
