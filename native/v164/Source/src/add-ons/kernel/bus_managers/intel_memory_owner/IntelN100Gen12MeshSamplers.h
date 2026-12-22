// SPDX-License-Identifier: MIT
#pragma once

#include "IntelN100Gen12SamplerState.h"
#include <string.h>

// Decode immutable snapshots only. The caller proves the active shader,
// sample messages, matching views, block layout and lease on each referenced
// border range. Neither mode nor heap size may be inferred from sampler bytes.
class IntelN100Gen12MeshSamplers {
	using Sampler = IntelN100Gen12SamplerState;
public:
	enum Mode { Normalized, Pixel, Lightmap };
	struct Report {
		unsigned count;
		Sampler::SamplerState states[2];
	};

	static bool Decode(const uint8_t* data, size_t bytes, Mode mode,
		uint64_t heapBytes, Report& out)
	{
		out = {};
		const unsigned count = Count(mode);
		if (!data || !count || bytes != count * Sampler::kSamplerStateBytes)
			return false;
		Report candidate = {};
		candidate.count = count;
		for (unsigned i = 0; i < count; ++i) {
			const uint8_t* p = data + i * Sampler::kSamplerStateBytes;
			auto& state = candidate.states[i];
			if (mode == Pixel) {
				if (!Sampler::InspectPixelNearest(p, Sampler::kSamplerStateBytes,
						heapBytes, state))
					return false;
			} else if (!Sampler::Decode(p, Sampler::kSamplerStateBytes, heapBytes, state))
				return false;
		}
		out = candidate;
		return true;
	}

	// One owner offset per decoded state, in sampler order. Caller places
	// the corresponding 16-byte borders and proves absence of overlap with
	// unrelated heap objects. No destination bytes change on failure.
	static bool Relocate(const uint8_t* data, size_t bytes, Mode mode,
		uint64_t heapBytes, const uint32_t* borderOffsets, uint64_t ownerHeapBytes,
		uint8_t* dst, size_t dstBytes)
	{
		uint8_t block[2 * Sampler::kSamplerStateBytes];
		if (!data || !borderOffsets || !dst || bytes > sizeof(block) || dstBytes < bytes)
			return false;
		memcpy(block, data, bytes);
		Report report;
		if (!Decode(block, bytes, mode, heapBytes, report))
			return false;
		for (unsigned i = 0; i < report.count; ++i) {
			auto& state = report.states[i];
			state.borderColorOffset = borderOffsets[i];
			if (!Sampler::ValidateBorderColorRange(state, ownerHeapBytes))
				return false;
			// Little-endian DW2 bits 31:6 hold the border pointer.
			// Preserve the low six sampler control bits.
			uint8_t* field = block + i * Sampler::kSamplerStateBytes + 8;
			const uint32_t dw = state.borderColorOffset | (field[0] & 63u);
			for (unsigned j = 0; j < 4; ++j)
				field[j] = uint8_t(dw >> (8 * j));
		}
		if (!Decode(block, bytes, mode, ownerHeapBytes, report))
			return false;
		memcpy(dst, block, bytes);
		return true;
	}

private:
	static unsigned Count(Mode mode)
	{
		switch (mode) {
			case Normalized:
			case Pixel:
				return 1;
			case Lightmap:
				return 2;
		}
		return 0;
	}
};
