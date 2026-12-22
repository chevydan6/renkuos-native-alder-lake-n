// SPDX-License-Identifier: MIT
#include "IntelN100Gen12FrameFetch.h"
#include <assert.h>
#include <stdio.h>

using Fetch = IntelN100Gen12FrameFetch;
using Run = Fetch::History::Run;
static uint32_t words[24046];
static Run::Record records[Run::MaxRecords];
static Fetch::Plan plan;

static bool
Describe()
{
	return Fetch::Describe(words, 24046, 0xeffeffffe100ull, records,
		Run::MaxRecords, plan);
}

static void
Reject(size_t offset, uint32_t mask)
{
	words[offset] ^= mask;
	assert(!Describe());
	assert(plan.required.byteSize == 0 && plan.history.indexedCount == 0);
	assert(!plan.indexAddressWord && !plan.index.gpuAddress);
	for (const auto& stage : plan.stages)
		assert(!stage.draws && !stage.activeSlots && !stage.firstDrawWord);
	words[offset] ^= mask;
}

int
main(int argc, char** argv)
{
	assert(argc == 2);
	FILE* f = fopen(argv[1], "rb");
	assert(f && fread(words, 1, sizeof(words), f) == sizeof(words));
	assert(fgetc(f) == EOF && !ferror(f));
	fclose(f);
	assert(Describe());
	const uint64_t bases[] = {0x3c005c000, 0x3c005c080, 0,
		0x3c005c500, 0x3c005c580, 0xeffeff600000ull};
	const size_t draws[] = {241, 493, 715, 931, 1147, 1393};
	for (size_t i = 0; i < 6; ++i) {
		const auto& stage = plan.stages[i];
		assert(stage.activeSlots == (i == 2 ? 0 : i == 5 ? 1 : 2));
		assert(stage.firstDrawWord == draws[i] && stage.draws == (i == 5 ? 596 : 1));
		for (size_t j = 0; j < stage.activeSlots; ++j) {
			const auto& slot = stage.slots[j];
			const auto& b = slot.binding;
			assert(b.binding == j && b.gpuAddress == bases[i] + 64 * j);
			assert(b.stride == (j ? 0 : i == 5 ? 16 : 12));
			assert(b.byteSize == (j ? (i == 1 || i == 4 ? 32 : 16) : i == 5 ? 64 : 36));
			assert(words[slot.addressWord] == uint32_t(b.gpuAddress));
			printf("DW%zu draws=%zu slot=%u VA=%llx bytes=%zu stride=%u\n",
				stage.firstDrawWord, stage.draws, b.binding,
				(unsigned long long)b.gpuAddress, b.byteSize, b.stride);
		}
	}
	const uint64_t ib = 0xeffeff600080ull;
	assert(plan.index.indexSize == 4 && plan.index.byteSize == 24);
	assert(plan.indexAddressWord == 1352 && plan.required.gpuAddress == ib
		&& plan.required.byteSize == 24);
	printf("PASS K nonindexed DW715 no active slots. IB 6 x uint32. VA=%llx. Values absent.\n",
		(unsigned long long)ib);

	// Model all six-element combinations from 0..4. Only indices 0..3 fit.
	Fetch::Bounds b;
	uint8_t snapshot[24] = {};
	assert(!Fetch::ResolveIndices(plan, ib, NULL, 24, b));
	assert(!Fetch::ResolveIndices(plan, ib + 4, snapshot, 24, b));
	assert(!Fetch::ResolveIndices(plan, ib, snapshot, 23, b));
	assert(!Fetch::ResolveIndices(plan, ib, snapshot, 25, b));
	size_t accepted = 0;
	for (unsigned t = 0; t < 15625; ++t) {
		uint32_t lo = 5, hi = 0;
		unsigned x = t;
		for (size_t k = 0; k < 6; ++k) {
			const uint32_t v = x % 5;
			snapshot[k * 4] = v;
			x /= 5;
			if (v < lo) lo = v;
			if (v > hi) hi = v;
		}
		bool ok = Fetch::ResolveIndices(plan, ib, snapshot, 24, b);
		assert(ok == (hi < 4));
		if (!ok) {
			assert(!b.vertices.byteSize);
			continue;
		}
		++accepted;
		assert(b.minimum == lo && b.maximum == hi && b.vertices.binding == 0);
		assert(b.vertices.gpuAddress == bases[5] + 16 * lo);
		assert(b.vertices.byteSize == 16 * (hi - lo + 1));
	}
	assert(accepted == 4096);
	for (size_t k = 0; k < 24; ++k)
		snapshot[k] = 0xff;
	assert(!Fetch::ResolveIndices(plan, ib, snapshot, 24, b));

	// Check each binding control, pitch, byte length and address encoding.
	const auto saved = plan;
	for (const auto& stage : saved.stages) {
		for (size_t j = 0; j < stage.activeSlots; ++j) {
			const size_t pos = stage.slots[j].addressWord;
			Reject(pos - 1, 1);
			Reject(pos - 1, 1u << 26);
			Reject(pos + 2, 1);
			Reject(pos, 1);
			Reject(pos + 1, 1u << 31);
		}
	}
	const size_t samples[] = {61, 304, 640, 641, 751, 958, 1294, 1296,
		70, 315, 552, 554, 557, 1208, 1210, 1213, 1300, 1303, 1351, 1352, 1353, 1354};
	for (size_t pos : samples)
		Reject(pos, pos == 1353 ? 1u << 31 : 1);
	Reject(1351, 0x300); // change uint32 to uint16
	Reject(1352, 0x80); // alias slot 0
	assert(Describe());
	puts("PASS 15625 modeled IB snapshots, 4096 valid, binding and IB mutations rejected");
}
