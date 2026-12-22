// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_TRANSFER_LAYOUT_H
#define INTEL_N100_GEN12_TRANSFER_LAYOUT_H

#include <stddef.h>
#include <stdint.h>

#include "IntelN100Gen12TransferRanges.h"

// Bounded relocation plan for a validated transfer run. Staging ranges are
// rounded to pages and coalesced per owner allocation. Target page spans get
// separate, page-aligned slots so no destination tiles alias in the new image.
template<size_t Capacity>
class IntelN100Gen12TransferLayout {
public:
	typedef IntelN100Gen12TransferRanges<Capacity> Ranges;
	typedef typename Ranges::Range OwnerRange;
	static const uint64_t kGpuLimit = UINT64_C(1) << 48;
	static const uint64_t kPageBytes = 4096;

	struct SourceRelocation {
		uint64_t handle;
		uint64_t base;
		uint64_t size;
		uint64_t ownerPageOffset;
		uint64_t ownerPageBytes;
		uint64_t storageOffset;
	};

	struct TargetRelocation {
		OwnerRange owner;
		uint64_t ownerPageOffset;
		uint64_t ownerPageBytes;
		uint64_t storageOffset;
		uint64_t storageBytes;
		uint64_t relocatedOffset;
		bool ys;

		uint64_t RequestedAddress() const { return owner.base + owner.offset; }
	};

	struct ImageRelocation {
		size_t sourceIndex;
		size_t targetIndex;
		uint64_t sourceStorageOffset;
		uint64_t sourceBytes;
		uint64_t targetStorageOffset;
		uint64_t targetBytes;
		size_t firstDraw;
		size_t lastLevel;
		typename Ranges::SourceKind sourceKind;
		size_t sourceTargetIndex;
	};

	void Reset()
	{
		fSourceCount = 0;
		fTargetCount = 0;
		fImageCount = 0;
		fStorageRequired = 0;
		fTargetAlignment = kPageBytes;
	}

	bool Build(const Ranges& ranges)
	{
		Reset();
		if (ranges.Count() == 0 || ranges.Count() > Capacity
			|| ranges.Draws() == 0 || ranges.Draws() > Capacity)
			return false;

		size_t expectedDraw = 0;
		for (size_t i = 0; i < ranges.Count(); ++i) {
			const typename Ranges::Image* image = ranges.At(i);
			if (image == NULL || expectedDraw >= ranges.Draws()
				|| image->firstDraw != expectedDraw
				|| image->lastLevel > ranges.Draws() - expectedDraw - 1
				|| !IsValid(image->target)
				|| !IsValid(image->source) || !Disjoint(image->source, image->target)
				|| (image->sourceKind == Ranges::ClientSource
					&& image->source.handle == image->target.handle))
				return Fail();

			uint64_t targetPageOffset, targetPageBytes;
			if (!CheckIdentity(image->target, false)
				|| !PageEnvelope(image->target, targetPageOffset, targetPageBytes))
				return Fail();

			if (image->sourceKind == Ranges::ClientSource) {
				uint64_t sourcePageOffset, sourcePageBytes;
				if (!CheckIdentity(image->source, true)
					|| !PageEnvelope(image->source, sourcePageOffset, sourcePageBytes))
					return Fail();
				fSources[fSourceCount++] = {image->source.handle,
					image->source.base, image->source.size, sourcePageOffset,
					sourcePageBytes, 0};
			}
			size_t targetIndex = fTargetCount;
			if (image->targetImage == i) {
				fTargets[fTargetCount++] = {image->target, targetPageOffset,
					targetPageBytes, 0, targetPageBytes, 0, image->ys};
			} else {
				if (image->targetImage >= i)
					return Fail();
				targetIndex = fImages[image->targetImage].targetIndex;
			}
			fImages[fImageCount++] = {0, targetIndex, 0, image->source.bytes, 0,
				image->target.bytes, image->firstDraw, image->lastLevel, image->sourceKind, 0};
			expectedDraw += image->lastLevel + 1;
		}
		if (expectedDraw != ranges.Draws())
			return Fail();

		SortSources();
		if (!CoalesceSources() || !ValidateDisjointPageSpans())
			return Fail();

		uint64_t storageOffset = 0;
		for (size_t i = 0; i < fSourceCount; ++i) {
			fSources[i].storageOffset = storageOffset;
			if (!Add(storageOffset, fSources[i].ownerPageBytes, storageOffset))
				return Fail();
		}
		const uint64_t targetStart = storageOffset;
		for (size_t i = 0; i < fTargetCount; ++i) {
			TargetRelocation& target = fTargets[i];
			if (target.ys) {
				// Align relative to the writable target span. Keep the
				// private gap out of all client copy and output ranges.
				fTargetAlignment = 65536;
				const uint64_t padding = (targetStart - storageOffset) & 65535;
				if ((target.RequestedAddress() | target.owner.bytes) & 65535
					|| !Add(storageOffset, padding, storageOffset))
					return Fail();
			}
			target.storageOffset = storageOffset;
			target.storageBytes = target.ownerPageBytes;
			const uint64_t inPageOffset = target.owner.offset
				- target.ownerPageOffset;
			if (!Add(storageOffset, inPageOffset, target.relocatedOffset)
				|| !Add(storageOffset, target.storageBytes, storageOffset))
				return Fail();
		}
		fStorageRequired = storageOffset;

		for (size_t i = 0; i < fImageCount; ++i) {
			const typename Ranges::Image* sourceImage = ranges.At(i);
			ImageRelocation& relocation = fImages[i];
			relocation.targetStorageOffset = fTargets[relocation.targetIndex].relocatedOffset;
			if (sourceImage->sourceKind == Ranges::PriorTarget) {
				if (sourceImage->producer >= i)
					return Fail();
				const auto& producer = fImages[sourceImage->producer];
				relocation.sourceTargetIndex = producer.targetIndex;
				relocation.sourceStorageOffset = producer.targetStorageOffset;
				continue;
			}
			size_t sourceIndex;
			if (!FindSource(sourceImage->source, sourceIndex))
				return Fail();
			const SourceRelocation& source = fSources[sourceIndex];
			if (sourceImage->source.offset < source.ownerPageOffset)
				return Fail();
			const uint64_t sourceDelta = sourceImage->source.offset
				- source.ownerPageOffset;
			if (sourceDelta > source.ownerPageBytes
				|| sourceImage->source.bytes > source.ownerPageBytes - sourceDelta
				|| !Add(source.storageOffset, sourceDelta,
					relocation.sourceStorageOffset))
				return Fail();
			relocation.sourceIndex = sourceIndex;
		}
		return true;
	}

	size_t SourceCount() const { return fSourceCount; }
	size_t TargetCount() const { return fTargetCount; }
	size_t ImageCount() const { return fImageCount; }
	uint64_t TargetAlignment() const { return fTargetAlignment; }
	uint64_t StorageRequired() const { return fStorageRequired; }

	const SourceRelocation* SourceAt(size_t index) const
	{
		return index < fSourceCount ? &fSources[index] : NULL;
	}

	const TargetRelocation* TargetAt(size_t index) const
	{
		return index < fTargetCount ? &fTargets[index] : NULL;
	}

	const ImageRelocation* ImageAt(size_t index) const
	{
		return index < fImageCount ? &fImages[index] : NULL;
	}

private:
	struct Identity {
		uint64_t handle;
		uint64_t base;
		uint64_t size;
	};

	bool Fail()
	{
		Reset();
		return false;
	}

	static bool IsValid(const OwnerRange& range)
	{
		return range.handle != 0 && range.base < kGpuLimit
			&& range.size != 0 && range.size <= kGpuLimit - range.base
			&& range.offset < range.size && range.bytes != 0
			&& range.bytes <= range.size - range.offset;
	}

	static bool Disjoint(const OwnerRange& a, const OwnerRange& b)
	{
		const uint64_t aStart = a.base + a.offset;
		const uint64_t bStart = b.base + b.offset;
		const uint64_t aEnd = aStart + a.bytes;
		const uint64_t bEnd = bStart + b.bytes;
		return aEnd <= bStart || bEnd <= aStart;
	}

	static bool PageEnvelope(const OwnerRange& range, uint64_t& offset,
		uint64_t& bytes)
	{
		offset = 0;
		bytes = 0;
		const uint64_t start = range.base + range.offset;
		const uint64_t end = start + range.bytes;
		const uint64_t pageStart = start & ~(kPageBytes - 1);
		uint64_t pageEnd = end;
		const uint64_t remainder = end & (kPageBytes - 1);
		if (remainder != 0) {
			const uint64_t padding = kPageBytes - remainder;
			if (padding > kGpuLimit - end)
				return false;
			pageEnd += padding;
		}
		const uint64_t allocationEnd = range.base + range.size;
		if (pageStart < range.base || pageEnd > allocationEnd
			|| pageEnd <= pageStart)
			return false;
		offset = pageStart - range.base;
		bytes = pageEnd - pageStart;
		return true;
	}

	bool CheckIdentity(const OwnerRange& range, bool source) const
	{
		for (size_t i = 0; i < (source ? fSourceCount : fTargetCount); ++i) {
			const Identity previous = source
				? Identity{fSources[i].handle, fSources[i].base,
					fSources[i].size}
				: Identity{fTargets[i].owner.handle, fTargets[i].owner.base,
					fTargets[i].owner.size};
			if (previous.handle == range.handle
				&& (previous.base != range.base || previous.size != range.size))
				return false;
		}
		return true;
	}

	static bool LessSource(const SourceRelocation& a,
		const SourceRelocation& b)
	{
		if (a.handle != b.handle)
			return a.handle < b.handle;
		if (a.base != b.base)
			return a.base < b.base;
		if (a.size != b.size)
			return a.size < b.size;
		return a.ownerPageOffset < b.ownerPageOffset;
	}

	void SortSources()
	{
		for (size_t i = 1; i < fSourceCount; ++i) {
			const SourceRelocation value = fSources[i];
			size_t position = i;
			while (position != 0 && LessSource(value,
					fSources[position - 1])) {
				fSources[position] = fSources[position - 1];
				--position;
			}
			fSources[position] = value;
		}
	}

	bool CoalesceSources()
	{
		size_t mergedCount = 0;
		for (size_t i = 0; i < fSourceCount; ++i) {
			const SourceRelocation current = fSources[i];
			if (mergedCount != 0) {
				SourceRelocation& previous = fSources[mergedCount - 1];
				if (previous.handle == current.handle) {
					if (previous.base != current.base
						|| previous.size != current.size)
						return false;
					const uint64_t previousEnd = previous.ownerPageOffset
						+ previous.ownerPageBytes;
					const uint64_t currentEnd = current.ownerPageOffset
						+ current.ownerPageBytes;
					if (current.ownerPageOffset <= previousEnd) {
						if (currentEnd > previousEnd)
							previous.ownerPageBytes = currentEnd
								- previous.ownerPageOffset;
						continue;
					}
				}
			}
			fSources[mergedCount++] = current;
		}
		fSourceCount = mergedCount;
		return true;
	}

	static bool Overlap(uint64_t aStart, uint64_t aBytes,
		uint64_t bStart, uint64_t bBytes)
	{
		const uint64_t aEnd = aStart + aBytes;
		const uint64_t bEnd = bStart + bBytes;
		return aStart < bEnd && bStart < aEnd;
	}

	bool ValidateDisjointPageSpans() const
	{
		for (size_t i = 0; i < fTargetCount; ++i) {
			const TargetRelocation& target = fTargets[i];
			const uint64_t targetStart = target.owner.base
				+ target.ownerPageOffset;
			for (size_t j = 0; j < i; ++j) {
				const TargetRelocation& previous = fTargets[j];
				if (Overlap(targetStart, target.ownerPageBytes,
						previous.owner.base + previous.ownerPageOffset,
						previous.ownerPageBytes))
					return false;
			}
			for (size_t j = 0; j < fSourceCount; ++j) {
				const SourceRelocation& source = fSources[j];
				if (Overlap(targetStart, target.ownerPageBytes,
						source.base + source.ownerPageOffset,
						source.ownerPageBytes))
					return false;
			}
		}
		for (size_t i = 0; i < fSourceCount; ++i) {
			const SourceRelocation& source = fSources[i];
			for (size_t j = 0; j < i; ++j) {
				const SourceRelocation& previous = fSources[j];
				if (Overlap(source.base + source.ownerPageOffset,
						source.ownerPageBytes,
						previous.base + previous.ownerPageOffset,
						previous.ownerPageBytes))
					return false;
			}
		}
		return true;
	}

	bool FindSource(const OwnerRange& range, size_t& index) const
	{
		for (size_t i = 0; i < fSourceCount; ++i) {
			const SourceRelocation& source = fSources[i];
			if (source.handle != range.handle || source.base != range.base
				|| source.size != range.size
				|| range.offset < source.ownerPageOffset)
				continue;
			const uint64_t delta = range.offset - source.ownerPageOffset;
			if (delta <= source.ownerPageBytes
				&& range.bytes <= source.ownerPageBytes - delta) {
				index = i;
				return true;
			}
		}
		return false;
	}

	static bool Add(uint64_t left, uint64_t right, uint64_t& result)
	{
		if (right > UINT64_MAX - left)
			return false;
		result = left + right;
		return result <= kGpuLimit;
	}

	SourceRelocation fSources[Capacity] = {};
	TargetRelocation fTargets[Capacity] = {};
	ImageRelocation fImages[Capacity] = {};
	size_t fSourceCount = 0;
	size_t fTargetCount = 0;
	size_t fImageCount = 0;
	uint64_t fStorageRequired = 0;
	uint64_t fTargetAlignment = kPageBytes;
};

#endif
