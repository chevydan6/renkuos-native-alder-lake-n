// SPDX-License-Identifier: MIT
#include "IntelN100Gen12MeshTextures.h"
#include "IntelN100Gen12MeshPrograms.h"
#include "IntelN100Gen12FrameHistory.h"
#include "modeled_extents.h"
#include <cassert>
#include <cstdio>
#include <fstream>
#include <map>
#include <string>
#include <vector>

using History = IntelN100Gen12FrameHistory;
using Textures = IntelN100Gen12MeshTextures;
using Materials = IntelN100Gen12MeshMaterials;
using Bytes = std::vector<uint8_t>;
static IntelN100Gen12MeshBindings bindings;
static Materials materials;
static Textures textures;

int main(int argc, char** argv)
{
	assert(argc == 3 || argc == 4);
	std::map<uint64_t, Bytes> records;
	std::map<uint64_t, std::pair<unsigned, size_t>> allocations;
	std::ifstream log(argv[1]);
	std::string line;
	unsigned count = 0;
	while (std::getline(log, line)) {
		unsigned id, word, kind, n;
		unsigned long base;
		int pos;
		if (sscanf(line.c_str(), "RenkuOS ANV VM_BIND name=%*[^=]=%u address=%lx bytes=%u",
				&id, &base, &n) == 3)
			allocations[base] = {id, n};
		if (sscanf(line.c_str(), "RenkuOS ANV frame_state dword=%u kind=%u handle=%u "
				"addr=%lx bytes=%u data=%n", &word, &kind, &id, &base, &n, &pos) != 5)
			continue;
		assert(n <= 64 && line.size() == pos + n * 2);
		Bytes bytes;
		for (unsigned j = 0; j < n; ++j)
			bytes.push_back(std::stoul(line.substr(pos + 2 * j, 2), nullptr, 16));
		assert(!records.count(base) || records.at(base) == bytes);
		records[base] = bytes;
		++count;
	}
	assert(count == 2834);
	uint32_t w[23868];
	FILE* f = fopen(argv[2], "rb");
	assert(f && fread(w, 1, sizeof(w), f) == sizeof(w) && fgetc(f) == EOF);
	fclose(f);
	auto resolve = [&](uint64_t a, size_t n) {
		auto it = allocations.upper_bound(a);
		if (it == allocations.begin())
			return 0u;
		--it;
		return a - it->first + n <= it->second.second ? it->second.first : 0u;
	};
	auto copy = [&](uint64_t handle, uint64_t a, size_t n, void* dst) {
		if (resolve(a, n) != handle || !records.count(a) || records.at(a).size() != n)
			return false;
		memcpy(dst, records.at(a).data(), n);
		return true;
	};
	assert(bindings.Capture(w, 23868, resolve, copy) && bindings.committed == 910);
	History::Run::Record quads[6];
	History::Composite c;
	assert(History::EndDepthMesh(w, 23868, 0xeffeffffe100, 22407, quads, 6, c));
	if (argc == 4) {
		static IntelN100Gen12MeshPrograms programs;
		const uint64_t base = 0x300000000;
		Bytes heap(programs.HeapBytes);
		auto* file = fopen(argv[3], "rb");
		assert(file && fread(heap.data(), 1, heap.size(), file) == heap.size()
			&& fgetc(file) == EOF);
		fclose(file);
		auto inspect = [&]() {
			return programs.Inspect(w, 23868, bindings, c, base,
				[&](uint64_t a, size_t n, uint8_t* dst) {
					if (resolve(a, n) != 18 || a < base || a - base > heap.size() - n)
						return false;
					memcpy(dst, heap.data() + (a - base), n);
					return true;
				});
		};
		assert(inspect() && programs.committed == 910 && programs.used == 17);
		for (auto i : {0x2080 + 0x90, 0x4e40 + 432, 0x5040 + 0x190, 0x3040 + 352}) {
			heap[i] ^= 1;
			assert(!inspect() && !programs.committed);
			heap[i] ^= 1;
		}
		// Replace a two-word packet after a live PS push with a reset.
		// Keep draw offsets fixed and exercise the program walker alone.
		assert(w[13907] == 0x782a0000 && w[13908] == 0x48a0);
		for (auto reset : {0x786d1000u, 0x786d1f00u}) {
			w[13907] = reset;
			w[13908] = 4;
			assert(!inspect() && !programs.committed);
		}
		w[13907] = 0x782a0000;
		w[13908] = 0x48a0;
		assert(inspect());
		static IntelN100Gen12MeshPrograms relocated;
		const uint64_t dest = 0x1ffffe000;
		Bytes dst(heap.size() + 1, 0xab);
		auto move = [&](uint64_t address, size_t bytes) {
			return programs.Relocate(address, dst.data(), bytes, w + 13, 22);
		};
		assert(!move(dest + 1, heap.size()) && !move(dest, heap.size() - 1)
			&& !move(UINT64_C(1) << 47, heap.size()));
		assert(move(dest, heap.size()) && dst.back() == 0xab);
		assert(w[23] == 0xffffe041 && w[24] == 1 && w[28] == 65537);
		auto verify = [&]() {
			return relocated.Inspect(w, 23868, bindings, c, dest,
				[&](uint64_t a, size_t n, uint8_t* bytes) {
					if (a < dest || n > heap.size() || a - dest > heap.size() - n)
						return false;
					memcpy(bytes, dst.data() + (a - dest), n);
					return true;
				});
		};
		assert(verify() && relocated.committed == 910 && relocated.used == 17
			&& !memcmp(dst.data(), relocated.heap, heap.size())
			&& !memcmp(dst.data() + 0x5000, heap.data() + 0x5000, 48));
		dst[0x4e40 + 28] ^= 1;
		assert(!verify() && !relocated.committed);
		w[23] = 0x41;
		w[24] = 3;
		w[28] = 0xc0000001;
		puts("PASS archived X program boundaries, 17 spans and 910 inherited selections");
	}
	auto view = [&](uint64_t a, size_t n, auto) { return resolve(a, n); };
	auto border = [](uint32_t offset, uint8_t* dst) {
		memset(dst, 0, 16);
		return offset == 0x482c0;
	};
	unsigned reads = 0;
	auto read = [&](const Materials::Entry& e, uint8_t* dst) {
		memset(dst, 0, 64);
		return e.handle == 27 && ++reads <= 55;
	};
	assert(materials.Check(bindings, c, 2097152, view, border, read));
	assert(reads == 55 && materials.borderCount == 1 && materials.targets[0].handle == 22
		&& materials.targets[1].handle == 25 && materials.targets[2].handle == 20);
	assert(textures.Plan(bindings, materials, SIZE_MAX) && textures.used == 53);
	const auto required = textures.bytes;
	Bytes dst(required + 1, 0xcc);
	size_t copies = 0, payload = 0;
	auto fill = [&](const Textures::Span& a, uint8_t* out) {
		assert(resolve(a.address, a.bytes) == a.handle && a.offset % Textures::Alignment == 0);
		assert(out == dst.data() + a.offset);
		memset(out, ++copies, a.bytes);
		payload += a.bytes;
		return true;
	};
	assert(!textures.Freeze(dst.data(), required - 1, fill) && !copies);
	assert(textures.Freeze(dst.data(), required, fill) && copies == 53);
	for (size_t i = 0; i < copies; ++i) {
		const auto& s = textures.spans[i];
		const size_t end = i + 1 == copies ? required : textures.spans[i + 1].offset;
		for (size_t j = s.offset; j < end; ++j)
			assert(dst[j] == (j < s.offset + s.bytes ? i + 1 : 0));
	}
	assert(dst[required] == 0xcc && payload == 4280320 && required == 6029312);
	const uint64_t base = 0x200000000;
	size_t relocated = 0;
	uint8_t out[64] = {};
	for (size_t i = 0; i < bindings.surfaceCount; ++i) {
		const auto& e = materials.entries[i];
		const bool external = e.externalRead && e.role == IntelN100Gen12FrameView::Sampled;
		assert(textures.Relocate(bindings, i, base, required, out) == external);
		if (!external)
			continue;
		++relocated;
		uint64_t address;
		memcpy(&address, out + 32, 8);
		assert(address == base + textures.spans[textures.slots[i]].offset);
		const auto* original = bindings.surfaces[i].bytes;
		assert(!memcmp(out, original, 32) && !memcmp(out + 40, original + 40, 24));
	}
	assert(relocated == 53);
	// Changing dimensions can preserve the complete tiled storage extent.
	bool changed = false;
	for (size_t i = 0; i < bindings.surfaceCount; ++i) {
		if (textures.slots[i] == bindings.None)
			continue;
		auto* descriptor = bindings.surfaces[i].bytes;
		if (descriptor[8] < 4)
			continue;
		descriptor[8] -= 4;
		using View = IntelN100Gen12FrameView;
		View::Range r;
		if (View::Decode(descriptor, 64, View::Sampled, r)
			&& r.bytes == materials.entries[i].range.bytes) {
			assert(!textures.Relocate(bindings, i, base, required, out));
			changed = true;
		}
		descriptor[8] += 4;
	}
	assert(changed);
	const auto slot = textures.spans[0].surface;
	assert(!textures.Relocate(bindings, slot, base, required - 1, out));
	assert(!textures.Relocate(bindings, slot, base + 4096, required, out));
	assert(!textures.Relocate(bindings, slot, (UINT64_C(1) << 47) - 65536, required, out));
	printf("PASS X targets 22/25/20, 55 modeled indirect copies, %zu external views, "
		"%zu modeled texture bytes, %zu padded\n", copies, payload, required);
	assert(!textures.Freeze(dst.data(), required, [&](const auto&, auto*) {
		return --copies != 0;
	}) && !textures.committed && !copies);
	assert(!textures.Relocate(bindings, slot, base, required, out));
	assert(!textures.Plan(bindings, materials, required - 1));
	assert(!textures.Freeze(dst.data(), required, fill) && !copies);
	assert(textures.Plan(bindings, materials, required));
	// Preserve all 53 original external texture layouts. Model only
	// three larger internal targets and their two fullscreen reads.
	using View = IntelN100Gen12FrameView;
	static auto resized = bindings;
	static Materials checked;
	for (const auto& size : kSizes) {
		auto composite = c;
		composite.ui.attachments.depth.width = size.width;
		composite.ui.attachments.depth.height = size.height;
		const uint64_t first = UINT64_C(0x1200000000), stride = 0x1000000;
		size_t changedSlot = bindings.None;
		for (size_t i = 0; i < bindings.surfaceCount; ++i) {
			const auto& e = materials.entries[i];
			if (e.externalRead)
				continue;
			uint32_t d[16];
			memcpy(d, bindings.surfaces[i].bytes, sizeof(d));
			if (d[0] == 0xf31c3000) {
				d[2] = ((size.height - 1) << 16) | (size.width - 1);
			} else if (e.handle && (e.role == View::Color || e.role == View::Sampled)) {
				unsigned target = 0;
				while (target < 3 && e.range.address != materials.targets[target].range.address)
					++target;
				assert(target < 3);
				const uint64_t address = first + stride * target;
				memcpy(d + 8, &address, sizeof(address));
				d[1] = 0xe0000000 | (((size.height + 127) / 128) * 32);
				d[2] = ((size.height - 1) << 16) | (size.width - 1);
				d[3] = ((size.width + 127) / 128) * 512 - 1;
				if (e.role == View::Sampled)
					changedSlot = i;
			} else
				continue;
			memcpy(resized.surfaces[i].bytes, d, sizeof(d));
		}
		auto scaled = [&](uint64_t a, size_t n, auto role) -> uint64_t {
			if (a >= first && a < first + 3 * stride)
				return (a - first) % stride == 0 && n == size.rgba
					? 200 + (a - first) / stride : 0;
			return view(a, n, role);
		};
		reads = 0;
		assert(checked.Check(resized, composite, 2097152, scaled, border, read));
		assert(reads == 55 && changedSlot != bindings.None);
		for (unsigned j = 0; j < 3; ++j)
			assert(checked.targets[j].handle == 200 + j && checked.targets[j].range.bytes == size.rgba);
		reads = 0;
		resized.surfaces[changedSlot].bytes[8] ^= 1;
		assert(!checked.Check(resized, composite, 2097152, scaled, border, read) && !checked.committed);
		printf("PASS modeled %ux%u mesh targets and fullscreen associations\n", size.width, size.height);
	}
}
