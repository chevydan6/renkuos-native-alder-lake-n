// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_CSB_READER_H
#define INTEL_N100_CSB_READER_H
#include "IntelN100ContextStatus.h"
#include <stddef.h>
#include <string.h>

// Gen11/12 engine HWSP, distinct from the context's ppHWSP. Byte offsets.
static constexpr uint32_t kN100CsbEntries = 12;
static constexpr uint32_t kN100CsbBuffer = 0x40;
static constexpr uint32_t kN100CsbWrite = 0xbc;

// CPU-only, unpublished, exclusively owned backing. Caller supplies a writable
// page; this does not establish ownership, coherence or hardware pointer reset.
static inline bool intel_n100_initialize_hwsp(void* page, size_t bytes)
{
	uintptr_t address = reinterpret_cast<uintptr_t>(page);
	if (!page || bytes != 4096 || (address & 7) || address > UINTPTR_MAX - 4095)
		return false;
	memset(page, 0, bytes);
	memset(static_cast<uint8_t*>(page) + kN100CsbBuffer, 0xff, kN100CsbEntries * 8);
	uint32_t tail = kN100CsbEntries - 1;
	memcpy(static_cast<uint8_t*>(page) + kN100CsbWrite, &tail, sizeof(tail));
	return true;
}

// Bounded, one-shot reader for a single submitted list. A paired list adds
// retirement activation before returning to idle. An unexpected tail samples
// at most three raw slots for diagnosis
// and still rejects the transaction without accepting those entries.
// Backend accesses owned coherent HWSP memory, NOT MMIO. Every callback must
// itself return boundedly. No allocation, publication, cleanup or DMA release.
// External serialization, matching reset/initial cursor, fresh tags, exclusive engine
// ownership and absence of an unseen full FIFO revolution are caller obligations.
class IntelN100CsbReader {
public:
	enum {
		kDiagnosticMaxEntries = 3,
		kProgressSampleInterval = 16,
		kProgressSampleCapacity = 8
	};
	struct ProgressSample {
		enum Validity {
			kTimestampValid = 1 << 0,
			kEngineHeadValid = 1 << 1,
			kEngineTailValid = 1 << 2,
			kActhdValid = 1 << 3,
			kBatchAddressValid = 1 << 4,
			kIpehrValid = 1 << 5,
			kRenderDoneValid = 1 << 6,
			kModeValid = 1 << 7,
			kFaultValid = 1 << 8,
			kScratchValid = 1 << 9,
			kCookieValid = 1 << 10,
			kEirValid = 1 << 11,
			kEsrValid = 1 << 12
		};
		uint64_t timestamp;
		uint64_t acthd;
		uint64_t bbaddr;
		uint64_t scratch;
		uint32_t poll;
		uint32_t csbTail;
		uint32_t acceptedEvents;
		uint32_t engineHead;
		uint32_t engineTail;
		uint32_t ipehr;
		uint32_t renderDone;
		uint32_t mode;
		uint32_t fault;
		uint32_t eir;
		uint32_t esr;
		uint32_t cookieNonce;
		uint32_t cookieComplement;
		uint32_t cookieSequence;
		uint32_t validMask;
	};

	struct Io {
		void* context;
		uint64_t (*now)(void*); // Monotonic microseconds; UINT64_MAX means failure.
		bool (*safe)(void*); // Live owner/generation, power/mapping and error state.
		bool (*read32)(void*, uint32_t byteOffset, uint32_t&);
		bool (*read64)(void*, uint32_t byteOffset, uint64_t&);
		bool (*acquire)(void*); // Tail->entry read barrier/visibility contract.
		void (*relax)(void*);
		// Optional bounded diagnostic sampling. It must not submit work, change
		// validation, or release resources; callback failure is represented only
		// by ProgressSample::validMask and never changes the transaction result.
		void* sampleContext;
		void (*sampleProgress)(void*, ProgressSample&);
	};
	enum Phase { Idle, Polling, EventsObserved, Failed };
	enum Error { None, InvalidInput, Clock, Deadline, Unsafe, TailRead,
		EntryRead, Visibility, UnexpectedTail, TailRegression, EventRejected,
		PollLimit, DiagnosticTailChanged };
	struct Report {
		Phase phase;
		Error error;
		uint32_t polls, tailReads, entryReads, barriers, safetyChecks;
		uint32_t tail, slot, highestAvailable, initialTail;
		uint32_t diagnosticAvailable, diagnosticCount, diagnosticTail;
		bool diagnosticTruncated;
		Error diagnosticError;
		uint64_t diagnosticEntries[kDiagnosticMaxEntries];
		uint32_t progressSampleCount;
		bool progressSampleTruncated;
		ProgressSample progressSamples[kProgressSampleCapacity];
		uint64_t entry, start, previous, deadline, elapsed;
		IntelN100ContextStatus::Report events;
	};
	IntelN100CsbReader() : fReport(), fEvents()
	{
		fReport.diagnosticTail = UINT32_MAX;
	}
	const Report& LastReport() const { return fReport; }
	// Software event filter only: default BCS0; explicitly select class0 for RCS0.
	bool Run(const Io& io, uint64_t generation, uint32_t tag,
		uint64_t budgetUs, uint32_t pollLimit, uint32_t initialTail = 11,
		uint32_t engineClass = 3, uint32_t retirementTag = 0,
		uint32_t initialAwayTag = 0x7ff, uint64_t deadlineLimit = UINT64_MAX)
	{
		if (fReport.phase != Idle) return false; // Preserve the completed attempt.
		if (!io.now || !io.safe || !io.read32 || !io.read64 || !io.acquire
			|| !io.relax || !budgetUs || budgetUs > 250000 || !pollLimit
			|| pollLimit > 65536 || initialTail >= kN100CsbEntries
			|| !(retirementTag == 0
				? fEvents.Arm(generation, tag, engineClass)
				: fEvents.ArmWithRetireContext(generation, tag, retirementTag,
					initialAwayTag, engineClass)))
			return Fail(InvalidInput);
		fReport.events = fEvents.LastReport();
		fReport.initialTail = initialTail;
		fReport.phase = Polling;
		fReport.start = fReport.previous = io.now(io.context);
		if (fReport.start == UINT64_MAX || fReport.start > UINT64_MAX - budgetUs)
			return Fail(Clock);
		fReport.deadline = fReport.start + budgetUs;
		if (deadlineLimit < fReport.deadline)
			fReport.deadline = deadlineLimit;
		for (uint32_t poll = 0; poll < pollLimit; poll++) {
			fReport.polls++;
			if (!Check(io) || !ReadTail(io)) return false;
			uint32_t available;
			if (!Available(io, available)) return false;
			CaptureProgress(io);
			if (available > fReport.events.accepted) {
				fReport.barriers++;
				if (!io.acquire(io.context)) return Fail(Visibility);
				if (!Check(io)) return false;
			}
			while (fReport.events.accepted < available) {
				fReport.slot = (fReport.initialTail + 1 + fReport.events.accepted) % kN100CsbEntries;
				fReport.entry = UINT64_MAX;
				if (!Check(io)) return false;
				fReport.entryReads++;
				if (!io.read64(io.context, kN100CsbBuffer + fReport.slot * 8, fReport.entry))
					return Fail(EntryRead);
				if (!Check(io)) return false;
				auto result = fEvents.Observe(generation, fReport.entry);
				fReport.events = fEvents.LastReport();
				if (result == IntelN100ContextStatus::Rejected) return Fail(EventRejected);
				if (result == IntelN100ContextStatus::AwaitingEntryWrite) break;
			}
			if (fReport.events.state == IntelN100ContextStatus::SwitchedAway) {
				// Re-read tail and safety after the final entry; an extra event or
				// cursor regression must not be accepted as successful evidence.
				if (!Check(io) || !ReadTail(io)
					|| !Available(io, available)) return false;
				if (!Check(io)) return false;
				fReport.phase = EventsObserved;
				return true; // CSB evidence only, not permission to free resources.
			}
			if (!Check(io)) return false;
			io.relax(io.context);
		}
		return Fail(PollLimit);
	}
private:
	IntelN100CsbReader(const IntelN100CsbReader&) = delete;
	IntelN100CsbReader& operator=(const IntelN100CsbReader&) = delete;
	bool Fail(Error error)
	{
		fReport.error = error;
		fReport.phase = Failed;
		return false;
	}
	void CaptureProgress(const Io& io)
	{
		if (io.sampleProgress == NULL
			|| (fReport.polls != 1
				&& fReport.polls % kProgressSampleInterval != 0))
			return;
		if (fReport.progressSampleCount == kProgressSampleCapacity) {
			fReport.progressSampleTruncated = true;
			return;
		}
		ProgressSample& sample =
			fReport.progressSamples[fReport.progressSampleCount++];
		memset(&sample, 0, sizeof(sample));
		sample.poll = fReport.polls;
		sample.csbTail = fReport.tail;
		sample.acceptedEvents = fReport.events.accepted;
		io.sampleProgress(io.sampleContext != NULL
			? io.sampleContext : io.context, sample);
	}
	bool ClockValid(const Io& io)
	{
		uint64_t now = io.now(io.context);
		if (now == UINT64_MAX || now < fReport.previous) return Fail(Clock);
		fReport.previous = now;
		fReport.elapsed = now - fReport.start;
		if (now >= fReport.deadline) return Fail(Deadline);
		return true;
	}
	bool Check(const Io& io)
	{
		if (!ClockValid(io)) return false;
		fReport.safetyChecks++;
		if (!io.safe(io.context)) return Fail(Unsafe);
		return ClockValid(io);
	}
	bool ReadTail(const Io& io)
	{
		fReport.tail = UINT32_MAX;
		fReport.tailReads++;
		if (!io.read32(io.context, kN100CsbWrite, fReport.tail)) return Fail(TailRead);
		return Check(io);
	}
	bool Available(const Io& io, uint32_t& available)
	{
		// Count from the explicitly initialized last-written cursor.
		if (fReport.tail >= kN100CsbEntries) return Fail(UnexpectedTail);
		available = (fReport.tail + kN100CsbEntries - fReport.initialTail)
			% kN100CsbEntries;
		if (available > fEvents.ExpectedEventCount())
			return FailUnexpectedTail(io, available);
		if (available < fReport.highestAvailable) return Fail(TailRegression);
		fReport.highestAvailable = available;
		return true;
	}
	bool FailUnexpectedTail(const Io& io, uint32_t available)
	{
		fReport.diagnosticAvailable = available;
		fReport.diagnosticTruncated = available
			> uint32_t(kDiagnosticMaxEntries);
		const uint32_t count = available < uint32_t(kDiagnosticMaxEntries)
			? available : uint32_t(kDiagnosticMaxEntries);
		if (count != 0) {
			fReport.barriers++;
			if (!io.acquire(io.context)) {
				fReport.diagnosticError = Visibility;
				return Fail(UnexpectedTail);
			}
			if (!Check(io)) {
				fReport.diagnosticError = fReport.error;
				return Fail(UnexpectedTail);
			}
			for (uint32_t i = 0; i < count; ++i) {
				fReport.slot = (fReport.initialTail + 1 + i)
					% kN100CsbEntries;
				fReport.entry = UINT64_MAX;
				if (!Check(io)) {
					fReport.diagnosticError = fReport.error;
					return Fail(UnexpectedTail);
				}
				fReport.entryReads++;
				if (!io.read64(io.context,
						kN100CsbBuffer + fReport.slot * 8, fReport.entry)) {
					fReport.diagnosticError = EntryRead;
					return Fail(UnexpectedTail);
				}
				if (!Check(io)) {
					fReport.diagnosticError = fReport.error;
					return Fail(UnexpectedTail);
				}
				fReport.diagnosticEntries[i] = fReport.entry;
				fReport.diagnosticCount++;
			}
			// Preserve the rejecting cursor even if the producer moved while
			// reading the entries. A matching cursor cannot rule out a full wrap.
			fReport.tailReads++;
			uint32_t observedTail;
			if (!io.read32(io.context, kN100CsbWrite, observedTail)) {
				fReport.diagnosticError = TailRead;
			} else if (!Check(io)) {
				fReport.diagnosticError = fReport.error;
			} else {
				fReport.diagnosticTail = observedTail;
				if (observedTail != fReport.tail)
					fReport.diagnosticError = DiagnosticTailChanged;
			}
		}
		return Fail(UnexpectedTail);
	}
	Report fReport;
	IntelN100ContextStatus fEvents;
};
#endif
