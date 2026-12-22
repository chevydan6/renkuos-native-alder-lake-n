#include <assert.h>

#include <render/RcsQueueBank.h>

using NativeGpu::RcsQueueBank::AllowsStandaloneRequest;
using NativeGpu::RcsQueueBank::CanPromote;
using NativeGpu::RcsQueueBank::InitialAwayTag;
using NativeGpu::RcsQueueBank::Inactive;
using NativeGpu::RcsQueueBank::ResetAfterQuiescence;
using NativeGpu::RcsQueueBank::kNone;

int
main()
{
	int active = kNone;
	assert(AllowsStandaloneRequest(active, false));
	unsigned candidate = Inactive(active);
	assert(candidate == 0);
	assert(CanPromote(active, candidate));
	active = candidate; // only after a proven client -> retire transaction
	assert(!AllowsStandaloneRequest(active, false));
	assert(AllowsStandaloneRequest(active, true));

	candidate = Inactive(active);
	assert(candidate == 1);
	assert(CanPromote(active, candidate));
	// A failed or ambiguous publication does not promote the candidate, so
	// the prior active retire context remains the only reusable-bank selector.
	assert(Inactive(active) == candidate);
	assert(!CanPromote(active, active));
	assert(active == 0);

	active = candidate; // next transaction proves the old retire context away
	candidate = Inactive(active);
	assert(candidate == 0);
	assert(CanPromote(active, candidate));
	assert(!CanPromote(active, 2));
	assert(!CanPromote(2, 0));

	uint32_t priorTag = 27;
	assert(!ResetAfterQuiescence(false, active, priorTag));
	assert(active == 1 && priorTag == 27);
	assert(ResetAfterQuiescence(true, active, priorTag));
	assert(active == kNone && priorTag == 0);
	assert(AllowsStandaloneRequest(active, false));
	uint32_t initialAway = 0;
	assert(InitialAwayTag(priorTag, 41, initialAway));
	assert(initialAway == 41);
	priorTag = 53;
	assert(InitialAwayTag(priorTag, 41, initialAway));
	assert(initialAway == 53);
	assert(InitialAwayTag(0, 0x7ff, initialAway));
	assert(initialAway == 0x7ff);
	assert(!InitialAwayTag(0, 0x800, initialAway));
	return 0;
}
