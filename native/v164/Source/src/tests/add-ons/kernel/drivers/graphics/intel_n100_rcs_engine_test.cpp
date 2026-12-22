// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>

#include <IntelN100ContextStatus.h>
#include <render/RcsEngine.h>


struct FakeRcsEngineIo {
	struct Write { uint32_t offset, value; } writes[16];
	uint32_t registers[0x2600 / sizeof(uint32_t)];
	uint64_t now;
	uint32_t writeCount;
	bool safe;
};


static uint64_t
FakeNow(void* data)
{
	return ((FakeRcsEngineIo*)data)->now;
}


static bool
FakeSafe(void* data)
{
	return ((FakeRcsEngineIo*)data)->safe;
}


static bool
FakeRead(void* data, uint32_t offset, uint32_t& value)
{
	FakeRcsEngineIo& io = *(FakeRcsEngineIo*)data;
	if ((offset & 3) != 0
		|| offset / 4 >= sizeof(io.registers) / sizeof(io.registers[0]))
		return false;
	value = io.registers[offset / 4];
	return true;
}


static bool
FakeWrite(void* data, uint32_t offset, uint32_t value)
{
	FakeRcsEngineIo& io = *(FakeRcsEngineIo*)data;
	if ((offset & 3) != 0
		|| offset / 4 >= sizeof(io.registers) / sizeof(io.registers[0])
		|| io.writeCount >= sizeof(io.writes) / sizeof(io.writes[0]))
		return false;
	io.registers[offset / 4] = value;
	io.writes[io.writeCount++] = {offset, value};
	return true;
}


static bool
FakeVisible(void*)
{
	return true;
}


static NativeGpu::RcsEngine::IO
MakeIO(FakeRcsEngineIo& fake)
{
	return {&fake, FakeNow, FakeSafe, FakeRead, FakeWrite, FakeVisible};
}


static void
InitializeEngine(FakeRcsEngineIo& fake, NativeGpu::RcsEngine& engine,
	NativeGpu::RcsEngine::IO& io)
{
	fake.now = 10;
	fake.safe = true;
	fake.registers[0x203c / 4] = 0;
	fake.registers[0x209c / 4] = 0x200;
	io = MakeIO(fake);
	assert(engine.Initialize(io, 0x46d18086, 0, 0x8000, 1000, 0));
	fake.writeCount = 0;
}


static void
TestPublishClientThenOwnerRetireContext()
{
	FakeRcsEngineIo fake = {};
	NativeGpu::RcsEngine engine;
	NativeGpu::RcsEngine::IO io = {};
	InitializeEngine(fake, engine, io);

	uint64_t client = 0;
	uint64_t retire = 0;
	assert(intel_n100_rcs_descriptor(0x46d18086, 0, 0x20000, 1, &client));
	assert(intel_n100_rcs_descriptor(0x46d18086, 0, 0x30000, 2, &retire));
	assert(engine.Publish(io, client, retire));
	assert(fake.writeCount == 5);
	assert(fake.writes[0].offset == 0x2518
		&& fake.writes[0].value == (uint32_t)retire);
	assert(fake.writes[1].offset == 0x251c
		&& fake.writes[1].value == (uint32_t)(retire >> 32));
	assert(fake.writes[2].offset == 0x2510
		&& fake.writes[2].value == (uint32_t)client);
	assert(fake.writes[3].offset == 0x2514
		&& fake.writes[3].value == (uint32_t)(client >> 32));
	assert(fake.writes[4].offset == 0x2550 && fake.writes[4].value == 1);
	assert(engine.LastReport().stage == NativeGpu::RcsEngine::Published);
	assert(engine.LastReport().loadAttempted == 1);
}


static void
TestRejectsRetireDescriptorSharingClientIdentity()
{
	FakeRcsEngineIo fake = {};
	NativeGpu::RcsEngine engine;
	NativeGpu::RcsEngine::IO io = {};
	InitializeEngine(fake, engine, io);

	uint64_t client = 0;
	uint64_t sameContextDifferentTag = 0;
	assert(intel_n100_rcs_descriptor(0x46d18086, 0, 0x20000, 1, &client));
	assert(intel_n100_rcs_descriptor(0x46d18086, 0, 0x20000, 2,
		&sameContextDifferentTag));
	assert(!engine.Publish(io, client, sameContextDifferentTag));
	assert(fake.writeCount == 0);
	assert(engine.LastReport().stage == NativeGpu::RcsEngine::Failed);
}


static void
TestSingleDescriptorClearsUnusedRetirePort()
{
	FakeRcsEngineIo fake = {};
	NativeGpu::RcsEngine engine;
	NativeGpu::RcsEngine::IO io = {};
	InitializeEngine(fake, engine, io);

	uint64_t client = 0;
	assert(intel_n100_rcs_descriptor(0x46d18086, 0, 0x20000, 1, &client));
	assert(engine.Publish(io, client));
	assert(fake.writeCount == 5);
	assert(fake.writes[0].offset == 0x2518 && fake.writes[0].value == 0);
	assert(fake.writes[1].offset == 0x251c && fake.writes[1].value == 0);
	assert(fake.writes[2].offset == 0x2510
		&& fake.writes[2].value == (uint32_t)client);
	assert(fake.writes[3].offset == 0x2514
		&& fake.writes[3].value == (uint32_t)(client >> 32));
	assert(fake.writes[4].offset == 0x2550 && fake.writes[4].value == 1);
}


int
main()
{
	TestPublishClientThenOwnerRetireContext();
	TestRejectsRetireDescriptorSharingClientIdentity();
	TestSingleDescriptorClearsUnusedRetirePort();
	return 0;
}
