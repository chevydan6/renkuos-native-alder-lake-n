// SPDX-License-Identifier: MIT
#include "../intel_n100_fake_vm_backend.h"
#include "IntelN100Gen12FrameImage.h"
#include "modeled_extents.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

// Unchanged BF primary. Only the client mapping and staging pages are modeled.
// Resource contents are absent, so preparation must stop before binding.
int main(int argc, char** argv)
{
	using Image = IntelN100Gen12FrameImage<IntelN100ClientVm>;
	using Run = Image::History::Run;
	constexpr size_t bytes = 98008, slotBytes = 256 * 1024;
	constexpr uint64_t base = 0x560000000ULL, scratch = 0xeffeffffe100;
	assert(argc == 2);
	auto backend = std::make_unique<SizedFakeVmBackend<128>>();
	auto& pages = backend->backingPages;
	auto* file = fopen(argv[1], "rb");
	assert(file && fread(pages, 1, bytes, file) == bytes && fgetc(file) == EOF);
	fclose(file);
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend->Backend(), IntelN100DirectoryUncached));
	IntelN100SubmissionArena arena;
	IntelN100SubmissionArena::SlotConfig slot = {111, base + slotBytes, pages[64], slotBytes};
	assert(vm.Bind(110, pages[0], base, slotBytes, 3, false));
	assert(vm.BindKernelOwned(111, pages[64], slot.gpuAddress, slotBytes, 3, false));
	assert(arena.Initialize(vm, &slot, 1));
	uint64_t root, lease, ticket;
	assert(vm.AcquireRoot(root, lease));
	IntelN100ClientVm::ClientRange range{};
	assert(vm.ResolveClientBufferRangeForSnapshot(lease, 110, 0, bytes, false, range));
	assert(arena.Acquire(ticket) && arena.Snapshot(ticket, lease, base, bytes));
	std::vector<Run::Record> records(Run::MaxRecords);
	Image::Layout plan{};
	auto locate = [&](uint64_t token, size_t capacity) {
		return Image::PlanSnapshot(vm, token, arena, ticket, range, scratch,
			records.data(), capacity, plan);
	};
	// ISL originally selected a 4 KiB layout. Do not loosen the owner's
	// layout checks or permit mixed tiling within a depth/stencil group.
	assert(!locate(lease, records.size()) && !plan.bytes);
	assert(arena.Cancel(ticket));
	constexpr size_t count = bytes / 4;
	std::vector<uint32_t> words(count);
	memcpy(words.data(), pages, bytes);
	const size_t sites[] = {211, 248, 901, 1154};
	for (size_t index = 0; index < 4; ++index) {
		auto* p = words.data() + sites[index];
		assert(p[0] == 0x78050006 && p[1] == 0x310004ff && p[6] == 0x04000000);
		p[1] = 0x310005ff;
		p[2] = 0xffc00000 + (index / 2) * 0x80000;
		p[6] = 0x84000000;
		p[7] = 64;
	}
	auto replay = [&]() {
		memcpy(pages, words.data(), bytes);
		assert(arena.Acquire(ticket) && arena.Snapshot(ticket, lease, base, bytes));
		bool result = locate(lease, records.size());
		assert(arena.Cancel(ticket));
		return result;
	};
	assert(!replay());
	for (size_t index : {1u, 3u}) {
		auto* p = words.data() + sites[index];
		assert(p[9] == 0x3000013f && p[14] == 0x44000000);
		p[9] = 0x300001ff;
		p[10] = p[2] + 0x60000;
		p[14] = 0x84000000;
	}
	assert(replay());
	assert(plan.images.depthStencil[0].bytes == 524288);
	assert(plan.command == (count * 4 + 4095) / 4096 * 4096);
	assert(vm.ReleaseRoot(lease, true) && arena.Uninitialize());
	assert(vm.Unbind(111, false) && vm.Unbind(110, false));
	assert(vm.Release() && backend->PinnedCount() == 0);
	assert(backend->tableAllocations == backend->tableFrees);
	printf("PASS BF original and mixed rejected, modeled Ys plan %zu bytes\n", plan.bytes);
}
