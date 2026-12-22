// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include <IntelN100Gen12RenderStreamAnalyzer.h>

using Analyzer = IntelN100Gen12RenderStreamAnalyzer;

static bool
AllowRange(void*, uint64_t, size_t)
{
	return true;
}

static void
SetSbaBase(uint32_t* words, size_t dword, uint64_t address, uint32_t mocs)
{
	words[dword] = ((uint32_t)address & UINT32_C(0xfffff000))
		| ((mocs & UINT32_C(0x7f)) << 4) | 1;
	words[dword + 1] = (uint32_t)(address >> 32);
}

static size_t
AppendSba(uint32_t* words)
{
	memset(words, 0, 22 * sizeof(uint32_t));
	words[0] = UINT32_C(0x61010014);
	SetSbaBase(words, 1, UINT64_C(0x121000), 0x11);
	SetSbaBase(words, 4, UINT64_C(0x122000), 0x22);
	SetSbaBase(words, 6, UINT64_C(0x123000), 0x33);
	SetSbaBase(words, 8, UINT64_C(0x124000), 0x44);
	SetSbaBase(words, 10, UINT64_C(0x125000), 0x55);
	SetSbaBase(words, 16, UINT64_C(0x126000), 0x66);
	SetSbaBase(words, 19, UINT64_C(0x127000), 0x77);
	words[3] = UINT32_C(0x55) << 16;
	words[12] = (UINT32_C(1) << 12) | 1;
	words[13] = (UINT32_C(4) << 12) | 1;
	words[14] = (UINT32_C(1) << 12) | 1;
	words[15] = (UINT32_C(1) << 12) | 1;
	words[18] = UINT32_C(0x1000) << 12;
	words[21] = UINT32_C(0x1000) << 12;
	return 22;
}

static size_t
AppendVertexAndFragmentShaders(uint32_t* words)
{
	uint32_t vs[9] = {};
	vs[0] = UINT32_C(0x78100007);
	vs[1] = 0x100;
	vs[2] = 1;
	vs[3] = 8U << 18;
	vs[7] = (1U << 2) | 1;
	memcpy(words, vs, sizeof(vs));

	uint32_t ps[12] = {};
	ps[0] = UINT32_C(0x7820000a);
	ps[1] = 0x200;
	ps[2] = 2;
	ps[3] = 8U << 18;
	ps[6] = 1;
	ps[8] = 0x1200;
	ps[9] = 3;
	ps[10] = 0x2200;
	ps[11] = 4;
	memcpy(words + 9, ps, sizeof(ps));
	return 21;
}

static size_t
AppendVertexInput(uint32_t* words)
{
	const uint32_t packet[] = {
		UINT32_C(0x78080003), (1U << 16) | (1U << 14) | 16,
		UINT32_C(0x200000), 0, 64,
		UINT32_C(0x78090001), (1U << 25) | (216U << 16),
		(1U << 28) | (2U << 24) | (2U << 20) | (2U << 16),
		UINT32_C(0x78490001), 0, 1,
		UINT32_C(0x784a0000), 0,
		UINT32_C(0x78560001), 0, 0,
		UINT32_C(0x784b0000), 4
	};
	memcpy(words, packet, sizeof(packet));
	return sizeof(packet) / sizeof(packet[0]);
}

static size_t
AppendDraw(uint32_t* words)
{
	const uint32_t packet[] = {
		UINT32_C(0x7b000808), 0, 3, 0, 1, 0, 0, 0, 0, 0
	};
	memcpy(words, packet, sizeof(packet));
	return sizeof(packet) / sizeof(packet[0]);
}

int
main()
{
	uint32_t words[96] = {};
	size_t count = AppendSba(words);
	count += AppendVertexAndFragmentShaders(words + count);
	const size_t vertexBindingTable = count + 1;
	words[count++] = UINT32_C(0x78260000);
	words[count++] = 0x40;
	const size_t pixelBindingTable = count + 1;
	words[count++] = UINT32_C(0x782a0000);
	words[count++] = 0x80;
	const size_t vertexSampler = count + 1;
	words[count++] = UINT32_C(0x782b0000);
	words[count++] = 0x100;
	const size_t pixelSampler = count + 1;
	words[count++] = UINT32_C(0x782f0000);
	words[count++] = 0x180;
	count += AppendVertexInput(words + count);
	count += AppendDraw(words + count);
	words[count++] = UINT32_C(0x05000000);

	const Analyzer::BatchView view = {
		UINT64_C(0x8000), words, count * sizeof(uint32_t)
	};
	Analyzer::Analysis analysis = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis, NULL,
		Analyzer::RenderStageState::kBtpAlignment32Byte)
		== Analyzer::Success);
	assert(analysis.drawState.captured && analysis.drawState.singleDirectDraw);
	const Analyzer::SourceLocations& locations =
		analysis.drawState.sourceLocations;
	assert(locations.sbaDynamicState.valid
		&& locations.sbaDynamicState.dwordOffset == 6);
	assert(locations.sbaDynamicStateSize.valid
		&& locations.sbaDynamicStateSize.dwordOffset == 13);
	assert(locations.vertexBindingTablePointer.valid
		&& locations.vertexBindingTablePointer.dwordOffset == vertexBindingTable);
	assert(locations.pixelBindingTablePointer.valid
		&& locations.pixelBindingTablePointer.dwordOffset == pixelBindingTable);
	assert(locations.vertexSamplerPointer.valid
		&& locations.vertexSamplerPointer.dwordOffset == vertexSampler);
	assert(locations.pixelSamplerPointer.valid
		&& locations.pixelSamplerPointer.dwordOffset == pixelSampler);
	return 0;
}
