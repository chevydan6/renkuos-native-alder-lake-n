// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_QUEUE_TIMELINE_H
#define INTEL_N100_QUEUE_TIMELINE_H

#include <stdint.h>

// Ordered completion ledger for one hardware queue. Callers serialize every
// method and may call ObserveCompletion() only with a value read from
// kernel-owned completion storage after the engine reported retirement.
// This class records that evidence; it does not publish commands or prove that
// an observation came from hardware.
class IntelN100QueueTimeline {
public:
	IntelN100QueueTimeline()
		: fNextSequence(1), fReservedSequence(0), fLastSubmitted(0),
		  fCompletedThrough(0), fFaulted(false)
	{
	}

	IntelN100QueueTimeline(const IntelN100QueueTimeline&) = delete;
	IntelN100QueueTimeline& operator=(const IntelN100QueueTimeline&) = delete;

	// Reserve the next per-queue sequence before attempting hardware
	// publication. Only one caller may hold a reservation at a time.
	bool CanReserve() const
	{
		return !fFaulted && fReservedSequence == 0 && fNextSequence != 0;
	}

	bool Reserve(uint64_t& sequence)
	{
		sequence = 0;
		if (!CanReserve())
			return false;

		fReservedSequence = fNextSequence;
		sequence = fReservedSequence;
		return true;
	}

	bool CanPublish(uint64_t sequence) const
	{
		return !fFaulted && sequence != 0 && sequence == fReservedSequence
			&& sequence == fNextSequence;
	}

	// Commit only after the hardware publication path confirms that the
	// request was accepted. The maximum sequence is usable once; wraparound
	// permanently closes new reservations.
	bool Publish(uint64_t sequence)
	{
		if (!CanPublish(sequence))
			return false;

		fReservedSequence = 0;
		fLastSubmitted = sequence;
		fNextSequence = sequence == UINT64_MAX ? 0 : sequence + 1;
		return true;
	}

	bool CanCancel(uint64_t sequence) const
	{
		return !fFaulted && sequence != 0
			&& sequence == fReservedSequence;
	}

	// Cancel only when the caller can prove that no publication store was
	// attempted. A cancelled reservation may be reused because no work exists.
	bool Cancel(uint64_t sequence)
	{
		if (!CanCancel(sequence))
			return false;
		fReservedSequence = 0;
		return true;
	}

	// If publication may have reached hardware but acceptance is unknown, keep
	// the reservation and close the queue. The caller must retain all associated
	// BOs and VM leases until an external reset/retirement proof permits teardown.
	bool MarkPublicationAmbiguous(uint64_t sequence)
	{
		if (fFaulted || sequence == 0 || sequence != fReservedSequence)
			return false;
		fFaulted = true;
		return true;
	}

	// A later completion on this ordered queue retires all earlier submissions.
	// Re-reading the current value is an expected idle-poll result; reject only
	// future and backward observations.
	bool ObserveCompletion(uint64_t sequence)
	{
		if (fFaulted || sequence == 0 || sequence > fLastSubmitted
			|| sequence < fCompletedThrough)
			return false;
		if (sequence == fCompletedThrough)
			return true;
		fCompletedThrough = sequence;
		return true;
	}

	bool IsComplete(uint64_t sequence) const
	{
		return sequence != 0 && sequence <= fLastSubmitted
			&& sequence <= fCompletedThrough;
	}

	uint64_t LastSubmitted() const { return fLastSubmitted; }
	uint64_t CompletedThrough() const { return fCompletedThrough; }
	bool IsFaulted() const { return fFaulted; }

private:
	uint64_t fNextSequence;
	uint64_t fReservedSequence;
	uint64_t fLastSubmitted;
	uint64_t fCompletedThrough;
	bool fFaulted;
};

#endif // INTEL_N100_QUEUE_TIMELINE_H
