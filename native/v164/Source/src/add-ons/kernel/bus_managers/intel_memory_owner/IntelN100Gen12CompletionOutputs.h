// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_COMPLETION_OUTPUTS_H
#define INTEL_N100_GEN12_COMPLETION_OUTPUTS_H

#include "IntelN100ClientVm.h"
#include "IntelN100Gen12OwnerSnapshot.h"

struct IntelN100Gen12CompletionOutputs {
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	using Vm = IntelN100ClientVm;
	struct Expected {
		Snapshot::ResourceKind kind;
		uint64_t handle;
		uint64_t address;
		size_t bytes;
	};
	size_t count;
	Vm::CompletionOutput outputs[Vm::kMaxCompletionOutputs];

	// Pair each target's proof with its own owner range. The source and byte
	// count travel together through completion even when targets differ in size.
	bool Capture(const Vm& vm, uint64_t lease, const Snapshot::OwnerImage& image,
		const Expected* expected, size_t expectedCount)
	{
		count = 0;
		if (expected == NULL || expectedCount == 0 || expectedCount > Vm::kMaxCompletionOutputs
			|| vm.RootStateFor(lease) != Vm::RootLeaseAcquired || lease != image.lifetimeToken
			|| image.cpuBase == NULL || image.resourceCount > Snapshot::kMaxResources)
			return false;
		bool found[Vm::kMaxCompletionOutputs] = {};
		size_t matched = 0;
		for (size_t i = 0; i < image.resourceCount; ++i) {
			const auto& range = image.resources[i];
			if (range.kind != Snapshot::kRenderTarget && range.kind != Snapshot::kReadbackBuffer
				&& range.kind != Snapshot::kUploadedTexture
				&& range.kind != Snapshot::kDepthAttachment)
				continue;
			if (!range.gpuWrites || range.sourceBytes == 0 || range.sourceBytes != range.byteSize
				|| range.ownerGpu < image.gpuBase)
				return false;
			const uint64_t offset = range.ownerGpu - image.gpuBase;
			if (offset < image.commandMappingBytes || offset > image.imageMappingBytes
				|| range.mappingBytes > image.imageMappingBytes - offset
				|| range.byteSize > range.mappingBytes
				|| range.ownerCpu != (const uint8_t*)image.cpuBase + offset)
				return false;
			size_t index = 0;
			while (index < expectedCount && !(range.kind == expected[index].kind
				&& range.sourceGpu == expected[index].address && range.byteSize == expected[index].bytes))
				++index;
			Vm::ClientRange resolved = {};
			if (index == expectedCount || found[index]
				|| !vm.ResolveClientRangeForSnapshot(lease, range.sourceGpu, range.byteSize, true, resolved)
				|| (expected[index].handle != 0
					&& resolved.handle != expected[index].handle))
				return false;
			Vm::CompletionOutput out = {resolved.handle, range.sourceGpu, range.ownerCpu, range.byteSize};
			for (size_t j = 0; j < expectedCount; ++j) {
				if (found[j] && out.Overlaps(outputs[j]))
					return false;
			}
			outputs[index] = out;
			found[index] = true;
			++matched;
		}
		if (matched != expectedCount)
			return false;
		count = matched;
		return true;
	}
};
#endif
