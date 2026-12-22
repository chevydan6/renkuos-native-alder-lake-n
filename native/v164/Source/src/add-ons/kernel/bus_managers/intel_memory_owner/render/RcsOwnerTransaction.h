// SPDX-License-Identifier: MIT
#ifndef NATIVE_GPU_RCS_OWNER_TRANSACTION_H
#define NATIVE_GPU_RCS_OWNER_TRANSACTION_H

#include "../IntelN100ClientVm.h"
#include "../IntelN100CsbReader.h"
#include "../IntelN100Gen12TlbInvalidate.h"

#include <new>

#include "RcsEngine.h"
#include "RcsRetireBatch.h"

namespace NativeGpu {

// Synchronous owner-side retirement sequence for one isolated RCS request.
// The caller serializes this object and owns forcewake/device/backing lifetime
// for the entire call. Successful CPU observations do not independently
// establish that the underlying hardware semantics are correct.
class RcsOwnerTransaction {
public:
	enum Stage {
		Idle,
		Publishing,
		WaitingForSwitchAway,
		VerifyingCookie,
		VerifyingIdle,
		InvalidatingTlb,
		RetiringRoot,
		ReleasingRoot,
		Complete,
		FailedSafe,
		ReleasePending,
		Faulted
	};

	enum Error {
		None,
		InvalidInput,
		AlreadyRun,
		RootPublicationBeginFailed,
		PublishFailedBeforeStore,
		PublishAmbiguous,
		RootPublishConfirmFailed,
		CsbFailed,
		SwitchAwayMissing,
		CookieVisibilityFailed,
		CookieReadFailed,
		CookieMismatch,
		EngineNotIdleAndErrorClear,
		OutputWritebackFailed,
		TlbInvalidationFailed,
		RootRetirementFailed,
		RootReleaseFailed
	};

	enum Outcome {
		NoOutcome,
		Completed,
		SafePreStoreAbort,
		ResetRecovered,
		RetainedFault
	};

	// Both multi-draw uploads and ordinary output draws can still be
	// executing after 20 ms, including the first draw after a cold bootstrap
	// (ColdDeadline reserves its window). Keep setup on the short wait.
	static bool
	ExtendedCsbWait(bool coldBootstrap, bool setupOnly, bool outputDraw,
		bool upload)
	{
		(void)coldBootstrap;
		return !setupOnly && (outputDraw || upload);
	}

	// An extended wait gets the whole owner window except 30 ms for the
	// retirement work after it, when at least 70 ms remain. The cutoff limits
	// polling even when publication takes longer than expected. Otherwise
	// retain the original 20 ms client wait and owner failure path.
	static uint64_t
	ClientCsbBudget(bool extendedWait, uint64_t now, uint64_t ownerDeadline,
		uint64_t& cutoff)
	{
		cutoff = UINT64_MAX;
		if (!extendedWait || now >= ownerDeadline || ownerDeadline - now < 70000)
			return 20000;
		cutoff = ownerDeadline - 30000;
		const uint64_t budget = cutoff - now;
		return budget < 250000 ? budget : 250000;
	}

	struct Request {
		uint64_t generation;
		uint32_t clientTag;
		uint32_t retirementTag;
		uint32_t initialCsbTail;
		uint32_t initialAwayTag;
		uint64_t csbBudgetUs;
		uint32_t csbPollLimit;
		uint64_t clientDescriptor;
		uint64_t retirementDescriptor;
		uint64_t cookieGpuAddress;
		uint32_t nonce;
		uint32_t sequence;
		uint32_t tlbPollLimit;
		bool applyOaWorkaround;
	};

	struct EvidenceIO {
		void* context;
		// Mark the sequence's queue faulted and keep all tickets/backings. A false
		// publicationAccepted means the ELSQ result is ambiguous; true means a
		// later retirement proof failed after accepted publication.
		void (*faultAndRetain)(void*, uint32_t sequence, bool publicationAccepted);
		// Verify the full 12-byte span is a writable kernel-owner binding in this
		// root, then perform the required acquire/visibility barrier. The client
		// VM range resolver intentionally excludes kernel-owned bindings.
		bool (*acquireCookie)(void*);
		bool (*readCookie)(void*, uint64_t, uint32_t&, uint32_t&, uint32_t&);
		// Must verify RCS idle and all required EIR/ESR/fault state is clear.
		bool (*engineIdleAndErrorClear)(void*);
		// Optional app-visible output copyback, performed only after switch-away,
		// cookie verification and idle/error proof, while the same root is still
		// published. Failure faults and retains the root and every mapping.
		bool (*writebackOutput)(void*);
		// Optional bounded telemetry hooks. These run only after the corresponding
		// proof succeeds; callers must not use them to authorize resource release.
		void (*completed)(void*);
		void (*rootReleased)(void*);
	};

	// Valid until reset, while the caller holds the original engine and root.
	struct DeadlineObservation {
		const IntelN100CsbReader::Report* csb;
		bool prefixMatched;
		IntelN100CsbReader::ProgressSample completion;
	};

	struct Report {
		Stage stage;
		Error error;
		Outcome outcome;
		bool publicationAttempted;
		bool published;
		bool clientActivated;
		bool clientSwitchedAway;
		bool cookieMatched;
		bool engineIdleAndErrorClear;
		bool outputWritten;
		bool tlbInvalidated;
		bool rootRetired;
		bool rootReleased;
		bool resourcesRetained;
		bool deadlineObservationAttempted;
		uint32_t retirementTag;
		IntelN100CsbReader::Report csb;
	};

	RcsOwnerTransaction()
		: fReport(), fCsbReader(), fCompletedEngine(NULL),
		  fCompletedEngineEpoch(0), fRearmConsumed(false),
		  fRootVm(NULL), fRootLease(0),
		  fFaultContext(NULL), fFaultAndRetain(NULL), fFaultSequence(0),
		  fReleaseAllowed(false), fCompleteAfterRelease(false)
	{
	}

	RcsOwnerTransaction(const RcsOwnerTransaction&) = delete;
	RcsOwnerTransaction& operator=(const RcsOwnerTransaction&) = delete;

	const Report& LastReport() const { return fReport; }

	// The shared RCS engine may be rearmed for another queue request only after
	// this transaction completed every proof and released its root lease. This
	// predicate is the caller's gate before RcsEngine::Rearm(); it intentionally
	// rejects a merely published engine or any failed/retained transaction.
	bool CanRearmEngineForNext(const RcsEngine& engine) const
	{
		return !fRearmConsumed && fCompletedEngine == &engine
			&& fCompletedEngineEpoch != 0
			&& fCompletedEngineEpoch == engine.PublicationEpoch()
			&& fReport.stage == Complete
			&& fReport.publicationAttempted && fReport.published
			&& fReport.clientActivated && fReport.clientSwitchedAway
			&& fReport.cookieMatched && fReport.engineIdleAndErrorClear
			&& fReport.tlbInvalidated && fReport.rootRetired
			&& fReport.rootReleased && !fReport.resourcesRetained
			&& fReport.csb.events.accepted == 3
			&& fReport.csb.events.state == IntelN100ContextStatus::SwitchedAway
			&& engine.LastReport().stage == RcsEngine::Published
			&& engine.LastReport().loadAttempted != 0;
	}

	bool RearmEngineForNext(RcsEngine& engine, const RcsEngine::IO& engineIo,
		uint64_t deadline)
	{
		if (!CanRearmEngineForNext(engine)
			|| !engine.Rearm(engineIo, deadline))
			return false;
		fRearmConsumed = true;
		return true;
	}

	bool ResetAfterRearm(const RcsEngine& engine)
	{
		if (!fRearmConsumed || fCompletedEngine == NULL
			|| fCompletedEngineEpoch != engine.PublicationEpoch()
			|| engine.LastReport().stage != RcsEngine::Initialized)
			return false;
		fReport = {};
		fCsbReader.~IntelN100CsbReader();
		new (&fCsbReader) IntelN100CsbReader;
		fCompletedEngine = NULL;
		fCompletedEngineEpoch = 0;
		fRearmConsumed = false;
		fRootVm = NULL;
		fRootLease = 0;
		fFaultContext = NULL;
		fFaultAndRetain = NULL;
		fFaultSequence = 0;
		fReleaseAllowed = false;
		fCompleteAfterRelease = false;
		return true;
	}

	// Recover only a transaction whose root was released after a failed
	// publication with zero stores. The caller supplies the owner-side proof
	// that the prior retire context remains the active, idle context; engine
	// recovery independently rechecks the live safe/DMA/owner adapter.
	bool RecoverSafePreStoreAbort(RcsEngine& engine,
		const RcsEngine::IO& engineIo, uint64_t deadline,
		bool priorContextProvenSafe)
	{
		if (!priorContextProvenSafe || fReport.stage != FailedSafe
			|| fReport.error != PublishFailedBeforeStore
			|| !fReport.publicationAttempted || fReport.published
			|| !fReport.rootReleased || fReport.resourcesRetained
			|| fRootVm != NULL || fRootLease != 0
			|| fCompletedEngine != &engine
			|| !engine.RecoverAfterPreStoreFailure(engineIo, deadline))
			return false;
		ClearForRecovery(SafePreStoreAbort);
		return true;
	}

	// A verified reset/quiescence proof is the only path that can release a
	// root retained by a post-publication failure and reinitialize this
	// transaction ledger. This does not itself prove hardware reset; callers
	// must invoke it only after their trusted reset sequence succeeds.
	bool RecoverAfterReset(bool resetQuiescenceProven)
	{
		if (!resetQuiescenceProven)
			return false;
		if (fRootVm != NULL) {
			const IntelN100ClientVm::RootState state =
				fRootVm->RootStateFor(fRootLease);
			if (state == IntelN100ClientVm::RootPublicationAttempted
				|| state == IntelN100ClientVm::RootPublished) {
				if (!fRootVm->ConfirmRootRetired(fRootLease))
					return false;
			} else if (state != IntelN100ClientVm::RootRetired
				&& state != IntelN100ClientVm::RootLeaseAcquired) {
				return false;
			}
			fReleaseAllowed = true;
			fCompleteAfterRelease = false;
			if (!ReleaseRoot())
				return false;
		} else if (fReport.resourcesRetained) {
			return false;
		}
		ClearForRecovery(ResetRecovered);
		return true;
	}

	// Publish client then owner-retire descriptors; accept only the matching
	// CSB activation and retire-context promotion; verify the owner cookie,
	// idle/error state, and RCS TLB invalidation; only then retire and release
	// the VM root lease. Any post-store proof failure faults this transaction and
	// deliberately leaves the root lease held for external reset/recovery.
	bool Run(IntelN100ClientVm& vm, uint64_t rootLease, RcsEngine& engine,
		const RcsEngine::IO& engineIo, const IntelN100CsbReader::Io& csbIo,
		const EvidenceIO& evidenceIo, const IntelN100Gen12TlbInvalidate::Io& tlbIo,
		const Request& request, bool (*confirmRetired)(void*, const Report&) = NULL,
		uint64_t csbCutoff = UINT64_MAX)
	{
		if (fReport.stage != Idle) {
			return false;
		}
		if (!Validate(vm, rootLease, engine, engineIo, csbIo, evidenceIo,
				tlbIo, request)) {
			fReport.error = InvalidInput;
			fReport.stage = FailedSafe;
			// A valid but unused acquired lease can be dropped because validation
			// failed before any root-publication transition or hardware store.
			if (rootLease != 0 && vm.RootStateFor(rootLease)
					== IntelN100ClientVm::RootLeaseAcquired) {
				fRootVm = &vm;
				fRootLease = rootLease;
				fReleaseAllowed = true;
				fCompleteAfterRelease = false;
				ReleaseRoot();
			}
			return false;
		}
		fFaultContext = evidenceIo.context;
		fFaultAndRetain = evidenceIo.faultAndRetain;
		fFaultSequence = request.sequence;
		fCompletedEngine = &engine;

		if (!vm.BeginRootPublication(rootLease)) {
			fReport.error = RootPublicationBeginFailed;
			fReport.stage = FailedSafe;
			return false;
		}
		fRootVm = &vm;
		fRootLease = rootLease;
		fReport.publicationAttempted = true;
		fReport.resourcesRetained = true;
		fReport.stage = Publishing;

		const uint32_t writesBeforePublish = engine.LastReport().writes;
		if (!engine.Publish(engineIo, request.clientDescriptor,
				request.retirementDescriptor)) {
			// engineTouched includes initialization stores and is cumulative;
			// writes tells whether this publication reached its first store.
			if (engine.LastReport().writes != writesBeforePublish)
				return Fault(PublishAmbiguous);
			if (!vm.CancelRootPublication(rootLease))
				return Fault(PublishAmbiguous);
			return ReleaseAfterSafeFailure(PublishFailedBeforeStore);
		}
		fReport.published = true;
		if (!vm.ConfirmRootPublished(rootLease))
			return Fault(RootPublishConfirmFailed);

		fReport.stage = WaitingForSwitchAway;
		fReport.retirementTag = request.retirementTag;
		const bool csbObserved = fCsbReader.Run(csbIo, request.generation,
			request.clientTag, request.csbBudgetUs, request.csbPollLimit,
			request.initialCsbTail, 0, request.retirementTag,
			request.initialAwayTag, csbCutoff);
		fReport.csb = fCsbReader.LastReport();
		fReport.clientActivated = fReport.csb.events.accepted >= 1;
		fReport.clientSwitchedAway = fReport.csb.events.accepted >= 2;
		if (!csbObserved)
			return Fault(CsbFailed);
		if (!fReport.clientActivated || !fReport.clientSwitchedAway
			|| fReport.csb.events.accepted != 3
			|| fReport.csb.events.state != IntelN100ContextStatus::SwitchedAway
			|| fReport.csb.events.generation != request.generation
			|| fReport.csb.events.tag != request.clientTag)
			return Fault(SwitchAwayMissing);

		fReport.stage = VerifyingCookie;
		if (!evidenceIo.acquireCookie(evidenceIo.context))
			return Fault(CookieVisibilityFailed);
		uint32_t nonce = 0;
		uint32_t complement = 0;
		uint32_t sequence = 0;
		if (!evidenceIo.readCookie(evidenceIo.context,
				request.cookieGpuAddress, nonce, complement, sequence))
			return Fault(CookieReadFailed);
		if (nonce != request.nonce || complement != ~request.nonce
			|| sequence != request.sequence)
			return Fault(CookieMismatch);
		fReport.cookieMatched = true;

		fReport.stage = VerifyingIdle;
		if (!evidenceIo.engineIdleAndErrorClear(evidenceIo.context))
			return Fault(EngineNotIdleAndErrorClear);
		fReport.engineIdleAndErrorClear = true;
		if (evidenceIo.writebackOutput != NULL) {
			if (!evidenceIo.writebackOutput(evidenceIo.context))
				return Fault(OutputWritebackFailed);
			fReport.outputWritten = true;
		}

		fReport.stage = InvalidatingTlb;
		if (IntelN100Gen12TlbInvalidate::Run(tlbIo,
				IntelN100Gen12TlbInvalidate::kRenderRegister,
				request.applyOaWorkaround, request.tlbPollLimit)
			!= IntelN100Gen12TlbInvalidate::Success)
			return Fault(TlbInvalidationFailed);
		fReport.tlbInvalidated = true;

		fReport.stage = RetiringRoot;
		if (!vm.ConfirmRootRetired(rootLease))
			return Fault(RootRetirementFailed);
		fReport.rootRetired = true;
		// A transfer retains its writeback record through retirement. Unlike
		// telemetry, failure to match this record must retain the root.
		if (confirmRetired != NULL && !confirmRetired(evidenceIo.context, fReport))
			return Fault(RootRetirementFailed);
		fReleaseAllowed = true;
		fCompleteAfterRelease = true;
		if (evidenceIo.completed != NULL)
			evidenceIo.completed(evidenceIo.context);
		if (!ReleaseRoot())
			return false;
		if (evidenceIo.rootReleased != NULL)
			evidenceIo.rootReleased(evidenceIo.context);
		return true;
	}

	// A failed root release is retryable because all retirement proofs already
	// succeeded. No proof callback is rerun and no new hardware operation occurs.
	bool RetryRootRelease()
	{
		if (fReport.stage != ReleasePending || !fReleaseAllowed
			|| fRootVm == NULL || fRootLease == 0)
			return false;
		return ReleaseRoot();
	}

	void ObserveAfterDeadline(const IntelN100CsbReader::Io& io,
		uint64_t ownerDeadline, DeadlineObservation& late)
	{
		late = {};
		const auto& original = fReport.csb;
		if (fReport.stage != Faulted || fReport.error != CsbFailed
			|| !fReport.published || !fReport.resourcesRetained
			|| fReport.deadlineObservationAttempted
			|| original.error != IntelN100CsbReader::Deadline
			|| ownerDeadline <= original.previous || io.now == NULL
			|| fRootVm == NULL || fRootVm->RootStateFor(fRootLease)
				!= IntelN100ClientVm::RootPublished)
			return;

		// Keep the render owner's existing 10 ms forcewake work margin.
		const uint64_t kOwnerMarginUs = 10000;
		const uint64_t kWindowUs = 50000;
		if (ownerDeadline - original.previous <= kOwnerMarginUs)
			return;
		const uint64_t limit = ownerDeadline - kOwnerMarginUs;
		const uint64_t cutoff = limit - original.deadline > kWindowUs
			? original.deadline + kWindowUs : limit;
		const uint64_t now = io.now(io.context);
		if (now < original.previous || now >= cutoff)
			return;

		// The failed report is in the transaction ledger. Reuse reader storage
		// to avoid putting a second progress sample array on the kernel stack.
		fReport.deadlineObservationAttempted = true;
		fCsbReader.~IntelN100CsbReader();
		new (&fCsbReader) IntelN100CsbReader;
		const bool complete = fCsbReader.Run(io, original.events.generation,
			original.events.tag, kWindowUs, 256, original.initialTail, 0,
			fReport.retirementTag, original.events.initialAwayTag, cutoff);
		const auto& csb = fCsbReader.LastReport();
		late.csb = &csb;
		late.prefixMatched = csb.events.accepted >= original.events.accepted
			&& memcmp(csb.events.raw, original.events.raw,
				original.events.accepted * sizeof(original.events.raw[0])) == 0;
		if (!complete || !late.prefixMatched || io.sampleProgress == NULL
			|| !io.safe(io.context))
			return;
		const uint64_t begin = io.now(io.context);
		if (begin < csb.previous || begin >= cutoff)
			return;
		late.completion.csbTail = csb.tail;
		late.completion.acceptedEvents = csb.events.accepted;
		io.sampleProgress(io.sampleContext != NULL ? io.sampleContext : io.context,
			late.completion);
		const uint64_t sampled = io.now(io.context);
		const bool safe = sampled >= begin && sampled < cutoff && io.safe(io.context);
		const uint64_t end = io.now(io.context);
		if (!safe || end < sampled || end >= cutoff)
			late.completion = {};
	}

private:
	static bool Validate(const IntelN100ClientVm& vm, uint64_t rootLease,
		const RcsEngine& engine, const RcsEngine::IO& engineIo,
		const IntelN100CsbReader::Io& csbIo, const EvidenceIO& evidenceIo,
		const IntelN100Gen12TlbInvalidate::Io& tlbIo, const Request& request)
	{
		if (rootLease == 0 || vm.RootStateFor(rootLease)
				!= IntelN100ClientVm::RootLeaseAcquired
			|| engine.LastReport().stage != RcsEngine::Initialized
			|| engineIo.now == NULL || engineIo.safe == NULL
			|| engineIo.read == NULL || engineIo.write == NULL
			|| engineIo.visible == NULL
			|| csbIo.now == NULL || csbIo.safe == NULL
			|| csbIo.read32 == NULL || csbIo.read64 == NULL
			|| csbIo.acquire == NULL || csbIo.relax == NULL
			|| evidenceIo.acquireCookie == NULL || evidenceIo.readCookie == NULL
			|| evidenceIo.faultAndRetain == NULL
			|| evidenceIo.engineIdleAndErrorClear == NULL
			|| tlbIo.safe == NULL || tlbIo.read == NULL || tlbIo.write == NULL
			|| tlbIo.pause == NULL || request.generation == 0
			|| request.clientTag == 0 || request.clientTag >= 0x7ff
			|| request.retirementTag == 0 || request.retirementTag >= 0x7ff
			|| request.clientTag == request.retirementTag
			|| request.initialCsbTail >= kN100CsbEntries
			|| (request.initialAwayTag != 0x7ff
				&& request.initialAwayTag >= 0x7ff)
			|| request.csbBudgetUs == 0 || request.csbBudgetUs > 250000
			|| request.csbPollLimit == 0 || request.csbPollLimit > 65536
			|| request.sequence == 0 || request.tlbPollLimit == 0
			|| request.tlbPollLimit > IntelN100Gen12TlbInvalidate::kMaximumPolls
			|| (request.cookieGpuAddress & (sizeof(uint32_t) - 1)) != 0
			|| request.cookieGpuAddress >= RcsRetireBatch::kPpgttAddressLimit
			|| request.cookieGpuAddress > RcsRetireBatch::kPpgttAddressLimit
				- RcsRetireBatch::kStoreCount * sizeof(uint32_t))
			return false;

		uint64_t expectedClient = 0;
		uint64_t expectedRetirement = 0;
		return intel_n100_rcs_descriptor(0x46d18086, 0,
			request.clientDescriptor & UINT64_C(0xfffff000),
			request.clientTag, &expectedClient)
			&& expectedClient == request.clientDescriptor
			&& intel_n100_rcs_descriptor(0x46d18086, 0,
				request.retirementDescriptor & UINT64_C(0xfffff000),
				request.retirementTag, &expectedRetirement)
			&& expectedRetirement == request.retirementDescriptor
			&& (request.clientDescriptor & UINT64_C(0xfffff000))
				!= (request.retirementDescriptor & UINT64_C(0xfffff000));
	}

	bool Fault(Error error)
	{
		fReport.error = error;
		fReport.stage = Faulted;
		fReport.outcome = RetainedFault;
		fReport.resourcesRetained = true;
		// The callback is required by Validate and is the queue's durable
		// retention/fault transition; this report also blocks helper reuse.
		if (fRootVm != NULL)
			fFaultAndRetain(fFaultContext, fFaultSequence, fReport.published);
		return false;
	}

	bool ReleaseAfterSafeFailure(Error error)
	{
		fReport.error = error;
		fReleaseAllowed = true;
		fCompleteAfterRelease = false;
		ReleaseRoot();
		return false;
	}

	bool ReleaseRoot()
	{
		fReport.stage = ReleasingRoot;
		if (!fRootVm->ReleaseRoot(fRootLease, true)) {
			fReport.error = RootReleaseFailed;
			fReport.stage = ReleasePending;
			fReport.resourcesRetained = true;
			return false;
		}
		fReport.rootReleased = true;
		fReport.resourcesRetained = false;
		if (fCompleteAfterRelease)
			fCompletedEngineEpoch = fCompletedEngine->PublicationEpoch();
		if (fCompleteAfterRelease)
			fReport.outcome = Completed;
		fRootVm = NULL;
		fRootLease = 0;
		fReport.stage = fCompleteAfterRelease ? Complete : FailedSafe;
		return true;
	}

	void ClearForRecovery(Outcome outcome)
	{
		fReport = {};
		fReport.outcome = outcome;
		fCsbReader.~IntelN100CsbReader();
		new (&fCsbReader) IntelN100CsbReader;
		fCompletedEngine = NULL;
		fCompletedEngineEpoch = 0;
		fRearmConsumed = false;
		fRootVm = NULL;
		fRootLease = 0;
		fFaultContext = NULL;
		fFaultAndRetain = NULL;
		fFaultSequence = 0;
		fReleaseAllowed = false;
		fCompleteAfterRelease = false;
	}

	Report fReport;
	IntelN100CsbReader fCsbReader;
	const RcsEngine* fCompletedEngine;
	uint64_t fCompletedEngineEpoch;
	bool fRearmConsumed;
	IntelN100ClientVm* fRootVm;
	uint64_t fRootLease;
	void* fFaultContext;
	void (*fFaultAndRetain)(void*, uint32_t, bool);
	uint32_t fFaultSequence;
	bool fReleaseAllowed;
	bool fCompleteAfterRelease;
};

} // namespace NativeGpu

#endif // NATIVE_GPU_RCS_OWNER_TRANSACTION_H
