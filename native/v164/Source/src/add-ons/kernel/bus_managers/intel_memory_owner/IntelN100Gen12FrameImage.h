// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100SubmissionArena.h"
#include "IntelN100Gen12OwnerSnapshot.h"
#include "IntelN100Gen12FrameState.h"
#include "IntelN100Gen12MeshImage.h"
#include "IntelN100Gen12IndexedStream.h"
#include "IntelN100Gen12LinkedShaderPolicy.h"
#include "IntelN100Gen12TransferCompletion.h"

// Host assembly of a contiguous owner image. All buffers must be separate,
// caller-owned heap storage. Only a successful Build exposes a segment list.
// No binding, queue admission or GPU execution occurs here.
template<class VM>
class IntelN100Gen12FrameImage {
public:
	using State = IntelN100Gen12FrameState<VM>;
	using Surface = typename State::Surface;
	using Data = typename Surface::Data;
	using Images = typename Data::Images;
	using Materials = typename Images::Materials;
	using History = typename Surface::History;
	using Slot = typename State::Slot;
	enum { Count = 16, Page = State::Page, PlaneAlignment = IntelN100Gen12DepthAttachmentState::kBaseAlignment };
	struct Layout {
		typename Images::Layout images;
		Slot arena, data;
		size_t command, tables, inputs, bytes, temporaryBytes;
	};
	struct Output {
		typename VM::OwnerImageSegment segments[Count] = {};
		size_t bytes = 0, committed = 0;
	};

	static bool Plan(uint64_t base, size_t dwords, size_t draws, Layout& layout, size_t runs = 2,
		bool solid = false, IntelN100Gen12FrameExtent extent = {256, 256})
	{
		layout = {};
		const uint64_t limit = UINT64_C(1) << 47;
		if (!extent.FitsFrame() || !base || base % Page || base >= limit || !dwords || dwords > History::Run::MaxCommands
			|| !Materials::TailBytes(runs) || draws < runs || draws > Data::Max)
			return false;
		Layout p = {};
		p.command = Round(dwords * 4);
		// Five early tables, a vertex pair per draw, three descriptors per material.
		p.tables = Surface::TableBytes + (7 + draws * 2 + 3 * runs + (solid ? 3 : 0)) * 64;
		p.inputs = Data::Vertex + (draws - 1) * Data::Uniforms::Stride
			+ Data::Uniforms::Span + draws * 32 + (solid ? Data::Uniforms::Stride : 0);
		p.arena = {base, p.command + State::Tables + Round(p.tables) + Page};
		const uint64_t data = base + p.arena.bytes;
		uint64_t cursor = (data + p.inputs + PlaneAlignment - 1) & ~uint64_t(PlaneAlignment - 1);
		p.data = {data, cursor - data};
		auto place = [&](Slot& slot, size_t bytes) {
			slot = {cursor, bytes};
			cursor += bytes;
		};
		const size_t rgba = extent.RgbaOrDepth().Bytes();
		// Two D32/S8 pairs, two color targets and the fullscreen source.
		p.temporaryBytes = 5 * rgba + 2 * extent.Stencil().Bytes();
		for (auto& pair : p.images.depthStencil)
			place(pair, rgba + extent.Stencil().Bytes());
		for (auto& color : p.images.color)
			place(color, rgba);
		place(p.images.sampled[0], rgba);
		place(p.images.sampled[1], Materials::FirstMapping);
		place(p.images.sampled[2], Materials::TailBytes(runs));
		if (cursor > limit)
			return false;
		p.bytes = cursor - base;
		layout = p;
		return true;
	}

	// Compute the minimum page count before allocating backing. Place the
	// first depth plane on a 64 KiB boundary without padding the data beyond
	// its final page. Build repeats the parse and range check under the lease.
	static bool PlanSnapshot(const VM& vm, uint64_t lease, const IntelN100SubmissionArena& arena,
		uint64_t ticket, const typename VM::ClientRange& selection, uint64_t scratch,
		typename History::Run::Record* records, size_t capacity, Layout& out)
	{
		out = {};
		const void* snapshot = NULL;
		size_t bytes = 0;
		if (!arena.GetSnapshot(vm, lease, ticket, selection, &snapshot, &bytes)
			|| !bytes || bytes % sizeof(uint32_t) || selection.offset % sizeof(uint32_t))
			return false;
		const size_t count = bytes / sizeof(uint32_t);
		typename History::Result h;
		Layout p;
		if (!History::Parse(static_cast<const uint32_t*>(snapshot), count, scratch,
				records, capacity, h, true))
			return false;
		const size_t runs = Materials::Runs(records, h.indexedCount);
		if (!Plan(PlaneAlignment, count, h.indexedCount, p, runs, h.solid.present, h.extent))
			return false;
		const size_t offset = p.arena.bytes + Round(p.inputs);
		const size_t required = p.bytes - p.data.bytes + Round(p.inputs);
		uint64_t base;
		if (!vm.FindOwnerRangeForLease(lease, required, PlaneAlignment, offset, base)
			|| !Plan(base, count, h.indexedCount, p, runs, h.solid.present, h.extent) || p.bytes != required
			|| p.images.depthStencil[0].base != base + offset)
			return false;
		out = p;
		return true;
	}

	// CPU preparation shared by draw preflight and the owner image builder.
	// Only a successful return exposes a complete state. No binding occurs.
	static bool AssembleSnapshot(const VM& vm, uint64_t lease, const IntelN100SubmissionArena& arena,
		uint64_t ticket, const typename VM::ClientRange& selection, uint64_t scratch,
		uint64_t base, size_t capacity, typename State::Workspace& work, Layout& p)
	{
		work.committed = 0;
		work.lease = work.commandAddress = work.mapCount = 0;
		const void* snapshot = NULL;
		size_t bytes = 0;
		if (!arena.GetSnapshot(vm, lease, ticket, selection, &snapshot, &bytes)
			|| !bytes || bytes % sizeof(uint32_t) || selection.offset % sizeof(uint32_t))
			return false;
		const auto* words = static_cast<const uint32_t*>(snapshot);
		const size_t count = bytes / sizeof(uint32_t);
		typename History::Result h;
		if (!History::Parse(words, count, scratch, work.programs.work, Data::Max, h, true)
			|| !Plan(base, count, h.indexedCount, p, Materials::Runs(work.programs.work, h.indexedCount),
				h.solid.present, h.extent)
			|| capacity < p.bytes
			|| !vm.OwnerRangeAvailableForLease(lease, base, p.bytes)
			|| !State::Assemble(vm, lease, words, count, scratch, p.images, p.data, p.arena, work))
			return false;
		const auto& s = work.surface;
		const auto& c = s.data.images.capture;
		if (s.committed != p.tables || s.data.committed != p.inputs || work.committed != count
			|| c.committed != h.indexedCount || !vm.RootLeaseAllowsAccess(lease))
			return false;
		return true;
	}

	// Hold the arena lock throughout Build. Once copied, the owner image
	// and its retained workspace have no references into the staging slot.
	static bool Build(const VM& vm, uint64_t lease, const IntelN100SubmissionArena& arena,
		uint64_t ticket, const typename VM::ClientRange& selection,
		uint64_t scratch, uint64_t base, uint8_t* image, size_t capacity,
		typename State::Workspace& work, Output& out)
	{
		// Do not destroy the caller's unbind records on a duplicate build.
		for (const auto& part : out.segments) {
			if (part.bound || part.handle)
				return false;
		}
		out.bytes = out.committed = 0;
		for (auto& part : out.segments)
			part = {};
		Layout p;
		if (!image) {
			work.committed = 0;
			work.lease = work.commandAddress = work.mapCount = 0;
			return false;
		}
		if (!AssembleSnapshot(vm, lease, arena, ticket, selection, scratch, base,
				capacity, work, p))
			return false;
		size_t cursor = 0, n = 0;
		auto add = [&](const void* source, size_t length, size_t span, bool write) {
			if (!length || length > span || span % Page || span > p.bytes - cursor || n >= Count)
				return false;
			auto& part = out.segments[n++];
			part.command = cursor == 0;
			part.gpuWrites = write;
			part.imageOffset = cursor;
			part.logicalBytes = length;
			part.mappingBytes = span;
			memcpy(image + cursor, source, length);
			memset(image + cursor + length, 0, span - length);
			cursor += span;
			return true;
		};
		if (!Visit(work, p, add) || cursor != p.bytes || n != Count || !vm.RootLeaseAllowsAccess(lease))
			return false;
		out.bytes = cursor;
		out.committed = n;
		return true;
	}

	using Stream = IntelN100Gen12IndexedStream;
	using Analyzer = Stream::A;
	struct Inspection {
		struct View {
			const void* cpuAddress;
			uint64_t gpuAddress;
			size_t logicalBytes;
		} views[Count];
		struct ScopedViews {
			Inspection& proof;
			~ScopedViews()
			{
				for (auto& view : proof.views)
					view = {};
			}
		};
		typename State::Programs::VertexCopy vertexScratch;
		Analyzer::Workspace analyzer;
		IntelN100Gen12FrameFetch::Plan fetchScratch;
		Analyzer::StagedDrawAnalysis temporary;
		Stream::Run::Record records[Stream::Run::MaxRecords];
		Stream::Output run;
		IntelN100Gen12FrameInterpolation::Report link;
	};

	// Read only the assembled logical ranges. These views carry no mapping
	// or ownership information and cannot stand in for CheckBound.
	static bool InspectAssembly(const VM& vm, uint64_t lease, const typename State::Workspace& work,
		Inspection& proof)
	{
		typename Inspection::ScopedViews clear{proof};
		proof.run = {};
		proof.link = {};
		const auto& c = work.surface.data.images.capture;
		Layout p;
		if (!lease || work.lease != lease || !vm.RootLeaseAllowsAccess(lease)
			|| !Plan(work.commandAddress, work.committed, c.committed, p, c.uniforms.tables.materialsUsed,
				c.uniforms.tables.direct.plan.history.solid.present, c.uniforms.tables.direct.plan.history.extent)
			|| p.tables != work.surface.committed || p.inputs != work.surface.data.committed)
			return false;
		size_t n = 0, cursor = 0;
		auto collect = [&](const void* source, size_t length, size_t span, bool) {
			if (n >= Count || !length || length > span || span > p.bytes - cursor)
				return false;
			proof.views[n++] = {source, work.commandAddress + cursor, length};
			cursor += span;
			return true;
		};
		return Visit(work, p, collect) && n == Count && cursor == p.bytes
			&& InspectContents(vm, lease, work, p, proof);
	}

	// The VM verifies mappings and permissions. Check logical lengths,
	// contents and padding against the retained assembly before parsing
	// the bound command with its own immutable index storage.
	static bool CheckBound(const VM& vm, uint64_t lease, const typename State::Workspace& work,
		const Output& image, Inspection& proof)
	{
		typename Inspection::ScopedViews clear{proof};
		proof.run = {};
		proof.link = {};
		const auto& c = work.surface.data.images.capture;
		const auto* parts = image.segments;
		Layout p;
		if (!lease || lease != work.lease || image.committed != Count
			|| vm.RootStateFor(lease) != VM::RootLeaseAcquired
			|| !Plan(work.commandAddress, work.committed, c.committed, p, c.uniforms.tables.materialsUsed,
				c.uniforms.tables.direct.plan.history.solid.present, c.uniforms.tables.direct.plan.history.extent)
			|| p.bytes != image.bytes || p.tables != work.surface.committed
			|| p.inputs != work.surface.data.committed
			|| !vm.KernelOwnedImageMatches(parts[0].cpuAddress, work.commandAddress,
				image.bytes, image.bytes, parts, Count))
			return false;
		size_t n = 0;
		auto same = [&](const void* source, size_t length, size_t span, bool write) {
			if (n >= Count)
				return false;
			const auto& part = parts[n];
			proof.views[n++] = {part.cpuAddress, part.gpuAddress, part.logicalBytes};
			const auto* bytes = static_cast<const uint8_t*>(part.cpuAddress);
			if (part.logicalBytes != length || part.mappingBytes != span || part.gpuWrites != write
				|| memcmp(bytes, source, length))
				return false;
			for (size_t i = length; i < span; ++i) {
				if (bytes[i])
					return false;
			}
			return true;
		};
		if (!Visit(work, p, same) || n != Count)
			return false;
		return InspectContents(vm, lease, work, p, proof);
	}

	// Validate the five active programs as a unit. CheckBound re-derives
	// dispatch and runs the instruction decoders on the immutable image,
	// including URB, push, interpolation, sampler and literal read bounds.
	// The extra constraints below require the actual consumer linkage.
	static bool ValidateBoundShaders(const VM& vm, uint64_t lease,
		const typename State::Workspace& work, const Output& image, Inspection& proof)
	{
		if (!CheckBound(vm, lease, work, image, proof))
			return false;
		using Linked = IntelN100Gen12LinkedShaderPolicy;
		const auto& parts = image.segments;
		const auto* heap = static_cast<const uint8_t*>(parts[2].cpuAddress);
		const auto& u = work.programs.uploads;
		const auto& tables = parts[4];
		const auto* data = static_cast<const uint8_t*>(tables.cpuAddress);
		auto target = [&](unsigned pass) {
			using View = IntelN100Gen12FrameView;
			const auto table = work.programs.clearTable[pass];
			if (table >= Surface::TableBytes || table % 32)
				return false;
			uint32_t descriptor;
			memcpy(&descriptor, data + table, sizeof(descriptor));
			View::Range range;
			const auto& color = parts[11 + pass];
			return descriptor >= Surface::TableBytes && !(descriptor % 64)
				&& descriptor <= tables.logicalBytes - 64
				&& View::Decode(data + descriptor, 64, View::Color, range, false,
					work.surface.data.images.capture.uniforms.tables.direct.plan.history.extent)
				&& color.gpuWrites && range.address == color.gpuAddress
				&& range.bytes == color.logicalBytes;
		};
		if (!parts[2].gpuWrites && !tables.gpuWrites && target(0) && target(1)
			&& Linked::Indexed(proof.link, heap + u[0].offset, u[0].length)
			&& Linked::PositionIndex(heap + u[2].offset, State::Programs::CodeBytes)
			&& Linked::FullscreenPixel(heap + u[3].offset, u[3].length)
			&& Linked::Clear(heap + u[4].offset, u[4].length)
			&& vm.RootStateFor(lease) == VM::RootLeaseAcquired)
			return true;
		proof.link = {};
		proof.run = {};
		return false;
	}

private:
	static bool InspectContents(const VM& vm, uint64_t lease, const typename State::Workspace& work,
		const Layout& p, Inspection& proof)
	{
		const auto& c = work.surface.data.images.capture;
		const auto* parts = proof.views;
		struct Ranges {
			const typename Inspection::View* parts;
		} ranges = {parts};
		auto check = [](void* ctx, uint64_t address, size_t bytes) {
			const auto* slots = static_cast<Ranges*>(ctx)->parts;
			const unsigned allowed[] = {3, 5, 6, 7, 8, 9, 10};
			for (unsigned i : allowed) {
				if (IntelN100Gen12FrameView::Fits({address, bytes}, slots[i].gpuAddress,
						slots[i].logicalBytes))
					return true;
			}
			return false;
		};
		auto read = [](void* ctx, uint64_t address, size_t bytes, const uint8_t*& copy, size_t& size) {
			const auto& data = static_cast<Ranges*>(ctx)->parts[6];
			if (address != data.gpuAddress + Data::Index || bytes != 24
				|| !IntelN100Gen12FrameView::Fits({address, bytes}, data.gpuAddress, data.logicalBytes))
				return false;
			copy = static_cast<const uint8_t*>(data.cpuAddress) + Data::Index;
			size = bytes;
			return true;
		};
		const Analyzer::BatchView view = {parts[0].gpuAddress,
			static_cast<const uint32_t*>(parts[0].cpuAddress), parts[0].logicalBytes};
		using Programs = typename State::Programs;
		using Link = IntelN100Gen12FrameInterpolation;
		const auto& vs = work.programs.uploads[0];
		const auto& ps = work.programs.uploads[1];
		const auto& code = parts[2];
		const auto& data = parts[6];
		const auto* heap = static_cast<const uint8_t*>(code.cpuAddress);
		const auto* inputs = static_cast<const uint8_t*>(data.cpuAddress);
		const auto& direct = c.uniforms.tables.direct;
		// Reparse programs and dispatch together from the selected views.
		Link::Report link;
		if (!State::CheckPassPrograms(heap, code.logicalBytes, code.gpuAddress, p.images, work)
			|| !Link::InspectLinked(proof.fetchScratch, view.dwords, work.committed,
				parts[3].gpuAddress,
				proof.records, Stream::Run::MaxRecords, heap + vs.offset, vs.length,
				heap + ps.offset, ps.length, link, vs.offset, ps.offset)
			|| proof.fetchScratch.history.fullscreenEntryBytes != direct.plan.history.fullscreenEntryBytes
			|| !Programs::MatchDispatch(view.dwords, work.committed, proof.fetchScratch.history,
				proof.records, work.programs)
			|| !Programs::MatchSourceBytes(heap, code.logicalBytes, work.programs, proof.vertexScratch)
			|| link.indexedDraws != c.committed || data.gpuAddress != p.data.base
			|| !State::CheckIndexedBindings(link, proof.records, p.images, p.data, work)
			|| parts[5].logicalBytes != Page || direct.fullscreen.range.requestedBytes != 64
			|| memcmp(static_cast<const uint8_t*>(parts[5].cpuAddress) + State::FullscreenPush,
				direct.fullscreen.data, 64)
			|| direct.vertices[8].range.requestedBytes != 64 || direct.index.range.requestedBytes != 24
			|| memcmp(inputs + Data::Index - 64, direct.vertices[8].data, 64)
			|| memcmp(inputs + Data::Index, direct.index.data, 24))
			return false;
		// Compare offsets, not attachment addresses, because each pass
		// has been relocated. An unchanged end does not prove the start.
		for (unsigned i = 0; i < 2; ++i) {
			const auto& parsed = proof.fetchScratch.history.passes[i];
			const auto& retained = direct.plan.history.passes[i];
			if (parsed.depthSetup != retained.depthSetup || parsed.depthClear != retained.depthClear
				|| parsed.colorSetup != retained.colorSetup || parsed.colorClear != retained.colorClear
				|| parsed.rebind != retained.rebind
				|| parsed.attachments.dwords != retained.attachments.dwords
				|| parsed.attachments.packets != retained.attachments.packets
				|| parsed.attachments.clearFlush != retained.attachments.clearFlush)
				return false;
		}
		if (Stream::Inspect(view, check, &ranges, proof.analyzer, proof.temporary,
				parts[3].gpuAddress, read, &ranges, {work.programs.work, c.committed,
					work.programs.solidDraw, &direct.plan.history.extent},
				proof.records, Stream::Run::MaxRecords, proof.run) != Analyzer::Success)
			return false;
		const auto& setup = proof.run.setup;
		const auto& depth = setup.clears.first.clears.depth;
		const auto& first = direct.plan.history.passes[0];
		const auto& second = direct.plan.history.passes[1];
		const auto& restore = setup.clears.second;
		if (depth.primitive != first.depthClear || depth.flush != first.attachments.clearFlush
			|| depth.next != first.rebind + first.attachments.dwords
			|| depth.transition.pair.depth.base != parts[7].gpuAddress
			|| depth.transition.pair.stencil.base != parts[8].gpuAddress
			|| restore.depth.primitive != second.depthClear
			|| restore.depth.flush != second.attachments.clearFlush
			|| restore.restore != second.rebind || restore.next != second.rebind + second.attachments.dwords
			|| setup.clears.attachments.depth.base != parts[9].gpuAddress
			|| setup.clears.attachments.stencil.base != parts[10].gpuAddress
			|| proof.run.instructionBase != code.gpuAddress
			|| proof.run.instructionBytes != code.logicalBytes
			|| setup.vertexKernel != vs.offset || setup.pixelKernel != ps.offset
			|| setup.vertex.gpuAddress != data.gpuAddress + Data::Index - 64
			|| setup.vertex.byteSize != 64 || !vm.RootLeaseAllowsAccess(lease)) {
			proof.run = {};
			return false;
		}
		proof.link = link;
		return true;
	}

public:
	// Retain D32 and color for each pass. Stencil and private scratch
	// are never client writeback destinations. The caller keeps all
	// mappings through completion, TLB invalidation and root release.
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	using Completion = IntelN100Gen12TransferCompletion<Analyzer::kMaxTransfers,
		Analyzer::kMaxTransfers>;
	using Mesh = IntelN100Gen12MeshImage<VM>;
	// Called with the private, assembled image and an unpublished lease.
	// All five outputs must remain distinct, including the three BO ranges
	// separated by read-only stencil planes in the original allocation.
	static bool RetainMesh(const VM& vm, uint64_t lease, const Mesh& mesh,
		const typename IntelN100Gen12MeshFetch<VM>::Workspace& work,
		const uint8_t* original, Completion& completion, Snapshot::OwnerImage& owner)
	{
		const auto& plan = mesh.plan;
		const auto* parts = plan.parts;
		if (!original || !lease || vm.RootStateFor(lease) != VM::RootLeaseAcquired
			|| owner.lifetimeToken || owner.cpuBase || owner.resourceCount
			|| completion.CurrentStage() != Completion::Empty || work.excludedCount != 8
			|| !mesh.verified.committed || mesh.verified.committed != work.bindings.committed
			|| !vm.KernelOwnedImageMatches(parts[0].cpuAddress, plan.base, plan.bytes,
				plan.bytes, parts, Mesh::Count))
			return false;
		const size_t sites[] = {Mesh::WorldDepth, Mesh::UiDepth, Mesh::World, Mesh::Warp, Mesh::Final};
		const typename VM::ClientRange* ranges[] = {&work.excluded[1], &work.excluded[4],
			&mesh.colors[0], &mesh.colors[1], &mesh.colors[2]};
		for (size_t i = 0; i < Mesh::Count; ++i) {
			const auto& part = parts[i];
			const bool writable = i == Mesh::Scratch || i == Mesh::WorldDepth || i == Mesh::UiDepth
				|| i == Mesh::World || i == Mesh::Warp || i == Mesh::Final;
			if (part.gpuWrites != writable || part.command != (i == 0)
				|| part.gpuAddress != plan.Address(i)
				|| memcmp(part.cpuAddress, original + part.imageOffset, part.mappingBytes))
				return false;
		}
		for (size_t i = 0; i < 5; ++i) {
			const auto& r = *ranges[i];
			const auto& part = parts[sites[i]];
			if (!work.materials.extent.FitsFrame()
				|| part.logicalBytes != work.materials.extent.RgbaOrDepth().Bytes()
				|| part.mappingBytes != part.logicalBytes
				|| r.requestedBytes != part.logicalBytes || r.offset > r.allocationBytes
				|| r.requestedAddress != r.allocationBase + r.offset)
				return completion.FailPrepare();
			completion.fImages[i] = {r.handle, r.allocationBase, r.allocationBytes, r.offset,
				r.requestedBytes, part.cpuAddress};
		}
		if (!completion.PrepareRetained(vm, lease, 5) || completion.OutputCount() != 5)
			return false;
		static const Snapshot::ResourceKind kinds[] = {
			Snapshot::kSurfaceState, Snapshot::kInstructionHeap, Snapshot::kPostSyncScratch,
			Snapshot::kSurfaceState, Snapshot::kDynamicState, Snapshot::kFrameInputs,
			Snapshot::kDepthAttachment, Snapshot::kStencilAttachment,
			Snapshot::kDepthAttachment, Snapshot::kStencilAttachment,
			Snapshot::kRenderTarget, Snapshot::kRenderTarget, Snapshot::kRenderTarget,
			Snapshot::kSampledImage
		};
		static_assert(sizeof(kinds) / sizeof(kinds[0]) == Mesh::Count - 1
			&& Mesh::Count - 1 <= Snapshot::kMaxResources, "mesh resource capacity");
		DescribeImage(lease, parts, Mesh::Count, plan.bytes, kinds, owner);
		return true;
	}

	static bool PrepareCompletion(const VM& vm, uint64_t lease, const typename State::Workspace& work,
		const Output& image, Inspection& proof, Completion& completion, Snapshot::OwnerImage& owner)
	{
		const auto& capture = work.surface.data.images.capture;
		const auto& d = capture.uniforms.tables.direct;
		const auto* parts = image.segments;
		Layout p;
		if (owner.lifetimeToken || owner.cpuBase || owner.resourceCount
			|| completion.CurrentStage() != Completion::Empty || !CheckBound(vm, lease, work, image, proof)
			|| !Plan(work.commandAddress, work.committed, capture.committed, p,
				capture.uniforms.tables.materialsUsed, d.plan.history.solid.present, d.plan.history.extent))
			return false;
		const typename VM::ClientRange* ranges[] = {
			&d.attachments[0], &capture.firstTarget, &d.attachments[2], &capture.target
		};
		const size_t sites[] = {7, 11, 9, 12};
		for (size_t i = 0; i < 4; ++i) {
			const auto& r = *ranges[i];
			const auto& part = parts[sites[i]];
			const auto& slot = i % 2 ? p.images.color[i / 2] : p.images.depthStencil[i / 2];
			if (!part.gpuWrites || part.gpuAddress != slot.base
				|| part.logicalBytes != d.plan.history.extent.RgbaOrDepth().Bytes()
				|| part.mappingBytes != part.logicalBytes || r.requestedBytes != part.logicalBytes
				|| r.requestedAddress != r.allocationBase + r.offset)
				return completion.FailPrepare();
			completion.fImages[i] = {r.handle, r.allocationBase, r.allocationBytes, r.offset,
				r.requestedBytes, part.cpuAddress};
		}
		if (!completion.PrepareRetained(vm, lease, 4))
			return false;

		// Publish only after checking the bound image and retaining all four
		// outputs. No pointer into temporary planning storage may escape.
		static const Snapshot::ResourceKind kinds[] = {
			Snapshot::kSurfaceState, Snapshot::kInstructionHeap, Snapshot::kPostSyncScratch,
			Snapshot::kSurfaceState, Snapshot::kDynamicState, Snapshot::kFrameInputs,
			Snapshot::kDepthAttachment, Snapshot::kStencilAttachment,
			Snapshot::kDepthAttachment, Snapshot::kStencilAttachment,
			Snapshot::kRenderTarget, Snapshot::kRenderTarget,
			Snapshot::kSampledImage, Snapshot::kSampledImage, Snapshot::kSampledImage
		};
		static_assert(sizeof(kinds) / sizeof(kinds[0]) == Count - 1
			&& Count - 1 <= Snapshot::kMaxResources, "each resource needs one descriptor");
		DescribeImage(lease, parts, Count, image.bytes, kinds, owner);
		return true;
	}

private:
	static void DescribeImage(uint64_t lease, const typename VM::OwnerImageSegment* parts,
		size_t count, size_t bytes, const Snapshot::ResourceKind* kinds, Snapshot::OwnerImage& owner)
	{
		owner = {};
		owner.cpuBase = parts[0].cpuAddress;
		owner.gpuBase = parts[0].gpuAddress;
		owner.commandBytes = parts[0].logicalBytes;
		owner.commandMappingBytes = parts[0].mappingBytes;
		owner.imageBytes = owner.imageMappingBytes = bytes;
		for (size_t i = 1; i < count; ++i) {
			auto& range = owner.resources[i - 1];
			range.ownerCpu = parts[i].cpuAddress;
			range.ownerGpu = parts[i].gpuAddress;
			range.byteSize = parts[i].logicalBytes;
			range.mappingBytes = parts[i].mappingBytes;
			range.gpuWrites = parts[i].gpuWrites;
			range.kind = kinds[i - 1];
		}
		owner.resourceCount = count - 1;
		owner.lifetimeToken = lease;
	}

	template<class Visitor>
	static bool Visit(const typename State::Workspace& work, const Layout& p, Visitor add)
	{
		const auto& s = work.surface;
		const auto& c = s.data.images.capture;
		const auto& b = work.backing;
		if (!add(s.data.images.words, work.committed * 4, p.command, false)
			|| !add(work.nullPage, Page, Page, false)
			|| !add(work.programs.heap, sizeof(work.programs.heap), sizeof(work.programs.heap), false)
			|| !add(b.scratch, sizeof(uint64_t), Page, true) || !add(s.heap, p.tables, Round(p.tables), false)
			|| !add(work.dynamic, Page, Page, false)
			|| !add(s.data.bytes, p.inputs, p.data.bytes, false))
			return false;
		const auto extent = c.uniforms.tables.direct.plan.history.extent;
		if (!extent.FitsFrame())
			return false;
		const size_t rgba = extent.RgbaOrDepth().Bytes();
		const size_t s8 = extent.Stencil().Bytes();
		for (const auto& pair : b.depthStencil) {
			if (pair.Size() != rgba + s8 || !add(pair.Data(), rgba, rgba, true)
				|| !add(pair.Data() + rgba, s8, s8, false))
				return false;
		}
		for (const auto& color : b.color) {
			if (color.Size() != rgba || !add(color.Data(), rgba, rgba, true))
				return false;
		}
		if (c.fullscreenBytes.Size() != rgba || !add(c.fullscreenBytes.Data(), rgba, rgba, false)
			|| !add(c.sampled, Materials::FirstBytes, Materials::FirstMapping, false)
			|| !add(c.sampled + Materials::FirstBytes, p.images.sampled[2].bytes,
				p.images.sampled[2].bytes, false))
			return false;
		return true;
	}

	static size_t Round(size_t bytes) { return (bytes + Page - 1) & ~size_t(Page - 1); }
};
