/*
 * Copyright 2026 RenkuOS GPU Development.
 * Distributed under the terms of the MIT License.
 */
#ifndef INTEL_EXTREME_TYPE_C_HDMI_TRANSCODER_H
#define INTEL_EXTREME_TYPE_C_HDMI_TRANSCODER_H

#include <SupportDefs.h>
#include <stddef.h>

// Register values only. Callers must validate the port-to-PHY mapping and
// power, clock and ownership state before any register access.
struct TypeCHdmiTranscoderPlan {
	uint32 clockSelect;
	uint32 functionDisabled;
	uint32 functionEnabled;
};

static inline status_t
BuildTypeCHdmiTranscoderPlan(unsigned ddiSelection, unsigned phySelection,
	unsigned bitsPerColor, bool positiveHSync, bool positiveVSync,
	TypeCHdmiTranscoderPlan* plan, bool dviCompatible = false)
{
	// The selections are one-based hardware encodings, not firmware DVO
	// identifiers. Zero means disconnected and must not be enabled.
	if (plan == NULL || ddiSelection < 1 || ddiSelection > 9
		|| phySelection < 1 || phySelection > 15
		|| (dviCompatible && bitsPerColor != 8))
		return B_BAD_VALUE;

	uint32 bpc;
	switch (bitsPerColor) {
		case 6: bpc = 2; break;
		case 8: bpc = 0; break;
		case 10: bpc = 1; break;
		case 12: bpc = 3; break;
		default: return B_BAD_VALUE;
	}

	uint32 function = (ddiSelection << 27) | (bpc << 20);
	if (dviCompatible)
		function |= 1U << 24;
	if (positiveHSync)
		function |= 1U << 16;
	if (positiveVSync)
		function |= 1U << 17;
	plan->clockSelect = phySelection << 28;
	plan->functionDisabled = function; // HDMI=0, DVI-compatible TMDS=1.
	plan->functionEnabled = function | (1U << 31);
	return B_OK;
}


static inline status_t
BuildAlderLakeMobileTypeCHdmiPlan(unsigned tcPort, unsigned bitsPerColor,
	bool positiveHSync, bool positiveVSync, TypeCHdmiTranscoderPlan* plan, bool dviCompatible = false)
{
	if (tcPort < 1 || tcPort > 4)
		return B_BAD_VALUE;
	// On display version 13, TC1..4 are logical DDI D..G and PHY F..I.
	return BuildTypeCHdmiTranscoderPlan(tcPort + 3, tcPort + 5,
		bitsPerColor, positiveHSync, positiveVSync, plan, dviCompatible);
}

#endif
