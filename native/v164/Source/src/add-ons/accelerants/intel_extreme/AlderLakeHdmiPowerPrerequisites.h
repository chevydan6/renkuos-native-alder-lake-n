/* SPDX-License-Identifier: MIT */
#ifndef INTEL_EXTREME_ALDER_LAKE_HDMI_POWER_PREREQUISITES_H
#define INTEL_EXTREME_ALDER_LAKE_HDMI_POWER_PREREQUISITES_H
#include "AlderLakeDisplayRegisters.h"
#include "AlderLakeTypeCBackend.h"

// Conservative read-only gate, not a power-domain ownership implementation.
// Caller must serialize display-power users and keep the existing driver's
// power requests alive for the complete output lifetime. BIOS-only requests
// are deliberately insufficient. No register writes or implicit acquisition.
static inline status_t CheckAlderLakeHdmiPowerPrerequisites(
	const AlderLakeTypeCIO& io, unsigned tcPort, unsigned pipe)
{
	if (tcPort < 1 || tcPort > 4 || pipe > 2 || io.read == NULL)
		return B_BAD_VALUE;
	uint32 dc, main, ddi;
	status_t s = io.read(io.cookie, AlderLakeRegisters::kDcStateEnable, &dc);
	if (s != B_OK)
		return s;
	s = io.read(io.cookie, AlderLakeRegisters::kMainPowerDriver, &main);
	if (s != B_OK)
		return s;
	s = io.read(io.cookie, AlderLakeRegisters::kDdiPowerDriver, &ddi);
	if (s != B_OK)
		return s;
	if (dc == 0xffffffffU || main == 0xffffffffU || ddi == 0xffffffffU)
		return B_ERROR;
	// DC_STATE_EN: DC3CO/DC5/DC6 selection bits 1:0 and DC9 bit 3.
	if ((dc & 0x2000000bU) != 0)
		return B_BUSY;
	// Display ver 13: PW1 idx0, PW2 idx1, pipe A/B/C idx5/6/7.
	// Require both driver request and physical state for every dependency.
	uint32 mainMask = 3U | (3U << 2) | (3U << (2 * (pipe + 5)));
	uint32 ddiMask = 3U << (2 * (tcPort + 2));
	return (main & mainMask) == mainMask && (ddi & ddiMask) == ddiMask ? B_OK : B_BUSY;
}
#endif
