// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>

#include <IntelN100ClientVm.h>
#include <IntelN100Gen12Geometry.h>
#include <render/RcsOwnerTransaction.h>
#include "intel_n100_fake_rcs_owner.h"

struct FakeVmBackend {
	alignas(4096) uint64_t tables[16][512];
	bool tableUsed[16];
	alignas(4096) uint8_t backing[4096];
	bool pinned;

	FakeVmBackend() : tables(), tableUsed(), backing(), pinned(false) {}
	static bool Retain(void*) { return true; }
	static void Release(void*) {}
	static bool AllocateTable(void* context, IntelN100PpgttVm::Page& page)
	{
		FakeVmBackend& backend = *(FakeVmBackend*)context;
		for (unsigned i = 0; i < 16; ++i) {
			if (backend.tableUsed[i])
				continue;
			backend.tableUsed[i] = true;
			page = {i + 1, backend.tables[i], UINT64_C(0x1000000) + i * 4096};
			return true;
		}
		return false;
	}
	static bool FreeTable(void* context, uint64_t token)
	{
		FakeVmBackend& backend = *(FakeVmBackend*)context;
		if (token == 0 || token > 16 || !backend.tableUsed[token - 1])
			return false;
		backend.tableUsed[token - 1] = false;
		return true;
	}
	static bool Pin(void* context, void* address, uint64_t& physical)
	{
		FakeVmBackend& backend = *(FakeVmBackend*)context;
		if (address != backend.backing || backend.pinned)
			return false;
		backend.pinned = true;
		physical = UINT64_C(0x40000000);
		return true;
	}
	static bool Unpin(void* context, void* address, uint64_t physical, bool)
	{
		FakeVmBackend& backend = *(FakeVmBackend*)context;
		if (address != backend.backing || physical != UINT64_C(0x40000000)
			|| !backend.pinned)
			return false;
		backend.pinned = false;
		return true;
	}
	static bool ValidatePage(void*, uint64_t physical)
	{
		return intel_n100_ppgtt_page(physical);
	}
	IntelN100ClientVm::Backend Backend()
	{
		return {this, Retain, Release, AllocateTable, FreeTable, Pin, Unpin,
			this, ValidatePage};
	}
};


using namespace TestRcs;

struct Fixture : Model {
	FakeVmBackend vmBackend;
	IntelN100ClientVm vm;
	uint64_t lease;
	uint64_t root;

	Fixture(FailureMode mode)
		: Model(), vmBackend(), vm(), lease(0), root(0)
	{
		assert(vm.Initialize(vmBackend.Backend(), IntelN100DirectoryUncached));
		assert(vm.Bind(1, vmBackend.backing, 0x100000, 4096, 3, true));
		assert(vm.AcquireRoot(root, lease));
		Initialize(vm, lease, mode);
	}

	void Cleanup()
	{
		if (vm.RootLeaseCount() != 0) {
			IntelN100ClientVm::RootState state = vm.RootStateFor(lease);
			if (state == IntelN100ClientVm::RootPublicationAttempted
				|| state == IntelN100ClientVm::RootPublished)
				assert(vm.ConfirmRootRetired(lease)); // Simulated external reset proof.
			assert(vm.ReleaseRoot(lease, true));
		}
		assert(vm.Unbind(1, false));
		assert(vm.Release());
	}
};

static bool
Run(Fixture& fixture)
{
	return fixture.transaction.Run(fixture.vm, fixture.lease, fixture.engine,
		fixture.engineIo, fixture.csbIo, fixture.evidenceIo, fixture.tlbIo,
		fixture.request);
}

static void
TestRetiresOnlyAfterAllEvidenceInOrder()
{
	Fixture fixture(NoFailure);
	assert(Run(fixture));
	const NativeGpu::RcsOwnerTransaction::Report& report
		= fixture.transaction.LastReport();
	assert(report.stage == NativeGpu::RcsOwnerTransaction::Complete);
	assert(fixture.transaction.CanRearmEngineForNext(fixture.engine));
	assert(report.publicationAttempted && report.published
		&& report.clientActivated && report.clientSwitchedAway
		&& report.cookieMatched && report.engineIdleAndErrorClear
		&& report.tlbInvalidated && report.rootRetired && report.rootReleased);
	assert(!report.resourcesRetained && fixture.vm.RootLeaseCount() == 0);
	assert(report.outputWritten && fixture.fake.outputWritten);
	const unsigned expected[] = {kPublished, kActivation, kRetire,
		kCookieAcquire, kCookieRead, kIdle, kTlb, kCompleted, kReleased};
	assert(fixture.fake.timelineCount == sizeof(expected) / sizeof(expected[0]));
	for (unsigned i = 0; i < fixture.fake.timelineCount; ++i)
		assert(fixture.fake.timeline[i] == expected[i]);
	fixture.Cleanup();
}

static void
TestTransferRetirementGate()
{
	using Transaction = NativeGpu::RcsOwnerTransaction;
	for (int mode = 0; mode < 2; mode++) {
		const bool accept = mode != 0;
		Fixture fixture(NoFailure);
		fixture.fake.acceptTransferRetirement = accept;
		auto gate = [](void* context, const Transaction::Report& report) {
			auto& io = *static_cast<FakeOwnerIo*>(context);
			assert(report.stage == Transaction::RetiringRoot);
			assert(report.outputWritten && report.tlbInvalidated && report.rootRetired);
			assert(!report.rootReleased && report.resourcesRetained);
			assert(io.vm->RootStateFor(io.lease) == IntelN100ClientVm::RootRetired);
			assert(io.timeline[io.timelineCount - 1] == kTlb);
			return io.acceptTransferRetirement;
		};
		assert(fixture.transaction.Run(fixture.vm, fixture.lease, fixture.engine,
			fixture.engineIo, fixture.csbIo, fixture.evidenceIo, fixture.tlbIo,
			fixture.request, gate) == accept);
		const auto& report = fixture.transaction.LastReport();
		assert(report.rootReleased == accept && report.resourcesRetained != accept);
		if (!accept) {
			assert(fixture.fake.faultMarked && fixture.fake.faultPublicationAccepted);
			assert(report.error == Transaction::RootRetirementFailed);
			assert(fixture.fake.timeline[fixture.fake.timelineCount - 1] == kTlb);
			assert(!fixture.transaction.RecoverAfterReset(false));
			assert(fixture.vm.RootLeaseCount() == 1);
			assert(fixture.transaction.RecoverAfterReset(true));
		}
		assert(fixture.vm.RootLeaseCount() == 0);
		fixture.Cleanup();
	}
}

static void
TestWritebackFailureRetainsPublishedRoot()
{
	Fixture fixture(OutputWritebackUnavailable);
	assert(!Run(fixture));
	const NativeGpu::RcsOwnerTransaction::Report& report
		= fixture.transaction.LastReport();
	assert(report.stage == NativeGpu::RcsOwnerTransaction::Faulted);
	assert(report.error == NativeGpu::RcsOwnerTransaction::OutputWritebackFailed);
	assert(report.engineIdleAndErrorClear && !report.outputWritten);
	for (unsigned i = 0; i < fixture.fake.timelineCount; ++i)
		assert(fixture.fake.timeline[i] != kCompleted && fixture.fake.timeline[i] != kReleased);
	assert(report.resourcesRetained && !report.rootRetired && !report.rootReleased);
	assert(fixture.vm.RootStateFor(fixture.lease)
		== IntelN100ClientVm::RootPublished);
	assert(fixture.fake.faultMarked && fixture.fake.faultPublicationAccepted);
	fixture.Cleanup();
}

static void
TestSetupTransactionRetiresWithoutApplicationWriteback()
{
	Fixture fixture(NoFailure);
	fixture.evidenceIo.writebackOutput = NULL;
	assert(Run(fixture));
	const NativeGpu::RcsOwnerTransaction::Report& report
		= fixture.transaction.LastReport();
	assert(report.stage == NativeGpu::RcsOwnerTransaction::Complete);
	assert(report.clientActivated && report.clientSwitchedAway
		&& report.cookieMatched && report.engineIdleAndErrorClear
		&& report.tlbInvalidated && report.rootRetired && report.rootReleased);
	assert(!report.outputWritten && !fixture.fake.outputWritten
		&& !report.resourcesRetained);
	fixture.Cleanup();
}

static void
TestMissingOrMismatchedProofRetainsRootAndFaults()
{
	const FailureMode failures[] = {NoActivation, WrongRetireTag,
		NoRetireTransition, NoRetireToIdle, CookieVisibilityUnavailable,
		CookieReadUnavailable,
		WrongCookie, EngineNotIdle, TlbNeverCompletes, AmbiguousPublish};
	for (size_t i = 0; i < sizeof(failures) / sizeof(failures[0]); ++i) {
		Fixture fixture(failures[i]);
		assert(!Run(fixture));
		const NativeGpu::RcsOwnerTransaction::Report& report
			= fixture.transaction.LastReport();
		assert(report.stage == NativeGpu::RcsOwnerTransaction::Faulted);
		assert(!fixture.transaction.CanRearmEngineForNext(fixture.engine));
		assert(report.resourcesRetained && !report.rootReleased);
		assert(fixture.fake.faultMarked);
		assert(fixture.fake.faultSequence == fixture.request.sequence);
		assert(fixture.fake.faultPublicationAccepted == report.published);
		assert(fixture.vm.RootLeaseCount() == 1);
		assert(fixture.vm.RootStateFor(fixture.lease)
			!= IntelN100ClientVm::RootRetired);
		fixture.Cleanup();
	}
}

static void
SampleAfterDeadline(void* context, IntelN100CsbReader::ProgressSample& sample)
{
	FakeOwnerIo& io = *(FakeOwnerIo*)context;
	assert(io.faultMarked);
	sample.cookieSequence = io.cookieSequence;
	sample.validMask = IntelN100CsbReader::ProgressSample::kCookieValid;
	if (io.expireDuringCompletionSample && sample.acceptedEvents == 3)
		io.clock += 50000;
}

static void
TestDeadlineObservationRetainsOriginalFault()
{
	using Transaction = NativeGpu::RcsOwnerTransaction;
	enum Scenario { LateCompletion, Stalled, ChangedPrefix, NoMargin,
		SampleExpired, PollLimit };
	const Scenario scenarios[] = {LateCompletion, Stalled, ChangedPrefix,
		NoMargin, SampleExpired, PollLimit};
	for (Scenario scenario : scenarios) {
		Fixture fixture(NoRetireTransition);
		fixture.fake.completeAfterFault = scenario != Stalled && scenario != PollLimit;
		fixture.fake.expireDuringCompletionSample = scenario == SampleExpired;
		fixture.request.csbPollLimit = 128;
		assert(!Run(fixture));
		const auto& report = fixture.transaction.LastReport();
		assert(report.csb.error == IntelN100CsbReader::Deadline
			&& report.csb.events.accepted == 1);
		assert(fixture.fake.faultMarked);
		const uint32_t originalWrites = fixture.fake.writes;
		const uint64_t originalDeadline = report.csb.deadline;
		const uint64_t ownerDeadline = scenario == NoMargin
			? originalDeadline + 10000 : originalDeadline + (scenario == PollLimit ? 100000 : 10400);
		if (scenario == ChangedPrefix) {
			// Change an uninterpreted bit in the already accepted entry.
			fixture.fake.events[1] ^= UINT64_C(1) << 1;
		}
		fixture.csbIo.sampleProgress = SampleAfterDeadline;
		Transaction::DeadlineObservation late = {};
		fixture.transaction.ObserveAfterDeadline(fixture.csbIo,
			ownerDeadline, late);
		assert((late.csb != NULL) == (scenario != NoMargin));
		if (late.csb != NULL) {
			assert(late.csb->events.accepted == ((scenario == Stalled || scenario == PollLimit) ? 1u : 3u));
			assert(late.csb->error == (scenario == Stalled
				? IntelN100CsbReader::Deadline : (scenario == PollLimit
					? IntelN100CsbReader::PollLimit : IntelN100CsbReader::None)));
			assert(late.prefixMatched == (scenario != ChangedPrefix));
			assert((late.completion.validMask != 0) == (scenario == LateCompletion));
			assert(late.csb->deadline == (scenario == PollLimit
				? originalDeadline + 50000 : ownerDeadline - 10000));
			assert(late.csb->progressSampleCount > 0);
			Transaction::DeadlineObservation again = {};
			fixture.transaction.ObserveAfterDeadline(fixture.csbIo,
				ownerDeadline, again);
			assert(again.csb == NULL);
		}
		assert(report.csb.error == IntelN100CsbReader::Deadline
			&& report.csb.events.accepted == 1 && report.csb.deadline == originalDeadline);
		assert(report.error == Transaction::CsbFailed && report.stage == Transaction::Faulted
			&& report.resourcesRetained && !report.clientSwitchedAway && !report.cookieMatched
			&& !report.outputWritten && !fixture.fake.outputWritten && !report.tlbInvalidated);
		assert(fixture.fake.writes == originalWrites);
		assert(!fixture.transaction.CanRearmEngineForNext(fixture.engine));
		assert(fixture.vm.RootStateFor(fixture.lease) == IntelN100ClientVm::RootPublished);
		fixture.Cleanup();
	}
}

static void
TestFailureBeforeAnyPublicationStoreCancelsAndReleasesRoot()
{
	Fixture fixture(PreStorePublishFailure);
	assert(!Run(fixture));
	const NativeGpu::RcsOwnerTransaction::Report& report
		= fixture.transaction.LastReport();
	assert(report.stage == NativeGpu::RcsOwnerTransaction::FailedSafe);
	assert(report.error == NativeGpu::RcsOwnerTransaction::PublishFailedBeforeStore);
	assert(report.publicationAttempted && !report.published
		&& report.rootReleased && !report.resourcesRetained);
	assert(!fixture.fake.faultMarked && fixture.vm.RootLeaseCount() == 0);
	fixture.Cleanup();
}

static void
TestSafePreStoreAbortCanRecoverOnlyWithPriorContextProof()
{
	Fixture fixture(PreStorePublishFailure);
	assert(!Run(fixture));
	assert(!fixture.transaction.RecoverSafePreStoreAbort(fixture.engine,
		fixture.engineIo, 100000, false));
	assert(fixture.transaction.LastReport().stage
		== NativeGpu::RcsOwnerTransaction::FailedSafe);
	assert(fixture.engine.LastReport().stage == NativeGpu::RcsEngine::Failed);

	fixture.fake.visible = true;
	assert(fixture.transaction.RecoverSafePreStoreAbort(fixture.engine,
		fixture.engineIo, 100000, true));
	assert(fixture.transaction.LastReport().stage
		== NativeGpu::RcsOwnerTransaction::Idle);
	assert(fixture.transaction.LastReport().outcome
		== NativeGpu::RcsOwnerTransaction::SafePreStoreAbort);
	assert(fixture.engine.LastReport().stage == NativeGpu::RcsEngine::Initialized);
	assert(fixture.vm.RootLeaseCount() == 0);

	uint64_t retryLease = 0;
	assert(fixture.vm.AcquireRoot(fixture.root, retryLease));
	fixture.lease = retryLease;
	fixture.fake.lease = retryLease;
	fixture.fake.tail = 3;
	assert(Run(fixture));
	fixture.Cleanup();
}

static void
TestResetRecoveryReleasesRetainedRootOnlyWithQuiescenceProof()
{
	Fixture fixture(AmbiguousPublish);
	assert(!Run(fixture));
	assert(fixture.vm.RootLeaseCount() == 1);
	assert(!fixture.transaction.RecoverSafePreStoreAbort(fixture.engine,
		fixture.engineIo, 100000, true));
	assert(!fixture.transaction.RecoverAfterReset(false));
	assert(fixture.vm.RootLeaseCount() == 1);
	assert(fixture.transaction.LastReport().stage
		== NativeGpu::RcsOwnerTransaction::Faulted);
	assert(fixture.transaction.RecoverAfterReset(true));
	assert(fixture.vm.RootLeaseCount() == 0);
	assert(fixture.transaction.LastReport().stage
		== NativeGpu::RcsOwnerTransaction::Idle);
	assert(fixture.transaction.LastReport().outcome
		== NativeGpu::RcsOwnerTransaction::ResetRecovered);
	fixture.Cleanup();
}

static void
TestInvalidRequestReleasesUnusedRootWithoutHardwareAccess()
{
	Fixture fixture(NoFailure);
	fixture.request.sequence = 0;
	assert(!Run(fixture));
	const NativeGpu::RcsOwnerTransaction::Report& report
		= fixture.transaction.LastReport();
	assert(report.stage == NativeGpu::RcsOwnerTransaction::FailedSafe);
	assert(report.error == NativeGpu::RcsOwnerTransaction::InvalidInput);
	assert(!report.publicationAttempted && report.rootReleased
		&& !report.resourcesRetained);
	assert(fixture.fake.timelineCount == 0 && !fixture.fake.faultMarked);
	assert(fixture.vm.RootLeaseCount() == 0);
	fixture.Cleanup();
}


static void
TestSecondRequestRequiresCompletePriorTransaction()
{
	Fixture fixture(NoFailure);
	assert(Run(fixture));
	assert(fixture.transaction.CanRearmEngineForNext(fixture.engine));
	assert(fixture.transaction.RearmEngineForNext(fixture.engine,
		fixture.engineIo, 100000));

	uint64_t secondLease = 0;
	assert(fixture.vm.AcquireRoot(fixture.root, secondLease));
	fixture.lease = secondLease;
	fixture.fake.lease = secondLease;
	fixture.fake.failure = NoFailure;
	fixture.fake.tail = 6;
	fixture.fake.cookieNonce = 8;
	fixture.fake.cookieSequence = 20;
	fixture.fake.events[4] = Event(19, 0x7ff, true);
	fixture.fake.events[5] = Event(25, 19, false);
	fixture.fake.events[6] = Event(0x7ff, 25, false);
	NativeGpu::RcsOwnerTransaction::Request secondRequest = {
		13, 19, 25, 3, 0x7ff, 100, 4, 0, 0, 0x8000, 8, 20, 4, false
	};
	assert(intel_n100_rcs_descriptor(0x46d18086, 0, 0x40000, 19,
		&secondRequest.clientDescriptor));
	assert(intel_n100_rcs_descriptor(0x46d18086, 0, 0x50000, 25,
		&secondRequest.retirementDescriptor));
	NativeGpu::RcsOwnerTransaction second;
	const bool secondSucceeded = second.Run(fixture.vm, secondLease, fixture.engine,
		fixture.engineIo, fixture.csbIo, fixture.evidenceIo, fixture.tlbIo,
		secondRequest);
	assert(secondSucceeded);
	assert(second.CanRearmEngineForNext(fixture.engine));
	fixture.lease = secondLease;
	fixture.Cleanup();
}


static void
TestFailedSecondRequestCannotRearmAgain()
{
	Fixture fixture(NoFailure);
	assert(Run(fixture));
	assert(fixture.transaction.RearmEngineForNext(fixture.engine,
		fixture.engineIo, 100000));

	uint64_t secondLease = 0;
	assert(fixture.vm.AcquireRoot(fixture.root, secondLease));
	fixture.lease = secondLease;
	fixture.fake.lease = secondLease;
	fixture.fake.failure = WrongCookie;
	fixture.fake.tail = 6;
	fixture.fake.cookieNonce = 8;
	fixture.fake.cookieSequence = 20;
	fixture.fake.events[4] = Event(19, 0x7ff, true);
	fixture.fake.events[5] = Event(25, 19, false);
	fixture.fake.events[6] = Event(0x7ff, 25, false);
	NativeGpu::RcsOwnerTransaction::Request secondRequest = {
		13, 19, 25, 3, 0x7ff, 100, 4, 0, 0, 0x8000, 8, 20, 4, false
	};
	assert(intel_n100_rcs_descriptor(0x46d18086, 0, 0x40000, 19,
		&secondRequest.clientDescriptor));
	assert(intel_n100_rcs_descriptor(0x46d18086, 0, 0x50000, 25,
		&secondRequest.retirementDescriptor));
	NativeGpu::RcsOwnerTransaction second;
	assert(!second.Run(fixture.vm, secondLease, fixture.engine,
		fixture.engineIo, fixture.csbIo, fixture.evidenceIo, fixture.tlbIo,
		secondRequest));
	assert(!fixture.transaction.CanRearmEngineForNext(fixture.engine));
	assert(!fixture.transaction.RearmEngineForNext(fixture.engine,
		fixture.engineIo, 200000));
	assert(!second.CanRearmEngineForNext(fixture.engine));
	assert(!second.RearmEngineForNext(fixture.engine, fixture.engineIo,
		200000));
	assert(fixture.engine.LastReport().stage == NativeGpu::RcsEngine::Published);
	assert(fixture.vm.RootLeaseCount() == 1);
	fixture.Cleanup();
}

static void
TestClientCompletionWindow()
{
	using Tx = NativeGpu::RcsOwnerTransaction;
	const bool draw = Tx::ExtendedCsbWait(false, false, true, false);
	assert(draw);
	const bool upload = Tx::ExtendedCsbWait(false, false, false, true);
	assert(upload);
	assert(Tx::ExtendedCsbWait(true, false, true, false));
	assert(Tx::ExtendedCsbWait(true, false, false, true));
	assert(!Tx::ExtendedCsbWait(true, true, true, false));
	assert(!Tx::ExtendedCsbWait(false, true, true, false));
	assert(!Tx::ExtendedCsbWait(false, false, false, false));
	uint64_t cutoff;
	assert(Tx::ClientCsbBudget(false, 0, 100000, cutoff) == 20000 && cutoff == UINT64_MAX);
	assert(Tx::ClientCsbBudget(true, 30001, 100000, cutoff) == 20000 && cutoff == UINT64_MAX);
	assert(Tx::ClientCsbBudget(true, UINT64_MAX, 0, cutoff) == 20000 && cutoff == UINT64_MAX);
	assert(Tx::ClientCsbBudget(true, 30000, 100000, cutoff) == 40000 && cutoff == 70000);
	// The private queue's 250 ms owner window leaves a frame up to 220 ms.
	assert(Tx::ClientCsbBudget(true, 0, 250000, cutoff) == 220000 && cutoff == 220000);
	assert(Tx::ClientCsbBudget(true, 0, 400000, cutoff) == 250000 && cutoff == 370000);
	for (unsigned scenario = 0; scenario < 6; ++scenario) {
		Fixture f(NoFailure);
		static uint64_t delay;
		delay = scenario == 4 ? 71000 : 21000;
		const bool extended = scenario == 5 ? upload : scenario != 0 && draw;
		f.request.csbBudgetUs = Tx::ClientCsbBudget(extended,
			f.fake.clock, f.fake.clock + 100000, cutoff);
		f.csbIo.read32 = [](void* context, uint32_t offset, uint32_t& tail) {
			((FakeOwnerIo*)context)->clock += delay;
			delay = 0;
			return ReadTail(context, offset, tail);
		};
		// Simulate publication consuming most of the remaining window.
		if (scenario == 2)
			f.fake.clock += 52000;
		if (scenario == 3)
			f.fake.tail = 1;
		if (scenario == 3)
			f.request.csbPollLimit = 1;
		bool ok = f.transaction.Run(f.vm, f.lease, f.engine, f.engineIo,
			f.csbIo, f.evidenceIo, f.tlbIo, f.request, NULL, cutoff);
		assert(ok == (scenario == 1 || scenario == 5));
		const auto& report = f.transaction.LastReport();
		assert(report.csb.deadline <= cutoff && report.outputWritten == ok);
		assert(report.rootReleased == ok && report.resourcesRetained != ok);
		if (!ok)
			assert(report.csb.error == (scenario == 3 ? IntelN100CsbReader::PollLimit
				: IntelN100CsbReader::Deadline));
		f.Cleanup();
	}
}

int
main()
{
	TestClientCompletionWindow();
	TestRetiresOnlyAfterAllEvidenceInOrder();
	TestTransferRetirementGate();
	TestWritebackFailureRetainsPublishedRoot();
	TestSetupTransactionRetiresWithoutApplicationWriteback();
	TestMissingOrMismatchedProofRetainsRootAndFaults();
	TestDeadlineObservationRetainsOriginalFault();
	TestFailureBeforeAnyPublicationStoreCancelsAndReleasesRoot();
	TestSafePreStoreAbortCanRecoverOnlyWithPriorContextProof();
	TestResetRecoveryReleasesRetainedRootOnlyWithQuiescenceProof();
	TestInvalidRequestReleasesUnusedRootWithoutHardwareAccess();
	TestSecondRequestRequiresCompletePriorTransaction();
	TestFailedSecondRequestCannotRearmAgain();
	return 0;
}
