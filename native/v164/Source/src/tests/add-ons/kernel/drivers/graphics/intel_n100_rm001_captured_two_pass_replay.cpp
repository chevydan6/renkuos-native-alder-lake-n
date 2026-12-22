// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>
#include <fstream>
#include <iterator>
#include <string.h>
#include <vector>

#include <IntelN100Gen12RenderStreamAnalyzer.h>

using Analyzer = IntelN100Gen12RenderStreamAnalyzer;

static bool
AllowMappedRange(void*, uint64_t, size_t)
{
	return true;
}

int
main(int argc, char** argv)
{
	if (argc != 2)
		return 2;
	std::ifstream input(argv[1], std::ios::binary);
	if (!input)
		return 3;
	std::vector<uint32_t> words;
	std::vector<char> bytes((std::istreambuf_iterator<char>(input)),
		std::istreambuf_iterator<char>());
	if (bytes.empty() || bytes.size() % sizeof(uint32_t) != 0)
		return 4;
	words.resize(bytes.size() / sizeof(uint32_t));
	memcpy(words.data(), bytes.data(), bytes.size());
	Analyzer::BatchView view = {UINT64_C(0x800000), words.data(), bytes.size()};
	Analyzer::Workspace workspace;
	Analyzer::StagedDrawAnalysis staged = {};
	Analyzer::Report report = {};
	const auto result = Analyzer::AnalyzeStagedTwoPassDraw(view, AllowMappedRange,
		NULL, workspace, staged, &report,
		Analyzer::RenderStageState::kBtpAlignment32Byte, NULL, NULL,
		UINT64_C(0xeffeffffe100));
	assert(result == Analyzer::Success);
	assert(staged.twoPass && staged.count == staged.ExpectedCount());
	const bool v67 = bytes.size() == 3928;
	const bool v66 = bytes.size() == 3840;
	for (size_t i = 0; i < staged.count; ++i) {
		Analyzer::Analysis operation = {};
		assert(staged.GetOperation(i, operation));
		assert(operation.drawCount == 1 && operation.drawState.captured);
		assert(operation.drawState.rectangleClear == (i == 0 || i == 2));
	}
	if (staged.twoPassReadback) {
		Analyzer::Analysis readback = {};
		assert(staged.GetOperation(staged.ReadbackIndex(), readback) && readback.rectangleCopy.valid);
		const size_t primitive = readback.rectangleCopy.dwordOffset;
		assert(staged.secondRenderFlush.valid && staged.readbackInvalidate.valid
			&& staged.readbackFlush.valid && staged.terminalDisable.valid);
		assert(staged.secondRenderFlush.dwordOffset < staged.readbackInvalidate.dwordOffset
			&& staged.readbackInvalidate.dwordOffset < primitive
			&& primitive < staged.readbackFlush.dwordOffset
			&& staged.readbackFlush.dwordOffset < staged.terminalDisable.dwordOffset);
		return 0;
	}
	assert(staged.count == 4);
	if (v67) {
		// Captured V67 has no scene push packet. Its pass input is the final
		// fullscreen draw's one PS slot-3 read from the copied image.
		assert(staged.clearFlush.dwordOffset == 321);
		assert(staged.renderFlush.dwordOffset == 518);
		assert(staged.samplerInvalidate.dwordOffset == 524);
		assert(staged.secondClearFlush.dwordOffset == 770);
		const size_t primitives[] = {250, 508, 733, 953};
		const size_t fetchCounts[] = {2, 1, 2, 0};
		const bool vertexEnabled[] = {false, true, false, true};
		for (size_t i = 0; i < staged.count; ++i) {
			const auto& draw = staged.operations[i];
			assert(draw.sourceLocations.primitivePacket.dwordOffset == primitives[i]);
			assert(draw.fetchRangeCount == fetchCounts[i]);
			assert(draw.renderStages.vertex.enabled == vertexEnabled[i]);
		}
		assert(!staged.operations[1].pushConstants[0].valid);
		assert(!staged.operations[1].pushConstants[1].valid);
		assert(!staged.operations[3].pushConstants[0].valid);
		const auto& pixel = staged.operations[3].pushConstants[1];
		assert(pixel.valid && pixel.packetLocation.dwordOffset == 934);
		assert(pixel.packet.stage == Analyzer::PushConstantPolicy::Pixel);
		assert(pixel.packet.ranges[0].bytes == 0);
		assert(pixel.packet.ranges[1].bytes == 0);
		assert(pixel.packet.ranges[2].bytes == 0);
		assert(pixel.packet.ranges[3].address == UINT64_C(0x3c00582e0));
		assert(pixel.packet.ranges[3].bytes == 320);
		assert(staged.secondRenderFlush.dwordOffset == 963);
		assert(staged.terminalDisable.dwordOffset == 975);
	} else if (v66) {
		// Preserve the older V66 scene-push expectations as their own shape.
		assert(staged.clearFlush.dwordOffset == 287);
		assert(staged.renderFlush.dwordOffset == 504);
		assert(staged.samplerInvalidate.dwordOffset == 510);
		assert(staged.secondClearFlush.dwordOffset == 756);
		assert(staged.operations[1].pushConstants[0].valid);
		assert(staged.operations[1].pushConstants[1].valid);
		assert(staged.operations[1].pushConstants[0].packetLocation.dwordOffset == 466);
		assert(staged.operations[1].pushConstants[1].packetLocation.dwordOffset == 477);
		for (size_t stage = 0; stage < 2; ++stage) {
			const auto& scene = staged.operations[1].pushConstants[stage].packet;
			assert(scene.stage == (stage == 0
				? Analyzer::PushConstantPolicy::Vertex
				: Analyzer::PushConstantPolicy::Pixel));
			assert(scene.ranges[0].bytes == 0);
			assert(scene.ranges[1].bytes == 0);
			assert(scene.ranges[2].bytes == 0);
			assert(scene.ranges[3].address == UINT64_C(0x3c00581e0));
			assert(scene.ranges[3].bytes == 32);
		}
		assert(!staged.operations[3].pushConstants[1].valid);
		assert(staged.secondRenderFlush.dwordOffset == 940);
		assert(staged.terminalDisable.dwordOffset == 952);
	} else {
		// Retain the original no-readback expectation for the other captured
		// two-pass profile previously exercised by this entry point.
		assert(staged.operations[1].pushConstants[0].valid);
		assert(staged.operations[1].pushConstants[1].valid);
		assert(staged.operations[3].pushConstants[1].valid);
		assert(staged.operations[3].pushConstants[1].packet.ranges[3].bytes == 320);
	}
	return 0;
}
