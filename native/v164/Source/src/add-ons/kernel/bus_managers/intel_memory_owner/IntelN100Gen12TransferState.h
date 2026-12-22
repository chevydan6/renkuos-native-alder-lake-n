// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_TRANSFER_STATE_H
#define INTEL_N100_GEN12_TRANSFER_STATE_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "IntelN100Gen12ShaderEffectPolicy.h"
#include "IntelN100Gen12TransferVertices.h"

// Retain validated bytes on the heap for one private transfer run.
template<size_t Capacity>
class IntelN100Gen12TransferState {
public:
	using Policy = IntelN100Gen12ShaderEffectPolicy;
	// Expanding the ordinal space must not expand the private code budget.
	static const size_t kCodeLimit = 128 * Policy::kMaxProgramBytes;
	enum {
		kPosition = 0, kAttributes = 64, kViewport = 128, kColor = 192,
		kBlend = 256, kStride = 384
	};

	IntelN100Gen12TransferState() = default;
	IntelN100Gen12TransferState(const IntelN100Gen12TransferState&) = delete;
	IntelN100Gen12TransferState& operator=(const IntelN100Gen12TransferState&) = delete;
	~IntelN100Gen12TransferState() { Reset(); }

	void Reset()
	{
		while (fPrograms != 0)
			free(fCode[--fPrograms].data);
		fCount = fBytes = 0;
	}

	template<class Dynamic>
	bool Append(size_t draw, const IntelN100Gen12TransferVertices& vertices,
		const Dynamic& state, const uint8_t* program, size_t length, bool mip)
	{
		static_assert(sizeof(state.viewport) == 8 && sizeof(state.color) == 24
			&& sizeof(state.blend) == 68, "unexpected indirect record");
		if (draw != fCount || draw >= Capacity || program == NULL
			|| length == 0 || length > Policy::kMaxProgramBytes)
			return false;
		size_t index = 0;
		while (index < fPrograms && (fCode[index].length != length
			|| memcmp(fCode[index].data, program, length) != 0))
			index++;
		if (index == fPrograms) {
			const size_t padded = (length + 63) & ~size_t(63);
			if (padded > kCodeLimit - fBytes)
				return false;
			uint8_t* code = static_cast<uint8_t*>(malloc(length));
			if (code == NULL)
				return false;
			memcpy(code, program, length);
			if (!Valid(code, length, mip)) {
				free(code);
				return false;
			}
			fCode[fPrograms++] = {code, length, fBytes, mip};
			fBytes += padded;
		} else if (fCode[index].mip != mip)
			return false;

		fProgramIndex[draw] = index;
		uint8_t* data = fDynamic[draw];
		memset(data, 0, kStride);
		memcpy(data + kPosition, vertices.position, sizeof(vertices.position));
		memcpy(data + kAttributes, vertices.attributes, sizeof(vertices.attributes));
		memcpy(data + kViewport, state.viewport, sizeof(state.viewport));
		memcpy(data + kColor, state.color, sizeof(state.color));
		memcpy(data + kBlend, state.blend, sizeof(state.blend));
		fCount++;
		return true;
	}

	size_t Count() const { return fCount; }
	size_t Programs() const { return fPrograms; }
	size_t ProgramBytes() const { return fBytes; }
	size_t DynamicBytes() const { return fCount * kStride; }

	bool Offsets(size_t draw, size_t& dynamic, size_t& program) const
	{
		if (draw >= fCount)
			return false;
		dynamic = draw * kStride;
		program = fCode[fProgramIndex[draw]].offset;
		return true;
	}

	bool Copy(uint8_t* dynamic, size_t dynamicBytes, uint8_t* code,
		size_t codeBytes) const
	{
		if (!Fits(dynamic, dynamicBytes, code, codeBytes))
			return false;
		memcpy(dynamic, fDynamic, DynamicBytes());
		memset(code, 0, fBytes);
		for (size_t i = 0; i < fPrograms; i++) {
			const Program& p = fCode[i];
			memcpy(code + p.offset, p.data, p.length);
		}
		return Verify(dynamic, dynamicBytes, code, codeBytes);
	}

	bool Verify(const uint8_t* dynamic, size_t dynamicBytes,
		const uint8_t* code, size_t codeBytes) const
	{
		if (!Fits(dynamic, dynamicBytes, code, codeBytes)
			|| memcmp(dynamic, fDynamic, DynamicBytes()) != 0)
			return false;
		for (size_t i = 0; i < fPrograms; i++) {
			const Program& p = fCode[i];
			if (memcmp(code + p.offset, p.data, p.length) != 0
				|| !Valid(code + p.offset, p.length, p.mip))
				return false;
		}
		return true;
	}

private:
	bool Fits(const uint8_t* dynamic, size_t dynamicBytes, const uint8_t* code,
		size_t codeBytes) const
	{
		const uintptr_t a = uintptr_t(dynamic), b = uintptr_t(code);
		return fCount != 0 && dynamic != NULL && code != NULL
			&& DynamicBytes() <= dynamicBytes && fBytes <= codeBytes
			&& DynamicBytes() <= UINTPTR_MAX - a && fBytes <= UINTPTR_MAX - b
			&& (a + DynamicBytes() <= b || b + fBytes <= a);
	}

	static bool Valid(const uint8_t* code, size_t length, bool mip)
	{
		Policy::Analysis effect = {};
		size_t span = 0;
		return Policy::FindTransferFragmentSpan(code, length, effect, span)
				== Policy::Success && span == length
			&& effect.usesFilteredSampleLz == mip && effect.usesSamplerLoadLz != mip
			&& effect.renderTargetBindingMask == 1 && effect.renderTargetWriteCount == 1
			&& effect.samplerSendCount == 1 && effect.uniquePairCount == 1
			&& effect.samplerIndexMaskByBindingTable[1] == 1;
	}

	struct Program {
		uint8_t* data;
		size_t length;
		size_t offset;
		bool mip;
	};

	size_t fCount = 0, fPrograms = 0, fBytes = 0;
	Program fCode[Capacity];
	size_t fProgramIndex[Capacity];
	uint8_t fDynamic[Capacity][kStride];
};

#endif
