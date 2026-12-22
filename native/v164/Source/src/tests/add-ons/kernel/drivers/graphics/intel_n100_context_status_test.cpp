// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>

#include <IntelN100ContextStatus.h>
#include <IntelN100CsbReader.h>


static uint64_t
Event(uint32_t toTag, uint32_t awayTag, uint32_t engineClass,
	bool newQueue, uint32_t detail = 0)
{
	return (uint64_t(toTag) << 15) | (uint64_t(awayTag) << 47)
		| (uint64_t(engineClass) << 3) | (newQueue ? 1 : 0)
		| (uint64_t(detail) << 32);
}


struct FakeCsb {
	uint64_t entries[12];
	uint64_t now;
	uint32_t tail;
	uint32_t readCount;
	bool safe;
	bool failAcquire;
	bool failRead;
	bool advanceTailOnEntryRead;
	uint32_t tailAdvancesOnRelax;
};


struct ProgressRecorder {
	uint32_t calls;
	uint32_t polls[8];
};


static uint64_t
Now(void* data)
{
	return ((FakeCsb*)data)->now++;
}


static bool
Safe(void* data)
{
	return ((FakeCsb*)data)->safe;
}


static bool
Read32(void* data, uint32_t offset, uint32_t& value)
{
	FakeCsb& fake = *(FakeCsb*)data;
	if (offset != kN100CsbWrite)
		return false;
	value = fake.tail;
	return true;
}


static bool
Read64(void* data, uint32_t offset, uint64_t& value)
{
	FakeCsb& fake = *(FakeCsb*)data;
	if (offset < kN100CsbBuffer
		|| offset >= kN100CsbBuffer + sizeof(fake.entries)
		|| ((offset - kN100CsbBuffer) & 7) != 0)
		return false;
	if (fake.failRead)
		return false;
	const uint32_t slot = (offset - kN100CsbBuffer) / 8;
	value = fake.entries[slot];
	++fake.readCount;
	if (fake.advanceTailOnEntryRead && fake.readCount == 1)
		fake.tail = (fake.tail + 1) % kN100CsbEntries;
	return true;
}


static bool
Acquire(void* data)
{
	return !((FakeCsb*)data)->failAcquire;
}


static void
Relax(void* data)
{
	FakeCsb& fake = *(FakeCsb*)data;
	++fake.now;
	if (fake.tailAdvancesOnRelax != 0) {
		--fake.tailAdvancesOnRelax;
		fake.tail = (fake.tail + 1) % kN100CsbEntries;
	}
}


static void
SampleProgress(void* data, IntelN100CsbReader::ProgressSample& sample)
{
	ProgressRecorder& recorder = *(ProgressRecorder*)data;
	if (recorder.calls < 8)
		recorder.polls[recorder.calls] = sample.poll;
	++recorder.calls;
	sample.timestamp = sample.poll * 10;
	sample.engineHead = 0x1000 + sample.poll;
	sample.engineTail = 0x2000 + sample.poll;
	sample.acthd = 0x3000 + sample.poll;
	sample.ipehr = 0x4000 + sample.poll;
	sample.scratch = 0x5000 + sample.poll;
	sample.cookieSequence = sample.poll;
	sample.validMask = 0x7f;
}


static void
TestOwnerRetireContextTransitionIsAccepted()
{
	IntelN100ContextStatus status;
	assert(status.ArmWithRetireContext(9, 17, 23, 0));
	assert(status.Observe(9, Event(17, 0x7ff, 0, true))
		== IntelN100ContextStatus::Accepted);
	assert(status.LastReport().state == IntelN100ContextStatus::Active);
	assert(status.Observe(9, Event(23, 17, 0, false))
		== IntelN100ContextStatus::Accepted);
	assert(status.LastReport().state == IntelN100ContextStatus::RetireActive);
	assert(status.LastReport().accepted == 2);
}

static void
TestOwnerRetireSequenceCanSwitchAwayFromPriorRetireTag()
{
	IntelN100ContextStatus status;
	assert(status.ArmWithRetireContext(10, 19, 25, 23, 0));
	assert(status.Observe(10, Event(19, 23, 0, true))
		== IntelN100ContextStatus::Accepted);
	assert(status.LastReport().state == IntelN100ContextStatus::Active);
	assert(status.Observe(10, Event(25, 19, 0, false))
		== IntelN100ContextStatus::Accepted);
	assert(status.LastReport().state == IntelN100ContextStatus::RetireActive);
}


static void
TestRetireTransitionChecksTagsWithOrWithoutNewQueue()
{
	IntelN100ContextStatus wrongTag;
	assert(wrongTag.ArmWithRetireContext(10, 17, 23, 0));
	assert(wrongTag.Observe(10, Event(17, 0x7ff, 0, true))
		== IntelN100ContextStatus::Accepted);
	assert(wrongTag.Observe(10, Event(24, 17, 0, true))
		== IntelN100ContextStatus::Rejected);

	IntelN100ContextStatus noNewQueue;
	assert(noNewQueue.ArmWithRetireContext(11, 17, 23, 0));
	assert(noNewQueue.Observe(11, Event(17, 0x7ff, 0, true))
		== IntelN100ContextStatus::Accepted);
	assert(noNewQueue.Observe(11, Event(23, 17, 0, false))
		== IntelN100ContextStatus::Accepted);
	assert(noNewQueue.LastReport().state == IntelN100ContextStatus::RetireActive);
}


static void
TestCsbReaderAcceptsOwnerRetireDescriptorAsSwitchAway()
{
	FakeCsb fake = {};
	fake.now = 1;
	fake.tail = 3;
	fake.safe = true;
	fake.entries[1] = Event(17, 0x7ff, 0, true);
	fake.entries[2] = Event(23, 17, 0, false);
	fake.entries[3] = Event(0x7ff, 23, 0, false);
	IntelN100CsbReader reader;
	IntelN100CsbReader::Io io = {
		&fake, Now, Safe, Read32, Read64, Acquire, Relax, NULL, NULL
	};
	assert(reader.Run(io, 12, 17, 100, 16, 0, 0, 23));
	assert(reader.LastReport().phase == IntelN100CsbReader::EventsObserved);
	assert(reader.LastReport().events.state == IntelN100ContextStatus::SwitchedAway);
	assert(reader.LastReport().events.accepted == 3);
	assert(fake.readCount == 3);
}


static void
TestPairedReaderWaitsForRetireToIdleAcrossWrap()
{
	FakeCsb fake = {};
	fake.tail = 11;
	fake.tailAdvancesOnRelax = 2;
	fake.safe = true;
	fake.entries[11] = Event(17, 0x7ff, 0, true);
	fake.entries[0] = Event(23, 17, 0, false);
	fake.entries[1] = Event(0x7ff, 23, 0, false);
	IntelN100CsbReader reader;
	IntelN100CsbReader::Io io = {
		&fake, Now, Safe, Read32, Read64, Acquire, Relax, NULL, NULL
	};
	assert(reader.Run(io, 12, 17, 150, 16, 10, 0, 23));
	assert(reader.LastReport().polls == 3);
	assert(reader.LastReport().tail == 1);
	assert(reader.LastReport().events.accepted == 3);
}


static void
TestPairedReaderRejectsInvalidRetirementExit()
{
	const uint64_t invalid[] = {
		Event(0x7ff, 17, 0, false),
		Event(0x7ff, 23, 0, true),
		Event(0x7ff, 23, 0, false, 5),
		Event(17, 23, 0, false),
	};
	for (uint64_t terminal : invalid) {
		IntelN100ContextStatus status;
		assert(status.ArmWithRetireContext(12, 17, 23, 0));
		assert(status.Observe(12, Event(17, 0x7ff, 0, true))
			== IntelN100ContextStatus::Accepted);
		assert(status.Observe(12, Event(23, 17, 0, false))
			== IntelN100ContextStatus::Accepted);
		assert(status.Observe(12, terminal) == IntelN100ContextStatus::Rejected);
		assert(status.LastReport().accepted == 2);
	}
}


static void
TestCsbReaderCapturesBoundedUnexpectedTailWithoutAcceptingIt()
{
	FakeCsb fake = {};
	fake.now = 1;
	fake.tail = 2;
	fake.safe = true;
	fake.entries[11] = Event(17, 0x7ff, 0, true);
	fake.entries[0] = Event(23, 17, 0, true);
	fake.entries[1] = Event(0x7ff, 23, 0, false);
	IntelN100CsbReader reader;
	IntelN100CsbReader::Io io = {
		&fake, Now, Safe, Read32, Read64, Acquire, Relax, NULL, NULL
	};
	assert(!reader.Run(io, 12, 17, 100, 16, 10, 0, 23, 0));
	const IntelN100CsbReader::Report& report = reader.LastReport();
	assert(report.phase == IntelN100CsbReader::Failed);
	assert(report.error == IntelN100CsbReader::UnexpectedTail);
	assert(report.initialTail == 10 && report.tail == 2);
	assert(report.diagnosticAvailable == 4);
	assert(report.diagnosticCount == 3);
	assert(report.diagnosticTruncated);
	assert(report.diagnosticError == IntelN100CsbReader::None);
	assert(report.diagnosticTail == report.tail);
	assert(report.diagnosticEntries[0] == fake.entries[11]);
	assert(report.diagnosticEntries[1] == fake.entries[0]);
	assert(report.diagnosticEntries[2] == fake.entries[1]);
	assert(report.events.accepted == 0);
	assert(fake.readCount == 3);
}


static void
TestUnexpectedTailCaptureChecksForProducerMovement()
{
	FakeCsb fake = {};
	fake.now = 1;
	fake.tail = 11;
	fake.safe = true;
	fake.advanceTailOnEntryRead = true;
	IntelN100CsbReader reader;
	IntelN100CsbReader::Io io = {
		&fake, Now, Safe, Read32, Read64, Acquire, Relax, NULL, NULL
	};
	assert(!reader.Run(io, 12, 17, 100, 16, 7, 0, 23, 0));
	const auto& report = reader.LastReport();
	assert(report.error == IntelN100CsbReader::UnexpectedTail);
	assert(report.events.accepted == 0);
	assert(report.tail == 11);
	assert(report.tailReads == 2);
	assert(report.diagnosticTail == 0);
	assert(report.diagnosticError == IntelN100CsbReader::DiagnosticTailChanged);
	assert(report.diagnosticCount == 3);
}


static void
TestUnexpectedTailKeepsPrimaryErrorWhenDiagnosticReadFails()
{
	FakeCsb fake = {};
	fake.now = 1;
	fake.tail = 4;
	fake.safe = true;
	fake.failAcquire = true;
	IntelN100CsbReader reader;
	IntelN100CsbReader::Io io = {
		&fake, Now, Safe, Read32, Read64, Acquire, Relax, NULL, NULL
	};
	assert(!reader.Run(io, 12, 17, 100, 16, 0, 0, 23, 0));
	const IntelN100CsbReader::Report& report = reader.LastReport();
	assert(report.error == IntelN100CsbReader::UnexpectedTail);
	assert(report.diagnosticAvailable == 4);
	assert(report.diagnosticCount == 0);
	assert(report.diagnosticError == IntelN100CsbReader::Visibility);
	assert(report.events.accepted == 0);
	assert(fake.readCount == 0);
}


static void
TestUnexpectedTailCaptureIsCappedAtThreeEntries()
{
	FakeCsb fake = {};
	fake.now = 1;
	fake.tail = 5;
	fake.safe = true;
	fake.entries[1] = Event(17, 0x7ff, 0, true);
	fake.entries[2] = Event(23, 17, 0, true);
	fake.entries[3] = Event(0x7ff, 23, 0, false);
	fake.entries[4] = Event(99, 0x7ff, 0, true);
	IntelN100CsbReader reader;
	IntelN100CsbReader::Io io = {
		&fake, Now, Safe, Read32, Read64, Acquire, Relax, NULL, NULL
	};
	assert(!reader.Run(io, 12, 17, 100, 16, 0, 0, 23, 0));
	const IntelN100CsbReader::Report& report = reader.LastReport();
	assert(report.error == IntelN100CsbReader::UnexpectedTail);
	assert(report.diagnosticAvailable == 5);
	assert(report.diagnosticCount == IntelN100CsbReader::kDiagnosticMaxEntries);
	assert(report.diagnosticTruncated);
	assert(report.diagnosticEntries[0] == fake.entries[1]);
	assert(report.diagnosticEntries[1] == fake.entries[2]);
	assert(report.diagnosticEntries[2] == fake.entries[3]);
	assert(fake.readCount == IntelN100CsbReader::kDiagnosticMaxEntries);
}


static void
TestUnexpectedTailKeepsPrimaryErrorWhenEntryReadFails()
{
	FakeCsb fake = {};
	fake.now = 1;
	fake.tail = 4;
	fake.safe = true;
	fake.failRead = true;
	IntelN100CsbReader reader;
	IntelN100CsbReader::Io io = {
		&fake, Now, Safe, Read32, Read64, Acquire, Relax, NULL, NULL
	};
	assert(!reader.Run(io, 12, 17, 100, 16, 0, 0, 23, 0));
	const IntelN100CsbReader::Report& report = reader.LastReport();
	assert(report.error == IntelN100CsbReader::UnexpectedTail);
	assert(report.diagnosticAvailable == 4);
	assert(report.diagnosticCount == 0);
	assert(report.diagnosticError == IntelN100CsbReader::EntryRead);
	assert(report.events.accepted == 0);
	assert(fake.readCount == 0);
}


static void
TestLegacyIdleTransitionStillWorks()
{
	IntelN100ContextStatus status;
	assert(status.Arm(13, 31, 0));
	assert(status.Observe(13, Event(31, 0x7ff, 0, true))
		== IntelN100ContextStatus::Accepted);
	assert(status.Observe(13, Event(0x7ff, 31, 0, false))
		== IntelN100ContextStatus::Accepted);
	assert(status.LastReport().state == IntelN100ContextStatus::SwitchedAway);
}


static void
TestProgressSamplingPreservesCompletionAndCapsFailureTrace()
{
	FakeCsb completed = {};
	completed.now = 1;
	completed.tail = 2;
	completed.safe = true;
	completed.entries[0] = Event(17, 0x7ff, 0, true);
	completed.entries[1] = Event(23, 17, 0, false);
	completed.entries[2] = Event(0x7ff, 23, 0, false);
	ProgressRecorder completedRecorder = {};
	IntelN100CsbReader completedReader;
	IntelN100CsbReader::Io completedIo = {
		&completed, Now, Safe, Read32, Read64, Acquire, Relax,
		&completedRecorder, SampleProgress
	};
	assert(completedReader.Run(completedIo, 12, 17, 100, 16, 11, 0, 23,
		0x7ff));
	const IntelN100CsbReader::Report& completedReport =
		completedReader.LastReport();
	assert(completedReport.phase == IntelN100CsbReader::EventsObserved);
	assert(completedReport.events.accepted == 3);
	assert(completedReport.progressSampleCount == 1);
	assert(completedReport.progressSamples[0].poll == 1);
	assert(completedReport.progressSamples[0].csbTail == 2);
	assert(completedReport.progressSamples[0].acceptedEvents == 0);
	assert(completedReport.progressSamples[0].engineHead == 0x1001);
	assert(completedReport.progressSamples[0].cookieSequence == 1);
	assert(completedRecorder.calls == 1);

	FakeCsb stalled = {};
	stalled.now = 1;
	stalled.tail = 11;
	stalled.safe = true;
	ProgressRecorder stalledRecorder = {};
	IntelN100CsbReader stalledReader;
	IntelN100CsbReader::Io stalledIo = {
		&stalled, Now, Safe, Read32, Read64, Acquire, Relax,
		&stalledRecorder, SampleProgress
	};
	assert(!stalledReader.Run(stalledIo, 12, 17, 100000, 129, 11, 0, 23,
		0x7ff));
	const IntelN100CsbReader::Report& stalledReport = stalledReader.LastReport();
	assert(stalledReport.error == IntelN100CsbReader::PollLimit);
	assert(stalledReport.polls == 129);
	assert(stalledReport.progressSampleCount == 8);
	assert(stalledReport.progressSampleTruncated);
	assert(stalledRecorder.calls == 8);
	for (uint32_t i = 0; i < stalledReport.progressSampleCount; ++i) {
		const uint32_t expectedPoll = i == 0 ? 1 : i * 16;
		assert(stalledReport.progressSamples[i].poll == expectedPoll);
		assert(stalledReport.progressSamples[i].engineHead
			== 0x1000 + stalledReport.progressSamples[i].poll);
		assert(stalledRecorder.polls[i]
			== stalledReport.progressSamples[i].poll);
	}
}


int
main()
{
	TestOwnerRetireContextTransitionIsAccepted();
	TestOwnerRetireSequenceCanSwitchAwayFromPriorRetireTag();
	TestRetireTransitionChecksTagsWithOrWithoutNewQueue();
	TestCsbReaderAcceptsOwnerRetireDescriptorAsSwitchAway();
	TestPairedReaderWaitsForRetireToIdleAcrossWrap();
	TestPairedReaderRejectsInvalidRetirementExit();
	TestCsbReaderCapturesBoundedUnexpectedTailWithoutAcceptingIt();
	TestUnexpectedTailCaptureChecksForProducerMovement();
	TestUnexpectedTailKeepsPrimaryErrorWhenDiagnosticReadFails();
	TestUnexpectedTailCaptureIsCappedAtThreeEntries();
	TestUnexpectedTailKeepsPrimaryErrorWhenEntryReadFails();
	TestLegacyIdleTransitionStillWorks();
	TestProgressSamplingPreservesCompletionAndCapsFailureTrace();
	return 0;
}
