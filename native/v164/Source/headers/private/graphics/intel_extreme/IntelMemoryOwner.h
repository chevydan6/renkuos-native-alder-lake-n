// SPDX-License-Identifier: MIT
#ifndef INTEL_MEMORY_OWNER_H
#define INTEL_MEMORY_OWNER_H

#include <AGP.h>
#include <module.h>
#include <RenderBufferModule.h>
#include <IntelN100PciPower.h>
#include <IntelN100GtAck.h>
#include <IntelN100Forcewake.h>
#include <IntelN100BcsInventory.h>
#include <IntelN100ForcewakeGroup.h>
#include <IntelN100BcsReset.h>
#include <IntelN100ResetSafety.h>

#define INTEL_MEMORY_OWNER_MODULE_NAME "bus_managers/intel_memory_owner/v0"

// Private kernel interface. Addresses and leases must never be user input.
struct intel_memory_owner_resources {
	aperture_info aperture;
	area_id registers_area;
	addr_t registers;
};

struct intel_memory_owner_module_info {
	module_info info;
	status_t (*begin_display)(uint8 bus, uint8 device, uint8 function,
		uint64* lease, intel_memory_owner_resources* resources);
	status_t (*finish_display)(uint64 lease, bool initialized);
	// Revokes the lease even during initialization; never claims hardware idle
	// or frees retained mappings. In-flight operations finish under module pins.
	status_t (*release_display)(uint64 lease);
	status_t (*query)(uint64 lease, aperture_info* info);
	status_t (*allocate)(uint64 lease, size_t size, size_t alignment,
		uint32 flags, addr_t* base, phys_addr_t* physical);
	status_t (*free)(uint64 lease, addr_t base);
};

#define INTEL_MEMORY_OBSERVATION_MODULE_NAME "bus_managers/intel_memory_owner/v1"

// Controlled-boot, read-only observation admission. Coordinates participating
// clients only: NOT a system power hold, GT wakeref, or authorization for MMIO,
// command submission or DMA. v0 ABI and its display lifetime are unchanged.
// Kernel-owned pointers only. The caller must end every admitted numeric lease;
// close/exit must not reclaim the owner's permanently retained resources.
struct intel_memory_observation_module_info {
	module_info info;
	status_t (*begin_observation)(uint64* lease, IntelN100PciSnapshot* snapshot);
	status_t (*end_observation)(uint64 lease);
};

#define INTEL_GT_OBSERVATION_MODULE_NAME "bus_managers/intel_memory_owner/v2"

// Synchronous fixed-offset raw ACK inventory. Owns its observation lease until
// PCI retirement completes; accepts no lease/register/pointer input from users.
// No GT stores, request-bit manipulation, general MMIO or DMA authorization.
struct intel_gt_observation_module_info {
	module_info info;
	status_t (*observe_gt_ack)(IntelN100GtAckSample* sample);
};

#define INTEL_GT_HANDSHAKE_MODULE_NAME "bus_managers/intel_memory_owner/v3"
// Controlled-boot diagnostic transaction only. No engine access or DMA. An
// admitted call returns its diagnostic report even on failure. Unknown request
// ownership retains the report, numeric lease and operation pin until reboot.
struct intel_gt_handshake_module_info {
	module_info info;
	status_t (*run_handshake)(IntelN100Forcewake::Report* report);
};

#define INTEL_GT_ENGINE_INVENTORY_MODULE_NAME "bus_managers/intel_memory_owner/v4"
// Fixed raw BCS register inventory under held forcewake. No engine/ring stores,
// context, commands or DMA. Report follows v3 admission contract; register
// output commits only after successful sampling, release and final validation.
struct intel_gt_engine_inventory_module_info {
	module_info info;
	status_t (*sample_bcs)(IntelN100Forcewake::Report* report,
		IntelN100BcsInventory* inventory);
};
#define INTEL_GT_MEDIA_FUSE_MODULE_NAME "bus_managers/intel_memory_owner/v5"

// Fixed raw 0x9140 observation under the existing primary GT handshake.
// Output is published only after successful release and owner revalidation.
// v0-v4 layouts remain unchanged; this is not reset or all-domain forcewake.
struct intel_gt_media_fuse_module_info {
	module_info info;
	status_t (*sample_media_fuse)(IntelN100Forcewake::Report* report, uint32* rawFuse);
};
#define INTEL_GT_GROUP_HANDSHAKE_MODULE_NAME "bus_managers/intel_memory_owner/v6"
// Single-use, handshake-only diagnostic. A fresh fixed fuse capture precedes
// the group under the same retained operation pin. No reset/work callback.
struct intel_gt_group_handshake_module_info {
	module_info info;
	status_t (*run_group_handshake)(IntelN100Forcewake::Report* bootstrap,
		IntelN100ForcewakeGroup::Report* group, uint32* rawFuse);
};
#define INTEL_GT_BCS_RESET_MODULE_NAME "bus_managers/intel_memory_owner/v7"
// Fixed reset-only diagnostic. Shares the single-use group with v6: whichever
// endpoint is admitted first consumes it. No ring/context/DMA publication.
struct intel_gt_bcs_reset_module_info {
	module_info info;
	status_t (*reset_bcs)(IntelN100Forcewake::Report* bootstrap,
		IntelN100ForcewakeGroup::Report* group, IntelN100BcsReset::Report* reset,
		uint32* rawFuse);
};
#define INTEL_GT_RESET_SAFETY_MODULE_NAME "bus_managers/intel_memory_owner/v8"
// Read-only snapshot after the single-use v7 transaction. No hardware access.
struct intel_gt_reset_safety_module_info {
	module_info info;
	status_t (*read_reset_safety)(IntelN100ResetSafety* output);
};
// Memory-only GGTT sandbox. Private kernel pointers, never user input/output.
// No engine publication is allowed: end_set is valid only because these buffers
// can never be submitted through this interface. A future execution API needs
// an independent device-DMA/cache/retirement contract before reusing them.
#define INTEL_MEMORY_MAPPING_MODULE_NAME "bus_managers/intel_memory_owner/mapping/v1"
#define INTEL_MEMORY_MAPPING_COUNT 4
struct intel_memory_mapping_buffer {
	addr_t cpu_aperture; // CPU aperture alias, not ordinary RAM or a DMA address
	uint64 ggtt_offset; // GPU global virtual offset, not aperture BAR physical
	size_t size;
};
struct intel_memory_mapping_set {
	uint64 token;
	intel_memory_mapping_buffer buffers[INTEL_MEMORY_MAPPING_COUNT];
};
struct intel_memory_mapping_module_info {
	module_info info;
	// Fixed ring/batch/result/context backing sizes: 4K/4K/4K/64K. These are
	// diagnostic backing roles; this does not construct a valid hardware context.
	// Begin publishes nothing on failure; uncertain backing stays resident.
	status_t (*begin_set)(intel_memory_mapping_set* output);
	// Caller must stop all CPU access before end. Failure retains the record and
	// module; successful frees are recorded individually so retry cannot double free.
	status_t (*end_set)(uint64 token);
};

#endif
