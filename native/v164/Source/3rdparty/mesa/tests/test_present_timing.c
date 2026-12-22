/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>

#include "util/u_atomic.h"
#include "present_readback.h"

#define B_OK 0
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))
typedef struct { uint32_t cpu_count; } system_info;
typedef struct { struct { uint32_t eax, ecx; } regs; } cpuid_info;
typedef struct { int64_t active_time; bool enabled; uint64_t current_frequency; } cpu_info;

static int64_t now;
static int32_t query_error;
static unsigned leaf = 6, aperf = 1;
static VkResult fence_status;
static unsigned presented;

int64_t
system_time(void)
{
   return ++now;
}

static int
get_system_info(system_info *info)
{
   info->cpu_count = 4;
   return B_OK;
}

static int
get_cpuid(cpuid_info *info, unsigned function, unsigned cpu)
{
   assert(cpu == 0 && (function == 0 || (function == 6 && leaf >= 6)));
   info->regs.eax = leaf;
   info->regs.ecx = aperf;
   return B_OK;
}

static int
get_cpu_info(unsigned first, unsigned count, cpu_info *info)
{
   assert(first == 0 && count == 4);
   info[0] = (cpu_info){1, true, UINT64_C(5000000000)};
   info[1] = (cpu_info){2, false, 999};
   info[2] = (cpu_info){3, true, 0};
   info[3] = (cpu_info){4, true, 1};
   return query_error;
}

#include "timing.inc"

static VkResult
wait_for_fence(VkDevice dev, uint32_t count, const VkFence *fences,
               VkBool32 all, uint64_t timeout)
{
   assert(dev && count == 1 && *fences && all && timeout == 123);
   return fence_status;
}

enum renku_present_result
renku_present_rgba(struct renku_presenter *presenter, const uint8_t *pixels,
                   size_t available, size_t stride, struct renku_present_timing *timing)
{
   assert(presenter && pixels && available == 4 && stride == 4);
   assert(!timing || timing->waited_us == now);
   ++presented;
   return RENKU_PRESENT_OK;
}

int
main(void)
{
   struct anv_renkuos_submit_log submits = {0};
   assert(!renkuos_reserve_submit_time(NULL));
   for (unsigned i = 0; i < 366; ++i)
      assert(renkuos_reserve_submit_time(&submits) == &submits.rows[i]);
   for (unsigned i = 0; i < 100000; ++i)
      assert(!renkuos_reserve_submit_time(&submits));
   assert(submits.count == 366);

   struct renku_present_log log = {0};
   leaf = 5;
   renku_init_cpu_trace(&log);
   assert(!log.aperf);
   leaf = 6;
   aperf = 0;
   renku_init_cpu_trace(&log);
   assert(!log.aperf);
   renku_sample_cpu(&log, 0);
   log.aperf = true;
   log.cpu_count = 5;
   renku_sample_cpu(&log, 0);
   log.cpu_count = 0;
   renku_sample_cpu(&log, 0);
   assert(now == 0);
   aperf = 1;
   renku_init_cpu_trace(&log);
   assert(log.aperf && log.cpu_count == 4 && ARRAY_SIZE(log.rows) == 180);
   for (; log.count < 180; ++log.count)
      renku_sample_cpu(&log, log.count);
   assert(now == 24 && ARRAY_SIZE(log.cpu) == 12);
   renku_dump_cpu_trace(&log);
   struct renku_present_log failed = {.cpu_count = 4, .aperf = true};
   query_error = -1;
   renku_sample_cpu(&failed, 16);
   assert(failed.cpu[1].status == -1 && failed.cpu[1].enabled == 0);

   uint8_t pixels[4] = {0};
   struct renku_present_readback image = {
      .memory = (VkDeviceMemory)1, .mapping = pixels, .allocation_size = 4,
      .stride = 4, .coherent = true, .completion = (VkFence)1,
      .timing = &log.rows[0],
   };
   struct renku_presenter *p = (struct renku_presenter *)1;
   fence_status = VK_TIMEOUT;
   assert(renku_wait_and_present((VkDevice)1, wait_for_fence, NULL, p, &image, 123) == VK_TIMEOUT);
   assert(!presented && image.timing->wait_us == 27 && image.timing->waited_us == 28);
   fence_status = VK_SUCCESS;
   assert(renku_wait_and_present((VkDevice)1, wait_for_fence, NULL, p, &image, 123) == VK_SUCCESS);
   assert(presented == 1 && now == 30);
   image.timing = NULL;
   assert(renku_wait_and_present((VkDevice)1, wait_for_fence, NULL, p, &image, 123) == VK_SUCCESS);
   assert(presented == 2 && now == 30);
   return 0;
}
