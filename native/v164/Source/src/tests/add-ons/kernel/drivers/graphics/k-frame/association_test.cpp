// SPDX-License-Identifier: MIT
// The L capture did not include payload bytes, border contents or live permissions.
#include "../intel_n100_fake_vm_backend.h"
#include "IntelN100Gen12FrameImages.h"
#include "IntelN100Gen12FrameData.h"
#include "IntelN100Gen12FrameSurfaceHeap.h"
#include "IntelN100Gen12FrameMaterials.h"
#include <cassert>
#include <cstdio>
#include <memory>
#include <vector>

template<class T> static T Read()
{
	T value;
	assert(fread(&value, sizeof(value), 1, stdin) == 1);
	return value;
}

struct TestVM : IntelN100ClientVm {
	mutable unsigned samples = 0;
	unsigned fail = 0;
	bool mismatch = false;
	// Optional test callback after the third image read, before the
	// planner's last lease check. This VM never publishes GPU work.
	IntelN100ClientVm* retireAfterImages = nullptr;
	mutable unsigned borders = 0;
	unsigned changeBorder = 0;
	bool CopyClientRangeForSnapshot(uint64_t token, uint64_t addr, size_t bytes,
		void* data, ClientRange& range) const
	{
		if (!IntelN100ClientVm::CopyClientRangeForSnapshot(token, addr, bytes, data, range))
			return false;
		if (addr == 0x3c00482c0 && bytes == 16 && ++borders == changeBorder)
			static_cast<uint8_t*>(data)[0] ^= 1;
		if ((bytes == 262144 || bytes == 475136 || bytes == 94208) && ++samples == fail) {
			if (!mismatch)
				return false;
			++range.handle;
		}
		if (retireAfterImages && samples == 3)
			assert(retireAfterImages->ConfirmRootRetired(token));
		return true;
	}
};

int main()
{
	std::vector<uint32_t> w(24046);
	assert(fread(w.data(), 4, w.size(), stdin) == w.size());
	auto backend = std::make_unique<SizedFakeVmBackend<4241>>();
	auto vm = std::make_unique<TestVM>();
	assert(vm->Initialize(backend->Backend(), IntelN100DirectoryUncached));
	struct Slot { size_t page; uint64_t base, size; };
	Slot slots[109] = {};
	unsigned pages = 0;
	using Pass = IntelN100Gen12FramePassTables;
	Pass::Mapping maps[13];
	Pass::Record early[Pass::RecordCount];
	size_t count = 0;
	for (unsigned i = 0; i < 13; ++i) {
		const auto& map = maps[i] = Read<Pass::Mapping>();
		const unsigned h = map.handle;
		const uint64_t base = map.address, size = map.bytes;
		assert(h < 109 && !slots[h].size && size && size % 4096 == 0 && size / 4096 <= 4241 - pages);
		auto* data = backend->backingPages[pages];
		slots[h] = {pages, base, size};
		assert(vm->Bind(h, data, base, size, 3, h == 7 || h == 22 || h == 16 || h == 25));
		pages += size / 4096;
	}
	assert(pages == 4241);
	auto at = [&](unsigned h, size_t offset, size_t bytes = 1) {
		assert(h < 109 && bytes && offset < slots[h].size && bytes <= slots[h].size - offset);
		assert(bytes <= 4096 - offset % 4096);
		return backend->backingPages[slots[h].page + offset / 4096] + offset % 4096;
	};
	for (unsigned i = 0; i < 1830; ++i) {
		const auto r = Read<Pass::Record>();
		if (r.word < 1361 && r.kind != 1) {
			assert(count < Pass::RecordCount);
			early[count++] = r;
		}
		assert(r.handle < 109 && r.address >= slots[r.handle].base && r.bytes <= 64);
		memcpy(at(r.handle, r.address - slots[r.handle].base, r.bytes), r.data, r.bytes);
	}
	assert(count == Pass::RecordCount && fgetc(stdin) == EOF);
	const uint32_t ib[] = {0, 1, 2, 0, 3, 1}; // Source-derived fixture
	memcpy(at(29, 128, sizeof(ib)), ib, sizeof(ib));
	using Plan = IntelN100Gen12FrameMaterials<TestVM>;
	auto out = std::make_unique<Plan::Output>();
	const size_t total = 262144 + 475136 + 94208;

	const unsigned handles[] = {22, 108, 108};
	const size_t offsets[] = {655360, 229376, 12288};
	const size_t lengths[] = {262144, 475136, 94208};
	for (int i = 0; i < 3; ++i) {
		for (size_t j = 0; j < lengths[i]; j += 4096)
			memset(at(handles[i], offsets[i] + j, 4096), 0x31 + i, 4096);
	}
	uint64_t root, lease;
	assert(vm->AcquireRoot(root, lease));
	auto run = [&](uint64_t token) {
		vm->samples = vm->borders = 0;
		bool ok = Plan::Capture(*vm, token, w.data(), w.size(), 0xeffeffffe100,
			early, maps, 13, *out);
		assert(out->committed == (ok ? 596 : 0));
		return ok;
	};
	assert(run(lease) && vm->samples == 3 && vm->borders == 3);
	assert(out->firstTarget.handle == 25 && out->target.handle == 16);
	using Images = IntelN100Gen12FrameImages<TestVM>;
	auto moved = std::make_unique<Images::Workspace>();
	Images::Layout layout = {{{0xfffc0000, 327680}, {0x100010000, 327680}},
		{{0x100060000, 262144}, {0x1000a0000, 262144}},
		{{0x1000e0000, 262144}, {0x100120000, 475136}, {0x100198000, 94208}}};
	auto relocate = [&](uint64_t token) {
		vm->samples = vm->borders = 0;
		bool ok = Images::Relocate(*vm, token, w.data(), w.size(), 0xeffeffffe100,
			early, maps, 13, layout, *moved);
		assert(moved->committed == (ok ? w.size() : 0));
		return ok;
	};
	assert(relocate(lease) && vm->samples == 3 && vm->borders == 3);
	auto verify = [&](const Images::Surface& surface, uint64_t addr) {
		const auto& r = surface.descriptor;
		uint8_t expected[64];
		memcpy(expected, at(r.handle, r.offset, 64), 64);
		memcpy(expected + 32, &addr, 8);
		assert(!memcmp(expected, surface.bytes, 64));
	};
	assert(moved->clear[0].descriptor.requestedAddress == early[3].address
		&& moved->clear[1].descriptor.requestedAddress == early[12].address
		&& moved->fullscreenColor.descriptor.requestedAddress == early[6].address
		&& moved->fullscreenSample.descriptor.requestedAddress == early[8].address);
	assert(moved->indexedColor[0].descriptor.requestedAddress == 0x1000061c0
		&& moved->indexedColor[1].descriptor.requestedAddress == 0x1000061c0
		&& moved->indexedSample[0].descriptor.requestedAddress == 0x140000ac0);
	verify(moved->clear[0], layout.color[0].base);
	verify(moved->fullscreenColor, layout.color[0].base);
	verify(moved->fullscreenSample, layout.sampled[0].base);
	verify(moved->clear[1], layout.color[1].base);
	for (unsigned i = 0; i < 2; ++i) {
		verify(moved->indexedColor[i], layout.color[1].base);
		verify(moved->indexedSample[i], layout.sampled[i + 1].base);
	}
	assert(moved->words[213] == 0xfffc0000 && moved->words[258] == 0
		&& moved->words[259] == 1 && moved->words[1164] == 0x50000);
	assert(!relocate(lease + 1));
	Images::Slot* all[] = {layout.depthStencil, layout.depthStencil + 1, layout.color,
		layout.color + 1, layout.sampled, layout.sampled + 1, layout.sampled + 2};
	for (unsigned i = 0; i < 7; ++i) {
		auto& s = *all[i];
		const auto saved = s;
		--s.bytes;
		assert(!relocate(lease));
		s = saved;
		for (unsigned j = 0; j < i; ++j) {
			s.base = all[j]->base;
			assert(!relocate(lease) && !vm->samples);
			s = saved;
		}
		s.base += 1;
		assert(!relocate(lease));
		s = saved;
		s.bytes = UINT64_MAX;
		assert(!relocate(lease));
		s = saved;
	}
	assert(relocate(lease));
	puts("PASS two shared color targets, three sampled images, two depth/stencil pairs, 21 overlaps rejected");
	using Data = IntelN100Gen12FrameData<TestVM>;
	auto data = std::make_unique<Data::Workspace>();
	constexpr size_t bytes = 1024 + 153344 + 596 * 32;
	const uint64_t base = 0x200000000;
	auto rebase = [&](uint64_t token, Images::Slot slot) {
		vm->samples = vm->borders = 0;
		bool ok = Data::Relocate(*vm, token, w.data(), w.size(), 0xeffeffffe100,
			early, maps, 13, layout, slot, *data);
		assert(data->committed == (ok ? bytes : 0));
		return ok;
	};
	auto& direct = moved->capture.uniforms.tables.direct;
	// Distinguish adjacent payloads and touch the last byte of the
	// overlapping span independently of the final direct constant.
	for (unsigned i = 0; i < 596; ++i) {
		const auto& ps = direct.constants[i * 2 + 1].range;
		*at(ps.handle, ps.offset + 31) = uint8_t(i + 13);
		*at(104, i * 256) = uint8_t(i + 21);
	}
	*at(104, 153343) = 0x95;
	assert(rebase(lease, {base, bytes}) && vm->samples == 3);
	auto pointer = [&](unsigned word) {
		auto* p = data->images.words + word;
		return (uint64_t(p[1]) << 32) | p[0];
	};
	assert(pointer(1352) == base + 576 && !memcmp(data->bytes + 576, ib, 24));
	assert(pointer(703) == base + 640 && !memcmp(data->bytes + 640, direct.fullscreen.data, 64));
	unsigned v = 0;
	for (const auto& stage : direct.plan.stages) {
		for (unsigned j = 0; j < stage.activeSlots; ++j) {
			assert(pointer(stage.slots[j].addressWord) == base + v * 64);
			assert(!memcmp(data->bytes + v * 64, direct.vertices[v].data,
				direct.vertices[v].range.requestedBytes));
			++v;
		}
	}
	assert(v == 9 && data->bytes[1024 + 153343] == 0x95);
	for (unsigned i = 0; i < 596; ++i) {
		const auto& draw = direct.records[i];
		const auto vs = base + 1024 + i * 256;
		const auto ps = base + 1024 + 153344 + i * 32;
		assert(pointer(draw.vsAddressWord) == vs && pointer(draw.psAddressWord) == ps);
		assert(data->bytes[vs - base] == uint8_t(i + 21));
		assert(data->bytes[ps - base + 31] == uint8_t(i + 13));
		verify(data->uniform[i], vs);
	}
	for (unsigned i = 0; i < 4; ++i)
		verify(data->indirect[i], base + 704 + i * 64);
	assert(!rebase(lease, {base, bytes - 1}));
	assert(!rebase(lease, {base + 1, bytes}));
	assert(!rebase(lease, {0x7ffffffff000, bytes}));
	assert(!rebase(lease + 1, {base, bytes}));
	for (const auto* s : all)
		assert(!rebase(lease, {s->base, bytes}));
	assert(rebase(lease, {base, bytes}));
	puts("PASS nine VBs, IB, fullscreen constants, 1192 indexed constants and 600 RAW views");
	using Heap = IntelN100Gen12FrameSurfaceHeap<TestVM>;
	auto heap = std::make_unique<Heap::Workspace>();
	constexpr size_t extent = 65536 + 1205 * 64;
	const uint64_t heapBase = 0x400000000;
	auto rebuild = [&](uint64_t token, Images::Slot surface) {
		vm->samples = vm->borders = 0;
		bool ok = Heap::Rebuild(*vm, token, w.data(), w.size(), 0xeffeffffe100,
			early, maps, 13, layout, {base, bytes}, surface, *heap);
		assert(heap->committed == (ok ? extent : 0));
		return ok;
	};
	assert(rebuild(lease, {heapBase, extent}));
	assert(heap->data.images.words[17] == 0x41 && heap->data.images.words[18] == 4);
	auto checkView = [&](uint32_t table, unsigned slot, const uint8_t* expected) {
		assert(table < 65536 && !(table % 32) && slot < 3);
		uint32_t offset;
		memcpy(&offset, heap->heap + table + slot * 4, 4);
		assert(offset >= 65536 && offset <= extent - 64 && !(offset % 64));
		assert(!memcmp(heap->heap + offset, expected, 64));
	};
	checkView(0, 0, early[1].data);
	checkView(32, 0, moved->clear[0].bytes);
	checkView(64, 0, moved->fullscreenColor.bytes);
	checkView(64, 1, data->indirect[0].bytes);
	checkView(64, 2, moved->fullscreenSample.bytes);
	checkView(96, 0, early[10].data);
	checkView(128, 0, moved->clear[1].bytes);
	for (unsigned i = 0; i < 596; ++i) {
		const auto& draw = direct.records[i];
		const unsigned j = i ? 1 : 0;
		checkView(draw.vsTable, 0, data->indirect[1].bytes);
		checkView(draw.vsTable, 1, data->uniform[i].bytes);
		checkView(draw.psTable, 0, moved->indexedColor[j].bytes);
		checkView(draw.psTable, 1, data->indirect[2 + j].bytes);
		checkView(draw.psTable, 2, moved->indexedSample[j].bytes);
	}
	assert(!rebuild(lease, {heapBase, extent - 1}));
	assert(!rebuild(lease, {heapBase + 1, extent}));
	assert(!rebuild(lease, {base, extent}));
	assert(!rebuild(lease, {layout.color[0].base, extent}));
	assert(!rebuild(lease + 1, {heapBase, extent}));
	assert(rebuild(lease, {heapBase, extent}));
	puts("PASS private surface heap, 603 tables, 1205 entries, 2987 view lookups");
	assert(out->uniforms.tables.materialsUsed == 2);
	for (int i = 0; i < 596; ++i)
		assert(out->uniforms.tables.materialIndex[i] == (i ? 1 : 0));
	const uint8_t* sampled[] = {out->fullscreenBytes.Data(), out->sampled, out->sampled + lengths[1]};
	for (int i = 0; i < 3; ++i) {
		const auto& s = i ? out->images[i - 1] : out->fullscreenImage;
		assert(s.handle == handles[i] && s.offset == offsets[i]
			&& s.requestedBytes == lengths[i]);
		*at(handles[i], offsets[i]) ^= 1;
		for (size_t j = 0; j < lengths[i]; ++j)
			assert(sampled[i][j] == 0x31 + i);
		*at(handles[i], offsets[i]) ^= 1;
	}
	assert(!run(lease + 1) && vm->samples == 0);
	// Only the pixel-coordinate fullscreen profile is supported here.
	*at(2, 0x5c260 + 13) ^= 4;
	assert(!run(lease) && vm->samples == 0);
	*at(2, 0x5c260 + 13) ^= 4;
	for (unsigned i : {210u, 462u, 708u, 710u, 900u, 1116u}) {
		w[i] ^= 1;
		assert(!run(lease) && vm->samples == 0);
		w[i] ^= 1;
	}
	for (unsigned i = 1; i <= 3; ++i) {
		vm->fail = i;
		vm->mismatch = false;
		assert(!run(lease) && vm->samples == i);
		vm->mismatch = true;
		assert(!run(lease) && vm->samples == i);
	}
	vm->fail = 0;
	// Repoint a valid view, keeping its typed layout identical.
	unsigned earlyCopies = 0;
	auto reject = [&](unsigned h, size_t slot, uint64_t addr) {
		auto* p = at(h, slot + 32, 8);
		uint64_t old;
		memcpy(&old, p, 8);
		if (addr >> 47) addr |= UINT64_C(0xffff000000000000);
		// Rebuild the matching early record too. Otherwise a stale record
		// would mask the range or permission rejection under test.
		auto update = [&](uint64_t value) {
			memcpy(p, &value, 8);
			for (auto& r : early) {
				if (r.kind == 4 && r.handle == h && r.address == slots[h].base + slot)
					memcpy(r.data + 32, &value, 8);
			}
		};
		update(addr);
		const bool accepted = run(lease);
		if (accepted || vm->samples)
			fprintf(stderr, "BO%u + %#zx -> %#llx accepted=%d prior image copies=%u\n",
				h, slot, (unsigned long long)addr, accepted, vm->samples);
		assert(!accepted);
		if (vm->samples)
			++earlyCopies;
		update(old);
	};
	reject(4, 0x40, slots[22].base + 0x9f000); // last stencil page
	reject(4, 0x40, slots[16].base); // aliases next pass color
	reject(4, 0x40, slots[108].base + offsets[1]); // aliases indexed sample
	reject(4, 0x40, slots[25].base); // color feedback
	reject(4, 0xac0, slots[108].base + slots[108].size - lengths[1] + 4096);
	reject(3, 0x6240, slots[25].base); // second clear disagrees with indexed target
	reject(3, 0x61c0, slots[25].base); // indexed target disagrees with clear
	reject(3, 0x6140, slots[104].base); // read-only output
	reject(3, 0x2080, slots[27].base + 323456); // aliases VS descriptor input
	reject(3, 0x2040, slots[16].base); // indirect reads alias output
	for (unsigned i = 1; i <= 3; ++i) {
		vm->changeBorder = i;
		const bool inconsistent = run(lease);
		if (inconsistent || earlyCopies)
			fprintf(stderr, "changed border %u accepted=%d premature copies=%u\n",
				i, inconsistent, earlyCopies);
		assert(!inconsistent && vm->borders == 3 && !vm->samples && !earlyCopies);
	}
	vm->changeBorder = 0;
	assert(run(lease) && vm->samples == 3 && vm->borders == 3);
	// Reuse a previously successful output. All copies will finish, but
	// retirement must invalidate the outer result before the caller can
	// consume it. Completed nested tables alone are insufficient.
	assert(out->committed == 596);
	assert(vm->BeginRootPublication(lease) && vm->ConfirmRootPublished(lease));
	vm->retireAfterImages = vm.get();
	assert(!run(lease) && vm->samples == 3);
	assert(vm->HasRootLease(lease) && !vm->RootLeaseAllowsAccess(lease));
	assert(out->uniforms.tables.committed == 596 && out->committed == 0);
	vm->retireAfterImages = nullptr;
	puts("PASS modeled retirement after final copy leaves outer commit zero");
	assert(!relocate(lease));
	assert(!rebase(lease, {base, bytes}));
	assert(vm->ReleaseRoot(lease, true));
	assert(!run(lease));
	for (unsigned h = 0; h < 109; ++h)
		if (slots[h].size) assert(vm->Unbind(h, false));
	assert(vm->Release() && !backend->PinnedCount() && backend->pinCalls == backend->unpinCalls
		&& backend->tableAllocations == backend->tableFrees);
	printf("PASS L 601 planned draws, 2 color targets, 3 modeled image snapshots (%zu bytes), "
		"596 indexed associations, failure/retry, %u balanced pins\n", total, backend->pinCalls);
}
