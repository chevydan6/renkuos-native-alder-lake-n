// SPDX-License-Identifier: MIT
// Feed the decoded Q2-009-H command binary on stdin. This checks parser
// coverage against the recorded dynamic pool. Pass I shader extracts at
// offsets 0, 0x5800 and 0x5980 for the optional dispatch check.
#include <assert.h>
#include <stdio.h>
#include <vector>

#include "IntelN100Gen12RenderTargetValidator.h"
#include "IntelN100Gen12ShaderEffectPolicy.h"
#include "IntelN100SubmissionArena.h"
#include "intel_n100_fake_vm_backend.h"

using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
using uint64 = uint64_t;
#include "render/RenderQueueStreamAnalysis.inc"

struct Pool {
	size_t calls;
	size_t deny;
};

static bool
InPool(void* context, uint64_t address, size_t bytes)
{
	Pool& pool = *static_cast<Pool*>(context);
	const uint64_t base = UINT64_C(0x3c0000000);
	const size_t length = 2097152;
	return ++pool.calls != pool.deny && address >= base
		&& bytes > 0 && bytes <= length && address - base <= length - bytes;
}

static void
CheckArena(const std::vector<uint32_t>& words, Analyzer::TransferRun& run,
	bool bindLastPage)
{
	static FakeVmBackend memory;
	static IntelN100ClientVm vm;
	static IntelN100SubmissionArena arena;
	static Analyzer::Workspace workspace;
	static Analyzer::Analysis analysis;
	Analyzer::Report report{};
	const uint64_t gpu = UINT64_C(0xeffeffe90000);
	const uint64_t scratch = UINT64_C(0xeffeffffe100);
	const size_t bytes = words.size() * sizeof(uint32_t);
	auto* command = memory.backingPages[0];
	const IntelN100SubmissionArena::SlotConfig slot = {
		7, 0x2000000, memory.backingPages[24], 24 * 4096};
	memcpy(command, words.data(), bytes);
	assert(vm.Initialize(memory.Backend(), IntelN100DirectoryUncached));
	assert(vm.Bind(1, command, gpu, 24 * 4096, 3, true));
	assert(vm.Bind(2, memory.backingPages[48], UINT64_C(0x3c0044000),
		(bindLastPage ? 24 : 23) * 4096, 3, true));
	assert(vm.Bind(3, memory.backingPages[72], scratch - 256, 8192, 3, true));
	assert(vm.BindKernelOwned(7, slot.cpuAddress, slot.gpuAddress, slot.capacity, 3, false));
	assert(arena.Initialize(vm, &slot, 1));
	uint64_t root = 0, lease = 0, ticket = 0;
	assert(vm.AcquireRoot(root, lease) && arena.Acquire(ticket));
	assert(arena.Snapshot(ticket, lease, gpu, bytes));
	memset(command, 0, bytes);
	IntelN100SubmissionArena::ChainEntry entry{ticket, gpu, bytes};
	// Follow the owner draw schedule first. A real upload must still
	// reach transfer parsing, including the missing-page control.
	static Analyzer::StagedDrawAnalysis staged;
	assert(RenderQueueAnalyzeDrawStream(arena, lease, entry, workspace, analysis,
		report, scratch, staged) != Analyzer::Success && !report.depthRebind);
	auto analyze = [&](uint64_t token) {
		return arena.AnalyzeRenderStream(token, &entry, 1, workspace, analysis, &report,
			Analyzer::RenderStageState::kBtpAlignment32Byte, scratch,
			nullptr, false, false, 0, false, false, false, &run);
	};
	const auto result = analyze(lease);
	assert((result == Analyzer::Success) == bindLastPage);
	assert(run.count == (bindLastPage ? 104 : 0));
	assert(analyze(lease + 1) == Analyzer::InvalidLease && run.count == 0);
	entry.ticket++;
	assert(analyze(lease) == Analyzer::NotStaged);
	entry.ticket--;
	entry.byteCount -= 4;
	assert(analyze(lease) == Analyzer::SnapshotMismatch);
	assert(arena.Cancel(ticket) && vm.ReleaseRoot(lease, true));
	assert(arena.OutstandingCount() == 0 && vm.RootLeaseCount() == 0);
	assert(arena.Uninitialize());
	for (uint64_t handle : {1, 2, 3, 7})
		assert(vm.Unbind(handle, false));
	assert(vm.Release());
	assert(memory.PinnedCount() == 0 && memory.tableAllocations == memory.tableFrees);
}

// Replay the first physical RT rejection using I's descriptor and VM_BIND
// extents. The first table entry is inferred from the logged descriptor VA.
// The callbacks model ownership and do not assert physical VM permissions.
static void
CheckFirstTarget(const Analyzer::Transfer& op, const uint8_t* program, size_t size)
{
	using Validator = IntelN100Gen12RenderTargetValidator;
	using Policy = IntelN100Gen12ShaderEffectPolicy;
	Analyzer::Analysis draw{};
	draw.drawCount = 1;
	draw.drawState = op.draw;
	draw.stateBaseAddress = op.draw.stateBaseAddress;
	draw.fetchRangeCount = op.draw.fetchRangeCount;
	draw.rectangleCopy = op.draw.sourceLocations.primitivePacket;

	Policy::Analysis effects{};
	size_t span = 0;
	assert(Policy::FindProgramSpan(program, size, Policy::kFragmentStage,
		effects, span) == Policy::Success && span == size);
	Validator::ShaderEvidence shader{&effects, UINT64_C(0x300005800), span, true};
	auto copy = [](void*, uint64_t address, size_t bytes, void* out,
		Validator::OwnerRange& range) {
		const uint32_t entry = 0x3ffe3000;
		const uint32_t surface[16] = {
			0x20097000, 0xe0000002, 0x00070001, 0x0000007f,
			0, 0x00000100, 0, 0x09770000, 0xfcc00000, 0xffffeffe
		};
		if (address == 0xc0020000 && bytes == sizeof(entry)) {
			range = {5, true, 0xc0000000, 2097152, address, bytes, 0x20000};
			memcpy(out, &entry, bytes);
		} else if (address == UINT64_C(0x100003000) && bytes == sizeof(surface)) {
			range = {3, true, UINT64_C(0x100000000), 2097152, address, bytes, 0x3000};
			memcpy(out, surface, bytes);
		} else
			return false;
		return true;
	};
	auto write = [](void* context, uint64_t address, size_t bytes,
		Validator::OwnerRange& range) {
		assert(address == UINT64_C(0xeffefcc00000) && bytes == 4096);
		range = {108, true, address, *static_cast<size_t*>(context), address, bytes, 0};
		return true;
	};
	Validator::Metadata target;
	Validator::RejectedSurface rejected{};
	size_t capacity = 1048576;
	assert(Validator::Resolve(draw, shader, copy, write, &capacity, target,
		&rejected) == Validator::kUnsupportedSurface);
	assert(rejected.gpuAddress == UINT64_C(0x100003000));
	assert(Validator::ResolveTransfer(draw, shader, copy, write, &capacity, target)
		== Validator::kSuccess);
	assert(target.Target().handle == 108 && target.Target().requestedBytes == 4096);
	capacity = 4095;
	assert(Validator::ResolveTransfer(draw, shader, copy, write, &capacity, target)
		== Validator::kUndersizedAllocation);
	assert(target.Target().handle == 0);
	puts("PASS first I target, legacy rejection and truncated allocation");
}


// Optional I archive extracts in GPU-offset order. These assertions compare
// independent shader effects against every dispatch in the frozen primary.
// No descriptor bytes or image identity can be inferred from the pointers.
static void
CheckDispatches(const Analyzer::TransferRun& run, char** files)
{
	using Policy = IntelN100Gen12ShaderEffectPolicy;
	const uint64_t offsets[] = {0, 0x5800, 0x5980};
	const size_t sizes[] = {240, 336, 208};
	uint8_t programs[3][336];
	for (size_t i = 0; i < 3; ++i) {
		FILE* file = fopen(files[i], "rb");
		assert(file != NULL);
		assert(fread(programs[i], 1, sizes[i], file) == sizes[i]);
		assert(fgetc(file) == EOF && !ferror(file));
		assert(fclose(file) == 0);
	}
	CheckFirstTarget(run.transfers[0], programs[1], sizes[1]);
	// Mip counts from the independent host trace in upload order.
	const unsigned levels[] = {4, 4, 4, 8, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
		5, 5, 5, 5, 5, 9};
	size_t index = 0;
	for (size_t image = 0; image < sizeof(levels) / sizeof(levels[0]); ++image) {
		for (unsigned mip = 0; mip < levels[image]; ++mip, ++index) {
			assert(index < run.count);
			const auto& draw = run.transfers[index].draw;
			const auto& pixel = draw.renderStages.pixel;
			const auto& bases = draw.stateBaseAddress.values;
			assert(bases.instruction.address == UINT64_C(0x300000000));
			assert(pixel.bindingTablePointerKnown && pixel.bindingTableEntryCount == 2);
			assert(pixel.samplerPointerKnown && bases.dynamicState.address
				+ pixel.samplerStatePointerOffset == UINT64_C(0x3c00440c0));
			const size_t shader = mip != 0 ? 2 : image == 3 ? 0 : 1;
			unsigned dispatches = 0;
			for (unsigned variant = 0; variant < 3; ++variant) {
				if (pixel.dispatchEnabled[variant]) {
					assert(pixel.kernelStartPointer[variant] == offsets[shader]);
					++dispatches;
				}
			}
			assert(dispatches == 1);
			Policy::Analysis analysis{};
			assert(Policy::InspectTransferFragment(programs[shader], sizes[shader],
				analysis) == Policy::Success);
			assert(analysis.renderTargetBindingMask == 1
				&& analysis.renderTargetWriteCount == 1
				&& analysis.samplerSendCount == 1
				&& analysis.samplerIndexMaskByBindingTable[1] == 1
				&& analysis.usesSamplerLoadLz == (mip == 0)
				&& analysis.usesFilteredSampleLz == (mip != 0));
		}
	}
	assert(index == run.count);
	puts("PASS 20 LD_LZ copies and 84 SAMPLE_LZ draws in host mip order");
}


int
main(int argc, char** argv)
{
	std::vector<uint32_t> words(23972);
	assert(fread(words.data(), sizeof(uint32_t), words.size(), stdin) == words.size());
	assert(getchar() == EOF && !ferror(stdin));
	std::vector<Analyzer::Transfer> records(Analyzer::kMaxTransfers);
	Analyzer::Workspace workspace{};
	Analyzer::Report report{};
	Analyzer::TransferRun run{records.data(), records.size(), 0, {}};
	Pool pool{};
	auto analyze = [&]() {
		pool.calls = 0;
		return Analyzer::AnalyzeTransfers({UINT64_C(0xeffeffe90000), words.data(),
			words.size() * sizeof(uint32_t)}, InPool, &pool, workspace, run, &report,
			Analyzer::RenderStageState::kBtpAlignment32Byte, UINT64_C(0xeffeffffe100));
	};
	assert(analyze() == Analyzer::Success);
	assert(run.count == 104 && report.packetCount == 5541 && pool.calls == 520);
	assert(run.terminalDisable.valid && run.terminalDisable.dwordOffset == 23965);
	assert(argc == 1 || argc == 4);
	if (argc == 4)
		CheckDispatches(run, argv + 1);
	const auto accepted = records;
	for (size_t i = 0; i < run.count; ++i) {
		const auto& entry = records[i];
		const auto& primitive = entry.draw.sourceLocations.primitivePacket;
		assert(primitive.valid && entry.fetchSync.valid && entry.renderFlush.valid
			&& entry.invalidate.valid && entry.fetchSync.dwordOffset + 6 == primitive.dwordOffset
			&& primitive.dwordOffset + 7 == entry.renderFlush.dwordOffset
			&& entry.renderFlush.dwordOffset + 6 == entry.invalidate.dwordOffset);
		assert(i == 0 || entry.fetchSync.dwordOffset > records[i - 1].invalidate.dwordOffset);
	}
	auto reject = [&]() {
		assert(analyze() != Analyzer::Success);
		assert(run.count == 0 && !run.terminalDisable.valid);
	};
	run.capacity = 103;
	reject();
	run.capacity = records.size();
	for (pool.deny = 1; pool.deny <= 520; ++pool.deny)
		reject();
	pool.deny = 0;
	auto corrupt = [&](size_t index) {
		const uint32_t previous = words[index];
		words[index] = 0;
		reject();
		words[index] = previous;
	};
	for (size_t i = 0; i < 104; ++i) {
		const auto& entry = accepted[i];
		corrupt(entry.fetchSync.dwordOffset + 2);
		corrupt(entry.renderFlush.dwordOffset + 4);
		corrupt(entry.invalidate.dwordOffset + 1);
		corrupt(entry.draw.sourceLocations.primitivePacket.dwordOffset);
	}
	corrupt(23966);
	corrupt(23971);
	assert(analyze() == Analyzer::Success && run.count == 104);
	CheckArena(words, run, true);
	CheckArena(words, run, false);
	puts("PASS frozen ticket, lease, omitted binding page and zero pins, roots and tables");
	puts("PASS 104 transfers, 520 range denials, 418 packet mutations, capacity and retry");
}
