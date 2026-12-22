// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_COMPUTE_STREAM_H
#define INTEL_N100_GEN12_COMPUTE_STREAM_H

#include <string.h>

#include "IntelN100Gen12ComputeDispatch.h"
#include "IntelN100Gen12StateBaseAddressDecoder.h"


// Bounded GFX120 primary with a single direct media dispatch. The surrounding
// packets follow ANV's graphics initialization, compute pipeline switch and
// cache flush sequence. This class derives addresses and rewrites the primary;
// it does not authorize any heap contents or access to client memory.
class IntelN100Gen12ComputeStream {
public:
	using Media = IntelN100Gen12ComputeDispatch;
	using StateBase = IntelN100Gen12StateBaseAddressDecoder;

	struct Range {
		uint64_t address;
		uint64_t bytes;
	};

	struct Stream {
		StateBase::State state;
		Media::Dispatch dispatch;
		Range descriptors;
		Range constants;
		uint64_t postSyncAddress;
	};

	struct Image {
		Range dynamic;
		Range instruction;
		Range surface;
		Range bindlessSurface;
		Range scratch;
		uint32_t descriptorOffset;
		uint32_t constantOffset;
	};

	static const size_t kDwords = 122;

	// The caller supplies a private watchdog budget in hardware threads. This
	// is independent of the hardware's per-submission memory access proof.
	static bool Decode(const uint32_t* words, size_t count, uint64_t threadBudget,
		Stream& stream)
	{
		stream = {};
		if (words == NULL || count != kDwords
			|| !PipeControl(words, 0x7a000204, 0x00101000)
			|| !PipeControl(words + 6, 0x7a000204, 0x00103001)
			|| words[12] != 0x69041310
			|| !PipeControl(words + 35, 0x7a000004, 0x0000040c)
			|| words[41] != 0x791c0007
			|| (words[49] & 0xff000000) != 0
			|| words[50] != 0x7a000204 || words[51] != 0x50107021
			|| (words[52] & 7) != 0 || words[53] > 0xffff
			|| words[54] != 1 || words[55] != 0
			|| !PipeControl(words + 56, 0x7a000404, 0x00000c1c)
			|| words[62] != 0x69041312
			|| !PipeControl(words + 63, 0x7a000004, 0x00100000)
			|| !PipeControl(words + 103, 0x7a000204, 0x00100020)
			|| !PipeControl(words + 109, 0x7a000004, 0x00100002)
			|| !PipeControl(words + 115, 0x7a000004, 0x00100200)
			|| words[121] != 0x05000000)
			return false;

		Stream decoded = {};
		size_t stateDwords;
		if (StateBase::Decode(words + kState, count - kState, decoded.state,
				stateDwords) != StateBase::Success
			|| stateDwords != 22 || !ValidateBases(decoded.state)
			|| (words[kMedia + 3] >> 16) >= kMaxN100VfeThreads
			|| !Media::Decode(words + kMedia, count - kMedia, decoded.dispatch)
			|| !WithinBudget(decoded.dispatch.walker, threadBudget))
			return false;

		const Range dynamic = {decoded.state.dynamicState.address,
			(uint64_t)decoded.state.dynamicStateSizeUnits * kPage};
		if (!ResolveLoad(dynamic, decoded.dispatch.descriptors, decoded.descriptors)
			|| !ResolveLoad(dynamic, decoded.dispatch.constants, decoded.constants))
			return false;

		decoded.postSyncAddress = (uint64_t)words[53] << 32 | words[52];
		if (decoded.postSyncAddress == 0)
			return false;
		stream = decoded;
		return true;
	}

	// Writes no destination dwords on failure. The ranges must refer to
	// disjoint, already owner-mapped image segments. The owner must separately
	// relocate embedded state pointers and populate those segments with the
	// same captured and validated data used for preflight.
	static bool Relocate(const uint32_t* words, size_t count, uint64_t threadBudget,
		const Image& image, uint32_t* destination, size_t capacity)
	{
		Stream validated;
		if (destination == NULL || capacity < kDwords
			|| !Decode(words, count, threadBudget, validated))
			return false;

		const Range segments[] = {
			image.dynamic, image.instruction, image.surface,
			image.bindlessSurface, image.scratch
		};
		for (size_t i = 0; i < sizeof(segments) / sizeof(segments[0]); i++) {
			if (!ValidRange(segments[i], i == 4 ? 8 : kPage))
				return false;
			for (size_t j = 0; j < i; j++) {
				if (Overlap(segments[i], segments[j]))
					return false;
			}
		}
		if (image.dynamic.bytes / kPage > kMaxSizeUnits
			|| image.instruction.bytes / kPage > kMaxSizeUnits
			|| image.bindlessSurface.bytes / 64 - 1 > kMaxSizeUnits)
			return false;

		Range descriptors, constants;
		if (!ResolveLoad(image.dynamic,
				{image.descriptorOffset, validated.dispatch.descriptors.size}, descriptors)
			|| !ResolveLoad(image.dynamic,
				{image.constantOffset, validated.dispatch.constants.size}, constants)
			|| Overlap(descriptors, constants))
			return false;

		uint32_t relocated[kDwords];
		memcpy(relocated, words, sizeof(relocated));
		uint32_t* sba = relocated + kState;
		WriteBase(sba + 4, image.surface.address);
		WriteBase(sba + 6, image.dynamic.address);
		WriteBase(sba + 10, image.instruction.address);
		WriteBase(sba + 16, image.bindlessSurface.address);
		sba[12] = 1;  // Disable unused general-state extent.
		sba[13] = (uint32_t)image.dynamic.bytes | 1;
		sba[14] = 1;  // Disable unused indirect-object extent.
		sba[15] = (uint32_t)image.instruction.bytes | 1;
		sba[18] = (uint32_t)(image.bindlessSurface.bytes / 64 - 1) << 12;
		relocated[kMedia + 12] = image.descriptorOffset;
		relocated[kMedia + 16] = image.constantOffset;
		relocated[52] = (uint32_t)image.scratch.address;
		relocated[53] = (uint32_t)(image.scratch.address >> 32);

		if (!Decode(relocated, kDwords, threadBudget, validated))
			return false;
		memcpy(destination, relocated, sizeof(relocated));
		return true;
	}

private:
	static const size_t kState = 13;
	static const size_t kMedia = 69;
	// ANV programs max_cs_threads * subslice_total - 1 for the N100.
	static const uint32_t kMaxN100VfeThreads = 224;
	static const uint32_t kPage = 4096;
	static const uint32_t kMaxSizeUnits = 0xfffff;
	static const uint64_t kLimit = UINT64_C(1) << 48;

	static bool PipeControl(const uint32_t* words, uint32_t header, uint32_t flags)
	{
		return words[0] == header && words[1] == flags && words[2] == 0
			&& words[3] == 0 && words[4] == 0 && words[5] == 0;
	}

	static bool ValidateBases(const StateBase::State& state)
	{
		// Relative general, indirect and sampler access remains unsupported.
		// The shader policy must independently reject those address modes.
		const StateBase::HeapBase bases[] = {
			state.generalState, state.surfaceState, state.dynamicState,
			state.indirectObject, state.instruction, state.bindlessSurface,
			state.bindlessSampler
		};
		for (const auto& base : bases) {
			if (!base.modifyEnable || base.mocs != 4)
				return false;
		}
		return state.generalState.address == 0 && state.indirectObject.address == 0
			&& state.bindlessSampler.address == 0 && state.bindlessSamplerSizeRaw == 0
			&& state.statelessDataPortMocs == 4
			&& state.generalStateSizeModifyEnable && state.indirectObjectSizeModifyEnable
			&& state.dynamicStateSizeModifyEnable && state.instructionSizeModifyEnable
			&& state.surfaceState.address != 0 && state.bindlessSurface.address != 0
			&& ValidRange({state.dynamicState.address,
				(uint64_t)state.dynamicStateSizeUnits * kPage}, kPage)
			&& ValidRange({state.instruction.address,
				(uint64_t)state.instructionSizeUnits * kPage}, kPage);
	}

	static bool WithinBudget(const Media::Walker& walker, uint64_t budget)
	{
		// Use division before multiplying any dimensions supplied by ANV.
		for (uint32_t groups : walker.groups)
			budget /= groups;
		return walker.threads <= budget;
	}

	static bool ValidRange(const Range& range, uint32_t alignment)
	{
		return range.address != 0 && range.address < kLimit && range.bytes != 0
			&& range.bytes <= kLimit - range.address
			&& (range.address % alignment) == 0 && (range.bytes % alignment) == 0;
	}

	static bool ResolveLoad(const Range& heap, const Media::Load& load, Range& range)
	{
		if (load.offset % 64 != 0 || load.offset >= heap.bytes
			|| load.size > heap.bytes - load.offset)
			return false;
		range = {heap.address + load.offset, load.size};
		return true;
	}

	static bool Overlap(const Range& left, const Range& right)
	{
		return left.address < right.address + right.bytes
			&& right.address < left.address + left.bytes;
	}

	static void WriteBase(uint32_t* words, uint64_t address)
	{
		words[0] = (words[0] & 0xfff) | (uint32_t)address;
		words[1] = (uint32_t)(address >> 32);
	}
};

#endif
