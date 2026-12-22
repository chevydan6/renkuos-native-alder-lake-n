// SPDX-License-Identifier: MIT
#ifndef INTEL_EXTREME_ALDER_LAKE_NATIVE_CLONE_H
#define INTEL_EXTREME_ALDER_LAKE_NATIVE_CLONE_H

#include <Accelerant.h>
#include <edid.h>
#include <string.h>

#include "DekelHdmiPll.h"


static inline bool
MatchesCloneTiming(const edid1_detailed_timing& d, const display_timing& t)
{
	return !d.interlaced && !d.stereo && !d.h_border && !d.v_border
		&& d.pixel_clock * 10U == t.pixel_clock
		&& d.h_active == t.h_display && d.v_active == t.v_display
		&& d.h_active + d.h_blank == t.h_total && d.v_active + d.v_blank == t.v_total
		&& d.h_active + d.h_sync_off == t.h_sync_start
		&& d.h_active + d.h_sync_off + d.h_sync_width == t.h_sync_end
		&& d.v_active + d.v_sync_off == t.v_sync_start
		&& d.v_active + d.v_sync_off + d.v_sync_width == t.v_sync_end;
}


// The existing N100 firmware and port gates must already have succeeded.
// Return a fallback reason or commit only the port-local timing on success.
static inline const char*
SelectNativeCloneTiming(const display_mode& mode, const edid1_info& panel,
	const edid1_info& sink, uint32 reference, uint32 minimumClock, uint32 maximumClock,
	display_timing& target)
{
	const display_timing& t = mode.timing;
	if (mode.space != B_RGB32 || mode.virtual_width != 1920 || mode.virtual_height != 1080
		|| mode.h_display_start != 0 || mode.v_display_start != 0
		|| t.pixel_clock != 138780 || t.h_display != 1920 || t.h_sync_start != 1968
		|| t.h_sync_end != 2000 || t.h_total != 2080 || t.v_display != 1080
		|| t.v_sync_start != 1083 || t.v_sync_end != 1088 || t.v_total != 1112)
		return "source-mode";

	if (panel.display.input_type != 1 || panel.version.version != 1
		|| panel.version.revision != 4 || memcmp(panel.vendor.manufacturer, "CMN", 4) != 0
		|| panel.vendor.prod_id != 0x144f || panel.vendor.serial != 0
		|| panel.detailed_monitor[0].monitor_desc_type != EDID1_IS_DETAILED_TIMING
		|| !MatchesCloneTiming(panel.detailed_monitor[0].data.detailed_timing, t))
		return "panel-edid";

	// Match the panel flags as decoded by create_display_modes().
	const edid1_detailed_timing& source = panel.detailed_monitor[0].data.detailed_timing;
	uint32 flags = 0;
	if (source.sync == 3) {
		if (source.misc & 1)
			flags |= B_POSITIVE_HSYNC;
		if (source.misc & 2)
			flags |= B_POSITIVE_VSYNC;
	}
	if (t.flags != flags)
		return "source-sync";

	if (sink.display.input_type != 1 || sink.version.version != 1
		|| sink.version.revision != 3 || memcmp(sink.vendor.manufacturer, "VCS", 4) != 0
		|| sink.vendor.prod_id != 0x1145 || sink.vendor.serial != 4527409
		|| sink.detailed_monitor[0].monitor_desc_type != EDID1_IS_DETAILED_TIMING)
		return "sink-edid";

	// VCS DTD 0 (digital separate sync, +H/+V). Descriptor 2 advertises
	// 30..80 kHz, 50..76 Hz and 160 MHz, covering 67.5 kHz, 60 Hz, 148.5 MHz.
	const display_timing native = {148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125,
		B_POSITIVE_HSYNC | B_POSITIVE_VSYNC};
	const edid1_detailed_timing& d = sink.detailed_monitor[0].data.detailed_timing;
	if (!MatchesCloneTiming(d, native) || d.sync != 3 || d.misc != 3)
		return "sink-timing";
	if (sink.detailed_monitor[2].monitor_desc_type != EDID1_MONITOR_RANGES)
		return "sink-range";
	const edid1_monitor_range& range = sink.detailed_monitor[2].data.monitor_range;
	if (range.min_h != 30 || range.max_h != 80 || range.min_v != 50 || range.max_v != 76
		|| range.max_clock != 16)
		return "sink-range";

	DekelHdmiPllPlan pll;
	if (reference != 38400 || native.pixel_clock < minimumClock
		|| native.pixel_clock > maximumClock || native.pixel_clock > 165000
		|| BuildDekelHdmiPllPlan(native.pixel_clock, reference, &pll) != B_OK
		|| pll.dcoKHz != 8910000 || pll.highSpeedDivider != 3 || pll.secondaryDivider != 4)
		return "clock";

	target = native;
	return NULL;
}

#endif
