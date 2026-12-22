/*
 * Copyright 2026, RenkuOS contributors.
 * Distributed under the terms of the MIT License.
 */
#include <RenderDevice.h>


bool
IntelRenderQueryRequestIsValid(uint32_t abiVersion, uint32_t structSize,
	size_t bufferLength)
{
	return abiVersion == INTEL_RENDER_ABI_VERSION_1
		&& structSize >= sizeof(intel_render_device_info)
		&& bufferLength >= structSize;
}


bool
IntelRenderQueryBuildResult(const intel_render_device_info* request,
	size_t bufferLength, uint32_t vendorId, uint32_t deviceId,
	uint32_t revisionId, uint32_t graphicsGeneration, uint32_t capabilities,
	uint32_t engineMask,
	intel_render_device_info* result)
{
	if (request == NULL || result == NULL
		|| !IntelRenderQueryRequestIsValid(request->abi_version,
			request->struct_size, bufferLength)) {
		return false;
	}

	intel_render_device_info info = {};
	info.struct_size = request->struct_size;
	info.abi_version = INTEL_RENDER_ABI_VERSION_1;
	info.vendor_id = vendorId;
	info.device_id = deviceId;
	info.revision_id = revisionId;
	info.graphics_generation = graphicsGeneration;
	info.capabilities = capabilities;
	info.engine_mask = engineMask;
	*result = info;
	return true;
}


bool
IntelRenderAdmitPrivateRcs(bool enabled, uint32_t effectiveUid,
	intel_render_device_info* info)
{
	const uint32_t required = INTEL_RENDER_CAP_CPU_BUFFER_OBJECTS
		| INTEL_RENDER_CAP_VM_BIND;
	if (!enabled || effectiveUid != 0 || info == NULL
		|| info->vendor_id != 0x8086 || info->device_id != INTEL_RENDER_N100_DEVICE_ID
		|| info->graphics_generation != 12 || info->engine_mask != 0
		|| info->capabilities != required) {
		return false;
	}
	info->capabilities |= INTEL_RENDER_CAP_PRIVATE_RCS;
	info->engine_mask = INTEL_RENDER_ENGINE_RENDER;
	return true;
}


bool
IntelRenderAdmitPublicRcs(bool enabled, bool publicEnabled,
	intel_render_device_info* info)
{
	const uint32_t required = INTEL_RENDER_CAP_CPU_BUFFER_OBJECTS
		| INTEL_RENDER_CAP_VM_BIND;
	if (!enabled || !publicEnabled || info == NULL
		|| info->vendor_id != 0x8086 || info->device_id != INTEL_RENDER_N100_DEVICE_ID
		|| info->graphics_generation != 12 || info->engine_mask != 0
		|| info->capabilities != required) {
		return false;
	}
	info->capabilities |= INTEL_RENDER_CAP_QUEUE_SUBMIT
		| INTEL_RENDER_CAP_VALIDATED_RCS;
	info->engine_mask = INTEL_RENDER_ENGINE_RENDER;
	return true;
}


bool
IntelRenderBufferCreateRequestIsValid(const intel_render_buffer_create* request,
	size_t bufferLength)
{
	return request != NULL
		&& request->abi_version == INTEL_RENDER_ABI_VERSION_1
		&& request->struct_size >= sizeof(intel_render_buffer_create)
		&& bufferLength >= request->struct_size
		&& request->flags == 0
		&& request->reserved == 0
		&& request->size != 0
		&& request->size <= INTEL_RENDER_MAX_BUFFER_SIZE
		&& request->handle == 0
		&& request->allocation_size == 0;
}


bool
IntelRenderBufferReferenceRequestIsValid(
	const intel_render_buffer_reference* request, size_t bufferLength)
{
	return request != NULL
		&& request->abi_version == INTEL_RENDER_ABI_VERSION_1
		&& request->struct_size >= sizeof(intel_render_buffer_reference)
		&& bufferLength >= request->struct_size
		&& request->handle != 0
		&& request->reserved == 0;
}


bool
IntelRenderBufferMapRequestIsValid(const intel_render_buffer_map* request,
	size_t bufferLength)
{
	return request != NULL
		&& request->abi_version == INTEL_RENDER_ABI_VERSION_1
		&& request->struct_size >= sizeof(intel_render_buffer_map)
		&& bufferLength >= request->struct_size
		&& request->area_id == 0
		&& request->reserved == 0
		&& request->handle != 0
		&& request->address == 0
		&& request->size == 0;
}


bool
IntelRenderVmBindRequestIsValid(const intel_render_vm_bind* request,
	size_t bufferLength)
{
	return request != NULL
		&& request->abi_version == INTEL_RENDER_ABI_VERSION_1
		&& request->struct_size >= sizeof(intel_render_vm_bind)
		&& bufferLength >= request->struct_size
		&& (request->flags & ~INTEL_RENDER_VM_BIND_WRITABLE) == 0
		&& request->reserved == 0
		&& request->handle != 0
		&& (request->gpu_address & UINT64_C(4095)) == 0
		&& request->gpu_address < (UINT64_C(1) << 48);
}


bool
IntelRenderVmNullRangeRequestIsValid(
	const intel_render_vm_null_range* request, size_t bufferLength)
{
	const uint64_t limit = UINT64_C(1) << 48;
	return request != NULL
		&& request->abi_version == INTEL_RENDER_ABI_VERSION_1
		&& request->struct_size >= sizeof(intel_render_vm_null_range)
		&& bufferLength >= request->struct_size
		&& request->flags == 0 && request->reserved == 0
		&& request->size == INTEL_RENDER_VM_NULL_RANGE_SIZE
		&& (request->gpu_address
			& (INTEL_RENDER_VM_NULL_RANGE_ALIGNMENT - 1)) == 0
		&& request->gpu_address < limit
		&& request->size <= limit - request->gpu_address;
}


bool
IntelRenderQueueCreateRequestIsValid(
	const intel_render_queue_create* request, size_t bufferLength)
{
	return request != NULL
		&& request->abi_version == INTEL_RENDER_ABI_VERSION_1
		&& request->struct_size >= sizeof(intel_render_queue_create)
		&& bufferLength >= request->struct_size
		&& request->flags == 0
		&& request->reserved == 0
		&& request->handle == 0;
}


bool
IntelRenderQueueReferenceRequestIsValid(
	const intel_render_queue_reference* request, size_t bufferLength)
{
	return request != NULL
		&& request->abi_version == INTEL_RENDER_ABI_VERSION_1
		&& request->struct_size >= sizeof(intel_render_queue_reference)
		&& bufferLength >= request->struct_size
		&& request->reserved == 0
		&& request->reserved2 == 0
		&& request->queue_handle != 0;
}


bool
IntelRenderQueueSubmitRequestIsValid(
	const intel_render_queue_submit* request, size_t bufferLength)
{
	return request != NULL
		&& request->abi_version == INTEL_RENDER_ABI_VERSION_1
		&& request->struct_size >= sizeof(intel_render_queue_submit)
		&& bufferLength >= request->struct_size
		&& request->flags == 0
		&& request->failure_stage == INTEL_RENDER_QUEUE_FAILURE_NONE
		&& request->queue_handle != 0
		&& request->command_buffer_handle != 0
		&& request->command_offset <= INTEL_RENDER_MAX_BUFFER_SIZE
		&& (request->command_offset & UINT64_C(7)) == 0
		&& request->command_size != 0
		&& request->command_size <= INTEL_RENDER_MAX_COMMAND_SIZE
		&& (request->command_size & UINT64_C(3)) == 0
		&& request->command_size
			<= INTEL_RENDER_MAX_BUFFER_SIZE - request->command_offset
		&& request->sequence == 0;
}


bool
IntelRenderQueueScratchSubmitRequestIsValid(
	const intel_render_queue_scratch_submit* request, size_t bufferLength)
{
	return request != NULL
		&& request->struct_size == sizeof(intel_render_queue_scratch_submit)
		&& request->abi_version == INTEL_RENDER_ABI_VERSION_1
		&& bufferLength >= request->struct_size
		&& (request->flags == 0
			|| (request->flags == INTEL_RENDER_SCRATCH_LINEAR_PRIMARY
				&& request->command_offset == 0
				&& request->command_size > INTEL_RENDER_MAX_COMMAND_SIZE
				&& request->command_buffer_handle != request->scratch_buffer_handle))
		&& request->failure_stage == INTEL_RENDER_QUEUE_FAILURE_NONE
		&& request->queue_handle != 0
		&& request->command_buffer_handle != 0
		&& request->command_offset <= INTEL_RENDER_MAX_BUFFER_SIZE
		&& (request->command_offset & UINT64_C(7)) == 0
		&& request->command_size != 0
		&& request->command_size <= (request->flags == 0
			? INTEL_RENDER_MAX_COMMAND_SIZE : INTEL_RENDER_MAX_LINEAR_PRIMARY_SIZE)
		&& (request->command_size & UINT64_C(3)) == 0
		&& request->command_size
			<= INTEL_RENDER_MAX_BUFFER_SIZE - request->command_offset
		&& request->sequence == 0
		&& request->scratch_buffer_handle != 0
		&& (request->scratch_offset & UINT64_C(7)) == 0
		&& request->scratch_offset <= INTEL_RENDER_MAX_BUFFER_SIZE
			- sizeof(uint64_t);
}


bool
IntelRenderQueueFailureInfoRequestIsValid(
	const intel_render_queue_failure_info* request, size_t bufferLength)
{
	return request != NULL
		&& request->abi_version == INTEL_RENDER_ABI_VERSION_1
		&& request->struct_size >= sizeof(intel_render_queue_failure_info)
		&& bufferLength >= request->struct_size
		&& request->flags == 0
		&& request->failure_stage == INTEL_RENDER_QUEUE_FAILURE_NONE
		&& request->queue_handle != 0
		&& request->operation_status == 0
		&& request->operation_result == 0
		&& request->result_kind == INTEL_RENDER_QUEUE_FAILURE_RESULT_NONE
		&& request->detail_kind == INTEL_RENDER_QUEUE_FAILURE_DETAIL_NONE
		&& request->cleanup_stage == INTEL_RENDER_QUEUE_FAILURE_NONE
		&& request->cleanup_status == 0
		&& request->detail0 == 0
		&& request->detail1 == 0;
}
