// SPDX-License-Identifier: MIT

#undef NDEBUG
#include <assert.h>
#include <stdio.h>

#define RENKUOS_N100_NATIVE_CLONE 1
#include "AlderLakeNativeClone.h"
#include "AlderLakeClonePlaneProgrammer.h"
#include "AlderLakeHdmiPipe.h"


static void
TestSelection()
{
	display_mode mode = {};
	mode.timing = {138780, 1920, 1968, 2000, 2080, 1080, 1083, 1088, 1112,
		B_POSITIVE_VSYNC};
	mode.space = B_RGB32;
	mode.virtual_width = 1920;
	mode.virtual_height = 1080;
	edid1_info panel = {}, sink = {};
	panel.display.input_type = sink.display.input_type = 1;
	panel.version = {1, 4};
	sink.version = {1, 3};
	panel.vendor = {"CMN", 0x144f, 0, 13, 2022};
	sink.vendor = {"VCS", 0x1145, 4527409, 0, 2021};
	panel.detailed_monitor[0].monitor_desc_type = EDID1_IS_DETAILED_TIMING;
	panel.detailed_monitor[0].data.detailed_timing = {13878, 1920, 160, 1080, 32,
		48, 32, 3, 5, 309, 173, 0, 0, 0, 0, 0, 0};
	panel.detailed_monitor[0].data.detailed_timing.sync = 3;
	panel.detailed_monitor[0].data.detailed_timing.misc = 2;
	sink.detailed_monitor[0].monitor_desc_type = EDID1_IS_DETAILED_TIMING;
	edid1_detailed_timing& d = sink.detailed_monitor[0].data.detailed_timing;
	d = {14850, 1920, 280, 1080, 45, 88, 44, 4, 5, 960, 540, 0, 0, 0, 0, 0, 0};
	d.sync = d.misc = 3;
	sink.detailed_monitor[2].monitor_desc_type = EDID1_MONITOR_RANGES;
	sink.detailed_monitor[2].data.monitor_range = {50, 76, 30, 80, 16};

	auto test = [&](bool expected, uint32 reference, uint32 ceiling) {
		display_timing copy = mode.timing;
		const char* reason = SelectNativeCloneTiming(mode, panel, sink,
			reference, 25000, ceiling, copy);
		assert((reason == NULL) == expected);
		if (expected) {
			assert(copy.pixel_clock == 148500 && copy.h_total == 2200
				&& copy.v_total == 1125 && copy.h_sync_start == 2008
				&& copy.h_sync_end == 2052 && copy.v_sync_start == 1084
				&& copy.v_sync_end == 1089
				&& copy.flags == (B_POSITIVE_HSYNC | B_POSITIVE_VSYNC));
			assert(mode.timing.pixel_clock == 138780 && mode.timing.h_total == 2080);
		} else
			assert(memcmp(&copy, &mode.timing, sizeof(copy)) == 0);
	};
	test(true, 38400, 350000);
	test(false, 24000, 350000);
	test(false, 38400, 148499);
#define REJECT(field) do { \
		field ^= 1; \
		test(false, 38400, 350000); \
		field ^= 1; \
	} while (0)
	REJECT(mode.timing.pixel_clock);
	REJECT(mode.timing.v_total);
	REJECT(mode.timing.h_sync_start);
	REJECT(mode.timing.flags);
	REJECT(mode.space);
	REJECT(mode.h_display_start);
	REJECT(mode.virtual_height);
	REJECT(panel.vendor.prod_id);
	REJECT(panel.detailed_monitor[0].data.detailed_timing.h_active);
	REJECT(sink.display.input_type);
	REJECT(sink.vendor.serial);
	REJECT(sink.detailed_monitor[0].monitor_desc_type);
	REJECT(d.h_active);
	REJECT(d.v_blank);
	REJECT(d.pixel_clock);
	REJECT(d.h_sync_off);
	REJECT(d.v_sync_width);
	REJECT(d.interlaced);
	REJECT(d.stereo);
	REJECT(d.sync);
	REJECT(d.misc);
	REJECT(sink.detailed_monitor[2].data.monitor_range.max_clock);
#undef REJECT
	test(true, 38400, 350000);
}


static AlderLakeClonePlan
TestPlan()
{
	AlderLakeCloneInput in = {};
	in.sourceControl = 0x94000008;
	in.sourceColor = 0x2000;
	in.sourceStride = 120;
	in.sourceSize = 0x0437077f;
	in.sourcePipeSize = 0x077f0437;
	in.sourceWm0 = 0x80004010;
	in.sourceSagv = 0x80008020;
	in.sourceHTotal = (2079U << 16) | 1919;
	in.targetHTotal = (2199U << 16) | 1919;
	in.sourceVTotal = (1111U << 16) | 1079;
	in.targetVTotal = (1124U << 16) | 1079;
	assert(DecodeAlderLakeComboPixelFloor(0xb555a5, 0x88, 38400, 0x41cac, 0x80000,
		&in.sourcePixelFloorKHz) == B_OK);
	assert(in.sourcePixelFloorKHz == 138724);
	in.targetPixelCeilKHz = 148501;
	in.allocationBytes = in.apertureBytes = 7680 * 1080;
	in.width = 1920;
	in.height = 1080;
	in.bytesPerRow = 7680;
	in.mbusControl = 0x1c000000;
	in.poweredSlices = 15;
	in.activePipes = 3;
	in.ddbCount = 32;
	in.ddb[0] = 0x07ff0000;
	AlderLakeClonePlan plan;
	assert(BuildAlderLakeClonePlan(in, &plan) == B_BAD_VALUE);
	in.nativeClone = true;
	assert(BuildAlderLakeClonePlan(in, &plan) == B_OK);
	assert(plan.wm0 == 0x80008021 && plan.sagv == 0x8000c031 && plan.minimumBlocks == 55);
	const uint32 fields[] = {1U, 1U << 16};
	for (uint32 bit : fields) {
		uint32* totals[] = {&in.sourceHTotal, &in.sourceVTotal, &in.targetHTotal,
			&in.targetVTotal};
		for (uint32* total : totals) {
			*total ^= bit;
			assert(BuildAlderLakeClonePlan(in, &plan) == B_BAD_VALUE);
			*total ^= bit;
		}
	}
	uint32* clocks[] = {&in.sourcePixelFloorKHz, &in.targetPixelCeilKHz};
	for (uint32* clock : clocks) {
		(*clock)++;
		assert(BuildAlderLakeClonePlan(in, &plan) == B_BAD_VALUE);
		(*clock)--;
	}
	in.ddb[8] = in.ddb[0];
	assert(BuildAlderLakeClonePlan(in, &plan) == B_BUSY);
	in.ddb[8] = 0;
	in.sourceSagv = 0x803fdfff;
	assert(BuildAlderLakeClonePlan(in, &plan) == B_BAD_VALUE);
	in.sourceSagv = 0x80008020;
	in.targetHTotal = in.sourceHTotal;
	in.targetVTotal = in.sourceVTotal;
	assert(BuildAlderLakeClonePlan(in, &plan) == B_BAD_VALUE);
	in.nativeClone = false;
	AlderLakeClonePlan legacy;
	in.targetPixelCeilKHz = 138781;
	assert(BuildAlderLakeClonePlan(in, &legacy) == B_OK);
	return plan;
}


// Reject access outside B. Inject a single failed write at each step, retry
// cleanup, then compare the complete saved state.
struct FakePipe {
	uint32 values[0x11000 / 4];
	unsigned writes;
	unsigned failure;
	uint32 frame;

	static uint32& Register(void* cookie, uint32 offset)
	{
		assert((offset & 3) == 0);
		assert((offset >= 0x61000 && offset <= 0x6101c)
			|| (offset >= 0x68974 && offset <= 0x68a80)
			|| (offset >= 0x71008 && offset <= 0x7127c));
		return ((FakePipe*)cookie)->values[(offset - 0x61000) / 4];
	}

	static status_t Read(void* cookie, uint32 offset, uint32* value)
	{
		*value = Register(cookie, offset);
		if (offset == 0x71008 && (*value & 0x80000000))
			*value |= 0x40000000;
		if (offset == 0x71040)
			*value = ++((FakePipe*)cookie)->frame;
		return B_OK;
	}

	static status_t Write(void* cookie, uint32 offset, uint32 value)
	{
		FakePipe* pipe = (FakePipe*)cookie;
		if (++pipe->writes == pipe->failure)
			return B_ERROR;
		Register(cookie, offset) = value;
		return B_OK;
	}

	static void Pause(void*) {}
};


static unsigned
TestReversal(const AlderLakeClonePlan& plan, unsigned failure)
{
	static FakePipe fake;
	memset(&fake, 0, sizeof(fake));
	fake.failure = failure;
	for (unsigned i = 0; i < 6; i++)
		fake.values[i] = i + 1;
	FakePipe::Register(&fake, 0x71030) = 0x010000e0;
	FakePipe::Register(&fake, 0x71240) = 0x4007;
	static FakePipe saved;
	saved = fake;
	AlderLakeTypeCIO io = {&fake, FakePipe::Read, FakePipe::Write, FakePipe::Pause};
	AlderLakeHdmiPipe pipe(io, 1, 2);
	AlderLakeClonePlaneProgrammer clone(io, 2);
	AlderLakeHdmiTiming timing = {1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125};
	status_t status = pipe.Prepare(timing);
	if (status == B_OK) {
		assert(fake.values[0] == ((2199U << 16) | 1919));
		assert(fake.values[3] == ((1124U << 16) | 1079));
		status = pipe.Enable();
	}
	if (status == B_OK)
		status = clone.Apply(plan);
	if (status == B_OK) {
		assert(FakePipe::Register(&fake, 0x71240) == plan.wm0);
		status = clone.Restore();
	}
	if (status == B_OK)
		status = pipe.Release();
	assert(status == (failure == 0 ? B_OK : B_ERROR));
	assert(clone.Restore() == B_OK && !clone.NeedsCleanup());
	assert(pipe.Release() == B_OK && !pipe.NeedsCleanup());
	assert(memcmp(saved.values, fake.values, sizeof(fake.values)) == 0);
	return fake.writes;
}


int
main()
{
	TestSelection();
	AlderLakeClonePlan plan = TestPlan();
	unsigned count = TestReversal(plan, 0);
	for (unsigned i = 1; i <= count; i++)
		TestReversal(plan, i);
	printf("Native clone selection, plan and %u write failures passed.\n", count);
	return 0;
}
