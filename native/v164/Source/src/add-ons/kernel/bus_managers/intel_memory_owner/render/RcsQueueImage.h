// SPDX-License-Identifier: MIT
#ifndef NATIVE_GPU_RCS_QUEUE_IMAGE_H
#define NATIVE_GPU_RCS_QUEUE_IMAGE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "RcsContextImage.h"
#include "RcsEngine.h"
#include "RcsRequestReuse.h"
#include "RcsRetireBatch.h"

namespace NativeGpu {

// CPU-only image builder for the first synchronous private RCS queue slice.
// The caller owns and pins every buffer, binds the retire batch and cookie as
// owner-only PPGTT mappings, establishes the required root leases and hardware
// prerequisites, and retains all backing until RcsOwnerTransaction proves
// retirement. This builder does not authorize GPU access or publication.
class RcsQueueImage {
public:
	static const size_t kContextBytes = RcsContextImage::kBytes;
	static const size_t kRingBytes = 4096;
	static const size_t kContextDwords = kContextBytes / sizeof(uint32_t);
	static const size_t kRingDwords = kRingBytes / sizeof(uint32_t);
	static const size_t kRetireBatchDwords = RcsRetireBatch::kDwordCount;
	static const uint32_t kRingTail = 6 * sizeof(uint32_t);

	struct Input {
		uint32_t identity;
		uint32_t revision;
		uint64_t clientContextGgtt;
		uint64_t retireContextGgtt;
		uint64_t clientRingGgtt;
		uint64_t retireRingGgtt;
		uint64_t hwspGgtt;
		uint64_t pml4Dma;
		uint32_t rpcs;
		uint64_t clientBatchGpu;
		uint64_t clientBatchMappingBytes;
		uint64_t retireBatchGpu;
		uint64_t retireBatchMappingBytes;
		uint64_t cookieGpu;
		uint64_t cookieMappingBase;
		uint64_t cookieMappingBytes;
		uint32_t clientTag;
		uint32_t retireTag;
		uint32_t nonce;
		uint32_t sequence;
		const RcsHardwareProfile::Profile* contextRestoreProfile;
		RcsContextRestoreBatch::BtpAlignment btpAlignment;
		bool initializeDepthState;
		bool allocatePushConstants;
		// Zero keeps both contexts on the client root. A separate owner
		// root must map and retain the retire batch and cookie.
		uint64_t retirePml4Dma;
	};

	struct Output {
		uint64_t clientDescriptor;
		uint64_t retireDescriptor;
		uint64_t cookieGpu;
		uint64_t hwspGgtt;
		uint32_t clientTag;
		uint32_t retireTag;
	};

	static bool Build(const Input& input, uint32_t* clientContext,
		size_t clientContextBytes, uint32_t* retireContext,
		size_t retireContextBytes, uint32_t* clientRing,
		size_t clientRingBytes, uint32_t* retireRing,
		size_t retireRingBytes, uint32_t* retireBatch,
		size_t retireBatchBytes, Output& output)
	{
		output = {};
		if (!Validate(input, clientContext, clientContextBytes, retireContext,
				retireContextBytes, clientRing, clientRingBytes, retireRing,
				retireRingBytes, retireBatch, retireBatchBytes))
			return false;

		memset(clientRing, 0, kRingBytes);
		memset(retireRing, 0, kRingBytes);
		const uint32_t clientTail = BuildRing(clientRing, input.clientBatchGpu,
			input.initializeDepthState, input.allocatePushConstants);
		const uint32_t retireTail = BuildRing(retireRing, input.retireBatchGpu, false, false);
		size_t retireDwords = 0;
		if (!RcsRetireBatch::Build(retireBatch, kRetireBatchDwords,
				input.cookieGpu, input.nonce, input.sequence, retireDwords)
			|| retireDwords != kRetireBatchDwords)
			return Clear(clientContext, retireContext, clientRing, retireRing,
				retireBatch, output);

		RcsContextImage::Input contextInput = {};
		contextInput.identity = input.identity;
		contextInput.revision = input.revision;
		contextInput.pml4Dma = input.pml4Dma;
		contextInput.ringBytes = kRingBytes;
		contextInput.rpcs = input.rpcs;
		contextInput.tail = clientTail;
		contextInput.contextGgtt = input.clientContextGgtt;
		contextInput.ringGgtt = input.clientRingGgtt;
		contextInput.contextRestoreProfile = input.contextRestoreProfile;
		contextInput.btpAlignment = input.btpAlignment;
		if (!RcsContextImage::Build(contextInput, clientContext,
				clientContextBytes))
			return Clear(clientContext, retireContext, clientRing, retireRing,
				retireBatch, output);

		if (input.retirePml4Dma != 0)
			contextInput.pml4Dma = input.retirePml4Dma;
		contextInput.tail = retireTail;
		contextInput.contextGgtt = input.retireContextGgtt;
		contextInput.ringGgtt = input.retireRingGgtt;
		if (!RcsContextImage::Build(contextInput, retireContext,
				retireContextBytes))
			return Clear(clientContext, retireContext, clientRing, retireRing,
				retireBatch, output);

		if (!intel_n100_rcs_descriptor(input.identity,
				uint8_t(input.revision), input.clientContextGgtt,
				input.clientTag, &output.clientDescriptor)
			|| !intel_n100_rcs_descriptor(input.identity,
				uint8_t(input.revision), input.retireContextGgtt,
				input.retireTag, &output.retireDescriptor))
			return Clear(clientContext, retireContext, clientRing, retireRing,
				retireBatch, output);

		output.cookieGpu = input.cookieGpu;
		output.hwspGgtt = input.hwspGgtt;
		output.clientTag = input.clientTag;
		output.retireTag = input.retireTag;
		return true;
	}

private:
	struct Range {
		uint64_t base;
		uint64_t size;
	};
	struct HostRange {
		uintptr_t base;
		size_t size;
	};

	static bool Overlap(const Range& left, const Range& right)
	{
		return left.base < right.base + right.size
			&& right.base < left.base + left.size;
	}

	static bool ValidHostRange(const void* address, size_t size, HostRange& range)
	{
		const uintptr_t base = (uintptr_t)address;
		if (address == NULL || size == 0 || size - 1 > UINTPTR_MAX - base)
			return false;
		range = {base, size};
		return true;
	}

	static bool Overlap(const HostRange& left, const HostRange& right)
	{
		return left.base < right.base + right.size
			&& right.base < left.base + left.size;
	}

	static uint32_t BuildRing(uint32_t* ring, uint64_t batchGpu, bool initializeDepthState,
		bool allocatePushConstants)
	{
		static const uint32_t select3D[] = {
			0, // MI_NOOP, qword-align the first PIPE_CONTROL.
			0x7a000204, 0x00101000, 0, 0, 0, 0, // HDC, RT flush and CS stall
			0x7a000204, 0x00103001, 0, 0, 0, 0, // also depth flush and stall
			0x69041310 // PIPELINE_SELECT, 3D
		};
		static const uint32_t depthDefaults[] = {
			0x78500003, 0x00800000, 0, 0, 0, // 3DSTATE_RASTER, DX10.1
			0x780d0000, 0, // 3DSTATE_MULTISAMPLE, one sample
			0x78520003, 0, 0, 0, 0 // 3DSTATE_WM_HZ_OP, no overrides
		};
		// ANV initializes this fixed 32 KiB URB partition in its setup
		// context. Each owner draw gets a fresh context. The bounded VS/PS
		// packets read at most 2 KiB per stage. Clear the stage lengths after
		// allocation; the validated batch supplies the actual ranges.
		static const uint32_t pushAllocation[] = {
			0x79120000, 0x00000006, // VS: 6 KiB at 0
			0x79130000, 0x00060006, // HS: 6 KiB at 6
			0x79140000, 0x000c0006, // DS: 6 KiB at 12
			0x79150000, 0x00120006, // GS: 6 KiB at 18
			0x79160000, 0x00180008, // PS: 8 KiB at 24
			0x786d1f00, 0x00000004 // 3DSTATE_CONSTANT_ALL, five empty stages
		};
		static_assert(sizeof(select3D) % 8 == 0 && sizeof(depthDefaults) % 8 == 0
			&& sizeof(pushAllocation) % 8 == 0 && kRingTail + sizeof(select3D)
				+ sizeof(depthDefaults) + sizeof(pushAllocation) <= kRingBytes,
			"draw startup must fit and keep the ring tail qword aligned");

		uint32_t* cursor = ring;
		*cursor++ = 0x04000001; // MI_ARB_ON_OFF, enable.
		if (initializeDepthState || allocatePushConstants) {
			memcpy(cursor, select3D, sizeof(select3D));
			cursor += sizeof(select3D) / sizeof(*cursor);
		}
		if (initializeDepthState) {
			memcpy(cursor, depthDefaults, sizeof(depthDefaults));
			cursor += sizeof(depthDefaults) / sizeof(*cursor);
		}
		if (allocatePushConstants) {
			memcpy(cursor, pushAllocation, sizeof(pushAllocation));
			cursor += sizeof(pushAllocation) / sizeof(*cursor);
		}
		*cursor++ = 0x18800101; // MI_BATCH_BUFFER_START, PPGTT.
		*cursor++ = uint32_t(batchGpu);
		*cursor++ = uint32_t(batchGpu >> 32);
		*cursor++ = 0x04000001; // Allow switch-away on return to the ring.
		*cursor++ = 0x02800000; // MI_ARB_CHECK
		return uint32_t(cursor - ring) * sizeof(uint32_t);
	}

	static bool ValidRoot(uint64_t dma)
	{
		return (dma & 4095) == 0 && dma <= (UINT64_C(1) << 39) - 4096;
	}

	static bool ValidGgtt(uint64_t base, uint64_t size)
	{
		return (base & UINT64_C(0xfff)) == 0 && base != 0
			&& base <= (UINT64_C(1) << 32) - size;
	}

	static bool ValidGpuRange(uint64_t base, uint64_t size, uint64_t alignment)
	{
		const uint64_t limit = UINT64_C(1) << 48;
		return base != 0 && (base & (alignment - 1)) == 0
			&& base < limit && size <= limit - base;
	}

	static bool Validate(const Input& input, const uint32_t* clientContext,
		size_t clientContextBytes, const uint32_t* retireContext,
		size_t retireContextBytes, const uint32_t* clientRing,
		size_t clientRingBytes, const uint32_t* retireRing,
		size_t retireRingBytes, const uint32_t* retireBatch,
		size_t retireBatchBytes)
	{
		if (clientContext == NULL || retireContext == NULL || clientRing == NULL
			|| retireRing == NULL || retireBatch == NULL
			|| clientContextBytes != kContextBytes
			|| retireContextBytes != kContextBytes
			|| clientRingBytes != kRingBytes || retireRingBytes != kRingBytes
			|| retireBatchBytes < kRetireBatchDwords * sizeof(uint32_t)
			|| ((uintptr_t)clientContext & 4095) != 0
			|| ((uintptr_t)retireContext & 4095) != 0
			|| ((uintptr_t)clientRing & 4095) != 0
			|| ((uintptr_t)retireRing & 4095) != 0
			|| ((uintptr_t)retireBatch & (alignof(uint32_t) - 1)) != 0
			|| input.identity != 0x46d18086 || input.revision != 0
			|| !RcsContextRestoreBatch::IsValidBtpAlignment(input.btpAlignment)
			|| !ValidRoot(input.pml4Dma)
			|| (input.retirePml4Dma != 0 && (input.retirePml4Dma == input.pml4Dma
				|| !ValidRoot(input.retirePml4Dma)))
			|| !ValidGgtt(input.clientContextGgtt, kContextBytes)
			|| !ValidGgtt(input.retireContextGgtt, kContextBytes)
			|| !ValidGgtt(input.clientRingGgtt, kRingBytes)
			|| !ValidGgtt(input.retireRingGgtt, kRingBytes)
			|| !ValidGgtt(input.hwspGgtt, kRingBytes)
			|| input.clientTag == 0 || input.clientTag >= 0x7ff
			|| input.retireTag == 0 || input.retireTag >= 0x7ff
			|| input.clientTag == input.retireTag || input.sequence == 0
			|| !ValidGpuRange(input.clientBatchGpu, sizeof(uint32_t), 4096)
			|| input.clientBatchMappingBytes < sizeof(uint32_t)
			|| (input.clientBatchMappingBytes & 4095) != 0
			|| !ValidGpuRange(input.clientBatchGpu,
				input.clientBatchMappingBytes, 4096)
			|| input.retireBatchMappingBytes < kRingBytes
			|| (input.retireBatchMappingBytes & 4095) != 0
			|| !ValidGpuRange(input.retireBatchGpu,
				input.retireBatchMappingBytes, 4096)
			|| input.cookieMappingBytes < kRingBytes
			|| (input.cookieMappingBytes & 4095) != 0
			|| (input.cookieMappingBase & 4095) != 0
			|| !ValidGpuRange(input.cookieMappingBase,
				input.cookieMappingBytes, 4096)
			|| input.cookieGpu < input.cookieMappingBase
			|| input.cookieGpu - input.cookieMappingBase
				> input.cookieMappingBytes
					- RcsRetireBatch::kStoreCount * sizeof(uint32_t)
			|| (input.cookieGpu & 3) != 0)
			return false;

		const Range ranges[] = {
			{input.clientContextGgtt, kContextBytes},
			{input.retireContextGgtt, kContextBytes},
			{input.clientRingGgtt, kRingBytes},
			{input.retireRingGgtt, kRingBytes},
			{input.hwspGgtt, kRingBytes}
		};
		for (size_t i = 0; i < sizeof(ranges) / sizeof(ranges[0]); ++i) {
			for (size_t j = 0; j < i; ++j) {
				if (Overlap(ranges[i], ranges[j]))
					return false;
			}
		}
		const Range gpuRanges[] = {
			{input.clientBatchGpu, input.clientBatchMappingBytes},
			{input.retireBatchGpu, input.retireBatchMappingBytes},
			{input.cookieMappingBase, input.cookieMappingBytes}
		};
		for (size_t i = 0; i < sizeof(gpuRanges) / sizeof(gpuRanges[0]); ++i) {
			for (size_t j = 0; j < i; ++j) {
				if (Overlap(gpuRanges[i], gpuRanges[j]))
					return false;
			}
		}

		HostRange hostRanges[5] = {};
		if (!ValidHostRange(clientContext, clientContextBytes, hostRanges[0])
			|| !ValidHostRange(retireContext, retireContextBytes, hostRanges[1])
			|| !ValidHostRange(clientRing, clientRingBytes, hostRanges[2])
			|| !ValidHostRange(retireRing, retireRingBytes, hostRanges[3])
			|| !ValidHostRange(retireBatch,
				kRetireBatchDwords * sizeof(uint32_t), hostRanges[4]))
			return false;
		for (size_t i = 0; i < sizeof(hostRanges) / sizeof(hostRanges[0]); ++i) {
			for (size_t j = 0; j < i; ++j) {
				if (Overlap(hostRanges[i], hostRanges[j]))
					return false;
			}
		}
		return true;
	}

	static bool Clear(uint32_t* clientContext, uint32_t* retireContext,
		uint32_t* clientRing, uint32_t* retireRing, uint32_t* retireBatch,
		Output& output)
	{
		memset(clientContext, 0, kContextBytes);
		memset(retireContext, 0, kContextBytes);
		memset(clientRing, 0, kRingBytes);
		memset(retireRing, 0, kRingBytes);
		memset(retireBatch, 0, kRetireBatchDwords * sizeof(uint32_t));
		output = {};
		return false;
	}
};

} // namespace NativeGpu

#endif // NATIVE_GPU_RCS_QUEUE_IMAGE_H
