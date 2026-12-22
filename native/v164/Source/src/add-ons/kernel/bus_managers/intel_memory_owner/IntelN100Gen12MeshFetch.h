// SPDX-License-Identifier: MIT
#pragma once

#include "IntelN100Gen12FrameInputs.h"
#include "IntelN100Gen12PrimitiveDecoder.h"
#include "IntelN100Gen12MeshSources.h"
#include "IntelN100Gen12MeshBindings.h"
#include "IntelN100Gen12MeshMaterials.h"
#include "IntelN100Gen12MeshTextures.h"
#include "IntelN100Gen12MeshPrograms.h"
#include "IntelN100Gen12MeshRaster.h"

// Direct position/UV meshes with optional second UV or float4 color.
// Validates fetches only. Pipeline payloads, actual clear data, immutable
// execution copies and subsequent passes are separate obligations.
template<class VM>
class IntelN100Gen12MeshFetch {
	using Inputs = IntelN100Gen12FrameInputs<VM>;
	using Fetch = IntelN100Gen12FrameFetch;
	using History = Fetch::History;
	using G = IntelN100Gen12Geometry;
	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
	using Stage = Analyzer::RenderStageState;
	using Primitive = IntelN100Gen12PrimitiveDecoder;
	using Range = typename VM::ClientRange;
	using Depth = IntelN100Gen12DepthAttachmentState;

public:
	enum CheckPhase : uint8_t {
		kCheckSuccess, kCheckLease, kCheckDepthMesh, kCheckScratchRange,
		kCheckDepthRange, kCheckStencilRange, kCheckAttachmentAlias,
		kCheckCommandRange, kCheckCommandIdentity, kCheckCommandAlias,
		kCheckInitialWalk, kCheckCompositeEnd, kCheckOverlayCapture,
		kCheckIndexFreeze, kCheckFrozenWalk, kCheckRasterInspect,
		kCheckRasterMismatch, kCheckSourceCapture
	};
	enum CheckLocation : uint8_t {
		kCheckLocationNone, kCheckLocationPacket, kCheckLocationEnd,
		kCheckLocationMeshBoundary
	};
	enum CheckDetail : uint8_t {
		kDetailNone,
		kDetailScratchDepthAlias,
		kDetailScratchStencilAlias,
		kDetailDepthStencilAlias,
		kDetailCommandScratchAlias,
		kDetailCommandDepthAlias,
		kDetailCommandStencilAlias,
		kDetailPendingRectangle,
		kDetailNoDrawBeforeFlush,
		kDetailWalkLease,
		kDetailVertexAllocationDecode,
		kDetailVertexAllocationSize,
		kDetailPacketBounds,
		kDetailPacketState,
		kDetailNoTerminalFlush,
		kDetailDrawState,
		kDetailPrimitiveDecode,
		kDetailInstanceShape,
		kDetailPrimitiveCount,
		kDetailIndexRange,
		kDetailIndexBudget,
		kDetailIndexPrefixMissing,
		kDetailIndexPrefixCapacity,
		kDetailIndexPrefixGrowth,
		kDetailGeometry,
		kDetailGeometryRangeCount,
		kDetailVertexSource,
		kDetailVertexSourceRecord,
		kDetailIndexStorageCapacity,
		kDetailIndexPrefixAlias,
		kDetailIndexSource,
		kDetailIndexCopy,
		kDetailIndexIdentity,
		kDetailConstants,
		kDetailBindingCapture,
		kDetailVertexViews,
		kDetailSourceFreeze,
		kDetailSourceLease,
		kDetailOverlayDepthRange, kDetailOverlayStencilRange,
		kDetailOverlayPlaneAlias, kDetailOverlayVertexAddress,
		kDetailOverlayIndexAddress, kDetailOverlayFetchAlias,
		kDetailOverlayVertexCopy, kDetailOverlayVertexIdentity,
		kDetailRasterDirectCount,
		kDetailRasterIndexedCount,
	};
	struct CheckDiagnostic {
		CheckPhase phase;
		CheckLocation location;
		size_t dwordOffset;
		uint32_t packet;
		uint8_t detail;
	};
	static const char* CheckLocationName(CheckLocation location)
	{
		switch (location) {
			case kCheckLocationNone: return "none";
			case kCheckLocationPacket: return "packet";
			case kCheckLocationEnd: return "end";
			case kCheckLocationMeshBoundary: return "mesh-boundary";
		}
		return "unknown";
	}
	static const char* CheckDetailName(CheckPhase phase, uint8_t detail)
	{
		if (phase == kCheckCompositeEnd)
			return History::CompositeFailureName((typename History::CompositeFailureReason)detail);
		switch (detail) {
			case kDetailNone: return "none";
			case kDetailScratchDepthAlias: return "scratch-depth-alias";
			case kDetailScratchStencilAlias: return "scratch-stencil-alias";
			case kDetailDepthStencilAlias: return "depth-stencil-alias";
			case kDetailCommandScratchAlias: return "command-scratch-alias";
			case kDetailCommandDepthAlias: return "command-depth-alias";
			case kDetailCommandStencilAlias: return "command-stencil-alias";
			case kDetailPendingRectangle: return "pending-rectangle";
			case kDetailNoDrawBeforeFlush: return "no-draw-before-flush";
			case kDetailWalkLease: return "walk-lease";
			case kDetailVertexAllocationDecode: return "vertex-allocation-decode";
			case kDetailVertexAllocationSize: return "vertex-allocation-size";
			case kDetailPacketBounds: return "packet-bounds";
			case kDetailPacketState: return "packet-state";
			case kDetailNoTerminalFlush: return "no-terminal-flush";
			case kDetailDrawState: return "draw-state";
			case kDetailPrimitiveDecode: return "primitive-decode";
			case kDetailInstanceShape: return "instance-shape";
			case kDetailPrimitiveCount: return "primitive-count";
			case kDetailIndexRange: return "index-range";
			case kDetailIndexBudget: return "index-budget";
			case kDetailIndexPrefixMissing: return "index-prefix-missing";
			case kDetailIndexPrefixCapacity: return "index-prefix-capacity";
			case kDetailIndexPrefixGrowth: return "index-prefix-growth";
			case kDetailGeometry: return "geometry";
			case kDetailGeometryRangeCount: return "geometry-range-count";
			case kDetailVertexSource: return "vertex-source";
			case kDetailVertexSourceRecord: return "vertex-source-record";
			case kDetailIndexStorageCapacity: return "index-storage-capacity";
			case kDetailIndexPrefixAlias: return "index-prefix-alias";
			case kDetailIndexSource: return "index-source";
			case kDetailIndexCopy: return "index-copy";
			case kDetailIndexIdentity: return "index-identity";
			case kDetailConstants: return "constants";
			case kDetailBindingCapture: return "binding-capture";
			case kDetailVertexViews: return "vertex-views";
			case kDetailSourceFreeze: return "source-freeze";
			case kDetailSourceLease: return "source-lease";
			case kDetailOverlayDepthRange: return "overlay-depth-range";
			case kDetailOverlayStencilRange: return "overlay-stencil-range";
			case kDetailOverlayPlaneAlias: return "overlay-plane-alias";
			case kDetailOverlayVertexAddress: return "overlay-vertex-address";
			case kDetailOverlayIndexAddress: return "overlay-index-address";
			case kDetailOverlayFetchAlias: return "overlay-fetch-alias";
			case kDetailOverlayVertexCopy: return "overlay-vertex-copy";
			case kDetailOverlayVertexIdentity: return "overlay-vertex-identity";
			case kDetailRasterDirectCount: return "raster-direct-count";
			case kDetailRasterIndexedCount: return "raster-indexed-count";
		}
		return "unknown";
	}

	static bool PrimitiveCountValid(uint32_t topology, uint32_t vertexCount,
		bool indexed, uint32_t stride)
	{
		return vertexCount != 0
			&& ((topology == 1 && !indexed && stride == 28)
				|| (topology == 4 && vertexCount % 3 == 0));
	}

	struct Workspace {
		IntelN100Gen12MeshSources sources;
		IntelN100Gen12MeshBindings bindings;
		IntelN100Gen12MeshMaterials materials;
		IntelN100Gen12MeshTextures textures;
		IntelN100Gen12MeshPrograms programs;
		size_t poolCount;
		// One table pool, one dynamic pool and at most one allocation per surface.
		uint64_t pools[IntelN100Gen12MeshBindings::MaxSurfaces + 2];
		Range excluded[8];
		size_t excludedCount;
		History::Composite composite;
		IntelN100Gen12MeshRaster::Report raster;
		uint8_t overlayVertices[64], overlayIndices[24];
		struct Prefix {
			uint64_t address;
			size_t bytes, offset;
		} prefixes[32];
		size_t used;
		uint8_t indices[4096];
		G::Plan plan;
	};
	struct Result {
		size_t indexed, direct, indexBytes, end, frozenBytes;
	};

	static bool Check(const VM& vm, uint64_t lease, const uint32_t* words,
		size_t count, uint64_t scratch, const Range& command, Workspace& work, Result& out,
		History::Run::Record* overlays = NULL, size_t capacity = 0,
		CheckDiagnostic* diagnostic = NULL)
	{
		if (diagnostic != NULL)
			*diagnostic = {kCheckSuccess, kCheckLocationNone, SIZE_MAX, 0,
				History::kCompositeFailureNone};
		auto reject = [&](CheckPhase phase, CheckLocation location,
				size_t dwordOffset, uint32_t packet, uint8_t detail = 0) {
			if (diagnostic != NULL)
				*diagnostic = {phase, location, dwordOffset, packet, detail};
			return false;
		};
		out = {};
		work.bindings.committed = work.materials.committed = work.poolCount = 0;
		work.textures.planned = false;
		work.textures.committed = 0;
		work.sources.Reset();
		History::Pass pass;
		if (!vm.RootLeaseAllowsAccess(lease))
			return reject(kCheckLease, kCheckLocationNone, SIZE_MAX, 0);
		if (!History::BeginDepthMesh(words, count, scratch, pass))
			return reject(kCheckDepthMesh, kCheckLocationNone, SIZE_MAX, 0);
		const auto& a = pass.attachments;
		auto* r = work.excluded;
		if (!Inputs::Resolve(vm, lease, scratch, 8, true, r[0]))
			return reject(kCheckScratchRange, kCheckLocationNone, SIZE_MAX, 0);
		if (!Inputs::Resolve(vm, lease, a.depth.base, a.depth.bytes, true, r[1]))
			return reject(kCheckDepthRange, kCheckLocationNone, SIZE_MAX, 0);
		if (!Inputs::Resolve(vm, lease, a.stencil.base, a.stencil.bytes, true, r[2]))
			return reject(kCheckStencilRange, kCheckLocationNone, SIZE_MAX, 0);
		if (Inputs::Alias(r[0], r[1]))
			return reject(kCheckAttachmentAlias, kCheckLocationNone, SIZE_MAX, 0, kDetailScratchDepthAlias);
		if (Inputs::Alias(r[0], r[2]))
			return reject(kCheckAttachmentAlias, kCheckLocationNone, SIZE_MAX, 0, kDetailScratchStencilAlias);
		if (Inputs::Alias(r[1], r[2]))
			return reject(kCheckAttachmentAlias, kCheckLocationNone, SIZE_MAX, 0, kDetailDepthStencilAlias);
		if (!Inputs::Resolve(vm, lease, command.requestedAddress, count * 4, false, r[3]))
			return reject(kCheckCommandRange, kCheckLocationNone, SIZE_MAX, 0);
		if (!Inputs::Same(command, r[3]))
			return reject(kCheckCommandIdentity, kCheckLocationNone, SIZE_MAX, 0);
		if (Inputs::Alias(r[3], r[0]))
			return reject(kCheckCommandAlias, kCheckLocationNone, SIZE_MAX, 0, kDetailCommandScratchAlias);
		if (Inputs::Alias(r[3], r[1]))
			return reject(kCheckCommandAlias, kCheckLocationNone, SIZE_MAX, 0, kDetailCommandDepthAlias);
		if (Inputs::Alias(r[3], r[2]))
			return reject(kCheckCommandAlias, kCheckLocationNone, SIZE_MAX, 0, kDetailCommandStencilAlias);

		// Discover the union of each index prefix, then freeze it once.
		// A second walk consumes only these bytes, even across rebinds.
		work.used = 0;
		work.excludedCount = 4;
		const size_t start = pass.rebind + a.dwords;
		IntelN100Gen12MeshFetch scan(vm, lease, work);
		IntelN100Gen12MeshFetch check(vm, lease, work);
		size_t failedDword = SIZE_MAX;
		uint32_t failedPacket = 0;
		if (!scan.Walk(words, count, scratch, start, failedDword, failedPacket))
			return reject(kCheckInitialWalk,
				failedDword < count ? kCheckLocationPacket : kCheckLocationEnd,
				failedDword, failedPacket, scan.failure);
		if (overlays) {
			History::CompositeDiagnostic compositeDiagnostic = {};
			if (!History::EndDepthMesh(words, count, scratch, scan.result.end,
					overlays, capacity, work.composite, &compositeDiagnostic)) {
				const bool packetFailure = compositeDiagnostic.reason
					== History::kCompositeFailureSbeSwizHeader
					|| compositeDiagnostic.reason == History::kCompositeFailureSbeSwizTruncated
					|| compositeDiagnostic.reason == History::kCompositeFailureSbeSwizDecode;
				const CheckLocation compositeLocation = !packetFailure
					? kCheckLocationMeshBoundary : compositeDiagnostic.dwordOffset < count
						? kCheckLocationPacket : kCheckLocationEnd;
				return reject(kCheckCompositeEnd,
					compositeLocation,
					packetFailure ? compositeDiagnostic.dwordOffset : scan.result.end,
					packetFailure ? compositeDiagnostic.packet
						: scan.result.end < count ? words[scan.result.end] : 0,
					compositeDiagnostic.reason);
			}
			const auto& ui = work.composite.ui.attachments.depth;
			if (ui.width != a.depth.width || ui.height != a.depth.height || !check.Overlay(words))
				return reject(kCheckOverlayCapture, kCheckLocationMeshBoundary,
					scan.result.end,
					scan.result.end < count ? words[scan.result.end] : 0, check.failure);
		}
		if (!check.Freeze())
			return reject(kCheckIndexFreeze, kCheckLocationNone, SIZE_MAX, 0, check.failure);
		failedDword = SIZE_MAX;
		failedPacket = 0;
		if (!check.Walk(words, count, scratch, start, failedDword, failedPacket))
			return reject(kCheckFrozenWalk,
				failedDword < count ? kCheckLocationPacket : kCheckLocationEnd,
				failedDword, failedPacket, check.failure);
		if (overlays && !IntelN100Gen12MeshRaster::Inspect(words, count, scratch,
				scan.result.end, work.raster)) {
			work.bindings.committed = 0;
			work.sources.Reset();
			return reject(kCheckRasterInspect, kCheckLocationMeshBoundary,
				scan.result.end,
				scan.result.end < count ? words[scan.result.end] : 0);
		}
		if (overlays && (work.raster.direct != check.result.direct
				|| work.raster.indexed != check.result.indexed)) {
			work.bindings.committed = 0;
			work.sources.Reset();
			return reject(kCheckRasterMismatch, kCheckLocationMeshBoundary,
				scan.result.end,
				scan.result.end < count ? words[scan.result.end] : 0, work.raster.direct != check.result.direct
					? kDetailRasterDirectCount : kDetailRasterIndexedCount);
		}
		if (overlays && !check.CaptureSources(words, count)) {
			work.bindings.committed = 0;
			work.sources.Reset();
			return reject(kCheckSourceCapture, kCheckLocationMeshBoundary,
				scan.result.end,
				scan.result.end < count ? words[scan.result.end] : 0, check.failure);
		}
		out = check.result;
		return true;
	}

	// Called immediately after full fetch validation under the same lease.
	static bool CheckMaterials(const VM& vm, uint64_t lease, const uint32_t* words,
		size_t count, Workspace& work)
	{
		using SBA = IntelN100Gen12StateBaseAddressDecoder;
		using View = IntelN100Gen12FrameView;
		SBA::State state;
		size_t consumed = 0;
		work.materials.committed = work.textures.committed = 0;
		work.textures.planned = false;
		if (!work.bindings.committed || !work.sources.bytes || !vm.RootLeaseAllowsAccess(lease)
			|| !words || count < 35 || SBA::Decode(words + 13, count - 13, state, consumed)
				!= SBA::Success || consumed != 22)
			return false;
		IntelN100Gen12MeshFetch check(vm, lease, work);
		check.frozen = true;
		const auto base = state.dynamicState.address;
		const uint64_t limit = uint64_t(state.dynamicStateSizeUnits) << 12;
		Range heap;
		if (!check.Source(base, 1, heap))
			return false;
		auto disjoint = [&](uint64_t address, size_t size) {
			for (size_t i = 0; i < work.sources.used; ++i) {
				const auto& a = work.sources.spans[i];
				if (address < a.address + a.bytes && a.address < address + size)
					return false;
			}
			return true;
		};
		auto resolve = [&](uint64_t address, size_t size, View::Role role) -> uint64_t {
			Range r, target;
			if (!check.Source(address, size, r)
				|| !disjoint(address, size))
				return 0;
			for (size_t k = 0; k < work.poolCount; ++k) {
				if (work.pools[k] == r.handle)
					return 0;
			}
			if (role == View::Color && (!Inputs::Resolve(vm, lease, address, size, true, target)
				|| !Inputs::Same(r, target)))
				return 0;
			return r.handle;
		};
		auto border = [&](uint32_t offset, uint8_t* dst) {
			const uint64_t address = base + offset;
			Range r, copied;
			if (address < base || !check.Source(address, 16, r) || r.handle != heap.handle
				|| !disjoint(address, 16))
				return false;
			for (size_t k = 0; k < work.bindings.samplerCount; ++k) {
				const auto& s = work.bindings.samplers[k];
				if (uint64_t(offset) < uint64_t(s.offset) + 16 * s.count
					&& uint64_t(s.offset) < uint64_t(offset) + 16)
					return false;
			}
			return vm.CopyClientRangeForSnapshot(lease, address, 16, dst, copied)
				&& Inputs::Same(r, copied);
		};
		auto read = [&](const IntelN100Gen12MeshMaterials::Entry& e, uint8_t* dst) {
			Range r, copied;
			return e.range.bytes == 64 && check.Source(e.range.address, 64, r)
				&& r.handle == e.handle
				&& vm.CopyClientRangeForSnapshot(lease, e.range.address, 64, dst, copied)
				&& Inputs::Same(r, copied);
		};
		if (!work.materials.Check(work.bindings, work.composite, limit, resolve, border, read)
			|| !vm.RootLeaseAllowsAccess(lease)) {
			work.materials.committed = 0;
			return false;
		}
		return true;
	}

	static bool CheckPrograms(const VM& vm, uint64_t lease, const uint32_t* words,
		size_t count, Workspace& work)
	{
		using SBA = IntelN100Gen12StateBaseAddressDecoder;
		SBA::State state;
		size_t consumed = 0;
		work.programs.committed = 0;
		const size_t size = sizeof(work.programs.heap);
		if (!work.materials.committed || !vm.RootLeaseAllowsAccess(lease)
			|| !words || count < 35 || SBA::Decode(words + 13, count - 13, state, consumed)
				!= SBA::Success || consumed != 22 || !state.instruction.modifyEnable
			|| !state.instructionSizeModifyEnable || state.instructionSizeUnits < size / 4096)
			return false;
		const auto base = state.instruction.address;
		IntelN100Gen12MeshFetch check(vm, lease, work);
		check.frozen = true;
		Range heap;
		if (!check.Source(base, size, heap))
			return false;
		for (size_t i = 0; i < work.poolCount; ++i) {
			if (work.pools[i] == heap.handle)
				return false;
		}
		for (size_t i = 0; i < work.sources.used; ++i) {
			if (work.sources.spans[i].handle == heap.handle)
				return false;
		}
		for (size_t i = 0; i < work.bindings.surfaceCount; ++i) {
			if (work.materials.entries[i].handle == heap.handle)
				return false;
		}
		auto copy = [&](uint64_t address, size_t bytes, uint8_t* dst) {
			Range r, copied;
			return address >= base && bytes <= size && address - base <= size - bytes
				&& check.Source(address, bytes, r) && r.handle == heap.handle
				&& vm.CopyClientRangeForSnapshot(lease, address, bytes, dst, copied)
				&& Inputs::Same(r, copied);
		};
		if (!work.programs.Inspect(words, count, work.bindings, work.composite, base, copy)
			|| !vm.RootLeaseAllowsAccess(lease)) {
			work.programs.committed = 0;
			return false;
		}
		return true;
	}

	static bool FreezeTextures(const VM& vm, uint64_t lease, Workspace& work,
		uint8_t* dst, size_t capacity)
	{
		auto& textures = work.textures;
		textures.committed = 0;
		auto copy = [&](const IntelN100Gen12MeshTextures::Span& span, uint8_t* out) {
			Range source, copied;
			return Inputs::Resolve(vm, lease, span.address, span.bytes, false, source)
				&& source.handle == span.handle
				&& vm.CopyClientRangeForSnapshot(lease, span.address, span.bytes, out, copied)
				&& Inputs::Same(source, copied);
		};
		if (!work.materials.committed || !vm.RootLeaseAllowsAccess(lease)
			|| !textures.Freeze(dst, capacity, copy) || !vm.RootLeaseAllowsAccess(lease)) {
			textures.committed = 0;
			return false;
		}
		return true;
	}

private:
	CheckDetail failure = kDetailNone;

	bool Reject(CheckDetail detail)
	{
		failure = detail;
		return false;
	}

	bool Walk(const uint32_t* words, size_t count, uint64_t scratch, size_t i,
		size_t& failedDword, uint32_t& failedPacket)
	{
		const auto reject = [&](size_t dword, CheckDetail detail) {
			failedDword = dword;
			failedPacket = dword < count ? words[dword] : 0;
			return Reject(detail);
		};
		failure = kDetailNone;
		while (i < count) {
			const uint32_t* p = words + i;
			if (History::MeshRenderFlushDwords(words, count, i, scratch) != 0) {
				if (rectangle)
					return reject(i, kDetailPendingRectangle);
				if (!result.indexed && !result.direct)
					return reject(i, kDetailNoDrawBeforeFlush);
				if (!vm.RootLeaseAllowsAccess(lease))
					return reject(i, kDetailWalkLease);
				result.end = i;
				return true;
			}
			if (*p == 0x78580001) {
				size_t used = 0;
				if (Analyzer::DecodeVertexAllocation(p, count - i, entryBytes, used)
						!= Analyzer::Success)
					return reject(i, kDetailVertexAllocationDecode);
				if (rectangle)
					return reject(i, kDetailPendingRectangle);
				if (!used || used > count - i)
					return reject(i, kDetailVertexAllocationSize);
				i += used;
				continue;
			}
			const size_t n = !*p || *p == 0x680b0000 ? 1 : 2 + (*p & 255);
			if (n > count - i)
				return reject(i, kDetailPacketBounds);
			if (!Apply(p, n))
				return reject(i, failure == kDetailNone ? kDetailPacketState : failure);
			i += n;
		}
		return reject(count, kDetailNoTerminalFlush);
	}

	IntelN100Gen12MeshFetch(const VM& vm, uint64_t lease, Workspace& work)
		: vm(vm), lease(lease), work(work) {}

	const VM& vm;
	uint64_t lease;
	Workspace& work;
	Result result = {};
	G::VertexBuffer vb = {};
	G::IndexBuffer ib = {};
	uint32_t stride = 0, mask = 0, sgvs = 0, sgvs2 = 0;
	size_t instances = 0;
	Stage::State stages = {};
	Stage::PixelInputs inputs = {};
	Analyzer::VertexWindows windows = {};
	size_t entryBytes = 0;
	uint32_t vertexPush = 0, pixelPush = 0;
	bool perspective = false;
	bool frozen = false;
	bool pointElements = false, triangles = false, points = false;
	bool depth = false, cut = false, rectangle = false;

	bool Source(uint64_t address, size_t size, Range& r)
	{
		if (frozen) {
			for (size_t k = 0; k < work.used; ++k) {
				const auto& p = work.prefixes[k];
				if (p.address < address + size && address < p.address + p.bytes)
					return false;
			}
		}
		if (!Inputs::Resolve(vm, lease, address, size, false, r))
			return false;
		for (size_t j = 0; j < work.excludedCount; ++j) {
			if (Inputs::Alias(r, work.excluded[j]))
				return false;
		}
		return true;
	}

	bool CaptureSources(const uint32_t* words, size_t count)
	{
		auto resolve = [&](uint64_t address, size_t size) -> uint64_t {
			Range r;
			return Source(address, size, r) ? r.handle : 0;
		};
		auto copy = [&](uint64_t handle, uint64_t address, size_t size, void* dest) {
			Range r, copied;
			return Source(address, size, r) && r.handle == handle
				&& vm.CopyClientRangeForSnapshot(lease, address, size, dest, copied)
				&& Inputs::Same(r, copied);
		};
		auto direct = [&](const IntelN100Gen12MeshSources::Span& a, uint8_t* dest) {
			return copy(a.handle, a.address, a.bytes, dest);
		};
		// Do not allow an indirect view to reinterpret the frozen descriptor
		// or sampler pools. Direct constants may share the dynamic pool
		// only at disjoint offsets, checked below.
		auto& pools = work.pools;
		auto& poolCount = work.poolCount;
		auto indirect = [&](uint64_t handle, uint64_t address, size_t size, void* dest) {
			size_t k = 0;
			while (k < poolCount && pools[k] != handle)
				++k;
			if (k == poolCount) {
				if (k == sizeof(pools) / sizeof(*pools))
					return false;
				pools[poolCount++] = handle;
			}
			// A dynamic allocation may contain both constants and sampler
			// records, but their captured byte ranges must be disjoint.
			for (size_t i = 0; i < work.sources.used; ++i) {
				const auto& a = work.sources.spans[i];
				if (address < a.address + a.bytes && a.address < address + size)
					return false;
			}
			return copy(handle, address, size, dest);
		};
		auto raw = [&](uint64_t address, size_t size) -> uint64_t {
			const auto handle = resolve(address, size);
			for (size_t i = 0; i < poolCount; ++i) {
				if (handle == pools[i])
					return 0;
			}
			return handle;
		};
		if (!work.sources.Constants(words, count, resolve))
			return Reject(kDetailConstants);
		if (!work.bindings.Capture(words, count, resolve, indirect))
			return Reject(kDetailBindingCapture);
		if (!work.sources.VertexViews(work.bindings, words, count, raw))
			return Reject(kDetailVertexViews);
		if (!work.sources.Freeze(direct))
			return Reject(kDetailSourceFreeze);
		if (!vm.RootLeaseAllowsAccess(lease))
			return Reject(kDetailSourceLease);
		return true;
	}

	bool Overlay(const uint32_t* words)
	{
		const auto& c = work.composite;
		for (size_t i = 0; i < 2; ++i) {
			const auto& a = c.ui.attachments;
			const auto& plane = i ? a.stencil : a.depth;
			auto& r = work.excluded[work.excludedCount];
			if (!Inputs::Resolve(vm, lease, plane.base, plane.bytes, true, r))
				return Reject(i == 0 ? kDetailOverlayDepthRange : kDetailOverlayStencilRange);
			for (size_t j = 0; j < work.excludedCount; ++j) {
				if (Inputs::Alias(r, work.excluded[j]))
					return Reject(kDetailOverlayPlaneAlias);
			}
			++work.excludedCount;
		}
		G::VertexBuffer vertices = {0, 0, sizeof(work.overlayVertices), 16};
		G::IndexBuffer indices = {0, sizeof(work.overlayIndices), 4};
		Range v, ibRange, copy;
		if (!Fetch::Address(words + c.vertexBuffer + 2, vertices.byteSize, vertices.gpuAddress))
			return Reject(kDetailOverlayVertexAddress);
		if (!Fetch::Address(words + c.indexBuffer + 2, indices.byteSize, indices.gpuAddress))
			return Reject(kDetailOverlayIndexAddress);
		if (!Source(vertices.gpuAddress, vertices.byteSize, v))
			return Reject(kDetailVertexSource);
		if (!Source(indices.gpuAddress, indices.byteSize, ibRange))
			return Reject(kDetailIndexSource);
		if (Inputs::Alias(v, ibRange))
			return Reject(kDetailOverlayFetchAlias);
		if (!vm.CopyClientRangeForSnapshot(lease, indices.gpuAddress, indices.byteSize,
				work.overlayIndices, copy))
			return Reject(kDetailIndexCopy);
		if (!Inputs::Same(ibRange, copy))
			return Reject(kDetailIndexIdentity);
		if (!vm.CopyClientRangeForSnapshot(lease, vertices.gpuAddress, vertices.byteSize,
				work.overlayVertices, copy))
			return Reject(kDetailOverlayVertexCopy);
		if (!Inputs::Same(v, copy))
			return Reject(kDetailOverlayVertexIdentity);
		work.excluded[work.excludedCount++] = v;
		work.excluded[work.excludedCount++] = ibRange;
		const G::VertexElement element = {0, 0, 16, 4};
		if (G::Analyze(Fetch::IndexedDraw(), &indices, work.overlayIndices, indices.byteSize,
				&vertices, 1, &element, 1, work.plan) != G::Success)
			return Reject(kDetailGeometry);
		if (work.plan.vertexRangeCount != 1)
			return Reject(kDetailGeometryRangeCount);
		return true;
	}

	bool Freeze()
	{
		for (size_t i = 0; i < work.used; ++i) {
			auto& p = work.prefixes[i];
			if (p.bytes > sizeof(work.indices) - result.frozenBytes)
				return Reject(kDetailIndexStorageCapacity);
			for (size_t j = 0; j < i; ++j) {
				const auto& q = work.prefixes[j];
				if (p.address < q.address + q.bytes && q.address < p.address + p.bytes)
					return Reject(kDetailIndexPrefixAlias);
			}
			Range range, copied;
			p.offset = result.frozenBytes;
			if (!Source(p.address, p.bytes, range))
				return Reject(kDetailIndexSource);
			if (!vm.CopyClientRangeForSnapshot(lease, p.address, p.bytes,
					work.indices + p.offset, copied))
				return Reject(kDetailIndexCopy);
			if (!Inputs::Same(range, copied))
				return Reject(kDetailIndexIdentity);
			result.frozenBytes += p.bytes;
		}
		frozen = true;
		return true;
	}

	// These are dispatch and interpolation constraints, not proof of
	// the linked code or of the contents of the referenced tables.
	bool Interface() const
	{
		const auto& v = stages.vertex;
		const auto& f = stages.pixel;
		// The two-slot VS layout carries two dynamic GRFs and one
		// to three external GRFs. The single-UV layouts also use PS push.
		const uint32_t attributes = stages.sbe.outputAttributeCount;
		if (points ? (stride != 28 || attributes != 2)
			: (stride == 20 ? (attributes != 1 && attributes != 2)
				: attributes != 3))
			return false;
		const uint32_t external = stride == 20 ? 3 - attributes : 3;
		const uint32_t expectedVertexPush = points ? 0x10002u
			: (external << 16) | 2;
		// A colored single-UV vertex can also transform its coordinates
		// using a three-GRF uniform prefix. MeshSources bounds that
		// prefix against the active view. MeshPrograms checks both slot
		// sizes against the decoded shader before image preparation.
		const bool extendedColor = !points && stride == 20 && attributes == 2
			&& vertexPush == 0x30002u;
		return (vertexPush == expectedVertexPush || extendedColor)
			&& pixelPush == (stride == 20 ? 0x10000u : 0u)
			&& entryBytes && windows.Fits(entryBytes, stages.sbe)
			&& Stage::ValidateMeshDraw(stages, points) && stages.sbe.stateKnown
			&& stages.sbeSwiz.stateKnown && !windows.clipMask && !windows.cullMask
			&& v.stateKnown && v.enabled && v.simd8DispatchEnabled && !v.accessesUav
			&& v.bindingTablePointerKnown && v.bindingTableEntryCount == 2
			&& f.stateKnown && f.active && (points || f.samplerPointerKnown) && f.bindingTablePointerKnown
			&& f.bindingTableEntryCount == (points ? 1 : stride == 28 ? 5 : 3)
			&& f.dispatchEnabled[0] && !f.dispatchEnabled[1] && !f.dispatchEnabled[2]
			&& !((v.kernelStartPointer | f.kernelStartPointer[0]) & 63)
			&& f.kernelStartPointer[1] == f.kernelStartPointer[0]
			&& f.kernelStartPointer[2] == f.kernelStartPointer[0]
			&& inputs.valid && inputs.attributes && !inputs.sourceW && !inputs.sourceDepth
			&& perspective;
	}

	bool Draw(const uint32_t* p, size_t n)
	{
		Primitive::Draw draw;
		const size_t elements = points || stride == 20 ? 2 : 3;
		if (points != pointElements || !Interface() || !depth || (triangles == points) || !stride
			|| vb.stride != stride || instances != elements
			|| sgvs != elements || sgvs2 != elements
			|| mask != (points ? 0xf7u : stride == 20 ? 0x37u
				: stride == 28 ? 0x337u : 0x3f7u))
			return Reject(kDetailDrawState);
		if (Primitive::Decode(p, n, draw) != Primitive::Success)
			return Reject(kDetailPrimitiveDecode);
		if (draw.instanceCount != 1 || draw.firstInstance)
			return Reject(kDetailInstanceShape);
		const auto& d = draw.geometry;
		const uint32_t vertexCount = d.indexed ? d.indexCount : d.vertexCount;
		if (!PrimitiveCountValid(points ? 1 : 4,
				vertexCount, d.indexed, stride))
			return Reject(kDetailPrimitiveCount);
		G::IndexSnapshotRange need = {};
		Range r = {};
		const uint8_t* snapshot = NULL;
		if (d.indexed) {
			if (!cut || !d.indexCount || G::GetIndexSnapshotRange(d, &ib, need) != G::Success)
				return Reject(kDetailIndexRange);
			if (need.byteSize > G::kMaxIndexSnapshotBytes - result.indexBytes)
				return Reject(kDetailIndexBudget);
			result.indexBytes += need.byteSize;
			++result.indexed;
			size_t k = 0;
			while (k < work.used && work.prefixes[k].address != need.gpuAddress)
				++k;
			if (k == work.used) {
				if (frozen)
					return Reject(kDetailIndexPrefixMissing);
				if (k == sizeof(work.prefixes) / sizeof(work.prefixes[0]))
					return Reject(kDetailIndexPrefixCapacity);
				work.prefixes[work.used++] = {need.gpuAddress, need.byteSize, 0};
			}
			auto& prefix = work.prefixes[k];
			if (need.byteSize > prefix.bytes) {
				if (frozen)
					return Reject(kDetailIndexPrefixGrowth);
				prefix.bytes = need.byteSize;
			}
			if (frozen)
				snapshot = work.indices + prefix.offset;
		} else
			++result.direct;
		if (!frozen)
			return true;
		// All accepted elements are contiguous floats covering the full stride.
		const G::VertexElement packed = {0, 0, stride, 4};
		if (G::Analyze(d, d.indexed ? &ib : NULL, snapshot,
				need.byteSize, &vb, 1, &packed, 1, work.plan, d.indexed) != G::Success)
			return Reject(kDetailGeometry);
		if (work.plan.vertexRangeCount != 1)
			return Reject(kDetailGeometryRangeCount);
		const auto& span = work.plan.vertexRanges[0];
		if (!Source(span.gpuAddress, span.byteSize, r))
			return Reject(kDetailVertexSource);
		if (work.excludedCount != 4 && !work.sources.Add(r.handle, span.gpuAddress, span.byteSize))
			return Reject(kDetailVertexSourceRecord);
		return true;
	}

	bool Apply(const uint32_t* p, size_t n)
	{
		// Only an exact MI_NOOP can intervene before the primitive.
		if (rectangle && *p != 0 && *p != 0x7b000808)
			return Reject(kDetailPendingRectangle);
		switch (*p) {
			case 0x78080003:
				vb = {0, 0, p[4], p[1] & 0xfff};
				return p[1] == (0x02044000u | vb.stride)
					&& Fetch::Address(p + 2, p[4], vb.gpuAddress);
			case 0x780a0003:
				ib = {0, p[4], 2};
				return p[1] == 0x904 && Fetch::Address(p + 2, p[4], ib.gpuAddress);
			case 0x78090003:
			case 0x78090005:
				instances = 0;
				if (p[1] != 0x02400000 || p[2] != 0x11130000)
					return false;
				pointElements = n == 5 && p[3] == 0x0200000c && p[4] == 0x11110000;
				if (pointElements) {
					stride = 28;
					return true;
				}
				if (p[3] == 0x0285000c && p[4] == 0x11230000) {
					stride = n == 5 ? 20 : 28;
					return n == 5 || (p[5] == 0x02850014 && p[6] == 0x11230000);
				}
				stride = 36;
				return n == 7 && p[3] == 0x0200000c && p[4] == 0x11110000
					&& p[5] == 0x0285001c && p[6] == 0x11230000;
			case 0x78490001:
				return p[1] == instances++ && p[2] == 1;
			case 0x784a0000:
				sgvs = p[1] == 0x60034003 ? 3 : 2;
				return sgvs == 3 || p[1] == 0x60024002;
			case 0x78560001:
				sgvs2 = p[1] == 0x30030003 ? 3 : 2;
				return (sgvs2 == 3 || p[1] == 0x30020002) && p[2] == sgvs2 + 1;
			case 0x78550003:
				mask = p[1];
				return !p[2] && !p[3] && !p[4];
			case 0x784b0000:
				triangles = p[1] == 4;
				points = p[1] == 1;
				return triangles || points;
			case 0x780c0200:
				cut = p[1] == 0xffff;
				return cut;
			case 0x784e0002: {
				depth = Depth::DecodeMeshAccess(p, n);
				return depth;
			}
			case 0x79000002:
				rectangle = !p[1] && p[2] == 0xffffffff && !p[3];
				return rectangle;
			case 0x7b000808:
				if (!rectangle)
					return false;
				rectangle = false;
				return Draw(p, n);
			case 0x78150409:
				vertexPush = p[2];
				return true;
			case 0x78170409:
				pixelPush = p[2];
				return true;
			case 0x78100007:
			case 0x7820000a:
				if (*p == 0x78100007)
					vertexPush = 0;
				else
					pixelPush = 0;
				if (p[4] || p[5])
					return false;
				if (*p == 0x78100007)
					windows.Set(p[6], p[8]);
				[[fallthrough]];
			case 0x781f0004:
			case 0x78510009:
			case 0x78260000:
			case 0x782f0000:
			case 0x782a0000: {
				size_t decoded = 0;
				return Stage::ApplyPacket(p, n, Stage::kBtpAlignment32Byte, stages, decoded)
					== Stage::Success && decoded == n;
			}
			case 0x784f0000:
				return Stage::DecodePixelInputs(p, n, inputs) == Stage::Success;
			case 0x78140000:
				perspective = p[1] == 0x80000840;
				return perspective;
			case 0x781b0007:
			case 0x781c0003:
			case 0x781d0009:
			case 0x78110008:
			case 0x781e0003:
				for (size_t j = 1; j < n; ++j) {
					if (p[j])
						return false;
				}
				return true;
			// These packets do not update direct fetch state. They still
			// require independent pipeline and indirect resource validation.
			case 0: case 0x680b0000: case 0x78120002: case 0x78210000:
			case 0x78230000: case 0x780f0000: case 0x78130002: case 0x78500003:
			case 0x780d0000: case 0x780e0000: case 0x78180000: case 0x78710002:
			case 0x786c0004: case 0x784d0000: case 0x78240000:
			case 0x786d1000:
				return true;
			default:
				return false;
		}
	}
};
