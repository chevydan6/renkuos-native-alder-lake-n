// SPDX-License-Identifier: MIT
// Replays only the exact command bytes retained by the V77 physical ANV dump.
// This exercises the production staged-batch analyzer and its fetch-range
// callback. ANV also logged decoded descriptor bytes. This test consumes only
// the command stream. The physical kernel log omits the staged owner tuples.
#include <assert.h>
#include <stdint.h>
#include <fstream>
#include <iterator>
#include <string.h>
#include <vector>

#include <IntelN100Gen12RenderStreamAnalyzer.h>

using Analyzer = IntelN100Gen12RenderStreamAnalyzer;

struct CallbackTrace {
	size_t calls;
	size_t bytes;
};

static bool
RecordFetchRange(void* opaque, uint64_t, size_t bytes)
{
	CallbackTrace& trace = *(CallbackTrace*)opaque;
	++trace.calls;
	trace.bytes += bytes;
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
	std::vector<char> bytes((std::istreambuf_iterator<char>(input)),
		std::istreambuf_iterator<char>());
	if (bytes.size() != 3760 || bytes.size() % sizeof(uint32_t) != 0)
		return 4;
	std::vector<uint32_t> words(bytes.size() / sizeof(uint32_t));
	memcpy(words.data(), bytes.data(), bytes.size());

	// V77 logged batch handle 30 at this GPU address with an 8192-byte allocation.
	Analyzer::BatchView view = {UINT64_C(0xeffeffff1000), words.data(), bytes.size()};
	Analyzer::Workspace workspace;
	Analyzer::StagedDrawAnalysis staged = {};
	Analyzer::Report report = {};
	CallbackTrace callbacks = {};
	const auto result = Analyzer::AnalyzeStagedTwoPassDraw(view, RecordFetchRange,
		&callbacks, workspace, staged, &report,
		Analyzer::RenderStageState::kBtpAlignment32Byte, NULL, NULL,
		UINT64_C(0xeffeffffe100));
	assert(result == Analyzer::Success);
	assert(staged.twoPass && !staged.twoPassReadback && staged.count == 4);

	const size_t primitiveDwords[] = {250, 474, 699, 910};
	const bool rectangleClear[] = {true, false, true, false};
	const bool vertexEnabled[] = {false, true, false, true};
	const size_t fetchCounts[] = {2, 1, 2, 0};
	size_t expectedCallbacks = 0;
	for (size_t i = 0; i < staged.count; ++i) {
		Analyzer::Analysis operation = {};
		assert(staged.GetOperation(i, operation));
		assert(operation.drawCount == 1);
		assert(operation.drawState.rectangleClear == rectangleClear[i]);
		assert(operation.drawState.renderStages.vertex.enabled == vertexEnabled[i]);
		assert(operation.fetchRangeCount == fetchCounts[i]);
		assert(operation.drawState.sourceLocations.primitivePacket.dwordOffset
			== primitiveDwords[i]);
		assert(!operation.drawState.pushConstants[0].valid);
		assert(!operation.drawState.pushConstants[1].valid);
		expectedCallbacks += fetchCounts[i];
	}
	assert(callbacks.calls == 21 && callbacks.calls > expectedCallbacks);
	assert(callbacks.bytes == 752);
	assert(callbacks.bytes != 0);
	return 0;
}
