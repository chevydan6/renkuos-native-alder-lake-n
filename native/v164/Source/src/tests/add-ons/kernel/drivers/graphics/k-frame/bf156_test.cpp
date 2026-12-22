// SPDX-License-Identifier: MIT
#include "../intel_n100_fake_vm_backend.h"
#include "IntelN100Gen12FrameImage.h"
using uint64 = uint64_t;
#include "render/RenderQueueStreamAnalysis.inc"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

// Unchanged V156 BF and V160 BG primaries with modeled mappings and staging pages.
// Resource contents are absent, so preparation must stop before binding.
int main(int argc, char** argv)
{
	using Image = IntelN100Gen12FrameImage<IntelN100ClientVm>;
	using Run = Image::History::Run;
	const bool bg = argc == 3 && strcmp(argv[2], "--bg") == 0;
	const size_t bytes = bg ? 78280 : 98008;
	const size_t depthBytes = bg ? 1048576 : 524288;
	constexpr size_t slotBytes = 256 * 1024;
	constexpr uint64_t base = 0x560000000ULL, scratch = 0xeffeffffe100;
	assert(argc == 2 || bg);
	auto backend = std::make_unique<SizedFakeVmBackend<512>>();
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
	assert(vm.Bind(112, pages[128], bg ? 0xeffeffa00000ULL : 0xeffeffc00000ULL, depthBytes, 3, true));
	assert(vm.Bind(113, pages[384], scratch - 256, 8192, 3, true));
	assert(vm.Bind(114, pages[386], 0x3c0044000ULL, 64 * 4096, 3, true));
	if (bg)
		assert(vm.Bind(115, pages[450], 0x3c0100000ULL, 60 * 4096, 3, true));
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
	using A = IntelN100Gen12RenderStreamAnalyzer;
	auto work = std::make_unique<A::Workspace>();
	auto analysis = std::make_unique<A::Analysis>();
	auto staged = std::make_unique<A::StagedDrawAnalysis>();
	auto recognized = [&]() {
		const IntelN100SubmissionArena::ChainEntry entry = {ticket, base, bytes};
		A::Report report = {};
		const auto result = RenderQueueAnalyzeDrawStream(arena, lease, entry, *work,
			*analysis, report, scratch, *staged);
		// Classification selects a full immutable parse, never legacy admission.
		assert(result != A::Success);
		if (report.depthRebind)
			assert(result == A::UnsupportedPacket && report.dwordOffset == 248
				&& report.packet == 0x78050006);
		return report.depthRebind;
	};
	const size_t count = bytes / 4;
	std::vector<uint32_t> words(count);
	memcpy(words.data(), pages, bytes);
	// The V158 physical retry emitted identical bytes. Recheck the complete
	// indexed pass with modeled ranges and a quad index snapshot.
	using Stream = IntelN100Gen12IndexedStream;
	Image::History::Result history;
	assert(Image::History::Parse(words.data(), count, scratch, records.data(),
		records.size(), history, true));
	std::vector<Run::Record> replay(Run::MaxRecords);
	// As in owner packing, move external vertex constants into the modeled
	// dynamic heap. Preserve the original client words for the snapshot tests.
	const auto original = words;
	for (size_t i = 0; i < history.indexedCount; ++i) {
		auto& r = records[i];
		r.vs = UINT64_C(0x3c0100000) + i * 256;
		words[r.vsAddressWord] = uint32_t(r.vs);
		words[r.vsAddressWord + 1] = uint32_t(r.vs >> 32);
	}
	assert(history.indexedCount == (bg ? 476u : 608u));
	const size_t terminal = count - (bg ? 26 : 25);
	if (history.solid.present) {
		assert(history.solid.end == terminal);
		words[history.solid.constantWord] = 0xc0140000;
		words[history.solid.constantWord + 1] = 3;
	}
	Stream::Output output;
	uint64_t deny = 0;
	auto check = [](void* ctx, uint64_t address, size_t length) {
		return length && address != *static_cast<uint64_t*>(ctx);
	};
	auto read = [](void*, uint64_t, size_t length, const uint8_t*& copy, size_t& size) {
		static const uint32_t quad[] = {0, 1, 2, 0, 2, 3};
		copy = reinterpret_cast<const uint8_t*>(quad);
		size = sizeof(quad);
		return length == size;
	};
	auto inspect = [&](const IntelN100Gen12FrameExtent* extent) {
		return Stream::Inspect({base, words.data(), bytes}, check, &deny, *work, *staged,
			scratch, read, nullptr, {records.data(), history.indexedCount,
				history.solid.present, extent}, replay.data(), replay.size(), output);
	};
	assert(inspect(nullptr) == A::UnsupportedPacket && !output.committed);
	assert(inspect(&history.extent) == A::Success && output.committed == history.indexedCount);
	assert(output.writes.count > 0
		&& output.writes.destinations[output.writes.count - 1].dwordOffset == terminal + 2);
	for (size_t i = terminal; i < count; ++i) {
		words[i] ^= 1;
		assert(inspect(&history.extent) != A::Success && !output.committed);
		words[i] ^= 1;
	}
	auto wrong = history.extent;
	--wrong.width;
	assert(inspect(&wrong) != A::Success && !output.committed);
	deny = history.passes[0].attachments.depth.base;
	assert(inspect(&history.extent) == A::OwnerRejected && !output.committed);
	deny = 0;
	assert(inspect(&history.extent) == A::Success);
	printf("PASS BF bound-stream grammar with modeled resources, %zu draws\n", output.committed);
	words = original;
	// Both layouts must work on the very same draw stream.
	auto variant = original;
	if (bg)
		variant.erase(variant.end() - 2);
	else
		variant.insert(variant.end() - 1, 0);
	Image::History::Result other;
	auto parse = [&]() {
		return Image::History::Parse(variant.data(), variant.size(), scratch,
			replay.data(), replay.size(), other, true);
	};
	assert(parse() && other.indexedCount == history.indexedCount);
	variant.insert(variant.end() - 1, bg ? 2 : 0);
	assert(!parse());
	variant = original;
	variant.pop_back();
	assert(!parse());
	memset(pages, 0, bytes);
	assert(recognized());
	assert(locate(lease, records.size()));
	assert(arena.Cancel(ticket));
	const auto planned = plan.bytes;
	auto reject = [&](size_t index, uint32_t mask) {
		words[index] ^= mask;
		memcpy(pages, words.data(), bytes);
		assert(arena.Acquire(ticket) && arena.Snapshot(ticket, lease, base, bytes));
		assert(!recognized());
		assert(!locate(lease, records.size()) && !plan.bytes);
		assert(arena.Cancel(ticket));
		words[index] ^= mask;
	};
	reject(212, 1); // Incorrect depth pitch
	reject(218, 1); // Incorrect QPitch
	reject(252, 2); // Rebound width changed
	reject(257, 1); // Incorrect stencil pitch
	reject(263, 1); // Incorrect stencil QPitch
	reject(248, 1); // Malformed rebind length
	memcpy(pages, words.data(), bytes);
	assert(arena.Acquire(ticket) && arena.Snapshot(ticket, lease, base, bytes));
	assert(recognized() && locate(lease, records.size()) && plan.bytes == planned);
	assert(arena.Cancel(ticket));
	assert(plan.images.depthStencil[0].bytes == depthBytes);
	assert(plan.command == (count * 4 + 4095) / 4096 * 4096);
	assert(vm.ReleaseRoot(lease, true));
	assert(vm.Unbind(112, false));
	assert(vm.AcquireRoot(root, lease));
	assert(arena.Acquire(ticket) && arena.Snapshot(ticket, lease, base, bytes));
	assert(!recognized()); // No depth binding
	assert(arena.Cancel(ticket));
	assert(vm.ReleaseRoot(lease, true) && arena.Uninitialize());
	if (bg)
		assert(vm.Unbind(115, false));
	assert(vm.Unbind(114, false));
	assert(vm.Unbind(113, false));
	assert(vm.Unbind(111, false) && vm.Unbind(110, false));
	assert(vm.Release() && backend->PinnedCount() == 0);
	assert(backend->tableAllocations == backend->tableFrees);
	printf("PASS %s unchanged Ys plan %zu bytes\n", bg ? "V160 BG" : "V156 BF", plan.bytes);
}
