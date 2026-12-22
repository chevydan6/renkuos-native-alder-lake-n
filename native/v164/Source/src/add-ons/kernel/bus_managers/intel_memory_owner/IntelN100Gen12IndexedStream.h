// SPDX-License-Identifier: MIT
#pragma once

#include "IntelN100Gen12FrameSolid.h"
#include "IntelN100Gen12IndexedRun.h"
#include "IntelN100Gen12RenderStreamAnalyzer.h"

// Inspection of a relocated immutable stream. The caller owns the record
// storage and the snapshot. Only committed records can be consumed. This
// checks direct inputs, not shader behavior or surfaces reached via tables.
class IntelN100Gen12IndexedStream {
public:
	using A = IntelN100Gen12RenderStreamAnalyzer;
	using Run = IntelN100Gen12IndexedRun;
	using Push = A::PushConstantPolicy;
	using G = A::Geometry;
	// Freeze these before copying the owner image.
	struct Expected {
		const Run::Record* records;
		size_t count;
		bool solid = false;
		const IntelN100Gen12FrameExtent* extent = NULL;
	};
	struct Output {
		A::IndexedSetup setup;
		G::FetchRange vertices;
		uint64_t instructionBase, instructionBytes;
		A::ScratchWrites writes;
		size_t committed;
	};

	static A::Result Inspect(const A::BatchView& view, A::ClientRangeCheck check, void* context,
		A::Workspace& work, A::StagedDrawAnalysis& temporary, uint64_t scratch,
		A::IndexSnapshotRead read, void* cookie, Expected expected, Run::Record* records,
		size_t capacity, Output& out)
	{
		out = {};
		if (!records || !capacity || !read || !expected.records || !expected.count
			|| expected.count > Run::MaxRecords || capacity > Run::MaxRecords)
			return A::InvalidArgument;
		const uintptr_t dst = reinterpret_cast<uintptr_t>(records);
		const uintptr_t src = reinterpret_cast<uintptr_t>(expected.records);
		if (dst <= src ? src - dst < capacity * sizeof(*records)
			: dst - src < expected.count * sizeof(*records))
			return A::InvalidArgument;
		auto status = A::InspectIndexedSetup(view, check, context, work, temporary, NULL,
			A::RenderStageState::kBtpAlignment32Byte, scratch, out.setup, expected.extent);
		if (status == A::Success)
			status = InspectRun(view, check, context, work, scratch, read, cookie, expected, records,
				capacity, out);
		if (status != A::Success)
			out = {};
		return status;
	}

private:
	static A::Result InspectRun(const A::BatchView& view, A::ClientRangeCheck check,
		void* context, A::Workspace& work, uint64_t scratch, A::IndexSnapshotRead read,
		void* cookie, Expected expected, Run::Record* records,
		size_t capacity, Output& out)
	{
		const uint32_t* w = view.dwords;
		const size_t n = view.byteCount / 4;
		size_t draws;
		using Solid = IntelN100Gen12FrameSolid;
		Solid::Record solid = {};
		size_t terminal;
		if (!Run::TerminalStart(w, n, terminal)
			|| !IntelN100Gen12BatchValidator::IsPipeControlScratchWrite(w + terminal, 6, scratch)
			|| (expected.solid && !Solid::Decode(w, terminal, solid))
			|| !Run::Parse(w, expected.solid ? solid.begin : terminal,
				out.setup.next, records, capacity, draws) || !draws)
			return A::UnsupportedPacket;
		if (draws != expected.count)
			return A::SnapshotMismatch;
		for (size_t i = 0; i < draws; ++i) {
			const auto& a = records[i];
			const auto& b = expected.records[i];
			if (a.vs != b.vs || a.ps != b.ps || a.vsTable != b.vsTable || a.psTable != b.psTable
				|| a.sampler != b.sampler || a.drawWord != b.drawWord
				|| a.vsAddressWord != b.vsAddressWord || a.psAddressWord != b.psAddressWord)
				return A::SnapshotMismatch;
		}
		const auto& state = work.stateBaseAddress.values;
		const uint64_t base = state.dynamicState.address;
		const uint64_t bytes = uint64_t(state.dynamicStateSizeUnits) << 12;
		const auto& ib = out.setup.index.buffer;
		const auto& g = work.geometryInputs;
		const uint8_t* snapshot = NULL;
		size_t length = 0;
		// The run grammar does not permit a new index binding. Snapshot
		// once, then prove every primitive selects exactly that interval.
		if (!read(cookie, ib.gpuAddress, ib.byteSize, snapshot, length)
			|| !snapshot || length != ib.byteSize)
			return A::IndexSnapshotUnavailable;
		for (size_t i = 0; i < draws; ++i) {
			const auto& r = records[i];
			if (!Push::MatchSlot3(w, n, r.vsAddressWord, base, bytes, Push::Vertex, r.vs, 32)
				|| !Push::MatchSlot3(w, n, r.psAddressWord, base, bytes, Push::Pixel, r.ps, 32))
				return A::UnsupportedPacket;
			if (!check(context, r.vs, 32) || !check(context, r.ps, 32))
				return A::OwnerRejected;
			using Decoder = IntelN100Gen12PrimitiveDecoder;
			Decoder::Draw draw;
			G::IndexSnapshotRange range;
			auto& plan = work.geometryPlan;
			if (Decoder::Decode(w + r.drawWord, n - r.drawWord, draw) != Decoder::Success
				|| !draw.geometry.indexed || draw.instanceCount != 1 || draw.firstInstance
				|| G::GetIndexSnapshotRange(draw.geometry, &ib, range) != G::Success
				|| range.gpuAddress != ib.gpuAddress || range.byteSize != length
				|| G::Analyze(draw.geometry, &ib, snapshot, length, g.vertexBuffers,
					g.vertexBufferCount, g.vertexElements, g.vertexElementCount, plan) != G::Success
				|| plan.vertexRangeCount != 1)
				return A::InvalidGeometry;
			const auto& fetch = plan.vertexRanges[0];
			if (i && (out.vertices.gpuAddress != fetch.gpuAddress || out.vertices.byteSize != fetch.byteSize))
				return A::InvalidGeometry;
			if (!check(context, fetch.gpuAddress, fetch.byteSize))
				return A::OwnerRejected;
			out.vertices = fetch;
		}
		if (expected.solid) {
			// The index binding and snapshot survive the pipeline switch.
			// The terminal quad has one float2 element per vertex.
			if (!Push::MatchSlot3(w, n, solid.constantWord, base, bytes,
					Push::Vertex, solid.constant, 32)
				|| solid.blend > bytes || 68 > bytes - solid.blend)
				return A::UnsupportedPacket;
			if (!check(context, solid.constant, 32) || !check(context, solid.vertex, 32)
				|| !check(context, base + solid.blend, 68))
				return A::OwnerRejected;
			using Decoder = IntelN100Gen12PrimitiveDecoder;
			Decoder::Draw draw;
			G::IndexSnapshotRange range;
			const G::VertexBuffer slot = {0, solid.vertex, 32, 8};
			const G::VertexElement element = {0, 0, 8, 4};
			auto& plan = work.geometryPlan;
			if (Decoder::Decode(w + solid.drawWord, n - solid.drawWord, draw) != Decoder::Success
				|| !draw.geometry.indexed || draw.instanceCount != 1 || draw.firstInstance
				|| ib.indexSize != 4 || length != 24
				|| G::GetIndexSnapshotRange(draw.geometry, &ib, range) != G::Success
				|| range.gpuAddress != ib.gpuAddress || range.byteSize != length
				|| G::Analyze(draw.geometry, &ib, snapshot, length, &slot, 1,
					&element, 1, plan) != G::Success
				|| plan.vertexRangeCount != 1 || plan.maximumVertex > 3)
				return A::InvalidGeometry;
		}
		out.writes = out.setup.clears.second.writes;
		if (out.writes.count >= A::kMaxScratchWrites)
			return A::CapacityExceeded;
		out.writes.destinations[out.writes.count++] = {true, 0, terminal + 2};
		out.instructionBase = state.instruction.address;
		out.instructionBytes = uint64_t(state.instructionSizeUnits) << 12;
		out.committed = draws;
		return A::Success;
	}
};
