// SPDX-License-Identifier: MIT
#include <assert.h>
#include <initializer_list>
#include <string.h>
#include <IntelN100Gen12RenderStreamAnalyzer.h>

#include "intel_n100_rm001_v62_two_pass_fixture.h"

using Analyzer = IntelN100Gen12RenderStreamAnalyzer;

static bool
AllowCapturedRanges(void*, uint64_t, size_t)
{
	return true;
}

int
main()
{
	uint32_t words[kN100Rm001V62TwoPassBatchDwords + 22];
	memcpy(words, kN100Rm001V62TwoPassBatch, sizeof(kN100Rm001V62TwoPassBatch));
	Analyzer::BatchView view = {0x800000, words, sizeof(kN100Rm001V62TwoPassBatch)};
	Analyzer::Workspace workspace = {};
	Analyzer::StagedDrawAnalysis staged = {};
	Analyzer::Report report = {};
	auto analyze = [&]() {
		return Analyzer::AnalyzeStagedTwoPassDraw(view, AllowCapturedRanges, NULL,
			workspace, staged, &report, Analyzer::RenderStageState::kBtpAlignment32Byte,
			NULL, NULL, UINT64_C(0xeffeffffe100));
	};
	assert(analyze() == Analyzer::Success);
	assert(staged.twoPass && staged.twoPassReadback
		&& staged.count == 5 && staged.count == staged.ExpectedCount());
	assert(staged.renderFlush.dwordOffset == 479 && staged.samplerInvalidate.dwordOffset == 485);
	assert(staged.secondRenderFlush.dwordOffset == 913 && staged.readbackInvalidate.dwordOffset == 919);
	assert(staged.readbackFlush.dwordOffset == 1142 && staged.terminalDisable.dwordOffset == 1154);
	const size_t primitives[] = {250, 469, 694, 903, 1135};
	for (size_t i = 0; i < staged.count; ++i) {
		Analyzer::Analysis op = {};
		assert(staged.GetOperation(i, op) && op.IsSingleTypedDraw());
		assert(op.drawState.sourceLocations.primitivePacket.dwordOffset == primitives[i]);
		assert(op.rectangleClear.valid == (i == 0 || i == 2));
		assert(op.drawState.singleDirectDraw == (i == 1 || i == 3));
		assert(op.rectangleCopy.valid == (i == 4));
	}
	assert(staged.operations[3].dynamicState.references[Analyzer::DrawDynamicPolicy::kScissor]
		.location.dwordOffset == 395);
	const auto& pixel = staged.operations[4].renderStages.pixel;
	assert(pixel.bindingTablePointerKnown && pixel.samplerPointerKnown
		&& pixel.bindingTableEntryCount == 2 && pixel.samplerPrefetchCount == 1);
	auto reject = [&]() {
		assert(analyze() != Analyzer::Success);
		assert(staged.count == 0 && !staged.twoPassReadback && !staged.terminalDisable.valid);
		memcpy(words, kN100Rm001V62TwoPassBatch, sizeof(kN100Rm001V62TwoPassBatch));
	};
	for (size_t site : {size_t(479), size_t(485), size_t(913), size_t(919),
		size_t(1142), size_t(1148), size_t(1154)}) {
		memset(words + site, 0, 6 * sizeof(uint32_t));
		reject();
	}
	// The scene's dependency cannot authorize sampling the presentation target.
	memcpy(words + 913, kN100Rm001V62TwoPassBatch + 919, 6 * sizeof(uint32_t));
	memcpy(words + 919, kN100Rm001V62TwoPassBatch + 913, 6 * sizeof(uint32_t));
	reject();
	words[1142] &= ~UINT32_C(0x200);
	reject();
	words[915] += 8;
	reject();
	// Rebinding the same dynamic state base ends scissor provenance.
	const size_t sba = 13;
	assert(words[sba] == 0x61010014);
	memmove(words + 479 + 22, words + 479, view.byteCount - 479 * sizeof(uint32_t));
	memcpy(words + 479, kN100Rm001V62TwoPassBatch + sba, 22 * sizeof(uint32_t));
	view.byteCount += 22 * sizeof(uint32_t);
	reject();
	assert(report.result == Analyzer::IncompleteState && report.dwordOffset == 903 + 22);
	view.byteCount = sizeof(kN100Rm001V62TwoPassBatch);
	// The readback synchronization prefix commits this shape to a fifth draw.
	memset(words + 1135, 0, 7 * sizeof(uint32_t));
	reject();
	return 0;
}
