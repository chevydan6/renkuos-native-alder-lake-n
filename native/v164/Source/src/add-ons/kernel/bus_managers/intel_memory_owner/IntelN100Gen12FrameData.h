// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12FrameImages.h"

// Host relocation of frozen direct data and RAW views. The image layout and
// data slot must be reserved by the caller. No heap is mapped, binding table
// rebuilt, or command submitted. Consume only the outer committed byte count.
template<class VM>
class IntelN100Gen12FrameData {
public:
	using Images = IntelN100Gen12FrameImages<VM>;
	using Slot = typename Images::Slot;
	using Pass = typename Images::Pass;
	using Uniforms = typename Images::Materials::Uniforms;
	using Fetch = typename Images::Materials::Direct::Fetch;
	using View = typename Images::View;
	enum { Max = Uniforms::Tables::Max, Index = 9 * 64, SolidVertex = Index + 32, Fullscreen = Index + 64,
		Indirect = Fullscreen + 64, Vertex = 1024 };
	struct Workspace {
		typename Images::Workspace images;
		typename Fetch::Plan fetchScratch;
		typename Images::Surface uniform[Max], indirect[5], solidUniform;
		uint8_t bytes[Vertex + Max * Uniforms::Stride + Uniforms::Span + Max * 32];
		size_t committed;
	};

	// Compare the final parsed pointers and bytes with the frozen
	// per-draw inputs. An in-range address can still name another draw.
	static bool CheckConstants(const Workspace& data, Slot slot,
		const typename Fetch::History::Run::Record* records, size_t count)
	{
		const auto& u = data.images.capture.uniforms;
		const auto& direct = u.tables.direct;
		const uint64_t limit = UINT64_C(1) << 47;
		if (!records || !count || count > Max || count != direct.committed
			|| count != u.committed || count != u.tables.committed
			|| !slot.base || slot.base % 4096 || slot.base >= limit
			|| slot.bytes > limit - slot.base)
			return false;
		const size_t span = (count - 1) * Uniforms::Stride + Uniforms::Span;
		const size_t pixel = Vertex + span + (direct.plan.history.solid.present ? Uniforms::Stride : 0);
		if (span != u.range.requestedBytes || data.committed != pixel + count * 32
			|| data.committed > slot.bytes || data.committed > sizeof(data.bytes))
			return false;
		for (size_t i = 0; i < count; ++i) {
			const size_t vs = Vertex + i * Uniforms::Stride;
			const size_t ps = pixel + i * 32;
			if (records[i].vs != slot.base + vs || records[i].ps != slot.base + ps
				|| memcmp(data.bytes + vs, direct.constants[2*i].data, 32)
				|| memcmp(data.bytes + ps, direct.constants[2*i+1].data, 32))
				return false;
		}
		return true;
	}

	static bool Relocate(const VM& vm, uint64_t lease, const uint32_t* source,
		size_t count, uint64_t scratch, const typename Pass::Record (&records)[Pass::RecordCount],
		const typename Pass::Mapping* maps, size_t mapCount, const typename Images::Layout& layout,
		Slot data, Workspace& out)
	{
		out.committed = 0;
		const uint64_t limit = UINT64_C(1) << 47;
		if (!data.base || data.base % 4096 || data.base >= limit || data.bytes > limit - data.base
			|| !Images::Relocate(vm, lease, source, count, scratch, records, maps, mapCount,
				layout, out.images))
			return false;
		return WriteInputs(vm, lease, count, scratch, layout, data, out);
	}

private:
	// Keep relocation temporaries out of the nested capture call chain.
	static bool WriteInputs(const VM& vm, uint64_t lease, size_t count, uint64_t scratch,
		const typename Images::Layout& layout, Slot data, Workspace& out)
	{
		const Slot occupied[] = {layout.depthStencil[0], layout.depthStencil[1],
			layout.color[0], layout.color[1], layout.sampled[0], layout.sampled[1],
			layout.sampled[2], {scratch, 8}};
		for (const auto& slot : occupied) {
			if (data.base < slot.base + slot.bytes && slot.base < data.base + data.bytes)
				return false;
		}

		auto& c = out.images.capture;
		const auto& u = c.uniforms;
		const auto& t = u.tables;
		const auto& d = t.direct;
		const auto& solid = d.plan.history.solid;
		if (solid.present != c.solid.committed)
			return false;
		const size_t pixel = Vertex + u.range.requestedBytes + (solid.present ? Uniforms::Stride : 0);
		const size_t size = pixel + t.committed * 32;
		if (size > data.bytes || size > sizeof(out.bytes))
			return false;
		memset(out.bytes, 0, Vertex);
		memcpy(out.bytes + Vertex, u.bytes, u.range.requestedBytes);
		auto* words = out.images.words;
		auto point = [&](size_t word, size_t offset) {
			const uint64_t address = data.base + offset;
			memcpy(words + word, &address, 8);
		};
		size_t n = 0;
		for (const auto& stage : d.plan.stages) {
			for (size_t j = 0; j < stage.activeSlots; ++j) {
				const auto& v = d.vertices[n];
				memcpy(out.bytes + n * 64, v.data, v.range.requestedBytes);
				point(stage.slots[j].addressWord, n * 64);
				++n;
			}
		}
		memcpy(out.bytes + Index, d.index.data, d.index.range.requestedBytes);
		point(d.plan.indexAddressWord, Index);
		if (solid.present) {
			const auto& input = c.solid;
			const size_t offset = Vertex + t.committed * Uniforms::Stride;
			if (d.bounds.maximum >= 4 || input.vertex.range.requestedBytes != 32
				|| !Images::Move(t.surfaces[input.vs.surface[1]], View::Uniform, input.uniform,
					{data.base + offset, Uniforms::Span}, out.solidUniform))
				return false;
			memcpy(out.bytes + SolidVertex, input.vertex.data, 32);
			memcpy(out.bytes + offset, input.bytes, Uniforms::Span);
			point(solid.vertexWord, SolidVertex);
			point(solid.constantWord, offset);
		}
		memcpy(out.bytes + Fullscreen, d.fullscreen.data, 64);
		point(d.plan.history.nonIndexed - 12, Fullscreen);

		// Each indexed draw's VS constant and overlapping RAW surface
		// must point to the same bytes. PS constants are independent.
		for (size_t i = 0; i < t.committed; ++i) {
			const size_t offset = i * Uniforms::Stride;
			point(d.records[i].vsAddressWord, Vertex + offset);
			point(d.records[i].psAddressWord, pixel + i * 32);
			memcpy(out.bytes + pixel + i * 32, d.constants[i * 2 + 1].data, 32);
			auto image = u.range;
			image.requestedAddress += offset;
			image.offset += offset;
			image.requestedBytes = Uniforms::Span;
			if (!Images::Move(t.surfaces[t.vs[i].surface[1]], View::Uniform, image,
					{data.base + Vertex + offset, Uniforms::Span}, out.uniform[i]))
				return false;
		}
		static_assert(Indirect + 5 * 64 <= Vertex, "indirect payloads must fit");
		for (size_t i = 0; i < 2 + t.materialsUsed; ++i) {
			const auto& descriptor = !i ? c.records[7] : t.surfaces[i == 1
				? t.vs[0].surface[0] : t.materials[i - 2].ps.surface[1]];
			const auto& payload = i ? c.indirect[i - 1] : c.fullscreenRaw;
			const size_t offset = Indirect + i * 64;
			memcpy(out.bytes + offset, payload.data, 64);
			if (!Images::Move(descriptor, View::Indirect, payload.range,
					{data.base + offset, 64}, out.indirect[i]))
				return false;
		}

		auto& check = out.fetchScratch;
		typename Fetch::Bounds bounds;
		if (!Fetch::Describe(words, count, scratch, c.work, Max, check)
			|| check.history.indexedCount != t.committed
			|| !Fetch::ResolveIndices(check, data.base + Index, out.bytes + Index, 24, bounds)
			|| bounds.minimum != d.bounds.minimum || bounds.maximum != d.bounds.maximum
			|| !vm.RootLeaseAllowsAccess(lease))
			return false;
		out.committed = size;
		return true;
	}
};
