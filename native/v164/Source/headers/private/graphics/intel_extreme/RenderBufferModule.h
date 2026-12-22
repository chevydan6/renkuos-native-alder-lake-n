// SPDX-License-Identifier: MIT
#ifndef INTEL_RENDER_BUFFER_MODULE_H
#define INTEL_RENDER_BUFFER_MODULE_H

#include <module.h>
#include <OS.h>
#include <SupportDefs.h>
#include <stddef.h>

// Process-owned pageable buffers. This module provides CPU mapping only; the
// separate VM module pins and maps BO pages but cannot publish a GPU root or
// authorize queue submission.
#define INTEL_RENDER_BUFFER_OBJECTS_MODULE_NAME \
	"bus_managers/intel_memory_owner/buffer_objects/v1"
struct intel_render_buffer_objects_module_info {
	module_info info;
	status_t (*open)(team_id owner, uint64* session);
	status_t (*close)(uint64 session);
	status_t (*create)(uint64 session, size_t size, uint64* handle,
		size_t* allocationSize);
	status_t (*destroy)(uint64 session, uint64 handle);
	status_t (*map)(uint64 session, uint64 handle, area_id* area,
		addr_t* address, size_t* size);
	status_t (*unmap)(uint64 session, uint64 handle);
};

// Per-client software VM binding for buffer-object sessions. The render-device
// ioctl ABI exposes backed BO bind/unbind and one driver-owned null VA range.
// Kernel-only root leases hold mappings stable and record whether root
// publication was attempted, confirmed, or retired. Range/copy helpers support
// queue validation. These callbacks do not publish page tables or submit work.
#define INTEL_RENDER_VM_BIND_MODULE_NAME \
	"bus_managers/intel_memory_owner/vm_bind/v4"
struct intel_render_vm_bind_module_info {
	module_info info;
	status_t (*bind)(uint64 session, uint64 handle, uint64 gpuAddress,
		uint32 flags);
	status_t (*unbind)(uint64 session, uint64 handle, bool deviceWrote);
	status_t (*acquire_root_page)(uint64 session, uint64* physicalAddress,
		uint64* lease);
	status_t (*release_root_page)(uint64 session, uint64 lease,
		bool retirementComplete);
	status_t (*begin_root_publication)(uint64 session, uint64 lease);
	status_t (*confirm_root_published)(uint64 session, uint64 lease);
	status_t (*cancel_root_publication)(uint64 session, uint64 lease);
	status_t (*confirm_root_retired)(uint64 session, uint64 lease);
	// Queue submission presents its own live token while it stages and validates.
	status_t (*check_dma_domain)(uint64 session, uint64 lease);
	status_t (*validate_gpu_range)(uint64 session, uint64 lease,
		uint64 gpuAddress, size_t length, bool deviceWrites);
	status_t (*copy_mapped_range)(uint64 session, uint64 lease,
		uint64 gpuAddress, void* destination, size_t length);
	status_t (*bind_null_range)(uint64 session, uint64 gpuAddress,
		uint64 size);
	status_t (*unbind_null_range)(uint64 session, uint64 gpuAddress,
		uint64 size);
};

#endif // INTEL_RENDER_BUFFER_MODULE_H
