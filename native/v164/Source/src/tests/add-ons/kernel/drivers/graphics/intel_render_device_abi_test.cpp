#include <assert.h>
#include <string.h>

#include <RenderDevice.h>

int
main()
{
	const uint32_t structSize = sizeof(intel_render_device_info);
	assert(IntelRenderQueryRequestIsValid(1, structSize, structSize));
	assert(IntelRenderQueryRequestIsValid(1, structSize + 8, structSize + 8));
	assert(!IntelRenderQueryRequestIsValid(1, structSize - 1, structSize));
	assert(!IntelRenderQueryRequestIsValid(1, structSize, structSize - 1));
	assert(!IntelRenderQueryRequestIsValid(2, structSize, structSize));
	assert(!IntelRenderQueryRequestIsValid(1, structSize + 8, structSize));

	intel_render_device_info request = {};
	request.struct_size = structSize;
	request.abi_version = INTEL_RENDER_ABI_VERSION_1;
	intel_render_device_info result;
	memset(&result, 0xff, sizeof(result));
	assert(IntelRenderQueryBuildResult(&request, structSize, 0x8086, 0x46d1,
		3, 12, INTEL_RENDER_CAP_CPU_BUFFER_OBJECTS, 0, &result));
	assert(result.struct_size == structSize);
	assert(result.abi_version == INTEL_RENDER_ABI_VERSION_1);
	assert(result.vendor_id == 0x8086 && result.device_id == 0x46d1);
	assert(result.revision_id == 3 && result.graphics_generation == 12);
	assert(result.capabilities == INTEL_RENDER_CAP_CPU_BUFFER_OBJECTS
		&& result.engine_mask == 0);
	for (size_t i = 0; i < sizeof(result.reserved) / sizeof(result.reserved[0]); i++)
		assert(result.reserved[i] == 0);
	assert(IntelRenderQueryBuildResult(&request, structSize, 0x8086, 0x46d1,
		3, 12, INTEL_RENDER_CAP_CPU_BUFFER_OBJECTS | INTEL_RENDER_CAP_VM_BIND,
		0, &result));
	assert(result.capabilities == (INTEL_RENDER_CAP_CPU_BUFFER_OBJECTS
		| INTEL_RENDER_CAP_VM_BIND));
	const intel_render_device_info ordinary = result;
	assert(!IntelRenderAdmitPrivateRcs(false, 0, &result));
	assert(!IntelRenderAdmitPrivateRcs(true, 1000, &result));
	result.device_id++;
	assert(!IntelRenderAdmitPrivateRcs(true, 0, &result));
	result = ordinary;
	assert(IntelRenderAdmitPrivateRcs(true, 0, &result));
	assert(result.capabilities == (ordinary.capabilities
		| INTEL_RENDER_CAP_PRIVATE_RCS));
	assert(result.engine_mask == INTEL_RENDER_ENGINE_RENDER);
	assert(ordinary.engine_mask == 0);
	intel_render_device_info publicInfo = ordinary;
	assert(!IntelRenderAdmitPublicRcs(false, true, &publicInfo));
	publicInfo = ordinary;
	assert(!IntelRenderAdmitPublicRcs(true, false, &publicInfo));
	publicInfo = ordinary;
	assert(IntelRenderAdmitPublicRcs(true, true, &publicInfo));
	assert(publicInfo.capabilities == (ordinary.capabilities
		| INTEL_RENDER_CAP_QUEUE_SUBMIT | INTEL_RENDER_CAP_VALIDATED_RCS));
	assert((publicInfo.capabilities & INTEL_RENDER_CAP_PRIVATE_RCS) == 0);
	assert(publicInfo.engine_mask == INTEL_RENDER_ENGINE_RENDER);
	publicInfo = ordinary;
	publicInfo.device_id++;
	assert(!IntelRenderAdmitPublicRcs(true, true, &publicInfo));
	request.abi_version = 2;
	assert(!IntelRenderQueryBuildResult(&request, structSize, 0x8086, 0x46d1,
		3, 12, INTEL_RENDER_CAP_CPU_BUFFER_OBJECTS, 0, &result));

	intel_render_buffer_create create = {};
	create.struct_size = sizeof(create);
	create.abi_version = INTEL_RENDER_ABI_VERSION_1;
	create.size = 4097;
	assert(IntelRenderBufferCreateRequestIsValid(&create, sizeof(create)));
	assert(!IntelRenderBufferCreateRequestIsValid(&create, sizeof(create) - 1));
	create.flags = 1;
	assert(!IntelRenderBufferCreateRequestIsValid(&create, sizeof(create)));
	create.flags = 0;
	create.size = 0;
	assert(!IntelRenderBufferCreateRequestIsValid(&create, sizeof(create)));
	create.size = INTEL_RENDER_MAX_BUFFER_SIZE + 1;
	assert(!IntelRenderBufferCreateRequestIsValid(&create, sizeof(create)));
	create.size = 4097;
	create.abi_version = 2;
	assert(!IntelRenderBufferCreateRequestIsValid(&create, sizeof(create)));
	create.abi_version = INTEL_RENDER_ABI_VERSION_1;
	create.struct_size++;
	assert(!IntelRenderBufferCreateRequestIsValid(&create, sizeof(create)));

	intel_render_buffer_map map = {};
	map.struct_size = sizeof(map);
	map.abi_version = INTEL_RENDER_ABI_VERSION_1;
	map.handle = 1;
	assert(IntelRenderBufferMapRequestIsValid(&map, sizeof(map)));
	map.address = 1;
	assert(!IntelRenderBufferMapRequestIsValid(&map, sizeof(map)));
	map.address = 0;
	map.area_id = 1;
	assert(!IntelRenderBufferMapRequestIsValid(&map, sizeof(map)));
	map.area_id = 0;
	map.abi_version = 2;
	assert(!IntelRenderBufferMapRequestIsValid(&map, sizeof(map)));

	intel_render_buffer_reference reference = {};
	reference.struct_size = sizeof(reference);
	reference.abi_version = INTEL_RENDER_ABI_VERSION_1;
	reference.handle = 1;
	assert(IntelRenderBufferReferenceRequestIsValid(&reference,
		sizeof(reference)));
	reference.handle = 0;
	assert(!IntelRenderBufferReferenceRequestIsValid(&reference,
		sizeof(reference)));

	intel_render_vm_bind bind = {};
	bind.struct_size = sizeof(bind);
	bind.abi_version = INTEL_RENDER_ABI_VERSION_1;
	bind.handle = 1;
	bind.gpu_address = UINT64_C(0x100000000);
	assert(IntelRenderVmBindRequestIsValid(&bind, sizeof(bind)));
	assert(!IntelRenderVmBindRequestIsValid(&bind, sizeof(bind) - 1));
	bind.flags = ~INTEL_RENDER_VM_BIND_WRITABLE;
	assert(!IntelRenderVmBindRequestIsValid(&bind, sizeof(bind)));
	bind.flags = 0;
	bind.reserved = 1;
	assert(!IntelRenderVmBindRequestIsValid(&bind, sizeof(bind)));
	bind.reserved = 0;
	bind.handle = 0;
	assert(!IntelRenderVmBindRequestIsValid(&bind, sizeof(bind)));
	bind.handle = 1;
	bind.gpu_address++;
	assert(!IntelRenderVmBindRequestIsValid(&bind, sizeof(bind)));
	bind.gpu_address = UINT64_C(1) << 48;
	assert(!IntelRenderVmBindRequestIsValid(&bind, sizeof(bind)));
	bind.gpu_address = UINT64_C(0x100000000);
	bind.abi_version = 2;
	assert(!IntelRenderVmBindRequestIsValid(&bind, sizeof(bind)));

	intel_render_vm_null_range nullRange = {};
	nullRange.struct_size = sizeof(nullRange);
	nullRange.abi_version = INTEL_RENDER_ABI_VERSION_1;
	nullRange.gpu_address = UINT64_C(64) << 30;
	nullRange.size = UINT64_C(8) << 30;
	assert(IntelRenderVmNullRangeRequestIsValid(&nullRange,
		sizeof(nullRange)));
	assert(!IntelRenderVmNullRangeRequestIsValid(&nullRange,
		sizeof(nullRange) - 1));
	nullRange.flags = 1;
	assert(!IntelRenderVmNullRangeRequestIsValid(&nullRange,
		sizeof(nullRange)));
	nullRange.flags = 0;
	nullRange.reserved = 1;
	assert(!IntelRenderVmNullRangeRequestIsValid(&nullRange,
		sizeof(nullRange)));
	nullRange.reserved = 0;
	nullRange.size -= UINT64_C(2) << 20;
	assert(!IntelRenderVmNullRangeRequestIsValid(&nullRange,
		sizeof(nullRange)));
	nullRange.size = UINT64_C(8) << 30;
	nullRange.gpu_address += 4096;
	assert(!IntelRenderVmNullRangeRequestIsValid(&nullRange,
		sizeof(nullRange)));
	nullRange.gpu_address = (UINT64_C(1) << 48) - nullRange.size;
	assert(IntelRenderVmNullRangeRequestIsValid(&nullRange,
		sizeof(nullRange)));
	nullRange.gpu_address += UINT64_C(2) << 20;
	assert(!IntelRenderVmNullRangeRequestIsValid(&nullRange,
		sizeof(nullRange)));

	intel_render_queue_create queueCreate = {};
	queueCreate.struct_size = sizeof(queueCreate);
	queueCreate.abi_version = INTEL_RENDER_ABI_VERSION_1;
	assert(IntelRenderQueueCreateRequestIsValid(&queueCreate,
		sizeof(queueCreate)));
	assert(!IntelRenderQueueCreateRequestIsValid(&queueCreate,
		sizeof(queueCreate) - 1));
	queueCreate.flags = 1;
	assert(!IntelRenderQueueCreateRequestIsValid(&queueCreate,
		sizeof(queueCreate)));
	queueCreate.flags = 0;
	queueCreate.reserved = 1;
	assert(!IntelRenderQueueCreateRequestIsValid(&queueCreate,
		sizeof(queueCreate)));
	queueCreate.reserved = 0;
	queueCreate.handle = 1;
	assert(!IntelRenderQueueCreateRequestIsValid(&queueCreate,
		sizeof(queueCreate)));
	queueCreate.handle = 0;
	queueCreate.abi_version = 2;
	assert(!IntelRenderQueueCreateRequestIsValid(&queueCreate,
		sizeof(queueCreate)));

	intel_render_queue_reference queueReference = {};
	queueReference.struct_size = sizeof(queueReference);
	queueReference.abi_version = INTEL_RENDER_ABI_VERSION_1;
	queueReference.queue_handle = 7;
	assert(IntelRenderQueueReferenceRequestIsValid(&queueReference,
		sizeof(queueReference)));
	queueReference.queue_handle = 0;
	assert(!IntelRenderQueueReferenceRequestIsValid(&queueReference,
		sizeof(queueReference)));
	queueReference.queue_handle = 7;
	queueReference.reserved = 1;
	assert(!IntelRenderQueueReferenceRequestIsValid(&queueReference,
		sizeof(queueReference)));
	queueReference.reserved = 0;
	queueReference.struct_size++;
	assert(!IntelRenderQueueReferenceRequestIsValid(&queueReference,
		sizeof(queueReference)));

	intel_render_queue_submit queueSubmit = {};
	queueSubmit.struct_size = sizeof(queueSubmit);
	queueSubmit.abi_version = INTEL_RENDER_ABI_VERSION_1;
	queueSubmit.queue_handle = 7;
	queueSubmit.command_buffer_handle = 11;
	queueSubmit.command_offset = 8;
	queueSubmit.command_size = INTEL_RENDER_MAX_COMMAND_SIZE;
	assert(IntelRenderQueueSubmitRequestIsValid(&queueSubmit,
		sizeof(queueSubmit)));
	assert(!IntelRenderQueueSubmitRequestIsValid(&queueSubmit,
		sizeof(queueSubmit) - 1));
	queueSubmit.queue_handle = 0;
	assert(!IntelRenderQueueSubmitRequestIsValid(&queueSubmit,
		sizeof(queueSubmit)));
	queueSubmit.queue_handle = 7;
	queueSubmit.command_buffer_handle = 0;
	assert(!IntelRenderQueueSubmitRequestIsValid(&queueSubmit,
		sizeof(queueSubmit)));
	queueSubmit.command_buffer_handle = 11;
	queueSubmit.command_offset++;
	assert(!IntelRenderQueueSubmitRequestIsValid(&queueSubmit,
		sizeof(queueSubmit)));
	queueSubmit.command_offset = UINT64_MAX - 7;
	assert(!IntelRenderQueueSubmitRequestIsValid(&queueSubmit,
		sizeof(queueSubmit)));
	queueSubmit.command_offset = 8;
	queueSubmit.command_size = 0;
	assert(!IntelRenderQueueSubmitRequestIsValid(&queueSubmit,
		sizeof(queueSubmit)));
	queueSubmit.command_size = 6;
	assert(!IntelRenderQueueSubmitRequestIsValid(&queueSubmit,
		sizeof(queueSubmit)));
	queueSubmit.command_size = INTEL_RENDER_MAX_COMMAND_SIZE + 4;
	assert(!IntelRenderQueueSubmitRequestIsValid(&queueSubmit,
		sizeof(queueSubmit)));
	queueSubmit.command_size = 16;
	queueSubmit.flags = 1;
	assert(!IntelRenderQueueSubmitRequestIsValid(&queueSubmit,
		sizeof(queueSubmit)));
	queueSubmit.flags = 0;
	queueSubmit.failure_stage = INTEL_RENDER_QUEUE_FAILURE_OWNER_TRANSACTION;
	assert(!IntelRenderQueueSubmitRequestIsValid(&queueSubmit,
		sizeof(queueSubmit)));
	queueSubmit.failure_stage = INTEL_RENDER_QUEUE_FAILURE_NONE;
	queueSubmit.sequence = 1;
	assert(!IntelRenderQueueSubmitRequestIsValid(&queueSubmit,
		sizeof(queueSubmit)));
	queueSubmit.sequence = 0;
	queueSubmit.abi_version = 2;
	assert(!IntelRenderQueueSubmitRequestIsValid(&queueSubmit,
		sizeof(queueSubmit)));

	intel_render_queue_failure_info failureInfo = {};
	failureInfo.struct_size = sizeof(failureInfo);
	failureInfo.abi_version = INTEL_RENDER_ABI_VERSION_1;
	failureInfo.queue_handle = 7;
	assert(sizeof(intel_render_queue_submit) == 56);
	assert(IntelRenderQueueFailureInfoRequestIsValid(&failureInfo,
		sizeof(failureInfo)));
	assert(!IntelRenderQueueFailureInfoRequestIsValid(&failureInfo,
		sizeof(failureInfo) - 1));
	failureInfo.flags = INTEL_RENDER_QUEUE_FAILURE_INFO_STATUS_VALID;
	assert(!IntelRenderQueueFailureInfoRequestIsValid(&failureInfo,
		sizeof(failureInfo)));
	failureInfo.flags = 0;
	failureInfo.failure_stage = INTEL_RENDER_QUEUE_FAILURE_PREFLIGHT;
	assert(!IntelRenderQueueFailureInfoRequestIsValid(&failureInfo,
		sizeof(failureInfo)));
	failureInfo.failure_stage = INTEL_RENDER_QUEUE_FAILURE_NONE;
	failureInfo.queue_handle = 0;
	assert(!IntelRenderQueueFailureInfoRequestIsValid(&failureInfo,
		sizeof(failureInfo)));
	failureInfo.queue_handle = 7;
	failureInfo.abi_version = 2;
	assert(!IntelRenderQueueFailureInfoRequestIsValid(&failureInfo,
		sizeof(failureInfo)));

	intel_render_queue_scratch_submit scratchSubmit = {};
	assert(INTEL_RENDER_IOCTL_QUEUE_SUBMIT == UINT32_C(0x91504e4b));
	assert(INTEL_RENDER_IOCTL_QUEUE_SUBMIT_SCRATCH == UINT32_C(0x91504e4e));
	assert(!IntelRenderQueueRequiresAdmission(
		INTEL_RENDER_IOCTL_QUEUE_FAILURE_INFO));
	assert(IntelRenderQueueRequiresAdmission(INTEL_RENDER_IOCTL_QUEUE_CREATE));
	assert(IntelRenderQueueRequiresAdmission(INTEL_RENDER_IOCTL_QUEUE_DESTROY));
	assert(IntelRenderQueueRequiresAdmission(INTEL_RENDER_IOCTL_QUEUE_SUBMIT));
	assert(IntelRenderQueueRequiresAdmission(
		INTEL_RENDER_IOCTL_QUEUE_SUBMIT_SCRATCH));
	scratchSubmit.struct_size = 72;
	scratchSubmit.abi_version = INTEL_RENDER_ABI_VERSION_1;
	scratchSubmit.queue_handle = 7;
	scratchSubmit.command_buffer_handle = 11;
	scratchSubmit.command_offset = 8;
	scratchSubmit.command_size = 16;
	scratchSubmit.scratch_buffer_handle = 19;
	scratchSubmit.scratch_offset = 24;
	scratchSubmit.failure_stage = INTEL_RENDER_QUEUE_FAILURE_PREFLIGHT;
	assert(!IntelRenderQueueScratchSubmitRequestIsValid(&scratchSubmit,
		sizeof(scratchSubmit)));
	scratchSubmit.failure_stage = INTEL_RENDER_QUEUE_FAILURE_NONE;
	assert(sizeof(intel_render_queue_scratch_submit) == 72);
	assert(IntelRenderQueueScratchSubmitRequestIsValid(&scratchSubmit,
		sizeof(scratchSubmit)));
	assert(!IntelRenderQueueScratchSubmitRequestIsValid(&scratchSubmit,
		sizeof(scratchSubmit) - 1));
	scratchSubmit.struct_size++;
	assert(!IntelRenderQueueScratchSubmitRequestIsValid(&scratchSubmit,
		sizeof(scratchSubmit)));
	scratchSubmit.struct_size = 72;
	scratchSubmit.scratch_buffer_handle = 0;
	assert(!IntelRenderQueueScratchSubmitRequestIsValid(&scratchSubmit,
		sizeof(scratchSubmit)));
	scratchSubmit.scratch_buffer_handle = 19;
	scratchSubmit.scratch_offset++;
	assert(!IntelRenderQueueScratchSubmitRequestIsValid(&scratchSubmit,
		sizeof(scratchSubmit)));
	scratchSubmit.scratch_offset = INTEL_RENDER_MAX_BUFFER_SIZE - 8;
	assert(IntelRenderQueueScratchSubmitRequestIsValid(&scratchSubmit,
		sizeof(scratchSubmit)));
	scratchSubmit.scratch_offset = INTEL_RENDER_MAX_BUFFER_SIZE;
	assert(!IntelRenderQueueScratchSubmitRequestIsValid(&scratchSubmit,
		sizeof(scratchSubmit)));
	scratchSubmit.scratch_offset = 24;
	scratchSubmit.command_offset++;
	assert(!IntelRenderQueueScratchSubmitRequestIsValid(&scratchSubmit,
		sizeof(scratchSubmit)));
	// Keep both legacy transports at 16 KiB. Larger streams must be an
	// explicit private, distinct, whole-primary scratch submission.
	scratchSubmit.command_offset = 0;
	scratchSubmit.command_size = 95932;
	auto valid = [&]() {
		return IntelRenderQueueScratchSubmitRequestIsValid(&scratchSubmit,
			sizeof(scratchSubmit));
	};
	assert(!valid());
	scratchSubmit.flags = INTEL_RENDER_SCRATCH_LINEAR_PRIMARY;
	assert(valid());
	scratchSubmit.command_offset = 8;
	assert(!valid());
	scratchSubmit.command_offset = 0;
	scratchSubmit.command_buffer_handle = 19;
	assert(!valid());
	scratchSubmit.command_buffer_handle = 11;
	scratchSubmit.command_size = INTEL_RENDER_MAX_LINEAR_PRIMARY_SIZE;
	assert(valid());
	scratchSubmit.command_size += 4;
	assert(!valid());
	scratchSubmit.command_size = INTEL_RENDER_MAX_COMMAND_SIZE;
	assert(!valid());
	scratchSubmit.command_size += 4;
	assert(valid());
	scratchSubmit.flags |= 2;
	assert(!valid());
	return 0;
}
