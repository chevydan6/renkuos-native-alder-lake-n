// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "anv_kmd_backend.h"
#include "anv_private.h"
#include "vk_command_pool.h"
#include <RenderDevice.h>

extern VkResult renkuos_queue_exec_locked(struct anv_queue *, uint32_t,
  const struct vk_sync_wait*, uint32_t, struct anv_cmd_buffer **,
  uint32_t, const struct vk_sync_signal *, struct anv_query_pool *,
  uint32_t, struct anv_utrace_submit *);

static struct intel_device_info info = { .kmd_type = INTEL_KMD_TYPE_RENKUOS,
  .ver = 12, .verx10 = 120 };
static struct anv_instance instance;
static struct anv_physical_device physical = { .instance = &instance };
static struct anv_device device = { .info = &info, .physical = &physical };
static struct anv_queue_family family = { .engine_class = INTEL_ENGINE_CLASS_RENDER };
static struct anv_queue queue = { .device = &device };
static struct anv_bo bo[10];
static unsigned nodes, sources, releases;
static bool fail_pool;
static const char *scenario;
static bool scenario_is(const char *s) { return strcmp(scenario, s) == 0; }
static void *alloc(void *unused, size_t size, size_t alignment, VkSystemAllocationScope kind)
{
   return calloc(1, size);
}
static void release(void *unused, void *p) { free(p); }
static struct vk_command_pool pool = { .alloc = { .pfnAllocation = alloc, .pfnFree = release } };
static struct anv_cmd_buffer cmd = {
  .vk.base.device = &device.vk, .device = &device, .queue_family = &family, .vk.pool = &pool,
  .vk.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
};
VkResult anv_bo_pool_alloc(struct anv_bo_pool *pool, uint32_t requested, struct anv_bo **out)
{
   if (fail_pool) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   if (nodes >= ARRAY_SIZE(bo)) abort();
   unsigned cap = 4096;
   while (cap < requested) cap *= 2;
   struct anv_bo *b = &bo[nodes];
   b->gem_handle = ++nodes;
   b->size = cap;
   b->actual_size = cap;
   b->map = calloc(cap,1);
   b->offset = 0xffffeffeffeb0000ull - nodes * 0x1000000ull;
   *out = b;
   printf("alloc %u request=%u size=%u\n", nodes,requested,cap);
   return VK_SUCCESS;
}
void anv_bo_pool_free(struct anv_bo_pool *pool, struct anv_bo *b) {
   if (!b->map) abort();
   ++releases;
   free(b->map);
   b->map = NULL;
}
static void state(const char* what)
{
   printf("%s size=%llu end=%zu next=%zu total=%zu\n",what,
      (unsigned long long)cmd.batch.start_addr.bo->size,
      (size_t)(cmd.batch.end - cmd.batch.start),
      (size_t)(cmd.batch.next - cmd.batch.start),
      (size_t)cmd.total_batch_size);
}
/* Exercise the real queue callback with a synchronous host transport.
 * No command bytes are sent to a device. */
static unsigned submits, signals;
static struct anv_bo scratch = { .gem_handle = 100 };
static bool missing_sequence;

int __ioctl(int fd, unsigned long opcode, void *msg, size_t length);
int __ioctl(int fd, unsigned long opcode, void *msg, size_t length)
{
   struct intel_render_queue_scratch_submit *s = msg;
   if (++submits != 1 || opcode != INTEL_RENDER_IOCTL_QUEUE_SUBMIT_SCRATCH ||
       length != sizeof(*s) || s->struct_size != length || s->command_offset ||
       s->command_buffer_handle != nodes || releases ||
       s->queue_handle != 1 || s->scratch_buffer_handle != 100 ||
       s->scratch_offset || s->sequence || s->failure_stage)
      abort();
   if (nodes != sources + (sources > 1) ||
       s->flags != (s->command_size > INTEL_RENDER_MAX_COMMAND_SIZE
                     ? INTEL_RENDER_SCRATCH_LINEAR_PRIMARY : 0))
      abort();
   // Compare the contiguous command to each source run while all are alive.
   struct anv_bo *submitted = &bo[nodes - 1];
   size_t offset = 0;
   if (s->command_size > submitted->size) abort();
   list_for_each_entry(struct anv_batch_bo, part, &cmd.batch_bos, link) {
      const bool last = part->link.next == &cmd.batch_bos;
      size_t size = part->length - (last ? 0 : 12);
      if (size > s->command_size - offset ||
          memcmp((uint8_t *)submitted->map + offset, part->bo->map, size))
         abort();
      offset += size;
      if (offset & 7) {
         if (s->command_size - offset < 4 ||
             ((uint32_t *)submitted->map)[offset / 4] != 0)
            abort();
         offset += 4;
      }
   }
   if (offset != s->command_size) abort();
   if (!missing_sequence)
      s->sequence = 11;
   return 0;
}

VkResult vk_sync_signal_many(struct vk_device *dev, uint32_t count,
                             const struct vk_sync_signal *signal)
{
   if (dev != &device.vk || submits != 1 || missing_sequence ||
       ++signals != 1 || count || signal)
      abort();
   return VK_SUCCESS;
}

int main(int argc, char** argv)
{
   setvbuf(stdout,NULL,_IONBF,0);
   if (argc != 4) return 1;
   scenario = argv[3];
   missing_sequence = scenario_is("missing");
   const int dwords = atoi(argv[1]);
   const int empty = atoi(argv[2]);
   if (anv_cmd_buffer_init_batch_bo_chain(&cmd) != VK_SUCCESS) return 2;
   /* Model G's five BOs and 95,932-byte ANV counter with ordered host tags.
    * One two-dword reservation crosses the first allocation boundary,
    * leaving four bytes unused there. No game packets were captured.
    */
   // Recreate observed reservation boundaries with synthetic ordered tags.
   const unsigned lengths[] = {8176,8192,16372,32768,65524,131068,262104,370976};
   unsigned start = 0;
   for (int i = 0; i < dwords;) {
      unsigned n = dwords == 23970 && i == 2044 ? 2 : 1;
      if (dwords == 262119 && i == 2043) n = 3;
      if (dwords == 223773 && nodes > 0 && nodes < ARRAY_SIZE(lengths) &&
          i == start + (lengths[nodes - 1] - 12) / 4) {
         n = (bo[nodes - 1].size - lengths[nodes - 1]) / 4 + 1;
         start = i;
      }
      uint32_t *p = anv_batch_emit_dwords(&cmd.batch, n);
      if (!p) return 3;
      for (unsigned j = 0; j < n; j++) p[j] = i + j + 1;
      i += n;
   }
   state("recording");
   anv_cmd_buffer_end_batch_buffer(&cmd);
   state("ended");
   if (dwords == 223773) {
      unsigned index = 0;
      list_for_each_entry(struct anv_batch_bo, part, &cmd.batch_bos, link) {
         if (index >= ARRAY_SIZE(lengths) || part->length != lengths[index++])
            return 13;
      }
      if (index != ARRAY_SIZE(lengths)) return 14;
   }
   if(cmd.batch.end != cmd.batch.start + cmd.batch.start_addr.bo->size ||
      (cmd.batch.next - cmd.batch.start) % 8 ||
      ((uint32_t*)cmd.batch.next)[-1] != 0x05000000) return 4;
   struct intel_render_queue_submit req = {0};
   if (!anv_renkuos_prepare_queue_submit(1,1,65536,0,16384,&req)
      || anv_renkuos_prepare_queue_submit(1,1,65536,0,16388,&req)) return 5;
   struct anv_cmd_buffer *ptr = &cmd;
   const struct list_head saved = cmd.batch_bos;
   if (empty)
      list_inithead(&cmd.batch_bos);

   device.workaround_address.bo = &scratch;
   physical.renkuos_private_rcs = !scenario_is("public");
   sources = nodes;
   fail_pool = scenario_is("oom");
   if (!empty) {
      struct anv_batch_bo *first =
         list_first_entry(&cmd.batch_bos, struct anv_batch_bo, link);
      uint32_t *end = (uint32_t *)first->bo->map + first->length / 4;
      if (scenario_is("target")) end[-2] ^= 8;
      if (scenario_is("opcode")) end[-3] ^= 1;
      if (scenario_is("alias")) bo[1].gem_handle = bo[0].gem_handle;
      if (scenario_is("size")) cmd.total_batch_size += 4;
      if (scenario_is("tail")) ((uint32_t *)cmd.batch.next)[-1] = 0;
      if (scenario_is("secondary")) cmd.vk.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
      if (scenario_is("range")) first->bo->size = first->length - 4;
   }
   queue.renkuos_queue_handle = 1;
   VkResult result = renkuos_queue_exec_locked(&queue, 0, NULL, 1, &ptr,
                                               0, NULL, NULL, 0, NULL);
   if (empty)
      cmd.batch_bos = saved;
   anv_cmd_buffer_fini_batch_bo_chain(&cmd);
   if (releases != nodes) return 11;
   if (fail_pool)
      return !submits && !signals && result == VK_ERROR_OUT_OF_DEVICE_MEMORY ? 0 : 12;
   if (!empty && (scenario_is("ok") || missing_sequence)) {
      if (submits != 1) return 8;
      if (missing_sequence)
         return result == VK_ERROR_DEVICE_LOST && !signals ? 0 : 9;
      return result == VK_SUCCESS && signals == 1 ? 0 : 10;
   }
   if (submits || signals || result != VK_ERROR_FEATURE_NOT_PRESENT)
      return 6;
   return 0;
}
