// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include <IntelN100Gen12OwnerSnapshot.h>

using Snapshot = IntelN100Gen12OwnerSnapshot;
using Analyzer = IntelN100Gen12RenderStreamAnalyzer;

struct Fixture {
	uint8_t shader[16];
	uint8_t vertices[8];
	unsigned copies;
	bool rejectRevalidation;
};

static bool
CopyRange(void* context, uint64_t address, size_t bytes, void* destination)
{
	Fixture& fixture = *(Fixture*)context;
	if (address == UINT64_C(0x100200) && bytes == sizeof(fixture.shader))
		memcpy(destination, fixture.shader, bytes);
	else if (address == UINT64_C(0x300000) && bytes == sizeof(fixture.vertices))
		memcpy(destination, fixture.vertices, bytes);
	else
		return false;
	++fixture.copies;
	return true;
}

static bool
Revalidate(void* context, const uint32_t* words, size_t wordCount)
{
	Fixture& fixture = *(Fixture*)context;
	return !fixture.rejectRevalidation && wordCount == 5
		&& (((uint64_t)words[1] << 32) | (words[0] & ~UINT32_C(0xfff)))
			== UINT64_C(0x800000)
		&& words[2] == 64
		&& (((uint64_t)words[4] << 32) | words[3]) == UINT64_C(0x800050);
}

static void
TestCopiesAndRelocatesOnlyProvenPointers()
{
	uint32_t command[5] = {UINT32_C(0x100011), 0, UINT32_C(0x200),
		UINT32_C(0x300000), 0};
	Fixture fixture = {};
	for (size_t i = 0; i < sizeof(fixture.shader); ++i)
		fixture.shader[i] = (uint8_t)(0x20 + i);
	for (size_t i = 0; i < sizeof(fixture.vertices); ++i)
		fixture.vertices[i] = (uint8_t)(0x80 + i);
	const Snapshot::Resource resources[] = {
		{UINT64_C(0x100200), sizeof(fixture.shader), 64,
			Snapshot::kRelative32, {true, 0, 2}, UINT64_C(0x100000)},
		{UINT64_C(0x300000), sizeof(fixture.vertices), 4,
			Snapshot::kAbsolute64, {true, 0, 3}, 0}
	};
	uint8_t destination[128] = {};
	Snapshot::Output output = {};
	assert(Snapshot::Build(command, sizeof(command), UINT64_C(0x4000), resources, 2,
		{true, 0, 0}, UINT64_C(0x800000), destination, sizeof(destination),
		CopyRange, Revalidate, &fixture, output) == Snapshot::kSuccess);
	const uint32_t* rewritten = (const uint32_t*)destination;
	assert((((uint64_t)rewritten[1] << 32)
		| (rewritten[0] & ~UINT32_C(0xfff))) == UINT64_C(0x800000));
	assert((rewritten[0] & UINT32_C(0xfff)) == UINT32_C(0x11));
	assert(rewritten[2] == 64);
	assert((((uint64_t)rewritten[4] << 32) | rewritten[3])
		== UINT64_C(0x800050));
	assert(memcmp(destination + 64, fixture.shader, sizeof(fixture.shader)) == 0);
	assert(memcmp(destination + 80, fixture.vertices,
		sizeof(fixture.vertices)) == 0);
	assert(output.commandBytes == sizeof(command));
	assert(output.imageBytes == 88);
	assert(output.resourceCount == 2);
	assert(fixture.copies == 2);
}

static void
TestRejectsUnknownSitesCapacityAndRevalidationFailure()
{
	uint32_t command[5] = {UINT32_C(0x100011), 0, UINT32_C(0x200),
		UINT32_C(0x300000), 0};
	Fixture fixture = {};
	const Snapshot::Resource resource = {UINT64_C(0x100200), 16, 64,
		Snapshot::kRelative32, {true, 0, 2}, UINT64_C(0x100000)};
	uint8_t destination[128] = {};
	Snapshot::Output output = {};
	assert(Snapshot::Build(command, sizeof(command), UINT64_C(0x4000), &resource, 1,
		{false, 0, 0}, UINT64_C(0x800000), destination, sizeof(destination),
		CopyRange, Revalidate, &fixture, output)
		== Snapshot::kUnsupportedLocation);
	assert(Snapshot::Build(command, sizeof(command), UINT64_C(0x4000), &resource, 1,
		{true, 0, 0}, UINT64_C(0x800000), destination, 70,
		CopyRange, Revalidate, &fixture, output) == Snapshot::kCapacityExceeded);
	fixture.rejectRevalidation = true;
	assert(Snapshot::Build(command, sizeof(command), UINT64_C(0x4000), &resource, 1,
		{true, 0, 0}, UINT64_C(0x800000), destination, sizeof(destination),
		CopyRange, Revalidate, &fixture, output)
		== Snapshot::kRevalidationFailed);
	assert(output.imageBytes == 0);
}

static void
TestCommandCapacityFailureDoesNotTouchDestinationOrCanary()
{
	uint32_t command[5] = {UINT32_C(0x100011), 0, UINT32_C(0x200),
		UINT32_C(0x300000), 0};
	Fixture fixture = {};
	const Snapshot::Resource resource = {UINT64_C(0x100200), 16, 64,
		Snapshot::kRelative32, {true, 0, 2}, UINT64_C(0x100000)};
	struct GuardedBuffer {
		uint8_t payload[16];
		uint8_t canary[16];
	} guarded;
	memset(&guarded, 0xa5, sizeof(guarded));
	const GuardedBuffer original = guarded;
	Snapshot::Output output = {};
	assert(Snapshot::Build(command, sizeof(command), UINT64_C(0x4000), &resource, 1,
		{true, 0, 0}, UINT64_C(0x800000), guarded.payload,
		sizeof(guarded.payload), CopyRange, Revalidate, &fixture, output)
		== Snapshot::kCapacityExceeded);
	assert(memcmp(&guarded, &original, sizeof(guarded)) == 0);
}

static bool
CopyAliasedSource(void*, uint64_t, size_t bytes, void* destination)
{
	memset(destination, 0x5a, bytes);
	return true;
}

static bool
RevalidateNeverCalled(void*, const uint32_t*, size_t)
{
	return false;
}

static void
TestRejectsSourceResourceAliasingOwnerDestination()
{
	uint32_t command[5] = {UINT32_C(0x100011), 0, UINT32_C(0x40), 0, 0};
	const Snapshot::Resource resource = {UINT64_C(0x100040), 16, 64,
		Snapshot::kRelative32, {true, 0, 2}, UINT64_C(0x100000)};
	uint8_t destination[128];
	memset(destination, 0xa5, sizeof(destination));
	uint8_t original[sizeof(destination)];
	memcpy(original, destination, sizeof(original));
	Snapshot::Output output = {};
	assert(Snapshot::Build(command, sizeof(command), UINT64_C(0x4000), &resource, 1,
		{true, 0, 0}, UINT64_C(0x100000), destination, sizeof(destination),
		CopyAliasedSource, RevalidateNeverCalled, NULL, output)
		== Snapshot::kInvalidRange);
	assert(memcmp(destination, original, sizeof(destination)) == 0);
}

int
main()
{
	TestCopiesAndRelocatesOnlyProvenPointers();
	TestRejectsUnknownSitesCapacityAndRevalidationFailure();
	TestCommandCapacityFailureDoesNotTouchDestinationOrCanary();
	TestRejectsSourceResourceAliasingOwnerDestination();
	return 0;
}
