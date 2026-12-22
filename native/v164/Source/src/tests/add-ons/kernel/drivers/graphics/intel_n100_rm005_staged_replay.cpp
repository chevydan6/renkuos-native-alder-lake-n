// SPDX-License-Identifier: MIT
// Emit production analyzer results for the unmodified batch and one-field controls.
#include <IntelN100Gen12RenderStreamAnalyzer.h>
#include <cstring>
#include <fstream>
#include <iostream>
#include <vector>

using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
struct Range {
	uint64_t address, bytes;
};

static bool Mapped(void* cookie, uint64_t address, size_t bytes)
{
	const auto& ranges = *static_cast<const std::vector<Range>*>(cookie);
	for (const Range& range : ranges) {
		if (bytes && address >= range.address && address - range.address <= range.bytes
			&& bytes <= range.bytes - (address - range.address))
			return true;
	}
	return false;
}

int main(int argc, char** argv)
{
	if (argc != 3)
		return 2;
	std::vector<Range> ranges;
	Range range = {};
	uint64_t batchGpu, scratchGpu;
	if (!(std::cin >> batchGpu >> scratchGpu))
		return 2;
	while (std::cin >> range.address >> range.bytes)
		ranges.push_back(range);
	uint32_t words[1192];
	std::ifstream file(argv[1], std::ios::binary);
	if (ranges.empty() || !file.read(reinterpret_cast<char*>(words), sizeof(words))
		|| file.peek() != EOF)
		return 2;
	static Analyzer::Workspace workspace;
	static Analyzer::StagedDrawAnalysis staged;
	const Analyzer::BatchView view = {batchGpu, words, sizeof(words)};
	Analyzer::Report report = {};
	const auto result = Analyzer::AnalyzeStagedTwoPassDraw(view, Mapped, &ranges,
		workspace, staged, &report, Analyzer::RenderStageState::kBtpAlignment32Byte,
		NULL, NULL, scratchGpu, 0, false, NULL
#ifndef RM005_LEGACY_OWNER
		, std::strcmp(argv[2], "dual") == 0
#endif
	);
	std::cout << "result " << unsigned(result) << ' ' << report.dwordOffset
		<< ' ' << report.packet << ' ' << staged.count << '\n';
	if (result != Analyzer::Success)
		return staged.count == 0 ? 0 : 1;
	for (size_t i = 0; i < staged.count; ++i) {
		const auto& draw = staged.operations[i];
		const auto& ps = draw.renderStages.pixel;
		const auto& sf = draw.dynamicState.references[Analyzer::DrawDynamicPolicy::kSfViewport];
		const auto& scissor = draw.dynamicState.references[Analyzer::DrawDynamicPolicy::kScissor];
		std::cout << "draw " << draw.sourceLocations.primitivePacket.dwordOffset << ' '
			<< draw.rectangleClear << ' ' << unsigned(ps.bindingTableEntryCount) << ' '
			<< ps.bindingTablePointerOffset << ' ' << (sf.location.valid ? sf.address : 0)
			<< ' ' << (scissor.location.valid ? scissor.address : 0) << '\n';
	}
#ifndef RM005_LEGACY_OWNER
	const Analyzer::SourceLocation flushes[] = {staged.firstSceneClearFlush,
		staged.clearFlush, staged.renderFlush, staged.secondClearFlush};
	for (const auto& flush : flushes)
		std::cout << "flush " << flush.valid << ' ' << flush.dwordOffset << '\n';
#endif
	return 0;
}
