// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_CLIENT_VM_H
#define INTEL_N100_CLIENT_VM_H

#include "IntelN100PinnedPages.h"
#include "IntelN100Gen12Geometry.h"

#ifdef _KERNEL_MODE
#include <KernelExport.h>
#include "native_page_bridge.h"
#endif

#include <new>
#include <stdlib.h>

class IntelN100SubmissionArena;

// Per-client software VM composition for pinned BO mappings. The root is
// intentionally private: this class has no hardware publication or queue
// operation, so mappings cannot authorize GPU access by themselves. Callers
// must serialize every method; the render-buffer module owns that lock.
class IntelN100ClientVm {
public:
	static const size_t kMaximumOwnerImageSegments = 129;

	struct Backend {
		void* context;
		bool (*retain)(void*);
		void (*release)(void*);
		bool (*allocateTable)(void*, IntelN100PpgttVm::Page&);
		bool (*freeTable)(void*, uint64_t);
		bool (*pin)(void*, void*, uint64_t&);
		bool (*unpin)(void*, void*, uint64_t, bool deviceWrote);
		void* pageValidationContext;
		bool (*validatePage)(void*, uint64_t physical);
	};

	struct OwnerImageSegment {
		uint64_t handle;
		size_t imageOffset;
		size_t logicalBytes;
		size_t mappingBytes;
		bool gpuWrites;
		bool command;
		void* cpuAddress;
		uint64_t gpuAddress;
		bool bound;
	};

	enum OwnerImageBindResult {
		OwnerImageBindSuccess,
		OwnerImageBindInvalid,
		OwnerImageBindFailedRolledBack,
		OwnerImageBindRollbackFailedRetained
	};

	enum State { Empty, Ready, Retained, Ambiguous };
	// Publication attempts stay pinned until ConfirmRootRetired() records
	// context retirement and the required GPU TLB invalidation.
	enum RootState {
		RootLeaseUnknown,
		RootLeaseAcquired,
		RootPublicationAttempted,
		RootPublished,
		RootRetired
	};

	IntelN100ClientVm()
		: fBackend(), fBindings(NULL), fBindingCount(0), fState(Empty),
		  fDirectoryCache(IntelN100DirectoryUncached), fNextRootLease(1),
		  fRootLeases(NULL), fRootLeaseCount(0),
		  fSubmissionArenaAttached(false), fNextSubmissionTicket(1), fNullRangeAddress(0),
		  fNullRangeSize(0), fNullRangeMapped(false),
		  fOwnerImageRollbackFailed(false), fNextKernelHandle(UINT64_MAX)
	{
	}

	~IntelN100ClientVm()
	{
		while (fRootLeases != NULL) {
			RootLease* next = fRootLeases->next;
			delete fRootLeases;
			fRootLeases = next;
		}
	}

	IntelN100ClientVm(const IntelN100ClientVm&) = delete;
	IntelN100ClientVm& operator=(const IntelN100ClientVm&) = delete;

	State CurrentState() const { return fState; }
	unsigned BindingCount() const { return fBindingCount; }
	uint32_t PageTablePageCount() const { return fVm.PageTablePageCount(); }
	bool RootLeaseActive() const { return fRootLeaseCount != 0; }
	unsigned RootLeaseCount() const { return fRootLeaseCount; }
	bool HasRootLease(uint64_t token) const
	{
		return RootStateFor(token) != RootLeaseUnknown;
	}

	// A retired lease remains present until ReleaseRoot() so teardown can
	// account for it, but it must no longer authorize VM reads, validation, or
	// a new submission.
	bool RootLeaseAllowsAccess(uint64_t token) const
	{
		const RootState state = RootStateFor(token);
		return state == RootLeaseAcquired
			|| state == RootPublicationAttempted || state == RootPublished;
	}

	RootState RootStateFor(uint64_t token) const
	{
		if (token == 0)
			return RootLeaseUnknown;
		for (const RootLease* lease = fRootLeases; lease != NULL;
			lease = lease->next) {
			if (lease->token == token)
				return lease->state;
		}
		return RootLeaseUnknown;
	}

	// Under the submission lock each root may carry one transfer completion.
	// A cancelled transaction discards this lease, even on no-store rollback.
	bool ClaimTransferCompletion(uint64_t token)
	{
		RootLease* lease = FindRootLease(token);
		if (fState != Ready || lease == NULL || lease->state != RootLeaseAcquired
			|| lease->transferClaimed)
			return false;
		lease->transferClaimed = true;
		return true;
	}

	// Call immediately before the first hardware store that can make this root
	// reachable. A failed or ambiguous store leaves the lease unreleasable until
	// the queue proves retirement or proves publication was never attempted.
	bool BeginRootPublication(uint64_t token)
	{
		RootLease* lease = FindRootLease(token);
		if (fState != Ready || lease == NULL || lease->state != RootLeaseAcquired)
			return false;
		lease->state = RootPublicationAttempted;
		return true;
	}

	bool ConfirmRootPublished(uint64_t token)
	{
		RootLease* lease = FindRootLease(token);
		if (lease == NULL || lease->state != RootPublicationAttempted)
			return false;
		lease->state = RootPublished;
		return true;
	}

	// The caller may cancel only when its publication ledger proves that no
	// hardware store was attempted. Otherwise it must retain the lease or retire.
	bool CancelRootPublication(uint64_t token)
	{
		RootLease* lease = FindRootLease(token);
		if (lease == NULL || lease->state != RootPublicationAttempted)
			return false;
		lease->state = RootLeaseAcquired;
		return true;
	}

	// Retirement includes proving the context cannot issue more work with this
	// root and completing the required GPU TLB invalidation.
	bool ConfirmRootRetired(uint64_t token)
	{
		RootLease* lease = FindRootLease(token);
		if (lease == NULL || (lease->state != RootPublicationAttempted
				&& lease->state != RootPublished))
			return false;
		lease->state = RootRetired;
		return true;
	}
	// Each in-flight queue submission gets its own lease. Bind, unbind, and VM
	// release stay blocked until every submission proves retirement and required
	// GPU TLB invalidation. This does not itself publish the root.
	bool AcquireRoot(uint64_t& dma, uint64_t& lease)
	{
		dma = 0;
		lease = 0;
		if (fState != Ready || fRootLeaseCount == UINT32_MAX
			|| fNextRootLease == UINT64_MAX)
			return false;
		bool hasMappedBinding = false;
		for (const Binding* binding = fBindings; binding != NULL;
			binding = binding->next) {
			if (binding->mapped) {
				hasMappedBinding = true;
				break;
			}
		}
		if (!hasMappedBinding || !fVm.Root(dma))
			return false;
		RootLease* record = new(std::nothrow) RootLease;
		if (record == NULL) {
			dma = 0;
			return false;
		}
		record->token = fNextRootLease++;
		record->state = RootLeaseAcquired;
		record->transferClaimed = false;
		record->next = fRootLeases;
		fRootLeases = record;
		++fRootLeaseCount;
		lease = record->token;
		return true;
	}

	// An acquired but never-published root may be released with the caller's
	// no-work proof. After publication begins, the separate RootRetired state is
	// mandatory; retirementComplete alone cannot release an ambiguous root.
	bool ReleaseRoot(uint64_t lease, bool retirementComplete)
	{
		if (lease == 0 || !retirementComplete)
			return false;
		RootLease** link = FindRootLeaseLink(lease);
		if (link == NULL || ((*link)->state != RootLeaseAcquired
				&& (*link)->state != RootRetired))
			return false;
		RootLease* record = *link;
		*link = record->next;
		delete record;
		--fRootLeaseCount;
		return true;
	}

	// Check data and page-table pages against a caller's active DMA domain.
	// This is required if the DMA-domain reservation data became available
	// after the software VM was populated.
	bool MappedPagesAllowed(void* context,
		bool (*allowed)(void*, uint64_t)) const
	{
		if (fState != Ready || allowed == NULL)
			return false;
		bool hasMappedBinding = false;
		for (const Binding* binding = fBindings; binding != NULL;
			binding = binding->next) {
			if (!binding->mapped)
				continue;
			const IntelN100PpgttVm::Page* pages = binding->pages->Pages();
			if (pages == NULL)
				return false;
			hasMappedBinding = true;
			for (size_t i = 0; i < binding->pageCount; ++i) {
				if (!intel_n100_ppgtt_page(pages[i].dma)
					|| !allowed(context, pages[i].dma))
					return false;
			}
		}
		return hasMappedBinding && fVm.TablePagesAllowed(context, allowed);
	}

	bool HasBinding(uint64_t handle) const
	{
		for (const Binding* binding = fBindings; binding != NULL;
			binding = binding->next) {
			if (binding->handle == handle)
				return true;
		}
		return false;
	}

	bool BindingMatches(uint64_t handle, const void* cpuAddress,
		uint64_t gpuAddress, size_t length, bool kernelOwned) const
	{
		if (handle == 0 || cpuAddress == NULL || length == 0)
			return false;
		for (const Binding* binding = fBindings; binding != NULL;
			binding = binding->next) {
			if (binding->handle != handle)
				continue;
			if (!binding->mapped || binding->kernelOwned != kernelOwned
				|| gpuAddress < binding->gpuAddress
				|| gpuAddress >= binding->gpuEnd
				|| length > binding->gpuEnd - gpuAddress
				|| binding->pages == NULL)
				return false;
			const IntelN100PpgttVm::Page* pages = binding->pages->Pages();
			if (pages == NULL || pages[0].cpu == NULL)
				return false;
			const uint64_t offset = gpuAddress - binding->gpuAddress;
			const uintptr_t base = (uintptr_t)pages[0].cpu;
			return offset <= UINTPTR_MAX - base
				&& base + (uintptr_t)offset == (uintptr_t)cpuAddress;
		}
		return false;
	}

	// Match a CPU snapshot buffer to the same kernel-owned range that the GPU
	// will read. This prevents validating bytes in one allocation and then
	// emitting a different GPU address for the index fetch.
	bool KernelBufferRangeMatches(const void* cpuAddress, uint64_t gpuAddress,
		size_t length) const
	{
		const uint64_t addressLimit = UINT64_C(1) << 48;
		if (fState != Ready || cpuAddress == NULL || length == 0
			|| gpuAddress >= addressLimit
			|| (uint64_t)length > addressLimit - gpuAddress
			|| (uint64_t)(length - 1) > UINTPTR_MAX - (uintptr_t)cpuAddress)
			return false;
		for (const Binding* binding = fBindings; binding != NULL;
			binding = binding->next) {
			if (!binding->kernelOwned || !binding->mapped
				|| binding->pages == NULL || gpuAddress < binding->gpuAddress
				|| gpuAddress >= binding->gpuEnd
				|| (uint64_t)length > binding->gpuEnd - gpuAddress)
				continue;
			const IntelN100PpgttVm::Page* pages = binding->pages->Pages();
			if (pages == NULL || pages[0].cpu == NULL)
				return false;
			const uint64_t offset = gpuAddress - binding->gpuAddress;
			const uintptr_t base = (uintptr_t)pages[0].cpu;
			if (offset > UINTPTR_MAX - base
				|| base + (uintptr_t)offset != (uintptr_t)cpuAddress)
				return false;
			return MappedGpuRangeAllowed(gpuAddress, length, false);
		}
		return false;
	}

	// Bind a preplanned owner image before acquiring a root lease and only when
	// no prior published root can still use these mappings. cpuBase must name a
	// kernel-owned allocation retained by the caller. The CPU image is
	// contiguous; each planned page segment gets a distinct binding and exact
	// PTE write permission while all segments share one contiguous GPU VA span.
	// On rollback failure, `bound` identifies every handle that must remain
	// retained, even if its PTEs were removed but its backing pin could not drop.
	// Segment outputs are defined only for success and rollback-failed results.
	OwnerImageBindResult BindKernelOwnedImage(void* cpuBase, size_t imageBytes,
		size_t imageMappingBytes, OwnerImageSegment* segments,
		size_t segmentCount, unsigned pat, uint64_t& gpuBase)
	{
		return BindKernelOwnedImageInternal(0, cpuBase, imageBytes,
			imageMappingBytes, segments, segmentCount, pat, gpuBase, 4096, 0);
	}

	// Only an acquired, unpublished root lease may add owner mappings. This
	// keeps the submitter's one lease live while it snapshots, builds and later
	// publishes the image; rollback is permitted only under the same lease.
	// A stronger GPU alignment may apply to an existing segment offset while
	// keeping every segment contiguous within the owner image.
	OwnerImageBindResult BindKernelOwnedImageForLease(uint64_t rootLease,
		void* cpuBase, size_t imageBytes, size_t imageMappingBytes,
		OwnerImageSegment* segments, size_t segmentCount, unsigned pat,
		uint64_t& gpuBase, size_t gpuAlignment = 4096, size_t alignedOffset = 0)
	{
		return BindKernelOwnedImageInternal(rootLease, cpuBase, imageBytes,
			imageMappingBytes, segments, segmentCount, pat, gpuBase,
			gpuAlignment, alignedOffset);
	}

	// A relocated snapshot cannot move to an alternate VA if its planned
	// address becomes occupied. Recheck under the original exclusive lease.
	OwnerImageBindResult BindPlannedOwnerImageForLease(uint64_t lease,
		void* cpuBase, size_t imageBytes, size_t mappingBytes,
		OwnerImageSegment* segments, size_t count, unsigned pat, uint64_t plannedBase)
	{
		if (!OwnerRangeAvailableForLease(lease, plannedBase, mappingBytes))
			return OwnerImageBindInvalid;
		uint64_t actualBase = 0;
		return BindKernelOwnedImageInternal(lease, cpuBase, imageBytes, mappingBytes,
			segments, count, pat, actualBase, 4096, 0, plannedBase);
	}

	// Check a proposed owner span against the serialized VM, including null
	// mappings. This is a planning query only. Binding must check again.
	bool OwnerRangeAvailableForLease(uint64_t lease, uint64_t base, uint64_t bytes) const
	{
		return fState == Ready && lease && CanMutateForLease(lease) && base
			&& intel_n100_ppgtt_range(base, bytes)
			&& FirstCollision(base, base + bytes) == (UINT64_C(1) << 48);
	}

	// Plan a low canonical span with an aligned interior segment. This
	// does not reserve pages. The final exact bind must recheck the range.
	bool FindOwnerRangeForLease(uint64_t lease, size_t bytes, size_t alignment,
		size_t offset, uint64_t& base) const
	{
		base = 0;
		const uint64_t limit = UINT64_C(1) << 47;
		if (fState != Ready || !lease || !CanMutateForLease(lease)
			|| !bytes || bytes >= limit || bytes % 4096 || offset >= bytes
			|| offset % 4096 || alignment < 4096 || alignment >= limit
			|| (alignment & (alignment - 1)))
			return false;
		return FindOwnerSpan(limit, bytes, alignment, offset, 0, base);
	}

private:
	// All sizes and alignment parameters are checked by the caller.
	bool FindOwnerSpan(uint64_t limit, size_t bytes, uint64_t alignment,
		size_t offset, uint64_t planned, uint64_t& base) const
	{
		uint64_t candidate = planned ? planned : limit - bytes;
		for (unsigned attempt = 0; attempt < fBindingCount + 2; ++attempt) {
			const uint64_t adjustment = (candidate + offset) & (alignment - 1);
			if ((planned && adjustment) || candidate < adjustment)
				return false;
			candidate -= adjustment;
			if (candidate < 4096 || candidate > limit - bytes
				|| !intel_n100_ppgtt_range(candidate, bytes))
				return false;
			const uint64_t collision = FirstCollision(candidate, candidate + bytes);
			if (collision == (UINT64_C(1) << 48)) {
				base = candidate;
				return true;
			}
			if (planned || collision < bytes)
				return false;
			candidate = (collision - bytes) & ~UINT64_C(4095);
		}
		return false;
	}

	// Callers establish a valid, nonempty half-open PPGTT interval.
	uint64_t FirstCollision(uint64_t candidate, uint64_t candidateEnd) const
	{
		uint64_t collisionBase = UINT64_C(1) << 48;
		if (fNullRangeMapped
			&& candidate < fNullRangeAddress + fNullRangeSize
			&& fNullRangeAddress < candidateEnd)
			collisionBase = fNullRangeAddress;
		for (const Binding* binding = fBindings; binding != NULL;
			binding = binding->next) {
			if (candidate < binding->gpuEnd
				&& binding->gpuAddress < candidateEnd
				&& binding->gpuAddress < collisionBase)
				collisionBase = binding->gpuAddress;
		}
		return collisionBase;
	}

	OwnerImageBindResult BindKernelOwnedImageInternal(uint64_t rootLease,
		void* cpuBase, size_t imageBytes,
		size_t imageMappingBytes, OwnerImageSegment* segments,
		size_t segmentCount, unsigned pat, uint64_t& gpuBase,
		size_t gpuAlignment, size_t alignedOffset, uint64_t plannedBase = 0)
	{
		const uint64_t addressLimit = UINT64_C(1) << 48;
		const size_t pageBytes = 4096;
		if (cpuBase == NULL || segments == NULL || segmentCount == 0
			|| segmentCount > kMaximumOwnerImageSegments
			|| imageMappingBytes == 0
			|| imageMappingBytes - 1 > UINTPTR_MAX - (uintptr_t)cpuBase)
			return OwnerImageBindInvalid;
		const uintptr_t segmentStart = (uintptr_t)segments;
		const size_t segmentBytes = segmentCount * sizeof(*segments);
		if (segmentBytes - 1 > UINTPTR_MAX - segmentStart)
			return OwnerImageBindInvalid;
		const uintptr_t spanStart = (uintptr_t)cpuBase;
		const uintptr_t spanLast = spanStart + imageMappingBytes - 1;
		const uintptr_t segmentLast = segmentStart + segmentBytes - 1;
		const uintptr_t outputStart = (uintptr_t)&gpuBase;
		if (outputStart > UINTPTR_MAX - (sizeof(gpuBase) - 1))
			return OwnerImageBindInvalid;
		const uintptr_t outputLast = outputStart + sizeof(gpuBase) - 1;
		if ((spanStart <= segmentLast && segmentStart <= spanLast)
			|| (spanStart <= outputLast && outputStart <= spanLast)
			|| (segmentStart <= outputLast && outputStart <= segmentLast))
			return OwnerImageBindInvalid;
		gpuBase = 0;
		if (fState != Ready || !CanMutateForLease(rootLease) || cpuBase == NULL
			|| segments == NULL || segmentCount == 0
			|| segmentCount > kMaximumOwnerImageSegments || imageBytes == 0
			|| imageMappingBytes == 0 || imageBytes > imageMappingBytes
			|| imageMappingBytes % pageBytes != 0
			|| ((uintptr_t)cpuBase & (pageBytes - 1)) != 0
			|| imageMappingBytes - 1 > UINTPTR_MAX - (uintptr_t)cpuBase
			|| imageMappingBytes >= addressLimit || pat > 7
			|| gpuAlignment < pageBytes || gpuAlignment >= addressLimit
			|| (gpuAlignment & (gpuAlignment - 1)) != 0
			|| alignedOffset >= imageMappingBytes || alignedOffset % pageBytes != 0
			|| fBindingCount > kMaxBindings - segmentCount)
			return OwnerImageBindInvalid;

		size_t cursor = 0;
		bool hasAlignedSegment = false;
		for (size_t i = 0; i < segmentCount; ++i) {
			const OwnerImageSegment& segment = segments[i];
			if (segment.imageOffset != cursor || segment.logicalBytes == 0
				|| segment.mappingBytes == 0
				|| segment.mappingBytes % pageBytes != 0
				|| segment.logicalBytes > segment.mappingBytes
				|| segment.mappingBytes > imageMappingBytes - cursor
				|| segment.command != (i == 0)
				|| (i == 0 && segment.gpuWrites))
				return OwnerImageBindInvalid;
			if (segment.imageOffset > imageBytes
				|| segment.logicalBytes > imageBytes - segment.imageOffset)
				return OwnerImageBindInvalid;
			if (segment.imageOffset == alignedOffset)
				hasAlignedSegment = true;
			cursor += segment.mappingBytes;
		}
		if (!hasAlignedSegment || cursor != imageMappingBytes
			|| segments[segmentCount - 1].logicalBytes
				!= imageBytes - segments[segmentCount - 1].imageOffset)
			return OwnerImageBindInvalid;

		// Choose a free VA span once, then bind each planned page segment at its
		// exact offset. The caller serializes VM changes for the whole operation.
		uint64_t candidate = 0;
		if (!FindOwnerSpan(addressLimit, imageMappingBytes, gpuAlignment, alignedOffset,
				plannedBase, candidate))
			return OwnerImageBindInvalid;

		for (size_t i = 0; i < segmentCount; ++i) {
			segments[i].handle = 0;
			segments[i].cpuAddress = NULL;
			segments[i].gpuAddress = 0;
			segments[i].bound = false;
		}
		gpuBase = candidate;
		size_t attempted = 0;
		bool allBound = true;
		for (; attempted < segmentCount; ++attempted) {
			OwnerImageSegment& segment = segments[attempted];
			const uintptr_t cpu = (uintptr_t)cpuBase + segment.imageOffset;
			const uint64_t gpu = candidate + segment.imageOffset;
			const uint64_t handle = AllocateKernelHandle();
			if (handle == 0) {
				allBound = false;
				break;
			}
			segment.handle = handle;
			segment.cpuAddress = (void*)cpu;
			segment.gpuAddress = gpu;
			if (!BindKernelOwnedForLease(rootLease, handle,
					segment.cpuAddress, gpu,
					segment.mappingBytes, pat, segment.gpuWrites)) {
				++attempted;
				allBound = false;
				break;
			}
			segment.bound = true;
		}
		if (allBound) {
			for (size_t i = 0; i < segmentCount; ++i) {
				const OwnerImageSegment& segment = segments[i];
				if (!KernelOwnedSegmentMatches(segment.handle,
						segment.cpuAddress, segment.gpuAddress,
						segment.mappingBytes, segment.gpuWrites)) {
					allBound = false;
					attempted = segmentCount;
					break;
				}
			}
			if (allBound)
				return OwnerImageBindSuccess;
		}

		bool rollbackSafe = true;
		for (size_t i = attempted; i > 0; --i) {
			const uint64_t handle = segments[i - 1].handle;
			if (handle != 0 && HasBinding(handle)) {
				if (!UnbindInternal(rootLease, handle, false)
					&& HasBinding(handle))
					rollbackSafe = false;
			}
		}
		for (size_t i = 0; i < segmentCount; ++i) {
			OwnerImageSegment& segment = segments[i];
			segment.bound = segment.handle != 0 && HasBinding(segment.handle);
			if (segment.bound)
				rollbackSafe = false;
		}
		if (!rollbackSafe || fState != Ready) {
			fOwnerImageRollbackFailed = true;
			fState = Retained;
			return OwnerImageBindRollbackFailedRetained;
		}
		gpuBase = 0;
		for (size_t i = 0; i < segmentCount; ++i) {
			segments[i].handle = 0;
			segments[i].cpuAddress = NULL;
			segments[i].gpuAddress = 0;
			segments[i].bound = false;
		}
		return OwnerImageBindFailedRolledBack;
	}

	struct Binding;
	const Binding* OwnerBindingForRelease(const OwnerImageSegment& segment) const
	{
		for (const Binding* b = fBindings; b != NULL; b = b->next) {
			if (b->handle == segment.handle && b->kernelOwned
				&& b->gpuAddress == segment.gpuAddress
				&& b->gpuEnd - b->gpuAddress == segment.mappingBytes
				&& b->writable == segment.gpuWrites)
				return b;
		}
		return NULL;
	}

public:
	// An unpublished image may have lost all its PTEs but still retain
	// pins after rollback. Only allow cleanup of those saved descriptors.
	// Never turn a retained VM back into a submission-capable VM.
	bool CanRetryOwnerUnpins(uint64_t lease, const OwnerImageSegment* segments,
		size_t count) const
	{
		if (!lease || !CanMutateForLease(lease) || !fOwnerImageRollbackFailed
			|| fState != Retained || fVm.CurrentState() != IntelN100PpgttVm::Ready
			|| !segments || !count || count > kMaximumOwnerImageSegments)
			return false;
		bool retained = false;
		for (size_t i = 0; i < count; ++i) {
			const auto& part = segments[i];
			if (!part.bound) {
				if (part.handle && HasBinding(part.handle))
					return false;
				continue;
			}
			const Binding* b = OwnerBindingForRelease(part);
			if (!b || b->mapped || !b->pages
				|| b->pages->CurrentState() != IntelN100PinnedPages::Retained)
				return false;
			retained = true;
		}
		return retained;
	}

	bool UnbindKernelOwnedImageForLease(uint64_t rootLease,
		OwnerImageSegment* segments, size_t segmentCount,
		bool deviceWrote)
	{
		if (!CanMutateForLease(rootLease) || segments == NULL
			|| segmentCount == 0 || segmentCount > kMaximumOwnerImageSegments)
			return false;
		for (size_t i = segmentCount; i > 0; --i) {
			OwnerImageSegment& segment = segments[i - 1];
			if (!segment.bound) {
				if (segment.handle && HasBinding(segment.handle))
					return false;
				continue;
			}
			// Failed unpins retain the binding after its PTEs are gone.
			// Check the saved interval and permissions even on that retry.
			const Binding* binding = OwnerBindingForRelease(segment);
			if (binding == NULL
				|| !UnbindInternal(rootLease, segment.handle,
					deviceWrote && binding->writable))
				return false;
			// A later segment may fail to unpin. Record each release
			// immediately so neither lease retry nor deferred teardown
			// attempts to release the same binding twice.
			segment.bound = false;
			segment.handle = 0;
			segment.cpuAddress = NULL;
			segment.gpuAddress = 0;
		}
		return true;
	}

	bool UnbindKernelOwnedForLease(uint64_t rootLease, uint64_t handle,
		bool deviceWrote)
	{
		return CanMutateForLease(rootLease) && IsKernelOwned(handle)
			&& UnbindInternal(rootLease, handle, deviceWrote);
	}

	// Revalidate exact CPU/GPU correspondence, owner-only binding identity, and
	// every PTE's requested permission after the plan was bound.
	bool KernelOwnedSegmentMatches(uint64_t handle, const void* cpuAddress,
		uint64_t gpuAddress, size_t mappingBytes, bool gpuWrites) const
	{
		const size_t pageBytes = 4096;
		if (fState != Ready || mappingBytes == 0
			|| mappingBytes % pageBytes != 0
			|| (gpuAddress & (pageBytes - 1)) != 0
			|| handle == 0 || cpuAddress == NULL)
			return false;
		const Binding* matched = NULL;
		for (const Binding* binding = fBindings; binding != NULL;
			binding = binding->next) {
			if (binding->handle == handle) {
				matched = binding;
				break;
			}
		}
		if (matched == NULL || !matched->kernelOwned || !matched->mapped
			|| matched->gpuAddress != gpuAddress
			|| matched->gpuEnd - matched->gpuAddress != mappingBytes
			|| matched->pageCount != mappingBytes / pageBytes
			|| matched->pages == NULL || matched->pages->Pages() == NULL
			|| matched->pages->Pages()[0].cpu != cpuAddress)
			return false;
		const uint64_t end = gpuAddress + mappingBytes;
		for (uint64_t page = gpuAddress; page < end; page += pageBytes) {
			uint64_t physical = 0;
			bool writable = false;
			if (!fVm.Translate(page, physical, writable) || writable != gpuWrites)
				return false;
		}
		return true;
	}

	// Revalidate a complete planned image. This is usable again under the
	// reacquired root lease after the builder has copied and rescanned its spans.
	bool KernelOwnedImageMatches(const void* cpuBase, uint64_t gpuBase,
		size_t imageBytes, size_t imageMappingBytes,
		const OwnerImageSegment* segments, size_t segmentCount) const
	{
		const size_t pageBytes = 4096;
		if (fState != Ready || cpuBase == NULL || segments == NULL
			|| segmentCount == 0
			|| segmentCount > kMaximumOwnerImageSegments || imageBytes == 0
			|| imageMappingBytes == 0 || imageBytes > imageMappingBytes
			|| imageMappingBytes % pageBytes != 0
			|| ((uintptr_t)cpuBase & (pageBytes - 1)) != 0
			|| imageMappingBytes - 1 > UINTPTR_MAX - (uintptr_t)cpuBase
			|| gpuBase == 0 || !intel_n100_ppgtt_range(gpuBase,
				imageMappingBytes))
			return false;

		size_t cursor = 0;
		for (size_t i = 0; i < segmentCount; ++i) {
			const OwnerImageSegment& segment = segments[i];
			if (!segment.bound || segment.imageOffset != cursor
				|| segment.logicalBytes == 0 || segment.mappingBytes == 0
				|| segment.mappingBytes % pageBytes != 0
				|| segment.logicalBytes > segment.mappingBytes
				|| segment.mappingBytes > imageMappingBytes - cursor
				|| segment.imageOffset > imageBytes
				|| segment.logicalBytes > imageBytes - segment.imageOffset
				|| segment.command != (i == 0)
				|| (i == 0 && segment.gpuWrites))
				return false;
			const uintptr_t cpuOffset = (uintptr_t)segment.imageOffset;
			if (cpuOffset > UINTPTR_MAX - (uintptr_t)cpuBase
				|| segment.cpuAddress
					!= (void*)((uintptr_t)cpuBase + cpuOffset)
				|| segment.gpuAddress != gpuBase + segment.imageOffset
				|| !KernelOwnedSegmentMatches(segment.handle,
					segment.cpuAddress, segment.gpuAddress,
					segment.mappingBytes, segment.gpuWrites))
				return false;
			cursor += segment.mappingBytes;
		}
		return cursor == imageMappingBytes
			&& segments[segmentCount - 1].logicalBytes
				== imageBytes - segments[segmentCount - 1].imageOffset;
	}

	// The backend context remains retained through every mapping and table page.
	bool Initialize(const Backend& backend, IntelN100DirectoryCache cache)
	{
		if (fState != Empty || fBindings != NULL || fBindingCount != 0
			|| fSubmissionArenaAttached
			|| backend.retain == NULL || backend.release == NULL
			|| backend.allocateTable == NULL || backend.freeTable == NULL
			|| backend.pin == NULL || backend.unpin == NULL
			|| backend.validatePage == NULL)
			return false;

		IntelN100PpgttVm::Backend tableBackend = {
			backend.context, backend.retain, backend.release,
			backend.allocateTable, backend.freeTable
		};
		if (!fVm.Initialize(tableBackend, cache)) {
			UpdateState();
			if (fState == Empty)
				fBackend = {};
			return false;
		}
		fBackend = backend;
		fOwnerImageRollbackFailed = false;
		fDirectoryCache = cache;
		fState = Ready;
		return true;
	}

	// Bind uses the caller's GPU-VA allocation, rejects overlapping ranges, and
	// pins all backing pages before adding any PTE. Failure never publishes a
	// partial range. A failed pin rollback is retained under the supplied handle
	// so Unbind can retry the outstanding unpins.
	bool Bind(uint64_t handle, void* cpuAddress, uint64_t gpuAddress,
		size_t length, unsigned pat, bool writable)
	{
		return BindInternal(handle, cpuAddress, gpuAddress, length, pat,
			writable, false, 0);
	}

	// Only kernel queue code may use this entry point. Its backing must belong to
	// the kernel; it is never mapped into the owning team as a render BO.
	bool BindKernelOwned(uint64_t handle, void* cpuAddress, uint64_t gpuAddress,
		size_t length, unsigned pat, bool writable)
	{
		return BindInternal(handle, cpuAddress, gpuAddress, length, pat,
			writable, true, 0);
	}

	bool BindKernelOwnedForLease(uint64_t rootLease, uint64_t handle,
		void* cpuAddress, uint64_t gpuAddress, size_t length, unsigned pat,
		bool writable)
	{
		return BindInternal(handle, cpuAddress, gpuAddress, length, pat,
			writable, true, rootLease);
	}

	// Allocate a non-overlapping GPU-VA range for a private owner resource and
	// bind it atomically in this software VM. The caller serializes the VM; its
	// chosen address is never supplied by or returned to the client ABI.
	bool BindKernelOwnedAtFreeRange(uint64_t handle, void* cpuAddress,
		size_t length, unsigned pat, bool writable, uint64_t& gpuAddress)
	{
		gpuAddress = 0;
		const uint64_t addressLimit = UINT64_C(1) << 48;
		const uint64_t pageBytes = 4096;
		if (fState != Ready || fRootLeaseCount != 0 || handle == 0
			|| cpuAddress == NULL || length == 0 || length % pageBytes != 0
			|| ((uintptr_t)cpuAddress & (pageBytes - 1)) != 0
			|| length >= addressLimit || pat > 7)
			return false;

		uint64_t candidate = (addressLimit - (uint64_t)length)
			& ~(pageBytes - 1);
		const unsigned maxAttempts = fBindingCount + 2;
		for (unsigned attempt = 0; attempt < maxAttempts; ++attempt) {
			if (candidate < pageBytes
				|| !intel_n100_ppgtt_range(candidate, length))
				return false;
			const uint64_t candidateEnd = candidate + (uint64_t)length;
			const uint64_t collisionBase = FirstCollision(candidate, candidateEnd);
			if (collisionBase == addressLimit) {
				if (!BindKernelOwned(handle, cpuAddress, candidate, length,
						pat, writable))
					return false;
				gpuAddress = candidate;
				return true;
			}
			if (collisionBase < (uint64_t)length)
				return false;
			candidate = (collisionBase - (uint64_t)length)
				& ~(pageBytes - 1);
		}
		return false;
	}

	// ANV's driver-owned null-initialized heap is a single 8 GiB range. This
	// path maps only Gen12 null PDE leaves; it does not enable ordinary sparse BO
	// binding or expose a client-controlled physical mapping.
	bool BindNullRange(uint64_t gpuAddress, uint64_t length)
	{
		if (fState != Ready || fRootLeaseCount != 0 || fNullRangeMapped
			|| length != kNullRangeBytes
			|| !intel_n100_ppgtt_null_range(gpuAddress, length))
			return false;

		const uint64_t end = gpuAddress + length;
		for (const Binding* binding = fBindings; binding != NULL;
			binding = binding->next) {
			if (gpuAddress < binding->gpuEnd && binding->gpuAddress < end)
				return false;
		}

		if (!fVm.MapNullRange(gpuAddress, length)) {
			UpdateState();
			return false;
		}
		fNullRangeAddress = gpuAddress;
		fNullRangeSize = length;
		fNullRangeMapped = true;
		return true;
	}

private:
	bool CanMutateForLease(uint64_t rootLease) const
	{
		if (rootLease == 0)
			return fRootLeaseCount == 0;
		return fRootLeaseCount == 1
			&& RootStateFor(rootLease) == RootLeaseAcquired;
	}

	bool IsKernelOwned(uint64_t handle) const
	{
		for (const Binding* binding = fBindings; binding != NULL;
			binding = binding->next) {
			if (binding->handle == handle)
				return binding->kernelOwned;
		}
		return false;
	}

	bool BindInternal(uint64_t handle, void* cpuAddress, uint64_t gpuAddress,
		size_t length, unsigned pat, bool writable, bool kernelOwned,
		uint64_t rootLease)
	{
		if (fState != Ready || !CanMutateForLease(rootLease) || handle == 0
			|| cpuAddress == NULL
			|| fBindingCount >= kMaxBindings
			|| !intel_n100_ppgtt_range(gpuAddress, length))
			return false;
		const uint64_t end = gpuAddress + length;
		if (fNullRangeMapped && gpuAddress < fNullRangeAddress + fNullRangeSize
			&& fNullRangeAddress < end)
			return false;
		for (Binding* binding = fBindings; binding != NULL;
			binding = binding->next) {
			if (binding->handle == handle
				|| (gpuAddress < binding->gpuEnd && binding->gpuAddress < end))
				return false;
		}

		Binding* binding = (Binding*)calloc(1, sizeof(*binding));
		if (binding == NULL)
			return false;
		IntelN100PinnedPages* pages = new(std::nothrow) IntelN100PinnedPages;
		if (pages == NULL) {
			free(binding);
			return false;
		}
		IntelN100PinnedPages::Backend pinBackend = {
			fBackend.context, fBackend.pin, fBackend.unpin,
			fBackend.pageValidationContext, fBackend.validatePage
		};
		binding->handle = handle;
		binding->gpuAddress = gpuAddress;
		binding->gpuEnd = end;
		binding->pageCount = length / 4096;
		binding->pages = pages;
		binding->kernelOwned = kernelOwned;
		binding->writable = writable;
		if (!pages->PinRange(cpuAddress, length, pinBackend)) {
			if (pages->CurrentState() == IntelN100PinnedPages::Empty) {
				delete pages;
				free(binding);
			} else
				AddBinding(binding);
			return false;
		}

		if (!fVm.MapPages(gpuAddress, pages->Pages(), pages->Count(), pat,
				writable)) {
			if (pages->Release(false)) {
				delete pages;
				free(binding);
			} else
				AddBinding(binding);
			UpdateState();
			return false;
		}

		binding->mapped = true;
		AddBinding(binding);
		return true;
	}

public:
	// Caller must retire all GPU work and invalidate any hardware TLB that could
	// cache this mapping before unbinding. This class does not publish its root.
	// deviceWrote marks backing pages dirty before their pins are dropped.
	bool Unbind(uint64_t handle, bool deviceWrote)
	{
		return UnbindInternal(0, handle, deviceWrote);
	}

private:
	bool UnbindInternal(uint64_t rootLease, uint64_t handle, bool deviceWrote)
	{
		if (handle == 0 || !CanMutateForLease(rootLease))
			return false;
		Binding** link = &fBindings;
		while (*link != NULL && (*link)->handle != handle)
			link = &(*link)->next;
		if (*link == NULL)
			return false;
		Binding* binding = *link;

		if (binding->mapped && fVm.CurrentState() == IntelN100PpgttVm::Ready) {
			if (!fVm.UnmapPages(binding->gpuAddress, binding->pageCount)) {
				UpdateState();
				return false;
			}
		}
		// A non-Ready tree can only be discarded because this class never
		// publishes it. Keep all pages pinned while it is usable or retained.
		binding->mapped = false;
		if (!binding->pages->Release(deviceWrote))
			return false;

		*link = binding->next;
		delete binding->pages;
		free(binding);
		--fBindingCount;
		UpdateState();
		return true;
	}

public:

	// Null leaves remain installed while any root lease can still be observed
	// by hardware. The queue must retire roots and invalidate the TLB first.
	bool UnbindNullRange(uint64_t gpuAddress, uint64_t length)
	{
		if (fState != Ready || fRootLeaseCount != 0 || !fNullRangeMapped
			|| gpuAddress != fNullRangeAddress || length != fNullRangeSize)
			return false;
		if (!fVm.UnmapNullRange(gpuAddress, length)) {
			UpdateState();
			return false;
		}
		fNullRangeAddress = 0;
		fNullRangeSize = 0;
		fNullRangeMapped = false;
		return true;
	}

	bool Translate(uint64_t gpuAddress, uint64_t& physicalAddress,
		bool& writable) const
	{
		return fVm.Translate(gpuAddress, physicalAddress, writable);
	}

	// Confirm that every page touched by a GPU memory reference is mapped and,
	// for writes, has a writable PTE. The queue validator uses this before it
	// accepts packet addresses from a staged command buffer.
	bool MappedGpuRangeAllowed(uint64_t gpuAddress, size_t length,
		bool deviceWrites) const
	{
		const uint64_t addressLimit = UINT64_C(1) << 48;
		if (fState != Ready || length == 0 || gpuAddress >= addressLimit
			|| (uint64_t)length > addressLimit - gpuAddress)
			return false;

		const uint64_t lastAddress = gpuAddress + (uint64_t)length - 1;
		uint64_t pageAddress = gpuAddress & ~UINT64_C(4095);
		const uint64_t lastPage = lastAddress & ~UINT64_C(4095);
		for (;;) {
			uint64_t physicalAddress = 0;
			bool writable = false;
			if (!fVm.Translate(pageAddress, physicalAddress, writable)
				|| (deviceWrites && !writable))
				return false;
			if (pageAddress == lastPage)
				return true;
			pageAddress += 4096;
		}
	}

	// BindInternal maps every page of a binding with one writable flag, and
	// bindings never overlap, so for any interval inside a mapped binding of a
	// Ready VM the per-page walk in MappedGpuRangeAllowed gives this result.
	// Analyzer checks run under the global buffer lock and may cover hundreds
	// of MiB per draw; the walk costs one table-list search per level and page.
	bool MappedBindingAllows(const Binding& binding, bool deviceWrites) const
	{
		return fState == Ready && fVm.CurrentState() == IntelN100PpgttVm::Ready
			&& binding.mapped && (!deviceWrites || binding.writable);
	}

	// Validate a client-visible resource range against one mapped, user-owned
	// binding. Generic page-table checks also see kernel-owned queue mappings;
	// user draw descriptors must never be allowed to name those ranges.
	bool ClientBufferRangeAllowed(uint64_t gpuAddress, size_t length,
		bool deviceWrites) const
	{
		const uint64_t addressLimit = UINT64_C(1) << 48;
		if (fState != Ready || length == 0 || gpuAddress >= addressLimit
			|| (uint64_t)length > addressLimit - gpuAddress)
			return false;

		for (const Binding* binding = fBindings; binding != NULL;
			binding = binding->next) {
			if (binding->kernelOwned || !binding->mapped
				|| binding->pages == NULL || gpuAddress < binding->gpuAddress
				|| gpuAddress >= binding->gpuEnd
				|| (uint64_t)length > binding->gpuEnd - gpuAddress)
				continue;
			return MappedBindingAllows(*binding, deviceWrites);
		}
		return false;
	}

	struct ClientRange {
		uint64_t handle;
		uint64_t allocationBase;
		uint64_t allocationBytes;
		uint64_t requestedAddress;
		size_t requestedBytes;
		uint64_t offset;
	};

	// Resolve an entire descriptor or resource interval to one client-owned
	// binding while a request's root lease is active. This returns stable owner
	// identity for later transaction validation; it never exposes a CPU pointer
	// or authorizes publication. The lease token is scoped to this VM instance;
	// callers must pair it with the VM that issued it. Callers serialize the VM
	// across resolution and any subsequent snapshot copy.
	bool ResolveClientRangeForSnapshot(uint64_t lease, uint64_t gpuAddress,
		size_t length, bool deviceWrites, ClientRange& range) const
	{
		range = {};
		const uint64_t addressLimit = UINT64_C(1) << 48;
		if (!RootLeaseAllowsAccess(lease) || fState != Ready || length == 0
			|| gpuAddress >= addressLimit
			|| (uint64_t)length > addressLimit - gpuAddress)
			return false;

		for (const Binding* binding = fBindings; binding != NULL;
			binding = binding->next) {
			if (binding->kernelOwned || !binding->mapped
				|| binding->handle == 0 || binding->pages == NULL
				|| binding->pageCount == 0
				|| binding->gpuEnd <= binding->gpuAddress
				|| gpuAddress < binding->gpuAddress
				|| gpuAddress >= binding->gpuEnd
				|| (uint64_t)length > binding->gpuEnd - gpuAddress)
				continue;

			if (!MappedBindingAllows(*binding, deviceWrites))
				return false;
			ClientRange resolved = {};
			resolved.handle = binding->handle;
			resolved.allocationBase = binding->gpuAddress;
			resolved.allocationBytes = binding->gpuEnd - binding->gpuAddress;
			resolved.requestedAddress = gpuAddress;
			resolved.requestedBytes = length;
			resolved.offset = gpuAddress - binding->gpuAddress;
			range = resolved;
			return true;
		}
		return false;
	}

	// Resolve the handle-and-offset form used by the private submit ABI. The
	// handle must identify one mapped client BO, never a queue-owned mapping;
	// the complete interval must remain within that allocation and preserve its
	// device-write permission. No GPU address is accepted from the caller.
	bool ResolveClientBufferRangeForSnapshot(uint64_t lease, uint64_t handle,
		uint64_t offset, size_t length, bool deviceWrites,
		ClientRange& range) const
	{
		range = {};
		if (!RootLeaseAllowsAccess(lease) || fState != Ready || handle == 0
			|| length == 0)
			return false;

		for (const Binding* binding = fBindings; binding != NULL;
			binding = binding->next) {
			if (binding->handle != handle)
				continue;
			if (binding->kernelOwned || !binding->mapped
				|| binding->pages == NULL || binding->pageCount == 0
				|| binding->gpuEnd <= binding->gpuAddress)
				return false;

			const uint64_t allocationBytes =
				binding->gpuEnd - binding->gpuAddress;
			if (offset >= allocationBytes
				|| (uint64_t)length > allocationBytes - offset)
				return false;

			const uint64_t gpuAddress = binding->gpuAddress + offset;
			if (!MappedBindingAllows(*binding, deviceWrites))
				return false;

			range.handle = binding->handle;
			range.allocationBase = binding->gpuAddress;
			range.allocationBytes = allocationBytes;
			range.requestedAddress = gpuAddress;
			range.requestedBytes = length;
			range.offset = offset;
			return true;
		}
		return false;
	}

	// Resolve and copy a complete client-owned state range into caller-provided
	// kernel staging memory. The copy is read-only from the client's mapping;
	// callers validate the staged bytes and keep this VM serialized for the
	// whole operation. The returned identity describes the allocation that
	// supplied those bytes. This does not snapshot the referenced image/buffer
	// data and does not guarantee a coherent point-in-time copy if the client
	// writes concurrently; validate and use only the staged bytes on success.
	// This does not authorize queue publication.
	bool CopyClientRangeForSnapshot(uint64_t lease, uint64_t gpuAddress,
		size_t length, void* destination, ClientRange& range) const
	{
		range = {};
		if (destination == NULL
			|| !ResolveClientRangeForSnapshot(lease, gpuAddress, length, false,
				range))
			return false;
		if (!CopyMappedRange(gpuAddress, destination, length)
			|| !RootLeaseAllowsAccess(lease)) {
			range = {};
			return false;
		}
		return true;
	}

	// Handle-based counterpart for queue command/state snapshots. As above, the
	// VM must remain serialized by its owner until validation and submission no
	// longer depend on the copied bytes.
	bool CopyClientBufferRangeForSnapshot(uint64_t lease, uint64_t handle,
		uint64_t offset, size_t length, void* destination,
		ClientRange& range) const
	{
		range = {};
		if (destination == NULL
			|| !ResolveClientBufferRangeForSnapshot(lease, handle, offset,
				length, false, range))
			return false;
		if (!CopyMappedRange(range.requestedAddress, destination, length)
			|| !RootLeaseAllowsAccess(lease)) {
			range = {};
			return false;
		}
		return true;
	}

	// Copy a byte range from one mapped BO into kernel-owned staging memory.
	// Queue validation must inspect this snapshot, never re-read mutable client
	// memory after validation. Callers serialize VM access while copying.
	static bool
	CopyMappedPageBytes(void* destination, const void* source, size_t length)
	{
#ifdef _KERNEL_MODE
		// Client BO mappings are user PTEs. Use the fault-contained copy path so
		// SMAP stays enabled and a bad mapping fails the request instead of
		// panicking the kernel.
		return user_memcpy(destination, source, length) == B_OK;
#else
		// Host-side VM tests use ordinary process memory, not kernel mappings.
		memmove(destination, source, length);
		return true;
#endif
	}

	bool CopyMappedRange(uint64_t gpuAddress, void* destination,
		size_t length) const
	{
		const uint64_t addressLimit = UINT64_C(1) << 48;
		if (fState != Ready || destination == NULL || length == 0
			|| gpuAddress >= addressLimit
			|| (uint64_t)length > addressLimit - gpuAddress)
			return false;
		const uint64_t rangeEnd = gpuAddress + (uint64_t)length;
		for (const Binding* binding = fBindings; binding != NULL;
			binding = binding->next) {
			if (!binding->mapped || gpuAddress < binding->gpuAddress
				|| rangeEnd > binding->gpuEnd)
				continue;
			if (binding->pages == NULL)
				return false;
			const IntelN100PpgttVm::Page* pages = binding->pages->Pages();
			if (pages == NULL || binding->pageCount == 0)
				return false;
			const uint64_t offset = gpuAddress - binding->gpuAddress;
			const uintptr_t base = (uintptr_t)pages[0].cpu;
			if (offset > UINTPTR_MAX - base)
				return false;
			const uintptr_t source = base + (uintptr_t)offset;
			if (length - 1 > UINTPTR_MAX - source)
				return false;
			return CopyMappedPageBytes(destination, (const void*)source,
				length);
		}
		return false;
	}

	static const size_t kMaxCompletionOutputs = 4;
	static const size_t kMaxFrameCompletionOutputs = 5;
	struct CompletionOutput {
		uint64_t handle;
		uint64_t gpuAddress;
		const void* ownerBytes;
		size_t length;

		bool Overlaps(const CompletionOutput& other) const
		{
			return gpuAddress <= other.gpuAddress
				? other.gpuAddress - gpuAddress < length
				: gpuAddress - other.gpuAddress < other.length;
		}
	};

	// All destination pages are already pinned by this VM. Resolve and map
	// every one before touching any client bytes. Once copying starts there
	// are no further allocations, client PTE accesses, or fallible writes.
	bool WriteClientOutputsForCompletion(uint64_t lease, const CompletionOutput* outputs,
		size_t count) const
	{
		return count <= kMaxCompletionOutputs
			&& WriteRetainedOutputs(lease, outputs, count);
	}

private:
	template<size_t, size_t> friend class IntelN100Gen12TransferCompletion;

	struct OutputPages {
		const IntelN100PpgttVm::Page* pages;
		size_t offset;
	};

	bool WriteRetainedOutputs(uint64_t lease, const CompletionOutput* outputs, size_t count) const
	{
		OutputPages workspace[kMaxFrameCompletionOutputs];
		return WriteRetainedBatch(lease, outputs, count, workspace);
	}

	// Large transfer batches supply scratch in their charged, retained record.
	// Resolve every span and map every page before copying the first byte.
	template<size_t Capacity>
	bool WriteRetainedBatch(uint64_t lease, const CompletionOutput* outputs, size_t count,
		OutputPages (&workspace)[Capacity]) const
	{
		if (outputs == NULL || count == 0 || count > Capacity
			|| RootStateFor(lease) != RootPublished)
			return false;
		memset(workspace, 0, sizeof(workspace));
		size_t pageCount = 0;
		for (size_t i = 0; i < count; ++i) {
			const auto& out = outputs[i];
			ClientRange range = {};
			if (out.handle == 0 || out.ownerBytes == NULL || out.length == 0
				|| !ResolveClientRangeForSnapshot(lease, out.gpuAddress, out.length, true, range)
				|| range.handle != out.handle)
				return false;
			for (size_t j = 0; j < i; ++j) {
				if (out.Overlaps(outputs[j]))
					return false;
			}
			for (const Binding* binding = fBindings; binding != NULL; binding = binding->next) {
				if (binding->handle != out.handle)
					continue;
				const size_t first = range.offset / 4096;
				workspace[i].offset = range.offset % 4096;
				if (out.length > SIZE_MAX - workspace[i].offset)
					return false;
				const size_t needed = 1 + (workspace[i].offset + out.length - 1) / 4096;
				if (binding->pages == NULL || binding->pages->Pages() == NULL
					|| first > binding->pageCount || needed > binding->pageCount - first
					|| needed > SIZE_MAX - pageCount)
					return false;
				workspace[i].pages = binding->pages->Pages() + first;
				pageCount += needed;
				break;
			}
			if (workspace[i].pages == NULL)
				return false;
		}
		struct CopyPage {
			void* base;
			void* handle;
			size_t offset;
			const uint8_t* source;
			size_t bytes;
		};
		if (pageCount > SIZE_MAX / sizeof(CopyPage))
			return false;
		CopyPage* copies = (CopyPage*)calloc(pageCount, sizeof(CopyPage));
		if (copies == NULL)
			return false;
		size_t mapped = 0;
		for (size_t i = 0; i < count; ++i) {
			size_t done = 0;
			size_t offset = workspace[i].offset;
			for (size_t j = 0; done < outputs[i].length; ++j) {
				CopyPage& dst = copies[mapped];
#ifdef _KERNEL_MODE
				if (!renku_vm_map_pinned_output_page(workspace[i].pages[j].dma,
						&dst.base, &dst.handle))
					break;
#else
				dst.base = workspace[i].pages[j].cpu;
				if (dst.base == NULL)
					break;
#endif
				dst.offset = offset;
				dst.bytes = outputs[i].length - done;
				if (dst.bytes > 4096 - offset)
					dst.bytes = 4096 - offset;
				dst.source = (const uint8_t*)outputs[i].ownerBytes + done;
				++mapped;
				done += dst.bytes;
				offset = 0;
			}
			if (done != outputs[i].length)
				break;
		}
		const bool ready = mapped == pageCount && RootStateFor(lease) == RootPublished;
		if (ready) {
			for (size_t i = 0; i < mapped; ++i)
				memcpy((uint8_t*)copies[i].base + copies[i].offset, copies[i].source, copies[i].bytes);
		}
#ifdef _KERNEL_MODE
		for (size_t i = 0; i < mapped; ++i)
			renku_vm_unmap_pinned_output_page(copies[i].base, copies[i].handle);
#endif
		free(copies);
		return ready;
	}

public:
	// Copy a completed GPU output snapshot back to a client-owned writable BO.
	// This is intentionally restricted to the published root phase: callers
	// must first prove RCS switch-away, cookie completion and idle/error-clear,
	// then invoke it before TLB invalidation and root retirement.
	bool WriteClientRangeForCompletion(uint64_t lease, uint64_t gpuAddress,
		const void* source, size_t length)
	{
		if (lease == 0 || source == NULL || length == 0
			|| RootStateFor(lease) != RootPublished)
			return false;
		ClientRange range = {};
		if (!ResolveClientRangeForSnapshot(lease, gpuAddress, length, true,
				range))
			return false;
		for (Binding* binding = fBindings; binding != NULL;
			binding = binding->next) {
			if (binding->kernelOwned || !binding->writable || !binding->mapped
				|| binding->handle != range.handle || binding->pages == NULL
				|| range.requestedAddress < binding->gpuAddress
				|| range.requestedBytes > binding->gpuEnd
					- range.requestedAddress)
				continue;
			const IntelN100PpgttVm::Page* pages = binding->pages->Pages();
			if (pages == NULL || binding->pageCount == 0 || pages[0].cpu == NULL)
				return false;
			const uint64_t offset = range.requestedAddress - binding->gpuAddress;
			const uintptr_t base = (uintptr_t)pages[0].cpu;
			if (offset > UINTPTR_MAX - base
				|| length - 1 > UINTPTR_MAX - base - (uintptr_t)offset)
				return false;
			if (!CopyMappedPageBytes((void*)(base + (uintptr_t)offset), source,
					length))
				return false;
			return RootStateFor(lease) == RootPublished;
		}
		return false;
	}

	// Analyze one immutable draw descriptor against this client's live root.
	// Index data is copied from one client BO into the supplied kernel-owned
	// mapping; that scratch must be unique to this request and remain immutable
	// through confirmed retirement. Production callers should use
	// IntelN100SubmissionArena::AnalyzeGeometry() to bind scratch to a ticket.
	// ownerIndexGpuAddress names those exact copied bytes. The caller serializes
	// VM access and supplies kernel copies of all metadata.
	IntelN100Gen12Geometry::Result AnalyzeGen12Geometry(uint64_t lease,
		const IntelN100Gen12Geometry::Draw& draw,
		const IntelN100Gen12Geometry::IndexBuffer* indexBuffer,
		uint8_t* indexScratch, uint64_t indexScratchGpuAddress,
		size_t indexScratchCapacity,
		const IntelN100Gen12Geometry::VertexBuffer* vertexBuffers,
		size_t vertexBufferCount,
		const IntelN100Gen12Geometry::VertexElement* vertexElements,
		size_t vertexElementCount, IntelN100Gen12Geometry::Plan& plan) const
	{
		plan = {};
		if (!RootLeaseAllowsAccess(lease))
			return IntelN100Gen12Geometry::NoActiveLease;
		if (fState != Ready)
			return IntelN100Gen12Geometry::UnmappedResource;

		IntelN100Gen12Geometry::IndexSnapshotRange indexRange = {};
		IntelN100Gen12Geometry::Result result =
			IntelN100Gen12Geometry::GetIndexSnapshotRange(draw, indexBuffer,
				indexRange);
		if (result != IntelN100Gen12Geometry::Success)
			return result;
		if (indexRange.byteSize != 0) {
			if (indexScratch == NULL
				|| indexRange.byteSize > indexScratchCapacity)
				return IntelN100Gen12Geometry::InsufficientScratch;
			if (indexBuffer == NULL
				|| indexScratchGpuAddress % indexBuffer->indexSize != 0)
				return IntelN100Gen12Geometry::InvalidAddress;
			if (!ClientBufferRangeAllowed(indexRange.gpuAddress,
					indexRange.byteSize, false)
				|| !KernelBufferRangeMatches(indexScratch,
					indexScratchGpuAddress, indexRange.byteSize)
				|| !CopyMappedRange(indexRange.gpuAddress, indexScratch,
					indexRange.byteSize))
				return IntelN100Gen12Geometry::UnmappedResource;
		}

		result = IntelN100Gen12Geometry::Analyze(draw, indexBuffer,
			indexRange.byteSize == 0 ? NULL : indexScratch,
			indexRange.byteSize, vertexBuffers, vertexBufferCount,
			vertexElements, vertexElementCount, plan);
		if (result != IntelN100Gen12Geometry::Success)
			return result;
		if (indexRange.byteSize != 0)
			plan.ownerIndexGpuAddress = indexScratchGpuAddress;

		for (size_t i = 0; i < plan.vertexRangeCount; ++i) {
			const IntelN100Gen12Geometry::FetchRange& range =
				plan.vertexRanges[i];
			if (!ClientBufferRangeAllowed(range.gpuAddress, range.byteSize,
					false)) {
				plan = {};
				return IntelN100Gen12Geometry::UnmappedResource;
			}
		}
		return IntelN100Gen12Geometry::Success;
	}

	// All bindings must already be unbound. Release is only legal after the
	// caller has retired queues and made any published VM root unreachable.
	// The driver-owned null heap is removed here once no root lease can observe it.
	bool Release()
	{
		if (fState == Empty)
			return true;
		if (fSubmissionArenaAttached || fRootLeaseCount != 0
			|| fBindings != NULL || fBindingCount != 0)
			return false;
		if (fNullRangeMapped) {
			if (!fVm.UnmapNullRange(fNullRangeAddress, fNullRangeSize)) {
				UpdateState();
				return false;
			}
			fNullRangeAddress = 0;
			fNullRangeSize = 0;
			fNullRangeMapped = false;
		}
		if (!fVm.Release()) {
			UpdateState();
			return false;
		}
		fBackend = {};
		fOwnerImageRollbackFailed = false;
		fDirectoryCache = IntelN100DirectoryUncached;
		fState = Empty;
		return true;
	}

private:
	uint64_t AllocateKernelHandle()
	{
		while (fNextKernelHandle != 0) {
			const uint64_t candidate = fNextKernelHandle--;
			if (!HasBinding(candidate))
				return candidate;
		}
		return 0;
	}

	friend class IntelN100SubmissionArena;

	// Tickets belong to the VM, not to one arena instance. An idle arena may
	// be destroyed and recreated while stale ticket values still exist.
	uint64_t AllocateSubmissionTicket()
	{
		if (!fSubmissionArenaAttached || fNextSubmissionTicket == UINT64_MAX)
			return 0;
		return fNextSubmissionTicket++;
	}

	// One arena owns the queue command and index-scratch slots for a client VM.
	// This prevents a second arena from independently leasing the same backing.
	bool AttachSubmissionArena()
	{
		if (fState != Ready || fRootLeaseCount != 0
			|| fSubmissionArenaAttached)
			return false;
		fSubmissionArenaAttached = true;
		return true;
	}

	bool DetachSubmissionArena()
	{
		if (!fSubmissionArenaAttached)
			return false;
		fSubmissionArenaAttached = false;
		return true;
	}

	static const unsigned kMaxBindings = 4096;
	static const uint64_t kNullRangeBytes = UINT64_C(8) << 30;

	struct Binding {
		Binding* next;
		uint64_t handle;
		uint64_t gpuAddress;
		uint64_t gpuEnd;
		size_t pageCount;
		IntelN100PinnedPages* pages;
		bool mapped;
		bool kernelOwned;
		bool writable;
	};

	struct RootLease {
		uint64_t token;
		RootState state;
		bool transferClaimed;
		RootLease* next;
	};

	RootLease* FindRootLease(uint64_t token)
	{
		if (token == 0)
			return NULL;
		for (RootLease* lease = fRootLeases; lease != NULL;
			lease = lease->next) {
			if (lease->token == token)
				return lease;
		}
		return NULL;
	}

	RootLease** FindRootLeaseLink(uint64_t token)
	{
		RootLease** link = &fRootLeases;
		while (*link != NULL && (*link)->token != token)
			link = &(*link)->next;
		return *link == NULL ? NULL : link;
	}

	void AddBinding(Binding* binding)
	{
		binding->next = fBindings;
		fBindings = binding;
		++fBindingCount;
	}

	void UpdateState()
	{
		if (fOwnerImageRollbackFailed) {
			fState = Retained;
			return;
		}
		switch (fVm.CurrentState()) {
			case IntelN100PpgttVm::Empty:
				fState = Empty;
				break;
			case IntelN100PpgttVm::Ready:
				fState = Ready;
				break;
			case IntelN100PpgttVm::Retained:
				fState = Retained;
				break;
			case IntelN100PpgttVm::Ambiguous:
				fState = Ambiguous;
				break;
		}
	}

	IntelN100PpgttVm fVm;
	Backend fBackend;
	Binding* fBindings;
	unsigned fBindingCount;
	State fState;
	IntelN100DirectoryCache fDirectoryCache;
	uint64_t fNextRootLease;
	RootLease* fRootLeases;
	unsigned fRootLeaseCount;
	bool fSubmissionArenaAttached;
	uint64_t fNextSubmissionTicket;
	uint64_t fNullRangeAddress;
	uint64_t fNullRangeSize;
	bool fNullRangeMapped;
	bool fOwnerImageRollbackFailed;
	uint64_t fNextKernelHandle;
};

#endif
