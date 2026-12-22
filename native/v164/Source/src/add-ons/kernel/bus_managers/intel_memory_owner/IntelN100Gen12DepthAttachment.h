// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_DEPTH_ATTACHMENT_H
#define INTEL_N100_GEN12_DEPTH_ATTACHMENT_H

#include "IntelN100ClientVm.h"
#include "IntelN100Gen12DepthAttachmentState.h"
#include "IntelN100Gen12RenderTargetValidator.h"

class IntelN100Gen12DepthAttachment : public IntelN100Gen12DepthAttachmentState {
public:
	using OwnerRange = IntelN100Gen12RenderTargetValidator::OwnerRange;
	using ResolveWriteRange = IntelN100Gen12RenderTargetValidator::ResolveWriteRange;

	struct Attachment : Footprint {
		OwnerRange owner;
	};

	static bool DecodeSetup(const uint32_t* words, size_t available,
		Attachment& attachment)
	{
		attachment = {};
		return IntelN100Gen12DepthAttachmentState::DecodeSetup(words,
			available, attachment);
	}

	static bool Capture(const uint32_t* words, size_t available,
		ResolveWriteRange resolve, void* context, Attachment& attachment)
	{
		attachment = {};
		Attachment captured;
		if (resolve == NULL || !DecodeSetup(words, available, captured)
			|| !resolve(context, captured.base, captured.bytes, captured.owner)
			|| !IsCompleteOwner(captured))
			return false;
		attachment = captured;
		return true;
	}

	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;

	struct Sequence {
		Attachment attachment;
		Analyzer::SourceLocation clearSetup;
		Analyzer::SourceLocation drawSetup;
		uint64_t rootLease;
		uint64_t ticket;
	};

	static bool CaptureSequence(const uint32_t* frozen, size_t dwordCount,
		const Analyzer::StagedDrawAnalysis& staged, ResolveWriteRange resolve,
		void* context, uint64_t rootLease, uint64_t ticket, Sequence& sequence)
	{
		sequence = {};
		if (frozen == NULL || rootLease == 0 || ticket == 0
			|| !MatchesSequence(staged, dwordCount))
			return false;
		const auto& clear = staged.operations[0].depth;
		const auto& draw = staged.operations[staged.TriangleIndex()].depth;
		Sequence captured = {};
		if (!Capture(frozen + clear.setup.dwordOffset,
				dwordCount - clear.setup.dwordOffset, resolve, context,
				captured.attachment)
			|| !MatchesFootprint(clear.footprint, captured.attachment)
			|| !MatchesFootprint(draw.footprint, captured.attachment))
			return false;
		Footprint second;
		if (!IntelN100Gen12DepthAttachmentState::DecodeSetup(frozen + draw.setup.dwordOffset,
				dwordCount - draw.setup.dwordOffset, second)
			|| !MatchesFootprint(second, captured.attachment))
			return false;
		captured.clearSetup = clear.setup;
		captured.drawSetup = draw.setup;
		captured.rootLease = rootLease;
		captured.ticket = ticket;
		sequence = captured;
		return true;
	}

	// Revalidate a retained depth capture against the current immutable staged
	// command and transaction identity before planning or building its owner copy.
	static bool ValidateSequenceForOwner(const Sequence& sequence,
		const Analyzer::StagedDrawAnalysis& staged, size_t dwordCount,
		uint64_t rootLease, uint64_t ticket)
	{
		return rootLease != 0 && ticket != 0
			&& sequence.rootLease == rootLease && sequence.ticket == ticket
			&& IsCompleteOwner(sequence.attachment)
			&& MatchesSequence(staged, dwordCount)
			&& MatchesFootprint(sequence.attachment, staged.operations[0].depth.footprint)
			&& SameLocation(sequence.clearSetup,
				staged.operations[0].depth.setup)
			&& SameLocation(sequence.drawSetup,
				staged.operations[staged.TriangleIndex()].depth.setup);
	}

	static bool MatchesPlanningSequence(const Sequence& sequence,
		const Analyzer::StagedDrawAnalysis& staged, size_t dwordCount)
	{
		if (!IsCompleteOwner(sequence.attachment) || !MatchesSequence(staged, dwordCount))
			return false;
		const auto& clear = staged.operations[0].depth;
		const auto& draw = staged.operations[staged.TriangleIndex()].depth;
		return SameLocation(sequence.clearSetup, clear.setup)
			&& SameLocation(sequence.drawSetup, draw.setup)
			&& MatchesFootprint(sequence.attachment, clear.footprint);
	}

	static bool RelocateSequence(uint32_t* command, size_t dwordCount,
		const Sequence& sequence, uint64_t ownerGpu, size_t ownerBytes)
	{
		if (command == NULL || !InCommand(sequence.clearSetup, kSetupDwords, dwordCount)
			|| !InCommand(sequence.drawSetup, kSetupDwords, dwordCount)
			|| sequence.clearSetup.dwordOffset + kSetupDwords > sequence.drawSetup.dwordOffset)
			return false;
		uint32_t first[kSetupDwords];
		uint32_t second[kSetupDwords];
		memcpy(first, command + sequence.clearSetup.dwordOffset, sizeof(first));
		memcpy(second, command + sequence.drawSetup.dwordOffset, sizeof(second));
		if (!Relocate(first, kSetupDwords, sequence.attachment, ownerGpu, ownerBytes)
			|| !Relocate(second, kSetupDwords, sequence.attachment, ownerGpu, ownerBytes))
			return false;
		memcpy(command + sequence.clearSetup.dwordOffset, first, sizeof(first));
		memcpy(command + sequence.drawSetup.dwordOffset, second, sizeof(second));
		return true;
	}

	static bool MatchesRelocatedSequence(const Sequence& sequence,
		const Analyzer::StagedDrawAnalysis& original,
		const Analyzer::StagedDrawAnalysis& relocated, size_t dwordCount,
		uint64_t ownerGpu, size_t ownerBytes)
	{
		if (!IsCompleteOwner(sequence.attachment) || ownerBytes != sequence.attachment.bytes
			|| ownerGpu == sequence.attachment.base || !MatchesSequence(original, dwordCount)
			|| !MatchesSequence(relocated, dwordCount) || original.count != relocated.count
			|| original.additionalSceneDraws != relocated.additionalSceneDraws
			|| !SameLocation(original.depthClearFlush, relocated.depthClearFlush)
			|| !SameLocation(sequence.clearSetup, relocated.operations[0].depth.setup)
			|| !SameLocation(sequence.drawSetup,
				relocated.operations[relocated.TriangleIndex()].depth.setup))
			return false;

		Footprint expected = sequence.attachment;
		expected.base = ownerGpu;
		for (size_t i = 0; i < original.count; ++i) {
			const auto& source = original.operations[i].depth;
			const auto& destination = relocated.operations[i].depth;
			if (source.clear != destination.clear
				|| source.access.write != destination.access.write
				|| source.access.test != destination.access.test
				|| source.access.compare != destination.access.compare
				|| !SameLocation(source.setup, destination.setup)
				|| !SameLocation(source.setupSync, destination.setupSync)
				|| !SameLocation(source.control, destination.control)
				|| (source.setup.valid
					&& (!MatchesFootprint(source.footprint, sequence.attachment)
						|| !MatchesFootprint(destination.footprint, expected))))
				return false;
		}
		return true;
	}

	// Use for resolved client intervals from the same VM. A repeated
	// reference to the same attachment may share a single staged copy.
	static bool Overlaps(const OwnerRange& left, const OwnerRange& right)
	{
		if (left.requestedBytes == 0 || right.requestedBytes == 0)
			return false;
		if (Intersects(left.requestedAddress, left.requestedBytes,
				right.requestedAddress, right.requestedBytes))
			return true;
		return left.handle == right.handle && Intersects(left.offset,
			left.requestedBytes, right.offset, right.requestedBytes);
	}

	// Relocate only in the owner's command copy, after the caller has
	// reserved a disjoint, writable owner image span for this attachment.
	static bool Relocate(uint32_t* words, size_t available,
		const Attachment& attachment, uint64_t ownerGpu, size_t ownerBytes)
	{
		Attachment current;
		if (!IsCompleteOwner(attachment) || !DecodeSetup(words, available, current)
			|| current.base != attachment.base || current.bytes != attachment.bytes
			|| current.width != attachment.width || current.height != attachment.height
			|| current.rowPitch != attachment.rowPitch || ownerGpu == current.base
			|| (ownerGpu & (kBaseAlignment - 1)) != 0 || ownerGpu >= kGpuLimit
			|| ownerBytes != current.bytes || ownerBytes > kGpuLimit - ownerGpu
			|| Intersects(ownerGpu, ownerBytes, current.base, current.bytes))
			return false;
		const uint64_t encoded = (ownerGpu & (kGpuLimit >> 1)) != 0
			? ownerGpu | ~(kGpuLimit - 1) : ownerGpu;
		words[2] = static_cast<uint32_t>(encoded);
		words[3] = static_cast<uint32_t>(encoded >> 32);
		return true;
	}


	// Seed the owner-only depth image from the exact writable client
	// binding while the same unpublished VM lease is live. The captured
	// pixels are data, never command or auxiliary surface state.
	static bool StagePixels(const IntelN100ClientVm& vm, uint64_t lease,
		const Attachment& attachment, const IntelN100ClientVm::OwnerImageSegment& segment)
	{
		using Vm = IntelN100ClientVm;
		if (!IsCompleteOwner(attachment) || !segment.bound || segment.command
			|| !segment.gpuWrites || segment.logicalBytes != attachment.bytes
			|| segment.mappingBytes != attachment.bytes
			|| (segment.gpuAddress & (kBaseAlignment - 1)) != 0
			|| Intersects(segment.gpuAddress, segment.mappingBytes,
				attachment.base, attachment.bytes)
			|| vm.RootStateFor(lease) != Vm::RootLeaseAcquired
			|| !vm.KernelOwnedSegmentMatches(segment.handle, segment.cpuAddress,
				segment.gpuAddress, segment.mappingBytes, true))
			return false;

		Vm::ClientRange writable = {};
		Vm::ClientRange copied = {};
		return vm.ResolveClientRangeForSnapshot(lease, attachment.base,
				attachment.bytes, true, writable) && SameOwner(attachment.owner, writable)
			&& vm.CopyClientRangeForSnapshot(lease, attachment.base,
				attachment.bytes, segment.cpuAddress, copied)
			&& SameOwner(attachment.owner, copied)
			&& vm.RootStateFor(lease) == Vm::RootLeaseAcquired;
	}

private:
	static bool InCommand(const Analyzer::SourceLocation& site, size_t length,
		size_t dwordCount)
	{
		return site.valid && site.segmentIndex == 0 && site.dwordOffset <= dwordCount
			&& length <= dwordCount - site.dwordOffset;
	}

	static bool SameLocation(const Analyzer::SourceLocation& left,
		const Analyzer::SourceLocation& right)
	{
		return left.valid == right.valid && (!left.valid
			|| (left.segmentIndex == right.segmentIndex && left.dwordOffset == right.dwordOffset));
	}

	static bool MatchesFootprint(const Footprint& left, const Footprint& right)
	{
		return left.base == right.base && left.bytes == right.bytes && left.width == right.width
			&& left.height == right.height && left.rowPitch == right.rowPitch;
	}

	static bool MatchesSequence(const Analyzer::StagedDrawAnalysis& staged, size_t dwordCount)
	{
		if (!staged.sceneDepthClear || !staged.HasCompleteTwoPassSequence()
			|| !InCommand(staged.depthClearFlush, 6, dwordCount))
			return false;
		const auto& clear = staged.operations[0].depth;
		const auto& draw = staged.operations[staged.TriangleIndex()].depth;
		if (!clear.clear || !draw.access.test || !MatchesFootprint(clear.footprint, draw.footprint)
			|| clear.setup.dwordOffset >= draw.setup.dwordOffset)
			return false;
		for (size_t i = 0; i < staged.count; ++i) {
			const auto& op = staged.operations[i];
			const auto& depth = op.depth;
			const bool scene = i >= staged.TriangleIndex() && i <= staged.LastSceneDrawIndex();
			if (!op.captured || depth.clear != (i == 0) || depth.access.write != (i == 0 || scene)
				|| depth.access.test != scene || depth.setup.valid != depth.access.write)
				return false;
			if (depth.access.write
				&& (!MatchesFootprint(depth.footprint, clear.footprint)
					|| !InCommand(depth.setup, kSetupDwords, dwordCount)
					|| !InCommand(depth.setupSync, 6, dwordCount)
					|| !InCommand(depth.control, 4, dwordCount)
					|| !InCommand(op.sourceLocations.primitivePacket, depth.clear ? 7 : 10, dwordCount)
					|| depth.setup.dwordOffset + kSetupDwords != depth.setupSync.dwordOffset
					|| depth.setupSync.dwordOffset + 6 > op.sourceLocations.primitivePacket.dwordOffset
					|| depth.control.dwordOffset + 4 > op.sourceLocations.primitivePacket.dwordOffset
					|| (scene && !SameLocation(depth.setup, draw.setup))))
				return false;
		}
		return staged.depthClearFlush.dwordOffset
			== staged.operations[0].sourceLocations.primitivePacket.dwordOffset + 7
			&& staged.depthClearFlush.dwordOffset + 6 <= draw.setup.dwordOffset;
	}

	static bool SameOwner(const OwnerRange& expected,
		const IntelN100ClientVm::ClientRange& actual)
	{
		return expected.handle == actual.handle
			&& expected.allocationBase == actual.allocationBase
			&& expected.allocationBytes == actual.allocationBytes
			&& expected.requestedAddress == actual.requestedAddress
			&& expected.requestedBytes == actual.requestedBytes
			&& expected.offset == actual.offset;
	}

	static bool IsCompleteOwner(const Attachment& attachment)
	{
		const OwnerRange& owner = attachment.owner;
		return owner.clientOwned && owner.handle != 0 && attachment.bytes != 0
			&& owner.requestedAddress == attachment.base
			&& owner.requestedBytes == attachment.bytes
			&& owner.allocationBase < kGpuLimit
			&& owner.allocationBytes <= kGpuLimit - owner.allocationBase
			&& owner.requestedAddress >= owner.allocationBase
			&& owner.offset == owner.requestedAddress - owner.allocationBase
			&& owner.offset <= owner.allocationBytes
			&& owner.requestedBytes <= owner.allocationBytes - owner.offset;
	}

	static bool Intersects(uint64_t left, size_t leftBytes, uint64_t right,
		size_t rightBytes)
	{
		return left <= right ? right - left < leftBytes : left - right < rightBytes;
	}
};

#endif
