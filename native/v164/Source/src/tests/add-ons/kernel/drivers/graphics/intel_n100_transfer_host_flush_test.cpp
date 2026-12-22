// SPDX-License-Identifier: MIT
// Supply the dwords from a captured ANV rectangle run that ends in a host flush.
#include <assert.h>
#include <stdio.h>
#include <vector>

#include "IntelN100Gen12TransferCommands.h"

using Commands = IntelN100Gen12TransferCommands;
using Analyzer = Commands::Analyzer;

int
main()
{
	std::vector<uint32_t> words(Analyzer::kMaxDwords);
	const size_t count = fread(words.data(), sizeof(uint32_t), words.size(), stdin);
	assert(count != 0 && feof(stdin));
	words.resize(count);

	static Analyzer::Workspace workspace;
	static Analyzer::Transfer entries[Analyzer::kMaxTransfers];
	Analyzer::TransferRun run{entries, Analyzer::kMaxTransfers, 0, {}};
	Analyzer::Report report{};
	const auto mode = Analyzer::RenderStageState::kBtpAlignment32Byte;
	const uint64_t scratch = UINT64_C(0xeffeffffe100);
	auto owned = [](void*, uint64_t address, size_t bytes) {
		// Synthetic owner mappings enclosing the captured ANV vertex pools.
		return address >= UINT64_C(0x3c0000000)
			&& address < UINT64_C(0x400000000) && bytes != 0
			&& bytes <= UINT64_C(0x400000000) - address;
	};
	auto parse = [&](const std::vector<uint32_t>& batch) {
		return Analyzer::AnalyzeTransfers({0x10000, batch.data(), batch.size() * 4},
			owned, nullptr, workspace, run, &report, mode, scratch);
	};

	assert(parse(words) == Analyzer::Success);
	assert(run.count == 3);
	assert(entries[0].setupSync.dwordOffset == 50);
	assert(entries[2].hostFlush && entries[2].renderFlush.dwordOffset == 747);
	assert(run.terminalDisable.dwordOffset == 759);

	for (size_t dword : {51u, 52u, 57u, 748u, 749u, 754u, 760u}) {
		words[dword] ^= 8;
		assert(parse(words) != Analyzer::Success && run.count == 0);
		words[dword] ^= 8;
	}
	assert(parse(words) == Analyzer::Success);

	const Commands::Heaps heaps = {{0x100000, 4096}, {0x200000, 4096},
		{0x300000, 4096}, {0x400000, 4096}, 0x400000};
	Commands::DrawRelocation patch[3] = {};
	using Policy = Analyzer::DrawDynamicPolicy;
	for (size_t i = 0; i < run.count; ++i) {
		patch[i].vertexAddress[0] = heaps.dynamic.base + i * 256;
		patch[i].vertexAddress[1] = patch[i].vertexAddress[0] + 64;
		patch[i].bindingTableOffset = i * 32;
		patch[i].samplerOffset = 768 + i * 32;
		patch[i].dynamicCount = 3;
		patch[i].dynamicOffset[Policy::kCcViewport] = 1024 + i * 192;
		patch[i].dynamicOffset[Policy::kColorCalc] = 1088 + i * 192;
		patch[i].dynamicOffset[Policy::kBlend] = 1152 + i * 192;
	}
	std::vector<uint8_t> bitmap((count + 7) / 8);
	auto copy = words;
	assert(Commands::Relocate(copy.data(), count, entries, run.count, patch, heaps,
		bitmap.data(), bitmap.size(), mode));
	assert(copy[52] == heaps.scratchAddress && copy[53] == 0);
	assert(memcmp(copy.data() + 747, words.data() + 747, (count - 747) * 4) == 0);

	auto relocated = [](void*, uint64_t address, size_t bytes) {
		return address >= 0x200000 && address < 0x201000
			&& bytes != 0 && bytes <= 0x201000 - address;
	};
	assert(Analyzer::AnalyzeTransfers({0x10000, copy.data(), count * 4}, relocated,
		nullptr, workspace, run, &report, mode, heaps.scratchAddress)
		== Analyzer::Success);
	assert(run.count == 3 && entries[2].hostFlush);
	puts("PASS captured ANV transfer synchronization and relocated scratch bounds");
}
