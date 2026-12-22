// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>

#include <IntelN100ForcewakeGroup.h>

using Group = IntelN100ForcewakeGroup;

// Five request registers (GT, render, VCS0, VCS2, VECS0); the ack follows the
// last request store immediately.
static uint64_t sNow;
static uint32_t sRequest[5];
static uint64_t sDeadline;
static uint64_t sLateBy;
static bool sWorkResult;

static unsigned
Index(uint32_t offset)
{
	switch (offset) {
		case 0xa188: case 0x130044: return 0;
		case 0xa278: case 0xd84: return 1;
		case 0xa540: case 0xd50: return 2;
		case 0xa548: case 0xd58: return 3;
		default: return 4;
	}
}

static uint64_t Now(void*) { return sNow += 10; }
static bool Safe(void*) { return true; }
static void Pause(void*) {}

static bool
ReadAck(void*, uint32_t offset, uint32_t& value)
{
	value = sRequest[Index(offset)] & 1;
	return true;
}

static bool
WriteRequest(void*, uint32_t offset, uint32_t value)
{
	sRequest[Index(offset)] = value;
	return true;
}

static bool
Work(void*, uint64_t deadline)
{
	sDeadline = deadline;
	sNow = deadline - 1000 + sLateBy;
	return sWorkResult;
}

static unsigned
Held()
{
	unsigned held = 0;
	for (uint32_t request : sRequest)
		held += request & 1;
	return held;
}

static Group::Error
RunCase(bool result, uint64_t lateBy, uint64_t budget, bool releaseAfterFailure,
	Group::Report& report)
{
	sNow = 1000;
	for (uint32_t& request : sRequest)
		request = 0;
	sLateBy = lateBy;
	sWorkResult = result;
	sDeadline = 0;
	Group group;
	const Group::IO io = {NULL, Now, Safe, ReadAck, WriteRequest, Pause};
	const Group::Error error = group.Run(io, 0x46d18086, 0, 0, Work, budget,
		releaseAfterFailure);
	report = group.LastReport();
	return error;
}

int
main()
{
	Group::Report report;

	// On-time success releases every domain.
	assert(RunCase(true, 0, 100000, false, report) == Group::Ok);
	assert(report.stage == Group::Complete && Held() == 0);

	// Late success is still success: no WorkTimeout, domains released.
	assert(RunCase(true, 2000, 100000, false, report) == Group::Ok);
	assert(report.stage == Group::Complete && Held() == 0);

	// Failed work keeps the original retention by default.
	assert(RunCase(false, 0, 100000, false, report) == Group::WorkFailed);
	assert(report.stage == Group::Work && Held() == 5);
	assert(RunCase(false, 2000, 100000, false, report) == Group::WorkTimeout);
	assert(report.stage == Group::Work && Held() == 5);

	// A contained failure may release, and still reports the failure.
	assert(RunCase(false, 0, 100000, true, report) == Group::WorkFailed);
	assert(report.error == Group::WorkFailed && report.stage == Group::Complete
		&& Held() == 0);
	assert(RunCase(false, 2000, 100000, true, report) == Group::WorkTimeout);
	assert(report.stage == Group::Complete && Held() == 0);

	// The work window is the caller's budget, bounded by the 1 s group limit.
	assert(RunCase(true, 0, 250000, false, report) == Group::Ok);
	assert(sDeadline > 251000 && sDeadline < 253000);
	assert(RunCase(true, 0, 0, false, report) == Group::InvalidIO);
	assert(RunCase(true, 0, 400001, false, report) == Group::InvalidIO);
	assert(Held() == 0);
	return 0;
}
