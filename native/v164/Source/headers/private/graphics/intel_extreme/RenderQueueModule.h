/* SPDX-License-Identifier: MIT */
#ifndef INTEL_RENDER_QUEUE_MODULE_H
#define INTEL_RENDER_QUEUE_MODULE_H

#include <module.h>
#include <OS.h>
#include <SupportDefs.h>
#include <RenderDevice.h>

// Private, owner-resident RCS service. Queue handles are scoped to the same
// owner-checked buffer session used by the render-device ABI. submit() accepts
// a command BO range and an optional scratch BO location. It returns success
// only after hardware
// completion and resource retirement have been proven by the owner.
#define INTEL_RENDER_PRIVATE_QUEUE_MODULE_NAME \
	"bus_managers/intel_memory_owner/private_rcs_queue/v3"

struct intel_render_private_queue_module_info {
	module_info info;
	status_t (*create)(uint64 session, uint64* queueHandle);
	status_t (*destroy)(uint64 session, uint64 queueHandle);
	status_t (*submit)(uint64 session, uint64 queueHandle,
		uint64 commandBufferHandle, uint64 commandOffset, uint64 commandSize,
		uint64 scratchBufferHandle, uint64 scratchOffset,
		uint64* sequence, uint32* failureStage,
		intel_render_queue_failure_info* failureInfo);
	// Close queue admission for this session. A failure must retain queues and
	// their backing until their owner proves retirement or reset quiescence.
	status_t (*close_session)(uint64 session);
};

#endif // INTEL_RENDER_QUEUE_MODULE_H
