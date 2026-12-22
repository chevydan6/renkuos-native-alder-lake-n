/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 * SPDX-License-Identifier: MIT
 */
#ifndef INTEL_EXTREME_DDI_POLICY_H
#define INTEL_EXTREME_DDI_POLICY_H


#include <stdint.h>


// Hardware-independent decisions of the DDI port code, kept here so they can
// be tested on the host. Port numbers follow port_index (A = 1 ... G = 7).


// A port with a working EDID whose firmware left it dark. The base driver
// only accepts it if pipe A's transcoder is enabled. The verified N100 may
// use any free transcoder for its firmware-dark Type-C HDMI port.
static inline bool
ddi_accept_unlit_port(const uint32_t pipeState[3], uint32_t enableBit,
	bool verifiedN100)
{
	if (!verifiedN100)
		return (pipeState[0] & enableBit) != 0;

	for (int i = 0; i < 3; i++) {
		if ((pipeState[i] & enableBit) == 0)
			return true;
	}
	return false;
}


// TGL_DPCLKA_CFGCR0 (Linux ICL_DPCLKA_CFGCR0) values for routing a combo PHY
// DDI to a DPLL: first with the DDI clock gated and the new selection, then
// ungated. Combo DDI A/B/C use clock-off bits 10/11/24 and selection fields
// 1:0, 3:2 and 5:4. Other ports keep the base driver's sequence unchanged.
static inline void
tgl_dpclka_route(uint32_t config, int port, int pll, uint32_t values[2])
{
	uint32_t clockOff;
	int shift;
	switch (port) {
		case 1:
			clockOff = 1u << 10;
			shift = 0;
			break;
		case 2:
			clockOff = 1u << 11;
			shift = 2;
			break;
		case 3:
			clockOff = 1u << 24;
			shift = 4;
			break;
		default:
			// Base behaviour: route through the DDI A (DPLL0) or DDI B
			// (DPLL1) field, which also ungates every other clock.
			if (pll == 0) {
				values[0] = (config | (1u << 10)) & 3u;
				values[1] = values[0] & ~(1u << 10);
			} else {
				values[0] = ((config | (1u << 11)) & (3u << 2)) | (1u << 2);
				values[1] = values[0] & ~(1u << 11);
			}
			return;
	}

	values[0] = (config | clockOff) & ~(3u << shift);
	values[0] |= ((uint32_t)pll & 3u) << shift;
	values[1] = values[0] & ~clockOff;
}


// Power every port, even after one fails, and report the first failure.
// One port without a usable output must not leave the others dark.
template<typename Port, typename Power>
static inline int32_t
ddi_power_ports(Port* const* ports, uint32_t count, Power power)
{
	int32_t result = 0;
	for (uint32_t i = 0; i < count; i++) {
		if (ports[i] == NULL)
			continue;
		int32_t status = power(ports[i]);
		if (status != 0 && result == 0)
			result = status;
	}
	return result;
}


#endif	// INTEL_EXTREME_DDI_POLICY_H
