/* SPDX-License-Identifier: MIT */
#ifndef INTEL_N100_RENDER_QUEUE_FAILURE_INFO_RECORD_H
#define INTEL_N100_RENDER_QUEUE_FAILURE_INFO_RECORD_H

#include <stdint.h>

#include <RenderDevice.h>


class IntelN100RenderQueueFailureInfoRecord {
public:
	static void Set(intel_render_queue_failure_info* info, uint64_t queueHandle,
		uint32_t failureStage, int32_t operationStatus,
		int32_t operationResult, uint32_t resultKind, uint32_t detailKind,
		uint64_t detail0, uint64_t detail1)
	{
		if (info == NULL)
			return;
		info->struct_size = sizeof(*info);
		info->abi_version = INTEL_RENDER_ABI_VERSION_1;
		info->flags = INTEL_RENDER_QUEUE_FAILURE_INFO_STATUS_VALID
			| INTEL_RENDER_QUEUE_FAILURE_INFO_RESULT_VALID
			| INTEL_RENDER_QUEUE_FAILURE_INFO_DETAIL0_VALID
			| INTEL_RENDER_QUEUE_FAILURE_INFO_DETAIL1_VALID;
		info->failure_stage = failureStage;
		info->queue_handle = queueHandle;
		info->operation_status = operationStatus;
		info->operation_result = operationResult;
		info->result_kind = resultKind;
		info->detail_kind = detailKind;
		info->cleanup_stage = INTEL_RENDER_QUEUE_FAILURE_NONE;
		info->cleanup_status = 0;
		info->detail0 = detail0;
		info->detail1 = detail1;
	}

	static void RecordCleanup(intel_render_queue_failure_info* info,
		uint64_t queueHandle, uint32_t cleanupStage, int32_t cleanupStatus)
	{
		if (info == NULL)
			return;
		if ((info->flags & INTEL_RENDER_QUEUE_FAILURE_INFO_STATUS_VALID) == 0) {
			Set(info, queueHandle, cleanupStage, cleanupStatus, cleanupStatus,
				INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
				INTEL_RENDER_QUEUE_FAILURE_DETAIL_QUEUE_TRANSACTION, 0, 0);
			return;
		}
		if ((info->flags & INTEL_RENDER_QUEUE_FAILURE_INFO_CLEANUP_VALID) == 0) {
			info->flags |= INTEL_RENDER_QUEUE_FAILURE_INFO_CLEANUP_VALID;
			info->cleanup_stage = cleanupStage;
			info->cleanup_status = cleanupStatus;
		}
	}
};

#endif // INTEL_N100_RENDER_QUEUE_FAILURE_INFO_RECORD_H
