/*
 * Copyright 2026, RenkuOS contributors.
 * Distributed under the terms of the MIT License.
 */
#include "driver.h"
#include "device.h"

#include <KernelExport.h>
#include <OS.h>
#include <SupportDefs.h>
#include <driver_settings.h>
#include <team.h>
#include <kernel/lock.h> // <lock.h> resolves to the Intel graphics header.
#include <util/AutoLock.h>

#include <RenderBufferModule.h>
#include <RenderDevice.h>
#include <RenderQueueModule.h>

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>


struct intel_render_client {
	intel_info* device;
	team_id owner_team;
	uint64 buffer_session;
	int32 private_rcs_admitted;
	int32 queue_created;
	// Guards lastQueueFailureInfo: threads of the owner team may submit and
	// query on the same descriptor at once.
	mutex failureLock;
	intel_render_queue_failure_info lastQueueFailureInfo;
};


static int32
find_render_device(const char* name)
{
	for (int32 index = 0; gRenderDeviceNames[index] != NULL; index++) {
		if (strcmp(name, gRenderDeviceNames[index]) == 0)
			return index;
	}
	return -1;
}


static status_t
check_client_team(const intel_render_client& client)
{
	thread_info currentThread;
	status_t status = get_thread_info(find_thread(NULL), &currentThread);
	if (status != B_OK)
		return status;
	return currentThread.team == client.owner_team ? B_OK : B_NOT_ALLOWED;
}


static status_t
render_device_open(const char* name, uint32 /*flags*/, void** _cookie)
{
	if (name == NULL || _cookie == NULL)
		return B_BAD_VALUE;

	*_cookie = NULL;
	int32 index = find_render_device(name);
	if (index < 0 || gRenderDeviceInfo[index] == NULL)
		return B_BAD_VALUE;

	// The render query needs only immutable PCI data; it never initializes the
	// display accelerant or takes ownership of its shared open state.
	thread_info currentThread;
	status_t status = get_thread_info(find_thread(NULL), &currentThread);
	if (status != B_OK)
		return status;

	intel_render_client* client = (intel_render_client*)malloc(sizeof(*client));
	if (client == NULL)
		return B_NO_MEMORY;

	client->device = gRenderDeviceInfo[index];
	client->owner_team = currentThread.team;
	client->buffer_session = 0;
	client->private_rcs_admitted = 0;
	client->queue_created = 0;
	client->lastQueueFailureInfo = {};
	mutex_init(&client->failureLock, "intel render failure info");

	intel_render_buffer_objects_module_info* buffers = NULL;
	status = get_module(INTEL_RENDER_BUFFER_OBJECTS_MODULE_NAME,
		(module_info**)&buffers);
	if (status == B_OK) {
		status = buffers->open(client->owner_team, &client->buffer_session);
		put_module(INTEL_RENDER_BUFFER_OBJECTS_MODULE_NAME);
		if (status != B_OK)
			client->buffer_session = 0;
	}
	if (status != B_OK)
		dprintf("intel_extreme: render buffer service unavailable: %" B_PRId32
			"\n", status);
	*_cookie = client;
	return B_OK;
}


static status_t
render_device_close(void* /*data*/)
{
	return B_OK;
}


// Snapshot once per queue client. Counts cover the display lifetime, including
// ticks with no waiters. The display may have closed before the render device.
static void
log_vblank_counts(const intel_render_client& client)
{
	IntelN100Vblank state;
	{
		InterruptsSpinLocker locker(client.device->vblank_lock);
		state = client.device->vblank;
	}
	if (state.source == 0)
		return;

	dprintf("intel_extreme: vblank team=%" B_PRId32 " session=%" B_PRIu64
		" source=%c seen=%" PRIu64 ",%" PRIu64 ",%" PRIu64
		" accepted=%" PRIu64 ",%" PRIu64 ",%" PRIu64 " switches=%" PRIu64
		"\n", client.owner_team, client.buffer_session, 'A' + state.source - 1,
		state.seen[0], state.seen[1], state.seen[2], state.accepted[0],
		state.accepted[1], state.accepted[2], state.switches);
}


static status_t
render_device_free(void* data)
{
	if (data == NULL)
		return B_OK;
	intel_render_client& client = *(intel_render_client*)data;
	if (client.buffer_session != 0) {
		intel_render_private_queue_module_info* queues = NULL;
		status_t queueStatus = get_module(
			INTEL_RENDER_PRIVATE_QUEUE_MODULE_NAME, (module_info**)&queues);
		if (queueStatus == B_OK) {
			if (queues != NULL && queues->close_session != NULL) {
				status_t closeStatus = queues->close_session(
					client.buffer_session);
				if (closeStatus != B_OK) {
					dprintf("intel_extreme: private queue session close deferred: %"
						B_PRId32 "\n", closeStatus);
				}
			} else {
				dprintf("intel_extreme: private queue module ABI incomplete\n");
			}
			put_module(INTEL_RENDER_PRIVATE_QUEUE_MODULE_NAME);
		}

		intel_render_buffer_objects_module_info* buffers = NULL;
		status_t status = get_module(INTEL_RENDER_BUFFER_OBJECTS_MODULE_NAME,
			(module_info**)&buffers);
		if (status == B_OK) {
			status = buffers->close(client.buffer_session);
			put_module(INTEL_RENDER_BUFFER_OBJECTS_MODULE_NAME);
		}
		if (status != B_OK)
			dprintf("intel_extreme: render buffer session close failed: %" B_PRId32
				"\n", status);
	}
	if (atomic_get(&client.queue_created) != 0)
		log_vblank_counts(client);
	mutex_destroy(&client.failureLock);
	free(data);
	return B_OK;
}


static status_t
render_queue_ioctl(intel_render_client& client, uint32 opcode, void* buffer,
	size_t bufferLength)
{
	if (opcode != INTEL_RENDER_IOCTL_QUEUE_CREATE
		&& opcode != INTEL_RENDER_IOCTL_QUEUE_DESTROY
		&& opcode != INTEL_RENDER_IOCTL_QUEUE_SUBMIT
		&& opcode != INTEL_RENDER_IOCTL_QUEUE_SUBMIT_SCRATCH
		&& opcode != INTEL_RENDER_IOCTL_QUEUE_FAILURE_INFO) {
		return B_DEV_INVALID_IOCTL;
	}
	if (client.buffer_session == 0)
		return B_NO_INIT;
	if (IntelRenderQueueRequiresAdmission(opcode)
		&& atomic_get(&client.private_rcs_admitted) == 0) {
		return B_NOT_ALLOWED;
	}
	if (opcode == INTEL_RENDER_IOCTL_QUEUE_FAILURE_INFO) {
		if (bufferLength < sizeof(intel_render_queue_failure_info))
			return B_BAD_VALUE;
		intel_render_queue_failure_info request = {};
		if (user_memcpy(&request, buffer, sizeof(request)) < B_OK)
			return B_BAD_ADDRESS;
		if (!IntelRenderQueueFailureInfoRequestIsValid(&request, bufferLength))
			return B_BAD_VALUE;
		intel_render_queue_failure_info last;
		{
			MutexLocker locker(client.failureLock);
			last = client.lastQueueFailureInfo;
		}
		if (last.queue_handle != request.queue_handle
			|| last.failure_stage == INTEL_RENDER_QUEUE_FAILURE_NONE
			|| (last.flags & INTEL_RENDER_QUEUE_FAILURE_INFO_STATUS_VALID) == 0) {
			return B_BAD_VALUE;
		}
		return user_memcpy(buffer, &last, sizeof(last)) < B_OK
			? B_BAD_ADDRESS : B_OK;
	}

	intel_render_private_queue_module_info* queues = NULL;
	status_t status = get_module(INTEL_RENDER_PRIVATE_QUEUE_MODULE_NAME,
		(module_info**)&queues);
	if (status != B_OK)
		return status;
	if (queues == NULL) {
		put_module(INTEL_RENDER_PRIVATE_QUEUE_MODULE_NAME);
		return B_NO_INIT;
	}

	if (opcode == INTEL_RENDER_IOCTL_QUEUE_CREATE) {
		if (queues->create == NULL || queues->destroy == NULL) {
			status = B_NO_INIT;
		} else if (bufferLength < sizeof(intel_render_queue_create)) {
			status = B_BAD_VALUE;
		} else {
			intel_render_queue_create request = {};
			if (user_memcpy(&request, buffer, sizeof(request)) < B_OK) {
				status = B_BAD_ADDRESS;
			} else if (!IntelRenderQueueCreateRequestIsValid(&request,
					bufferLength)) {
				status = B_BAD_VALUE;
			} else {
				status = queues->create(client.buffer_session,
					&request.handle);
				if (status == B_OK && request.handle == 0)
					status = B_BAD_DATA;
				if (status == B_OK
					&& user_memcpy(buffer, &request, sizeof(request)) < B_OK) {
					status = queues->destroy(client.buffer_session,
						request.handle) == B_OK ? B_BAD_ADDRESS : B_ERROR;
				}
				if (status == B_OK)
					atomic_set(&client.queue_created, 1);
			}
		}
	} else if (opcode == INTEL_RENDER_IOCTL_QUEUE_DESTROY) {
		if (queues->destroy == NULL) {
			status = B_NO_INIT;
		} else if (bufferLength < sizeof(intel_render_queue_reference)) {
			status = B_BAD_VALUE;
		} else {
			intel_render_queue_reference request = {};
			if (user_memcpy(&request, buffer, sizeof(request)) < B_OK) {
				status = B_BAD_ADDRESS;
			} else if (!IntelRenderQueueReferenceRequestIsValid(&request,
					bufferLength)) {
				status = B_BAD_VALUE;
			} else {
				status = queues->destroy(client.buffer_session,
					request.queue_handle);
			}
		}
	} else {
		const bool withScratch = opcode == INTEL_RENDER_IOCTL_QUEUE_SUBMIT_SCRATCH;
		const size_t requestSize = withScratch
			? sizeof(intel_render_queue_scratch_submit)
			: sizeof(intel_render_queue_submit);
		if (queues->submit == NULL) {
			status = B_NO_INIT;
		} else if (bufferLength < requestSize) {
			status = B_BAD_VALUE;
		} else {
			intel_render_queue_scratch_submit request = {};
			intel_render_queue_submit legacy = {};
			void* const userRequest = withScratch ? (void*)&request : (void*)&legacy;
			if (user_memcpy(userRequest, buffer, requestSize) < B_OK) {
				status = B_BAD_ADDRESS;
			} else if (withScratch
				? !IntelRenderQueueScratchSubmitRequestIsValid(&request, bufferLength)
				: !IntelRenderQueueSubmitRequestIsValid(&legacy, bufferLength)) {
				status = B_BAD_VALUE;
			} else {
				if (!withScratch)
					memcpy(&request, &legacy, sizeof(legacy));
				intel_render_queue_failure_info failure = {};
				status = queues->submit(client.buffer_session,
					request.queue_handle, request.command_buffer_handle,
					request.command_offset, request.command_size,
					request.scratch_buffer_handle, request.scratch_offset,
					&request.sequence, &request.failure_stage, &failure);
				if (status == B_OK && request.sequence == 0)
					status = B_BAD_DATA;
				if (request.failure_stage != INTEL_RENDER_QUEUE_FAILURE_NONE
					&& (failure.queue_handle != request.queue_handle
						|| failure.failure_stage != request.failure_stage)) {
					failure = {};
				}
				{
					MutexLocker locker(client.failureLock);
					client.lastQueueFailureInfo = failure;
				}
				if ((status == B_OK || request.failure_stage
						!= INTEL_RENDER_QUEUE_FAILURE_NONE)
					&& user_memcpy(buffer, &request, requestSize) < B_OK)
					status = B_BAD_ADDRESS;
			}
		}
	}

	put_module(INTEL_RENDER_PRIVATE_QUEUE_MODULE_NAME);
	return status;
}


static bool
render_vm_bind_available()
{
	intel_render_vm_bind_module_info* vm = NULL;
	status_t status = get_module(INTEL_RENDER_VM_BIND_MODULE_NAME,
		(module_info**)&vm);
	if (status != B_OK)
		return false;
	bool available = vm != NULL && vm->bind != NULL && vm->unbind != NULL;
	put_module(INTEL_RENDER_VM_BIND_MODULE_NAME);
	return available;
}


static status_t
render_vm_bind_ioctl(intel_render_client& client, uint32 opcode, void* buffer,
	size_t bufferLength)
{
	if (client.buffer_session == 0)
		return B_NO_INIT;

	intel_render_vm_bind_module_info* vm = NULL;
	status_t status = get_module(INTEL_RENDER_VM_BIND_MODULE_NAME,
		(module_info**)&vm);
	if (status != B_OK)
		return status;
	if (vm == NULL) {
		put_module(INTEL_RENDER_VM_BIND_MODULE_NAME);
		return B_NO_INIT;
	}

	if (opcode == INTEL_RENDER_IOCTL_VM_BIND) {
		if (vm->bind == NULL || vm->unbind == NULL) {
			status = B_NO_INIT;
		} else if (bufferLength < sizeof(intel_render_vm_bind)) {
			status = B_BAD_VALUE;
		} else {
			intel_render_vm_bind request = {};
			if (user_memcpy(&request, buffer, sizeof(request)) < B_OK) {
				status = B_BAD_ADDRESS;
			} else if (!IntelRenderVmBindRequestIsValid(&request,
					bufferLength)) {
				status = B_BAD_VALUE;
			} else {
				status = vm->bind(client.buffer_session, request.handle,
					request.gpu_address, request.flags);
			}
		}
	} else if (opcode == INTEL_RENDER_IOCTL_VM_BIND_NULL
		|| opcode == INTEL_RENDER_IOCTL_VM_UNBIND_NULL) {
		if (opcode == INTEL_RENDER_IOCTL_VM_BIND_NULL
			? vm->bind_null_range == NULL : vm->unbind_null_range == NULL) {
			status = B_NO_INIT;
		} else if (bufferLength < sizeof(intel_render_vm_null_range)) {
			status = B_BAD_VALUE;
		} else {
			intel_render_vm_null_range request = {};
			if (user_memcpy(&request, buffer, sizeof(request)) < B_OK) {
				status = B_BAD_ADDRESS;
			} else if (!IntelRenderVmNullRangeRequestIsValid(&request,
					bufferLength)) {
				status = B_BAD_VALUE;
			} else if (opcode == INTEL_RENDER_IOCTL_VM_BIND_NULL) {
				status = vm->bind_null_range(client.buffer_session,
					request.gpu_address, request.size);
			} else {
				status = vm->unbind_null_range(client.buffer_session,
					request.gpu_address, request.size);
			}
		}
	} else if (opcode == INTEL_RENDER_IOCTL_VM_UNBIND) {
		if (vm->bind == NULL || vm->unbind == NULL) {
			status = B_NO_INIT;
		} else if (bufferLength < sizeof(intel_render_buffer_reference)) {
			status = B_BAD_VALUE;
		} else {
			intel_render_buffer_reference request = {};
			if (user_memcpy(&request, buffer, sizeof(request)) < B_OK) {
				status = B_BAD_ADDRESS;
			} else if (!IntelRenderBufferReferenceRequestIsValid(&request,
					bufferLength)) {
				status = B_BAD_VALUE;
			} else {
				// Conservative dirty accounting is safe until a queue can prove
				// whether a submitted device operation wrote this BO.
				status = vm->unbind(client.buffer_session, request.handle, true);
			}
		}
	} else {
		status = B_DEV_INVALID_IOCTL;
	}

	put_module(INTEL_RENDER_VM_BIND_MODULE_NAME);
	return status;
}


static status_t
render_buffer_ioctl(intel_render_client& client, uint32 opcode, void* buffer,
	size_t bufferLength)
{
	if (opcode == INTEL_RENDER_IOCTL_QUEUE_CREATE
		|| opcode == INTEL_RENDER_IOCTL_QUEUE_DESTROY
		|| opcode == INTEL_RENDER_IOCTL_QUEUE_SUBMIT
		|| opcode == INTEL_RENDER_IOCTL_QUEUE_SUBMIT_SCRATCH
		|| opcode == INTEL_RENDER_IOCTL_QUEUE_FAILURE_INFO)
		return render_queue_ioctl(client, opcode, buffer, bufferLength);

	if (opcode == INTEL_RENDER_IOCTL_VM_BIND
		|| opcode == INTEL_RENDER_IOCTL_VM_UNBIND
		|| opcode == INTEL_RENDER_IOCTL_VM_BIND_NULL
		|| opcode == INTEL_RENDER_IOCTL_VM_UNBIND_NULL)
		return render_vm_bind_ioctl(client, opcode, buffer, bufferLength);

	if (opcode != INTEL_RENDER_IOCTL_BUFFER_CREATE
		&& opcode != INTEL_RENDER_IOCTL_BUFFER_DESTROY
		&& opcode != INTEL_RENDER_IOCTL_BUFFER_MAP
		&& opcode != INTEL_RENDER_IOCTL_BUFFER_UNMAP)
		return B_DEV_INVALID_IOCTL;
	if (client.buffer_session == 0)
		return B_NO_INIT;

	intel_render_buffer_objects_module_info* buffers = NULL;
	status_t status = get_module(INTEL_RENDER_BUFFER_OBJECTS_MODULE_NAME,
		(module_info**)&buffers);
	if (status != B_OK)
		return status;

	switch (opcode) {
		case INTEL_RENDER_IOCTL_BUFFER_CREATE:
		{
			if (bufferLength < sizeof(intel_render_buffer_create)) {
				status = B_BAD_VALUE;
				break;
			}
			intel_render_buffer_create request = {};
			if (user_memcpy(&request, buffer, sizeof(request)) < B_OK) {
				status = B_BAD_ADDRESS;
				break;
			}
			if (!IntelRenderBufferCreateRequestIsValid(&request, bufferLength)) {
				status = B_BAD_VALUE;
				break;
			}
			size_t allocationSize = 0;
			status = buffers->create(client.buffer_session,
				(size_t)request.size, &request.handle, &allocationSize);
			request.allocation_size = allocationSize;
			if (status == B_OK
				&& user_memcpy(buffer, &request, sizeof(request)) < B_OK) {
				buffers->destroy(client.buffer_session, request.handle);
				status = B_BAD_ADDRESS;
			}
			break;
		}

		case INTEL_RENDER_IOCTL_BUFFER_MAP:
		{
			if (bufferLength < sizeof(intel_render_buffer_map)) {
				status = B_BAD_VALUE;
				break;
			}
			intel_render_buffer_map request = {};
			if (user_memcpy(&request, buffer, sizeof(request)) < B_OK) {
				status = B_BAD_ADDRESS;
				break;
			}
			if (!IntelRenderBufferMapRequestIsValid(&request, bufferLength)) {
				status = B_BAD_VALUE;
				break;
			}
			area_id area = -1;
			addr_t address = 0;
			size_t size = 0;
			status = buffers->map(client.buffer_session, request.handle,
				&area, &address, &size);
			if (status == B_OK) {
				request.area_id = (uint32)area;
				request.address = (uint64)address;
				request.size = size;
				if (user_memcpy(buffer, &request, sizeof(request)) < B_OK) {
					buffers->unmap(client.buffer_session, request.handle);
					status = B_BAD_ADDRESS;
				}
			}
			break;
		}

		case INTEL_RENDER_IOCTL_BUFFER_DESTROY:
		case INTEL_RENDER_IOCTL_BUFFER_UNMAP:
		{
			if (bufferLength < sizeof(intel_render_buffer_reference)) {
				status = B_BAD_VALUE;
				break;
			}
			intel_render_buffer_reference request = {};
			if (user_memcpy(&request, buffer, sizeof(request)) < B_OK) {
				status = B_BAD_ADDRESS;
				break;
			}
			if (!IntelRenderBufferReferenceRequestIsValid(&request,
					bufferLength)) {
				status = B_BAD_VALUE;
				break;
			}
			status = opcode == INTEL_RENDER_IOCTL_BUFFER_DESTROY
				? buffers->destroy(client.buffer_session, request.handle)
				: buffers->unmap(client.buffer_session, request.handle);
			break;
		}
		default:
			status = B_DEV_INVALID_IOCTL;
			break;
	}

	put_module(INTEL_RENDER_BUFFER_OBJECTS_MODULE_NAME);
	return status;
}


static status_t
render_device_ioctl(void* data, uint32 opcode, void* buffer, size_t bufferLength)
{
	if (data == NULL)
		return B_BAD_VALUE;

	intel_render_client& client = *(intel_render_client*)data;
	status_t status = check_client_team(client);
	if (status != B_OK)
		return status;

	const bool privateQuery = opcode == INTEL_RENDER_IOCTL_QUERY_PRIVATE_RCS;
	if (opcode != INTEL_RENDER_IOCTL_QUERY_DEVICE && !privateQuery)
		return render_buffer_ioctl(client, opcode, buffer, bufferLength);
	if (bufferLength < sizeof(intel_render_device_info))
		return B_BAD_VALUE;

	intel_render_device_info request;
	if (user_memcpy(&request, buffer, sizeof(request)) < B_OK)
		return B_BAD_ADDRESS;

	intel_info* device = client.device;
	if (device == NULL || device->pci == NULL)
		return B_NO_INIT;

	intel_render_device_info result;
	if (!IntelRenderQueryBuildResult(&request, bufferLength,
			device->pci->vendor_id, device->pci->device_id,
			device->pci->revision, device->device_type.Generation(),
			client.buffer_session != 0
				? INTEL_RENDER_CAP_CPU_BUFFER_OBJECTS : 0,
			0, &result)) {
		return B_BAD_VALUE;
	}
	if (client.buffer_session != 0 && render_vm_bind_available())
		result.capabilities |= INTEL_RENDER_CAP_VM_BIND;
	bool publicAdmission = false;
	if (privateQuery || (opcode == INTEL_RENDER_IOCTL_QUERY_DEVICE
			&& client.buffer_session != 0)) {
		// These system settings are administrator-owned. The public setting
		// advertises only the validated subset on the ordinary device query.
		void* settings = load_driver_settings(
			"/boot/system/settings/kernel/drivers/intel_extreme_private_rcs");
		bool enabled = false;
		bool publicEnabled = false;
		if (settings != NULL) {
			enabled = get_driver_boolean_parameter(settings, "enabled", false,
				false);
			publicEnabled = get_driver_boolean_parameter(settings,
				"public_enabled", false, false);
			unload_driver_settings(settings);
		}
	if (privateQuery) {
		if (!IntelRenderAdmitPrivateRcs(enabled, team_geteuid(client.owner_team),
				&result)) {
			return B_NOT_ALLOWED;
		}
	} else if (opcode == INTEL_RENDER_IOCTL_QUERY_DEVICE) {
		publicAdmission = IntelRenderAdmitPublicRcs(enabled, publicEnabled,
			&result);
	}
	}
	if (user_memcpy(buffer, &result, sizeof(result)) < B_OK)
		return B_BAD_ADDRESS;
	if (privateQuery || publicAdmission)
		atomic_set(&client.private_rcs_admitted, 1);
	return B_OK;
}


static status_t
render_device_read(void* /*data*/, off_t /*offset*/, void* /*buffer*/,
	size_t* _length)
{
	if (_length != NULL)
		*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
render_device_write(void* /*data*/, off_t /*offset*/, const void* /*buffer*/,
	size_t* _length)
{
	if (_length != NULL)
		*_length = 0;
	return B_NOT_ALLOWED;
}


device_hooks gRenderDeviceHooks = {
	render_device_open,
	render_device_close,
	render_device_free,
	render_device_ioctl,
	render_device_read,
	render_device_write,
	NULL,
	NULL,
	NULL,
	NULL
};
