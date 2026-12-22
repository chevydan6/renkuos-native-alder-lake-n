// SPDX-License-Identifier: MIT
static IntelN100Gen12RenderStreamAnalyzer::Result
RenderQueueAnalyzeStagedFallbacks(IntelN100SubmissionArena& arena,
	uint64 lease, const IntelN100SubmissionArena::ChainEntry& entry,
	IntelN100Gen12RenderStreamAnalyzer::Workspace& workspace,
	IntelN100Gen12RenderStreamAnalyzer::Analysis& analysis,
	IntelN100Gen12RenderStreamAnalyzer::Report& analysisReport,
	IntelN100Gen12RenderStreamAnalyzer::Result analyzed,
	uint64 scratchAddress,
	IntelN100Gen12RenderStreamAnalyzer::StagedDrawAnalysis& staged,
	bool depthCandidate)
{
	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
	if (analyzed != Analyzer::UnsupportedPacket)
		return analyzed;
	const unsigned modeCount = (depthCandidate ? 4u : 3u)
		+ Analyzer::StagedDrawAnalysis::kMaxAdditionalSceneDraws;
	for (unsigned mode = 0; mode < modeCount + (depthCandidate ? 0u : 1u); ++mode) {
		Analyzer::Report stagedReport = {};
		const bool twoPass = mode >= 2;
		const bool sceneDepthClear = depthCandidate && mode >= 3;
		const bool dualColorTargets = mode == modeCount;
		const uint8_t additionalSceneDraws = mode < 3 || dualColorTargets ? 0
			: mode - (depthCandidate ? 3 : 2);
		const Analyzer::Result stagedResult = arena.AnalyzeRenderStream(lease,
			&entry, 1, workspace, analysis, &stagedReport,
			Analyzer::RenderStageState::kBtpAlignment32Byte, scratchAddress,
			&staged, mode == 1, twoPass, additionalSceneDraws,
			sceneDepthClear, dualColorTargets);
		if (stagedResult == Analyzer::Success
			|| stagedReport.dwordOffset > analysisReport.dwordOffset) {
			analyzed = stagedResult;
			analysisReport = stagedReport;
		}
		if (stagedResult == Analyzer::Success)
			return stagedResult;
		// The remaining depth layouts vary only in scene draw count.
		// None can change the transition after the first rectangle.
		if (sceneDepthClear && analysisReport.depthRebind)
			return analyzed;
	}
	// This exact two-copy sequence is considered only after all prior modes,
	// and never when the first packet identified a depth candidate.
	if (analyzed != Analyzer::Success && !depthCandidate) {
		Analyzer::Report pairedReport = {};
		const Analyzer::Result pairedResult = arena.AnalyzeRenderStream(lease,
			&entry, 1, workspace, analysis, &pairedReport,
			Analyzer::RenderStageState::kBtpAlignment32Byte, scratchAddress,
			&staged, false, false, 0, false, false, true);
		if (pairedResult == Analyzer::Success
			|| pairedReport.dwordOffset > analysisReport.dwordOffset) {
			analyzed = pairedResult;
			analysisReport = pairedReport;
		}
	}
	return analyzed;
}


// Analyze the ticket once before trying the existing staged layouts.
// The caller handles the separate transfer grammar on failure.
static IntelN100Gen12RenderStreamAnalyzer::Result
RenderQueueAnalyzeDrawStream(IntelN100SubmissionArena& arena, uint64 lease,
	const IntelN100SubmissionArena::ChainEntry& entry,
	IntelN100Gen12RenderStreamAnalyzer::Workspace& workspace,
	IntelN100Gen12RenderStreamAnalyzer::Analysis& analysis,
	IntelN100Gen12RenderStreamAnalyzer::Report& report, uint64 scratch,
	IntelN100Gen12RenderStreamAnalyzer::StagedDrawAnalysis& staged)
{
	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
	const auto result = arena.AnalyzeRenderStream(lease, &entry, 1, workspace,
		analysis, &report, Analyzer::RenderStageState::kBtpAlignment32Byte, scratch);
	// A staged layout may reach a later primitive before failing. Keep its
	// diagnostic without losing the ordinary parser's copy transition.
	const bool repeated = result == Analyzer::UnsupportedPacket && report.repeatedRectangleCopy;
	const auto stagedResult = RenderQueueAnalyzeStagedFallbacks(arena, lease, entry,
		workspace, analysis, report, result, scratch, staged,
		report.packet == UINT32_C(0x784e0002));
	if (repeated && stagedResult != Analyzer::Success)
		report.repeatedRectangleCopy = true;
	return stagedResult;
}


// The legacy draw size limit also permits short multi-copy uploads. Keep
// the separate-scratch and zero-offset requirements of a linear primary.
// This only selects a second parse of the same leased arena ticket.
static inline bool
RenderQueueShortTransferCandidate(const IntelN100Gen12RenderStreamAnalyzer::Report& report,
	const IntelN100ClientVm::ClientRange& command, uint64 scratchHandle, uint64 scratchAddress)
{
	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
	return (report.result == Analyzer::UnsupportedPacket || report.result == Analyzer::IncompleteState)
		&& !report.depthRebind
		&& report.repeatedRectangleCopy && command.offset == 0
		&& scratchHandle != 0 && scratchHandle != command.handle && scratchAddress != 0;
}
