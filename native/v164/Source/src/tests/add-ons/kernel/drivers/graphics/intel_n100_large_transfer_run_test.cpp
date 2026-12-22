// SPDX-License-Identifier: MIT
// The decoded AH primary is supplied on stdin. The pool is modeled.
// Exercise parser ordering and bounds independently of image validation.
#include <assert.h>
#include <stdio.h>
#include <vector>

#include "IntelN100Gen12RenderStreamAnalyzer.h"

using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
using Words = std::vector<uint32_t>;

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


int
main()
{
	Words words(895112 / sizeof(uint32_t));
	assert(fread(words.data(), sizeof(uint32_t), words.size(), stdin) == words.size());
	assert(getchar() == EOF && !ferror(stdin));
	const size_t limit = Analyzer::kMaxTransfers;
	std::vector<Analyzer::Transfer> records(limit);
	static Analyzer::Workspace workspace;
	Analyzer::Report report = {};
	Analyzer::TransferRun run = {records.data(), limit, 0, {}};
	auto parse = [&](const Words& stream, size_t capacity, size_t deny = 0) {
		Pool pool = {0, deny};
		run.capacity = capacity;
		auto result = Analyzer::AnalyzeTransfers({UINT64_C(0xeffeffe90000),
			stream.data(), stream.size() * sizeof(uint32_t)}, InPool, &pool,
			workspace, run, &report, Analyzer::RenderStageState::kBtpAlignment32Byte,
			UINT64_C(0xeffeffffe100));
		if (result == Analyzer::Success) {
			assert(run.count <= capacity && run.terminalDisable.valid);
			for (size_t i = 0; i < run.count; i++) {
				const auto& op = records[i];
				const auto& prim = op.draw.sourceLocations.primitivePacket;
				assert(op.fetchSync.valid && op.renderFlush.valid && op.invalidate.valid);
				assert(prim.valid && op.fetchSync.dwordOffset + 6 == prim.dwordOffset);
				assert(op.renderFlush.dwordOffset == prim.dwordOffset + 7);
				assert(op.invalidate.dwordOffset == op.renderFlush.dwordOffset + 6);
				assert(!i || records[i - 1].invalidate.dwordOffset < op.fetchSync.dwordOffset);
			}
		} else
			assert(!run.count && !run.terminalDisable.valid);
		return result;
	};
	assert(parse(words, 976) == Analyzer::Success);
	assert(run.count == 976 && report.packetCount == 51783);
	assert(run.terminalDisable.dwordOffset == 223771);
	std::vector<size_t> ends;
	for (size_t i = 0; i < run.count; ++i)
		ends.push_back(records[i].invalidate.dwordOffset + 6);
	assert(parse(words, 975) == Analyzer::CapacityExceeded);
	assert(parse(words, limit, 4880) == Analyzer::OwnerRejected);

	// Remove or repeat complete interior operations. Keep the original
	// setup, terminal flush and disable, including their scratch writes.
	for (size_t count : {128, 129, 512, 1024, 1025}) {
		Words changed(words.begin(), words.begin() + ends[0]);
		if (count > 976)
			changed.insert(changed.end(), words.begin() + ends[0],
				words.begin() + ends[count - 976]);
		changed.insert(changed.end(), words.begin() + ends[count < 976 ? 976 - count : 0],
			words.end());
		assert(changed.size() <= Analyzer::kMaxDwords);
		if (count > limit)
			assert(parse(changed, limit) == Analyzer::CapacityExceeded);
		else
			assert(parse(changed, limit) == Analyzer::Success && run.count == count);
	}
	words[ends[975] - 5] = 0;
	assert(parse(words, limit) != Analyzer::Success);
	puts("PASS ordered transfers, capacity, late owner denial and final flush corruption");
}
