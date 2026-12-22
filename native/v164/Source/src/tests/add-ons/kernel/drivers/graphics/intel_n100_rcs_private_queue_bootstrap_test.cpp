// SPDX-License-Identifier: MIT
#include <assert.h>

#include <render/RcsPrivateQueueBootstrap.h>

using Bootstrap = NativeGpu::RcsPrivateQueueBootstrap;

struct Fixture {
	Fixture(Bootstrap::State initialState, bool bootstrapOk,
		Bootstrap::State postBootstrapState, bool submitOk)
		:
		state(initialState),
		bootstrapResult(bootstrapOk),
		stateAfterBootstrap(postBootstrapState),
		submitResult(submitOk),
		prepareResult(true),
		profileRequired(false),
		profileReady(true),
		profileReadyAfterBootstrap(true),
		bootstrapCalls(0),
		prepareCalls(0),
		submitCalls(0),
		order(0),
		bootstrapOrder(0),
		prepareOrder(0),
		submitOrder(0)
	{
	}

	Bootstrap::State state;
	bool bootstrapResult;
	Bootstrap::State stateAfterBootstrap;
	bool submitResult;
	bool prepareResult;
	bool profileRequired;
	bool profileReady;
	bool profileReadyAfterBootstrap;
	unsigned bootstrapCalls;
	unsigned prepareCalls;
	unsigned submitCalls;
	unsigned order;
	unsigned bootstrapOrder;
	unsigned prepareOrder;
	unsigned submitOrder;
};

static Bootstrap::State
State(void* context)
{
	return ((Fixture*)context)->state;
}

static bool
BootstrapOwner(void* context)
{
	Fixture& fixture = *(Fixture*)context;
	++fixture.bootstrapCalls;
	fixture.bootstrapOrder = ++fixture.order;
	fixture.state = fixture.stateAfterBootstrap;
	fixture.profileReady = fixture.profileReadyAfterBootstrap;
	return fixture.bootstrapResult;
}

static bool
PrepareClient(void* context)
{
	Fixture& fixture = *(Fixture*)context;
	++fixture.prepareCalls;
	fixture.prepareOrder = ++fixture.order;
	return fixture.prepareResult
		&& (!fixture.profileRequired || fixture.profileReady);
}

static bool
SubmitClient(void* context)
{
	Fixture& fixture = *(Fixture*)context;
	++fixture.submitCalls;
	fixture.submitOrder = ++fixture.order;
	return fixture.submitResult;
}

static Bootstrap::IO
MakeIO(Fixture& fixture)
{
	Bootstrap::IO io = {&fixture, State, BootstrapOwner, PrepareClient,
		SubmitClient};
	return io;
}

int
main()
{
	assert(Bootstrap::NextSequence(0, 0) == 1);
	assert(Bootstrap::NextSequence(0, 1) == 0);
	assert(Bootstrap::NextSequence(1, 1) == 2);
	assert(Bootstrap::NextSequence(1, 2) == 0);
	assert(Bootstrap::NextSequence(NativeGpu::kPoison - 1, NativeGpu::kPoison - 1)
		== NativeGpu::kPoison + 1);
	assert(Bootstrap::NextSequence(UINT32_MAX, UINT32_MAX) == 0);
	assert(Bootstrap::ContextTag(0) == 0 && Bootstrap::ContextTag(2) == 2);
	assert(Bootstrap::ContextTag(0x7ff) == 1);

	uint64_t bootstrapDeadline = 0;
	assert(!Bootstrap::ColdDeadline(100, 100, bootstrapDeadline));
	assert(!Bootstrap::ColdDeadline(100, 99, bootstrapDeadline));
	assert(!Bootstrap::ColdDeadline(100, 150099, bootstrapDeadline));
	assert(Bootstrap::ColdDeadline(100, 150100, bootstrapDeadline));
	assert(bootstrapDeadline == 50100);
	// V11 reached the CSB poll 29,343 us after starting bootstrap. Even at
	// minimum admission, the 10 ms final-check reserve must leave a poll.
	assert(bootstrapDeadline - (100 + 29343) > 10000);
	assert(!Bootstrap::ColdDeadline(UINT64_MAX - 100000, UINT64_MAX,
		bootstrapDeadline));
	assert(Bootstrap::ColdDeadline(UINT64_MAX - 250000, UINT64_MAX,
		bootstrapDeadline));
	assert(bootstrapDeadline == UINT64_MAX - 100000);

	IntelN100ContextStatus standalone;
	assert(standalone.Arm(1, 1, 0));
	assert(standalone.Observe(1, (UINT64_C(0x7ff) << 47)
		| (UINT64_C(1) << 15) | 1) == IntelN100ContextStatus::Accepted);
	assert(!Bootstrap::Completed(standalone.LastReport(), 1));
	assert(standalone.Observe(1, (UINT64_C(1) << 47)
		| (UINT64_C(0x7ff) << 15)) == IntelN100ContextStatus::Accepted);
	assert(Bootstrap::Completed(standalone.LastReport(), 1));
	assert(!Bootstrap::Completed(standalone.LastReport(), 2));

	IntelN100ContextStatus paired;
	assert(paired.ArmWithRetireContext(1, 1, 2, 0));
	assert(paired.Observe(1, (UINT64_C(0x7ff) << 47)
		| (UINT64_C(1) << 15) | 1) == IntelN100ContextStatus::Accepted);
	assert(paired.Observe(1, (UINT64_C(1) << 47) | (UINT64_C(2) << 15))
		== IntelN100ContextStatus::Accepted);
	assert(!Bootstrap::Completed(paired.LastReport(), 1));
	assert(paired.Observe(1, (UINT64_C(2) << 47) | (UINT64_C(0x7ff) << 15))
		== IntelN100ContextStatus::Accepted);
	assert(!Bootstrap::Completed(paired.LastReport(), 1));

	Fixture ready(Bootstrap::Ready, true, Bootstrap::Ready, true);
	assert(Bootstrap::Run(MakeIO(ready)));
	assert(ready.bootstrapCalls == 0 && ready.submitCalls == 1);
	assert(ready.prepareCalls == 1 && ready.prepareOrder < ready.submitOrder);

	Fixture cold(Bootstrap::Cold, true, Bootstrap::Ready, true);
	cold.profileRequired = true;
	cold.profileReady = false;
	cold.profileReadyAfterBootstrap = true;
	assert(Bootstrap::Run(MakeIO(cold)));
	assert(cold.bootstrapCalls == 1 && cold.submitCalls == 1);
	assert(cold.prepareCalls == 1 && cold.bootstrapOrder < cold.prepareOrder);
	assert(cold.prepareOrder < cold.submitOrder);

	Fixture unsupportedColdProfile(Bootstrap::Cold, true, Bootstrap::Ready,
		true);
	unsupportedColdProfile.profileRequired = true;
	unsupportedColdProfile.profileReady = false;
	unsupportedColdProfile.profileReadyAfterBootstrap = false;
	assert(!Bootstrap::Run(MakeIO(unsupportedColdProfile)));
	assert(unsupportedColdProfile.bootstrapCalls == 1
		&& unsupportedColdProfile.prepareCalls == 1
		&& unsupportedColdProfile.submitCalls == 0);

	Fixture inconsistent(Bootstrap::Reject, true, Bootstrap::Ready, true);
	assert(!Bootstrap::Run(MakeIO(inconsistent)));
	assert(inconsistent.bootstrapCalls == 0 && inconsistent.prepareCalls == 0
		&& inconsistent.submitCalls == 0);

	Fixture blockedAfterBootstrap(Bootstrap::Cold, true,
		Bootstrap::Reject, true);
	assert(!Bootstrap::Run(MakeIO(blockedAfterBootstrap)));
	assert(blockedAfterBootstrap.bootstrapCalls == 1
		&& blockedAfterBootstrap.prepareCalls == 0
		&& blockedAfterBootstrap.submitCalls == 0);

	Fixture stillColdAfterBootstrap(Bootstrap::Cold, true,
		Bootstrap::Cold, true);
	assert(!Bootstrap::Run(MakeIO(stillColdAfterBootstrap)));
	assert(stillColdAfterBootstrap.bootstrapCalls == 1
		&& stillColdAfterBootstrap.submitCalls == 0);

	Fixture bootstrapFailure(Bootstrap::Cold, false,
		Bootstrap::Ready, true);
	assert(!Bootstrap::Run(MakeIO(bootstrapFailure)));
	assert(bootstrapFailure.bootstrapCalls == 1
		&& bootstrapFailure.prepareCalls == 0
		&& bootstrapFailure.submitCalls == 0);

	Fixture imageFailure(Bootstrap::Cold, true, Bootstrap::Ready, true);
	imageFailure.prepareResult = false;
	assert(!Bootstrap::Run(MakeIO(imageFailure)));
	assert(imageFailure.bootstrapCalls == 1 && imageFailure.prepareCalls == 1
		&& imageFailure.submitCalls == 0);

	Fixture submitFailure(Bootstrap::Ready, true, Bootstrap::Ready, false);
	assert(!Bootstrap::Run(MakeIO(submitFailure)));
	assert(submitFailure.bootstrapCalls == 0 && submitFailure.submitCalls == 1);

	return 0;
}
