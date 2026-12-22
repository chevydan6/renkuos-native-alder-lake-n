// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_RENDER_QUEUE_H
#define INTEL_N100_RENDER_QUEUE_H

#include <stddef.h>
#include <stdint.h>

#include "IntelN100QueueTimeline.h"

// Bounded software ledger for one ordered N100 RCS queue. This class does not
// publish hardware work or establish that completion/reset evidence is real;
// its owner must serialize calls and supply evidence from the engine path.
class IntelN100RenderQueue {
public:
	static const uint32_t kMaxSubmissions = 64;
	static const uint32_t kMaxTicketsPerSubmission = 64;
	static const uint32_t kMaxCompletionRecords = 8;
	static const uint32_t kNoCompletionRecordIndex = UINT32_MAX;

	struct RetiredSubmission {
		uint64_t sequence;
		uint64_t rootLease;
		uint32_t ticketCount;
		uint64_t tickets[kMaxTicketsPerSubmission];
		bool abortedByReset;
	};

	struct Reservation {
		uint64_t sequence;
		uint64_t rootLease;
		uint32_t ticketCount;
		uint64_t tickets[kMaxTicketsPerSubmission];
	};

	IntelN100RenderQueue()
		: fInitialized(false), fAdmissionOpen(false), fFaulted(false),
		  fResetProven(false), fWaiterCount(0), fTimeline(),
		  fCompletionRecordIndex(kNoCompletionRecordIndex)
	{
	}

	IntelN100RenderQueue(const IntelN100RenderQueue&) = delete;
	IntelN100RenderQueue& operator=(const IntelN100RenderQueue&) = delete;

	bool Initialize()
	{
		if (fInitialized
			|| fCompletionRecordIndex != kNoCompletionRecordIndex)
			return false;
		fInitialized = true;
		fAdmissionOpen = true;
		return true;
	}

	uint32_t CompletionRecordIndex() const
	{
		return fCompletionRecordIndex;
	}

	bool CanBeginSubmission() const
	{
		if (!fInitialized || !fAdmissionOpen || fFaulted
			|| !fTimeline.CanReserve())
			return false;
		for (uint32_t i = 0; i < kMaxSubmissions; ++i) {
			if (fSlots[i].state == kEmpty)
				return true;
		}
		return false;
	}

	// Reserve software resources before publication. The lease and every ticket
	// are retained in the ledger until ordered retirement is explicitly proven.
	bool Begin(uint64_t rootLease, const uint64_t* tickets, uint32_t ticketCount,
		uint64_t& sequence)
	{
		sequence = 0;
		if (!fInitialized || !fAdmissionOpen || fFaulted || rootLease == 0
			|| ticketCount > kMaxTicketsPerSubmission
			|| (ticketCount != 0 && tickets == NULL)) {
			return false;
		}

		for (uint32_t i = 0; i < ticketCount; ++i) {
			if (tickets[i] == 0)
				return false;
		}

		Slot* freeSlot = NULL;
		for (uint32_t i = 0; i < kMaxSubmissions; ++i) {
			if (fSlots[i].state == kEmpty) {
				freeSlot = &fSlots[i];
				break;
			}
		}
		if (freeSlot == NULL)
			return false;

		if (!fTimeline.Reserve(sequence))
			return false;

		freeSlot->sequence = sequence;
		freeSlot->rootLease = rootLease;
		freeSlot->ticketCount = ticketCount;
		for (uint32_t i = 0; i < ticketCount; ++i)
			freeSlot->tickets[i] = tickets[i];
		freeSlot->abortedByReset = false;
		freeSlot->retirementConfirmed = false;
		freeSlot->state = kReserved;
		return true;
	}

	// Expose only an unconfirmed reservation to the kernel owner so prepublication
	// cancellation can verify the exact lease and ticket set before releasing it.
	bool GetReservation(uint64_t sequence, Reservation& reservation) const
	{
		reservation = {};
		const Slot* slot = Find(sequence);
		if (slot == NULL || slot->state != kReserved)
			return false;

		reservation.sequence = slot->sequence;
		reservation.rootLease = slot->rootLease;
		reservation.ticketCount = slot->ticketCount;
		for (uint32_t i = 0; i < slot->ticketCount; ++i)
			reservation.tickets[i] = slot->tickets[i];
		return true;
	}

	// Record the publication boundary before the first hardware register store.
	// From this point ordinary prepublication cancellation is forbidden; the
	// owner must confirm accepted publication or retain the slot as ambiguous.
	bool BeginPublicationAttempt(uint64_t sequence)
	{
		if (!CanBeginPublicationAttempt(sequence))
			return false;
		Slot* slot = Find(sequence);
		slot->state = kPublicationAttempted;
		return true;
	}

	bool CanBeginPublicationAttempt(uint64_t sequence) const
	{
		const Slot* slot = Find(sequence);
		return slot != NULL && slot->state == kReserved && !fFaulted;
	}

	// Confirm only after the RCS publication helper reports accepted work.
	bool ConfirmPublished(uint64_t sequence)
	{
		if (!CanConfirmPublished(sequence) || !fTimeline.Publish(sequence))
			return false;
		Slot* slot = Find(sequence);
		slot->state = kPublished;
		return true;
	}

	bool CanConfirmPublished(uint64_t sequence) const
	{
		const Slot* slot = Find(sequence);
		return slot != NULL && slot->state == kPublicationAttempted
			&& !fFaulted && fTimeline.CanPublish(sequence);
	}

	bool CanCancelPublicationAttemptBeforeStore(uint64_t sequence) const
	{
		const Slot* slot = Find(sequence);
		return slot != NULL && slot->state == kPublicationAttempted
			&& !fFaulted && fTimeline.CanCancel(sequence);
	}

	// Return an attempted entry to its reservation only when the owner proves
	// no hardware publication store was reached. The timeline reservation stays
	// live so ordinary prepublication cancellation can then reclaim it.
	bool CancelPublicationAttemptBeforeStore(uint64_t sequence)
	{
		if (!CanCancelPublicationAttemptBeforeStore(sequence))
			return false;
		Slot* slot = Find(sequence);
		slot->state = kReserved;
		return true;
	}

	// Reuse a reservation only if the owner proves it attempted no hardware
	// publication store. If any store may have reached the device, fault and
	// retain the slot through MarkPublicationAmbiguous() instead.
	bool CancelBeforePublication(uint64_t sequence)
	{
		Slot* slot = Find(sequence);
		if (slot == NULL || slot->state != kReserved || fFaulted
			|| !fTimeline.Cancel(sequence)) {
			return false;
		}
		*slot = Slot();
		return true;
	}

	// An attempted publication with an unknown result permanently closes queue
	// admission until external reset/quiescence proof has made all slots safe.
	bool MarkPublicationAmbiguous(uint64_t sequence)
	{
		if (!CanMarkPublicationAmbiguous(sequence)
			|| !fTimeline.MarkPublicationAmbiguous(sequence))
			return false;
		Slot* slot = Find(sequence);
		fFaulted = true;
		slot->state = kPublicationAttempted;
		return true;
	}

	bool CanMarkPublicationAmbiguous(uint64_t sequence) const
	{
		const Slot* slot = Find(sequence);
		return slot != NULL && slot->state == kPublicationAttempted
			&& !fFaulted && fTimeline.CanCancel(sequence);
	}

	// Close a queue after the engine reports a fault or reset condition. In
	// flight work can no longer be confirmed by the ordinary completion path;
	// records stay retained until ConfirmReset() receives quiescence evidence.
	bool MarkDeviceLost()
	{
		if (!fInitialized || fResetProven)
			return false;
		fAdmissionOpen = false;
		fFaulted = true;
		return true;
	}

	// A later trusted completion retires all earlier confirmed publications on
	// this ordered queue. The value must come from private kernel completion data.
	bool ObserveCompletion(uint64_t value)
	{
		if (!fInitialized || fFaulted || !fTimeline.ObserveCompletion(value))
			return false;

		for (uint32_t i = 0; i < kMaxSubmissions; ++i) {
			Slot& slot = fSlots[i];
			if (slot.state == kPublished && slot.sequence <= value)
				slot.state = kCompleted;
		}
		return true;
	}

	bool IsComplete(uint64_t sequence) const
	{
		const Slot* slot = Find(sequence);
		return slot != NULL
			? ((slot->state == kCompleted || slot->state == kRetired)
				&& !slot->abortedByReset)
			: fTimeline.IsComplete(sequence);
	}

	uint64_t LastSubmitted() const { return fTimeline.LastSubmitted(); }

	// Queue waiters hold the ledger alive while sleeping on the service
	// condition variable. The owning service serializes these calls.
	bool TryAcquireWaiter()
	{
		if (!fInitialized || fWaiterCount == UINT32_MAX)
			return false;
		++fWaiterCount;
		return true;
	}

	bool ReleaseWaiter()
	{
		if (fWaiterCount == 0)
			return false;
		--fWaiterCount;
		return true;
	}

	// Completion alone is insufficient to drop VM or buffer references. The
	// owner supplies proof that context use ended and the required TLB state is
	// safe before marking this entry reclaimable.
	bool ConfirmRetirement(uint64_t sequence, bool contextRetired,
		bool tlbInvalidated)
	{
		Slot* slot = Find(sequence);
		if (slot == NULL || !contextRetired || !tlbInvalidated
			|| slot->state != kCompleted) {
			return false;
		}
		slot->retirementConfirmed = true;
		slot->state = kRetired;
		return true;
	}

	// Reclaim strictly in submission order, even if a later entry has already
	// received independent context/TLB retirement evidence.
	bool PeekReclaimable(RetiredSubmission& retired) const
	{
		const Slot* oldest = NULL;
		for (uint32_t i = 0; i < kMaxSubmissions; ++i) {
			const Slot& slot = fSlots[i];
			if (slot.state == kEmpty)
				continue;
			if (oldest == NULL || slot.sequence < oldest->sequence)
				oldest = &slot;
		}
		if (oldest == NULL || oldest->state != kRetired
			|| !oldest->retirementConfirmed) {
			return false;
		}

		retired.sequence = oldest->sequence;
		retired.rootLease = oldest->rootLease;
		retired.ticketCount = oldest->ticketCount;
		for (uint32_t i = 0; i < oldest->ticketCount; ++i)
			retired.tickets[i] = oldest->tickets[i];
		retired.abortedByReset = oldest->abortedByReset;
		return true;
	}

	// Keep the retirement record as the retry anchor while the owner releases
	// the arena chain and VM root. The owner calls TakeReclaimable only after
	// both releases succeed under its serialization lock.
	bool TakeReclaimable(RetiredSubmission& retired)
	{
		if (!PeekReclaimable(retired))
			return false;
		Slot* slot = Find(retired.sequence);
		if (slot == NULL || slot->state != kRetired
			|| !slot->retirementConfirmed)
			return false;
		*slot = Slot();
		return true;
	}

	void CloseAdmission()
	{
		fAdmissionOpen = false;
	}

	// Reset proof applies to every still-retained submission, including an
	// ambiguous publication. Failed or incomplete proof does not alter records.
	bool ConfirmReset(bool contextStopped, bool tlbInvalidated)
	{
		if (!fInitialized || !fFaulted || !contextStopped || !tlbInvalidated)
			return false;
		if (fResetProven)
			return true;

		fAdmissionOpen = false;
		fResetProven = true;
		for (uint32_t i = 0; i < kMaxSubmissions; ++i) {
			Slot& slot = fSlots[i];
			if (slot.state == kEmpty || slot.state == kRetired)
				continue;
			// A trusted completion already proves this submission succeeded.
			// Reset still supplies the context/TLB quiescence needed to release
			// its resources, but must not change its wait result to aborted.
			if (slot.state != kCompleted)
				slot.abortedByReset = true;
			slot.retirementConfirmed = true;
			slot.state = kRetired;
		}
		return true;
	}

	bool IsFaulted() const { return fFaulted; }

	bool CanDestroy() const
	{
		if (!fInitialized || fAdmissionOpen || fWaiterCount != 0
			|| (fFaulted && !fResetProven))
			return false;
		for (uint32_t i = 0; i < kMaxSubmissions; ++i) {
			if (fSlots[i].state != kEmpty)
				return false;
		}
		return true;
	}

private:
	friend class IntelN100RenderQueueHandleTable;

	bool AssignCompletionRecordIndex(uint32_t index)
	{
		if (!fInitialized || index >= kMaxCompletionRecords
			|| fCompletionRecordIndex != kNoCompletionRecordIndex)
			return false;
		fCompletionRecordIndex = index;
		return true;
	}

	void ClearCompletionRecordIndex()
	{
		fCompletionRecordIndex = kNoCompletionRecordIndex;
	}

	enum SlotState {
		kEmpty,
		kReserved,
		kPublicationAttempted,
		kPublished,
		kCompleted,
		kRetired
	};

	struct Slot {
		Slot()
			: sequence(0), rootLease(0), ticketCount(0), abortedByReset(false),
			  retirementConfirmed(false), state(kEmpty)
		{
			for (uint32_t i = 0; i < kMaxTicketsPerSubmission; ++i)
				tickets[i] = 0;
		}

		uint64_t sequence;
		uint64_t rootLease;
		uint64_t tickets[kMaxTicketsPerSubmission];
		uint32_t ticketCount;
		bool abortedByReset;
		bool retirementConfirmed;
		SlotState state;
	};

	Slot* Find(uint64_t sequence)
	{
		if (sequence == 0)
			return NULL;
		for (uint32_t i = 0; i < kMaxSubmissions; ++i) {
			if (fSlots[i].state != kEmpty && fSlots[i].sequence == sequence)
				return &fSlots[i];
		}
		return NULL;
	}

	const Slot* Find(uint64_t sequence) const
	{
		if (sequence == 0)
			return NULL;
		for (uint32_t i = 0; i < kMaxSubmissions; ++i) {
			if (fSlots[i].state != kEmpty && fSlots[i].sequence == sequence)
				return &fSlots[i];
		}
		return NULL;
	}

	Slot fSlots[kMaxSubmissions];
	bool fInitialized;
	bool fAdmissionOpen;
	bool fFaulted;
	bool fResetProven;
	uint32_t fWaiterCount;
	IntelN100QueueTimeline fTimeline;
	uint32_t fCompletionRecordIndex;
};


// Small per-client handle table. The buffer service owns one table per
// RenderBufferSession and checks the caller's team before every lookup.
// Queue storage remains separately allocated because each queue has a bounded
// in-flight retention ledger.
class IntelN100RenderQueueHandleTable {
public:
	static const uint32_t kMaxQueues =
		IntelN100RenderQueue::kMaxCompletionRecords;

	IntelN100RenderQueueHandleTable() : fCount(0), fEntries() {}

	IntelN100RenderQueueHandleTable(const IntelN100RenderQueueHandleTable&) = delete;
	IntelN100RenderQueueHandleTable& operator=(
		const IntelN100RenderQueueHandleTable&) = delete;

	uint32_t FreeIndex() const
	{
		for (uint32_t i = 0; i < kMaxQueues; ++i) {
			if (fEntries[i].queue == NULL)
				return i;
		}
		return kMaxQueues;
	}

	bool Insert(uint64_t handle, IntelN100RenderQueue* queue,
		uint32_t* _index = NULL)
	{
		const uint32_t index = FreeIndex();
		if (handle == 0 || queue == NULL || index >= kMaxQueues
			|| fCount >= kMaxQueues || FindEntry(handle) != NULL
			|| queue->CompletionRecordIndex()
				!= IntelN100RenderQueue::kNoCompletionRecordIndex
			|| !queue->AssignCompletionRecordIndex(index))
			return false;
		fEntries[index].handle = handle;
		fEntries[index].queue = queue;
		++fCount;
		if (_index != NULL)
			*_index = index;
		return true;
	}

	bool InsertAt(uint64_t handle, IntelN100RenderQueue* queue,
		uint32_t index)
	{
		if (handle == 0 || queue == NULL || index >= kMaxQueues
			|| fEntries[index].queue != NULL || fCount >= kMaxQueues
			|| FindEntry(handle) != NULL
			|| queue->CompletionRecordIndex()
				!= IntelN100RenderQueue::kNoCompletionRecordIndex
			|| !queue->AssignCompletionRecordIndex(index))
			return false;
		fEntries[index].handle = handle;
		fEntries[index].queue = queue;
		++fCount;
		return true;
	}

	IntelN100RenderQueue* Find(uint64_t handle) const
	{
		const Entry* entry = FindEntry(handle);
		return entry == NULL ? NULL : entry->queue;
	}

	// Close admission before deciding whether the caller may destroy the queue.
	// A failed destroy leaves the queue registered, closed, and available for
	// later completion/reset retirement.
	bool RemoveIfDestroyable(uint64_t handle, IntelN100RenderQueue*& queue)
	{
		queue = NULL;
		Entry* entry = FindEntry(handle);
		if (entry == NULL)
			return false;
		entry->queue->CloseAdmission();
		if (!entry->queue->CanDestroy())
			return false;

		queue = entry->queue;
		queue->ClearCompletionRecordIndex();
		*entry = Entry();
		--fCount;
		return true;
	}

	void CloseAdmission()
	{
		for (uint32_t i = 0; i < kMaxQueues; ++i) {
			if (fEntries[i].queue != NULL)
				fEntries[i].queue->CloseAdmission();
		}
	}

	// A closing session deletes only queues whose retained work has already
	// been removed by the completion/reset retirement path.
	bool TakeDestroyable(IntelN100RenderQueue*& queue)
	{
		queue = NULL;
		for (uint32_t i = 0; i < kMaxQueues; ++i) {
			Entry& entry = fEntries[i];
			if (entry.queue == NULL || !entry.queue->CanDestroy())
				continue;
			queue = entry.queue;
			queue->ClearCompletionRecordIndex();
			entry = Entry();
			--fCount;
			return true;
		}
		return false;
	}

	uint32_t Count() const { return fCount; }
	bool IsEmpty() const { return fCount == 0; }

private:
	struct Entry {
		Entry() : handle(0), queue(NULL) {}
		uint64_t handle;
		IntelN100RenderQueue* queue;
	};

	Entry* FindEntry(uint64_t handle)
	{
		if (handle == 0)
			return NULL;
		for (uint32_t i = 0; i < kMaxQueues; ++i) {
			if (fEntries[i].handle == handle)
				return &fEntries[i];
		}
		return NULL;
	}

	const Entry* FindEntry(uint64_t handle) const
	{
		if (handle == 0)
			return NULL;
		for (uint32_t i = 0; i < kMaxQueues; ++i) {
			if (fEntries[i].handle == handle)
				return &fEntries[i];
		}
		return NULL;
	}

	uint32_t fCount;
	Entry fEntries[kMaxQueues];
};

#endif // INTEL_N100_RENDER_QUEUE_H
