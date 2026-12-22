// SPDX-License-Identifier: MIT
#pragma once
#include <assert.h>
#include <render/RcsOwnerTransaction.h>

// Host-only RCS device signals. The VM and transaction are the driver classes.
namespace TestRcs {

enum FailureMode {
	NoFailure,
	NoActivation,
	WrongRetireTag,
	NoRetireTransition,
	NoRetireToIdle,
	CookieVisibilityUnavailable,
	CookieReadUnavailable,
	WrongCookie,
	EngineNotIdle,
	OutputWritebackUnavailable,
	TlbNeverCompletes,
	AmbiguousPublish,
	PreStorePublishFailure
};

struct FakeOwnerIo {
	IntelN100ClientVm* vm;
	uint64_t lease;
	FailureMode failure;
	uint64_t clock;
	uint32_t registers[0x2600 / sizeof(uint32_t)];
	uint64_t events[12];
	uint32_t tail;
	uint32_t writes;
	uint32_t failWriteAt;
	bool safe;
	bool visible;
	unsigned timeline[16];
	unsigned timelineCount;
	bool faultMarked;
	bool acceptTransferRetirement;
	bool completeAfterFault;
	bool expireDuringCompletionSample;
	uint32_t faultSequence;
	bool faultPublicationAccepted;
	uint32_t cookieNonce;
	uint32_t cookieSequence;
	bool outputWritten;
	void* outputContext;
	bool (*outputCallback)(void*);
};

static const unsigned kPublished = 1;
static const unsigned kActivation = 2;
static const unsigned kRetire = 3;
static const unsigned kCookieAcquire = 4;
static const unsigned kCookieRead = 5;
static const unsigned kIdle = 6;
static const unsigned kTlb = 7;
static const unsigned kCompleted = 8;
static const unsigned kReleased = 9;

static void
Record(FakeOwnerIo& io, unsigned event)
{
	assert(io.timelineCount < sizeof(io.timeline) / sizeof(io.timeline[0]));
	io.timeline[io.timelineCount++] = event;
}

static uint64_t
Now(void* context)
{
	return ++((FakeOwnerIo*)context)->clock;
}

static bool
Safe(void* context)
{
	return ((FakeOwnerIo*)context)->safe;
}

static bool
EngineRead(void* context, uint32_t offset, uint32_t& value)
{
	FakeOwnerIo& io = *(FakeOwnerIo*)context;
	if ((offset & 3) || offset / 4 >= sizeof(io.registers) / sizeof(io.registers[0]))
		return false;
	value = io.registers[offset / 4];
	return true;
}

static bool
EngineWrite(void* context, uint32_t offset, uint32_t value)
{
	FakeOwnerIo& io = *(FakeOwnerIo*)context;
	if ((offset & 3) || offset / 4 >= sizeof(io.registers) / sizeof(io.registers[0]))
		return false;
	const bool publicationRegister = offset == 0x2518 || offset == 0x251c
		|| offset == 0x2510 || offset == 0x2514 || offset == 0x2550;
	if (publicationRegister && io.vm->RootStateFor(io.lease)
		!= IntelN100ClientVm::RootPublicationAttempted)
		return false;
	if (++io.writes == io.failWriteAt)
		return false;
	io.registers[offset / 4] = value;
	if (offset == 0x2550) {
		Record(io, kPublished);
		if (io.failure == AmbiguousPublish)
			return false;
	}
	return true;
}

static bool
Visible(void* context)
{
	return ((FakeOwnerIo*)context)->visible;
}

static uint64_t
CsbNow(void* context)
{
	return ++((FakeOwnerIo*)context)->clock;
}

static bool
ReadTail(void* context, uint32_t offset, uint32_t& tail)
{
	FakeOwnerIo& io = *(FakeOwnerIo*)context;
	if (offset != kN100CsbWrite
		|| io.vm->RootStateFor(io.lease) != IntelN100ClientVm::RootPublished)
		return false;
	tail = io.faultMarked && io.completeAfterFault ? 3 : io.tail;
	return true;
}

static uint64_t
Event(uint32_t toTag, uint32_t awayTag, bool newQueue)
{
	return (uint64_t(toTag) << 15) | (uint64_t(awayTag) << 47)
		| (newQueue ? 1 : 0);
}

static bool
ReadEvent(void* context, uint32_t offset, uint64_t& value)
{
	FakeOwnerIo& io = *(FakeOwnerIo*)context;
	if (offset < kN100CsbBuffer || offset >= kN100CsbBuffer + 12 * 8
		|| ((offset - kN100CsbBuffer) & 7) != 0
		|| io.vm->RootStateFor(io.lease) != IntelN100ClientVm::RootPublished)
		return false;
	unsigned slot = (offset - kN100CsbBuffer) / 8;
	value = io.events[slot];
	if (slot == 1)
		Record(io, kActivation);
	if (slot == 2)
		Record(io, kRetire);
	return true;
}

static bool
Acquire(void*) { return true; }
static void
Relax(void* context) { ++((FakeOwnerIo*)context)->clock; }

static bool
AcquireCookie(void* context)
{
	FakeOwnerIo& io = *(FakeOwnerIo*)context;
	Record(io, kCookieAcquire);
	return io.vm->RootStateFor(io.lease) == IntelN100ClientVm::RootPublished
		&& io.failure != CookieVisibilityUnavailable;
}

static void
FaultAndRetain(void* context, uint32_t sequence, bool publicationAccepted)
{
	FakeOwnerIo& io = *(FakeOwnerIo*)context;
	io.faultMarked = true;
	io.faultSequence = sequence;
	io.faultPublicationAccepted = publicationAccepted;
}

static bool
ReadCookie(void* context, uint64_t address, uint32_t& nonce,
	uint32_t& complement, uint32_t& sequence)
{
	FakeOwnerIo& io = *(FakeOwnerIo*)context;
	Record(io, kCookieRead);
	if (address != 0x8000
		|| io.vm->RootStateFor(io.lease) != IntelN100ClientVm::RootPublished
		|| io.failure == CookieReadUnavailable)
		return false;
	nonce = io.failure == WrongCookie ? io.cookieNonce + 1 : io.cookieNonce;
	complement = ~nonce;
	sequence = io.cookieSequence;
	return true;
}

static bool
EngineIdleAndErrorClear(void* context)
{
	FakeOwnerIo& io = *(FakeOwnerIo*)context;
	Record(io, kIdle);
	return io.vm->RootStateFor(io.lease) == IntelN100ClientVm::RootPublished
		&& io.failure != EngineNotIdle;
}

static bool
WritebackOutput(void* context)
{
	FakeOwnerIo& io = *(FakeOwnerIo*)context;
	io.outputWritten = true;
	return io.failure != OutputWritebackUnavailable
		&& io.vm->RootStateFor(io.lease) == IntelN100ClientVm::RootPublished
		&& (!io.outputCallback || io.outputCallback(io.outputContext));
}

static bool
TlbRead(void* context, uint32_t offset, uint32_t& value)
{
	FakeOwnerIo& io = *(FakeOwnerIo*)context;
	if (offset != IntelN100Gen12TlbInvalidate::kRenderRegister
		|| io.vm->RootStateFor(io.lease) != IntelN100ClientVm::RootPublished)
		return false;
	value = io.failure == TlbNeverCompletes ? 1 : 0;
	return true;
}

static bool
TlbWrite(void* context, uint32_t offset, uint32_t value)
{
	FakeOwnerIo& io = *(FakeOwnerIo*)context;
	if (offset != IntelN100Gen12TlbInvalidate::kRenderRegister || value != 1
		|| io.vm->RootStateFor(io.lease) != IntelN100ClientVm::RootPublished)
		return false;
	Record(io, kTlb);
	return true;
}

static void
RecordCompletion(void* context)
{
	auto& io = *(FakeOwnerIo*)context;
	assert(io.vm->RootStateFor(io.lease) == IntelN100ClientVm::RootRetired);
	Record(io, kCompleted);
}

static void
RecordRelease(void* context)
{
	auto& io = *(FakeOwnerIo*)context;
	assert(io.vm->RootLeaseCount() == 0);
	Record(io, kReleased);
}

static void
Pause(void*) {}

struct Model {
	FakeOwnerIo fake{};
	NativeGpu::RcsEngine engine;
	NativeGpu::RcsOwnerTransaction transaction;
	NativeGpu::RcsOwnerTransaction::Request request;
	NativeGpu::RcsEngine::IO engineIo;
	IntelN100CsbReader::Io csbIo;
	IntelN100Gen12TlbInvalidate::Io tlbIo;
	NativeGpu::RcsOwnerTransaction::EvidenceIO evidenceIo;

	void Initialize(IntelN100ClientVm& vm, uint64_t lease, FailureMode mode)
	{
		fake.vm = &vm;
		fake.lease = lease;
		fake.failure = mode;
		fake.clock = 10;
		fake.safe = true;
		fake.visible = true;
		fake.cookieNonce = 7;
		fake.cookieSequence = 19;
		fake.registers[0x203c / 4] = 0;
		fake.registers[0x209c / 4] = 0x200;
		fake.failWriteAt = 0;
		assert(engine.Initialize({&fake, Now, Safe, EngineRead, EngineWrite, Visible},
			0x46d18086, 0, 0x8000, 100000, 0));
		fake.writes = 0;
		fake.registers[0x203c / 4] = 0;
		fake.registers[0x209c / 4] = 0x200;
		if (mode == PreStorePublishFailure)
			fake.visible = false;
		engineIo = {&fake, Now, Safe, EngineRead, EngineWrite, Visible};
		fake.tail = 3;
		if (mode == NoActivation)
			fake.tail = 0;
		else if (mode == NoRetireTransition)
			fake.tail = 1;
		else if (mode == NoRetireToIdle)
			fake.tail = 2;
		fake.events[1] = Event(17, 0x7ff, true);
		fake.events[2] = Event(mode == WrongRetireTag ? 18 : 23, 17, false);
		fake.events[3] = Event(0x7ff, 23, false);
		csbIo = {&fake, CsbNow, Safe, ReadTail, ReadEvent, Acquire, Relax,
			NULL, NULL};
		tlbIo = {&fake, Safe, TlbRead, TlbWrite, Pause};
		evidenceIo = {&fake, FaultAndRetain, AcquireCookie, ReadCookie,
			EngineIdleAndErrorClear, WritebackOutput, RecordCompletion, RecordRelease};
		uint64_t clientDescriptor = 0;
		uint64_t retirementDescriptor = 0;
		assert(intel_n100_rcs_descriptor(0x46d18086, 0, 0x20000, 17,
			&clientDescriptor));
		assert(intel_n100_rcs_descriptor(0x46d18086, 0, 0x30000, 23,
			&retirementDescriptor));
		request = {12, 17, 23, 0, 0x7ff, 100, 4, clientDescriptor,
			retirementDescriptor, 0x8000, 7, 19, 4, false};
	}
};

} // namespace TestRcs
