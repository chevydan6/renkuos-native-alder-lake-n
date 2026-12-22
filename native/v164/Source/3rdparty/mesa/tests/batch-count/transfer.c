// SPDX-License-Identifier: MIT
// Host-only failed submit. State pool contents and the transport are modeled.
#include "renkuos/anv_kmd_backend.c"

void mesa_log(enum mesa_log_level level, const char *tag, const char *format, ...) {}

static struct anv_physical_device physical = { .renkuos_private_rcs = true };
static struct anv_device dev = { .physical = &physical };
static struct anv_queue queue = { .device = &dev, .renkuos_queue_handle = 1 };
static struct anv_bo scratch = { .gem_handle = 99 };
static uint32_t words[23972], table[524288], surface[524288], dynamic[524288];
static unsigned calls;
static size_t command_bytes;
static bool joined;
static const char *scenario;
static bool mode(const char *name) { return !strcmp(scenario, name); }

int __ioctl(int fd, unsigned long opcode, void *data, size_t bytes);
int __ioctl(int fd, unsigned long opcode, void *data, size_t bytes)
{
   if (++calls == 1) {
      struct intel_render_queue_scratch_submit *s = data;
      if (opcode != INTEL_RENDER_IOCTL_QUEUE_SUBMIT_SCRATCH ||
          bytes != sizeof(*s) || s->command_size != command_bytes ||
          s->flags != (joined ? INTEL_RENDER_SCRATCH_LINEAR_PRIMARY : 0))
         abort();
      s->failure_stage = mode("stage") ? 26 : 36;
      if (mode("accepted")) s->sequence = 11;
      return B_BAD_DATA;
   }
   struct intel_render_queue_failure_info *f = data;
   if (calls != 2 || opcode != INTEL_RENDER_IOCTL_QUEUE_FAILURE_INFO ||
       bytes != sizeof(*f))
      abort();
   f->failure_stage = mode("stage") ? 26 : 36;
   f->flags = INTEL_RENDER_QUEUE_FAILURE_INFO_STATUS_VALID;
   f->operation_status = B_BAD_DATA;
   if (mode("wrongqueue")) ++f->queue_handle;
   if (mode("stale")) f->operation_status = B_OK;
   if (mode("badinfo")) return B_BAD_DATA;
   if (mode("cleanupstage")) f->cleanup_stage = 1;
   if (mode("cleanup")) f->cleanup_status = B_BAD_DATA;
   return B_OK;
}

static void bind_pool(struct anv_state_pool *pool, struct anv_bo *bo,
                      uint32_t handle, uint64_t address, void *map)
{
   bo->offset = address;
   bo->map = map;
   bo->gem_handle = handle;
   bo->size = bo->actual_size = sizeof(table);
   pool->block_pool.bos[0] = bo;
   pool->block_pool.nbos = 1;
}

int main(int argc, char **argv)
{
   if (argc != 2) return 1;
   joined = strncmp(argv[1], "single-", 7) != 0;
   scenario = joined ? argv[1] : argv[1] + 7;
   command_bytes = joined ? sizeof(words) : 270 * sizeof(*words);
   size_t used = 0;
   while (used < command_bytes) {
      ssize_t n = read(0, (uint8_t *)words + used, command_bytes - used);
      if (n <= 0) return 2;
      used += n;
   }
   struct anv_bo bindings = {0}, states = {0}, vertex = {0};
   struct anv_bo primary = { .gem_handle = 100, .size = sizeof(words),
                             .actual_size = sizeof(words), .map = words };
   bind_pool(&dev.binding_table_pool, &bindings, 5, 0xc0000000, table);
   bind_pool(&dev.internal_surface_state_pool, &states, 3, 0x100000000ull, surface);
   bind_pool(&dev.dynamic_state_pool, &vertex, 2, 0x3c0000000ull, dynamic);
   dev.workaround_address.bo = &scratch;
   const uint32_t descriptor[16] = {
      0x20097000, 0xe0000002, 0x00070001, 0x7f, 0, 0x100, 0, 0x09770000,
      0xfcc00000, 0xffffeffe
   };
   for (unsigned i = 0; i < 104; ++i) {
      for (unsigned j = 0; j < 2; ++j) {
         unsigned pos = 0x3000 + 128 * i + 64 * j;
         table[0x20000 / 4 + 8 * i + j] = 0x3ffe0000 + pos;
         memcpy(surface + pos / 4, descriptor, sizeof(descriptor));
      }
   }
   if (mode("short")) states.actual_size = 0x303f;
   if (mode("cross")) states.size = 0x307f;
   if (mode("missing")) states.map = NULL;
   if (mode("foreign")) bindings.offset += sizeof(table);
   struct anv_bo first = vertex;
   if (mode("second")) {
      first.offset -= sizeof(dynamic);
      first.gem_handle = 97;
      dev.dynamic_state_pool.block_pool.bos[0] = &first;
      dev.dynamic_state_pool.block_pool.bos[1] = &vertex;
      dev.dynamic_state_pool.block_pool.nbos = 2;
   }
   if (mode("ambiguous")) {
      dev.dynamic_state_pool.block_pool.bos[1] = &vertex;
      dev.dynamic_state_pool.block_pool.nbos = 2;
   }
   if (mode("handle")) vertex.gem_handle = 0;
   if (mode("outside")) table[0x20000 / 4 + 1] = 0xffffffc0;
   VkResult result = renkuos_queue_submit(&queue, &primary, 0, command_bytes, joined);
   return result == VK_ERROR_DEVICE_LOST && calls == 2 ? 0 : 3;
}
