// SPDX-License-Identifier: MIT
// Host check for patch 0086: empty draws are dropped on RenkuOS and draws
// over the kernel's limits are reported once.
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum intel_kmd_type { INTEL_KMD_TYPE_I915, INTEL_KMD_TYPE_RENKUOS };
struct intel_device_info { intel_kmd_type kmd_type; };
struct anv_device { const intel_device_info* info; };
struct anv_cmd_buffer { anv_device* device; };

static int log_lines;
static char last_log[512];
static void mesa_loge(const char* format, ...)
{
	va_list args;
	va_start(args, format);
	vsnprintf(last_log, sizeof(last_log), format, args);
	va_end(args);
	log_lines++;
}
static int p_atomic_xchg(int* v, int i) { int old = *v; *v = i; return old; }

#include "renkuos_skip_draw.inc"

int main()
{
	const intel_device_info renku = {INTEL_KMD_TYPE_RENKUOS}, i915 = {INTEL_KMD_TYPE_I915};
	anv_device renku_device = {&renku}, i915_device = {&i915};
	anv_cmd_buffer cb = {&renku_device}, other = {&i915_device};

	// Other kernels keep every draw.
	assert(!renkuos_skip_draw(&other, "vkCmdDraw", 0, 0, 0));
	assert(!renkuos_skip_draw(&other, "vkCmdDraw", 3, 4, 1));

	// Empty draws never reach the RenkuOS kernel.
	assert(renkuos_skip_draw(&cb, "vkCmdDraw", 0, 1, 0));
	assert(renkuos_skip_draw(&cb, "vkCmdDrawIndexed", 36, 0, 0));
	assert(renkuos_skip_draw(&cb, "vkCmdDraw", 0, 0, 5));

	// Draws within the limits pass silently.
	assert(!renkuos_skip_draw(&cb, "vkCmdDraw", 3, 1, 0));
	assert(!renkuos_skip_draw(&cb, "vkCmdDrawIndexed", 1u << 20, 1, 0));
	assert(log_lines == 0);

	// The first draw over a limit is kept (Vulkan requires it) and reported once.
	assert(!renkuos_skip_draw(&cb, "vkCmdDrawIndexed", (1u << 20) + 1, 1, 0));
	assert(log_lines == 1);
	assert(strstr(last_log, "vkCmdDrawIndexed") && strstr(last_log, "1048577")
		&& strstr(last_log, "1048576") && strstr(last_log, "device will be lost"));
	assert(!renkuos_skip_draw(&cb, "vkCmdDraw", 3, 2, 0));
	assert(!renkuos_skip_draw(&cb, "vkCmdDraw", 3, 1, 7));
	assert(log_lines == 1);
	printf("PASS RenkuOS empty-draw skip and limit report\n");
	return 0;
}
