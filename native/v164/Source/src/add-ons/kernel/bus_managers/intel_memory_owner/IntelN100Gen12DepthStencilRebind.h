// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_DEPTH_STENCIL_REBIND_H
#define INTEL_N100_GEN12_DEPTH_STENCIL_REBIND_H

#include "IntelN100Gen12BatchValidator.h"
#include "IntelN100Gen12DepthAttachmentState.h"
#include "IntelN100Gen12IndexedRun.h"

// Packet shape only. The frame analyzer must prove the clear, select the
// phase from its history, and track every intervening draw and barrier.
// Ownership, immutable snapshots, relocation and GPU visibility are separate.
class IntelN100Gen12DepthStencilRebind {
public:
	using State = IntelN100Gen12DepthAttachmentState;
	enum Phase {
		AfterDepthClear,
		AfterColorClear,
		BeforeGeometry
	};

	struct Result {
		State::Footprint depth;
		State::Footprint stencil;
		size_t dwords;
		size_t packets;
		size_t clearFlush;
	};

	enum Sync { Invalid, SetupSync, ClearFlush, ExtendedFlush };

	// The ordinary render path allows an arbitrary immediate payload.
	// Callers tracking a specific producer check its values separately.
	static Sync DecodeSync(const uint32_t* p, size_t available, uint64_t scratch)
	{
		if (!IntelN100Gen12BatchValidator::IsPipeControlScratchWrite(p, available, scratch))
			return Invalid;
		if (p[0] == 0x7a000204 && p[1] == 0x107003)
			return ExtendedFlush;
		if (p[0] != 0x7a000004)
			return Invalid;
		return p[1] == 0x4000 ? SetupSync : p[1] == 0x105002 ? ClearFlush : Invalid;
	}

	struct Transition {
		State::Pair pair;
		size_t dwords;
		size_t packets;
		size_t flushOffset;
	};

	// Begins immediately after a proved depth clear. A rebind is state
	// programming only. Its setup sync cannot substitute for the following
	// clear flush. The extended form also requires its barrier.
	static bool DecodeAfterClear(const uint32_t* p, size_t available,
		const State::Footprint& cleared, uint64_t scratch, Transition& out, bool oddMeshStart = false,
		const State::Extent* extent = NULL)
	{
		out = {};
		if (!p || available < 6 || !cleared.base || !cleared.bytes
			|| cleared.base >= State::kGpuLimit || cleared.bytes > State::kGpuLimit - cleared.base
			|| !scratch || scratch > State::kGpuLimit - 8 || (scratch & 7)
			|| (scratch < cleared.base + cleared.bytes && cleared.base < scratch + 8))
			return false;
		if (DecodeSync(p, available, scratch) == ClearFlush) {
			out.pair.depth = cleared;
			out.dwords = 6;
			out.packets = 1;
			return true;
		}
		size_t write, finish;
		SyncOffsets(p, available, oddMeshStart, write, finish);
		State::Pair pair;
		if (available < finish + 6 || !State::DecodePair(p, available, pair, extent)
			|| pair.depth.base != cleared.base || pair.depth.bytes != cleared.bytes
			|| pair.depth.width != cleared.width || pair.depth.height != cleared.height
			|| pair.depth.rowPitch != cleared.rowPitch
			|| (scratch < pair.stencil.base + pair.stencil.bytes && pair.stencil.base < scratch + 8)
			|| !Scratch(p + write, scratch, SetupSync))
			return false;

		// Geometry can follow a depth-only flush. Never consume the first
		// draw state packet as an extended barrier. Passes that require the
		// extended synchronization still check the complete 42-word form.
		if (Scratch(p + finish, scratch, ClearFlush))
			out = {pair, finish + 6, 6 + (finish - 30), finish};
		else if (finish == 30 && IsRenderFlush(p + 30, available - 30, scratch))
			out = {pair, 42, 7, 30};
		else
			return false;
		return true;
	}

	// clearSetup names the earlier D32 + null stencil group in this batch.
	// offset is immediately after the selected seven-dword rectangle.
	static bool Decode(const uint32_t* words, size_t count, size_t clearSetup,
		size_t offset, Phase phase, uint64_t scratch, Result& result,
		const State::Extent* extent = NULL)
	{
		return DecodeClearTransition(words, count, clearSetup, offset, phase, scratch,
			result, false, 0, extent);
	}

private:
	friend class IntelN100Gen12FrameHistory;

	// The pair and each PIPE_CONTROL have even length. Only an odd
	// batch start permits alignment, and either join consumes it.
	static void SyncOffsets(const uint32_t* p, size_t available, bool oddMeshStart,
		size_t& write, size_t& finish)
	{
		write = State::kSetupDwords;
		if (oddMeshStart && write < available && p[write] == 0)
			++write;
		finish = write + 6;
		if (oddMeshStart && write == State::kSetupDwords && finish < available && p[finish] == 0)
			++finish;
	}

	static bool DecodeClearTransition(const uint32_t* words, size_t count, size_t clearSetup,
		size_t offset, Phase phase, uint64_t scratch, Result& result, bool mesh, size_t colorSetup,
		const State::Extent* extent = NULL)
	{
		result = {};
		if (words == NULL || offset > count || clearSetup > offset
			|| (phase != AfterDepthClear && phase != AfterColorClear && phase != BeforeGeometry))
			return false;
		size_t span = phase == AfterDepthClear ? 42 : 36;
		if (count - offset < span || offset - clearSetup < 37)
			return false;

		const uint32_t* prior = words + clearSetup;
		const uint32_t* setup = words + offset;
		const size_t priorAvailable = offset - clearSetup;
		const size_t sync = ClearSetupSyncOffset(prior, priorAvailable);
		const size_t primitive = mesh
			? IntelN100Gen12IndexedRun::AlignPacket(words, offset, clearSetup + sync + 6) - clearSetup
			: sync + 6;
		size_t afterClear = primitive + 7;
		using Run = IntelN100Gen12IndexedRun;
		if (mesh && afterClear <= priorAvailable)
			afterClear = Run::AlignPacket(words, offset, clearSetup + afterClear) - clearSetup;
		if (priorAvailable < afterClear
			|| (phase != AfterColorClear && priorAvailable != afterClear))
			return false;
		State::Footprint depth;
		if (!State::DecodeSetup(prior, offset - clearSetup, depth, extent)
			|| depth.base == 0 || (!extent && (depth.width != 256 || depth.height != 256))
			|| !Scratch(prior + sync, scratch, SetupSync) || !Rectangle(prior + primitive))
			return false;
		Transition transition = {};
		if (!DecodeAfterClear(prior + afterClear, count - clearSetup - afterClear,
				depth, scratch, transition, mesh && phase == BeforeGeometry && (offset & 1), extent))
			return false;
		if (phase == AfterColorClear) {
			if (priorAvailable < afterClear + 6 + 37 || transition.dwords != 6
				|| prior[afterClear + 4] != 1 || prior[afterClear + 5] != 0)
				return false;
			if (!mesh)
				colorSetup = offset - 37;
			if (colorSetup < clearSetup + afterClear + 6 || colorSetup > offset - 37
				|| !NullSetup(words + colorSetup))
				return false;
			size_t colorSync = colorSetup + State::kSetupDwords;
			if (mesh)
				colorSync = IntelN100Gen12IndexedRun::AlignPacket(words, offset, colorSync);
			size_t colorPrimitive = colorSync + 6;
			if (mesh)
				colorPrimitive = IntelN100Gen12IndexedRun::AlignPacket(words, offset, colorPrimitive);
			if (colorPrimitive > offset - 7
				|| (mesh ? Run::AlignPacket(words, offset, colorPrimitive + 7)
					: colorPrimitive + 7) != offset
				|| !Scratch(words + colorSync, scratch, SetupSync)
				|| !Rectangle(words + colorPrimitive))
				return false;
		}

		// Same depth, HiZ and clear parameters. The adjacent S8 plane
		// has its own tile pitch and row count.
		for (size_t i = 0; i < State::kSetupDwords; ++i) {
			if ((i < 8 || i >= 16) && setup[i] != prior[i])
				return false;
		}
		State::Pair pair;
		if (phase != AfterColorClear) {
			if (mesh && phase == BeforeGeometry && transition.dwords == 37)
				span = 37;
			if (transition.dwords != span || !transition.pair.stencil.bytes)
				return false;
			pair = transition.pair;
		} else {
			size_t write, finish;
			SyncOffsets(setup, count - offset, mesh && (offset & 1), write, finish);
			if (count - offset < finish + 6 || !State::DecodePair(setup, count - offset, pair, extent)
				|| !Scratch(setup + write, scratch, SetupSync) || !Barrier(setup + finish, 0x1002))
				return false;
			span = finish + 6;
		}
		if (pair.stencil.base != depth.base + depth.bytes
			|| (scratch < pair.stencil.base + pair.stencil.bytes && scratch + 8 > depth.base))
			return false;

		result.clearFlush = clearSetup + afterClear + transition.flushOffset;
		result.depth = depth;
		result.stencil = pair.stencil;
		result.dwords = span;
		result.packets = phase == AfterDepthClear ? 7 : 6 + (span - 36);
		return true;
	}

public:
	static bool IsRenderFlush(const uint32_t* p, size_t available, uint64_t scratch)
	{
		return p && available >= 12 && Scratch(p, scratch, ExtendedFlush)
			&& Barrier(p + 6, 0x408);
	}

	// A color clear bracketed by null depth/stencil state. Its setup
	// and the subsequent restore each have a separate scratch write.
	static bool IsNullRestore(const uint32_t* p, size_t available, uint64_t scratch)
	{
		return p && available >= 73 && NullSetup(p)
			&& Scratch(p + 24, scratch, SetupSync) && Rectangle(p + 30)
			&& NullSetup(p + 37) && Scratch(p + 61, scratch, SetupSync)
			&& Barrier(p + 67, 0x1002);
	}

private:
	// ANV may place one inert MI_NOOP at the setup-to-sync boundary.
	static size_t ClearSetupSyncOffset(const uint32_t* words, size_t available)
	{
		const size_t setup = State::kSetupDwords;
		return setup + (available > setup && words[setup] == 0);
	}

	static bool Rectangle(const uint32_t* p)
	{
		return p[0] == 0x7b000005 && p[1] == 15 && p[2] == 3 && p[3] == 0
			&& p[4] == 1 && p[5] == 0 && p[6] == 0;
	}

	static bool NullSetup(const uint32_t* p)
	{
		const uint32_t expected[] = {
			0x78050006, 0xe1000000, 0, 0, 0, 4, 0, 0,
			0x78060006, 0xe0000000, 0, 0, 0, 4, 0, 0,
			0x78070003, 0x08000000, 0, 0, 0, 0x78040001, 0, 0
		};
		for (size_t i = 0; i < State::kSetupDwords; ++i) {
			if (p[i] != expected[i])
				return false;
		}
		return true;
	}

	static bool Scratch(const uint32_t* p, uint64_t scratch, Sync expected)
	{
		return DecodeSync(p, 6, scratch) == expected
			&& p[4] == uint32_t(expected != SetupSync) && p[5] == 0;
	}

	static bool Barrier(const uint32_t* p, uint32_t flags)
	{
		return p[0] == 0x7a000004 && p[1] == flags && p[2] == 0
			&& p[3] == 0 && p[4] == 0 && p[5] == 0;
	}
};

#endif
