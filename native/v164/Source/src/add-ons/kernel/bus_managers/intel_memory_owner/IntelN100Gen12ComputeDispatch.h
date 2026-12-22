// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_COMPUTE_DISPATCH_H
#define INTEL_N100_GEN12_COMPUTE_DISPATCH_H

#include <stddef.h>
#include <stdint.h>


// Decode the direct, scratch-free GFX120 media dispatch emitted by ANV.
// These routines describe dependencies from immutable words. The owner
// must still validate the surrounding stream, shader and memory effects.
class IntelN100Gen12ComputeDispatch {
public:
	struct Load {
		uint32_t offset;
		uint32_t size;
	};

	struct Walker {
		uint32_t groups[3];
		uint32_t threads;
		uint32_t simdWidth;
		uint32_t lastThreadMask;
	};

	struct Dispatch {
		Load descriptors;
		Load constants;
		Walker walker;
		uint32_t constantCapacity;
	};

	struct Descriptor {
		uint64_t kernelOffset;
		uint32_t bindingOffset;
		uint32_t bindingCount;
		uint32_t crossThreadBytes;
		uint32_t perThreadBytes;
	};

	static const size_t kMediaDwords = 34;
	static const size_t kDescriptorDwords = 8;

	// The media block begins after PIPELINE_SELECT and its required PIPE_CONTROL.
	// Submission must separately admit those packets and the completion tail.
	static bool Decode(const uint32_t* words, size_t count, Dispatch& dispatch)
	{
		dispatch = {};
		if (words == NULL || count < kMediaDwords)
			return false;

		const uint32_t* vfe = words;
		const uint32_t* id = words + 9;
		const uint32_t* curbe = id + 4;
		const uint32_t* walker = curbe + 4;
		const uint32_t* flush = walker + 15;
		if (vfe[0] != 0x70000007 || vfe[1] != 0 || vfe[2] != 0
			|| (vfe[3] & 0xffff) != 0x0200 || vfe[4] != 0
			|| (vfe[5] >> 16) != 2 || (vfe[5] & 1) != 0
			|| vfe[6] != 0 || vfe[7] != 0 || vfe[8] != 0
			|| flush[0] != 0x70040000 || flush[1] != 0)
			return false;

		Dispatch decoded = {};
		decoded.constantCapacity = (vfe[5] & 0xffff) * 32;
		if (!DecodeLoad(id, 0x70020002, decoded.descriptors)
			|| decoded.descriptors.size != kDescriptorDwords * sizeof(uint32_t)
			|| !DecodeLoad(curbe, 0x70010002, decoded.constants)
			|| decoded.constants.size > decoded.constantCapacity
			|| !DecodeWalker(walker, decoded.walker)
			|| decoded.walker.threads > (vfe[3] >> 16) + 1)
			return false;

		const uint64_t idEnd
			= (uint64_t)decoded.descriptors.offset + decoded.descriptors.size;
		const uint64_t curbeEnd
			= (uint64_t)decoded.constants.offset + decoded.constants.size;
		if (decoded.constants.offset < idEnd && decoded.descriptors.offset < curbeEnd)
			return false;
		dispatch = decoded;
		return true;
	}

	static bool DecodeDescriptor(const uint32_t* words, size_t count,
		const Dispatch& dispatch, Descriptor& descriptor)
	{
		descriptor = {};
		// Allow the floating-point and preemption controls while excluding
		// exception, priority, sampler, SLM and barrier state.
		if (words == NULL || count < kDescriptorDwords
			|| (words[0] & 63) != 0 || (words[1] & 0xffff0000) != 0
			|| (words[2] & ~0x1d0000u) != 0 || words[3] != 0
			|| (words[4] & 0xffff0000) != 0 || (words[5] & 0xffff) != 0
			|| words[6] != dispatch.walker.threads
			|| (words[7] & ~0xffu) != 0)
			return false;

		const uint32_t crossThreadBytes = words[7] * 32;
		const uint32_t perThreadBytes = (words[5] >> 16) * 32;
		if ((uint64_t)perThreadBytes * dispatch.walker.threads + crossThreadBytes
			> dispatch.constants.size)
			return false;
		descriptor.kernelOffset = (uint64_t)words[1] << 32 | words[0];
		descriptor.bindingOffset = words[4] & 0xffe0;
		descriptor.bindingCount = words[4] & 31;
		descriptor.crossThreadBytes = crossThreadBytes;
		descriptor.perThreadBytes = perThreadBytes;
		return true;
	}

private:
	static bool DecodeLoad(const uint32_t* words, uint32_t header, Load& load)
	{
		if (words[0] != header || words[1] != 0 || words[2] == 0
			|| (words[2] & ~0x1ffe0u) != 0 || (words[3] & 63) != 0
			|| (uint64_t)words[3] + words[2] > (UINT64_C(1) << 32))
			return false;
		load = {words[3], words[2]};
		return true;
	}

	static bool DecodeWalker(const uint32_t* words, Walker& walker)
	{
		// Exclude predicate, indirect, nonzero group starts, and multi-axis
		// hardware thread counters. ANV lays local threads out in X.
		if (words[0] != 0x7105000d || words[1] != 0 || words[2] != 0
			|| words[3] != 0 || (words[4] & ~0xc000003fu) != 0
			|| words[5] != 0 || words[6] != 0 || words[8] != 0
			|| words[9] != 0 || words[11] != 0 || words[14] != UINT32_MAX)
			return false;

		const uint32_t simd = words[4] >> 30;
		const uint32_t threads = (words[4] & 63) + 1;
		if (simd > 2 || words[7] == 0 || words[10] == 0 || words[12] == 0)
			return false;

		const uint32_t width = 8u << simd;
		const uint32_t mask = words[13];
		const uint32_t laneMask = UINT32_MAX >> (32 - width);
		if (mask == 0 || (mask & ~laneMask) != 0 || (mask & (mask + 1)) != 0)
			return false;
		walker = {{words[7], words[10], words[12]}, threads, width, mask};
		return true;
	}
};

#endif
