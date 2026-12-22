// SPDX-License-Identifier: MIT
#include "../intel_n100_fake_vm_backend.h"
#include "IntelN100Gen12FrameImage.h"
#include "modeled_extents.h"
#include <cassert>
#include <cstdio>
#include <memory>
#include <vector>

// Unchanged primary. Only the client mapping and staging pages are modeled.
// Resource contents are absent, so preparation must stop before binding.
int main(int argc, char** argv)
{
	using Image = IntelN100Gen12FrameImage<IntelN100ClientVm>;
	using Run = Image::History::Run;
	constexpr size_t bytes = 195136, slotBytes = 256 * 1024;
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
	assert(locate(lease, records.size()));
	assert(plan.command == (bytes + 4095) / 4096 * 4096);
	const size_t required = plan.bytes;
	// Derive the depth sites from the unchanged fixture. Only this copy
	// models a larger framebuffer. No physical 640x480 submission is implied.
	std::vector<uint32_t> modeled(bytes / 4);
	memcpy(modeled.data(), pages, bytes);
	Image::History::Result history{};
	assert(Image::History::Parse(modeled.data(), modeled.size(), scratch,
		records.data(), records.size(), history, true));
	assert(history.extent.width == 256 && history.extent.height == 256);
	memset(pages, 0, bytes);
	assert(!locate(lease + 1, records.size()) && !plan.bytes);
	assert(!locate(lease, 1246) && !plan.bytes);
	assert(locate(lease, 1247) && plan.bytes == required);
	auto work = std::make_unique<Image::State::Workspace>();
	const auto address = plan.arena.base;
	assert(!Image::AssembleSnapshot(vm, lease, arena, ticket, range, scratch,
		address, required, *work, plan));
	assert(!work->committed && !work->mapCount && !work->lease);
	assert(vm.OwnerRangeAvailableForLease(lease, address, required));
	assert(!Image::Plan(base, Run::MaxCommands + 1, 1247, plan) && !plan.bytes);
	assert(!Image::Plan(base, Run::MaxCommands, Run::MaxRecords + 1, plan) && !plan.bytes);
	assert(arena.Cancel(ticket));
	assert(!locate(lease, records.size()) && !plan.bytes);
	auto resnapshot = [&](bool expected) {
		memcpy(pages, modeled.data(), bytes);
		assert(arena.Acquire(ticket) && arena.Snapshot(ticket, lease, base, bytes));
		memset(pages, 0, bytes);
		assert(locate(lease, records.size()) == expected);
		if (!expected)
			assert(!plan.bytes);
		assert(arena.Cancel(ticket));
	};
	for (const auto& size : kSizes) {
		const auto w = size.width, h = size.height;
		uint32_t depth = 0x1000000;
		for (const auto& pass : history.passes) {
			for (auto site : {pass.depthSetup, pass.rebind}) {
				auto* packet = modeled.data() + site;
				packet[1] = 0x31000000 | (((w + 127) / 128) * 512 - 1);
				packet[2] = depth;
				packet[3] = 0;
				packet[4] = ((h - 1) << 17) | ((w - 1) << 1);
				packet[7] = ((h + 127) / 128) * 32;
				if (site == pass.rebind) {
					packet[9] = 0x30000000 | (((w + 255) / 256) * 256 - 1);
					packet[10] = depth + size.rgba;
					packet[11] = 0;
					packet[12] = packet[4];
					packet[15] = ((h + 255) / 256) * 64;
				}
			}
			depth += 0x1000000;
		}
		resnapshot(true);
		assert(plan.temporaryBytes == 5 * size.rgba + 2 * size.stencil);
		assert(plan.bytes == required + plan.temporaryBytes - 5 * 262144 - 2 * 65536);
		for (unsigned i = 0; i < 2; ++i) {
			assert(plan.images.depthStencil[i].bytes == size.rgba + size.stencil);
			assert(plan.images.color[i].bytes == size.rgba);
		}
		assert(plan.images.sampled[0].bytes == size.rgba);
		printf("PASS modeled %ux%u leased frame plan %zu bytes temporary %zu\n",
			w, h, plan.bytes, plan.temporaryBytes);
		// A one-row logical mismatch must fail even with identical padding.
		const auto& last = history.passes[1];
		for (auto index : {last.depthSetup + 4, last.rebind + 4, last.rebind + 12})
			modeled[index] -= 1u << 17;
		resnapshot(false);
	}
	assert(!Image::Plan(base, bytes / 4, 1247, plan, 2, false, {1921, 1080}));
	assert(!Image::Plan(base, bytes / 4, 1247, plan, 2, false, {1920, 1081}));
	assert(vm.ReleaseRoot(lease, true) && arena.Uninitialize());
	assert(vm.Unbind(111, false) && vm.Unbind(110, false));
	assert(vm.Release() && backend->PinnedCount() == 0);
	assert(backend->tableAllocations == backend->tableFrees);
	printf("PASS BE snapshot 1247 draws, image %zu bytes, all mappings released\n", required);
}
