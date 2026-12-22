// SPDX-License-Identifier: MIT
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
uint64_t anv_debug[4] = {0};
#define NEVER(fn) void fn(void) {fprintf(stderr,"unexpected call %s\n", #fn); abort();}
NEVER(_vk_device_report_lost)
NEVER(__vk_errorf)
NEVER(_errnop)
NEVER(_vk_queue_set_lost)
NEVER(anv_renkuos_host_sync_type)
_Bool debug_get_bool_option(const char *key, _Bool fallback)
{
   if ((strcmp(key, "RENKUOS_ANV_TRACE") && strcmp(key, "RENKUOS_ANV_TRANSFER_TRACE")) || fallback)
      abort();
   return getenv(key) != NULL;
}
NEVER(gfx12_batch_emit_return)
#ifdef TRANSFER_TEST
NEVER(vk_sync_signal_many)
NEVER(anv_bo_pool_alloc)
NEVER(anv_bo_pool_free)
#else
NEVER(mesa_log)
#endif
NEVER(os_time_get_absolute_timeout)
NEVER(system_time)
void vk_address_binding_report(void) {}
NEVER(vk_sync_reset)
NEVER(vk_sync_signal)
NEVER(anv_bo_vma_free)
NEVER(intel_device_info_compute_system_memory)
NEVER(vk_sync_wait_many)
void _simple_mtx_plain_init_once(void) {}
void util_call_once_data_slow(void) {}
int mtx_lock(void *p) {return 0;}
int mtx_unlock(void *p) {return 0;}
NEVER(anv_state_pool_free)
