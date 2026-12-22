// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_SUBMISSION_ARENA_H
#define INTEL_N100_SUBMISSION_ARENA_H

#include "IntelN100ClientVm.h"
#include "IntelN100Gen12BatchValidator.h"
#include "IntelN100Gen12Geometry.h"
#include "IntelN100Gen12RenderStreamAnalyzer.h"

#include <string.h>

// Pre-bound, kernel-owned command snapshots for asynchronous submissions.
// Queue setup owns and pins each slot; this class only manages slot state and
// copies mutable client commands into the private backing. Validation currently
// accepts MI_NOOP, restricted PIPE_CONTROL flushes and PPGTT post-sync writes,
// plus PPGTT MI_STORE_DATA_IMM dword writes to mapped writable BOs, ending in
// MI_BATCH_BUFFER_END. SnapshotChain additionally accepts first-level PPGTT
// MI_BATCH_BUFFER_START links between the supplied batches; it rewrites only
// those validated links to the corresponding kernel-owned slots. It does not
// make caches visible, submit work, or prove retirement.
// Callers serialize every method and keep the VM and slot backing alive.
class IntelN100SubmissionArena {
public:
	static const unsigned kMaxSlots = 64;
	static const unsigned kMaxIndexScratchSlots = 16;

	struct SlotConfig {
		uint64_t bindingHandle;
		uint64_t gpuAddress;
		void* cpuAddress;
		size_t capacity;
	};

	struct ChainEntry {
		uint64_t ticket;
		uint64_t sourceGpuAddress;
		size_t byteCount;
	};

	struct IndexScratchConfig {
		uint64_t bindingHandle;
		uint64_t gpuAddress;
		void* cpuAddress;
		size_t capacity;
	};

	enum SlotState { Free, Acquired, Staged, Validated, InFlight, Retained };

	IntelN100SubmissionArena()
		: fVm(NULL), fSlots(), fSlotCount(0), fActiveCount(0),
		  fRuntime(), fIndexScratchSlots(),
		  fIndexScratchRuntime(), fIndexScratchSlotCount(0)
	{
		for (unsigned i = 0; i < kMaxSlots; ++i)
			fRuntime[i].indexScratchSlot = -1;
	}

	IntelN100SubmissionArena(const IntelN100SubmissionArena&) = delete;
	IntelN100SubmissionArena& operator=(const IntelN100SubmissionArena&) = delete;

	// Idle arenas release their exclusive VM claim on destruction. If tickets
	// remain active, keep the claim attached so teardown stays fail-closed.
	~IntelN100SubmissionArena()
	{
		if (fVm != NULL && fActiveCount == 0)
			Uninitialize();
	}

	bool Initialize(IntelN100ClientVm& vm, const SlotConfig* slots,
		unsigned count)
	{
		return Initialize(vm, slots, count, NULL, 0);
	}

	bool Initialize(IntelN100ClientVm& vm, const SlotConfig* slots,
		unsigned count, const IndexScratchConfig* indexScratchSlots,
		unsigned indexScratchCount)
	{
		if (fVm != NULL || slots == NULL || count == 0 || count > kMaxSlots
			|| (indexScratchSlots == NULL) != (indexScratchCount == 0)
			|| indexScratchCount > kMaxIndexScratchSlots
			|| vm.CurrentState() != IntelN100ClientVm::Ready
			|| vm.RootLeaseActive())
			return false;

		for (unsigned i = 0; i < count; ++i) {
			if (!ValidSlot(vm, slots[i]))
				return false;
			for (unsigned j = 0; j < i; ++j) {
				if (slots[i].bindingHandle == slots[j].bindingHandle
					|| GpuRangesOverlap(slots[i], slots[j])
					|| CpuRangesOverlap(slots[i], slots[j]))
					return false;
			}
		}
		for (unsigned i = 0; i < indexScratchCount; ++i) {
			if (!ValidIndexScratchSlot(vm, indexScratchSlots[i]))
				return false;
			for (unsigned j = 0; j < count; ++j) {
				if (GpuRangesOverlap(indexScratchSlots[i].gpuAddress,
						indexScratchSlots[i].capacity, slots[j].gpuAddress,
						slots[j].capacity)
					|| CpuRangesOverlap(indexScratchSlots[i].cpuAddress,
						indexScratchSlots[i].capacity, slots[j].cpuAddress,
						slots[j].capacity))
					return false;
			}
			for (unsigned j = 0; j < i; ++j) {
				if (GpuRangesOverlap(indexScratchSlots[i].gpuAddress,
						indexScratchSlots[i].capacity,
						indexScratchSlots[j].gpuAddress,
						indexScratchSlots[j].capacity)
					|| CpuRangesOverlap(indexScratchSlots[i].cpuAddress,
						indexScratchSlots[i].capacity,
						indexScratchSlots[j].cpuAddress,
						indexScratchSlots[j].capacity))
					return false;
			}
		}
		if (!vm.AttachSubmissionArena())
			return false;

		memset(fRuntime, 0, sizeof(fRuntime));
		for (unsigned i = 0; i < kMaxSlots; ++i)
			fRuntime[i].indexScratchSlot = -1;
		memset(fIndexScratchRuntime, 0, sizeof(fIndexScratchRuntime));
		memcpy(fSlots, slots, count * sizeof(SlotConfig));
		if (indexScratchCount != 0) {
			memcpy(fIndexScratchSlots, indexScratchSlots,
				indexScratchCount * sizeof(IndexScratchConfig));
		}
		fVm = &vm;
		fSlotCount = count;
		fActiveCount = 0;
		fIndexScratchSlotCount = indexScratchCount;
		return true;
	}

	bool Uninitialize()
	{
		if (fVm == NULL || fActiveCount != 0)
			return false;
		for (unsigned i = 0; i < fIndexScratchSlotCount; ++i) {
			if (fIndexScratchRuntime[i].ticket != 0)
				return false;
		}
		if (!fVm->DetachSubmissionArena())
			return false;
		fVm = NULL;
		memset(fSlots, 0, sizeof(fSlots));
		memset(fIndexScratchSlots, 0, sizeof(fIndexScratchSlots));
		memset(fIndexScratchRuntime, 0, sizeof(fIndexScratchRuntime));
		fSlotCount = 0;
		fIndexScratchSlotCount = 0;
		return true;
	}

	size_t CommandCapacity(unsigned slot) const
	{
		return slot < fSlotCount ? fSlots[slot].capacity : 0;
	}

	unsigned FreeSlotCount() const
	{
		unsigned count = 0;
		for (unsigned i = 0; i < fSlotCount; ++i) {
			if (fRuntime[i].state == Free)
				++count;
		}
		return count;
	}

	unsigned FreeIndexScratchCount() const
	{
		unsigned count = 0;
		for (unsigned i = 0; i < fIndexScratchSlotCount; ++i) {
			if (fIndexScratchRuntime[i].ticket == 0)
				++count;
		}
		return count;
	}

	unsigned OutstandingCount() const { return fActiveCount; }

	bool Acquire(uint64_t& ticket)
	{
		ticket = 0;
		if (fVm == NULL)
			return false;
		for (unsigned i = 0; i < fSlotCount; ++i) {
			if (fRuntime[i].state != Free)
				continue;
			ticket = fVm->AllocateSubmissionTicket();
			if (ticket == 0)
				return false;
			fRuntime[i] = {};
			fRuntime[i].indexScratchSlot = -1;
			fRuntime[i].state = Acquired;
			fRuntime[i].token = ticket;
			fRuntime[i].lease = 0;
			fRuntime[i].byteCount = 0;
			++fActiveCount;
			return true;
		}
		return false;
	}

	// The source may change while it is copied. Validation and submission use
	// only this kernel-owned snapshot, never the mutable client range.
	bool Snapshot(uint64_t ticket, uint64_t lease, uint64_t sourceGpuAddress,
		size_t byteCount)
	{
		const int index = Find(ticket);
		if (index < 0 || fRuntime[index].state != Acquired)
			return false;

		const SlotConfig& slot = fSlots[index];
		if (lease == 0
			|| !fVm->RootLeaseAllowsAccess(lease) || byteCount == 0
			|| byteCount > slot.capacity
			|| !fVm->BindingMatches(slot.bindingHandle, slot.cpuAddress,
				slot.gpuAddress, slot.capacity, true)
			|| !fVm->MappedGpuRangeAllowed(slot.gpuAddress, slot.capacity, false)
			|| !fVm->MappedGpuRangeAllowed(sourceGpuAddress, byteCount, false)
			|| !fVm->CopyMappedRange(sourceGpuAddress,
				slot.cpuAddress, byteCount))
			return false;

		fRuntime[index].lease = lease;
		fRuntime[index].sourceGpuAddress = sourceGpuAddress;
		fRuntime[index].byteCount = byteCount;
		fRuntime[index].state = Staged;
		return true;
	}

	// Atomically snapshots a caller-ordered primary batch chain, verifies that
	// every client link reaches exactly the next supplied batch, relocates those
	// links to private slots, and validates the relocated chain again. A failure
	// after preflight consumes and frees every ticket in the chain; callers must
	// acquire new tickets before retrying. This path accepts only the validator's
	// restricted packet set, not general ANV rendering commands.
	bool SnapshotChain(uint64_t lease, const ChainEntry* entries,
		unsigned count, IntelN100Gen12BatchValidator::Report* report = NULL)
	{
		if (report != NULL)
			*report = {IntelN100Gen12BatchValidator::InvalidArgument,
				0, 0, 0, 0, 0};
		if (fVm == NULL || entries == NULL || count == 0
			|| count > fSlotCount || lease == 0
			|| !fVm->RootLeaseAllowsAccess(lease)) {
			SetReport(report, IntelN100Gen12BatchValidator::InvalidArgument,
				0, 0);
			return false;
		}

		int indices[kMaxSlots];
		for (unsigned i = 0; i < count; ++i) {
			indices[i] = Find(entries[i].ticket);
			if (indices[i] < 0
				|| fRuntime[indices[i]].state != Acquired) {
				SetReport(report,
					IntelN100Gen12BatchValidator::InvalidArgument, i, 0);
				return false;
			}
			if (entries[i].byteCount == 0
				|| entries[i].byteCount > fSlots[indices[i]].capacity) {
				SetReport(report, IntelN100Gen12BatchValidator::InvalidSize,
					i, entries[i].sourceGpuAddress);
				return false;
			}
			const uint64_t addressLimit = UINT64_C(1) << 48;
			if ((entries[i].sourceGpuAddress & 7) != 0
				|| entries[i].sourceGpuAddress >= addressLimit
				|| (uint64_t)entries[i].byteCount
					> addressLimit - entries[i].sourceGpuAddress) {
				SetReport(report, IntelN100Gen12BatchValidator::InvalidAddress,
					i, entries[i].sourceGpuAddress);
				return false;
			}
			if (!fVm->MappedGpuRangeAllowed(entries[i].sourceGpuAddress,
					entries[i].byteCount, false)) {
				SetReport(report,
					IntelN100Gen12BatchValidator::InvalidMemoryRange, i,
					entries[i].sourceGpuAddress);
				return false;
			}
			for (unsigned j = 0; j < i; ++j) {
				if (indices[i] == indices[j]
					|| entries[i].sourceGpuAddress == entries[j].sourceGpuAddress) {
					SetReport(report,
						IntelN100Gen12BatchValidator::InvalidArgument, i,
						entries[i].sourceGpuAddress);
					return false;
				}
			}
		}

		unsigned copied = 0;
		for (; copied < count; ++copied) {
			const SlotConfig& slot = fSlots[indices[copied]];
			if (!fVm->BindingMatches(slot.bindingHandle, slot.cpuAddress,
					slot.gpuAddress, slot.capacity, true)
				|| !fVm->MappedGpuRangeAllowed(slot.gpuAddress,
					slot.capacity, false)
				|| !fVm->CopyMappedRange(entries[copied].sourceGpuAddress,
					slot.cpuAddress, entries[copied].byteCount))
				break;
		}
		if (copied != count) {
			SetReport(report,
				IntelN100Gen12BatchValidator::InvalidMemoryRange, copied,
				entries[copied].sourceGpuAddress);
			ResetChain(indices, count);
			return false;
		}

		for (unsigned i = 0; i < count; ++i) {
			Runtime& runtime = fRuntime[indices[i]];
			runtime.lease = lease;
			runtime.byteCount = entries[i].byteCount;
			runtime.state = Staged;
		}

		IntelN100Gen12BatchValidator::Report parsed[kMaxSlots] = {};
		for (unsigned i = 0; i < count; ++i) {
			parsed[i].result = IntelN100Gen12BatchValidator::InvalidArgument;
			const SlotConfig& slot = fSlots[indices[i]];
			BatchTarget target = {i + 1 < count,
				i + 1 < count ? entries[i + 1].sourceGpuAddress : 0};
			if (!ValidateChainEntry(entries[i], slot, target, &parsed[i])) {
				if (report != NULL) {
					*report = parsed[i];
					report->batchIndex = i;
				}
				ResetChain(indices, count);
				return false;
			}
		}

		// Only the validated terminal BBS packet is changed. The second pass
		// proves that each private target still matches the supplied slot order.
		for (unsigned i = 0; i + 1 < count; ++i) {
			uint32_t* dwords = (uint32_t*)fSlots[indices[i]].cpuAddress;
			const size_t offset = parsed[i].dwordOffset;
			const uint64_t target = fSlots[indices[i + 1]].gpuAddress;
			dwords[offset + 1] = uint32_t(target);
			dwords[offset + 2] = uint32_t(target >> 32);
		}
		for (unsigned i = 0; i < count; ++i) {
			const SlotConfig& slot = fSlots[indices[i]];
			BatchTarget target = {i + 1 < count,
				i + 1 < count ? fSlots[indices[i + 1]].gpuAddress : 0};
			IntelN100Gen12BatchValidator::Report checked = {};
			if (!ValidateChainEntry(entries[i], slot, target, &checked)) {
				if (report != NULL) {
					*report = checked;
					report->batchIndex = i;
				}
				ResetChain(indices, count);
				return false;
			}
			fRuntime[indices[i]].state = Validated;
			fRuntime[indices[i]].chainLeader = entries[0].ticket;
			fRuntime[indices[i]].chainPosition = i;
			fRuntime[indices[i]].chainCount = count;
		}

		if (report != NULL) {
			*report = parsed[count - 1];
			report->batchIndex = count - 1;
		}
		return true;
	}

	// Check the original handle and selection under the same VM lease before
	// handing out the frozen bytes. Callers hold the arena lock while using
	// the pointer, so cancellation or reuse cannot race the image builder.
	bool GetSnapshot(const IntelN100ClientVm& vm, uint64_t lease, uint64_t ticket,
		const IntelN100ClientVm::ClientRange& selection, const void** cpuAddress,
		size_t* byteCount) const
	{
		if (cpuAddress == NULL || byteCount == NULL)
			return false;
		*cpuAddress = NULL;
		*byteCount = 0;
		const int index = Find(ticket);
		if (index < 0 || fVm != &vm || fRuntime[index].state != Staged
			|| fRuntime[index].lease != lease
			|| fRuntime[index].sourceGpuAddress != selection.requestedAddress
			|| fRuntime[index].byteCount != selection.requestedBytes)
			return false;
		IntelN100ClientVm::ClientRange resolved = {};
		const SlotConfig& slot = fSlots[index];
		if (!vm.ResolveClientBufferRangeForSnapshot(lease, selection.handle,
				selection.offset, selection.requestedBytes, false, resolved)
			|| resolved.requestedAddress != selection.requestedAddress
			|| !vm.BindingMatches(slot.bindingHandle, slot.cpuAddress,
				slot.gpuAddress, slot.capacity, true)
			|| !vm.KernelBufferRangeMatches(slot.cpuAddress, slot.gpuAddress,
				slot.capacity))
			return false;
		*cpuAddress = slot.cpuAddress;
		*byteCount = fRuntime[index].byteCount;
		return true;
	}

	// Analyze immutable snapshots staged individually with Snapshot(). The two
	// triangle operations may select distinct index ranges, kept in the same
	// scratch allocation and released together with the command ticket.
	// The caller must hold the same serialization used for every arena/VM
	// method across this call, including all owner callbacks.
	IntelN100Gen12RenderStreamAnalyzer::Result AnalyzeRenderStream(
		uint64_t lease, const ChainEntry* entries, unsigned count,
		IntelN100Gen12RenderStreamAnalyzer::Analysis& analysis,
		IntelN100Gen12RenderStreamAnalyzer::Report* report = NULL,
		IntelN100Gen12RenderStreamAnalyzer::RenderStageState::
			BtpAlignmentMode btpAlignmentMode =
				IntelN100Gen12RenderStreamAnalyzer::RenderStageState::
					kBtpAlignmentUnknown)
	{
		IntelN100Gen12RenderStreamAnalyzer::Workspace workspace;
		return AnalyzeRenderStream(lease, entries, count, workspace, analysis,
			report, btpAlignmentMode);
	}

	IntelN100Gen12RenderStreamAnalyzer::Result AnalyzeRenderStream(
		uint64_t lease, const ChainEntry* entries, unsigned count,
		IntelN100Gen12RenderStreamAnalyzer::Workspace& workspace,
		IntelN100Gen12RenderStreamAnalyzer::Analysis& analysis,
		IntelN100Gen12RenderStreamAnalyzer::Report* report = NULL,
		IntelN100Gen12RenderStreamAnalyzer::RenderStageState::
			BtpAlignmentMode btpAlignmentMode =
				IntelN100Gen12RenderStreamAnalyzer::RenderStageState::
					kBtpAlignmentUnknown,
		uint64_t scratchAddress = 0,
		IntelN100Gen12RenderStreamAnalyzer::StagedDrawAnalysis* staged = NULL,
		bool textured = false, bool twoPass = false,
		uint8_t additionalSceneDraws = 0, bool sceneDepthClear = false,
		bool dualColorTargets = false, bool pairedReadback = false,
		IntelN100Gen12RenderStreamAnalyzer::TransferRun* transfers = NULL)
	{
		typedef IntelN100Gen12RenderStreamAnalyzer Analyzer;
		analysis = {};
		if (transfers != NULL) {
			transfers->count = 0;
			transfers->terminalDisable = {};
			if (count != 1 || staged != NULL || textured || twoPass || pairedReadback)
				return SetRenderReport(report, Analyzer::InvalidArgument, 0);
		}
		if (staged != NULL)
			memset(staged, 0, sizeof(*staged));
		if (report != NULL)
			*report = {Analyzer::InvalidArgument, 0, 0, 0, 0, 0};
		if (fVm == NULL || entries == NULL || count == 0
			|| count > Analyzer::kMaxSegments || count > fSlotCount
			|| (staged != NULL && count != 1)
			|| (pairedReadback && (staged == NULL || twoPass || textured))
			|| ((additionalSceneDraws != 0 || sceneDepthClear || dualColorTargets) && (!twoPass || staged == NULL)))
			return SetRenderReport(report, Analyzer::InvalidArgument, 0);
		if (lease == 0 || !fVm->RootLeaseAllowsAccess(lease))
			return SetRenderReport(report, Analyzer::InvalidLease, 0);

		Analyzer::BatchView views[Analyzer::kMaxSegments] = {};
		int indices[Analyzer::kMaxSegments] = {};
		for (unsigned i = 0; i < count; ++i) {
			indices[i] = Find(entries[i].ticket);
			if (indices[i] < 0 || fRuntime[indices[i]].state != Staged)
				return SetRenderReport(report, Analyzer::NotStaged, i);
			const Runtime& runtime = fRuntime[indices[i]];
			if (runtime.lease != lease || runtime.sourceGpuAddress
					!= entries[i].sourceGpuAddress
				|| runtime.byteCount != entries[i].byteCount)
				return SetRenderReport(report, Analyzer::SnapshotMismatch, i);
			if (runtime.chainCount != 0)
				return SetRenderReport(report, Analyzer::NotStaged, i);
			for (unsigned previous = 0; previous < i; ++previous) {
				if (indices[previous] == indices[i])
					return SetRenderReport(report, Analyzer::SnapshotMismatch, i);
			}

			const SlotConfig& slot = fSlots[indices[i]];
			if (!fVm->BindingMatches(slot.bindingHandle, slot.cpuAddress,
					slot.gpuAddress, slot.capacity, true)
				|| !fVm->KernelBufferRangeMatches(slot.cpuAddress,
					slot.gpuAddress, slot.capacity))
				return SetRenderReport(report, Analyzer::InvalidOwnerMapping, i);
			if (!fVm->RootLeaseAllowsAccess(lease)
				|| !fVm->ClientBufferRangeAllowed(entries[i].sourceGpuAddress,
					entries[i].byteCount, false))
				return SetRenderReport(report, Analyzer::InvalidOwnerMapping, i);

			const uint64_t sourceAddress = entries[i].sourceGpuAddress;
			const uint64_t sourceEnd = sourceAddress
				+ (uint64_t)entries[i].byteCount;
			for (unsigned slotIndex = 0; slotIndex < fSlotCount; ++slotIndex) {
				const SlotConfig& privateSlot = fSlots[slotIndex];
				const uint64_t privateEnd = privateSlot.gpuAddress
					+ (uint64_t)privateSlot.capacity;
				if (sourceAddress < privateEnd
					&& privateSlot.gpuAddress < sourceEnd)
					return SetRenderReport(report,
						Analyzer::InvalidOwnerMapping, i);
			}

			views[i] = {sourceAddress,
				(const uint32_t*)slot.cpuAddress, runtime.byteCount};
		}

		OwnerRangeContext context = {fVm, lease};
		if (transfers != NULL)
			return Analyzer::AnalyzeTransfers(views[0], CheckClientRange, &context,
				workspace, *transfers, report, btpAlignmentMode, scratchAddress);
		ExternalConstantContext constantContext = {this, lease,
			entries[0].ticket, entries[0].sourceGpuAddress, entries[0].byteCount};
		Analyzer::PushConstantPolicy::ExternalSourceResolver constantResolver = {
			ResolveExternalConstantRange, &constantContext};
		const int scratchIndex = FindFreeIndexScratch();
		IndexSnapshotContext indexContext = {};
		if (scratchIndex >= 0 && ValidIndexScratchSlot(*fVm, fIndexScratchSlots[scratchIndex])) {
			const IndexScratchConfig& scratch = fIndexScratchSlots[scratchIndex];
			indexContext.vm = fVm;
			indexContext.lease = lease;
			indexContext.bytes = (uint8_t*)scratch.cpuAddress;
			indexContext.capacity = scratch.capacity;
			// Each scene draw and the presentation draw may select a distinct
			// index interval. All intervals share this ticket's scratch capacity.
			indexContext.maxRanges = twoPass && staged != NULL
				? kMaxStagedIndexRanges : 1;
		}
		const auto readIndex = indexContext.bytes != NULL ? ReadIndexSnapshot : NULL;
		void* indexData = readIndex != NULL ? &indexContext : NULL;
		const Analyzer::Result result = pairedReadback
			? Analyzer::AnalyzePairedReadbacks(views[0], CheckClientRange, &context,
				workspace, *staged, report, btpAlignmentMode, scratchAddress)
			: staged != NULL
			? (twoPass
				? Analyzer::AnalyzeStagedTwoPassDraw(views[0], CheckClientRange,
					&context, workspace, *staged, report, btpAlignmentMode,
					readIndex, indexData, scratchAddress, additionalSceneDraws,
					sceneDepthClear, &constantResolver, dualColorTargets)
				: Analyzer::AnalyzeStagedDraw(views[0], CheckClientRange, &context,
					workspace, *staged, report, btpAlignmentMode, readIndex, indexData,
					scratchAddress, textured))
			: Analyzer::Analyze(views, count, CheckClientRange, &context, workspace,
				analysis, report, btpAlignmentMode, readIndex, indexData, scratchAddress);
		if (result == Analyzer::Success && indexContext.proof.count != 0) {
			// A staged stream has exactly one command slot for both passes.
			const size_t segment = staged != NULL ? 0
				: analysis.drawState.firstIndexLocation.segmentIndex;
			const int ticketIndex = segment < count ? indices[segment] : -1;
			if (ticketIndex < 0 || scratchIndex < 0
				|| fRuntime[ticketIndex].indexScratchSlot >= 0
				|| fRuntime[ticketIndex].geometryPlanValid
				|| fIndexScratchRuntime[scratchIndex].ticket != 0
				|| (staged == NULL && (!analysis.drawState.indexed
					|| !analysis.drawState.firstIndexLocation.valid))) {
				analysis = {};
				if (staged != NULL)
					memset(staged, 0, sizeof(*staged));
				return SetRenderReport(report, Analyzer::IndexSnapshotUnavailable, 0);
			}
			indexContext.proof.ticket = entries[segment].ticket;
			fIndexScratchRuntime[scratchIndex] = indexContext.proof;
			fRuntime[ticketIndex].indexScratchSlot = scratchIndex;
		}
		return result;
	}

	// Reuse the exact indices that were validated for this staged command.
	bool CopyRenderIndexSnapshot(uint64_t ticket, uint64_t lease, uint64_t sourceGpu,
		size_t byteCount, void* destination) const
	{
		const int index = Find(ticket);
		if (index < 0 || destination == NULL || byteCount == 0
			|| fVm == NULL || !fVm->RootLeaseAllowsAccess(lease))
			return false;
		const Runtime& runtime = fRuntime[index];
		const int slot = runtime.indexScratchSlot;
		if (runtime.state != Staged || runtime.lease != lease || slot < 0
			|| (unsigned)slot >= fIndexScratchSlotCount)
			return false;
		const IndexScratchRuntime& proof = fIndexScratchRuntime[slot];
		const IndexScratchConfig& scratch = fIndexScratchSlots[slot];
		if (proof.ticket != ticket || proof.count > kMaxStagedIndexRanges
			|| !ValidIndexScratchSlot(*fVm, scratch))
			return false;
		for (unsigned i = 0; i < proof.count; ++i) {
			const auto& range = proof.ranges[i];
			if (range.sourceGpuAddress != sourceGpu || range.byteCount != byteCount)
				continue;
			if (range.offset > scratch.capacity || byteCount > scratch.capacity - range.offset)
				return false;
			memcpy(destination, (const uint8_t*)scratch.cpuAddress + range.offset, byteCount);
			return true;
		}
		return false;
	}

	// Any live-source resource copy is scoped to the same frozen command
	// ticket. Index data must instead come from its selected private range.
	bool CopyRenderResource(const IntelN100ClientVm& vm, uint64_t lease,
		uint64_t ticket, uint64_t sourceGpu, size_t byteCount, void* destination,
		bool selectedIndices) const
	{
		const int index = Find(ticket);
		if (index < 0 || fVm != &vm || fRuntime[index].state != Staged
			|| fRuntime[index].lease != lease)
			return false;
		if (selectedIndices)
			return CopyRenderIndexSnapshot(ticket, lease, sourceGpu, byteCount, destination);
		IntelN100ClientVm::ClientRange range = {};
		return vm.CopyClientRangeForSnapshot(lease, sourceGpu, byteCount, destination, range);
	}

	// Draw metadata must come from this ticket's immutable command snapshot.
	// This only checks resource ranges and reserves index bytes for the ticket;
	// it does not validate the batch or authorize hardware publication.
	IntelN100Gen12Geometry::Result AnalyzeGeometry(uint64_t ticket,
		const IntelN100Gen12Geometry::Draw& draw,
		const IntelN100Gen12Geometry::IndexBuffer* indexBuffer,
		const IntelN100Gen12Geometry::VertexBuffer* vertexBuffers,
		size_t vertexBufferCount,
		const IntelN100Gen12Geometry::VertexElement* vertexElements,
		size_t vertexElementCount, IntelN100Gen12Geometry::Plan& plan)
	{
		plan = {};
		const int index = Find(ticket);
		if (fVm == NULL || index < 0
			|| fRuntime[index].state != Staged
			|| fRuntime[index].chainCount != 0
			|| fRuntime[index].geometryPlanValid || fRuntime[index].indexScratchSlot >= 0)
			return IntelN100Gen12Geometry::InvalidArgument;

		Runtime& runtime = fRuntime[index];
		if (!fVm->RootLeaseAllowsAccess(runtime.lease))
			return IntelN100Gen12Geometry::NoActiveLease;

		int scratchIndex = -1;
		if (draw.indexed && draw.indexCount != 0) {
			scratchIndex = FindFreeIndexScratch();
			if (scratchIndex < 0 || !ValidIndexScratchSlot(*fVm, fIndexScratchSlots[scratchIndex]))
				return IntelN100Gen12Geometry::InsufficientScratch;
		}

		const IndexScratchConfig* scratch = scratchIndex >= 0
			? &fIndexScratchSlots[scratchIndex] : NULL;
		IntelN100Gen12Geometry::Plan candidate = {};
		const IntelN100Gen12Geometry::Result result =
			fVm->AnalyzeGen12Geometry(runtime.lease, draw, indexBuffer,
				scratch != NULL ? (uint8_t*)scratch->cpuAddress : NULL,
				scratch != NULL ? scratch->gpuAddress : 0,
				scratch != NULL ? scratch->capacity : 0, vertexBuffers,
				vertexBufferCount, vertexElements, vertexElementCount,
				candidate);
		if (result != IntelN100Gen12Geometry::Success)
			return result;

		if (scratchIndex >= 0) {
			fIndexScratchRuntime[scratchIndex].ticket = ticket;
			runtime.indexScratchSlot = scratchIndex;
		}
		runtime.geometryPlan = candidate;
		runtime.geometryPlanValid = true;
		plan = candidate;
		return IntelN100Gen12Geometry::Success;
	}

	bool GetGeometryPlan(uint64_t ticket,
		IntelN100Gen12Geometry::Plan& plan) const
	{
		plan = {};
		const int index = Find(ticket);
		if (index < 0 || !fRuntime[index].geometryPlanValid)
			return false;
		plan = fRuntime[index].geometryPlan;
		return true;
	}

	// The current batch grammar rejects general render packets. When render
	// packet support is added, validation and submission must require this ticket's
	// geometry plan and emit its ownerIndexGpuAddress, never a client index address.
	bool ValidateAndMark(uint64_t ticket,
		IntelN100Gen12BatchValidator::Report* report = NULL)
	{
		if (report != NULL)
			*report = {IntelN100Gen12BatchValidator::InvalidArgument,
				0, 0, 0, 0, 0};
		const int index = Find(ticket);
		if (index < 0 || fRuntime[index].state != Staged
			|| !fVm->RootLeaseAllowsAccess(fRuntime[index].lease))
			return false;

		const SlotConfig& slot = fSlots[index];
		if (!fVm->BindingMatches(slot.bindingHandle, slot.cpuAddress,
			slot.gpuAddress, slot.capacity, true)
			|| !fVm->MappedGpuRangeAllowed(slot.gpuAddress, slot.capacity,
				false))
			return false;

		if (IntelN100Gen12BatchValidator::Validate(
				(const uint32_t*)slot.cpuAddress,
				fRuntime[index].byteCount, slot.gpuAddress, slot.capacity,
				CheckMappedRange, fVm, report)
				!= IntelN100Gen12BatchValidator::Success)
			return false;

		fRuntime[index].state = Validated;
		return true;
	}

	bool Submit(uint64_t ticket, uint64_t lease, uint64_t& gpuAddress)
	{
		gpuAddress = 0;
		const int index = Find(ticket);
		if (index < 0 || fRuntime[index].state != Validated
			|| fRuntime[index].chainCount != 0
			|| fRuntime[index].lease != lease
			|| !fVm->RootLeaseAllowsAccess(lease)
			|| !fVm->BindingMatches(fSlots[index].bindingHandle,
				fSlots[index].cpuAddress, fSlots[index].gpuAddress,
				fSlots[index].capacity, true)
			|| !fVm->MappedGpuRangeAllowed(fSlots[index].gpuAddress,
				fSlots[index].capacity, false))
			return false;
		fRuntime[index].state = InFlight;
		gpuAddress = fSlots[index].gpuAddress;
		return true;
	}

	// Validates the complete reservation before changing any slot state, so an
	// invalid chain cannot leave only part of its batch set in flight.
	bool SubmitChain(const uint64_t* tickets, unsigned count, uint64_t lease,
		uint64_t* gpuAddresses, unsigned addressCapacity)
	{
		if (tickets == NULL || gpuAddresses == NULL || count == 0
			|| count > fSlotCount || addressCapacity < count || fVm == NULL
			|| lease == 0 || !fVm->RootLeaseAllowsAccess(lease))
			return false;
		int indices[kMaxSlots];
		for (unsigned i = 0; i < count; ++i) {
			indices[i] = Find(tickets[i]);
			if (indices[i] < 0 || fRuntime[indices[i]].state != Validated
				|| fRuntime[indices[i]].lease != lease
				|| fRuntime[indices[i]].chainLeader != tickets[0]
				|| fRuntime[indices[i]].chainPosition != i
				|| fRuntime[indices[i]].chainCount != count
				|| !fVm->BindingMatches(fSlots[indices[i]].bindingHandle,
					fSlots[indices[i]].cpuAddress,
					fSlots[indices[i]].gpuAddress,
					fSlots[indices[i]].capacity, true)
				|| !fVm->MappedGpuRangeAllowed(fSlots[indices[i]].gpuAddress,
					fSlots[indices[i]].capacity, false))
				return false;
			for (unsigned j = 0; j < i; ++j) {
				if (indices[i] == indices[j])
					return false;
			}
		}
		for (unsigned i = 0; i < count; ++i) {
			gpuAddresses[i] = fSlots[indices[i]].gpuAddress;
			fRuntime[indices[i]].state = InFlight;
		}
		return true;
	}

	// A timeout or ambiguous completion retains the slot. The queue can retry
	// this operation only after it has stronger evidence that the GPU retired.
	bool Retire(uint64_t ticket, uint64_t lease, bool retirementComplete)
	{
		const int index = Find(ticket);
		if (index < 0 || (fRuntime[index].state != InFlight
				&& fRuntime[index].state != Retained)
			|| fRuntime[index].chainCount != 0
			|| fRuntime[index].lease != lease || !fVm->HasRootLease(lease))
			return false;
		if (!retirementComplete) {
			fRuntime[index].state = Retained;
			return false;
		}
		Reset(index);
		return true;
	}

	bool RetireChain(const uint64_t* tickets, unsigned count, uint64_t lease,
		bool retirementComplete)
	{
		if (tickets == NULL || count == 0 || count > fSlotCount || fVm == NULL
			|| lease == 0 || !fVm->HasRootLease(lease))
			return false;
		int indices[kMaxSlots];
		for (unsigned i = 0; i < count; ++i) {
			indices[i] = Find(tickets[i]);
			if (indices[i] < 0
				|| (fRuntime[indices[i]].state != InFlight
					&& fRuntime[indices[i]].state != Retained)
				|| fRuntime[indices[i]].lease != lease
				|| fRuntime[indices[i]].chainLeader != tickets[0]
				|| fRuntime[indices[i]].chainPosition != i
				|| fRuntime[indices[i]].chainCount != count)
				return false;
			for (unsigned j = 0; j < i; ++j) {
				if (indices[i] == indices[j])
					return false;
			}
		}
		if (!retirementComplete) {
			for (unsigned i = 0; i < count; ++i)
				fRuntime[indices[i]].state = Retained;
			return false;
		}
		for (unsigned i = 0; i < count; ++i)
			Reset(indices[i]);
		return true;
	}

	bool CancelChain(const uint64_t* tickets, unsigned count)
	{
		if (tickets == NULL || count == 0 || count > fSlotCount)
			return false;
		int indices[kMaxSlots];
		const int first = Find(tickets[0]);
		if (first < 0)
			return false;
		const Runtime& firstRuntime = fRuntime[first];
		for (unsigned i = 0; i < count; ++i) {
			indices[i] = Find(tickets[i]);
			if (indices[i] < 0 || (fRuntime[indices[i]].state != Acquired
					&& fRuntime[indices[i]].state != Staged
					&& fRuntime[indices[i]].state != Validated)
				|| fRuntime[indices[i]].chainCount != firstRuntime.chainCount
				|| (firstRuntime.chainCount != 0
					&& (fRuntime[indices[i]].chainLeader != tickets[0]
						|| fRuntime[indices[i]].chainPosition != i
						|| fRuntime[indices[i]].chainCount != count)))
				return false;
			for (unsigned j = 0; j < i; ++j) {
				if (indices[i] == indices[j])
					return false;
			}
		}
		for (unsigned i = 0; i < count; ++i)
			Reset(indices[i]);
		return true;
	}

	bool Cancel(uint64_t ticket)
	{
		const int index = Find(ticket);
		if (index < 0 || (fRuntime[index].state != Acquired
				&& fRuntime[index].state != Staged
				&& fRuntime[index].state != Validated)
			|| fRuntime[index].chainCount != 0)
			return false;
		Reset(index);
		return true;
	}

	SlotState StateFor(uint64_t ticket) const
	{
		const int index = Find(ticket);
		return index < 0 ? Free : fRuntime[index].state;
	}

private:
	static void SetReport(IntelN100Gen12BatchValidator::Report* report,
		IntelN100Gen12BatchValidator::Result result, unsigned batchIndex,
		uint64_t gpuAddress)
	{
		if (report != NULL)
			*report = {result, 0, 0, 0, gpuAddress, batchIndex};
	}

	struct BatchTarget {
		bool allowed;
		uint64_t address;
	};

	struct Runtime {
		uint64_t token;
		uint64_t lease;
		uint64_t sourceGpuAddress;
		size_t byteCount;
		uint64_t chainLeader;
		unsigned chainPosition;
		unsigned chainCount;
		int indexScratchSlot;
		bool geometryPlanValid;
		IntelN100Gen12Geometry::Plan geometryPlan;
		SlotState state;
	};

	struct SelectedIndices {
		uint64_t sourceGpuAddress;
		size_t byteCount;
		size_t offset;
	};

	static const unsigned kMaxStagedIndexRanges = 2
		+ IntelN100Gen12RenderStreamAnalyzer::StagedDrawAnalysis::kMaxAdditionalSceneDraws;
	struct IndexScratchRuntime {
		uint64_t ticket;
		unsigned count;
		SelectedIndices ranges[kMaxStagedIndexRanges];
	};

	struct OwnerRangeContext {
		const IntelN100ClientVm* vm;
		uint64_t lease;
	};

	struct ExternalConstantContext {
		const IntelN100SubmissionArena* arena;
		uint64_t lease;
		uint64_t ticket;
		uint64_t commandAddress;
		size_t commandBytes;
	};

	struct IndexSnapshotContext {
		const IntelN100ClientVm* vm;
		uint64_t lease;
		uint8_t* bytes;
		size_t capacity;
		unsigned maxRanges;
		size_t used;
		IndexScratchRuntime proof;
	};

	static IntelN100Gen12RenderStreamAnalyzer::Result SetRenderReport(
		IntelN100Gen12RenderStreamAnalyzer::Report* report,
		IntelN100Gen12RenderStreamAnalyzer::Result result, unsigned segment)
	{
		if (report != NULL)
			*report = {result, segment, 0, 0, 0, 0};
		return result;
	}

	static uint64_t ResolveExternalConstant(void* context, uint64_t gpuAddress, size_t bytes)
	{
		const auto* owner = (const OwnerRangeContext*)context;
		IntelN100ClientVm::ClientRange range = {};
		return owner != NULL && owner->vm != NULL
			&& owner->vm->ResolveClientRangeForSnapshot(owner->lease, gpuAddress,
				bytes, false, range) ? range.handle : 0;
	}

	static bool CheckClientRange(void* context, uint64_t gpuAddress,
		size_t length)
	{
		const OwnerRangeContext* owner = (const OwnerRangeContext*)context;
		return owner != NULL && owner->vm != NULL
			&& owner->vm->RootLeaseAllowsAccess(owner->lease)
			&& owner->vm->ClientBufferRangeAllowed(gpuAddress, length, false);
	}

	static uint64_t ResolveExternalConstantRange(void* context,
		uint64_t gpuAddress, size_t length)
	{
		const ExternalConstantContext* owner = (const ExternalConstantContext*)context;
		if (owner == NULL || owner->arena == NULL || owner->lease == 0
			|| owner->ticket == 0 || owner->commandAddress == 0 || owner->commandBytes == 0
			|| owner->arena->fVm == NULL || !owner->arena->fVm->RootLeaseAllowsAccess(owner->lease))
			return 0;
		const int index = owner->arena->Find(owner->ticket);
		if (index < 0 || owner->arena->fRuntime[index].state != Staged
			|| owner->arena->fRuntime[index].lease != owner->lease
			|| owner->arena->fRuntime[index].sourceGpuAddress != owner->commandAddress
			|| owner->arena->fRuntime[index].byteCount != owner->commandBytes)
			return 0;
		if ((gpuAddress >= owner->commandAddress
				&& gpuAddress - owner->commandAddress < owner->commandBytes)
			|| (owner->commandAddress >= gpuAddress
				&& owner->commandAddress - gpuAddress < length))
			return 0;
		IntelN100ClientVm::ClientRange range = {};
		if (!owner->arena->fVm->ResolveClientRangeForSnapshot(owner->lease,
				gpuAddress, length, false, range))
			return 0;
		return range.handle;
	}

	static bool ReadIndexSnapshot(void* context, uint64_t gpuAddress,
		size_t byteCount, const uint8_t*& bytes, size_t& copiedBytes)
	{
		IndexSnapshotContext* snapshot = (IndexSnapshotContext*)context;
		bytes = NULL;
		copiedBytes = 0;
		if (snapshot == NULL
			|| snapshot->vm == NULL || snapshot->lease == 0
			|| snapshot->bytes == NULL || byteCount == 0
			|| snapshot->maxRanges > kMaxStagedIndexRanges
			|| snapshot->proof.count > snapshot->maxRanges)
			return false;
		for (unsigned i = 0; i < snapshot->proof.count; ++i) {
			const auto& range = snapshot->proof.ranges[i];
			if (range.sourceGpuAddress == gpuAddress && range.byteCount == byteCount) {
				bytes = snapshot->bytes + range.offset;
				copiedBytes = byteCount;
				return true;
			}
			if (GpuRangesOverlap(range.sourceGpuAddress, range.byteCount, gpuAddress, byteCount))
				return false;
		}
		if (snapshot->proof.count == snapshot->maxRanges || snapshot->used > snapshot->capacity
			|| byteCount > snapshot->capacity - snapshot->used)
			return false;
		uint8_t* output = snapshot->bytes + snapshot->used;
		IntelN100ClientVm::ClientRange range = {};
		if (!snapshot->vm->CopyClientRangeForSnapshot(snapshot->lease,
				gpuAddress, byteCount, output, range))
			return false;
		snapshot->proof.ranges[snapshot->proof.count++] = {gpuAddress, byteCount, snapshot->used};
		snapshot->used += byteCount;
		bytes = output;
		copiedBytes = byteCount;
		return true;
	}

	static bool CheckMappedRange(void* context, uint64_t gpuAddress,
		size_t length, bool deviceWrites)
	{
		const IntelN100ClientVm* vm =
			(const IntelN100ClientVm*)context;
		return vm != NULL
			&& vm->MappedGpuRangeAllowed(gpuAddress, length, deviceWrites);
	}

	static bool CheckBatchTarget(void* context, uint64_t gpuAddress)
	{
		const BatchTarget* target = (const BatchTarget*)context;
		return target != NULL && target->allowed
			&& gpuAddress == target->address;
	}

	bool ValidateChainEntry(const ChainEntry& entry, const SlotConfig& slot,
		const BatchTarget& target,
		IntelN100Gen12BatchValidator::Report* report) const
	{
		if (!fVm->BindingMatches(slot.bindingHandle, slot.cpuAddress,
			slot.gpuAddress, slot.capacity, true)
			|| !fVm->MappedGpuRangeAllowed(slot.gpuAddress, slot.capacity, false)) {
			if (report != NULL)
				*report = {IntelN100Gen12BatchValidator::InvalidMemoryRange,
					0, 0, 0, slot.gpuAddress, 0};
			return false;
		}
		IntelN100Gen12BatchValidator::Result expected = target.allowed
			? IntelN100Gen12BatchValidator::BatchTransfer
			: IntelN100Gen12BatchValidator::Success;
		return IntelN100Gen12BatchValidator::Validate(
			(const uint32_t*)slot.cpuAddress, entry.byteCount, slot.gpuAddress,
			slot.capacity, CheckMappedRange, fVm, report, CheckBatchTarget,
			(void*)&target) == expected;
	}

	void ResetChain(const int* indices, unsigned count)
	{
		for (unsigned i = 0; i < count; ++i) {
			if (indices[i] >= 0 && fRuntime[indices[i]].state != Free)
				Reset(indices[i]);
		}
	}

	static bool ValidSlot(const IntelN100ClientVm& vm,
		const SlotConfig& slot)
	{
		const uint64_t addressLimit = UINT64_C(1) << 48;
		if (slot.bindingHandle == 0 || slot.cpuAddress == NULL
			|| slot.capacity < 4096 || (slot.capacity & 4095) != 0
			|| (slot.gpuAddress & 4095) != 0
			|| slot.gpuAddress >= addressLimit
			|| (uint64_t)slot.capacity > addressLimit - slot.gpuAddress
			|| ((uintptr_t)slot.cpuAddress & 4095) != 0
			|| slot.capacity - 1 > UINTPTR_MAX - (uintptr_t)slot.cpuAddress
			|| !vm.BindingMatches(slot.bindingHandle, slot.cpuAddress,
				slot.gpuAddress, slot.capacity, true)
			|| !vm.MappedGpuRangeAllowed(slot.gpuAddress, slot.capacity, false))
			return false;
		return true;
	}

	static bool ValidIndexScratchSlot(const IntelN100ClientVm& vm,
		const IndexScratchConfig& slot)
	{
		const uint64_t addressLimit = UINT64_C(1) << 48;
		if (slot.bindingHandle == 0 || slot.cpuAddress == NULL
			|| slot.capacity < 4096
			|| slot.capacity > IntelN100Gen12Geometry::kMaxIndexSnapshotBytes
			|| (slot.capacity & 4095) != 0
			|| (slot.gpuAddress & 4095) != 0
			|| slot.gpuAddress >= addressLimit
			|| (uint64_t)slot.capacity > addressLimit - slot.gpuAddress
			|| ((uintptr_t)slot.cpuAddress & 4095) != 0
			|| slot.capacity - 1 > UINTPTR_MAX - (uintptr_t)slot.cpuAddress
			|| !vm.BindingMatches(slot.bindingHandle, slot.cpuAddress,
				slot.gpuAddress, slot.capacity, true)
			|| !vm.KernelBufferRangeMatches(slot.cpuAddress, slot.gpuAddress,
				slot.capacity)
			|| !vm.MappedGpuRangeAllowed(slot.gpuAddress, slot.capacity, false))
			return false;
		return true;
	}

	static bool GpuRangesOverlap(const SlotConfig& a, const SlotConfig& b)
	{
		return GpuRangesOverlap(a.gpuAddress, a.capacity,
			b.gpuAddress, b.capacity);
	}

	static bool CpuRangesOverlap(const SlotConfig& a, const SlotConfig& b)
	{
		return CpuRangesOverlap(a.cpuAddress, a.capacity,
			b.cpuAddress, b.capacity);
	}

	static bool GpuRangesOverlap(uint64_t aAddress, size_t aSize,
		uint64_t bAddress, size_t bSize)
	{
		const uint64_t aEnd = aAddress + (uint64_t)aSize;
		const uint64_t bEnd = bAddress + (uint64_t)bSize;
		return aAddress < bEnd && bAddress < aEnd;
	}

	static bool CpuRangesOverlap(const void* aAddress, size_t aSize,
		const void* bAddress, size_t bSize)
	{
		const uintptr_t aBase = (uintptr_t)aAddress;
		const uintptr_t bBase = (uintptr_t)bAddress;
		if (aBase <= bBase)
			return bBase - aBase < aSize;
		return aBase - bBase < bSize;
	}

	int Find(uint64_t ticket) const
	{
		if (ticket == 0)
			return -1;
		for (unsigned i = 0; i < fSlotCount; ++i) {
			if (fRuntime[i].state != Free && fRuntime[i].token == ticket)
				return (int)i;
		}
		return -1;
	}

	int FindFreeIndexScratch() const
	{
		for (unsigned i = 0; i < fIndexScratchSlotCount; ++i) {
			if (fIndexScratchRuntime[i].ticket == 0)
				return (int)i;
		}
		return -1;
	}

	void Reset(unsigned index)
	{
		const int scratchSlot = fRuntime[index].indexScratchSlot;
		if (scratchSlot >= 0
			&& (unsigned)scratchSlot < fIndexScratchSlotCount
			&& fIndexScratchRuntime[scratchSlot].ticket == fRuntime[index].token)
			fIndexScratchRuntime[scratchSlot] = {};
		fRuntime[index] = {};
		fRuntime[index].indexScratchSlot = -1;
		--fActiveCount;
	}

	IntelN100ClientVm* fVm;
	SlotConfig fSlots[kMaxSlots];
	unsigned fSlotCount;
	unsigned fActiveCount;
	Runtime fRuntime[kMaxSlots];
	IndexScratchConfig fIndexScratchSlots[kMaxIndexScratchSlots];
	IndexScratchRuntime fIndexScratchRuntime[kMaxIndexScratchSlots];
	unsigned fIndexScratchSlotCount;
};

#endif // INTEL_N100_SUBMISSION_ARENA_H
