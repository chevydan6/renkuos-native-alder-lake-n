/* SPDX-License-Identifier: MIT */
#ifndef INTEL_N100_RENDER_QUEUE_AUXILIARY_LAYOUT_H
#define INTEL_N100_RENDER_QUEUE_AUXILIARY_LAYOUT_H

#include <stddef.h>
#include <stdint.h>

#include "RcsRetireBatch.h"


class IntelN100RenderQueueAuxiliaryLayout {
public:
	enum {
		kPageBytes = 4096,
		kCookieOffset = kPageBytes,
		kCookieBytes = NativeGpu::RcsRetireBatch::kStoreCount * sizeof(uint32_t),
		kLogicalBytes = kCookieOffset + kCookieBytes,
		kMappingBytes = 2 * kPageBytes
	};

	static size_t LogicalBytes() { return kLogicalBytes; }
	static size_t MappingBytes() { return kMappingBytes; }

	template<typename Vm, typename Segment>
	static typename Vm::OwnerImageBindResult BindForLease(Vm& vm,
		uint64_t lease, void* cpuBase, Segment* segments,
		size_t segmentCount, unsigned pat, uint64_t& gpuBase)
	{
		return vm.BindKernelOwnedImageForLease(lease, cpuBase, LogicalBytes(),
			MappingBytes(), segments, segmentCount, pat, gpuBase);
	}

	template<typename Vm, typename Segment>
	static bool ImageMatchesForLease(const Vm& vm, const void* cpuBase,
		uint64_t gpuBase, const Segment* segments, size_t segmentCount)
	{
		return vm.KernelOwnedImageMatches(cpuBase, gpuBase, LogicalBytes(),
			MappingBytes(), segments, segmentCount);
	}
};


static_assert(IntelN100RenderQueueAuxiliaryLayout::kLogicalBytes == 4108,
	"auxiliary logical extent covers the retire batch and three cookies");
static_assert(NativeGpu::RcsRetireBatch::kByteCount
	<= IntelN100RenderQueueAuxiliaryLayout::kPageBytes,
	"retire batch fits in the first auxiliary page");
static_assert(IntelN100RenderQueueAuxiliaryLayout::kMappingBytes == 8192,
	"auxiliary image remains two mapped pages");

#endif // INTEL_N100_RENDER_QUEUE_AUXILIARY_LAYOUT_H
