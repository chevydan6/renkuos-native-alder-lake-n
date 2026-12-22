// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12MeshSources.h"
#include <string.h>

// Pack only committed mesh spans. Caller provides a separate private slot,
// retains its lifetime and checks VM placement. No shader or draw approval.
// Keep this map in heap workspace. It retains no pointers to the capture.
class IntelN100Gen12MeshRelocation {
	using Sources = IntelN100Gen12MeshSources;
public:
	enum { Alignment = 256, MaxBytes = Sources::MaxBytes + (Alignment - 1) * Sources::MaxRanges };

	static size_t Required(const Sources& s)
	{
		if (!s.used || s.used > Sources::MaxRanges || !s.bytes || s.bytes > Sources::MaxBytes)
			return 0;
		const uint64_t half = UINT64_C(1) << 47;
		size_t input = 0, output = 0;
		uint64_t end = 0;
		for (size_t i = 0; i < s.used; ++i) {
			const auto& a = s.spans[i];
			if (!a.handle || !a.address || !a.bytes || a.offset != input || a.bytes > s.bytes - input
				|| a.address < end || a.address >= 2 * half
				|| a.bytes > (a.address < half ? half : 2 * half) - a.address
				|| (i && a.address == end && a.handle == s.spans[i - 1].handle))
				return 0;
			input += a.bytes;
			end = a.address + a.bytes;
			output = Offset(output, a.address) + a.bytes;
		}
		return input == s.bytes ? output : 0;
	}

	bool Pack(const Sources& s, uint64_t ownerBase, uint8_t* destination, size_t capacity)
	{
		fCount = 0;
		const size_t bytes = Required(s);
		const uint64_t limit = UINT64_C(1) << 47;
		if (!bytes || !destination || !ownerBase || ownerBase % 4096
			|| ownerBase >= limit || capacity < bytes || capacity > limit - ownerBase)
			return false;
		size_t cursor = 0;
		for (size_t i = 0; i < s.used; ++i) {
			const auto& a = s.spans[i];
			const size_t offset = Offset(cursor, a.address);
			memset(destination + cursor, 0, offset - cursor);
			memcpy(destination + offset, s.data + a.offset, a.bytes);
			fMap[i] = {a.handle, a.address, a.bytes, offset};
			cursor = offset + a.bytes;
		}
		fBase = ownerBase;
		fCount = s.used;
		return true;
	}

	// Only a contained interval from the same allocation can be relocated.
	// The address is the decoded 48-bit address, as in MeshSources::Span.
	bool Lookup(uint64_t handle, uint64_t address, size_t bytes, uint64_t& owner) const
	{
		owner = 0;
		size_t lo = 0, hi = fCount;
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			const auto& a = fMap[mid];
			if (address < a.address)
				hi = mid;
			else if (address - a.address >= a.bytes)
				lo = mid + 1;
			else {
				const size_t delta = size_t(address - a.address);
				if (a.handle != handle || !bytes || bytes > a.bytes - delta)
					return false;
				owner = fBase + a.offset + delta;
				return true;
			}
		}
		return false;
	}

private:
	// Retain all low eight bits even when the start of a merged span is
	// less aligned than an interior RAW, push or vertex reference.
	static size_t Offset(size_t cursor, uint64_t address)
	{
		return cursor + ((address - cursor) & (Alignment - 1));
	}

	Sources::Span fMap[Sources::MaxRanges];
	uint64_t fBase;
	size_t fCount = 0;
};
