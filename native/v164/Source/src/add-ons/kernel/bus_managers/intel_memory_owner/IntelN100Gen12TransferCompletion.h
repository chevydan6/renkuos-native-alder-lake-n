// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_TRANSFER_COMPLETION_H
#define INTEL_N100_GEN12_TRANSFER_COMPLETION_H

#include <stdint.h>
#include <string.h>

#include "IntelN100ClientVm.h"
#include "IntelN100Gen12ComputeImage.h"
#include "IntelN100Gen12TransferPayload.h"
#include "IntelN100TransferPixels.h"

// Retains each transfer image's writable client owner range until the RCS
// transaction proves the client context switched away, the retire cookie
// matched and the engine is idle/error-clear. The VM writeback is only
// invoked from RcsOwnerTransaction's documented post-completion evidence slot.
// The caller must keep the VM root lease and private owner image alive through
// writeback, TLB invalidation, root retirement and final queue accounting.
template<size_t MaxImages,
	size_t MaxOutputs = IntelN100ClientVm::kMaxCompletionOutputs>
class IntelN100Gen12TransferCompletion {
public:
	using Vm = IntelN100ClientVm;
	static_assert(MaxImages > 0, "at least one image is required");
	static_assert(MaxOutputs > 0 && (MaxOutputs <= Vm::kMaxCompletionOutputs
		|| MaxOutputs <= MaxImages),
		"retained outputs must fit the captured image budget");
	static const size_t kMaxImages = MaxImages;
	static const size_t kOutputCapacity = MaxOutputs > Vm::kMaxFrameCompletionOutputs
		? MaxOutputs : Vm::kMaxFrameCompletionOutputs;
	static const size_t kMaxOutputsValue = MaxOutputs;

	struct Identity {
		Vm* vm;
		uint64_t lease;
		uint64_t queueHandle;
		uint64_t ticket;
		uint64_t queueSequence;
		uint32_t sequence;
		uint32_t nonce;
	};

	struct PrepareFailure {
		const char* reason = NULL;
		// One-based in the capture order, or in sorted order during
		// overlap checks and coalescing. Zero denotes no specific image.
		size_t imageOrdinal = 0;
		size_t outputsBuilt = 0;
	};

private:
	struct ImageRange {
		uint64_t handle;
		uint64_t allocationBase;
		uint64_t allocationBytes;
		uint64_t offset;
		size_t bytes;
		const void* ownerBytes;
	};

public:
	struct WritebackEvidence {
		uint64_t sequence;
		bool clientSwitchedAway;
		bool retireCookieMatched;
		bool engineIdleAndErrorClear;
	};

	enum Stage {
		Empty,
		Prepared,
		Armed,
		WritebackInProgress,
		WritebackComplete,
		Retired,
		Terminal,
		Cancelled,
		Faulted
	};

	IntelN100Gen12TransferCompletion(const IntelN100Gen12TransferCompletion&) = delete;
	IntelN100Gen12TransferCompletion& operator=(
		const IntelN100Gen12TransferCompletion&) = delete;

	IntelN100Gen12TransferCompletion()
		: fStage(Empty), fFrame(false), fVm(NULL), fLease(0), fIdentity(), fImageCount(0), fOutputCount(0)
	{
		memset(fImages, 0, sizeof(fImages));
		memset(fOutputs, 0, sizeof(fOutputs));
		memset(fPages, 0, sizeof(fPages));
	}

	IntelN100TransferPixels pixels = {};
	bool IsFrameUpload() const { return fFrame; }
	bool HasPreparedFrame() const { return fStage == Prepared && fFrame; }
	Stage CurrentStage() const { return fStage; }
	size_t ImageCount() const { return fImageCount; }
	size_t OutputCount() const { return fOutputCount; }
	uint64_t Sequence() const { return fIdentity.sequence; }
	const Vm::CompletionOutput* Outputs() const { return fOutputs; }

	bool PrepareCompute(const Vm& vm, uint64_t lease,
		const IntelN100Gen12ComputeImage<Vm, 2>& payload)
	{
		Vm::ClientRange output = {};
		const uint8_t* data = NULL;
		if (fStage != Empty || !payload.CapturedWrite(vm, lease, output, data))
			return false;
		fImages[0] = {output.handle, output.allocationBase, output.allocationBytes,
			output.offset, size_t(output.requestedBytes), data};
		return PrepareOutputs(vm, lease, 1, MaxOutputs);
	}

	// Resolve every image as a writable client range before retaining it. The
	// ranges are sorted by allocation and offset, checked pairwise for overlap,
	// then only exact adjacent destination/source spans are coalesced. Gaps are
	// preserved as separate outputs and therefore can never be copied as holes.
	template<size_t Capacity>
	bool PrepareCaptured(const Vm& vm, uint64_t lease,
		const IntelN100Gen12TransferPayload<Capacity>& payload,
		const void* ownerBytes, size_t storageBytes, PrepareFailure* failure = NULL)
	{
		if (failure)
			*failure = {};
		if (fStage != Empty
			|| !payload.MatchesCapture(vm, lease, ownerBytes, storageBytes))
			return ReportFailure(failure, "capture");
		const typename IntelN100Gen12TransferPayload<Capacity>::Layout* layout
			= payload.Captured();
		if (layout == NULL || layout->TargetCount() == 0
			|| layout->TargetCount() > kMaxImages)
			return ReportFailure(failure, "layout");

		const uintptr_t base = (uintptr_t)ownerBytes;
		if (storageBytes > UINTPTR_MAX - base)
			return ReportFailure(failure, "storage");
		memset(fImages, 0, sizeof(fImages));
		for (size_t i = 0; i < layout->TargetCount(); ++i) {
			const typename IntelN100Gen12TransferPayload<Capacity>::Layout::TargetRelocation*
				target = layout->TargetAt(i);
			if (target == NULL || target->owner.bytes > SIZE_MAX
				|| target->relocatedOffset > storageBytes
				|| target->owner.bytes > storageBytes - target->relocatedOffset)
				return FailPrepare(failure, "relocation", i + 1);
			fImages[i] = {target->owner.handle, target->owner.base,
				target->owner.size, target->owner.offset,
				(size_t)target->owner.bytes,
				(const void*)(base + target->relocatedOffset)};
		}
		return PrepareOutputs(vm, lease, layout->TargetCount(), MaxOutputs, failure);
	}

private:
	template<class> friend class IntelN100Gen12FrameImage;

	// FrameImage has checked the owner image and populated fImages. Only
	// this path may retain two depth and three color destinations.
	bool PrepareRetained(const Vm& vm, uint64_t lease, size_t imageCount)
	{
		if (fStage != Empty)
			return false;
		if (imageCount != 4 && imageCount != Vm::kMaxFrameCompletionOutputs)
			return FailPrepare();
		// Frame outputs are individually retained attachments, even when
		// successive planes share both client and owner allocation boundaries.
		if (!PrepareOutputs(vm, lease, imageCount, Vm::kMaxFrameCompletionOutputs,
				NULL, false))
			return false;
		fFrame = true;
		return true;
	}

	bool PrepareOutputs(const Vm& vm, uint64_t lease, size_t imageCount,
		size_t outputLimit, PrepareFailure* failure = NULL, bool mergeAdjacent = true)
	{
		if (!imageCount || imageCount > kMaxImages || outputLimit > kOutputCapacity)
			return FailPrepare(failure, "capacity");
		memset(fOutputs, 0, sizeof(fOutputs));
		memset(fPages, 0, sizeof(fPages));
		for (size_t i = 0; i < imageCount; ++i) {
			const ImageRange& image = fImages[i];
			if (image.handle == 0 || image.allocationBase >= (UINT64_C(1) << 48)
				|| image.allocationBytes == 0
				|| image.allocationBytes > (UINT64_C(1) << 48) - image.allocationBase
				|| image.offset >= image.allocationBytes || image.bytes == 0
				|| image.bytes > image.allocationBytes - image.offset
				|| image.ownerBytes == NULL
				|| image.offset > UINT64_MAX - image.allocationBase)
				return FailPrepare(failure, "allocation", i + 1);
			const uint64_t address = image.allocationBase + image.offset;
			Vm::ClientRange resolved = {};
			if (!vm.ResolveClientRangeForSnapshot(lease, address, image.bytes,
					true, resolved)
				|| resolved.handle != image.handle
				|| resolved.allocationBase != image.allocationBase
				|| resolved.allocationBytes != image.allocationBytes
				|| resolved.requestedAddress != address
				|| resolved.requestedBytes != image.bytes
				|| resolved.offset != image.offset)
				return FailPrepare(failure, "snapshot", i + 1);
			const uintptr_t cpu = (uintptr_t)image.ownerBytes;
			if (image.bytes - 1 > UINTPTR_MAX - cpu)
				return FailPrepare(failure, "address", i + 1);
		}

		Sort(fImages, imageCount);
		for (size_t i = 0; i < imageCount; ++i) {
			const uint64_t address = fImages[i].allocationBase + fImages[i].offset;
			const uint64_t end = address + fImages[i].bytes;
			for (size_t j = 0; j < i; ++j) {
				const uint64_t priorAddress = fImages[j].allocationBase + fImages[j].offset;
				const uint64_t priorEnd = priorAddress + fImages[j].bytes;
				if ((fImages[i].handle == fImages[j].handle
						&& (fImages[i].allocationBase != fImages[j].allocationBase
							|| fImages[i].allocationBytes != fImages[j].allocationBytes))
					|| (address < priorEnd && priorAddress < end))
					return FailPrepare(failure, "overlap", i + 1);
			}
		}

		size_t outputCount = 0;
		for (size_t i = 0; i < imageCount; ++i) {
			const ImageRange& image = fImages[i];
			const uint64_t address = image.allocationBase + image.offset;
			if (mergeAdjacent && outputCount != 0) {
				Vm::CompletionOutput& prior = fOutputs[outputCount - 1];
				const ImageRange& priorAllocation = fImages[i - 1];
				const bool sameAllocation = image.handle == priorAllocation.handle
					&& image.allocationBase == priorAllocation.allocationBase
					&& image.allocationBytes == priorAllocation.allocationBytes;
				if (sameAllocation) {
					const uint64_t priorEnd = prior.gpuAddress + prior.length;
					if (address < priorEnd)
						return FailPrepare(failure, "order", i + 1, outputCount);
					const uintptr_t priorCpu = (uintptr_t)prior.ownerBytes;
					const bool cpuAdjacent = prior.length <= UINTPTR_MAX - priorCpu
						&& priorCpu + prior.length == (uintptr_t)image.ownerBytes;
					if (address == priorEnd && cpuAdjacent) {
						if (image.bytes > SIZE_MAX - prior.length)
							return FailPrepare(failure, "length", i + 1, outputCount);
						prior.length += image.bytes;
						continue;
					}
				}
			}
			if (outputCount >= outputLimit)
				return FailPrepare(failure, "output-limit", i + 1, outputCount);
			fOutputs[outputCount] = {image.handle, address,
				image.ownerBytes, image.bytes};
			++outputCount;
		}
		if (vm.RootStateFor(lease) != Vm::RootLeaseAcquired)
			return FailPrepare(failure, "lease", 0, outputCount);

		fVm = &vm;
		fLease = lease;
		fImageCount = imageCount;
		fOutputCount = outputCount;
		fStage = Prepared;
		return true;
	}

public:

	// The queue retains the captured storage and this single completion
	// until reclaim. Arm before the first possible hardware store. A VM
	// publication attempt, including an ambiguous one, blocks cancellation.
	bool Arm(const Identity& id)
	{
		if (fStage != Prepared || id.vm != fVm || id.lease != fLease
			|| !id.queueHandle || !id.ticket || !id.queueSequence
			|| !id.sequence || !id.nonce || !id.vm->ClaimTransferCompletion(fLease))
			return false;
		fIdentity = id;
		fStage = Armed;
		return true;
	}

	bool WriteBack(const Identity& id, const WritebackEvidence& evidence)
	{
		if (fStage != Armed || !Matches(id)
			|| fVm->RootStateFor(fLease) != Vm::RootPublished
			|| evidence.sequence != fIdentity.sequence || !evidence.clientSwitchedAway
			|| !evidence.retireCookieMatched || !evidence.engineIdleAndErrorClear)
			return false;
		fStage = WritebackInProgress;
		const bool written = fFrame
			? fVm->WriteRetainedOutputs(fLease, fOutputs, fOutputCount)
			: fOutputCount <= MaxOutputs
				&& fVm->WriteRetainedBatch(fLease, fOutputs, fOutputCount, fPages);
		if (!written) {
			fStage = Faulted;
			return false;
		}
		fStage = WritebackComplete;
		return true;
	}

	// The RCS completion callback runs after TLB invalidation and before
	// root release. A later retry of root release must not repeat this step.
	bool ConfirmRetired(const Identity& id, bool tlbInvalidated, bool rootRetired)
	{
		if (fStage != WritebackComplete || !Matches(id) || !tlbInvalidated
			|| !rootRetired || fVm->RootStateFor(fLease) != Vm::RootRetired)
			return false;
		fStage = Retired;
		return true;
	}

	// Check the identity before consuming the queue ledger entry. The
	// owner serializes this check, ledger removal and final accounting.
	bool CanAccountTerminal(const Identity& id) const
	{
		return fStage == Retired && Matches(id) && !fVm->HasRootLease(fLease);
	}

	bool AccountTerminal(const Identity& id)
	{
		if (!CanAccountTerminal(id))
			return false;
		ClearRetained();
		fStage = Terminal;
		return true;
	}

	bool CancelBeforeSubmit()
	{
		if ((fStage != Prepared && fStage != Armed)
			|| fVm->RootStateFor(fLease) != Vm::RootLeaseAcquired)
			return false;
		ClearRetained();
		fStage = Cancelled;
		return true;
	}

private:
	bool Matches(const Identity& id) const
	{
		return id.vm == fVm && id.lease == fLease
			&& id.queueHandle == fIdentity.queueHandle && id.ticket == fIdentity.ticket
			&& id.queueSequence == fIdentity.queueSequence
			&& id.sequence == fIdentity.sequence && id.nonce == fIdentity.nonce;
	}

	static bool Less(const ImageRange& a, const ImageRange& b)
	{
		if (a.handle != b.handle)
			return a.handle < b.handle;
		if (a.allocationBase != b.allocationBase)
			return a.allocationBase < b.allocationBase;
		if (a.allocationBytes != b.allocationBytes)
			return a.allocationBytes < b.allocationBytes;
		return a.offset < b.offset;
	}

	static void Sort(ImageRange* images, size_t count)
	{
		for (size_t i = 1; i < count; ++i) {
			ImageRange value = images[i];
			size_t j = i;
			while (j > 0 && Less(value, images[j - 1])) {
				images[j] = images[j - 1];
				--j;
			}
			images[j] = value;
		}
	}

	void ClearRetained()
	{
		memset(fImages, 0, sizeof(fImages));
		memset(fOutputs, 0, sizeof(fOutputs));
		memset(fPages, 0, sizeof(fPages));
		fFrame = false;
		fLease = 0;
		fVm = NULL;
		fIdentity = {};
		fImageCount = 0;
		fOutputCount = 0;
	}

	static bool ReportFailure(PrepareFailure* failure, const char* reason,
		size_t imageOrdinal = 0, size_t outputsBuilt = 0)
	{
		if (failure)
			*failure = {reason, imageOrdinal, outputsBuilt};
		return false;
	}

	bool FailPrepare(PrepareFailure* failure = NULL, const char* reason = NULL,
		size_t imageOrdinal = 0, size_t outputsBuilt = 0)
	{
		ClearRetained();
		return ReportFailure(failure, reason, imageOrdinal, outputsBuilt);
	}

	Stage fStage;
	bool fFrame;
	const Vm* fVm;
	uint64_t fLease;
	Identity fIdentity;
	size_t fImageCount;
	size_t fOutputCount;
	ImageRange fImages[MaxImages];
	Vm::CompletionOutput fOutputs[kOutputCapacity];
	Vm::OutputPages fPages[kOutputCapacity];
};

#endif
