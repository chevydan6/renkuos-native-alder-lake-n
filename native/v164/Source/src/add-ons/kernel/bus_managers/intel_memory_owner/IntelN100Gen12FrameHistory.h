// SPDX-License-Identifier: MIT
#pragma once

#include "IntelN100Gen12DepthStencilRebind.h"
#include "IntelN100Gen12FrameSolid.h"
#include "IntelN100Gen12IndexedRun.h"
#include "IntelN100Gen12RenderStreamAnalyzer.h"

// Structural history of K's two passes. Other stage payloads, shader behavior,
// owner ranges, indirect data, relocation, and execution require separate proof.
class IntelN100Gen12FrameHistory {
public:
	using Solid = IntelN100Gen12FrameSolid;
	using Run = IntelN100Gen12IndexedRun;
	using Rebind = IntelN100Gen12DepthStencilRebind;

	struct Pass {
		size_t depthSetup, depthClear, colorSetup, colorClear, rebind;
		Rebind::Result attachments;
	};
	struct Result {
		Pass passes[2];
		IntelN100Gen12FrameExtent extent;
		size_t nullRestore, nonIndexed, indexBuffer, indexedBegin, indexedEnd;
		size_t indexedCount, indexedEntryBytes, fullscreenEntryBytes;
		Solid::Record solid;
	};

	// Caller supplies nonaliasing heap workspace. Discard records on failure.
	static bool Parse(const uint32_t* words, size_t count, uint64_t scratch,
		Run::Record* records, size_t capacity, Result& result, bool allowSolid = false)
	{
		result = {};
		if (!words || !records || count > Run::MaxCommands || count < 25)
			return false;
		IntelN100Gen12FrameHistory cursor(words, count, scratch);
		Result candidate = {};
		if (!cursor.Read(records, capacity, candidate, allowSolid))
			return false;
		result = candidate;
		return true;
	}

	// Decode just the opening depth pass. Geometry, indirect state and
	// the final synchronization are still obligations of the caller.
	static bool BeginDepthMesh(const uint32_t* words, size_t count, uint64_t scratch,
		Pass& pass)
	{
		pass = {};
		if (!words || count > Run::MaxCommands)
			return false;
		IntelN100Gen12FrameHistory cursor(words, count, scratch);
		Pass p = {};
		if (!cursor.Prologue() || !cursor.Clear(true, p.depthSetup, p.depthClear, true)
			|| !cursor.Bind(p, Rebind::BeforeGeometry, true))
			return false;
		pass = p;
		return true;
	}

	struct Composite {
		Pass ui;
		size_t warpSetup, warpClear, warp, post, vertexBuffer, indexBuffer, quads;
	};
	enum CompositeFailureReason : uint8_t {
		kCompositeFailureNone, kCompositeFailureStructure,
		kCompositeFailureSbeSwizHeader, kCompositeFailureSbeSwizTruncated,
		kCompositeFailureSbeSwizDecode, kCompositeFailureOverlayCapacity
	};
	struct CompositeDiagnostic {
		CompositeFailureReason reason;
		size_t dwordOffset;
		uint32_t packet;
	};
	static const char* CompositeFailureName(CompositeFailureReason reason)
	{
		switch (reason) {
			case kCompositeFailureNone: return "none";
			case kCompositeFailureStructure: return "composite-structure";
			case kCompositeFailureSbeSwizHeader: return "sbe-swiz-header";
			case kCompositeFailureSbeSwizTruncated: return "sbe-swiz-truncated";
			case kCompositeFailureSbeSwizDecode: return "sbe-swiz-decode";
			case kCompositeFailureOverlayCapacity: return "overlay-capacity";
		}
		return "unknown";
	}

	// A primary BO join may align the invalidate after the complete scratch
	// write. Return the actual extent in the original stream. Fixed-layout
	// depth transitions still require the adjacent pair in IsRenderFlush().
	static size_t MeshRenderFlushDwords(const uint32_t* words, size_t count,
		size_t start, uint64_t scratch)
	{
		if (!words || start >= count || count - start < 12
			|| !Rebind::Scratch(words + start, scratch, Rebind::ExtendedFlush))
			return 0;
		const size_t barrier = Run::AlignPacket(words, count, start + 6);
		if (count - barrier < 6 || !Rebind::Barrier(words + barrier, 0x408))
			return 0;
		return barrier + 6 - start;
	}

	// Begin at the mesh pass's render flush. No binding-table, shader
	// effect or attachment ownership proof follows from this structure.
	static bool EndDepthMesh(const uint32_t* words, size_t count, uint64_t scratch,
		size_t start, Run::Record* records, size_t capacity, Composite& out,
		CompositeDiagnostic* diagnostic = NULL)
	{
		out = {};
		if (diagnostic != NULL)
			*diagnostic = {kCompositeFailureNone, SIZE_MAX, 0};
		if (!words || !records || start >= count || count > Run::MaxCommands || !capacity)
			return false;
		IntelN100Gen12FrameHistory cursor(words, count, scratch);
		cursor.diagnostic = diagnostic;
		cursor.i = start;
		Composite c = {};
		if (!cursor.CompositePasses(records, capacity, c)) {
			if (diagnostic != NULL && diagnostic->reason == kCompositeFailureNone) {
				*diagnostic = {kCompositeFailureStructure, cursor.i,
					cursor.i < count ? words[cursor.i] : 0};
			}
			return false;
		}
		out = c;
		return true;
	}

private:
	bool Prologue()
	{
		if (!Exact(0x7a000204, 0x101000, 0, 0, 0, 0)
			|| !Exact(0x7a000204, 0x103001, 0, 0, 0, 0)
			|| !Packet(0x69041310) || !Packet(0x61010014)
			|| !Exact(0x7a000004, 0x40c, 0, 0, 0, 0) || !Write(0x7a000004, 0x107003))
			return false;
		return true;
	}

	IntelN100Gen12FrameHistory(const uint32_t* words, size_t count, uint64_t scratch)
		: w(words), n(count), s(scratch), i(0), diagnostic(NULL) {}

	const uint32_t* w;
	size_t n;
	uint64_t s;
	size_t i;
	CompositeDiagnostic* diagnostic;

	bool FailComposite(CompositeFailureReason reason)
	{
		if (diagnostic != NULL && diagnostic->reason == kCompositeFailureNone)
			*diagnostic = {reason, i, i < n ? w[i] : 0};
		return false;
	}

	// Header-only steps are restricted to explicit packet forms below.
	bool Packet(uint32_t header)
	{
		const size_t size = header == 0x680b0000 || header == 0x69041310
			? 1 : 2 + (header & 255);
		if (size > n - i || w[i] != header)
			return false;
		i += size;
		return true;
	}

	template<class... Args>
	bool Exact(Args... values)
	{
		const uint32_t expected[] = {uint32_t(values)...};
		if (sizeof...(values) > n - i)
			return false;
		for (uint32_t value : expected) {
			if (w[i++] != value)
				return false;
		}
		return true;
	}

	bool Write(uint32_t header, uint32_t flags, uint32_t value = 1)
	{
		return Exact(header, flags, s, s >> 32, value, 0)
			&& IntelN100Gen12BatchValidator::IsPipeControlScratchWrite(w + i - 6, 6, s);
	}

	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
	using Stage = Analyzer::RenderStageState;
	Stage::State stages = {};
	Analyzer::VertexWindows windows = {};
	size_t entryBytes = 0;

	bool Urb()
	{
		size_t used;
		if (Analyzer::DecodeVertexAllocation(w + i, n - i, entryBytes, used)
				!= Analyzer::Success)
			return false;
		i += used;
		return true;
	}

	bool Vertex()
	{
		size_t used;
		if (n - i < 9 || w[i] != 0x78100007
			|| Stage::ApplyPacket(w + i, n - i, Stage::kBtpAlignment32Byte, stages, used)
				!= Stage::Success || used != 9)
			return false;
		windows.Set(w[i + 6], w[i + 8]);
		i += used;
		return true;
	}

	bool Setup(bool rectangle, bool composite = false)
	{
		size_t used;
		if (i == n || w[i] != 0x781f0004
			|| Stage::ApplyPacket(w + i, n - i, Stage::kBtpAlignment32Byte, stages, used)
				!= Stage::Success || used != 6)
			return false;
		i += used;
		if (!rectangle) {
			// SBE and SBE_SWIZ are separate packets in a composite draw.
			if (composite)
				StateStep(true);
			if (i == n)
				return composite ? FailComposite(kCompositeFailureSbeSwizTruncated) : false;
			if (w[i] != 0x78510009)
				return composite ? FailComposite(kCompositeFailureSbeSwizHeader) : false;
			if (Stage::ApplyPacket(w + i, n - i, Stage::kBtpAlignment32Byte, stages, used)
				!= Stage::Success || used != 11)
				return composite ? FailComposite(n - i < 11
					? kCompositeFailureSbeSwizTruncated : kCompositeFailureSbeSwizDecode) : false;
			i += used;
		}
		return stages.vertex.enabled != rectangle && (composite
			? Stage::ValidateMeshDraw(stages, false) : Stage::ValidateForDraw(stages))
			&& windows.Fits(entryBytes, stages.sbe);
	}

	bool Fixed(uint32_t header, bool rectangle = false)
	{
		const size_t start = i;
		return Packet(header) && Analyzer::ValidateFixedFunctionPacket(w + start,
			i - start, rectangle) == Analyzer::Success;
	}

	enum PixelUse { Disabled, ColorClear, PixelCoordinates, Interpolated };

	bool Pixel(PixelUse use)
	{
		Stage::PixelInputs inputs;
		if (Stage::DecodePixelInputs(w + i, n - i, inputs) != Stage::Success
			|| inputs.valid != (use != Disabled)
			|| inputs.attributes != (use == ColorClear || use == Interpolated)
			|| inputs.sourceW != (use == PixelCoordinates)
			|| inputs.sourceDepth != (use == PixelCoordinates)
			|| inputs.killsPixel != (use == Interpolated))
			return false;
		i += 2;
		return true;
	}

	bool Access(bool depthWrite, bool doubleSided)
	{
		Rebind::State::Access access;
		if (!Rebind::State::DecodeAccess(w + i, n - i, access) || access.test
			|| access.write != depthWrite || bool(w[i + 1] & 16) != doubleSided)
			return false;
		i += 4;
		return true;
	}

	bool StateStep(bool matched)
	{
		if (matched)
			i = Run::AlignPacket(w, n, i);
		return matched;
	}

	bool ClearState(bool depth, bool mesh)
	{
		auto step = [&](bool matched) { return mesh ? StateStep(matched) : matched; };
		return step(Exact(0x79000002, 0, 0xffffffff, 0))
			&& step(Packet(0x78080007)) && step(Packet(depth ? 0x78090003 : 0x78090005))
			&& step(Packet(0x680b0000)) && step(Packet(0x784a0000)) && step(Packet(0x78560001))
			&& step(Packet(0x78490001)) && step(Packet(0x78490001))
			&& (depth || step(Packet(0x78490001)))
			&& StateStep(Exact(0x780c0000, 0)) && StateStep(Exact(0x784b0000, 15)) && StateStep(Urb())
			&& (depth || (StateStep(Packet(0x78240000)) && StateStep(Fixed(0x784d0000, true))))
			&& StateStep(Packet(0x780e0000)) && StateStep(Access(depth, false))
			&& StateStep(Exact(0x78710002, 0, 0, 0x3f800000))
			&& StateStep(Exact(0x780d0000, 0)) && StateStep(Exact(0x78180000, 1))
			&& StateStep(Vertex()) && StateStep(Packet(0x781b0007)) && StateStep(Fixed(0x781c0003, true))
			&& StateStep(Packet(0x781d0009)) && StateStep(Fixed(0x781e0003, true))
			&& StateStep(Packet(0x78110008))
			&& StateStep(Fixed(0x78120002, true)) && StateStep(Fixed(0x78130002, true))
			&& StateStep(Fixed(0x78500003, true))
			&& StateStep(Setup(true)) && StateStep(Fixed(0x78140000, true)) && StateStep(Packet(0x7820000a))
			&& StateStep(Pixel(depth ? Disabled : ColorClear)) && StateStep(Packet(0x78230000))
			&& StateStep(Fixed(0x786c0004, true))
			&& StateStep(Fixed(0x786d1f00, true)) && StateStep(Exact(0x78260000, 0))
			&& StateStep(Exact(0x78270000, 0))
			&& StateStep(Exact(0x78280000, 0)) && StateStep(Exact(0x78290000, 0))
			&& step(Packet(0x782a0000));
	}

	bool NullGroup()
	{
		if (n - i < 24 || !Rebind::NullSetup(w + i))
			return false;
		i += 24;
		if (i < n && w[i] == 0) // one legal MI_NOOP at the setup-to-sync boundary
			++i;
		return Write(0x7a000004, 0x4000, 0);
	}

	IntelN100Gen12FrameExtent frameExtent = {};

	bool Clear(bool depth, size_t& setup, size_t& primitive, bool mesh = false)
	{
		if (!ClearState(depth, mesh))
			return false;
		setup = i;
		if (depth) {
			Rebind::State::Footprint fp;
			if (!frameExtent.width) {
				if (!Rebind::State::DecodeFrameSetup(w + i, n - i, fp))
					return false;
				frameExtent = {fp.width, fp.height};
			} else if (!Rebind::State::DecodeSetup(w + i, n - i, fp, &frameExtent))
				return false;
			i += Rebind::ClearSetupSyncOffset(w + i, n - i);
			if (!Write(0x7a000004, 0x4000, 0))
				return false;
		} else if (!NullGroup())
			return false;
		if (mesh)
			i = Run::AlignPacket(w, n, i);
		primitive = i;
		const bool rectangle = Exact(0x7b000005, 15, 3, 0, 1, 0, 0);
		return mesh ? StateStep(rectangle) : rectangle;
	}

	bool Bind(Pass& pass, Rebind::Phase phase, bool mesh = false)
	{
		pass.rebind = i;
		if (!Rebind::DecodeClearTransition(w, n, pass.depthSetup, i, phase, s,
				pass.attachments, mesh, pass.colorSetup, &frameExtent))
			return false;
		i += pass.attachments.dwords;
		return true;
	}

	bool DrawState(bool indexed, Result& r)
	{
		if (!((!indexed || Packet(0x78080003)) && Urb()
			&& (indexed || Packet(0x78490001))
			&& Packet(0x784a0000) && Packet(0x78560001) && Packet(0x78550003)
			&& Vertex() && Packet(0x781b0007) && Packet(0x781d0009)
			&& Packet(0x680b0000) && Setup(false)
			&& Packet(0x7820000a) && Pixel(indexed ? Interpolated : PixelCoordinates)
			&& Fixed(0x78120002)
			&& Fixed(0x781e0003) && Packet(0x78210000) && Packet(0x78230000)
			&& (indexed || Packet(0x780f0000)) && Exact(0x784b0000, 4)
			&& Packet(indexed ? 0x78090003 : 0x78090001)
			&& (!indexed || (Packet(0x78490001) && Packet(0x78490001)))
			&& Fixed(0x781c0003) && Packet(0x78110008) && Fixed(0x78130002)
			&& Fixed(0x78500003) && Exact(0x780d0000, 0) && Packet(0x780e0000)
			&& Exact(0x78180000, 0xffff) && Access(false, true)
			&& Exact(0x78710002, 0, 0, 0) && Exact(0x780c0200, indexed ? 0xffffffff : 0)
			&& Fixed(0x786c0004)))
			return false;
		if (indexed) {
			r.indexBuffer = i;
			if (!Packet(0x780a0003) || w[i - 4] != 0xa04 || w[i - 1] != 24)
				return false;
		}
		return Fixed(0x78140000) && Fixed(0x784d0000) && Packet(0x78240000);
	}

	bool RenderFlush()
	{
		const size_t consumed = MeshRenderFlushDwords(w, n, i, s);
		i += consumed;
		return StateStep(consumed != 0);
	}

	// Both fullscreen triangles inherit the 16-bit cut value. Only
	// the first reprograms VF packing. Neither uses an index buffer.
	bool CompositeTriangle(bool warp, size_t& word)
	{
		if (!StateStep(Urb()) || (warp && !StateStep(Exact(0x78490001, 0, 0)))
			|| !StateStep(Exact(0x784a0000, 0x6000c000))
			|| !StateStep(Exact(0x78560001, 0x30008000, 1))
			|| (warp && !StateStep(Exact(0x78550003, 15, 0, 0, 0)))
			|| !StateStep(Vertex())
			|| !StateStep(Packet(0x781b0007))
			|| !StateStep(Packet(0x781d0009))
			|| !StateStep(Packet(0x680b0000))
			|| !StateStep(Setup(false, true))
			|| !StateStep(Packet(0x7820000a))
			|| !StateStep(Pixel(warp ? PixelCoordinates : ColorClear))
			|| !StateStep(Fixed(0x78120002))
			|| !StateStep(Fixed(0x781e0003))
			|| !StateStep(Packet(0x78210000))
			|| !StateStep(Packet(0x78230000))
			|| !StateStep(Exact(0x784b0000, 4))
			|| !StateStep(Exact(0x78090001, 0x7e870000, 0x22220000))
			|| !StateStep(Fixed(0x781c0003))
			|| !StateStep(Packet(0x78110008))
			|| !StateStep(Fixed(0x78130002))
			|| !StateStep(Fixed(0x78500003))
			|| !StateStep(Exact(0x780d0000, 0))
			|| !StateStep(Packet(0x780e0000))
			|| !StateStep(Exact(0x78180000, 0xffff))
			|| !StateStep(Access(false, true))
			|| !StateStep(Exact(0x78710002, 0, 0, 0))
			|| !StateStep(Exact(0x780c0200, 0xffff))
			|| !StateStep(Fixed(0x786c0004))
			|| !StateStep(Exact(0x78140000, warp ? 0x80000040 : 0x80000840))
			|| !StateStep(Fixed(0x784d0000))
			|| !StateStep(Packet(0x78240000))
			|| !Exact(0x78170409, 0, warp ? 0x20000 : 0x10000, 0, 0, 0, 0, 0, 0)
			|| n - i < 2 || !(w[i] | w[i + 1]) || (w[i] & 31))
			return false;
		i += 2;
		StateStep(true);
		if (!StateStep(Fixed(0x786d0100)) || !StateStep(Packet(0x782f0000))
			|| !StateStep(Packet(0x782a0000))
			|| !StateStep(Exact(0x79000002, 0, 0xffffffff, 0)))
			return false;
		word = i;
		return Exact(0x7b000808, 0, 3, 0, 1, 0, 0, 0, 0, 0);
	}

	bool Overlay(bool first)
	{
		return StateStep(Packet(0x78080003) && w[i - 4] == 0x02044010 && w[i - 1] == 64)
			&& (!first || (StateStep(Exact(0x784a0000, 0x60024002))
				&& StateStep(Exact(0x78560001, 0x30020002, 3))
				&& StateStep(Exact(0x78550003, 0x33, 0, 0, 0))))
			&& StateStep(Vertex()) && StateStep(Packet(0x7820000a))
			&& (!first || StateStep(Pixel(Interpolated)))
			&& StateStep(Exact(0x78090003, 0x2850000, 0x11230000, 0x2850008, 0x11230000))
			&& StateStep(Exact(0x78490001, 0, 1)) && Exact(0x78490001, 1, 1);
	}

	bool CompositePasses(Run::Record* records, size_t capacity, Composite& c)
	{
		Pass& b = c.ui;
		if (!RenderFlush() || !StateStep(Clear(false, c.warpSetup, c.warpClear, true))
			|| !StateStep(NullGroup()) || !StateStep(Exact(0x7a000004, 0x1002, 0, 0, 0, 0))
			|| !StateStep(CompositeTriangle(true, c.warp)) || !RenderFlush()
			|| !Clear(true, b.depthSetup, b.depthClear, true)
			|| !StateStep(Write(0x7a000004, 0x105002))
			|| !Clear(false, b.colorSetup, b.colorClear, true)
			|| !StateStep(Bind(b, Rebind::AfterColorClear, true))
			|| !StateStep(CompositeTriangle(false, c.post)))
			return false;
		c.vertexBuffer = i;
		if (!StateStep(Overlay(true)) || !StateStep(Fixed(0x78500003))
			|| !StateStep(Exact(0x780c0200, 0xffffffff)))
			return false;
		c.indexBuffer = i;
		if (!Packet(0x780a0003) || w[i - 4] != 0xa04 || w[i - 1] != 24 || n - i < 25)
			return false;
		for (;;) {
			size_t used = 0, next = i;
			bool capacityExceeded = false;
			if (!Run::Read(w, n, i, records + c.quads, capacity - c.quads, used,
					&capacityExceeded, next, true))
				return capacityExceeded ? FailComposite(kCompositeFailureOverlayCapacity) : false;
			i = next;
			c.quads += used;
			if (w[i] == 0x7a000204)
				break;
			const size_t binding = i;
			// The indexed decoder owns any padding before the first constant.
			if (!Overlay(false) || w[binding + 2] != w[c.vertexBuffer + 2]
				|| w[binding + 3] != w[c.vertexBuffer + 3])
				return false;
		}
		return Terminal(true);
	}

	bool Terminal(bool allowPadding)
	{
		auto step = [&](bool ok) { return allowPadding ? StateStep(ok) : ok; };
		return step(Write(0x7a000204, 0x107001))
			&& step(Exact(0x7a000004, 0x408, 0, 0, 0, 0))
			&& step(Exact(0x7a000004, 0x100002, 0, 0, 0, 0))
			&& Exact(0x7a000004, 0x100200, 0, 0, 0, 0)
			&& (n - i == 1 || (allowPadding && Exact(0))) && Exact(0x05000000) && i == n;
	}

	bool Read(Run::Record* records, size_t capacity, Result& r, bool allowSolid)
	{
		if (!Prologue())
			return false;

		Pass& a = r.passes[0];
		Pass& b = r.passes[1];
		if (!Clear(true, a.depthSetup, a.depthClear) || !Bind(a, Rebind::AfterDepthClear)
			|| !Clear(false, a.colorSetup, a.colorClear))
			return false;
		r.extent = frameExtent;
		r.nullRestore = i;
		if (!NullGroup() || !Exact(0x7a000004, 0x1002, 0, 0, 0, 0)
			|| !DrawState(false, r) || !Packet(0x78170409) || !Fixed(0x786d0100)
			|| !Packet(0x782f0000) || !Packet(0x782a0000)
			|| !Exact(0x79000002, 0, 0xffffffff, 0))
			return false;
		r.fullscreenEntryBytes = entryBytes;
		r.nonIndexed = i;
		if (!Exact(0x7b000808, 0, 3, 0, 1, 0, 0, 0, 0, 0)
			|| !Write(0x7a000204, 0x107003) || !Exact(0x7a000004, 0x408, 0, 0, 0, 0)
			|| !Clear(true, b.depthSetup, b.depthClear) || !Write(0x7a000004, 0x105002)
			|| !Clear(false, b.colorSetup, b.colorClear) || !Bind(b, Rebind::AfterColorClear))
			return false;
		if (a.attachments.depth.base < b.attachments.stencil.base + b.attachments.stencil.bytes
			&& b.attachments.depth.base < a.attachments.stencil.base + a.attachments.stencil.bytes)
			return false;

		if (!DrawState(true, r))
			return false;
		r.indexedEntryBytes = entryBytes;
		r.indexedBegin = i;
		size_t terminal;
		if (!Run::TerminalStart(w, n, terminal)
			|| !IntelN100Gen12BatchValidator::IsPipeControlScratchWrite(w + terminal, 6, s)
			|| w[terminal + 2] != uint32_t(s) || w[terminal + 3] != uint32_t(s >> 32))
			return false;
		r.indexedEnd = terminal;
		if (!Run::Parse(w, r.indexedEnd, i, records, capacity, r.indexedCount)) {
			// Only consumers that handle a separate terminal draw may opt in.
			if (!allowSolid || !Solid::Decode(w, r.indexedEnd, r.solid)
				|| !Run::Parse(w, r.solid.begin, i, records, capacity, r.indexedCount))
				return false;
			r.indexedEnd = r.solid.begin;
		}
		i = n;
		return true;
	}
};
