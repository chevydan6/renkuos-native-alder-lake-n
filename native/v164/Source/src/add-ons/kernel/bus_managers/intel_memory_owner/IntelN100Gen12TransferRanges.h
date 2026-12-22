// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_TRANSFER_RANGES_H
#define INTEL_N100_GEN12_TRANSFER_RANGES_H

#include <stddef.h>
#include <stdint.h>

// One entry per independent upload. Subsequent mip operations use that
// entry's destination in place. Keep owner offsets, not pointers into
// transient descriptor storage. The caller holds a single VM lease.
template<size_t Capacity>
class IntelN100Gen12TransferRanges {
public:
	struct Range {
		uint64_t handle;
		uint64_t base;
		uint64_t size;
		uint64_t offset;
		uint64_t bytes;

		template<class Owner>
		bool FromOwner(const Owner& r)
		{
			const uint64_t limit = UINT64_C(1) << 48;
			if (!r.clientOwned || r.handle == 0 || r.allocationBase >= limit
				|| r.allocationBytes > limit - r.allocationBase
				|| r.offset >= r.allocationBytes || r.requestedBytes == 0
				|| r.requestedBytes > r.allocationBytes - r.offset
				|| r.requestedAddress != r.allocationBase + r.offset)
				return false;
			*this = {r.handle, r.allocationBase, r.allocationBytes, r.offset,
				r.requestedBytes};
			return true;
		}
	};

	struct Region {
		uint32_t x, y, w, h, width, height;

		bool Valid() const
		{
			return w && h && width <= 16384 && height <= 16384
				&& w <= width && h <= height && x <= width - w && y <= height - h;
		}

		bool Disjoint(const Region& b) const
		{
			return Valid() && b.Valid() && width == b.width && height == b.height
				&& (x + w <= b.x || b.x + b.w <= x || y + h <= b.y || b.y + b.h <= y);
		}
	};

	enum SourceKind { ClientSource, PriorTarget };

	struct Image {
		Range source;
		Range target;
		size_t firstDraw;
		size_t lastLevel;
		bool ys;
		Region region;
		size_t targetImage;
		SourceKind sourceKind;
		size_t producer;
	};

	void Reset()
	{
		fCount = 0;
		fDraws = 0;
	}

	size_t Count() const { return fCount; }
	size_t Draws() const { return fDraws; }

	const Image* At(size_t index) const
	{
		return index < fCount ? &fImages[index] : NULL;
	}

	template<class Source, class Target>
	bool Append(size_t draw, size_t level, const Source& source,
		const Target& target, bool ys = false, Region region = {})
	{
		if (draw != fDraws || draw >= Capacity || (level != 0 && fCount == 0)
			|| (fCount != 0 && fImages[fCount - 1].sourceKind != ClientSource))
			return false;
		const size_t index = level == 0 ? fCount : fCount - 1;
		Image next = {};
		next.ys = ys;
		next.region = region;
		next.targetImage = index;
		if ((region.w || region.h || region.width || region.height || region.x || region.y)
			&& (!ys || level || !region.Valid()))
			return false;
		if (!next.source.FromOwner(source) || !next.target.FromOwner(target)
			|| next.source.handle == next.target.handle
			|| !Separate(next.source, next.target)
			|| (ys && ((target.requestedAddress | next.target.bytes) & 65535)))
			return false;

		if (level != 0) {
			const Image& previous = fImages[index];
			if (previous.region.w || ys != previous.ys || level != previous.lastLevel + 1
				|| !SameStart(next.target, previous.target)
				|| !SameStart(next.source, previous.source)
				|| next.source.bytes != previous.source.bytes
				|| next.target.bytes < previous.target.bytes
				|| (level > 1 && next.target.bytes != previous.target.bytes))
				return false;
		}
		// The first mip can increase the footprint beyond the base tile.
		// Recheck the whole image against every earlier upload in either
		// direction. Multiple uploads may share read-only staging bytes.
		for (size_t i = 0; i < index; ++i) {
			const Image& other = fImages[i];
			if (!Separate(next.target, other.source) || !Separate(next.source, other.target))
				return false;
			if (!Separate(next.target, other.target)) {
				// Only disjoint regions in the identical single-level Ys image
				// can share a destination. Check every preceding rectangle.
				if (!SameStart(next.target, other.target) || next.target.bytes != other.target.bytes
					|| !next.region.Disjoint(other.region))
					return false;
				next.targetImage = other.targetImage;
			}
		}

		next.firstDraw = draw - level;
		next.lastLevel = level;
		fImages[index] = next;
		fCount = index + 1;
		++fDraws;
		return true;
	}

	template<class Source, class Target>
	bool AppendDependentCopy(size_t draw, const Source& source, const Target& target,
		bool ys = false)
	{
		Image next = {};
		next.sourceKind = PriorTarget;
		if (!next.source.FromOwner(source) || !next.target.FromOwner(target))
			return false;
		for (size_t i = 0; i < fCount; ++i) {
			const Range& produced = fImages[i].target;
			if (SameStart(produced, next.source) && produced.bytes == next.source.bytes) {
				next.producer = i;
				return AppendChain(draw, next, ys);
			}
		}
		return false;
	}

private:
	bool AppendChain(size_t draw, Image& next, bool ys)
	{
		// A chain has unique writable envelopes. Descriptor and stream
		// validation separately prove layout, pixel bounds and visibility.
		if (draw != fDraws || draw >= Capacity
			|| !fCount
			|| (ys && (((next.target.base + next.target.offset) | next.target.bytes) & 65535)))
			return false;
		for (size_t i = 0; i < fCount; ++i) {
			if (fImages[i].region.w || fImages[i].lastLevel != 0
				|| !Separate(next.target, fImages[i].source)
				|| !Separate(next.target, fImages[i].target))
				return false;
		}
		next.firstDraw = draw;
		next.targetImage = fCount;
		next.ys = ys;
		fImages[fCount++] = next;
		++fDraws;
		return true;
	}

	static bool SameStart(const Range& a, const Range& b)
	{
		return a.handle == b.handle && a.base == b.base
			&& a.size == b.size && a.offset == b.offset;
	}

	static bool Separate(const Range& a, const Range& b)
	{
		// Never infer disjointness from different VAs of the same object.
		if (a.handle == b.handle && (a.base != b.base || a.size != b.size))
			return false;
		return a.base + a.offset + a.bytes <= b.base + b.offset
			|| b.base + b.offset + b.bytes <= a.base + a.offset;
	}

	Image fImages[Capacity];
	size_t fCount = 0;
	size_t fDraws = 0;
};

#endif
