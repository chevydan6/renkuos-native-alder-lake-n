// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include <IntelN100Gen12RenderStreamAnalyzer.h>
#include <IntelN100Gen12OwnerSnapshot.h>

#include "intel_n100_rm001_r8_two_pass_fixture.h"

using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
using Snapshot = IntelN100Gen12OwnerSnapshot;

static bool
AllowCapturedRanges(void*, uint64_t, size_t)
{
	return true;
}

static void
TestCapturedSourceAlphaBlendDoesNotPublishStagedProof()
{
    uint32_t words[kN100Rm001R8TwoPassBatchDwords];
    memcpy(words, kN100Rm001R8TwoPassBatch, sizeof(words));
    const Analyzer::BatchView view = {
        UINT64_C(0x0000ffffffea3000), words, sizeof(words)};
    Analyzer::Workspace workspace = {};
    Analyzer::StagedDrawAnalysis staged = {};
    Analyzer::Report report = {};
    const auto analyze = [&]() {
        return Analyzer::AnalyzeStagedTwoPassDraw(view, AllowCapturedRanges, NULL,
            workspace, staged, &report,
            Analyzer::RenderStageState::kBtpAlignment32Byte, NULL, NULL,
            UINT64_C(0x0000fffffffb0000));
    };
    assert(analyze() == Analyzer::Success && staged.count == 4);
    unsigned tested = 0;
    for (size_t i = 0; i + 1 < kN100Rm001R8TwoPassBatchDwords; ++i) {
        if (words[i] != UINT32_C(0x784d0000))
            continue;
        const uint32_t original = words[i + 1];
        // Physical blend-r2 PS_BLEND state; ordinary production admission
        // must stay closed until its source-alpha state proof is integrated.
        words[i + 1] = UINT32_C(0x6198e680);
        assert(analyze() == Analyzer::UnsupportedPacket);
        assert(report.packet == UINT32_C(0x784d0000)
            && report.dwordOffset == i);
        assert(staged.count == 0 && !staged.twoPass);
        words[i + 1] = original;
        ++tested;
    }
    assert(tested == 4);
    assert(analyze() == Analyzer::Success && staged.count == 4);
}

int
main()
{
	TestCapturedSourceAlphaBlendDoesNotPublishStagedProof();
	const uint64_t scratchAddress = UINT64_C(0x0000fffffffb0000);
	const Analyzer::BatchView view = {
		UINT64_C(0x0000ffffffea3000), kN100Rm001R8TwoPassBatch,
		sizeof(kN100Rm001R8TwoPassBatch)};
	Analyzer::Workspace workspace = {};
	Analyzer::StagedDrawAnalysis staged = {};
	Analyzer::Report report = {};
	assert(kN100Rm001R8TwoPassBatchDwords == 960);
	assert(Analyzer::AnalyzeStagedTwoPassDraw(view, AllowCapturedRanges, NULL,
		workspace, staged, &report,
		Analyzer::RenderStageState::kBtpAlignment32Byte, NULL, NULL,
		scratchAddress) == Analyzer::Success);
	assert(staged.twoPass && staged.count == 4);
	assert(Snapshot::ValidateTwoPassSynchronizationOrder(staged, view.byteCount));
	assert(staged.scratchWrites.address == scratchAddress
		&& staged.scratchWrites.count == 5);
	assert(staged.clearFlush.dwordOffset == 287);
	assert(staged.renderFlush.dwordOffset == 504);
	assert(staged.samplerInvalidate.dwordOffset == 510);
	assert(staged.secondClearFlush.dwordOffset == 756);
	assert(staged.secondRenderFlush.dwordOffset == 940);
	assert(staged.terminalDisable.dwordOffset == 952);
	// The latest physical stall report places ACTHD at dword 510. Keep both
	// captured PIPE_CONTROL packets around that boundary visible to the replay.
	assert(kN100Rm001R8TwoPassBatch[504] == UINT32_C(0x7a000204));
	assert(kN100Rm001R8TwoPassBatch[505] == UINT32_C(0x00105002));
	assert(kN100Rm001R8TwoPassBatch[510] == UINT32_C(0x7a000004));
	assert(kN100Rm001R8TwoPassBatch[511] == UINT32_C(0x00000408));

	for (size_t i = 0; i < staged.count; ++i) {
		const auto& operation = staged.operations[i];
		assert(operation.rectangleClear == (i == 0 || i == 2));
		assert(operation.singleDirectDraw == (i == 1 || i == 3));
	}
	const auto& presentationDraw = staged.operations[3];
	assert(presentationDraw.fetchRangeCount == 0);
	assert(Snapshot::ValidateTwoPassFetchRangeShape(staged));
	assert(Snapshot::ValidateTwoPassSbaShape(staged));
	auto mismatchedSbaLocation = staged;
	++mismatchedSbaLocation.operations[1].sourceLocations.sbaSurface.dwordOffset;
	assert(!Snapshot::ValidateTwoPassSbaShape(mismatchedSbaLocation));
	auto mismatchedSbaBase = staged;
	mismatchedSbaBase.operations[2].stateBaseAddress.values.surfaceState.address
		+= UINT64_C(0x1000);
	assert(!Snapshot::ValidateTwoPassSbaShape(mismatchedSbaBase));
	auto overlappingSources = staged;
	bool madeOverlap = false;
	for (size_t operation = 0; operation < overlappingSources.count && !madeOverlap;
		++operation) {
		for (size_t kind = 0; kind < Snapshot::DrawDynamicPolicy::kCount && !madeOverlap;
			++kind) {
			const auto& dynamic = overlappingSources.operations[operation]
				.dynamicState.references[kind];
			if (!dynamic.location.valid)
				continue;
			for (size_t other = 0; other < overlappingSources.count && !madeOverlap; ++other) {
				for (size_t stage = 0; stage < 2 && !madeOverlap; ++stage) {
					auto& push = overlappingSources.operations[other].pushConstants[stage];
					if (!push.valid)
						continue;
					for (size_t slot = 0; slot < Analyzer::PushConstantPolicy::kSlotCount;
						++slot) {
						auto& range = push.packet.ranges[slot];
						if (range.bytes != 0) {
							range.address = dynamic.address;
							madeOverlap = true;
							break;
						}
					}
				}
			}
		}
	}
	assert(madeOverlap);
	Snapshot::StagedDrawPlan emptyPlan = {};
	assert(Snapshot::ValidateTwoPassIndirectSourceDisjoint(staged, emptyPlan));
	assert(!Snapshot::ValidateTwoPassIndirectSourceDisjoint(overlappingSources,
		emptyPlan));
	auto missingSceneFetch = staged;
	missingSceneFetch.operations[1].fetchRangeCount = 0;
	assert(!Snapshot::ValidateTwoPassFetchRangeShape(missingSceneFetch));
	auto fetchedPresentation = staged;
	fetchedPresentation.operations[3].fetchRangeCount = 1;
	assert(!Snapshot::ValidateTwoPassFetchRangeShape(fetchedPresentation));
	auto invalidFirstOperation = staged;
	invalidFirstOperation.operations[0].captured = false;
	assert(!Snapshot::ValidateTwoPassFetchRangeShape(invalidFirstOperation));
	auto invalidSecondPass = staged;
	invalidSecondPass.operations[2].captured = false;
	assert(!Snapshot::ValidateTwoPassFetchRangeShape(invalidSecondPass));
	auto reorderedSynchronization = staged;
	reorderedSynchronization.samplerInvalidate = staged.secondClearFlush;
	reorderedSynchronization.secondClearFlush = staged.samplerInvalidate;
	assert(!Snapshot::ValidateTwoPassSynchronizationOrder(reorderedSynchronization,
		view.byteCount));
	assert(presentationDraw.renderStages.pixel.bindingTablePointerKnown);
	assert(presentationDraw.renderStages.pixel.bindingTablePointerOffset == 0x80);
	assert(presentationDraw.renderStages.pixel.samplerPointerKnown);
	assert(presentationDraw.renderStages.pixel.samplerStatePointerOffset == 0x4a0);
	return 0;
}
