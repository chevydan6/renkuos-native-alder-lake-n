// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12MeshRelocation.h"

// Pass the unchanged private copy of the primary validated by MeshFetch::Check
// with overlays. The caller owns separate slots, the lease and final validation.
// Discard the map, command copy and destination on failure. No shader approval.
class IntelN100Gen12MeshInputPackets {
	using Map = IntelN100Gen12MeshRelocation;
	using Sources = IntelN100Gen12MeshSources;
	using Fetch = IntelN100Gen12FrameFetch;
public:
	template<class Work>
	static size_t Required(const Work& work)
	{
		const size_t n = Map::Required(work.sources);
		if (!n || !work.bindings.committed || work.excludedCount != 8 || !work.used
			|| work.used > sizeof(work.prefixes) / sizeof(work.prefixes[0]))
			return 0;
		size_t total = 0, stored = 0;
		for (size_t i = 0; i < work.used; ++i) {
			const auto& p = work.prefixes[i];
			if (!p.address || p.address % 4 || !p.bytes || p.bytes % 2 || p.offset != total
				|| p.bytes > sizeof(work.indices) - total)
				return 0;
			total += p.bytes;
			stored += Align(p.bytes);
		}
		return Align(n) + sizeof(work.overlayVertices) + Align(sizeof(work.overlayIndices)) + stored;
	}

	template<class Work>
	static bool Pack(const Work& work, uint32_t* words, size_t count, uint64_t base,
		uint8_t* slot, size_t capacity, Map& map)
	{
		const size_t required = Required(work);
		if (!required || !words || count < 35 || count > IntelN100Gen12MeshBindings::MaxDwords || capacity < required
			|| !map.Pack(work.sources, base, slot, capacity))
			return false;
		const size_t n = Map::Required(work.sources);
		const size_t vertex = Align(n), index = vertex + sizeof(work.overlayVertices);
		const size_t prefixes = index + Align(sizeof(work.overlayIndices));
		memset(slot + n, 0, required - n);
		memcpy(slot + vertex, work.overlayVertices, sizeof(work.overlayVertices));
		memcpy(slot + index, work.overlayIndices, sizeof(work.overlayIndices));
		size_t cursor = prefixes;
		for (size_t k = 0; k < work.used; ++k) {
			const auto& prefix = work.prefixes[k];
			memcpy(slot + cursor, work.indices + prefix.offset, prefix.bytes);
			cursor += Align(prefix.bytes);
		}
		size_t clears = 0, pushes = 0, overlayVB = 0, overlayIB = 0;
		for (size_t i = 35; i < count;) {
			auto* p = words + i;
			const auto h = *p;
			const size_t len = !h || h == 0x680b0000 || h == 0x05000000 ? 1 : 2 + (h & 255);
			if (len > count - i)
				return false;
			if (h == 0x78080007) {
				if (!Direct(work.sources, map, p + 2, p[4], false)
					|| !Direct(work.sources, map, p + 6, p[8], false))
					return false;
				++clears;
			} else if (h == 0x78150409 || h == 0x78170409) {
				for (unsigned k = 0; k < 2; ++k) {
					const size_t bytes = ((p[2] >> (16 * k)) & 65535) * 32;
					if (bytes && !Direct(work.sources, map, p + 7 + 2 * k, bytes, false))
						return false;
				}
				++pushes;
			} else if (h == 0x78080003 || h == 0x780a0003) {
				const bool vb = h == 0x78080003;
				uint64_t address;
				if (!Fetch::Address(p + 2, p[4], address))
					return false;
				if (i >= work.composite.vertexBuffer) {
					const auto& r = work.excluded[vb ? 6 : 7];
					if (address != r.requestedAddress || p[4] != r.requestedBytes
						|| p[4] != (vb ? sizeof(work.overlayVertices) : sizeof(work.overlayIndices)))
						return false;
					Store(p + 2, base + (vb ? vertex : index));
					++(vb ? overlayVB : overlayIB);
				} else if (vb) {
					if (!Direct(work.sources, map, p + 2, p[4], true))
						return false;
				} else {
					size_t k = 0, offset = prefixes;
					while (k < work.used && work.prefixes[k].address != address)
						offset += Align(work.prefixes[k++].bytes);
					if (k == work.used || !p[4])
						return false;
					const auto& prefix = work.prefixes[k];
					Store(p + 2, base + offset);
					if (p[4] > prefix.bytes)
						p[4] = uint32_t(prefix.bytes);
				}
			} else if (h == 0x05000000)
				return clears == 4 && pushes == work.sources.packets && overlayVB == 2
					&& overlayIB == 1 && i + 1 == count;
			i += len;
		}
		return false;
	}

	// Check the final private command stream against the immutable validated
	// primary. Other stages relocate code, surfaces and dynamic state. Inspect
	// input packet boundaries, exact destinations and draw operands here.
	template<class Work>
	static bool Verify(const Work& work, const uint32_t* primary, const uint32_t* words,
		size_t count, uint64_t base, const uint8_t* slot, size_t capacity, const Map& map)
	{
		using Push = IntelN100Gen12PushConstantPolicy;
		const size_t required = Required(work);
		const uint64_t limit = UINT64_C(1) << 47;
		if (!primary || !words || !slot || count < 35 || count > IntelN100Gen12MeshBindings::MaxDwords
			|| !required || required > capacity || !base || base % 4096
			|| base >= limit || capacity > limit - base)
			return false;

		// Verify each merged source once, including the RAW tails beyond
		// pushed prefixes. Reconstruct the layout without trusting the map.
		const auto& s = work.sources;
		size_t cursor = 0;
		for (size_t i = 0; i < s.used; ++i) {
			const auto& a = s.spans[i];
			cursor += (a.address - cursor) & (Map::Alignment - 1);
			uint64_t owner;
			if (cursor > required || a.bytes > required - cursor
				|| !map.Lookup(a.handle, a.address, a.bytes, owner) || owner != base + cursor
				|| memcmp(slot + cursor, s.data + a.offset, a.bytes))
				return false;
			cursor += a.bytes;
		}
		const size_t vertex = Align(cursor), index = vertex + sizeof(work.overlayVertices);
		const size_t prefixes = index + Align(sizeof(work.overlayIndices));
		if (memcmp(slot + vertex, work.overlayVertices, sizeof(work.overlayVertices))
			|| memcmp(slot + index, work.overlayIndices, sizeof(work.overlayIndices)))
			return false;
		size_t offset = prefixes;
		for (size_t i = 0; i < work.used; ++i) {
			const auto& p = work.prefixes[i];
			if (memcmp(slot + offset, work.indices + p.offset, p.bytes))
				return false;
			offset += Align(p.bytes);
		}
		if (offset != required)
			return false;

		size_t pushes = 0, clears = 0, draws = 0;
		for (size_t i = 35; i < count;) {
			const auto* src = primary + i;
			const auto* dst = words + i;
			const auto h = *src;
			const size_t n = !h || h == 0x680b0000 || h == 0x05000000 ? 1 : 2 + (h & 255);
			if (n > count - i || h != *dst)
				return false;
			if (h == 0x78150409 || h == 0x78170409) {
				Push::Packet packet;
				// No external resolver. Only the packed direct region may
				// supply constants, even when the slot has trailing capacity.
				if (!Push::Decode(dst, n, Push::kMocs, base, cursor, packet)
					|| memcmp(src, dst, 7 * sizeof(uint32_t)))
					return false;
				for (size_t k = 2; k < 4; ++k) {
					const auto& r = packet.ranges[k];
					if (r.bytes && !Match(s, map, src + 3 + 2*k, r.bytes, r.address, r.bytes, false))
						return false;
				}
				++pushes;
			} else if (h == 0x78080007 || h == 0x78080003 || h == 0x780a0003) {
				const bool clear = h == 0x78080007;
				const bool vb = h != 0x780a0003;
				if (clear)
					++clears;
				for (size_t j = 2; j < n; j += 4) {
					const uint64_t owner = dst[j] | (uint64_t(dst[j + 1]) << 32);
					const size_t length = dst[j + 2], declared = src[j + 2];
					uint64_t address;
					if (src[j - 1] != dst[j - 1] || !length || !declared
						|| !Fetch::Address(src + j, declared, address))
						return false;
					if (clear || (vb && i < work.composite.vertexBuffer)) {
						if (!Match(s, map, src + j, declared, owner, length, !clear))
							return false;
					} else if (i >= work.composite.vertexBuffer) {
						const auto& r = work.excluded[vb ? 6 : 7];
						if (owner != base + (vb ? vertex : index) || address != r.requestedAddress
							|| length != declared || length != r.requestedBytes
							|| length != (vb ? sizeof(work.overlayVertices) : sizeof(work.overlayIndices)))
							return false;
					} else {
						size_t k = 0, start = prefixes;
						while (k < work.used && work.prefixes[k].address != address)
							start += Align(work.prefixes[k++].bytes);
						if (k == work.used || owner != base + start
							|| length != (declared < work.prefixes[k].bytes ? declared : work.prefixes[k].bytes))
							return false;
					}
				}
			} else if (h == 0x7b000808 || h == 0x7b000005) {
				if (memcmp(src, dst, n * sizeof(uint32_t)))
					return false;
				++draws;
			} else if (h == 0x05000000)
				return i + 1 == count && clears == 4 && pushes == s.packets
					&& draws == work.bindings.committed;
			i += n;
		}
		return false;
	}

private:
	static bool Match(const Sources& s, const Map& map, const uint32_t* original,
		size_t declared, uint64_t owner, size_t length, bool tighten)
	{
		uint64_t address;
		if (!Fetch::Address(original, declared, address))
			return false;
		size_t lo = 0, hi = s.used;
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			const auto& a = s.spans[mid];
			if (address < a.address)
				hi = mid;
			else if (address - a.address >= a.bytes)
				lo = mid + 1;
			else {
				const size_t available = a.bytes - size_t(address - a.address);
				uint64_t expected;
				return length == (tighten && declared > available ? available : declared)
					&& map.Lookup(a.handle, address, length, expected) && expected == owner;
			}
		}
		return false;
	}

	static size_t Align(size_t n) { return (n + 63) & ~size_t(63); }

	static void Store(uint32_t* p, uint64_t address)
	{
		p[0] = uint32_t(address);
		p[1] = uint32_t(address >> 32);
	}

	// Only a VB declaration may be larger than the validated fetch span.
	static bool Direct(const Sources& s, const Map& map, uint32_t* p, size_t bytes, bool vb)
	{
		uint64_t address, owner;
		if (!Fetch::Address(p, bytes, address))
			return false;
		for (size_t i = 0; i < s.used; ++i) {
			const auto& a = s.spans[i];
			if (address < a.address || address - a.address >= a.bytes)
				continue;
			const size_t available = a.bytes - size_t(address - a.address);
			if (vb && bytes > available)
				bytes = available;
			if (!map.Lookup(a.handle, address, bytes, owner))
				return false;
			if (vb)
				p[2] = uint32_t(bytes);
			Store(p, owner);
			return true;
		}
		return false;
	}
};
