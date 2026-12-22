// SPDX-License-Identifier: MIT
// Offline V71 frame-zero command shape. The fixture and provenance are in
// fixtures/n100_v71; this test intentionally does not fabricate BO contents.
#include <IntelN100Gen12OwnerSnapshot.h>
#include <IntelN100Gen12RenderStreamAnalyzer.h>

#include <assert.h>
#include <stdint.h>
#include <fstream>
#include <vector>

using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
using Snapshot = IntelN100Gen12OwnerSnapshot;

struct BoundRange {
	uint64_t address;
	size_t bytes;
};

static bool
Mapped(void* context, uint64_t address, size_t bytes)
{
	const auto& ranges = *static_cast<const std::vector<BoundRange>*>(context);
	for (const auto& range : ranges) {
		if (address >= range.address && address - range.address <= range.bytes
			&& bytes <= range.bytes - size_t(address - range.address))
			return true;
	}
	return false;
}

int
main(int argc, char** argv)
{
	assert(argc == 3);
	std::ifstream bindings(argv[2]);
	assert(bindings.good());
	std::vector<BoundRange> ranges;
	unsigned handle;
	uint64_t address;
	size_t bytes;
	while (bindings >> std::dec >> handle >> std::hex >> address
		>> std::dec >> bytes)
		ranges.push_back({address, bytes});
	assert(bindings.eof() && ranges.size() == 24);

	std::ifstream input(argv[1], std::ios::binary);
	assert(input.good());
	std::vector<uint32_t> words;
	uint32_t word;
	while (input.read(reinterpret_cast<char*>(&word), sizeof(word)))
		words.push_back(word);
	assert(input.eof() && words.size() == 940 && words.back() == 0x05000000);

	const Analyzer::BatchView batch = {
		UINT64_C(0xeffeffff3000), words.data(), words.size() * sizeof(uint32_t)
	};
	Analyzer::Workspace workspace;
	Analyzer::StagedDrawAnalysis staged = {};
	Analyzer::Report report = {};
	assert(Analyzer::AnalyzeStagedTwoPassDraw(batch, Mapped, &ranges,
		workspace, staged, &report,
		Analyzer::RenderStageState::kBtpAlignment32Byte, NULL, NULL,
		UINT64_C(0xeffeffffe100)) == Analyzer::Success);
	assert(staged.count == 4 && staged.twoPass && !staged.twoPassReadback);
	assert(!staged.textured && staged.scratchWrites.count == 5);
	assert(Snapshot::ValidateTwoPassFetchRangeShape(staged));
	assert(Snapshot::ValidateTwoPassSbaShape(staged));
	assert(Snapshot::ValidateTwoPassSynchronizationOrder(staged,
		words.size() * sizeof(uint32_t)));
	assert(!staged.cpsPointer.valid && !staged.cpsSync.valid);
	const size_t fetchCounts[] = {2, 1, 2, 0};
	const uint32_t tableEntries[] = {1, 1, 1, 3};
	for (size_t i = 0; i < staged.count; ++i) {
		const auto& op = staged.operations[i];
		assert(op.rectangleClear == (i == 0 || i == 2));
		assert(op.renderStages.vertex.enabled == (i == 1 || i == 3));
		assert(op.fetchRangeCount == fetchCounts[i]);
		assert(op.renderStages.pixel.bindingTableEntryCount == tableEntries[i]);
		assert(!op.pushConstants[0].valid && !op.pushConstants[1].valid);
		assert((op.stateBaseAddress.knownBaseMask
			& Analyzer::StateBaseAddressState::kDynamicStateBase) != 0);
		assert((op.stateBaseAddress.knownSizeMask
			& Analyzer::StateBaseAddressState::kDynamicStateSize) != 0);
		const uint64_t base = op.stateBaseAddress.values.dynamicState.address;
		const uint64_t extent = uint64_t(
			op.stateBaseAddress.values.dynamicStateSizeUnits) * 4096;
		for (size_t kind = 0; kind < Analyzer::DrawDynamicPolicy::kCount; ++kind) {
			const auto& ref = op.dynamicState.references[kind];
			if (!ref.location.valid)
				continue;
			const auto spec = Analyzer::DrawDynamicPolicy::Describe(
				(Analyzer::DrawDynamicPolicy::Kind)kind);
			assert(ref.address >= base && ref.address - base <= extent);
			assert(spec.bytes <= extent - (ref.address - base));
			for (size_t previousOp = 0; previousOp <= i; ++previousOp) {
				for (size_t previousKind = 0;
					previousKind < Analyzer::DrawDynamicPolicy::kCount; ++previousKind) {
					if (previousOp == i && previousKind >= kind)
						break;
					const auto& previous = staged.operations[previousOp]
						.dynamicState.references[previousKind];
					if (!previous.location.valid)
						continue;
					const auto prior = Analyzer::DrawDynamicPolicy::Describe(
						(Analyzer::DrawDynamicPolicy::Kind)previousKind);
					const bool overlaps = ref.address < previous.address + prior.bytes
						&& previous.address < ref.address + spec.bytes;
					assert(!overlaps || (kind == previousKind
						&& ref.address == previous.address && spec.bytes == prior.bytes));
				}
			}
		}
	}
	// An additional opaque scene draw retains the preceding draw's state.
	// Construct this host-only sequence from the V71 frame-zero commands.
	const auto first = staged.operations[staged.TriangleIndex()].sourceLocations.primitivePacket;
	const size_t end = first.dwordOffset + IntelN100Gen12PrimitiveDecoder::kDwordCount;
	const std::vector<uint32_t> extra(words.begin() + first.dwordOffset, words.begin() + end);
	words.insert(words.begin() + end, extra.begin(), extra.end());
	const Analyzer::BatchView multi = {batch.sourceGpuAddress, words.data(), words.size() * 4};
	assert(Analyzer::AnalyzeStagedTwoPassDraw(multi, Mapped, &ranges, workspace, staged,
		&report, Analyzer::RenderStageState::kBtpAlignment32Byte, NULL, NULL,
		UINT64_C(0xeffeffffe100), 1) == Analyzer::Success);
	assert(staged.count == 5 && !staged.twoPassReadback && staged.additionalSceneDraws == 1);
	const auto& following = staged.operations[staged.LastSceneDrawIndex()];
	assert(following.sourceLocations.primitivePacket.dwordOffset == end);
	assert(following.fetchRangeCount == staged.operations[staged.TriangleIndex()].fetchRangeCount);
	assert(Snapshot::ValidateTwoPassSynchronizationOrder(staged, multi.byteCount));
	const auto blend = staged.operations[staged.TriangleIndex()]
		.dynamicState.references[Analyzer::DrawDynamicPolicy::kBlend];
	const uint32_t updatedBlend[] = {
		Analyzer::DrawDynamicPolicy::Describe(Analyzer::DrawDynamicPolicy::kBlend).packet,
		words[blend.location.dwordOffset]
	};
	words.insert(words.begin() + end, updatedBlend, updatedBlend + 2);
	const Analyzer::BatchView updated = {batch.sourceGpuAddress, words.data(), words.size() * 4};
	assert(Analyzer::AnalyzeStagedTwoPassDraw(updated, Mapped, &ranges, workspace, staged,
		&report, Analyzer::RenderStageState::kBtpAlignment32Byte, NULL, NULL,
		UINT64_C(0xeffeffffe100), 1) == Analyzer::Success);
	const auto& capturedBlend = staged.operations[staged.LastSceneDrawIndex()]
		.dynamicState.references[Analyzer::DrawDynamicPolicy::kBlend];
	assert(capturedBlend.address == blend.address && capturedBlend.location.dwordOffset == end + 1);
	return 0;
}
