// SPDX-License-Identifier: MIT
// Host fixture for the screen-dependent admission checks in Mesa patch 0072.
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>

using bigtime_t = int64_t;
constexpr int B_OK = 0;
constexpr int B_RGB32 = 1;
constexpr int B_TIMING_INTERLACED = 2;
struct screen_id { int id; };
constexpr screen_id B_MAIN_SCREEN_ID = {0};

struct BRect {
	float left, top, right, bottom;
	BRect(float l, float t, float r, float b)
		: left(l), top(t), right(r), bottom(b) {}
	bool operator!=(const BRect& other) const
	{
		return left != other.left || top != other.top || right != other.right
			|| bottom != other.bottom;
	}
};

struct display_timing {
	unsigned pixel_clock = 138780;
	unsigned h_display = 1920, h_sync_start = 1968, h_sync_end = 2000, h_total = 2080;
	unsigned v_display = 1080, v_sync_start = 1083, v_sync_end = 1088, v_total = 1112;
	unsigned flags = 0;
};

struct display_mode {
	display_timing timing;
	unsigned space = B_RGB32, virtual_width = 1920, virtual_height = 1080;
	unsigned h_display_start = 0, v_display_start = 0;
};

struct BScreen {
	display_mode mode;
	bool IsValid() const { return true; }
	screen_id ID() const { return B_MAIN_SCREEN_ID; }
	BRect Frame() const { return BRect(0, 0, 1919, 1079); }
	int GetMode(display_mode* out) const { *out = mode; return B_OK; }
};

#include "geometry.inc"
#include "enabled.inc"

int
main()
{
	const char* key = "RENKUOS_WSI_PHASE";
	assert(unsetenv(key) == 0 && !Enabled());
	const char* disabled[] = {"", "0", "01", "true", "1 ", "yes"};
	for (const char* flag : disabled)
		assert(setenv(key, flag, 1) == 0 && !Enabled());
	assert(setenv(key, "1", 1) == 0 && Enabled());

	BScreen screen;
	renku_phase_slot slot = {};
	BRect rect(100, 100, 355, 355);
	assert(renku_phase_region(screen, rect, 256, 256, slot));
	assert(slot.x == 100 && slot.y == 100 && slot.delay == 6250);
	assert(!renku_phase_region(screen, rect, 255, 256, slot));
	assert(!renku_phase_region(screen, BRect(100.5, 100, 355.5, 355), 256, 256, slot));
	assert(!renku_phase_region(screen, BRect(100, 100, 356, 355), 257, 256, slot));
	assert(!renku_phase_region(screen, BRect(0, 810, 255, 1065), 256, 256, slot));
	screen.mode.timing.flags = B_TIMING_INTERLACED;
	assert(!renku_phase_region(screen, rect, 256, 256, slot));
	screen.mode.timing.flags = 0;
	screen.mode.timing.pixel_clock = 148500;
	assert(!renku_phase_region(screen, rect, 256, 256, slot));
}
