// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_TRANSFER_IMAGE_H
#define INTEL_N100_GEN12_TRANSFER_IMAGE_H

#include "IntelN100Gen12OwnerSnapshot.h"
#include "IntelN100Gen12TransferDescriptors.h"
#include "IntelN100Gen12TransferPayload.h"
#include "IntelN100Gen12TransferState.h"

class IntelN100Gen12TransferImage {
public:
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	using Descriptors = IntelN100Gen12TransferDescriptors;
	using State = IntelN100Gen12TransferState<Descriptors::kMaxDraws>;
	using Payload = IntelN100Gen12TransferPayload<Descriptors::kMaxDraws>;
	enum { Command, Surface, Dynamic, Instruction, Scratch, Source, Target, Count };

	Snapshot::PlannedSpan spans[Count];
	size_t spanCount;
	size_t imageBytes;
	size_t imageMappingBytes;
	size_t targetGpuAlignment;

	bool Plan(size_t commandBytes, const State& state, const Payload& payload,
		size_t maxBytes)
	{
		spanCount = imageBytes = imageMappingBytes = 0;
		targetGpuAlignment = 4096;
		const auto& layout = payload.Planned();
		const auto* first = layout.TargetAt(0);
		if (!commandBytes || commandBytes > Snapshot::kMaxCommandBytes
			|| commandBytes % 4 != 0 || !state.Count() || !first
			|| layout.StorageRequired() > maxBytes
			|| first->storageOffset >= layout.StorageRequired())
			return false;
		const auto* last = layout.ImageAt(layout.ImageCount() - 1);
		if (!last || last->firstDraw + last->lastLevel + 1 != state.Count())
			return false;
		targetGpuAlignment = layout.TargetAlignment();
		const size_t readBytes = first->storageOffset;
		const size_t writeBytes = layout.StorageRequired() - readBytes;
		const size_t slots = Descriptors::Slots(state.Count());
		const size_t dynamicBytes = state.DynamicBytes()
			+ Descriptors::SamplerBytes(slots) + Descriptors::BorderBytes(slots);
		return Add(Snapshot::kCommand, commandBytes, false, maxBytes)
			&& Add(Snapshot::kSurfaceState, Descriptors::SurfaceBytes(slots), false, maxBytes)
			&& Add(Snapshot::kDynamicState, dynamicBytes, false, maxBytes)
			&& Add(Snapshot::kFragmentShader, state.ProgramBytes(), false, maxBytes)
			&& Add(Snapshot::kPostSyncScratch, sizeof(uint64_t), true, maxBytes)
			&& Add(Snapshot::kSampledImage, readBytes, false, maxBytes)
			&& Add(Snapshot::kRenderTarget, writeBytes, true, maxBytes)
			&& AlignTargets(maxBytes);
	}

	template<class Vm, class Pair>
	bool BuildData(const Vm& vm, uint64_t lease, const Payload::Ranges& ranges,
		Payload& payload, const State& state, const Pair* pairs, uint64_t gpu,
		uint8_t* base, size_t bytes) const
	{
		if (!pairs || ranges.Draws() != state.Count() || !payload.Plan(vm, lease, ranges)
			|| !Fits(payload, state, gpu, base, bytes))
			return false;
		memset(base, 0, imageMappingBytes);
		if (!payload.Capture(vm, lease, ranges, base + spans[Source].imageOffset,
				spans[Source].mappingBytes + spans[Target].mappingBytes))
			return false;
		const auto heaps = Heaps(base, state);
		if (!state.Copy(heaps.dynamic, heaps.samplerBase,
				base + spans[Instruction].imageOffset, spans[Instruction].mappingBytes))
			return false;
		for (size_t i = 0; i < state.Count(); i++) {
			Payload::Binding binding;
			if (!payload.BindDraw(i, gpu + spans[Source].imageOffset, binding)
				|| !Descriptors::MatchesPlan(i, pairs[i], payload.Planned())
				|| !Descriptors::Write(i, pairs[i], binding, heaps))
				return false;
		}
		return VerifyData(payload, state, pairs, gpu, base, bytes);
	}

	struct VerifyFailure {
		const char* reason = NULL;
		// One-based draw ordinal, or zero for an image-wide check.
		size_t drawOrdinal = 0;
	};

	template<class Pair>
	bool VerifyData(const Payload& payload, const State& state,
		const Pair* pairs, uint64_t gpu, uint8_t* base, size_t bytes,
		VerifyFailure* failure = NULL) const
	{
		if (failure)
			*failure = {};
		auto reject = [&](const char* reason, size_t drawOrdinal = 0) {
			if (failure)
				*failure = {reason, drawOrdinal};
			return false;
		};
		if (!pairs)
			return reject("missing-pairs");
		if (!Fits(payload, state, gpu, base, bytes))
			return reject("image-layout");
		const auto heaps = Heaps(base, state);
		if (!state.Verify(heaps.dynamic, heaps.samplerBase,
				base + spans[Instruction].imageOffset, spans[Instruction].mappingBytes))
			return reject("state-heaps");
		for (size_t i = 0; i < state.Count(); i++) {
			Payload::Binding binding;
			if (!payload.BindDraw(i, gpu + spans[Source].imageOffset, binding))
				return reject("payload-binding", i + 1);
			if (!Descriptors::MatchesPlan(i, pairs[i], payload.Planned()))
				return reject("descriptor-plan", i + 1);
			if (!Descriptors::Verify(i, pairs[i], binding, heaps))
				return reject("descriptor-copy", i + 1);
		}
		return true;
	}

private:
	Descriptors::Heaps Heaps(uint8_t* base, const State& state) const
	{
		const auto& s = spans[Surface];
		const auto& d = spans[Dynamic];
		const size_t slots = Descriptors::Slots(state.Count());
		const uint32_t sampler = uint32_t(state.DynamicBytes());
		return {base + s.imageOffset, s.logicalBytes, base + d.imageOffset,
			d.mappingBytes, sampler, uint32_t(sampler + Descriptors::SamplerBytes(slots)), slots};
	}

	// The VM binds the first render target at targetGpuAlignment.
	// Charge any extra whole pages to the zeroed read-only dynamic
	// mapping. Keep the source and target payload contiguous, without
	// changing a client range, logical heap size or writable span.
	bool AlignTargets(size_t maxBytes)
	{
		const size_t pad = (targetGpuAlignment - spans[Target].imageOffset % targetGpuAlignment)
			% targetGpuAlignment;
		if (pad > maxBytes - imageMappingBytes)
			return false;
		spans[Dynamic].mappingBytes += pad;
		for (size_t i = Dynamic + 1; i < Count; ++i)
			spans[i].imageOffset += pad;
		imageMappingBytes += pad;
		imageBytes += pad;
		return true;
	}

	bool Add(Snapshot::ResourceKind kind, size_t bytes, bool write, size_t maxBytes)
	{
		if (!bytes || bytes > SIZE_MAX - 4095 || spanCount >= Count)
			return false;
		const size_t pages = (bytes + 4095) & ~size_t(4095);
		if (pages > maxBytes - imageMappingBytes)
			return false;
		auto& span = spans[spanCount++];
		span = {};
		span.imageOffset = imageMappingBytes;
		span.logicalBytes = bytes;
		span.mappingBytes = pages;
		span.kind = kind;
		span.gpuWrites = write;
		imageBytes = imageMappingBytes + bytes;
		imageMappingBytes += pages;
		return true;
	}

	bool Fits(const Payload& payload, const State& state, uint64_t gpu,
		uint8_t* base, size_t bytes) const
	{
		const uint64_t limit = UINT64_C(1) << 48;
		IntelN100Gen12TransferImage expected;
		if (!base || !gpu || gpu >= limit || bytes > limit - gpu
			|| ((gpu | uintptr_t(base)) & 4095) || bytes > UINTPTR_MAX - uintptr_t(base)
			|| spanCount != Count || imageMappingBytes != bytes
			|| !expected.Plan(spans[Command].logicalBytes, state, payload, bytes)
			|| expected.imageMappingBytes != bytes || expected.imageBytes != imageBytes
			|| targetGpuAlignment != expected.targetGpuAlignment
			|| gpu % expected.targetGpuAlignment != 0)
			return false;
		for (size_t i = 0; i < Count; i++) {
			const auto& a = spans[i];
			const auto& b = expected.spans[i];
			if (a.imageOffset != b.imageOffset || a.logicalBytes != b.logicalBytes
				|| a.mappingBytes != b.mappingBytes || a.kind != b.kind
				|| a.gpuWrites != b.gpuWrites)
				return false;
		}
		return true;
	}
};

#endif
