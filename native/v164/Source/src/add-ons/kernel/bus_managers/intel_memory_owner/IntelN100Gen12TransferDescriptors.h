// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_TRANSFER_DESCRIPTORS_H
#define INTEL_N100_GEN12_TRANSFER_DESCRIPTORS_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "IntelN100Gen12SampledSurfaceState.h"
#include "IntelN100Gen12TransferBase.h"
#include "IntelN100Gen12TransferMip.h"
#include "IntelN100Gen12TransferYf.h"
#include "IntelN100Gen12TypedReadPolicy.h"


// The transfer walk freezes these four states together under its root lease.
// The caller must use BindDraw on that same captured payload and draw ordinal.
// These functions validate descriptor shape and relocation, not VM ownership.
// Both heaps are private until every draw and the final command stream verify.
class IntelN100Gen12TransferDescriptors {
public:
	struct Frozen {
		uint32_t target[16];
		uint32_t sampled[16];
		uint32_t sampler[4];
		uint32_t border[4];
	};

	static const size_t kSmall = 128;
	static const size_t kMaxDraws = 1024;

	static size_t Slots(size_t count) { return count <= kSmall ? kSmall : kMaxDraws; }
	static size_t SurfaceBytes(size_t slots) { return slots * (32 + 128); }
	static size_t SamplerBytes(size_t slots) { return slots * 32; }
	static size_t BorderBytes(size_t slots) { return slots * 64; }

	struct Heaps {
		uint8_t* surface;
		size_t surfaceBytes;
		uint8_t* dynamic;
		size_t dynamicBytes;
		uint32_t samplerBase;
		uint32_t borderBase;
		size_t slots = kSmall;
	};

	static uint32_t TableOffset(size_t draw) { return uint32_t(draw * 32); }
	static uint32_t TargetOffset(size_t draw, size_t slots = kSmall)
	{
		return uint32_t(slots * 32 + draw * 128);
	}
	static uint32_t SampledOffset(size_t draw, size_t slots = kSmall)
	{
		return TargetOffset(draw, slots) + 64;
	}

	// Bind each original state pair to the exact captured range before its
	// addresses are replaced. Coalesced page offsets alone cannot distinguish
	// two independent small uploads into the same page.
	template<class Layout>
	static bool MatchesPlan(size_t draw, const Frozen& f, const Layout& layout)
	{
		if (draw >= kMaxDraws)
			return false;
		for (size_t i = 0; i < layout.ImageCount(); ++i) {
			const auto* image = layout.ImageAt(i);
			if (!image || draw < image->firstDraw)
				return false;
			const size_t level = draw - image->firstDraw;
			if (level > image->lastLevel)
				continue;
			Footprint view;
			const auto* target = layout.TargetAt(image->targetIndex);
			if (!target || !DecodePair(f, level, view)
				|| view.target != target->RequestedAddress()
				|| target->owner.bytes != image->targetBytes
				|| image->targetStorageOffset != target->relocatedOffset)
				return false;
			// The first mip can grow the base upload's tiled envelope.
			// Every filtered draw must cover the same full chain.
			if (level != 0)
				return view.extent == image->targetBytes;
			if (view.extent > image->targetBytes
				|| (image->lastLevel == 0 && view.extent != image->targetBytes))
				return false;

			if (image->sourceKind == Layout::Ranges::PriorTarget) {
				const auto* source = layout.TargetAt(image->sourceTargetIndex);
				return source && image->sourceTargetIndex < image->targetIndex
					&& source->RequestedAddress() == view.source
					&& source->owner.bytes == view.length && view.length == image->sourceBytes
					&& source->relocatedOffset == image->sourceStorageOffset;
			}
			const auto* source = layout.SourceAt(image->sourceIndex);
			if (!source || image->sourceStorageOffset < source->storageOffset)
				return false;
			const uint64_t delta = image->sourceStorageOffset - source->storageOffset;
			return delta < source->ownerPageBytes && view.length == image->sourceBytes
				&& view.length <= source->ownerPageBytes - delta
				&& view.source == source->base + source->ownerPageOffset + delta;
		}
		return false;
	}

	template<class Binding>
	static bool Write(size_t draw, const Frozen& f, const Binding& b, const Heaps& h)
	{
		if (!ValidSlots(draw, h) || !ValidInputs(f, b))
			return false;

		const uint32_t table[8] = {TargetOffset(draw, h.slots), SampledOffset(draw, h.slots)};
		const uint32_t border = h.borderBase + uint32_t(draw * 64);
		Frozen copy = f;
		SetAddress(copy.target, b.target);
		SetAddress(copy.sampled, b.sampled);
		copy.sampler[2] = border;
		if (!ValidPair(copy, b.level) || !ValidSampler(copy, h.dynamicBytes))
			return false;

		memcpy(h.surface + TableOffset(draw), table, sizeof(table));
		memcpy(h.surface + table[0], copy.target, sizeof(copy.target));
		memcpy(h.surface + table[1], copy.sampled, sizeof(copy.sampled));
		uint8_t* sampler = h.dynamic + h.samplerBase + draw * 32;
		memcpy(sampler, copy.sampler, sizeof(copy.sampler));
		memset(sampler + sizeof(copy.sampler), 0, 32 - sizeof(copy.sampler));
		memcpy(h.dynamic + border, copy.border, sizeof(copy.border));
		memset(h.dynamic + border + sizeof(copy.border), 0, 64 - sizeof(copy.border));
		return true;
	}

	template<class Binding>
	static bool Verify(size_t draw, const Frozen& f, const Binding& b, const Heaps& h)
	{
		if (!ValidSlots(draw, h) || !ValidInputs(f, b))
			return false;

		// Follow the copied links only after matching the exact assigned slots.
		uint32_t table[8];
		memcpy(table, h.surface + TableOffset(draw), sizeof(table));
		if (table[0] != TargetOffset(draw, h.slots) || table[1] != SampledOffset(draw, h.slots))
			return false;
		for (size_t i = 2; i < 8; ++i) {
			if (table[i] != 0)
				return false;
		}

		Frozen actual = {};
		memcpy(actual.target, h.surface + table[0], sizeof(actual.target));
		memcpy(actual.sampled, h.surface + table[1], sizeof(actual.sampled));
		const uint8_t* sampler = h.dynamic + h.samplerBase + draw * 32;
		memcpy(actual.sampler, sampler, sizeof(actual.sampler));
		if (!ValidSampler(actual, h.dynamicBytes)
			|| actual.sampler[0] != f.sampler[0] || actual.sampler[1] != f.sampler[1]
			|| actual.sampler[2] != h.borderBase + draw * 64
			|| actual.sampler[3] != f.sampler[3]
			|| !ValidPair(actual, b.level)
			|| !Matches(actual.target, f.target, b.target)
			|| !Matches(actual.sampled, f.sampled, b.sampled))
			return false;

		const uint8_t* border = h.dynamic + actual.sampler[2];
		const uint8_t zero[48] = {};
		return memcmp(sampler + 16, zero, 16) == 0
			&& memcmp(border, f.border, sizeof(f.border)) == 0
			&& memcmp(border + 16, zero, sizeof(zero)) == 0;
	}

private:
	using Typed = IntelN100Gen12TypedReadPolicy;
	using Yf = IntelN100Gen12TransferYf;
	static const uint64_t kLimit = UINT64_C(1) << 48;

	static bool ValidSlots(size_t draw, const Heaps& h)
	{
		if ((h.slots != kSmall && h.slots != kMaxDraws)
			|| draw >= h.slots || !h.surface || !h.dynamic
			|| h.surfaceBytes < SurfaceBytes(h.slots) || h.dynamicBytes > UINT32_MAX
			|| h.samplerBase % 32 != 0 || h.borderBase % 64 != 0)
			return false;

		const uintptr_t s = reinterpret_cast<uintptr_t>(h.surface);
		const uintptr_t d = reinterpret_cast<uintptr_t>(h.dynamic);
		const uint64_t samplerEnd = uint64_t(h.samplerBase) + SamplerBytes(h.slots);
		const uint64_t borderEnd = uint64_t(h.borderBase) + BorderBytes(h.slots);
		return h.surfaceBytes <= UINTPTR_MAX - s && h.dynamicBytes <= UINTPTR_MAX - d
			&& (s + h.surfaceBytes <= d || d + h.dynamicBytes <= s)
			&& samplerEnd <= h.dynamicBytes && borderEnd <= h.dynamicBytes
			&& (samplerEnd <= h.borderBase || borderEnd <= h.samplerBase);
	}

	static uint64_t Canonical(uint64_t address)
	{
		return address < kLimit / 2 ? address : address | ~(kLimit - 1);
	}

	static void SetAddress(uint32_t (&state)[16], uint64_t address)
	{
		state[8] = uint32_t(address);
		state[9] = uint32_t(Canonical(address) >> 32);
	}

	static bool Matches(const uint32_t (&actual)[16], const uint32_t (&original)[16],
		uint64_t expected)
	{
		const uint64_t raw = uint64_t(actual[9]) << 32 | actual[8];
		return raw == Canonical(expected)
			&& memcmp(actual, original, 8 * sizeof(uint32_t)) == 0
			&& memcmp(actual + 10, original + 10, 6 * sizeof(uint32_t)) == 0;
	}

	static bool ValidSampler(const Frozen& f, uint64_t heapBytes)
	{
		uint32_t offset;
		return Typed::ValidateLoadLzSampler(reinterpret_cast<const uint8_t*>(f.sampler),
			sizeof(f.sampler), heapBytes, offset);
	}

	template<class Binding>
	static bool ValidInputs(const Frozen& f, const Binding& b)
	{
		// The original border interval was resolved and copied by the walk.
		// Here only validate its encoding, never index a client heap again.
		return b.sampled != 0 && b.sampled < kLimit && b.target != 0
			&& b.target < kLimit && (b.sampled == b.target) == (b.level != 0)
			&& ValidSampler(f, UINT64_C(1) << 32) && ValidPair(f, b.level);
	}

	struct Footprint {
		uint64_t source, length, target, extent;
	};

public:
	// BLORP represents a buffer as tightly packed UINT4 texels.
	static bool Uint4View(const uint32_t (&words)[16], uint64_t& address, uint64_t& bytes)
	{
		if (words[0] == 0x20094000) {
			Typed::SurfaceRead read;
			if (!Typed::DecodeTransferUint4Source(reinterpret_cast<const uint8_t*>(words),
					sizeof(words), read))
				return false;
			address = read.baseAddress;
			bytes = read.requiredBytes;
			return (address & 15) == 0;
		}
		using Surface = IntelN100Gen12SampledSurfaceState;
		Surface::SurfaceState state;
		Surface::SurfaceFootprint footprint;
		if (words[0] != 0x20097000
			|| !Surface::DecodeTransferTarget(reinterpret_cast<const uint8_t*>(words),
				sizeof(words), state)
			|| !Surface::ComputeTransferTargetFootprint(state, footprint))
			return false;
		address = state.baseAddress;
		bytes = footprint.mainImageBytes;
		return address && !(address & 4095);
	}

private:
	static bool ValidPair(const Frozen& f, size_t level)
	{
		Footprint view;
		return DecodePair(f, level, view);
	}

	static bool DecodePair(const Frozen& f, size_t level, Footprint& view)
	{
		using Mip = IntelN100Gen12TransferMip;
		using Base = IntelN100Gen12TransferBase;
		using Surface = IntelN100Gen12SampledSurfaceState;
		const auto& src = f.sampled;
		const auto& dst = f.target;
		if (level > 14 || (src[2] != dst[2]
			&& (level != 0 || !Yf::FitsRegion(src, dst))))
			return false;
		uint64_t& source = view.source;
		uint64_t& length = view.length;
		uint64_t& target = view.target;
		uint64_t& extent = view.extent;
		const bool yf = dst[0] == 0x231d7000;
		if (level != 0) {
			if (yf) {
				if (!Yf::DecodePair(src, dst, level, target, extent))
					return false;
				source = target;
				length = extent;
				return true;
			}
			Mip::Pair pair;
			if (!Mip::Decode(src, dst, pair) || pair.level != level)
				return false;
			source = target = pair.image.address;
			length = extent = pair.image.bytes;
			return true;
		}

		if (dst[0] == 0x20094000) {
			if (!Uint4View(src, source, length) || !Uint4View(dst, target, extent))
				return false;
		} else if (dst[0] == 0x20097000) {
			Typed::SurfaceRead read;
			Surface::SurfaceState state;
			Surface::SurfaceFootprint footprint;
			if (!Typed::DecodeTransferUint4Source(reinterpret_cast<const uint8_t*>(src),
					sizeof(src), read)
				|| !Surface::DecodeTransferTarget(reinterpret_cast<const uint8_t*>(dst),
					sizeof(dst), state)
				|| !Surface::ComputeTransferTargetFootprint(state, footprint))
				return false;
			source = read.baseAddress;
			length = read.requiredBytes;
			target = state.baseAddress;
			extent = footprint.mainImageBytes;
		} else if (dst[0] == 0x231db000) {
			Mip::Image image;
			if (!Base::DecodeSource(src, true, source, length) || !Mip::DecodeBase(dst, image))
				return false;
			target = image.address;
			extent = image.bytes;
		} else if (!Base::DecodeSource(src, yf, source, length)
			|| !(yf ? Yf::Decode(dst, true, 0, target, extent)
				: Base::DecodeUint16Target(dst, target, extent)))
			return false;

		return target != 0 && (source + length <= target || target + extent <= source);
	}
};

#endif
