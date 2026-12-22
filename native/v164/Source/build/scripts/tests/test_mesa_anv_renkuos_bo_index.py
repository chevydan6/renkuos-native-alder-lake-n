#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the actual RenkuOS ANV slot store and release with a fixed host table."""
import argparse
from pathlib import Path
import re
import subprocess
from tempfile import TemporaryDirectory


def definition(path, name):
    text = path.read_text()
    match = re.search(rf"^(?:static (?:inline )?)?(?:void|uint32_t|struct anv_bo \*)\n"
                      rf"{name}\([^\n]*\n(?:[^\n]*\n)*?^\}}", text, re.M)
    if not match:
        raise ValueError(f"Missing measured implementation {name}")
    return match[0]


HEAD = r"""
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define unlikely(a) (a)
#define ANV_RMV(...) ((void)0)
enum { INTEL_KMD_TYPE_XE, INTEL_KMD_TYPE_RENKUOS };
struct anv_bo {
   uint32_t gem_handle, renkuos_cache_index, refcount, free_index;
   bool from_host_ptr;
   struct anv_bo *slab_parent;
};
struct anv_bo_cache {
   pthread_mutex_t mutex;
   uint32_t renkuos_last_bo_index, renkuos_free_bo_index;
   struct anv_bo slots[16];
};
struct anv_device {
   struct anv_bo_cache bo_cache;
   struct { int kmd_type; } *info;
   struct { int alloc; } vk;
   uint32_t closed_wire_handle;
};
#define simple_mtx_lock pthread_mutex_lock
#define simple_mtx_unlock pthread_mutex_unlock
static bool p_atomic_dec_not_one(uint32_t *value)
{
   if (*value == 1)
      return false;
   assert(*value > 1);
   --*value;
   return true;
}
static void vk_free(void *alloc, void *bo) { (void)alloc; (void)bo; abort(); }
static void anv_slab_bo_free(struct anv_device *d, struct anv_bo *bo)
{ (void)d; (void)bo; abort(); }
static struct anv_bo *anv_device_lookup_bo(struct anv_device *d, uint32_t index)
{
   assert(index > 0 && index < 16);
   return &d->bo_cache.slots[index];
}
static void anv_bo_finish(struct anv_device *device, struct anv_bo *bo)
{
   assert(bo->gem_handle >= 60000);
   /* The retiring CPU slot is still unavailable while native teardown runs. */
   assert(device->bo_cache.renkuos_free_bo_index != bo->renkuos_cache_index);
   device->closed_wire_handle = bo->gem_handle;
}
"""

MAIN = r"""
int main(void)
{
   struct anv_device d = {
      .bo_cache.mutex = PTHREAD_MUTEX_INITIALIZER,
   };
   typeof(*d.info) info = { .kmd_type = INTEL_KMD_TYPE_RENKUOS };
   d.info = &info;
   for (uint32_t wire = 60000; wire < 460000; wire += 4) {
      struct anv_bo *slots[4];
      for (unsigned i = 0; i < 4; ++i) {
         struct anv_bo input = { .gem_handle = wire + i, .refcount = 1 };
         slots[i] = anv_renkuos_cache_store_bo(&d, &input);
         assert(slots[i]->gem_handle == wire + i);
         assert(anv_bo_cache_index(slots[i]) > 0 && anv_bo_cache_index(slots[i]) <= 4);
         struct anv_bo slab = { .slab_parent = slots[i] };
         assert(anv_bo_cache_index(&slab) == anv_bo_cache_index(slots[i]));
         for (unsigned earlier = 0; earlier < i; ++earlier)
            assert(slots[earlier] != slots[i]);
      }
      for (unsigned i = 0; i < 4; ++i) {
         ++slots[i]->refcount;
         anv_device_release_bo(&d, slots[i]);
         assert(slots[i]->refcount == 1);
         anv_device_release_bo(&d, slots[i]);
         assert(d.closed_wire_handle == wire + i);
         assert(slots[i]->refcount == 0);
      }
   }
   assert(d.bo_cache.renkuos_last_bo_index == 4);
   struct anv_bo non_renkuos = { .gem_handle = 99 };
   assert(anv_bo_cache_index(&non_renkuos) == 99);
   d.bo_cache.renkuos_last_bo_index = UINT32_MAX;
   d.bo_cache.renkuos_free_bo_index = 0;
   struct anv_bo input = { .gem_handle = 2000000000, .refcount = 1 };
   assert(anv_renkuos_cache_store_bo(&d, &input) == NULL);
   puts("400000 distinct native handles, four simultaneous slots, stable release and overflow checks");
}
"""


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    args = parser.parse_args()
    src = args.source / "src/intel/vulkan"
    parts = [HEAD, definition(src / "anv_private.h", "anv_bo_get_real"),
             definition(src / "anv_private.h", "anv_bo_cache_index"),
             definition(src / "anv_allocator.c", "anv_renkuos_cache_store_bo"),
             definition(src / "anv_allocator.c", "anv_device_release_bo"), MAIN]
    with TemporaryDirectory(prefix="renkuos-anv-bo-index-") as temporary:
        source = Path(temporary) / "test.c"
        executable = Path(temporary) / "test"
        source.write_text("\n".join(parts))
        subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-g",
                        "-pthread", "-fsanitize=undefined", source, "-o", executable], check=True)
        subprocess.run([executable], check=True)
