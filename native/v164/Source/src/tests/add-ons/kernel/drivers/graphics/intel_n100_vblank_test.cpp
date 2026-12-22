// SPDX-License-Identifier: MIT

#include <assert.h>

#include <IntelN100Vblank.h>


static const unsigned A = IntelN100Vblank::kPipeA;
static const unsigned B = IntelN100Vblank::kPipeB;
static const unsigned C = IntelN100Vblank::kPipeC;


// Each display IRQ offers at most one tick from an observed identity.
static bool
Observe(IntelN100Vblank& state, unsigned mask)
{
	const IntelN100Vblank before = state;
	const bool tick = state.Observe(mask);
	assert(state.source <= 3 && state.bObservations < 3);
	assert(!tick || (state.source != 0 && (mask & (1u << (state.source - 1)))));
	assert(tick || state.source == before.source);
	assert(state.switches == before.switches
		+ (before.source != 0 && before.source != state.source));
	for (unsigned i = 0; i < 3; i++) {
		assert(state.seen[i] == before.seen[i] + ((mask >> i) & 1u));
		assert(state.accepted[i] == before.accepted[i]
			+ (tick && state.source == i + 1));
		assert(state.alternate[i] < 3);
	}
	return tick;
}


static void
TestSelection()
{
	IntelN100Vblank state = {};
	assert(!Observe(state, 0));
	assert(!Observe(state, 8));
	assert(state.source == 0);

	assert(Observe(state, C));
	assert(!Observe(state, A));
	assert(!Observe(state, A));
	// Ordinary fallbacks still lose a tie with the incumbent.
	assert(Observe(state, A | C));
	assert(state.source == 3 && state.switches == 0);
	assert(!Observe(state, A | B));
	assert(!Observe(state, A | B));
	assert(Observe(state, A | B | C));
	assert(state.source == 2 && state.switches == 1);
	assert(state.seen[0] == 6 && state.seen[1] == 3 && state.seen[2] == 3);
	assert(state.accepted[0] == 0 && state.accepted[1] == 1);
	assert(state.accepted[2] == 2);

	// Two alternates cannot combine their observations to force a change.
	assert(!Observe(state, 0));
	assert(!Observe(state, C));
	assert(!Observe(state, A));
	assert(!Observe(state, C));
	assert(!Observe(state, A));
	assert(Observe(state, C | B));
	assert(state.source == 2 && state.switches == 1);
	assert(!Observe(state, C));
	assert(!Observe(state, C));
	assert(Observe(state, C));
	assert(state.source == 3 && state.switches == 2);

	// A fresh open forgets the earlier choices, pending B and counts.
	assert(!Observe(state, B));
	state = {};
	assert(state.bObservations == 0);
	assert(Observe(state, A | B | C));
	assert(state.source == 2 && state.switches == 0);
	assert(state.seen[0] == 1 && state.seen[1] == 1 && state.seen[2] == 1);
	assert(state.accepted[1] == 1 && state.accepted[2] == 0);
}


static void
TestPreference()
{
	IntelN100Vblank state = {};
	assert(Observe(state, A));
	for (int i = 0; i < 50; i++) {
		// One or two stray B ticks do not interrupt A or build credit
		// across two ticks of A, including after a previous B shutdown.
		assert(!Observe(state, B));
		assert(Observe(state, A));
		assert(Observe(state, A | B));
		assert(Observe(state, A));
		assert(Observe(state, A));
		assert(state.source == 1 && state.switches == 0);
	}

	for (int pass = 0; pass < 2; pass++) {
		for (int i = 0; i < 2; i++) {
			assert(!Observe(state, B));
			assert(Observe(state, A));
		}
		assert(Observe(state, pass == 0 ? B : A | B));
		assert(state.source == 2);
		assert(!Observe(state, A));
		assert(!Observe(state, A));
		assert(Observe(state, A));
		assert(state.source == 1);
		assert(!Observe(state, B));
		assert(Observe(state, A));
		assert(Observe(state, A));
	}
	assert(state.switches == 4);

	// A change of non-B source also discards any pending qualification.
	assert(!Observe(state, B));
	assert(!Observe(state, B));
	assert(!Observe(state, C));
	assert(!Observe(state, C));
	assert(Observe(state, C));
	assert(state.source == 3);
	assert(!Observe(state, B));
	assert(!Observe(state, B));
	assert(Observe(state, B));
	assert(state.source == 2 && state.switches == 6);
}


static void
TestDrift(unsigned periodA, unsigned periodB, unsigned skippedB)
{
	// Nanoseconds. Sweep through phase crossings in both directions.
	IntelN100Vblank state = {};
	uint64_t nextA = 0;
	uint64_t nextB = periodB / 2;
	while (nextA < UINT64_C(300000000000)) {
		unsigned mask = 0;
		uint64_t now = nextA < nextB ? nextA : nextB;
		if (now == nextA) {
			mask |= A;
			nextA += periodA;
		}
		if (now == nextB) {
			mask |= B;
			nextB += periodB;
		}
		bool tick = Observe(state, mask);
		if (state.source == 2)
			assert(tick == ((mask & B) != 0));
		else {
			assert(now < 6 * periodB);
			assert(tick == ((mask & A) != 0));
		}
	}
	assert(state.source == 2 && state.switches == 1);
	assert(state.seen[1] == state.accepted[1] + skippedB);
	assert(state.seen[1] > 10000);
	assert(state.accepted[0] > 0 && state.seen[0] > 10000);
}


int
main()
{
	TestSelection();
	TestPreference();
	TestDrift(16666394, 16672978, 2);
	TestDrift(16672978, 16666394, 2);
	TestDrift(20000000, 16666394, 2);
	// A ticks at 33.333 and 49.999 ms reset B qualification between
	// 30 and 50 ms. B qualifies on its fifth tick at 90 ms.
	TestDrift(16666394, 20000000, 4);
	return 0;
}
