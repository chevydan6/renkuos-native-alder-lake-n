#include <IntelN100Gen12TlbInvalidate.h>

#include <assert.h>

struct FakeIo {
	unsigned safeCalls;
	unsigned writes;
	unsigned reads;
	unsigned pauses;
	unsigned clearAfter;
	bool safe;
	bool unsafeAfterWrite;
	bool writeOk;
	bool readOk;
	uint32_t writeRegisters[2];
	uint32_t readRegister;
};

static bool
Safe(void* cookie)
{
	FakeIo& io = *(FakeIo*)cookie;
	++io.safeCalls;
	return io.safe;
}

static bool
Read(void* cookie, uint32_t reg, uint32_t& value)
{
	FakeIo& io = *(FakeIo*)cookie;
	++io.reads;
	io.readRegister = reg;
	if (!io.readOk)
		return false;
	value = io.reads > io.clearAfter ? 0 : 1;
	return true;
}

static bool
Write(void* cookie, uint32_t reg, uint32_t value)
{
	FakeIo& io = *(FakeIo*)cookie;
	assert(value == 1);
	assert(io.writes < 2);
	io.writeRegisters[io.writes++] = reg;
	if (io.unsafeAfterWrite)
		io.safe = false;
	return io.writeOk;
}

static void
Pause(void* cookie)
{
	++((FakeIo*)cookie)->pauses;
}

static IntelN100Gen12TlbInvalidate::Io
Backend(FakeIo& state)
{
	IntelN100Gen12TlbInvalidate::Io io = {
		&state, Safe, Read, Write, Pause
	};
	return io;
}

int
main()
{
	using Invalidate = IntelN100Gen12TlbInvalidate;

	FakeIo success = {};
	success.safe = success.writeOk = success.readOk = true;
	success.clearAfter = 2;
	assert(Invalidate::Run(Backend(success), Invalidate::kRenderRegister,
		true, 8) == Invalidate::Success);
	assert(success.writes == 2);
	assert(success.writeRegisters[0] == Invalidate::kRenderRegister);
	assert(success.writeRegisters[1] == Invalidate::kOaRegister);
	assert(success.reads == 3 && success.readRegister == Invalidate::kRenderRegister);
	assert(success.pauses == 2);

	FakeIo unsafe = {};
	unsafe.writeOk = unsafe.readOk = true;
	assert(Invalidate::Run(Backend(unsafe), Invalidate::kRenderRegister,
		false, 8) == Invalidate::Unsafe);
	assert(unsafe.writes == 0);

	FakeIo invalidRegister = {};
	invalidRegister.safe = invalidRegister.writeOk = invalidRegister.readOk = true;
	assert(Invalidate::Run(Backend(invalidRegister), 0xcedc, false, 8)
		== Invalidate::Invalid);
	assert(invalidRegister.safeCalls == 0 && invalidRegister.writes == 0);

	FakeIo failedWrite = {};
	failedWrite.safe = failedWrite.readOk = true;
	assert(Invalidate::Run(Backend(failedWrite), Invalidate::kBlitterRegister,
		false, 8) == Invalidate::WriteFailed);
	assert(failedWrite.writes == 1 && failedWrite.reads == 0);

	FakeIo failedRead = {};
	failedRead.safe = failedRead.writeOk = true;
	assert(Invalidate::Run(Backend(failedRead), Invalidate::kBlitterRegister,
		false, 8) == Invalidate::ReadFailed);
	assert(failedRead.writes == 1 && failedRead.reads == 1);

	FakeIo timeout = {};
	timeout.safe = timeout.writeOk = timeout.readOk = true;
	timeout.clearAfter = 100;
	assert(Invalidate::Run(Backend(timeout), Invalidate::kBlitterRegister,
		false, 3) == Invalidate::Timeout);
	assert(timeout.reads == 3 && timeout.pauses == 2);

	FakeIo becameUnsafe = {};
	becameUnsafe.safe = becameUnsafe.writeOk = becameUnsafe.readOk = true;
	becameUnsafe.unsafeAfterWrite = true;
	assert(Invalidate::Run(Backend(becameUnsafe), Invalidate::kRenderRegister,
		false, 8) == Invalidate::Unsafe);
	assert(becameUnsafe.writes == 1 && becameUnsafe.reads == 0);
	return 0;
}
