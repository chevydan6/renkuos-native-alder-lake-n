/*
 * Copyright 2026 RenkuOS GPU Development.
 * Distributed under the terms of the MIT License.
 */
#ifndef INTEL_EXTREME_ALDER_LAKE_HDMI_FIRMWARE_H
#define INTEL_EXTREME_ALDER_LAKE_HDMI_FIRMWARE_H

#include "intel_extreme.h"
#include <stddef.h>

struct AlderLakeHdmiFirmware {
	unsigned tcPort;
	unsigned preset;
	uint32 pixelClockKHz;
	uint32 referenceKHz;
	bool laneReversal;
	bool loadgenWorkaround;
#ifdef RENKUOS_N100_NATIVE_CLONE
	bool nativeClone;
#endif
};

// Extract only metadata needed by the HDMI sequence. The caller must have
// verified INTEL_GET_SHARED_INFO_LAYOUT before passing layoutCompatible.
// This first hardware path is restricted to the observed N100 revision.
static inline status_t
ReadAlderLakeHdmiFirmware(const intel_shared_info* info, bool layoutCompatible,
	port_index port, uint32 pixelClockKHz, AlderLakeHdmiFirmware* result)
{
	if (!layoutCompatible || info == NULL || result == NULL)
		return B_BAD_VALUE;
	// got_vbt reflects whether panel timing was found, not whether the VBT
	// child records were parsed. Validate those records independently below.
	if (!info->device_type.IsModel(INTEL_MODEL_ALDM)
		|| info->gpu_pci_vendor != 0x8086 || info->gpu_pci_device != 0x46d1
		|| info->gpu_pci_revision != 0
		|| info->vbt_bdb_version < 184
		|| info->vbt_child_device_size < offsetof(child_device_config, dvo_cfg) + 2
		|| info->device_config_count > B_COUNT_OF(info->device_configs)
		|| pixelClockKHz == 0 || pixelClockKHz > 340000)
		return B_BAD_VALUE;
	if (info->pll_info.reference_frequency != 19200
		&& info->pll_info.reference_frequency != 24000
		&& info->pll_info.reference_frequency != 38400)
		return B_BAD_VALUE;

	unsigned tcPort;
	uint8 dvo;
	if (port == INTEL_PORT_F) {
		tcPort = 1;
		dvo = DVO_PORT_HDMIF;
	} else if (port == INTEL_PORT_G) {
		tcPort = 2;
		dvo = DVO_PORT_HDMIG;
	} else
		return B_BAD_VALUE;

	const child_device_config* found = NULL;
	for (uint32 i = 0; i < info->device_config_count; i++) {
		const child_device_config& config = info->device_configs[i];
		if (config.dvo_port != dvo)
			continue;
		if (found != NULL)
			return B_BAD_VALUE;
		found = &config;
	}
	if (found == NULL || (found->device_type & DEVICE_TYPE_TMDS_DVI_SIGNALING) == 0)
		return B_BAD_VALUE;
	unsigned preset = found->device_id[3] & 0x1fU;
	if (preset >= 10)
		return B_BAD_VALUE;

	result->tcPort = tcPort;
	result->preset = preset;
	result->pixelClockKHz = pixelClockKHz;
	result->referenceKHz = info->pll_info.reference_frequency;
	result->laneReversal = found->lane_reversal;
	// Linux identifies ADL-N revision 0 as display stepping D0; the loadgen
	// workaround applies to steppings A0 through C0, not D0.
	result->loadgenWorkaround = false;
#ifdef RENKUOS_N100_NATIVE_CLONE
	result->nativeClone = false;
#endif
	return B_OK;
}

#endif
