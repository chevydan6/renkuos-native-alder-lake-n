/*
 * Copyright 2006-2010, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 */


#include "accelerant_protos.h"
#include "accelerant.h"
#include "DdiPolicy.h"


#undef TRACE
//#define TRACE_DPMS
#ifdef TRACE_DPMS
#	define TRACE(x...) _sPrintf("intel_extreme: " x)
#else
#	define TRACE(x...)
#endif

#define ERROR(x...) _sPrintf("intel_extreme: " x)
#define CALLED(x...) TRACE("CALLED %s\n", __PRETTY_FUNCTION__)


static status_t
enable_all_pipes(bool enable)
{
	// Go over each port and enable pipe/plane. A port that fails must not
	// keep the remaining ports dark; report the first failure afterwards.
	status_t status = ddi_power_ports(gInfo->ports, gInfo->port_count,
		[enable](Port* port) -> status_t {
			if (!port->IsConnected() || port->GetPipe() == NULL)
				return B_OK;
			return port->Power(enable);
		});

	read32(INTEL_DISPLAY_A_BASE);
		// flush the possibly cached PCI bus writes

	set_frame_buffer_base();
	return status;
}


static void
enable_lvds_panel(bool enable)
{
	bool hasPCH = (gInfo->shared_info->pch_info != INTEL_PCH_NONE);

	int controlRegister = hasPCH ? PCH_PANEL_CONTROL : INTEL_PANEL_CONTROL;
	int statusRegister = hasPCH ? PCH_PANEL_STATUS : INTEL_PANEL_STATUS;

	uint32 control = read32(controlRegister);
	uint32 panelStatus;

	if (enable) {
		if ((control & PANEL_CONTROL_POWER_TARGET_ON) == 0) {
			write32(controlRegister, control | PANEL_CONTROL_POWER_TARGET_ON
				/*| (hasPCH ? PANEL_REGISTER_UNLOCK : 0)*/);
		}

		if (!hasPCH) {
			do {
				panelStatus = read32(statusRegister);
			} while ((panelStatus & PANEL_STATUS_POWER_ON) == 0);
		}
	} else {
		if ((control & PANEL_CONTROL_POWER_TARGET_ON) != 0) {
			write32(controlRegister, (control & ~PANEL_CONTROL_POWER_TARGET_ON)
				/*| (hasPCH ? PANEL_REGISTER_UNLOCK : 0)*/);
		}

		if (!hasPCH)
		{
			do {
				panelStatus = read32(statusRegister);
			} while ((panelStatus & PANEL_STATUS_POWER_ON) != 0);
		}
	}
}


status_t
set_display_power_mode(uint32 mode)
{
	uint32 monitorMode = 0;
	status_t result = B_OK;
	bool useLegacyPll = !gInfo->shared_info->device_type.InGroup(INTEL_GROUP_ALD);

	if (mode == B_DPMS_ON) {
		if (useLegacyPll) {
			uint32 pll = read32(INTEL_DISPLAY_A_PLL);
			if ((pll & DISPLAY_PLL_ENABLED) == 0) {
				// reactivate PLL
				write32(INTEL_DISPLAY_A_PLL, pll);
				read32(INTEL_DISPLAY_A_PLL);
				spin(150);
				write32(INTEL_DISPLAY_A_PLL, pll | DISPLAY_PLL_ENABLED);
				read32(INTEL_DISPLAY_A_PLL);
				spin(150);
				write32(INTEL_DISPLAY_A_PLL, pll | DISPLAY_PLL_ENABLED);
				read32(INTEL_DISPLAY_A_PLL);
				spin(150);
			}

			pll = read32(INTEL_DISPLAY_B_PLL);
			if ((pll & DISPLAY_PLL_ENABLED) == 0) {
				// reactivate PLL
				write32(INTEL_DISPLAY_B_PLL, pll);
				read32(INTEL_DISPLAY_B_PLL);
				spin(150);
				write32(INTEL_DISPLAY_B_PLL, pll | DISPLAY_PLL_ENABLED);
				read32(INTEL_DISPLAY_B_PLL);
				spin(150);
				write32(INTEL_DISPLAY_B_PLL, pll | DISPLAY_PLL_ENABLED);
				read32(INTEL_DISPLAY_B_PLL);
				spin(150);
			}
		}

		// Finish turning on the other outputs even if one port fails.
		result = enable_all_pipes(true);
	}

	wait_for_vblank();

	switch (mode) {
		case B_DPMS_ON:
			monitorMode = DISPLAY_MONITOR_ON;
			break;
		case B_DPMS_SUSPEND:
			monitorMode = DISPLAY_MONITOR_SUSPEND;
			break;
		case B_DPMS_STAND_BY:
			monitorMode = DISPLAY_MONITOR_STAND_BY;
			break;
		case B_DPMS_OFF:
			monitorMode = DISPLAY_MONITOR_OFF;
			break;
	}

	//fixme: port DPMS programming should better be in Ports.cpp. Resetup..
	if (gInfo->head_mode & HEAD_MODE_A_ANALOG) {
		write32(INTEL_ANALOG_PORT, (read32(INTEL_ANALOG_PORT)
				& ~(DISPLAY_MONITOR_MODE_MASK | DISPLAY_MONITOR_PORT_ENABLED))
			| monitorMode
			| (mode != B_DPMS_OFF ? DISPLAY_MONITOR_PORT_ENABLED : 0));
	}

	//fixme: port DPMS programming should better be in Ports.cpp and is faulty. Resetup..
	if (false) {//gInfo->head_mode & HEAD_MODE_B_DIGITAL) {
		write32(INTEL_DIGITAL_PORT_B, (read32(INTEL_DIGITAL_PORT_B)
				& ~(/*DISPLAY_MONITOR_MODE_MASK |*/ DISPLAY_MONITOR_PORT_ENABLED))
			| (mode != B_DPMS_OFF ? DISPLAY_MONITOR_PORT_ENABLED : 0));
			// TODO: monitorMode?
	}

	if (mode != B_DPMS_ON) {
		status_t status = enable_all_pipes(false);
		if (status != B_OK) return status;
	}

	if (mode == B_DPMS_OFF && useLegacyPll) {
		write32(INTEL_DISPLAY_A_PLL, read32(INTEL_DISPLAY_A_PLL)
			| DISPLAY_PLL_ENABLED);
		write32(INTEL_DISPLAY_B_PLL, read32(INTEL_DISPLAY_B_PLL)
			| DISPLAY_PLL_ENABLED);

		read32(INTEL_DISPLAY_B_PLL);
			// flush the possibly cached PCI bus writes

		spin(150);
	}

	if ((gInfo->head_mode & HEAD_MODE_LVDS_PANEL) != 0)
		enable_lvds_panel(mode == B_DPMS_ON);

	read32(INTEL_DISPLAY_A_BASE);
		// flush the possibly cached PCI bus writes
	return result;
}


//	#pragma mark -


uint32
intel_dpms_capabilities(void)
{
	CALLED();
	return B_DPMS_ON | B_DPMS_SUSPEND | B_DPMS_STAND_BY | B_DPMS_OFF;
}


uint32
intel_dpms_mode(void)
{
	CALLED();
	return gInfo->shared_info->dpms_mode;
}


status_t
intel_set_dpms_mode(uint32 mode)
{
	CALLED();
	if (mode != B_DPMS_ON && mode != B_DPMS_STAND_BY
		&& mode != B_DPMS_SUSPEND && mode != B_DPMS_OFF)
		return B_BAD_VALUE;

	// Modesetting calls set_display_power_mode() while holding this same lock.
	// Lock only the public entry point to avoid recursively acquiring it.
	Autolock locker(gInfo->shared_info->accelerant_lock);
	if (!locker.IsLocked())
		return B_ERROR;

	status_t status = set_display_power_mode(mode);
	if (status == B_OK)
		gInfo->shared_info->dpms_mode = mode;
	return status;
}

