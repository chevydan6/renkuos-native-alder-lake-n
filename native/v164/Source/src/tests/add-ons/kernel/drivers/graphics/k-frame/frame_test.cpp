// SPDX-License-Identifier: MIT
#include "IntelN100Gen12FrameHistory.h"

#include <assert.h>
#include <stdio.h>
#include <vector>

using History = IntelN100Gen12FrameHistory;
using Run = History::Run;
using Batch = std::vector<uint32_t>;
static const uint64_t scratch = 0xeffeffffe100ull;
static Run::Record records[Run::MaxRecords];

static bool
Parse(const Batch& batch, History::Result& result, size_t capacity = Run::MaxRecords)
{
	return History::Parse(batch.data(), batch.size(), scratch, records, capacity, result);
}

static void
Reject(const Batch& batch)
{
	History::Result result = {};
	result.indexedCount = 99;
	assert(!Parse(batch, result));
	assert(!result.indexedCount && !result.indexedBegin && !result.passes[0].depthClear);
}

int
main(int argc, char** argv)
{
	assert(argc == 2);
	FILE* f = fopen(argv[1], "rb");
	Batch w(24046);
	assert(f && fread(w.data(), 4, w.size(), f) == w.size());
	assert(fgetc(f) == EOF && !ferror(f));
	fclose(f);

	History::Result result;
	assert(Parse(w, result));
	auto a = result.passes[0], b = result.passes[1];
	assert(a.depthSetup == 211 && a.depthClear == 241 && a.rebind == 248);
	assert(a.attachments.clearFlush == 278 && b.attachments.clearFlush == 938);
	assert(a.attachments.clearFlush > a.rebind && b.attachments.clearFlush < b.rebind);
	assert(a.colorSetup == 463 && a.colorClear == 493 && result.nullRestore == 500);
	assert(result.nonIndexed == 715 && b.depthSetup == 901 && b.depthClear == 931);
	assert(b.colorSetup == 1117 && b.colorClear == 1147 && b.rebind == 1154);
	assert(result.indexBuffer == 1350 && result.indexedBegin == 1361);
	assert(result.indexedEnd == 24021 && result.indexedCount == 596);
	assert(records[0].drawWord == 1393 && records[595].drawWord == 24011);
	assert(records[595].psTable == records[1].psTable);
	printf("PASS K clears %zu/%zu/%zu/%zu nonindexed %zu indexed [%zu,%zu) draws %zu\n",
		a.depthClear, a.colorClear, b.depthClear, b.colorClear, result.nonIndexed,
		result.indexedBegin, result.indexedEnd, result.indexedCount);

	// A join can align the next complete state packet in either clear.
	for (size_t site : {79, 93, 125, 169, 191, 209, 341, 345, 359, 393}) {
		Batch joined = w;
		joined.insert(joined.begin() + site, 0);
		History::Result parsed;
		assert(Parse(joined, parsed));
		assert(parsed.passes[0].depthSetup == a.depthSetup + (site < a.depthSetup));
		assert(parsed.passes[0].colorSetup == a.colorSetup + 1);
		assert(parsed.passes[1].attachments.clearFlush == b.attachments.clearFlush + 1);
		assert(parsed.indexedCount == result.indexedCount);
		assert(records[595].drawWord == 24012);
		for (unsigned bit = 0; bit < 32; ++bit) {
			joined[site] = 1u << bit;
			Reject(joined);
		}
		joined[site] = 0;
		joined.insert(joined.begin() + site, 0);
		Reject(joined);
	}
	for (size_t site : {116, 130, 344, 346}) {
		Batch misplaced = w;
		misplaced.insert(misplaced.begin() + site, 0);
		Reject(misplaced);
	}
	assert(Parse(w, result));

	// One inert alignment word may separate a complete depth setup from
	// its scratch write. Both clear dependencies must follow their
	// original packets when the second depth clear moves by one word.
	const size_t firstSync = a.depthSetup + History::Rebind::State::kSetupDwords;
	Batch first = w;
	first.insert(first.begin() + firstSync, 0);
	History::Result firstAligned;
	assert(Parse(first, firstAligned));
	assert(firstAligned.passes[0].attachments.clearFlush == a.attachments.clearFlush + 1);
	assert(firstAligned.passes[1].attachments.clearFlush == b.attachments.clearFlush + 1);
	assert(firstAligned.indexedCount == result.indexedCount);

	const size_t sync = b.depthSetup + History::Rebind::State::kSetupDwords;
	Batch aligned = w;
	aligned.insert(aligned.begin() + sync, 0);
	History::Result padded;
	assert(Parse(aligned, padded));
	assert(padded.passes[0].attachments.clearFlush == a.attachments.clearFlush);
	assert(padded.passes[1].depthClear == b.depthClear + 1);
	assert(padded.passes[1].attachments.clearFlush == b.attachments.clearFlush + 1);
	assert(padded.indexedCount == result.indexedCount);
	for (unsigned bit = 0; bit < 32; ++bit) {
		aligned[sync] = 1u << bit;
		Reject(aligned);
	}
	aligned[sync] = 0;
	aligned[sync + 3] ^= 8;
	Reject(aligned);
	aligned[sync + 3] ^= 8;
	aligned.insert(aligned.begin() + sync, 0);
	Reject(aligned);

	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
	assert(Analyzer::ValidateFixedFunctionPacket(nullptr, 0, false) == Analyzer::InvalidArgument);
	for (size_t site : {156, 160, 164, 193, 622, 657, 661, 682}) {
		const size_t len = 2 + (w[site] & 255);
		const bool rectangle = site < 241;
		auto packet = [&](size_t count, bool clear) {
			return Analyzer::ValidateFixedFunctionPacket(w.data() + site, count, clear);
		};
		assert(packet(len, rectangle) == Analyzer::Success);
		assert(packet(len, !rectangle) != Analyzer::Success);
		assert(packet(len + 1, rectangle) != Analyzer::Success);
		for (size_t n = 0; n < len; ++n)
			assert(packet(n, rectangle) != Analyzer::Success);
	}
	// Pixel inputs are stage-specific. Ordinary draws still do not
	// consume source W/Z or permit kill through their general decoder.
	for (size_t site : {189, 441, 620, 879, 1095, 1276}) {
		assert((Analyzer::ValidateFixedFunctionPacket(w.data() + site, 2, false)
			== Analyzer::Success) == (site != 620 && site != 1276));
		for (unsigned bit = 0; bit < 32; ++bit) {
			w[site + 1] ^= 1u << bit;
			Reject(w);
			w[site + 1] ^= 1u << bit;
		}
	}
	for (size_t site : {95, 347, 672, 785, 1001, 1334}) {
		for (unsigned bit = 0; bit < 128; ++bit) {
			w[site + bit / 32] ^= 1u << (bit % 32);
			Reject(w);
			w[site + bit / 32] ^= 1u << (bit % 32);
		}
	}
	// Unsupported clip modes, raster settings, stream output, tessellation,
	// WM overrides, primitive replication, blend controls and constants.
	for (size_t word : {126, 142, 157, 162, 168, 176, 194, 200, 344, 623, 627,
			643, 658, 663, 684, 689, 691, 706, 1283, 1305, 1325, 1346, 1356, 1358}) {
		const uint32_t saved = w[word];
		w[word] = UINT32_MAX;
		Reject(w);
		w[word] = saved;
	}
	puts("PASS fixed packet boundaries, 192 PS_EXTRA and 768 WM_DEPTH_STENCIL changes");
	size_t bytes = 1, used = 1;
	assert(Analyzer::DecodeVertexAllocation(nullptr, 12, bytes, used) == Analyzer::InvalidArgument);
	assert(!bytes && !used);
	for (size_t site : {81, 329, 536, 771, 983, 1195}) {
		for (size_t n = 0; n < 12; ++n) {
			assert(Analyzer::DecodeVertexAllocation(w.data() + site, n, bytes, used)
				== Analyzer::MalformedPacket);
			assert(!bytes && !used);
		}
		assert(Analyzer::DecodeVertexAllocation(w.data() + site, 12, bytes, used)
			== Analyzer::Success && bytes == 64 && used == 12);
		for (unsigned bit = 0; bit < 384; ++bit) {
			w[site + bit / 32] ^= 1u << (bit % 32);
			// Only a 128-byte VS entry still fits at this count.
			const bool legal = bit == 32;
			assert((Analyzer::DecodeVertexAllocation(w.data() + site, 12, bytes, used)
				== Analyzer::Success) == legal);
			assert(bytes == (legal ? 128 : 0) && used == (legal ? 12 : 0));
			assert(Parse(w, result) == legal);
			w[site + bit / 32] ^= 1u << (bit % 32);
		}
	}
	for (size_t site : {107, 359, 561, 797, 1013, 1217}) {
		w[site + 7] ^= 1; // active shader for a clear, or absent shader for geometry
		Reject(w);
		w[site + 7] ^= 1;
	}
	// A three-unit window needs 96 bytes. A larger allocation in the
	// previous stage must not authorize it in the next stage.
	for (size_t word : {567, 569, 1248}) {
		const size_t allocation = word < 600 ? 536 : 1195;
		const uint32_t old = w[word];
		if (word == 567)
			w[word] |= 2u << 11;
		else if (word == 569)
			w[word] |= 3u << 16;
		else
			w[word] += 1u << 11;
		Reject(w);
		w[330] |= 1;
		Reject(w);
		w[330] ^= 1;
		w[allocation + 1] |= 1;
		assert(Parse(w, result));
		w[allocation + 1] ^= 1;
		w[word] = old;
	}
	assert(Parse(w, result));
	puts("PASS six URB groups, 2304 bit changes, stage resets and 64/128-byte window checks");
	History::Result check;
	const size_t firstDraw = records[0].drawWord;
	assert(!Parse(w, check, 595));
	assert(!History::Parse(w.data(), w.size(), scratch + 8, records, 596, check));
	assert(!History::Parse(w.data(), SIZE_MAX, scratch, records, 596, check));
	assert(!History::Parse(NULL, w.size(), scratch, records, 596, check));
	assert(!History::Parse(w.data(), w.size(), scratch, NULL, 596, check));

	// An extra alignment NOOP inside the indexed span shifts later positions.
	Batch shifted(w);
	shifted.insert(shifted.begin() + firstDraw, 0);
	assert(Parse(shifted, check));
	assert(check.indexedEnd == result.indexedEnd + 1 && records[0].drawWord == 1394);
	Batch overlap(w);
	for (size_t offset : {b.depthSetup, b.rebind})
		overlap[offset + 2] = w[a.depthSetup + 2];
	overlap[b.rebind + 10] = w[a.rebind + 10];
	Reject(overlap);
	for (size_t clear : {a.depthClear, a.colorClear, b.depthClear, b.colorClear}) {
		Batch missing(w);
		missing.erase(missing.begin() + clear, missing.begin() + clear + 7);
		Reject(missing);
	}

	size_t position = 0, packets = 0, mutations = 0;
	while (position < w.size()) {
		const uint32_t h = w[position];
		const size_t len = h == 0 || h == 0x05000000 || h == 0x680b0000
			|| h == 0x69041310 ? 1 : 2 + (h & 255);
		assert(len <= w.size() - position);
		// Check every packet header, plus all payload words for history state.
		bool payload = h == 0x7a000204 || h == 0x7a000004 || h == 0x7b000005
			|| h == 0x784e0002 || h == 0x784b0000 || h == 0x780d0000
			|| h == 0x78180000 || h == 0x78710002 || h == 0x780c0200
			|| h == 0x780c0000 || h == 0x78050006 || h == 0x78060006
			|| h == 0x78070003 || h == 0x78040001 || h == 0x7b000808;
		for (size_t j = 0; j < (payload ? len : 1); ++j) {
			w[position + j] ^= 1;
			Reject(w);
			w[position + j] ^= 1;
			++mutations;
		}
		position += len;
		++packets;
	}
	assert(packets == 3293);
	for (size_t size = 0; size < w.size(); ++size)
		assert(!History::Parse(w.data(), size, scratch, records, 596, check));
	w.push_back(0);
	Reject(w);
	printf("PASS %zu packets, %zu changes rejected, all strict prefixes rejected\n",
		packets, mutations);
}
