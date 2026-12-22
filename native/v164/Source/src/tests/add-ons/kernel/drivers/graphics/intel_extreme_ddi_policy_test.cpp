// SPDX-License-Identifier: MIT
// Host test for the accelerant's DDI port decisions (DdiPolicy.h).

#include <stdio.h>
#include <stdlib.h>

#include "DdiPolicy.h"


static int sFailures = 0;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, \
				#condition); \
			sFailures++; \
		} \
	} while (0)


static const uint32_t kEnable = 1u << 31;


static void
test_unlit_port()
{
	// Pre-gen12 laptop: eDP on the EDP transcoder, A/B/C all off. The base
	// driver ignores a firmware-dark external monitor here.
	const uint32_t allOff[3] = {0, 0, 0};
	CHECK(!ddi_accept_unlit_port(allOff, kEnable, false));
	CHECK(ddi_accept_unlit_port(allOff, kEnable, true));

	// Pipe A in use: base accepts, as does the N100 (B is free).
	const uint32_t aOnly[3] = {kEnable, 0, 0};
	CHECK(ddi_accept_unlit_port(aOnly, kEnable, false));
	CHECK(ddi_accept_unlit_port(aOnly, kEnable, true));

	// All three in use: base accepts, the N100 has no free transcoder.
	const uint32_t allOn[3] = {kEnable, kEnable, kEnable};
	CHECK(ddi_accept_unlit_port(allOn, kEnable, false));
	CHECK(!ddi_accept_unlit_port(allOn, kEnable, true));
}


// The base driver's DPCLKA sequence, verbatim, for ports outside A/B/C.
static void
base_dpclka(uint32_t config, int pll, uint32_t values[2])
{
	if (pll == 0) {
		config |= 1u << 10;
		config &= 3u;
		values[0] = config;
		config &= ~(1u << 10);
		values[1] = config;
	} else {
		config |= 1u << 11;
		config &= 3u << 2;
		config |= 1u << 2;
		values[0] = config;
		config &= ~(1u << 11);
		values[1] = config;
	}
}


static void
test_dpclka()
{
	// All DDI and Type-C clocks gated, DDI B and C on DPLL1.
	const uint32_t gated = (1u << 10) | (1u << 11) | (1u << 24)
		| (0x7u << 12) | (0x7u << 21) | (1u << 2) | (1u << 4);
	uint32_t v[2];

	// DDI A to DPLL0: only A's field and clock change.
	tgl_dpclka_route(gated, 1, 0, v);
	CHECK(v[0] == (gated & ~3u));
	CHECK(v[1] == (gated & ~3u & ~(1u << 10)));

	// DDI B to DPLL0: B is ungated and leaves DPLL1, A and C untouched.
	tgl_dpclka_route(gated, 2, 0, v);
	CHECK((v[1] & (1u << 11)) == 0);
	CHECK(((v[1] >> 2) & 3u) == 0);
	CHECK((v[1] & ~((1u << 11) | (3u << 2))) == (gated & ~((1u << 11) | (3u << 2))));
	CHECK((v[0] & (1u << 11)) != 0);

	// DDI C to DPLL0.
	tgl_dpclka_route(gated, 3, 0, v);
	CHECK((v[1] & (1u << 24)) == 0);
	CHECK(((v[1] >> 4) & 3u) == 0);
	CHECK((v[1] & (1u << 11)) != 0);

	// Other ports keep the base driver's exact writes.
	for (int port = 4; port <= 7; port++) {
		for (int pll = 0; pll <= 1; pll++) {
			uint32_t expected[2];
			base_dpclka(gated, pll, expected);
			tgl_dpclka_route(gated, port, pll, v);
			CHECK(v[0] == expected[0] && v[1] == expected[1]);
		}
	}
}


struct FakePort {
	int32_t status;
	int calls;
};


static void
test_power_ports()
{
	FakePort a = {0, 0}, b = {-1, 0}, c = {0, 0}, d = {-2, 0};
	FakePort* ports[] = {&a, &b, NULL, &c, &d};
	int32_t status = ddi_power_ports(ports, 5, [](FakePort* port) {
		port->calls++;
		return port->status;
	});
	// A failing port does not stop the ports after it.
	CHECK(a.calls == 1 && b.calls == 1 && c.calls == 1 && d.calls == 1);
	CHECK(status == -1);

	FakePort ok = {0, 0};
	FakePort* good[] = {&ok};
	CHECK(ddi_power_ports(good, 1, [](FakePort* port) {
		return port->status;
	}) == 0);
}


int
main()
{
	test_unlit_port();
	test_dpclka();
	test_power_ports();
	if (sFailures != 0) {
		fprintf(stderr, "%d failure(s)\n", sFailures);
		return EXIT_FAILURE;
	}
	printf("intel_extreme_ddi_policy_test: all passed\n");
	return EXIT_SUCCESS;
}
