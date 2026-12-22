// SPDX-License-Identifier: MIT
#pragma once

#include "IntelN100Gen12FrameHistory.h"
#include "IntelN100Gen12FrameView.h"
#include "IntelN100Gen12SamplerState.h"
#include "IntelN100Gen12StateBaseAddressDecoder.h"

// Walk five operations before the indexed run using the immutable batch.
// Either check diagnostic 0076 records or obtain them through the supplied reader.
// Logged bindings establish candidate intervals only. No VM lease, sampled
// bytes, border contents, shader access, or execution are inferred.
class IntelN100Gen12FramePassTables {
public:
	using History = IntelN100Gen12FrameHistory;
	using View = IntelN100Gen12FrameView;
	using SBA = IntelN100Gen12StateBaseAddressDecoder;
	using Sampler = IntelN100Gen12SamplerState;
	enum Pool { Dynamic, Binding, Internal, Bindless, Image, Descriptor, Workaround, Shader };
	enum { RecordCount = 13, ViewCount = 7 };

	struct Mapping {
		uint64_t address, bytes;
		uint32_t handle;
		Pool pool;
	};
	struct Record {
		uint64_t address;
		uint32_t handle, word, kind, bytes;
		uint8_t data[64];
	};
	struct Surface {
		View::Role role;
		View::Range range;
		uint32_t handle;
		uint64_t offset;
	};
	struct Output {
		// Null color for depth clear, color, fullscreen output/RAW/input, null, color.
		Surface surfaces[ViewCount];
		Sampler::SamplerState sampler;
		uint64_t borderAddress;
		size_t committed;
	};

	static bool Decode(const uint32_t* w, size_t n, uint64_t scratch,
		History::Run::Record* workspace, size_t capacity,
		const Record* records, size_t count, const Mapping* maps,
		size_t mapCount, Output& out)
	{
		out = {};
		if (!maps || !mapCount || mapCount > 64)
			return false;
		// Each selected binding must be unambiguous in the supplied snapshot.
		for (size_t i = 0; i < mapCount; ++i) {
			const auto& m = maps[i];
			const View::Range span = {m.address, m.bytes};
			if (!m.handle || !m.address || !View::Fits(span, m.address, m.bytes))
				return false;
			for (size_t j = 0; j < i; ++j) {
				if (maps[j].handle == m.handle || Overlap(span, maps[j].address, maps[j].bytes))
					return false;
			}
		}
		const IntelN100Gen12FramePassTables pools{maps, mapCount};
		auto find = [&](uint64_t address, uint64_t bytes, Pool role) {
			return pools.Find(address, bytes, role);
		};
		auto match = [&](size_t index, size_t word, uint32_t kind, uint64_t address,
			uint32_t bytes, const Mapping* map) {
			return Matches(records[index], word, kind, address, bytes, map);
		};
		return Walk(w, n, scratch, workspace, capacity, records, count, out, match, find);
	}

	// The caller supplies separate workspace and discards it on failure.
	template<class Reader, class Lookup>
	static bool Capture(const uint32_t* w, size_t n, uint64_t scratch,
		History::Run::Record* workspace, size_t capacity, Record (&records)[RecordCount],
		Output& out, Reader read, Lookup find)
	{
		auto load = [&](size_t index, size_t word, uint32_t kind, uint64_t address,
			uint32_t bytes, const Mapping* map) {
			auto& record = records[index];
			if (!map || bytes > sizeof(record.data) || !View::Fits({address, bytes}, map->address, map->bytes))
				return false;
			record = {address, map->handle, uint32_t(word), kind, bytes, {}};
			return read(record, *map);
		};
		return Walk(w, n, scratch, workspace, capacity, records, RecordCount, out, load, find);
	}

private:
	template<class Access, class Lookup>
	static bool Walk(const uint32_t* w, size_t n, uint64_t scratch,
		History::Run::Record* workspace, size_t capacity,
		const Record* records, size_t count, Output& out, Access access, Lookup find)
	{
		out = {};
		History::Result h;
		if (!records || count != RecordCount
			|| !History::Parse(w, n, scratch, workspace, capacity, h, true))
			return false;
		SBA::State state;
		size_t used;
		if (SBA::Decode(w + 13, n - 13, state, used) != SBA::Success
			|| !state.surfaceState.modifyEnable || !state.dynamicState.modifyEnable
			|| !state.dynamicStateSizeModifyEnable || !state.dynamicStateSizeUnits)
			return false;
		const uint64_t base = state.surfaceState.address;
		const uint64_t dynamic = state.dynamicState.address;
		const auto* bt = find(base, 1, Binding);
		const auto* ds = find(dynamic, 1, Dynamic);
		if (!bt || !ds)
			return false;
		const uint64_t mapped = ds->bytes - (dynamic - ds->address);
		const uint64_t declared = uint64_t(state.dynamicStateSizeUnits) << 12;
		const uint64_t extent = mapped < declared ? mapped : declared;

		Output result = {};
		const View::Role roles[] = {View::Null, View::Color, View::Color,
			View::Indirect, View::Sampled, View::Null, View::Color};
		size_t next = 0, tables = 0, surface = 0;
		uint32_t ps = 0;
		for (size_t i = 0; i < h.passes[1].colorClear;) {
			const uint32_t header = w[i];
			const size_t length = header == 0x680b0000 || header == 0x69041310
				? 1 : 2 + (header & 255);
			if (length > h.passes[1].colorClear - i)
				return false;
			if (header == 0x78100007 && ((w[i + 3] >> 18) & 255))
				return false;
			if (header == 0x7820000a)
				ps = w[i + 3];
			if (header == 0x782f0000) {
				const uint32_t offset = w[i + 1];
				if (next != 4 || tables != 2 || (offset & 31) || offset > extent
					|| 16 > extent - offset || !access(next, i, 3,
						dynamic + offset, 16, ds)
					|| !Sampler::InspectPixelNearest(records[next].data, records[next].bytes,
							extent, result.sampler))
					return false;
				++next;
				result.borderAddress = dynamic + result.sampler.borderColorOffset;
			}
			if (header == 0x782a0000) {
				const bool fullscreen = tables == 2;
				const unsigned slots = fullscreen ? 3 : 1;
				const uint32_t offset = w[i + 1];
				if (tables >= 5 || (offset & 0xffff001f)
					|| ps != (fullscreen ? 0x400c0000u : 0x00040000u)
					|| next + slots >= count || surface + slots > ViewCount
					|| !access(next, i, 2, base + offset, slots * 4, bt))
					return false;
				const Record& table = records[next++];
				for (unsigned j = 0; j < slots; ++j) {
					uint32_t entry;
					memcpy(&entry, table.data + j * 4, 4);
					const Record& r = records[next];
					const bool sampled = roles[surface] == View::Sampled;
					const auto* pool = find(base + entry, 64, sampled ? Bindless : Internal);
					Surface& s = result.surfaces[surface];
					s.role = roles[surface++];
					if (!entry || (entry & 63) || !access(next, i, 4, base + entry, 64, pool)
						|| !View::Decode(r.data, 64, s.role, s.range, sampled, h.extent))
						return false;
					++next;
					if (s.role == View::Null)
						continue;
					const auto* resource = find(s.range.address, s.range.bytes,
						s.role == View::Indirect ? Descriptor : Image);
					if (!resource)
						return false;
					s.handle = resource->handle;
					s.offset = s.range.address - resource->address;
				}
				++tables;
			}
			i += length;
		}
		if (next != count || tables != 5 || surface != ViewCount || !result.borderAddress)
			return false;
		const auto& s = result.surfaces;
		if (Overlap({result.borderAddress, 16}, records[4].address, 16))
			return false;
		if (s[1].range.address != s[2].range.address || s[1].handle != s[2].handle
			|| s[4].range.bytes != h.extent.RgbaOrDepth().Bytes())
			return false;
		for (size_t i = 2; i < ViewCount; ++i) {
			if (s[i].role == View::Null)
				continue;
			const auto& r = s[i].range;
			if (Overlap(r, scratch, 8))
				return false;
			for (const auto& pass : h.passes) {
				const auto& a = pass.attachments;
				if (Overlap(r, a.depth.base, a.depth.bytes)
					|| Overlap(r, a.stencil.base, a.stencil.bytes))
					return false;
			}
			for (size_t j = 2; j < i; ++j) {
				if (s[j].role != View::Null && Overlap(r, s[j].range.address, s[j].range.bytes))
					return false;
			}
		}
		result.committed = tables;
		out = result;
		return true;
	}

	const Mapping* maps;
	size_t count;

	IntelN100Gen12FramePassTables(const Mapping* m, size_t n) : maps(m), count(n) {}

	static bool Overlap(const View::Range& r, uint64_t address, uint64_t bytes)
	{
		return r.address < address + bytes && address < r.address + r.bytes;
	}

	static bool Matches(const Record& r, size_t word, uint32_t kind,
		uint64_t address, uint32_t bytes, const Mapping* map)
	{
		return map && r.handle == map->handle && r.address == address
			&& r.kind == kind && r.word == word && r.bytes == bytes
			&& View::Fits({address, bytes}, map->address, map->bytes);
	}

	const Mapping* Find(uint64_t address, uint64_t bytes, Pool pool) const
	{
		const Mapping* hit = NULL;
		for (size_t i = 0; i < count; ++i) {
			const auto& m = maps[i];
			if (!View::Fits({address, bytes}, m.address, m.bytes))
				continue;
			if (hit || m.pool != pool || !m.handle || !m.address)
				return NULL;
			hit = &m;
		}
		return hit;
	}
};
