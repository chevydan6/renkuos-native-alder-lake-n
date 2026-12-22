// SPDX-License-Identifier: MIT
// Supply the little-endian command dwords from M or R's SubmitStagingBuffer
// rejection on stdin. The VM models only the ranges used by stream analysis.
#include <assert.h>
#include <stdio.h>
#include <vector>

#include "IntelN100SubmissionArena.h"
#include "IntelN100Gen12TransferCommands.h"
#include "intel_n100_fake_vm_backend.h"

using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
using uint64 = uint64_t;
#include "render/RenderQueueStreamAnalysis.inc"


// Model one upload without a mip chain. Keep M's original first copy,
// including both scratch writes, and replace its intermediate invalidate
// with the complete terminal sequence from the same command snapshot.
static void
CheckSingle(const uint32_t* words, IntelN100SubmissionArena& arena,
	uint64 lease, uint64 gpu, uint64 scratch, void* command)
{
	using Commands = IntelN100Gen12TransferCommands;
	using Policy = Analyzer::DrawDynamicPolicy;
	const auto mode = Analyzer::RenderStageState::kBtpAlignment32Byte;
	static Analyzer::Workspace workspace;
	static Analyzer::Analysis analysis;
	static Analyzer::StagedDrawAnalysis staged;
	static Analyzer::Transfer record;
	Analyzer::TransferRun run{&record, 1, 0, {}};
	uint32_t single[290];
	memcpy(single, words, 270 * 4);
	memcpy(single + 270, words + 1644, 20 * 4);
	memcpy(command, single, sizeof(single));
	uint64 ticket = 0;
	assert(arena.Acquire(ticket) && arena.Snapshot(ticket, lease, gpu, sizeof(single)));
	memset(command, 0, sizeof(single));
	IntelN100SubmissionArena::ChainEntry entry{ticket, gpu, sizeof(single)};
	Analyzer::Report report{};
	const auto ordinary = RenderQueueAnalyzeDrawStream(arena, lease, entry, workspace,
		analysis, report, scratch, staged);
	// A valid ordinary one-draw classification must remain available.
	assert(ordinary == Analyzer::Success && analysis.drawCount == 1
		&& analysis.rectangleCopy.valid && analysis.scratchWrites.count == 2);
	assert(arena.AnalyzeRenderStream(lease, &entry, 1, workspace, analysis, &report,
		mode, scratch, nullptr, false, false, 0, false, false, false, &run) == Analyzer::Success);
	assert(run.count == 1 && run.terminalDisable.valid && run.terminalDisable.dwordOffset == 282
		&& record.fetchSync.dwordOffset == 251 && record.renderFlush.dwordOffset == 264
		&& record.invalidate.dwordOffset == 270 && record.invalidateFlags == 0x418);
	assert(arena.Cancel(ticket));

	const Commands::Heaps heaps = {{0x100000, 4096}, {0x200000, 4096},
		{0x300000, 4096}, {0x400000, 4096}, 0x400000};
	Commands::DrawRelocation patch = {};
	patch.dynamicCount = 3;
	patch.vertexAddress[0] = heaps.dynamic.base;
	patch.vertexAddress[1] = heaps.dynamic.base + 64;
	patch.dynamicOffset[Policy::kCcViewport] = 128;
	patch.dynamicOffset[Policy::kColorCalc] = 192;
	patch.dynamicOffset[Policy::kBlend] = 256;
	patch.samplerOffset = 384;
	uint8_t bitmap[(290 + 7) / 8] = {};
	auto relocate = [&](size_t count) {
		return Commands::Relocate(single, 290, &record, count, &patch, heaps,
			bitmap, sizeof(bitmap), mode);
	};
	assert(!relocate(0) && relocate(1));
	auto inPool = [](void*, uint64 address, size_t bytes) {
		return address >= 0x200000 && bytes && bytes <= 4096
			&& address - 0x200000 <= 4096 - bytes;
	};
	auto parse = [&]() {
		return Analyzer::AnalyzeTransfers({gpu, single, sizeof(single)}, inPool,
			nullptr, workspace, run, &report, mode, heaps.scratchAddress);
	};
	assert(parse() == Analyzer::Success && run.count == 1
		&& record.draw.vertexBuffers[1].gpuAddress == heaps.dynamic.base + 64
		&& record.draw.renderStages.pixel.samplerStatePointerOffset == 384);
	for (size_t i : {253, 257, 266, 268, 271, 277, 283, 289}) {
		single[i] ^= 8;
		assert(parse() != Analyzer::Success && run.count == 0 && !run.terminalDisable.valid);
		single[i] ^= 8;
	}
	assert(parse() == Analyzer::Success && run.count == 1);
	puts("PASS modeled one-copy transfer, relocated inputs and terminal synchronization");
}


int
main()
{
	static FakeVmBackend memory;
	static IntelN100ClientVm vm;
	static IntelN100SubmissionArena arena;
	static Analyzer::Workspace workspace;
	static Analyzer::Analysis analysis;
	static Analyzer::StagedDrawAnalysis staged;
	std::vector<Analyzer::Transfer> records(Analyzer::kMaxTransfers);
	Analyzer::TransferRun run{records.data(), records.size(), 0, {}};
	uint32_t words[2126];
	const size_t bytes = fread(words, 1, sizeof(words), stdin);
	const bool mixed = bytes == sizeof(words);
	assert(mixed || bytes == 1664 * sizeof(uint32_t));
	const unsigned copies = mixed ? 9 : 7;
	const unsigned topology = mixed ? 323 : 318;
	const unsigned terminal = mixed ? 2119 : 1656;
	assert(getchar() == EOF && !ferror(stdin));
	const uint64 gpu = UINT64_C(0xeffeffec2000);
	const uint64 scratch = UINT64_C(0xeffeffffe100);
	auto* command = memory.backingPages[0];
	const IntelN100SubmissionArena::SlotConfig slot = {
		8, 0x2000000, memory.backingPages[13], 12288};
	assert(vm.Initialize(memory.Backend(), IntelN100DirectoryUncached));
	assert(vm.Bind(135, command, gpu, 12288, 3, true));
	assert(vm.Bind(2, memory.backingPages[4], UINT64_C(0x3c0044000), 5 * 4096, 3, true));
	assert(vm.Bind(3, memory.backingPages[9], UINT64_C(0x3c00c0000), 4096, 3, true));
	assert(vm.Bind(7, memory.backingPages[10], scratch - 256, 8192, 3, true));
	assert(vm.BindKernelOwned(8, slot.cpuAddress, slot.gpuAddress, slot.capacity, 3, false));
	assert(arena.Initialize(vm, &slot, 1));
	uint64 root = 0, lease = 0;
	assert(vm.AcquireRoot(root, lease));
	IntelN100ClientVm::ClientRange range{}, sync{};
	assert(vm.ResolveClientBufferRangeForSnapshot(lease, 135, 0, bytes, false, range));
	assert(vm.ResolveClientBufferRangeForSnapshot(lease, 7, 256, 8, true, sync));
	auto check = [&](bool candidate, bool valid) {
		memcpy(command, words, bytes);
		uint64 ticket = 0;
		assert(arena.Acquire(ticket) && arena.Snapshot(ticket, lease, gpu, bytes));
		memset(command, 0, bytes);
		IntelN100SubmissionArena::ChainEntry entry{ticket, gpu, bytes};
		Analyzer::Report report{};
		auto result = RenderQueueAnalyzeDrawStream(arena, lease, entry, workspace,
			analysis, report, scratch, staged);
		assert(result != Analyzer::Success);
		auto eligible = [&]() {
			return RenderQueueShortTransferCandidate(report, range,
				sync.handle, sync.requestedAddress);
		};
		assert(eligible() == candidate);
		if (candidate) {
			assert(!report.depthRebind && report.repeatedRectangleCopy);
			const auto diagnostic = report.dwordOffset;
			if (mixed && valid) {
				assert(result == Analyzer::IncompleteState && report.dwordOffset == 491
					&& report.packet == 0x7b000005);
			} else if (!mixed) {
				assert(result == Analyzer::UnsupportedPacket && report.dwordOffset == 318
					&& report.packet == 0x784b0000);
			}
			auto excluded = report;
			excluded.depthRebind = true;
			assert(!RenderQueueShortTransferCandidate(excluded, range, sync.handle, scratch));
			excluded = report;
			excluded.repeatedRectangleCopy = false;
			assert(!RenderQueueShortTransferCandidate(excluded, range, sync.handle, scratch));
			assert(!RenderQueueShortTransferCandidate(report, range, 0, scratch));
			assert(!RenderQueueShortTransferCandidate(report, range, sync.handle, 0));
			assert(!RenderQueueShortTransferCandidate(report, range, range.handle, scratch));
			range.offset = 8;
			assert(!eligible());
			range.offset = 0;
			Analyzer::Report detail{};
			auto parse = [&](uint64 token) {
				return arena.AnalyzeRenderStream(token, &entry, 1, workspace, analysis,
					&detail, Analyzer::RenderStageState::kBtpAlignment32Byte,
					scratch, nullptr, false, false, 0, false, false, false, &run);
			};
			assert((parse(lease) == Analyzer::Success) == valid);
			assert(run.count == (valid ? copies : 0) && run.terminalDisable.valid == valid);
			if (valid) {
				assert(detail.packetCount == (mixed ? 487 : 381));
				assert(run.terminalDisable.dwordOffset == terminal);
				for (size_t i = 0; i < run.count; ++i) {
					const auto& draw = records[i];
					size_t dw = (mixed ? 262 : 257) + 229 * i;
					assert(draw.draw.sourceLocations.primitivePacket.dwordOffset == dw
						&& draw.fetchSync.dwordOffset == dw - 6
						&& draw.renderFlush.dwordOffset == dw + 7
						&& draw.invalidate.dwordOffset == dw + 13);
				}
				run.capacity = copies - 1;
				assert(parse(lease) != Analyzer::Success && !run.count);
				run.capacity = records.size();
			}
			assert(parse(lease + 1) == Analyzer::InvalidLease && !run.count);
			assert(report.dwordOffset == diagnostic);
		}
		assert(arena.Cancel(ticket));
	};
	check(true, true);
	words[topology + 1] = 4; // A valid triangle topology is not another rectangle copy.
	check(false, false);
	words[topology + 1] = 0x1000f;
	check(false, false);
	words[topology + 1] = 15;
	words[topology + 164] ^= 8; // Wrong post-sync address after the classifier hint.
	check(true, false);
	words[topology + 164] ^= 8;
	words[terminal + 1] = 0;
	check(true, false);
	words[terminal + 1] = 0x100200;
	check(true, true);
	if (!mixed)
		CheckSingle(words, arena, lease, gpu, scratch, command);
	assert(!arena.OutstandingCount() && vm.ReleaseRoot(lease, true));
	assert(arena.Uninitialize());
	for (uint64 handle : {135, 2, 3, 7, 8})
		assert(vm.Unbind(handle, false));
	assert(vm.Release() && !memory.PinnedCount() && memory.tableAllocations == memory.tableFrees);
	puts(mixed ? "PASS R mixed copy and eight mips, sync and scratch controls"
		: "PASS M short transfer classification, seven copies, sync and scratch controls");
}
