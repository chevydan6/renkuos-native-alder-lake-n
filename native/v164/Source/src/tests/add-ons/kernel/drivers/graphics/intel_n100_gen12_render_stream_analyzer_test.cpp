// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include <utility>
#include <stdint.h>
#include <string.h>

#include <IntelN100Gen12RenderStreamAnalyzer.h>
#include "intel_n100_cts_triangle_list_fixture.h"
#include "intel_n100_rm001_r8_two_pass_fixture.h"
#include "intel_n100_v53_clear_probe_batch.h"
#include "intel_n100_v56_copy_probe_batch.h"
#include "rm005_dual_readback_fixture.h"

using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
using Geometry = Analyzer::Geometry;

struct RangeLog {
	uint64_t address;
	size_t byteCount;
	uint64_t addresses[8];
	size_t byteCounts[8];
	unsigned calls;
	bool reject;
};

struct IndexSnapshotFixture {
	uint64_t gpuAddress;
	const uint8_t* bytes;
	size_t byteCount;
};

static bool
ReadIndexSnapshot(void* context, uint64_t address, size_t byteCount,
	const uint8_t*& bytes, size_t& copiedBytes)
{
	const IndexSnapshotFixture* fixture =
		(const IndexSnapshotFixture*)context;
	bytes = NULL;
	copiedBytes = 0;
	if (fixture == NULL || address != fixture->gpuAddress
		|| byteCount != fixture->byteCount)
		return false;
	bytes = fixture->bytes;
	copiedBytes = fixture->byteCount;
	return true;
}

static bool
AllowRange(void* context, uint64_t address, size_t byteCount)
{
	if (context == NULL)
		return true;
	RangeLog& log = *(RangeLog*)context;
	log.address = address;
	log.byteCount = byteCount;
	if (log.calls < 8) {
		log.addresses[log.calls] = address;
		log.byteCounts[log.calls] = byteCount;
	}
	++log.calls;
	return !log.reject;
}

struct FetchRangeReject {
	Geometry::FetchRange ranges[Geometry::kMaxVertexBindings];
	size_t count;
	size_t hits[Geometry::kMaxVertexBindings];
	bool rejected;
};

static bool
AllowRangesExceptSecondFetch(void* context, uint64_t address, size_t byteCount)
{
	FetchRangeReject& reject = *(FetchRangeReject*)context;
	for (size_t i = 0; i < reject.count; ++i) {
		if (reject.ranges[i].gpuAddress == address
			&& reject.ranges[i].byteSize == byteCount) {
			if (++reject.hits[i] == 1) {
				reject.rejected = true;
				return false;
			}
		}
	}
	return true;
}

static Analyzer::Result
AnalyzeV53Clear(const uint32_t* words, size_t dwordCount,
	Analyzer::ClientRangeCheck rangeCheck, void* rangeContext,
	Analyzer::Analysis& analysis, Analyzer::Report& report)
{
	Analyzer::BatchView view = {UINT64_C(0xeffeffff8000), words,
		dwordCount * sizeof(uint32_t)};
	Analyzer::Workspace workspace;
	return Analyzer::Analyze(&view, 1, rangeCheck, rangeContext, workspace,
		analysis, &report, Analyzer::RenderStageState::kBtpAlignment32Byte,
		NULL, NULL, UINT64_C(0xeffeffffe100));
}

static size_t
AppendVertexInputState(uint32_t* words, uint64_t address, uint32_t stride)
{
	size_t count = 0;
	words[count++] = UINT32_C(0x78080003);
	words[count++] = (UINT32_C(1) << 16) | (UINT32_C(1) << 14) | stride;
	words[count++] = (uint32_t)address;
	words[count++] = (uint32_t)(address >> 32);
	words[count++] = 64;
	words[count++] = UINT32_C(0x78090001);
	words[count++] = (UINT32_C(1) << 25) | (216U << 16);
	words[count++] = (UINT32_C(1) << 28) | (UINT32_C(2) << 24)
		| (UINT32_C(2) << 20) | (UINT32_C(2) << 16);
	words[count++] = UINT32_C(0x78490001);
	words[count++] = 0;
	words[count++] = 1;
	words[count++] = UINT32_C(0x784a0000);
	words[count++] = 0;
	words[count++] = UINT32_C(0x78560001);
	words[count++] = 0;
	words[count++] = 0;
	words[count++] = UINT32_C(0x784b0000);
	words[count++] = 4;
	return count;
}

static size_t
AppendDraw(uint32_t* words, uint32_t firstVertex, uint32_t vertexCount)
{
	const uint32_t packet[] = {
		UINT32_C(0x7b000808), 0, vertexCount, firstVertex, 1, 0, 0,
		firstVertex, 0, 0
	};
	memcpy(words, packet, sizeof(packet));
	return sizeof(packet) / sizeof(packet[0]);
}

static size_t
AppendIndexBuffer(uint32_t* words, uint64_t address, uint32_t byteSize,
	uint32_t format)
{
	words[0] = UINT32_C(0x780a0003);
	words[1] = UINT32_C(1) | (format << 8) | (UINT32_C(1) << 11);
	words[2] = (uint32_t)address;
	words[3] = (uint32_t)(address >> 32);
	words[4] = byteSize;
	return 5;
}

static size_t
AppendIndexedDraw(uint32_t* words, uint32_t firstIndex, uint32_t indexCount,
	int32_t vertexOffset)
{
	const uint32_t packet[] = {
		UINT32_C(0x7b000808), UINT32_C(1) << 8, indexCount, firstIndex,
		1, 0, (uint32_t)vertexOffset, (uint32_t)vertexOffset, 0, 0
	};
	memcpy(words, packet, sizeof(packet));
	return sizeof(packet) / sizeof(packet[0]);
}

static size_t
AppendVertexBuffer(uint32_t* words, uint32_t binding, uint64_t address,
	uint32_t byteSize, uint32_t stride)
{
	words[0] = UINT32_C(0x78080003);
	words[1] = (UINT32_C(1) << 16) | (UINT32_C(1) << 14)
		| (binding << 26) | stride;
	words[2] = (uint32_t)address;
	words[3] = (uint32_t)(address >> 32);
	words[4] = byteSize;
	return 5;
}

static void
AppendVertexElement(uint32_t* words, uint32_t binding, uint32_t format)
{
	words[0] = (UINT32_C(1) << 25) | (format << 16) | (binding << 26);
	words[1] = (UINT32_C(1) << 28) | (UINT32_C(2) << 24)
		| (UINT32_C(2) << 20) | (UINT32_C(2) << 16);
}

static size_t
AppendTwoVertexElements(uint32_t* words, uint32_t firstFormat,
	uint32_t secondFormat)
{
	words[0] = UINT32_C(0x78090003);
	AppendVertexElement(words + 1, 0, firstFormat);
	AppendVertexElement(words + 3, 1, secondFormat);
	return 5;
}

static size_t
AppendTwoBindingState(uint32_t* words)
{
	size_t count = 0;
	count += AppendVertexBuffer(words + count, 0, UINT64_C(0x200000), 256,
		16);
	count += AppendVertexBuffer(words + count, 1, UINT64_C(0x300000), 512,
		24);
	count += AppendTwoVertexElements(words + count, 216, 133);
	words[count++] = UINT32_C(0x78490001);
	words[count++] = 0;
	words[count++] = 1;
	words[count++] = UINT32_C(0x78490001);
	words[count++] = 1;
	words[count++] = 1;
	words[count++] = UINT32_C(0x784a0000);
	words[count++] = 0;
	words[count++] = UINT32_C(0x78560001);
	words[count++] = 0;
	words[count++] = 0;
	words[count++] = UINT32_C(0x784b0000);
	words[count++] = 4;
	return count;
}

static void
SetSbaBase(uint32_t* words, size_t dword, uint64_t address,
	uint32_t mocs, bool modify)
{
	words[dword] = ((uint32_t)address & UINT32_C(0xfffff000))
		| ((mocs & UINT32_C(0x7f)) << 4) | (modify ? 1 : 0);
	words[dword + 1] = (uint32_t)(address >> 32);
}

static void
MakeSbaPacket(uint32_t* words, uint64_t addressBase, bool modify)
{
	memset(words, 0, 22 * sizeof(uint32_t));
	words[0] = UINT32_C(0x61010014);
	SetSbaBase(words, 1, addressBase + 0x1000, 0x11, modify);
	SetSbaBase(words, 4, addressBase + 0x2000, 0x22, modify);
	SetSbaBase(words, 6, addressBase + 0x3000, 0x33, modify);
	SetSbaBase(words, 8, addressBase + 0x4000, 0x44, modify);
	SetSbaBase(words, 10, addressBase + 0x5000, 0x55, modify);
	SetSbaBase(words, 16, addressBase + 0x6000, 0x66, modify);
	SetSbaBase(words, 19, addressBase + 0x7000, 0x77, modify);
	words[3] = UINT32_C(0x55) << 16;
	words[12] = (UINT32_C(0x12345) << 12) | (modify ? 1 : 0);
	words[13] = (UINT32_C(0x23456) << 12) | (modify ? 1 : 0);
	words[14] = (UINT32_C(0x34567) << 12) | (modify ? 1 : 0);
	words[15] = (UINT32_C(0x45678) << 12) | (modify ? 1 : 0);
	words[18] = UINT32_C(0x56789) << 12;
	words[21] = UINT32_C(0x6789a) << 12;
}

static size_t
AppendVsState(uint32_t* words, uint32_t kernelPointer, uint32_t entryCount)
{
	uint32_t packet[9] = {};
	packet[0] = UINT32_C(0x78100007);
	packet[1] = kernelPointer;
	packet[2] = UINT32_C(1);
	packet[3] = entryCount << 18;
	packet[7] = UINT32_C(1) | (UINT32_C(1) << 2);
	memcpy(words, packet, sizeof(packet));
	return 9;
}

static size_t
AppendPsState(uint32_t* words, uint32_t kernelPointer,
	uint32_t dispatchMask, uint32_t entryCount)
{
	uint32_t packet[12] = {};
	packet[0] = UINT32_C(0x7820000a);
	packet[1] = kernelPointer;
	packet[2] = UINT32_C(2);
	packet[3] = entryCount << 18;
	packet[6] = dispatchMask;
	packet[8] = kernelPointer + UINT32_C(0x1000);
	packet[9] = UINT32_C(3);
	packet[10] = kernelPointer + UINT32_C(0x2000);
	packet[11] = UINT32_C(4);
	memcpy(words, packet, sizeof(packet));
	return 12;
}

static void
TestAcceptsSetupSbaAndRejectsUnrestoredLri()
{
	// Setup-only SBA streams remain analyzable. A client LRI is rejected because
	// the owner-retire context has no source-level restore for its destinations.
	uint32_t first[24] = {};
	MakeSbaPacket(first, UINT64_C(0x120000), true);
	first[22] = UINT32_C(0x05000000);
	Analyzer::BatchView firstView = {UINT64_C(0x800000), first,
		23 * sizeof(uint32_t)};
	RangeLog ranges = {};
	Analyzer::Analysis analysis = {};
	assert(Analyzer::Analyze(&firstView, 1, AllowRange, &ranges, analysis)
		== Analyzer::Success);
	assert(analysis.setupOnly && analysis.drawCount == 0
		&& !analysis.drawState.captured);

	uint32_t second[40] = {};
	second[0] = 0;
	MakeSbaPacket(second + 1, UINT64_C(0x2a0000), true);
	second[23] = UINT32_C(0x11000001);
	second[24] = UINT32_C(0x2580);
	second[25] = UINT32_C(0x04070402);
	second[26] = UINT32_C(0x05000000);
	Analyzer::BatchView secondView = {UINT64_C(0x900000), second,
		27 * sizeof(uint32_t)};
	assert(Analyzer::Analyze(&secondView, 1, AllowRange, &ranges, analysis)
		== Analyzer::UnsupportedPacket);
}

static void
TestRejectsSetupOnlyStreamsWithBadAddressesOrRegisterDestinations()
{
	uint32_t words[24] = {};
	MakeSbaPacket(words, UINT64_C(0x120000), true);
	words[2] = UINT32_C(0x00010000); // General-state base exceeds 48 bits.
	words[22] = UINT32_C(0x05000000);
	Analyzer::BatchView view = {UINT64_C(0xa00000), words,
		23 * sizeof(uint32_t)};
	RangeLog ranges = {};
	Analyzer::Analysis analysis = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, &ranges, analysis)
		== Analyzer::InvalidAddress);

	words[0] = UINT32_C(0x11000001); // MI_LOAD_REGISTER_IMM to an unapproved register.
	words[1] = UINT32_C(0x00002000);
	words[2] = UINT32_C(0x12345678);
	words[3] = UINT32_C(0x05000000);
	view.byteCount = 4 * sizeof(uint32_t);
	assert(Analyzer::Analyze(&view, 1, AllowRange, &ranges, analysis)
		== Analyzer::UnsupportedPacket);
}

static void
TestAnalyzesCapturedPushConstantPacketsAgainstDynamicHeap()
{
	uint32_t words[45] = {};
	const uint64_t dynamicBase = UINT64_C(0x3c0000000);
	MakeSbaPacket(words, dynamicBase - 0x3000, true);
	const uint64_t constants = UINT64_C(0x3c00581e0);
	uint32_t* vertex = words + 22;
	uint32_t* pixel = vertex + 11;
	vertex[0] = UINT32_C(0x78150409);
	vertex[2] = UINT32_C(1) << 16;
	vertex[9] = (uint32_t)constants;
	vertex[10] = (uint32_t)(constants >> 32);
	pixel[0] = UINT32_C(0x78170409);
	pixel[2] = UINT32_C(1) << 16;
	pixel[9] = (uint32_t)constants;
	pixel[10] = (uint32_t)(constants >> 32);
	words[44] = UINT32_C(0x05000000);
	const Analyzer::BatchView view = {UINT64_C(0x8000), words, sizeof(words)};
	RangeLog ranges = {};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	const Analyzer::Result result = Analyzer::Analyze(&view, 1, AllowRange,
		&ranges, analysis, &report);
	assert(result == Analyzer::Success);
	assert(analysis.setupOnly && ranges.calls >= 2);
	assert(analysis.pushConstants[0].valid && analysis.pushConstants[1].valid);
	assert(analysis.pushConstants[0].packet.ranges[3].address == constants);
	assert(analysis.pushConstants[1].packet.ranges[3].bytes == 32);

	ranges = {};
	ranges.reject = true;
	Analyzer::Analysis rejected = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, &ranges, rejected,
		&report) == Analyzer::OwnerRejected);
	assert(rejected.drawCount == 0 && !rejected.pushConstants[0].valid);
}

static size_t
AppendStagePointer(uint32_t* words, uint32_t header, uint32_t offset)
{
	words[0] = header;
	words[1] = offset;
	return 2;
}

static size_t
AppendDrawReadyGeometry(uint32_t* words)
{
	size_t count = AppendVertexInputState(words, UINT64_C(0x200000), 16);
	words[count++] = UINT32_C(0x784b0000);
	words[count++] = 4;
	return count;
}

static size_t
AppendSampledStageState(uint32_t* words, uint32_t vsKernel,
	uint32_t psKernel)
{
	size_t count = AppendVsState(words, vsKernel, 3);
	count += AppendPsState(words + count, psKernel, 5, 2);
	count += AppendStagePointer(words + count, UINT32_C(0x78260000),
		UINT32_C(0x2460));
	count += AppendStagePointer(words + count, UINT32_C(0x782a0000),
		UINT32_C(0x2480));
	count += AppendStagePointer(words + count, UINT32_C(0x782b0000),
		UINT32_C(0x12340));
	count += AppendStagePointer(words + count, UINT32_C(0x782f0000),
		UINT32_C(0x12400));
	return count;
}

static size_t
AppendSbeState(uint32_t* words, uint32_t outputAttributeCount = 2)
{
	words[0] = UINT32_C(0x781f0004);
	words[1] = (UINT32_C(1) << 5) | (UINT32_C(1) << 11)
		| (UINT32_C(1) << 21) | (outputAttributeCount << 22)
		| (UINT32_C(1) << 28) | (UINT32_C(1) << 29);
	words[2] = 0;
	words[3] = 0;
	words[4] = UINT32_C(3) | (UINT32_C(3) << 2);
	words[5] = 0;
	return 6;
}

static size_t
AppendSbeSwiz(uint32_t* words)
{
	memset(words, 0, 11 * sizeof(uint32_t));
	words[0] = UINT32_C(0x78510009);
	words[1] = UINT32_C(1) << 16; // Output 1 reads VUE source attribute 1.
	return 11;
}

static size_t
AppendDrawPacket(uint32_t* words, uint32_t firstVertex)
{
	return AppendDraw(words, firstVertex, 3);
}

static size_t
AppendDisabledUnsupportedStages(uint32_t* words)
{
	memset(words, 0, (9 + 11 + 10) * sizeof(uint32_t));
	words[0] = UINT32_C(0x781b0007);
	words[9] = UINT32_C(0x781d0009);
	words[20] = UINT32_C(0x78110008);
	return 30;
}

static void
TestNullDepthRequiresApprovedScratchWriteBeforeDraw()
{
	uint32_t words[128] = {
		0x78050006, 0xe1000000, 0, 0, 0, 4, 0, 0,
		0x7a000004, 0x00004000, 0x00250100, 0, 0, 0,
		0x7a000204, 0x50107023, 0x00250100, 0, 1, 0
	};
	constexpr uint64_t scratchAddress = 0x00250100;
	size_t count = 20;
	count += AppendDrawReadyGeometry(words + count);
	count += AppendDrawPacket(words + count, 1);
	words[count++] = 0x05000000;
	const Analyzer::BatchView view = {0x8000, words, count * sizeof(uint32_t)};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis, &report)
		== Analyzer::UnsupportedPacket);
	assert(report.dwordOffset == 8 && analysis.scratchWrites.count == 0);

	const auto analyze = [&](uint64_t address) {
		return Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis,
			&report, Analyzer::RenderStageState::kBtpAlignmentUnknown,
			NULL, NULL, address);
	};
	assert(analyze(scratchAddress + 8) == Analyzer::UnsupportedPacket);
	assert(report.dwordOffset == 8 && analysis.scratchWrites.count == 0);

	assert(analyze(scratchAddress) == Analyzer::Success);
	assert(analysis.drawState.singleDirectDraw);
	assert(analysis.scratchWrites.address == scratchAddress);
	assert(analysis.scratchWrites.count == 2);
	assert(analysis.scratchWrites.destinations[0].dwordOffset == 10);
	assert(analysis.scratchWrites.destinations[1].dwordOffset == 16);

	words[16] += 8;
	assert(analyze(scratchAddress) == Analyzer::UnsupportedPacket);
	assert(report.dwordOffset == 14 && analysis.scratchWrites.count == 0);
	words[16] -= 8;

	words[9] |= 1U << 18; // TLB invalidation is owner-only.
	assert(analyze(scratchAddress) == Analyzer::UnsupportedPacket);
	assert(report.dwordOffset == 8);
	words[9] ^= 1U << 18;

	words[8] = 0; // The required scratch write cannot be skipped.
	assert(analyze(scratchAddress) == Analyzer::UnsupportedPacket);
	assert(report.dwordOffset == 8);
}

static void
TestValidatesCompleteVertexOnlyUrbAllocation()
{
	uint32_t words[128] = {
		0x78580001, 0x00801000, 0x0df80df8,
		0x78590001, 0x00801000, 0,
		0x785a0001, 0x00801000, 0,
		0x785b0001, 0x00801000, 0
	};
	size_t count = 12;
	const size_t vertexStage = count;
	count += AppendSampledStageState(words + count, 0x1000, 0x2000);
	const size_t pixelExtra = count;
	words[count++] = 0x784f0000;
	words[count++] = 0x80000100;
	const size_t clip = count;
	words[count++] = 0x78120002;
	words[count++] = 0x00040400;
	words[count++] = 0xd4000001;
	words[count++] = 0x0003ffe0;
	const size_t streamout = count;
	words[count++] = 0x781e0003;
	count += 4;
	const size_t geometry = count;
	count += AppendDrawReadyGeometry(words + count);
	count += AppendDrawPacket(words + count, 1);
	words[count++] = 0x05000000;
	Analyzer::BatchView view = {0x8000, words, count * sizeof(uint32_t)};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	const auto analyze = [&] {
		return Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis, &report,
			Analyzer::RenderStageState::kBtpAlignment32Byte);
	};
	assert(analyze() == Analyzer::Success);
	assert(analysis.drawCount == 1);

	// Linearized batches may contain an MI_NOOP at a stage boundary.
	// Test all combinations and retain packet rather than dword counts.
	const size_t originalPackets = analysis.packetCount;
	for (unsigned mask = 1; mask < 8; ++mask) {
		uint32_t padded[132] = {};
		size_t used = 0;
		for (unsigned stage = 0; stage < 4; ++stage) {
			if (stage && (mask & (1u << (stage - 1))))
				padded[used++] = 0;
			memcpy(padded + used, words + 3 * stage, 3 * sizeof(uint32_t));
			used += 3;
		}
		size_t entry = 0, consumed = 0;
		for (size_t n = 0; n < used; ++n) {
			assert(Analyzer::DecodeVertexAllocation(padded, n, entry, consumed)
				== Analyzer::MalformedPacket);
			assert(!entry && !consumed);
		}
		assert(Analyzer::DecodeVertexAllocation(padded, used, entry, consumed)
			== Analyzer::Success && entry == 64 && consumed == used);
		memcpy(padded + used, words + 12, (count - 12) * sizeof(uint32_t));
		view.dwords = padded;
		view.byteCount = (count + used - 12) * sizeof(uint32_t);
		assert(analyze() == Analyzer::Success && analysis.drawCount == 1);
		assert(analysis.packetCount == originalPackets + used - 12);
		padded[3] = padded[4] = 0;
		assert(analyze() == Analyzer::MalformedPacket);
		padded[3] = 1;
		assert(analyze() == Analyzer::MalformedPacket);
	}
	view.dwords = words;
	view.byteCount = count * sizeof(uint32_t);

	// Dummy VEs perform no memory fetch, but still contribute to the VF
	// output allocation bound even when the shader reads a smaller window.
	const size_t vertexElements = geometry + 5;
	const size_t endOfElementPacket = vertexElements + 3;
	uint32_t expanded[136] = {};
	memcpy(expanded, words, endOfElementPacket * sizeof(uint32_t));
	expanded[vertexElements] = UINT32_C(0x78090009);
	for (size_t i = 0; i < 4; ++i) {
		expanded[endOfElementPacket + 2 * i] = UINT32_C(1) << 25;
		expanded[endOfElementPacket + 2 * i + 1] = UINT32_C(0x22220000);
	}
	memcpy(expanded + endOfElementPacket + 8, words + endOfElementPacket,
		(count - endOfElementPacket) * sizeof(uint32_t));
	view.dwords = expanded;
	view.byteCount = (count + 8) * sizeof(uint32_t);
	assert(analyze() == Analyzer::InvalidGeometry);
	expanded[1] |= 1; // A 128-byte entry can hold those same elements.
	expanded[2] = UINT32_C(0x01000100);
	assert(analyze() == Analyzer::Success);
	view.dwords = words;
	view.byteCount = count * sizeof(uint32_t);

	const uint32_t originalRead = words[vertexStage + 6];
	words[vertexStage + 6] = 3U << 11; // A 96-byte input in a 64-byte entry.
	assert(analyze() == Analyzer::InvalidGeometry);
	words[vertexStage + 6] = originalRead;
	words[pixelExtra + 1] |= 4; // UAV.
	assert(analyze() == Analyzer::UnsupportedPacket);
	assert(report.dwordOffset == pixelExtra);
	words[pixelExtra + 1] = 0; // Conflicts with an enabled PS.
	assert(analyze() == Analyzer::MalformedPacket);
	words[pixelExtra + 1] = 0x80000100;
	words[clip + 3] |= 1; // More than one viewport.
	assert(analyze() == Analyzer::UnsupportedPacket);
	assert(report.dwordOffset == clip);
	words[clip + 3] = 0x0003ffe0;
	words[streamout + 1] = 1U << 31;
	assert(analyze() == Analyzer::UnsupportedPacket);
	assert(report.dwordOffset == streamout);
	words[streamout + 1] = 0;

	const uint32_t validSize = words[1];
	const uint32_t validCount = words[2];
	words[1] |= 1U << 18; // Reserved.
	assert(analyze() == Analyzer::MalformedPacket);
	assert(report.dwordOffset == 0);
	words[1] = 0; // Overlap with reserved push constant space.
	assert(analyze() == Analyzer::MalformedPacket);
	words[1] = validSize | 3; // Too many entries for the resulting size.
	assert(analyze() == Analyzer::MalformedPacket);
	words[1] = validSize;
	words[2] = 0x003f003f; // Too few VS entries.
	assert(analyze() == Analyzer::MalformedPacket);
	words[2] = 0x00410041; // Small entries require multiples of eight.
	assert(analyze() == Analyzer::MalformedPacket);
	words[2] = validCount ^ (1U << 16); // Mismatched slice layout.
	assert(analyze() == Analyzer::MalformedPacket);
	words[2] = validCount;
	words[5] = 0x00400040; // Active HS is outside the vertex-only path.
	assert(analyze() == Analyzer::UnsupportedPacket);
	assert(report.dwordOffset == 3);
	words[5] = 0;
	words[6] = words[9]; // Incomplete group, out of order.
	assert(analyze() == Analyzer::MalformedPacket);
	assert(report.dwordOffset == 6);
	words[6] = 0x785a0001;
	view.byteCount = 11 * sizeof(uint32_t);
	assert(analyze() == Analyzer::MalformedPacket);
	view.byteCount = 13 * sizeof(uint32_t);
	words[12] = 0x05000000;
	assert(analyze() == Analyzer::UnsupportedPacket); // A draw is required.
}

static void
TestResolvesCompleteDynamicStateWithinEffectiveHeap()
{
	using Policy = Analyzer::DrawDynamicPolicy;
	uint32_t words[128] = {};
	MakeSbaPacket(words, 0x100000, true);
	words[13] = 0x1001;
	size_t count = 22;
	const uint32_t clip[] = {0x78120002, 0x00040400, 0xd4000001, 0x0003ffe0};
	memcpy(words + count, clip, sizeof(clip));
	count += 4;
	const uint32_t fixedState[] = {
		0x781e0003, 0, 0, 0, 0, // Stream-out off.
		0x784e0002, 0x10, 0, 0, // Depth and stencil off.
		0x786c0004, 0x10000, 0, 0, 0, 0, // One primitive replica.
		0x786d1100, 4 // Clear VS and PS constant buffer pointers.
	};
	memcpy(words + count, fixedState, sizeof(fixedState));
	count += sizeof(fixedState) / sizeof(uint32_t);
	const size_t pointers = count;
	for (unsigned i = 0; i < Policy::kCount; ++i) {
		const Policy::Descriptor descriptor = Policy::Describe((Policy::Kind)i);
		words[count++] = descriptor.packet;
		words[count++] = (128 * i) | descriptor.flags;
	}
	count += AppendDrawReadyGeometry(words + count);
	count += AppendDrawPacket(words + count, 1);
	words[count++] = 0x05000000;

	Analyzer::BatchView view = {0x8000, words, count * sizeof(uint32_t)};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	RangeLog ranges = {};
	const auto analyze = [&] {
		ranges = {};
		return Analyzer::Analyze(&view, 1, AllowRange, &ranges, analysis, &report);
	};
	assert(analyze() == Analyzer::Success);
	assert(analysis.drawState.dynamicState.count == Policy::kCount);
	const auto& blend = analysis.drawState.dynamicState.references[Policy::kBlend];
	assert(blend.address == 0x103200 && blend.encodedPointer == 0x201);
	assert(ranges.byteCounts[Policy::kBlend] == 68);

	words[pointers + 1] = 0x20;
	assert(analyze() == Analyzer::MalformedPacket);
	words[pointers + 1] = 0;
	words[pointers + 9] = 0xfc1;
	assert(analyze() == Analyzer::InvalidAddress);
	words[pointers + 9] = 0x201;
	words[pointers + 8] = Policy::Describe(Policy::kSfViewport).packet;
	words[pointers + 9] = 0;
	assert(analyze() == Analyzer::UnsupportedPacket);
	words[pointers + 8] = 0; // Skip both dwords as NOOPs to leave an incomplete group.
	assert(analyze() == Analyzer::IncompleteState);
}

static void
TestCanonicalVertexAddressAndTerminalIndirectStateDisable()
{
	uint32_t words[96] = {};
	const size_t geometry = AppendDrawReadyGeometry(words);
	size_t count = geometry + AppendDrawPacket(words + geometry, 1);
	const size_t scoreboard = count;
	const uint32_t tail[] = {
		0x7a000004, 0x00100002, 0, 0, 0, 0,
		0x7a000004, 0x00100200, 0, 0, 0, 0,
		0x00000000, // One inert MI_NOOP alignment pad before terminal BBE.
		0x05000000,
	};
	memcpy(words + count, tail, sizeof(tail));
	count += sizeof(tail) / sizeof(uint32_t);
	Analyzer::BatchView view = {0x8000, words, count * sizeof(uint32_t)};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	RangeLog ranges = {};
	const auto analyze = [&] {
		ranges = {};
		return Analyzer::Analyze(&view, 1, AllowRange, &ranges, analysis, &report);
	};
	assert(analyze() == Analyzer::Success);
	assert(analysis.drawCount == 1);
	words[scoreboard + 1] = 0x00100000;
	assert(analyze() == Analyzer::UnsupportedPacket);
	assert(report.dwordOffset == scoreboard + 6);
	words[scoreboard + 1] = 0x00100002;
	// The older immediate-BBE tail remains accepted.
	words[scoreboard + 12] = 0x05000000;
	view.byteCount -= sizeof(uint32_t);
	assert(analyze() == Analyzer::Success);
	view.byteCount += sizeof(uint32_t);
	words[scoreboard + 12] = 0;
	words[scoreboard + 13] = 0; // Disable is terminal only.
	assert(analyze() == Analyzer::UnsupportedPacket);
	words[scoreboard + 13] = 0x05000000;
	words[scoreboard + 12] = UINT32_C(0x00400000); // NOOP register write.
	assert(analyze() == Analyzer::UnsupportedPacket);
	assert(report.dwordOffset == scoreboard + 6);
	words[scoreboard + 12] = UINT32_C(0x78080000); // Stateful trailing packet.
	words[scoreboard + 13] = 0x05000000;
	assert(analyze() == Analyzer::UnsupportedPacket);
	assert(report.dwordOffset == scoreboard + 6);
	words[scoreboard + 12] = 0;
	words[scoreboard + 13] = 0; // A second trailing NOOP is outside the pad.
	words[scoreboard + 14] = 0x05000000;
	view.byteCount += sizeof(uint32_t);
	assert(analyze() == Analyzer::UnsupportedPacket);
	assert(report.dwordOffset == scoreboard + 6);
	view.byteCount -= sizeof(uint32_t);
	words[scoreboard + 13] = 0x05000000;

	assert((words[0] & 0xffff0000) == 0x78080000);
	words[3] = 0xffffeffe;
	assert(analyze() == Analyzer::Success);
	assert(analysis.drawState.vertexBuffers[0].gpuAddress
		== (UINT64_C(0xeffe00000000) | words[2]));
	words[3] = 0xffff7000; // A sign extension on a lower-half address.
	assert(analyze() == Analyzer::InvalidAddress);
	words[3] = 0x7fffeffe; // Noncanonical upper bits.
	assert(analyze() == Analyzer::InvalidAddress);
}

static void
TestV91PairedTiledReadback()
{
	uint32_t words[sizeof(kV91DualReadbackBatch) / sizeof(uint32_t)];
	memcpy(words, kV91DualReadbackBatch, sizeof(words));
	Analyzer::BatchView view = {UINT64_C(0xeffeffe6c000), words, sizeof(words)};
	Analyzer::Workspace workspace;
	Analyzer::StagedDrawAnalysis staged;
	Analyzer::Report report;
	const uint64_t scratch = UINT64_C(0xeffeffffe100);
	auto analyze = [&]() {
		return Analyzer::AnalyzePairedReadbacks(view, AllowRange, NULL, workspace, staged,
			&report, Analyzer::RenderStageState::kBtpAlignment32Byte, scratch);
	};
	assert(analyze() == Analyzer::Success && staged.HasCompletePairedReadbacks());
	assert(staged.readbackFlush.dwordOffset == 499 && staged.terminalDisable.dwordOffset == 511);
	const size_t primitives[] = {263, 492};
	const size_t flushes[] = {41, 270};
	for (size_t i = 0; i < 2; ++i) {
		Analyzer::Analysis op;
		assert(staged.GetOperation(i, op) && op.IsSingleTypedDraw());
		assert(op.rectangleCopy.dwordOffset == primitives[i] && op.fetchRangeCount == 2);
		assert(!op.drawState.rectangleClear && op.drawState.renderStages.sbe.outputAttributeCount == 2);
		assert(op.drawState.renderStages.pixel.bindingTablePointerOffset == i * 32);
		assert(staged.copySync[i].renderFlush.dwordOffset == flushes[i]);
		assert(staged.copySync[i].textureInvalidate.dwordOffset == flushes[i] + 6);
		assert(staged.copySync[i].fetchSync.dwordOffset == primitives[i] - 6);
	}
	struct Mutation { size_t index; uint32_t value; };
	const Mutation controls[] = {
		{42, 0x00004000}, // Required first render flush.
		{48, 0x0000040c}, // Wrong texture invalidation.
		{259, uint32_t(scratch + 8)}, // First fetch sync writes outside the owner's scratch.
		{271, 0x00004000}, // Required second render flush.
		{277, 0x0000040c}, // Required second texture invalidation.
		{461, 0}, // Second copy reuses the first table.
		{490, 1}, // Incorrect second fetch sync immediate.
		{493, 4}, // Second operation no longer RECTLIST.
		{500, 0x00103001}, // Host-visible output requires the final flush.
		{506, 0x00100000}, // Missing scoreboard stall.
		{512, 0x00100002} // Required terminal indirect-state disable.
	};
	for (const auto& control : controls) {
		words[control.index] = control.value;
		assert(analyze() != Analyzer::Success);
		assert(staged.count == 0 && !staged.pairedReadback && !staged.readbackFlush.valid);
		words[control.index] = kV91DualReadbackBatch[control.index];
	}
	view.byteCount -= sizeof(uint32_t);
	assert(analyze() != Analyzer::Success && staged.count == 0);
	view.byteCount += sizeof(uint32_t);
	assert(analyze() == Analyzer::Success && staged.HasCompletePairedReadbacks());
}


static void
TestCtsTriangleListDirectTarget()
{
	uint32_t words[sizeof(kN100CtsTriangleListBatch) / sizeof(uint32_t)];
	memcpy(words, kN100CtsTriangleListBatch, sizeof(words));
	Analyzer::BatchView view = {UINT64_C(0xeffeffff8000), words, sizeof(words)};
	Analyzer::Workspace workspace = {};
	Analyzer::StagedDrawAnalysis staged = {};
	Analyzer::Report report = {};
	const auto result = Analyzer::AnalyzeStagedDraw(view, AllowRange, NULL,
		workspace, staged, &report,
		Analyzer::RenderStageState::kBtpAlignment32Byte, NULL, NULL,
		UINT64_C(0xeffeffffe100));
	if (result != Analyzer::Success)
		fprintf(stderr, "captured triangle-list result=%d DW%zu packet=%08x\n",
			result, report.dwordOffset, report.packet);
	assert(result == Analyzer::Success);
	assert(staged.attachmentOnly && staged.count == 2 && staged.ExpectedCount() == 2);
	assert(staged.renderFlush.valid && staged.renderFlush.dwordOffset == 515);
	assert(staged.terminalDisable.valid && staged.terminalDisable.dwordOffset == 527);
	Analyzer::Analysis clear = {};
	Analyzer::Analysis draw = {};
	assert(staged.GetOperation(0, clear) && clear.rectangleClear.valid);
	assert(staged.GetOperation(1, draw) && draw.drawState.singleDirectDraw);
	assert(!staged.GetOperation(2, draw));
}

// The submit deadline is 100 ms and a timed-out RCS is not reset, so the
// GPU work of one accepted draw must stay bounded.
static void
TestRejectsUnboundedDrawExecution()
{
	uint32_t words[sizeof(kN100CtsTriangleListBatch) / sizeof(uint32_t)];
	const size_t primitive = 505;
	const Analyzer::BatchView staged = {UINT64_C(0xeffeffff8000), words,
		sizeof(words)};
	Analyzer::Workspace workspace = {};
	Analyzer::StagedDrawAnalysis analysis = {};
	Analyzer::Report report = {};
	auto analyzeStaged = [&]() {
		return Analyzer::AnalyzeStagedDraw(staged, AllowRange, NULL, workspace,
			analysis, &report, Analyzer::RenderStageState::kBtpAlignment32Byte,
			NULL, NULL, UINT64_C(0xeffeffffe100));
	};
	const uint32_t instanceCounts[] = {0, 2, UINT32_MAX};
	for (uint32_t instances : instanceCounts) {
		memcpy(words, kN100CtsTriangleListBatch, sizeof(words));
		assert(words[primitive] == UINT32_C(0x7b000808)
			&& words[primitive + 4] == 1);
		words[primitive + 4] = instances;
		assert(analyzeStaged() == Analyzer::UnsupportedPacket);
		assert(report.dwordOffset == primitive);
	}
	memcpy(words, kN100CtsTriangleListBatch, sizeof(words));
	words[primitive + 5] = words[primitive + 8] = 1;
	assert(analyzeStaged() == Analyzer::UnsupportedPacket);
	assert(report.dwordOffset == primitive);

	// A zero stride keeps the checked fetch range at one element however
	// many vertices are drawn, so the vertex count itself is capped.
	const uint32_t limit = IntelN100Gen12PrimitiveDecoder::kMaxDrawVertices;
	const uint32_t vertexCounts[] = {limit, limit + 1, UINT32_MAX - 1};
	for (uint32_t vertices : vertexCounts) {
		uint32_t stream[32] = {};
		size_t count = AppendVertexInputState(stream, UINT64_C(0x200000), 0);
		count += AppendDraw(stream + count, 0, vertices);
		stream[count++] = UINT32_C(0x05000000);
		const Analyzer::BatchView view = {UINT64_C(0xa000), stream,
			count * sizeof(uint32_t)};
		RangeLog ranges = {};
		Analyzer::Analysis draw = {};
		const Analyzer::Result result = Analyzer::Analyze(&view, 1, AllowRange,
			&ranges, draw, &report);
		if (vertices == limit) {
			assert(result == Analyzer::Success && draw.drawCount == 1);
			assert(ranges.calls == 1 && ranges.byteCount == 4);
		} else {
			assert(result == Analyzer::UnsupportedPacket);
			assert(report.dwordOffset == 18 && ranges.calls == 0);
		}
	}
}

static void
TestAnalyzesBoundedV56RectListCopy()
{
	uint32_t words[sizeof(kV56CopyProbeBatch) / sizeof(uint32_t)];
	memcpy(words, kV56CopyProbeBatch, sizeof(words));
	const Analyzer::BatchView view = {UINT64_C(0xeffeffff9000), words,
		sizeof(words)};
	Analyzer::Analysis analysis = {};
	Analyzer::Workspace workspace;
	Analyzer::Report report = {};
	const auto analyze = [&] {
		return Analyzer::Analyze(&view, 1, AllowRange, NULL, workspace,
			analysis, &report,
			Analyzer::RenderStageState::kBtpAlignment32Byte, NULL, NULL,
			UINT64_C(0xeffeffffe100));
	};

	// The captured Quake II G/H batches allocate 3,576 128-byte VS entries.
	// This fits the selected 32-way URB partition on the four-bank N100
	// profile (512 KiB total, including the reserved 32 KiB prefix).
	assert(words[104] == UINT32_C(0x0df80df8));
	assert(analyze() == Analyzer::Success);
	words[104] = UINT32_C(0x0e000e00); // More than the device's 3,576 VS entries.
	assert(analyze() == Analyzer::MalformedPacket);
	assert(report.dwordOffset == 102);
	words[104] = kV56CopyProbeBatch[104];
	assert(analyze() == Analyzer::Success);
	assert(analysis.drawCount == 1 && analysis.rectangleCopy.valid);
	assert(analysis.rectangleCopy.dwordOffset == 268);
	assert(!analysis.drawState.singleDirectDraw && !analysis.setupOnly
		&& !analysis.drawState.rectangleClear && !analysis.rectangleClear.valid);
	assert(analysis.drawState.fetchRangeCount == 2);
	assert(analysis.drawState.renderStages.pixel.bindingTableEntryCount == 2);
	assert(analysis.drawState.renderStages.pixel.samplerPrefetchCount == 1);

	words[217] |= 4; // UAV makes the captured PS_EXTRA form invalid.
	assert(analyze() == Analyzer::UnsupportedPacket && report.dwordOffset == 216);
	assert(!analysis.rectangleCopy.valid);
	words[217] = UINT32_C(0x80000100); // Clear PS_EXTRA with copy sampler.
	assert(analyze() == Analyzer::IncompleteState && report.dwordOffset == 268);
	assert(!analysis.rectangleCopy.valid);
	words[217] = kV56CopyProbeBatch[217];
	words[207] &= ~UINT32_C(0x08000000); // Copy requires a sampler.
	assert(analyze() == Analyzer::IncompleteState && report.dwordOffset == 268);
	assert(!analysis.rectangleCopy.valid);
	words[207] = kV56CopyProbeBatch[207];

	// Preserve the bounds but swap which VUE slot receives two varyings.
	std::swap(words[71], words[73]);
	assert(analyze() != Analyzer::Success && !analysis.rectangleCopy.valid);
	std::swap(words[71], words[73]);
	words[199] ^= 1; // The copy shader relies on constant interpolation.
	assert(analyze() != Analyzer::Success && !analysis.rectangleCopy.valid);
	words[199] = kV56CopyProbeBatch[199];

	words[269] = 4; // A triangle cannot consume rectangle copy state.
	assert(analyze() != Analyzer::Success);
	assert(!analysis.rectangleCopy.valid);
}


static void
TestAnalyzesExactV53DisabledVsRectListClearProbe()
{
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	RangeLog ranges = {};
	const size_t dwordCount = sizeof(kV53ClearProbeBatch) / sizeof(uint32_t);
	const Analyzer::Result result = AnalyzeV53Clear(kV53ClearProbeBatch,
		dwordCount, AllowRange, &ranges, analysis, report);
	assert(result == Analyzer::Success);
	assert(analysis.drawCount == 1 && analysis.topologyKnown
		&& analysis.topology == 15);
	assert(analysis.drawState.captured && !analysis.drawState.singleDirectDraw
		&& analysis.drawState.rectangleClear);
	assert(analysis.rectangleClear.valid
		&& analysis.rectangleClear.topology == 15
		&& analysis.rectangleClear.geometry.vertexCount == 3
		&& analysis.rectangleClear.geometry.firstVertex == 0
		&& !analysis.rectangleClear.geometry.indexed
		&& analysis.rectangleClear.instanceCount == 1
		&& analysis.rectangleClear.firstInstance == 0);
	assert(analysis.rectangleClear.topologyLocation.valid
		&& analysis.rectangleClear.topologyLocation.dwordOffset == 87);
	assert(analysis.rectangleClear.primitiveLocation.valid
		&& analysis.rectangleClear.primitiveLocation.dwordOffset == 252);
	assert(analysis.fetchRangeCount == 2
		&& analysis.drawState.fetchRangeCount == 2
		&& analysis.rectangleClear.fetchRangeCount == 2);
	assert(analysis.drawState.fetchRanges[0].binding == 1
		&& analysis.drawState.fetchRanges[0].gpuAddress
			== UINT64_C(0x3c004c040)
		&& analysis.drawState.fetchRanges[0].byteSize == 32);
	assert(analysis.drawState.fetchRanges[1].binding == 0
		&& analysis.drawState.fetchRanges[1].gpuAddress
			== UINT64_C(0x3c004c000)
		&& analysis.drawState.fetchRanges[1].byteSize == 36);
	assert(analysis.drawState.renderStages.vertex.stateKnown
		&& !analysis.drawState.renderStages.vertex.enabled);
	assert(analysis.drawState.renderStages.pixel.stateKnown
		&& analysis.drawState.renderStages.pixel.active);
	assert(analysis.drawState.dynamicState.count == 3);
	assert(analysis.scratchWrites.count == 3
		&& analysis.scratchWrites.address == UINT64_C(0xeffeffffe100));
	assert(ranges.calls > analysis.fetchRangeCount);

	// The analyzer must consult the exact full fetch intervals derived from
	// all three sequential vertices and the constant zero-stride color input.
	FetchRangeReject rejectedFetch = {};
	rejectedFetch.count = analysis.drawState.fetchRangeCount;
	for (size_t i = 0; i < rejectedFetch.count; ++i)
		rejectedFetch.ranges[i] = analysis.drawState.fetchRanges[i];
	Analyzer::Analysis rejectedAnalysis = {};
	Analyzer::Report rejectedReport = {};
	assert(AnalyzeV53Clear(kV53ClearProbeBatch, dwordCount,
		AllowRangesExceptSecondFetch, &rejectedFetch, rejectedAnalysis,
		rejectedReport) == Analyzer::OwnerRejected);
	assert(rejectedFetch.rejected && rejectedReport.dwordOffset == 252);
	assert(!rejectedAnalysis.rectangleClear.valid
		&& !rejectedAnalysis.drawState.rectangleClear);

	// Clear proof is one operation and the exact V53 disabled-stage/state
	// settings are mandatory. Failed re-analysis exposes no typed clear proof.
	const auto rejectedMutation = [&](size_t dword, uint32_t value) {
		uint32_t words[sizeof(kV53ClearProbeBatch) / sizeof(uint32_t)];
		memcpy(words, kV53ClearProbeBatch, sizeof(kV53ClearProbeBatch));
		words[dword] = value;
		Analyzer::Analysis bad = {};
		Analyzer::Report badReport = {};
		assert(AnalyzeV53Clear(words, dwordCount, AllowRange, NULL, bad,
			badReport) != Analyzer::Success);
		assert(!bad.rectangleClear.valid && !bad.drawState.rectangleClear);
	};
	rejectedMutation(87, 4); // Not the typed RECTLIST state.
	rejectedMutation(125, 1); // Programmable VS enabled.
	rejectedMutation(169, 0x201); // Clip side effect/control changed.
	rejectedMutation(172, 1); // SF state no longer disabled.
	rejectedMutation(176, 0); // Raster state differs from captured clear state.
	rejectedMutation(205, UINT32_C(0x10000)); // Replication not disabled.
	rejectedMutation(153, 1); // Streamout enabled.
	rejectedMutation(107, 1); // Depth/stencil not disabled.
	rejectedMutation(211, 0); // Constant-buffer pointers not cleared.
	rejectedMutation(254, 4); // Not exactly three vertices.
	rejectedMutation(256, 2); // Not exactly one instance.
	rejectedMutation(255, 1); // Nonzero first vertex.

	uint32_t missingScoreboard[sizeof(kV53ClearProbeBatch) / sizeof(uint32_t)];
	memcpy(missingScoreboard, kV53ClearProbeBatch,
		sizeof(kV53ClearProbeBatch));
	missingScoreboard[296] = UINT32_C(0x00100000);
	Analyzer::Analysis badTerminal = {};
	Analyzer::Report badTerminalReport = {};
	assert(AnalyzeV53Clear(missingScoreboard, dwordCount, AllowRange, NULL,
		badTerminal, badTerminalReport) == Analyzer::UnsupportedPacket);
	assert(badTerminalReport.dwordOffset == 301
		&& !badTerminal.rectangleClear.valid);

	uint32_t twoClears[dwordCount + 7];
	memcpy(twoClears, kV53ClearProbeBatch, 295 * sizeof(uint32_t));
	memcpy(twoClears + 295, kV53ClearProbeBatch + 252,
		7 * sizeof(uint32_t));
	memcpy(twoClears + 302, kV53ClearProbeBatch + 295,
		(dwordCount - 295) * sizeof(uint32_t));
	Analyzer::Analysis badMulti = {};
	Analyzer::Report badMultiReport = {};
	assert(AnalyzeV53Clear(twoClears, dwordCount + 7, AllowRange, NULL,
		badMulti, badMultiReport) == Analyzer::UnsupportedPacket);
	assert(badMultiReport.dwordOffset == 295
		&& !badMulti.rectangleClear.valid);

	uint32_t missingEnd[sizeof(kV53ClearProbeBatch) / sizeof(uint32_t)];
	memcpy(missingEnd, kV53ClearProbeBatch, sizeof(kV53ClearProbeBatch));
	missingEnd[307] = 0;
	Analyzer::Analysis badEnd = {};
	Analyzer::Report badEndReport = {};
	assert(AnalyzeV53Clear(missingEnd, dwordCount, AllowRange, NULL,
		badEnd, badEndReport) == Analyzer::UnsupportedPacket);
	assert(badEndReport.dwordOffset == 301);
	assert(!badEnd.rectangleClear.valid);

	Analyzer::Analysis badScratch = {};
	Analyzer::Report badScratchReport = {};
	Analyzer::BatchView badScratchView = {UINT64_C(0xeffeffff8000),
		kV53ClearProbeBatch, sizeof(kV53ClearProbeBatch)};
	Analyzer::Workspace badScratchWorkspace;
	assert(Analyzer::Analyze(&badScratchView, 1, AllowRange, NULL,
		badScratchWorkspace, badScratch, &badScratchReport,
		Analyzer::RenderStageState::kBtpAlignment32Byte, NULL, NULL,
		UINT64_C(0xeffeffffe108)) == Analyzer::UnsupportedPacket);
	assert(badScratchReport.dwordOffset == 41
		&& !badScratch.rectangleClear.valid);
}

static void
TestCapturesRenderStageAndSbaStateAtFirstDirectDraw()
{
	uint32_t words[128] = {};
	size_t count = 0;
	MakeSbaPacket(words + count, UINT64_C(0x100000), true);
	count += 22;
	count += AppendSampledStageState(words + count, 0x1000, 0x2000);
	count += AppendSbeState(words + count, 1);
	const size_t sbeSwizOffset = count;
	count += AppendSbeSwiz(words + count);
	words[sbeSwizOffset + 1] = 1; // One fragment input selects VUE source slot 1.
	count += AppendDrawReadyGeometry(words + count);
	count += AppendDrawPacket(words + count, 1);
	words[count++] = UINT32_C(0x05000000);
	const Analyzer::BatchView view = {
		UINT64_C(0x8000), words, count * sizeof(uint32_t)
	};
	RangeLog ranges = {};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, &ranges, analysis, &report,
		Analyzer::RenderStageState::kBtpAlignment32Byte) == Analyzer::Success);
	assert(analysis.drawCount == 1);
	assert(analysis.drawState.captured && analysis.drawState.singleDirectDraw);
	assert(analysis.drawState.renderStages.vertex.stateKnown);
	assert(analysis.drawState.renderStages.vertex.enabled);
	assert(analysis.drawState.renderStages.vertex.kernelStartPointer
		== UINT64_C(0x0000000100001000));
	assert(analysis.drawState.renderStages.vertex.bindingTableEntryCount == 3);
	assert(analysis.drawState.renderStages.vertex.bindingTablePointerKnown);
	assert(analysis.drawState.renderStages.vertex.bindingTablePointerOffset
		== UINT32_C(0x2460));
	assert(analysis.drawState.renderStages.vertex.samplerPointerKnown);
	assert(analysis.drawState.renderStages.vertex.samplerStatePointerOffset
		== UINT32_C(0x12340));
	assert(analysis.drawState.renderStages.sbe.stateKnown);
	assert(analysis.drawState.renderStages.sbe.outputAttributeCount == 1);
	assert(analysis.drawState.renderStages.sbeSwiz.stateKnown);
	assert(Analyzer::RenderStageState::ValidateForDraw(
		analysis.drawState.renderStages));
	assert(analysis.drawState.renderStages.pixel.active);
	assert(analysis.drawState.renderStages.pixel.dispatchEnabled[0]);
	assert(!analysis.drawState.renderStages.pixel.dispatchEnabled[1]);
	assert(analysis.drawState.renderStages.pixel.dispatchEnabled[2]);
	assert(analysis.drawState.renderStages.pixel.kernelStartPointer[0]
		== UINT64_C(0x0000000200002000));
	assert(analysis.drawState.renderStages.pixel.bindingTablePointerOffset
		== UINT32_C(0x2480));
	assert(analysis.drawState.renderStages.pixel.samplerStatePointerOffset
		== UINT32_C(0x12400));
	assert(analysis.drawState.sourceLocations.sbaInstruction.valid);
	assert(analysis.drawState.sourceLocations.sbaInstruction.segmentIndex == 0);
	assert(analysis.drawState.sourceLocations.sbaInstruction.dwordOffset == 10);
	assert(analysis.drawState.sourceLocations.vertexKernelPointer.valid);
	assert(analysis.drawState.sourceLocations.vertexKernelPointer.dwordOffset
		== 23);
	assert(analysis.drawState.sourceLocations.pixelKernelPointer[2].valid);
	assert(analysis.drawState.sourceLocations.pixelKernelPointer[2].dwordOffset
		== 41);
	assert(analysis.drawState.sourceLocations.pixelBindingTablePointer.valid);
	assert(analysis.drawState.sourceLocations.pixelBindingTablePointer.dwordOffset
		== 46);
	assert(analysis.drawState.vertexBufferCount == 1);
	assert(analysis.drawState.vertexBuffers[0].binding == 0);
	assert(analysis.drawState.vertexBuffers[0].pointerLocation.dwordOffset == 70);
	assert(analysis.drawState.fetchRangeCount == 1);
	assert(analysis.drawState.fetchRanges[0].binding == 0);
	assert(analysis.drawState.fetchRanges[0].gpuAddress == UINT64_C(0x200010));
	assert(analysis.drawState.fetchRanges[0].byteSize == 36);
	assert((analysis.drawState.stateBaseAddress.knownBaseMask
		& Analyzer::StateBaseAddressState::kGeneralStateBase) != 0);
	assert(analysis.drawState.stateBaseAddress.values.generalState.address
		== UINT64_C(0x101000));
}

static void
TestRejectsSbeSwizzleThatEscapesTheDeclaredOutputRange()
{
	uint32_t words[160] = {};
	size_t count = 0;
	MakeSbaPacket(words + count, UINT64_C(0x100000), true);
	count += 22;
	count += AppendSampledStageState(words + count, 0x1000, 0x2000);
	count += AppendSbeState(words + count);
	const size_t swizOffset = count;
	count += AppendSbeSwiz(words + count);
	words[swizOffset + 1] = 2; // source index 2 escapes the two-slot URB read window.
	count += AppendDrawReadyGeometry(words + count);
	count += AppendDrawPacket(words + count, 1);
	words[count++] = UINT32_C(0x05000000);
	const Analyzer::BatchView view = {UINT64_C(0x8000), words,
		count * sizeof(uint32_t)};
	RangeLog ranges = {};
	Analyzer::Analysis analysis = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, &ranges, analysis, NULL,
		Analyzer::RenderStageState::kBtpAlignment32Byte)
		== Analyzer::MalformedPacket);
	assert(analysis.drawCount == 0 && !analysis.drawState.captured);
}

static void
TestRejectsReservedSbeSwizzleBits()
{
	uint32_t words[160] = {};
	size_t count = 0;
	MakeSbaPacket(words + count, UINT64_C(0x100000), true);
	count += 22;
	count += AppendSampledStageState(words + count, 0x1000, 0x2000);
	count += AppendSbeState(words + count);
	const size_t swizOffset = count;
	count += AppendSbeSwiz(words + count);
	words[swizOffset + 1] |= UINT32_C(1) << 5;
	count += AppendDrawReadyGeometry(words + count);
	count += AppendDrawPacket(words + count, 1);
	words[count++] = UINT32_C(0x05000000);
	const Analyzer::BatchView view = {UINT64_C(0x8000), words,
		count * sizeof(uint32_t)};
	RangeLog ranges = {};
	Analyzer::Analysis analysis = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, &ranges, analysis, NULL,
		Analyzer::RenderStageState::kBtpAlignment32Byte)
		== Analyzer::MalformedPacket);
	assert(analysis.drawCount == 0 && !analysis.drawState.captured);
}

static void
TestPostDrawStateUpdatesDoNotChangeCapturedSnapshot()
{
	uint32_t words[160] = {};
	size_t count = 0;
	MakeSbaPacket(words + count, UINT64_C(0x100000), true);
	count += 22;
	count += AppendSampledStageState(words + count, 0x1000, 0x2000);
	count += AppendDrawReadyGeometry(words + count);
	count += AppendDrawPacket(words + count, 1);
	MakeSbaPacket(words + count, UINT64_C(0x500000), true);
	count += 22;
	count += AppendSampledStageState(words + count, 0x9000, 0xa000);
	words[count++] = UINT32_C(0x05000000);
	const Analyzer::BatchView view = {
		UINT64_C(0x9000), words, count * sizeof(uint32_t)
	};
	RangeLog ranges = {};
	Analyzer::Analysis analysis = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, &ranges, analysis, NULL,
		Analyzer::RenderStageState::kBtpAlignment32Byte) == Analyzer::Success);
	assert(analysis.drawState.captured && analysis.drawState.singleDirectDraw);
	assert(analysis.drawState.renderStages.vertex.kernelStartPointer
		== UINT64_C(0x0000000100001000));
	assert(analysis.drawState.renderStages.pixel.kernelStartPointer[0]
		== UINT64_C(0x0000000200002000));
	assert(analysis.drawState.stateBaseAddress.values.generalState.address
		== UINT64_C(0x101000));
	assert(analysis.stateBaseAddress.values.generalState.address
		== UINT64_C(0x501000));
}

static void
TestSecondDirectDrawClearsSingleDrawProperty()
{
	uint32_t words[144] = {};
	size_t count = 0;
	count += AppendSampledStageState(words + count, 0x1000, 0x2000);
	count += AppendDrawReadyGeometry(words + count);
	count += AppendDrawPacket(words + count, 0);
	count += AppendDrawPacket(words + count, 1);
	words[count++] = UINT32_C(0x05000000);
	const Analyzer::BatchView view = {
		UINT64_C(0xa000), words, count * sizeof(uint32_t)
	};
	RangeLog ranges = {};
	Analyzer::Analysis analysis = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, &ranges, analysis, NULL,
		Analyzer::RenderStageState::kBtpAlignment32Byte) == Analyzer::Success);
	assert(analysis.drawCount == 2);
	assert(analysis.drawState.captured
		&& !analysis.drawState.singleDirectDraw);
}

static void
TestSingleDrawSnapshotDoesNotClaimReadinessWhenStateIsMissing()
{
	uint32_t words[64] = {};
	size_t count = AppendDrawReadyGeometry(words);
	count += AppendDrawPacket(words + count, 0);
	words[count++] = UINT32_C(0x05000000);
	const Analyzer::BatchView view = {
		UINT64_C(0xa800), words, count * sizeof(uint32_t)
	};
	RangeLog ranges = {};
	Analyzer::Analysis analysis = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, &ranges, analysis)
		== Analyzer::Success);
	assert(analysis.drawState.captured);
	assert(analysis.drawState.singleDirectDraw);
	assert(analysis.drawState.stateBaseAddress.knownBaseMask == 0);
	assert(analysis.drawState.stateBaseAddress.knownSizeMask == 0);
	assert(!analysis.drawState.renderStages.vertex.stateKnown);
	assert(!analysis.drawState.renderStages.pixel.stateKnown);
	assert(!analysis.drawState.renderStages.hull.stateKnown);
	assert(!analysis.drawState.renderStages.domain.stateKnown);
	assert(!analysis.drawState.renderStages.geometry.stateKnown);
}

static void
TestSnapshotRecordsExplicitlyDisabledUnsupportedStages()
{
	uint32_t words[96] = {};
	size_t count = AppendDisabledUnsupportedStages(words);
	count += AppendDrawReadyGeometry(words + count);
	count += AppendDrawPacket(words + count, 0);
	words[count++] = UINT32_C(0x05000000);
	const Analyzer::BatchView view = {
		UINT64_C(0xa900), words, count * sizeof(uint32_t)
	};
	RangeLog ranges = {};
	Analyzer::Analysis analysis = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, &ranges, analysis)
		== Analyzer::Success);
	assert(analysis.drawState.captured && analysis.drawState.singleDirectDraw);
	assert(analysis.drawState.renderStages.hull.stateKnown);
	assert(!analysis.drawState.renderStages.hull.enabled);
	assert(analysis.drawState.renderStages.domain.stateKnown);
	assert(!analysis.drawState.renderStages.domain.enabled);
	assert(analysis.drawState.renderStages.geometry.stateKnown);
	assert(!analysis.drawState.renderStages.geometry.enabled);
}

static void
TestBtpPacketRequiresExplicitAlignmentMode()
{
	uint32_t words[96] = {};
	size_t count = AppendStagePointer(words, UINT32_C(0x78260000),
		UINT32_C(0x2460));
	count += AppendDrawReadyGeometry(words + count);
	count += AppendDrawPacket(words + count, 0);
	words[count++] = UINT32_C(0x05000000);
	const Analyzer::BatchView view = {
		UINT64_C(0xb000), words, count * sizeof(uint32_t)
	};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis, &report)
		== Analyzer::MalformedPacket);
	assert(report.dwordOffset == 0 && report.packet == UINT32_C(0x78260000));
	assert(analysis.drawCount == 0 && !analysis.drawState.captured);
}

static void
TestCarriesStateAcrossExactPrimaryChainAndChecksFetchRange()
{
	uint32_t first[32] = {};
	uint32_t second[16] = {};
	const size_t firstCount = AppendVertexInputState(first, 0x200000, 16);
	first[firstCount] = UINT32_C(0x18800101);
	first[firstCount + 1] = UINT32_C(0x00200000);
	first[firstCount + 2] = 0;
	const size_t secondCount = AppendDraw(second, 1, 3);
	second[secondCount] = UINT32_C(0x05000000);
	const Analyzer::BatchView views[] = {
		{UINT64_C(0x1000), first, (firstCount + 3) * sizeof(uint32_t)},
		{UINT64_C(0x200000), second, (secondCount + 1) * sizeof(uint32_t)}
	};

	RangeLog ranges = {};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	assert(Analyzer::Analyze(views, 2, AllowRange, &ranges, analysis,
		&report) == Analyzer::Success);
	assert(report.result == Analyzer::Success);
	assert(analysis.drawCount == 1);
	assert(analysis.topologyKnown && analysis.topology == 4);
	assert(analysis.fetchRangeCount == 1);
	assert(ranges.calls == 1);
	assert(ranges.address == 0x200010 && ranges.byteCount == 36);
}

static void
TestDoesNotCarryStateBetweenAnalysisCallsAndZerosFailureOutput()
{
	uint32_t complete[48] = {};
	size_t count = AppendVertexInputState(complete, UINT64_C(0x200000), 16);
	count += AppendDraw(complete + count, 0, 3);
	complete[count++] = UINT32_C(0x05000000);
	const Analyzer::BatchView completeView = {
		UINT64_C(0x4000), complete, count * sizeof(uint32_t)
	};
	Analyzer::Workspace workspace;
	Analyzer::Analysis analysis = {};
	RangeLog ranges = {};
	assert(Analyzer::Analyze(&completeView, 1, AllowRange, &ranges, workspace,
		analysis) == Analyzer::Success);
	assert(analysis.drawCount == 1 && analysis.drawState.captured);
	assert(ranges.calls == 1);

	uint32_t draw[11] = {};
	AppendDraw(draw, 0, 3);
	draw[10] = UINT32_C(0x05000000);
	const Analyzer::BatchView view = {
		UINT64_C(0x3000), draw, sizeof(draw)
	};
	Analyzer::Report report = {};
	ranges = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, &ranges, workspace, analysis,
		&report) == Analyzer::IncompleteState);
	assert(report.result == Analyzer::IncompleteState);
	assert(report.segmentIndex == 0 && report.dwordOffset == 0);
	assert(analysis.drawCount == 0);
	assert(ranges.calls == 0);

	assert(Analyzer::Analyze(&completeView, 1, AllowRange, &ranges, workspace,
		analysis) == Analyzer::Success);
	assert(analysis.drawCount == 1 && analysis.drawState.captured);
	assert(ranges.calls == 1);
}

static void
TestRejectsOverlappingSourceRangesAndWrongChainTarget()
{
	uint32_t first[] = {UINT32_C(0x18800101), 0x2000, 0,
		UINT32_C(0x00000000)};
	uint32_t second[] = {UINT32_C(0x05000000)};
	Analyzer::BatchView overlap[] = {
		{UINT64_C(0x1000), first, sizeof(first)},
		{UINT64_C(0x1008), second, sizeof(second)}
	};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	assert(Analyzer::Analyze(overlap, 2, AllowRange, NULL, analysis,
		&report) == Analyzer::OverlappingSourceRange);
	assert(report.segmentIndex == 1);

	Analyzer::BatchView wrongTarget[] = {
		{UINT64_C(0x1000), first, 3 * sizeof(uint32_t)},
		{UINT64_C(0x3000), second, sizeof(second)}
	};
	assert(Analyzer::Analyze(wrongTarget, 2, AllowRange, NULL, analysis,
		&report) == Analyzer::InvalidChain);
	assert(report.segmentIndex == 0 && report.dwordOffset == 0);
}

static void
TestMatchesBatchValidatorZeroPaddingContract()
{
	uint32_t first[] = {UINT32_C(0x18800101), UINT32_C(0x2000), 0, 0};
	uint32_t second[] = {UINT32_C(0x05000000)};
	Analyzer::BatchView views[] = {
		{UINT64_C(0x1000), first, 3 * sizeof(uint32_t)},
		{UINT64_C(0x2000), second, sizeof(second)}
	};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	assert(Analyzer::Analyze(views, 2, AllowRange, NULL, analysis,
		&report) == Analyzer::Success);
	assert(analysis.packetCount == 2);

	views[0].byteCount = sizeof(first);
	assert(Analyzer::Analyze(views, 2, AllowRange, NULL, analysis,
		&report) == Analyzer::Success);
	assert(analysis.packetCount == 3);

	first[3] = 1;
	assert(Analyzer::Analyze(views, 2, AllowRange, NULL, analysis,
		&report) == Analyzer::InvalidChain);
	assert(analysis.packetCount == 0);
	assert(report.dwordOffset == 3 && report.packet == 1);

	first[3] = 0;
	uint32_t twoPads[] = {UINT32_C(0x18800101), UINT32_C(0x2000), 0, 0, 0};
	views[0].dwords = twoPads;
	views[0].byteCount = sizeof(twoPads);
	assert(Analyzer::Analyze(views, 2, AllowRange, NULL, analysis,
		&report) == Analyzer::InvalidChain);
	assert(report.dwordOffset == 4 && report.packet == 0);

	first[2] = UINT32_C(1) << 16;
	views[0].dwords = first;
	views[0].byteCount = 3 * sizeof(uint32_t);
	assert(Analyzer::Analyze(views, 2, AllowRange, NULL, analysis,
		&report) == Analyzer::InvalidAddress);

	uint32_t topologyOnly[] = {
		UINT32_C(0x784b0000), 4, UINT32_C(0x05000000)
	};
	const Analyzer::BatchView topologyView = {
		UINT64_C(0x3000), topologyOnly, sizeof(topologyOnly)
	};
	assert(Analyzer::Analyze(&topologyView, 1, AllowRange, NULL, analysis,
		&report) == Analyzer::Success);
	assert(analysis.drawCount == 0 && analysis.topologyKnown
		&& analysis.topology == 4);
}

static void
TestAppliesRepeatedPartialVertexBufferUpdatesAndDynamicFormats()
{
	uint32_t words[96] = {};
	size_t count = AppendTwoBindingState(words);
	count += AppendDraw(words + count, 1, 2);
	count += AppendVertexBuffer(words + count, 0, UINT64_C(0x400000), 128,
		32);
	count += AppendTwoVertexElements(words + count, 133, 133);
	count += AppendDraw(words + count, 2, 2);
	words[count++] = UINT32_C(0x05000000);
	const Analyzer::BatchView view = {
		UINT64_C(0x4000), words, count * sizeof(uint32_t)
	};
	RangeLog ranges = {};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, &ranges, analysis,
		&report) == Analyzer::Success);
	assert(analysis.drawCount == 2 && analysis.fetchRangeCount == 4);
	assert(ranges.calls == 4);
	assert(ranges.addresses[0] == UINT64_C(0x200010)
		&& ranges.byteCounts[0] == 20);
	assert(ranges.addresses[1] == UINT64_C(0x300018)
		&& ranges.byteCounts[1] == 32);
	assert(ranges.addresses[2] == UINT64_C(0x400040)
		&& ranges.byteCounts[2] == 40);
	assert(ranges.addresses[3] == UINT64_C(0x300030)
		&& ranges.byteCounts[3] == 32);
	assert(analysis.drawState.vertexBufferCount == 2);
	assert(analysis.drawState.vertexBuffers[0].binding == 0);
	assert(analysis.drawState.vertexBuffers[0].pointerLocation.dwordOffset == 2);
	assert(analysis.drawState.vertexBuffers[0].sizeLocation.dwordOffset == 4);
	assert(analysis.drawState.vertexBuffers[1].binding == 1);
	assert(analysis.drawState.vertexBuffers[1].pointerLocation.dwordOffset == 7);
	assert(analysis.drawState.vertexBuffers[1].sizeLocation.dwordOffset == 9);
}

static void
TestAppliesSbaModifyEnableStateAcrossFollowupPacket()
{
	uint32_t words[45] = {};
	MakeSbaPacket(words, UINT64_C(0x100000), true);
	MakeSbaPacket(words + 22, UINT64_C(0x500000), false);
	words[22 + 3] = UINT32_C(0x66) << 16;
	words[22 + 12] = UINT32_C(0x65432) << 12;
	words[22 + 18] = UINT32_C(0x12345) << 12;
	words[44] = UINT32_C(0x05000000);
	const Analyzer::BatchView view = {
		UINT64_C(0x5000), words, sizeof(words)
	};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis,
		&report) == Analyzer::Success);
	const Analyzer::StateBaseAddressState& sba = analysis.stateBaseAddress;
	assert((sba.knownBaseMask
		& Analyzer::StateBaseAddressState::kGeneralStateBase) != 0);
	assert(sba.values.generalState.address == UINT64_C(0x101000));
	assert(sba.values.generalState.mocs == 0x11);
	assert(!sba.values.generalState.modifyEnable);
	assert((sba.knownSizeMask
		& Analyzer::StateBaseAddressState::kGeneralStateSize) != 0);
	assert(sba.values.generalStateSizeUnits == 0x12345);
	assert(!sba.values.generalStateSizeModifyEnable);
	assert(sba.values.statelessDataPortMocs == 0x66);
	assert(sba.statelessDataPortMocsKnown);
	assert(sba.values.bindlessSurfaceSizeRaw == 0x12345);
	assert(sba.bindlessSurfaceSizeKnown);
}

static void
TestRejectsMalformedUnsupportedAndOwnerRejectedPacketsAtomically()
{
	uint32_t words[32] = {};
	size_t count = AppendVertexInputState(words, UINT64_C(0x200000), 16);
	count += AppendDraw(words + count, 0, 3);
	words[count++] = UINT32_C(0x05000000);
	const Analyzer::BatchView view = {
		UINT64_C(0x6000), words, count * sizeof(uint32_t)
	};
	RangeLog ranges = {};
	ranges.reject = true;
	Analyzer::Analysis analysis = {};
	analysis.drawCount = 100;
	Analyzer::Report report = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, &ranges, analysis,
		&report) == Analyzer::OwnerRejected);
	assert(report.segmentIndex == 0 && report.dwordOffset == count - 11);
	assert(report.packet == UINT32_C(0x7b000808));
	assert(analysis.drawCount == 0 && analysis.packetCount == 0);

	uint32_t unsupported[] = {UINT32_C(0x790d0002), 0, 0, 0,
		UINT32_C(0x05000000)};
	const Analyzer::BatchView unsupportedView = {
		UINT64_C(0x7000), unsupported, sizeof(unsupported)
	};
	assert(Analyzer::Analyze(&unsupportedView, 1, AllowRange, NULL, analysis,
		&report) == Analyzer::UnsupportedPacket);
	assert(report.dwordOffset == 0 && report.packet == unsupported[0]);
	assert(analysis.drawCount == 0 && analysis.packetCount == 0);

	uint32_t truncated[] = {UINT32_C(0x7b000808), 0, 3};
	const Analyzer::BatchView truncatedView = {
		UINT64_C(0x8000), truncated, sizeof(truncated)
	};
	assert(Analyzer::Analyze(&truncatedView, 1, AllowRange, NULL, analysis,
		&report) == Analyzer::MalformedPacket);
	assert(report.dwordOffset == 0 && analysis.packetCount == 0);

	uint32_t predicated[32] = {};
	size_t predicatedCount = AppendVertexInputState(predicated,
		UINT64_C(0x200000), 16);
	predicatedCount += AppendDraw(predicated + predicatedCount, 0, 3);
	predicated[predicatedCount - 10] |= UINT32_C(1) << 8;
	predicated[predicatedCount++] = UINT32_C(0x05000000);
	const Analyzer::BatchView predicatedView = {
		UINT64_C(0x9000), predicated, predicatedCount * sizeof(uint32_t)
	};
	assert(Analyzer::Analyze(&predicatedView, 1, AllowRange, NULL, analysis,
		&report) == Analyzer::UnsupportedPacket);
	assert(report.packet == UINT32_C(0x7b000908));

	uint32_t instanced[32] = {};
	size_t instancedCount = AppendVertexInputState(instanced,
		UINT64_C(0x200000), 16);
	instanced[9] |= UINT32_C(1) << 8;
	instancedCount += AppendDraw(instanced + instancedCount, 0, 3);
	instanced[instancedCount++] = UINT32_C(0x05000000);
	const Analyzer::BatchView instancedView = {
		UINT64_C(0xa000), instanced, instancedCount * sizeof(uint32_t)
	};
	assert(Analyzer::Analyze(&instancedView, 1, AllowRange, NULL, analysis,
		&report) == Analyzer::UnsupportedPacket);
	assert(report.packet == UINT32_C(0x7b000808));

	uint32_t unsupportedDraw[32] = {};
	size_t unsupportedDrawCount = AppendVertexInputState(unsupportedDraw,
		UINT64_C(0x200000), 16);
	unsupportedDrawCount += AppendDraw(unsupportedDraw + unsupportedDrawCount,
		0, 3);
	unsupportedDraw[unsupportedDrawCount - 10 + 1] = UINT32_C(1) << 8;
	unsupportedDraw[unsupportedDrawCount++] = UINT32_C(0x05000000);
	const Analyzer::BatchView indexedView = {
		UINT64_C(0xb000), unsupportedDraw,
		unsupportedDrawCount * sizeof(uint32_t)
	};
	assert(Analyzer::Analyze(&indexedView, 1, AllowRange, NULL, analysis,
		&report) == Analyzer::IncompleteState);
	assert(report.packet == UINT32_C(0x7b000808));

	unsupportedDraw[18] |= UINT32_C(1) << 9;
	const Analyzer::BatchView indirectView = {
		UINT64_C(0xc000), unsupportedDraw,
		unsupportedDrawCount * sizeof(uint32_t)
	};
	assert(Analyzer::Analyze(&indirectView, 1, AllowRange, NULL, analysis,
		&report) == Analyzer::UnsupportedPacket);
	assert(report.packet == UINT32_C(0x7b000a08));

	uint32_t noopRegisterWrite[] = {
		UINT32_C(0x00400000), UINT32_C(0x05000000)
	};
	const Analyzer::BatchView noopView = {
		UINT64_C(0xd000), noopRegisterWrite, sizeof(noopRegisterWrite)
	};
	assert(Analyzer::Analyze(&noopView, 1, AllowRange, NULL, analysis,
		&report) == Analyzer::UnsupportedPacket);
}

static void
TestRejectsPacketAndDrawCapacityEdges()
{
	uint32_t packets[Analyzer::kMaxPackets + 1] = {};
	packets[Analyzer::kMaxPackets] = UINT32_C(0x05000000);
	const Analyzer::BatchView packetView = {
		UINT64_C(0x9000), packets, sizeof(packets)
	};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	assert(Analyzer::Analyze(&packetView, 1, AllowRange, NULL, analysis,
		&report) == Analyzer::CapacityExceeded);
	assert(report.dwordOffset == Analyzer::kMaxPackets);
	assert(analysis.packetCount == 0);

	uint32_t drawWords[768] = {};
	size_t count = AppendVertexInputState(drawWords, UINT64_C(0x200000), 16);
	for (size_t i = 0; i < Analyzer::kMaxDraws + 1; ++i)
		count += AppendDraw(drawWords + count, 0, 1);
	drawWords[count++] = UINT32_C(0x05000000);
	const Analyzer::BatchView drawView = {
		UINT64_C(0xa000), drawWords, count * sizeof(uint32_t)
	};
	RangeLog ranges = {};
	assert(Analyzer::Analyze(&drawView, 1, AllowRange, &ranges, analysis,
		&report) == Analyzer::CapacityExceeded);
	assert(report.dwordOffset == 18 + Analyzer::kMaxDraws * 10);
	assert(ranges.calls == Analyzer::kMaxDraws);
	assert(analysis.drawCount == 0 && analysis.fetchRangeCount == 0);

	Analyzer::BatchView tooManySegments[Analyzer::kMaxSegments + 1] = {};
	assert(Analyzer::Analyze(tooManySegments, Analyzer::kMaxSegments + 1,
		AllowRange, NULL, analysis, &report) == Analyzer::CapacityExceeded);
	assert(report.segmentIndex == Analyzer::kMaxSegments);
	assert(analysis.packetCount == 0);

	uint32_t tooManyDwords[Analyzer::kMaxDwords + 1] = {};
	tooManyDwords[Analyzer::kMaxDwords] = UINT32_C(0x05000000);
	const Analyzer::BatchView dwordView = {
		UINT64_C(0xb000), tooManyDwords, sizeof(tooManyDwords)
	};
	assert(Analyzer::Analyze(&dwordView, 1, AllowRange, NULL, analysis,
		&report) == Analyzer::CapacityExceeded);
	assert(report.dwordOffset == Analyzer::kMaxDwords);
	assert(report.packet == UINT32_C(0x05000000));
	assert(analysis.packetCount == 0);
}

static void
TestRejectsInvalidSourceAlignmentRangeAndHostPointerOverflow()
{
	uint32_t end[] = {UINT32_C(0x05000000)};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	Analyzer::BatchView view = {UINT64_C(0x1004), end, sizeof(end)};
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis,
		&report) == Analyzer::InvalidAddress);
	view.sourceGpuAddress = (UINT64_C(1) << 48) - 8;
	view.byteCount = 16;
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis,
		&report) == Analyzer::InvalidAddress);
	view.sourceGpuAddress = UINT64_C(0x1000);
	view.dwords = (const uint32_t*)(UINTPTR_MAX - 3);
	view.byteCount = 8;
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis,
		&report) == Analyzer::InvalidArgument);
	assert(analysis.packetCount == 0);
}

static void
TestRejectsVertexInputRecordAndGeometryElementCapacityEdges()
{
	uint32_t tooManyBuffers[257] = {};
	tooManyBuffers[0] = UINT32_C(0x780800ff);
	for (size_t i = 1; i < sizeof(tooManyBuffers) / sizeof(tooManyBuffers[0]);
		i += 4) {
		tooManyBuffers[i] = UINT32_C(1) << 16;
	}
	Analyzer::BatchView bufferView = {
		UINT64_C(0xc000), tooManyBuffers, sizeof(tooManyBuffers)
	};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	assert(Analyzer::Analyze(&bufferView, 1, AllowRange, NULL, analysis,
		&report) == Analyzer::CapacityExceeded);
	assert(report.dwordOffset == 0 && analysis.packetCount == 0);

	uint32_t words[256] = {};
	size_t count = AppendVertexBuffer(words, 0, UINT64_C(0x200000), 256, 16);
	words[count++] = UINT32_C(0x78090041); // 33 two-dword VE records
	for (size_t i = 0; i < 33; ++i) {
		AppendVertexElement(words + count, 0, 216);
		count += 2;
	}
	for (size_t i = 0; i < 33; ++i) {
		words[count++] = UINT32_C(0x78490001);
		words[count++] = (uint32_t)i;
		words[count++] = 1;
	}
	words[count++] = UINT32_C(0x784a0000);
	words[count++] = 0;
	words[count++] = UINT32_C(0x78560001);
	words[count++] = 0;
	words[count++] = 0;
	words[count++] = UINT32_C(0x784b0000);
	words[count++] = 4;
	count += AppendDraw(words + count, 0, 1);
	words[count++] = UINT32_C(0x05000000);
	const Analyzer::BatchView elementView = {
		UINT64_C(0xd000), words, count * sizeof(uint32_t)
	};
	RangeLog ranges = {};
	assert(Analyzer::Analyze(&elementView, 1, AllowRange, &ranges, analysis,
		&report) == Analyzer::CapacityExceeded);
	assert(report.packet == UINT32_C(0x7b000808));
	assert(ranges.calls == 0 && analysis.drawCount == 0);
}


static void
TestValidatesVertexFetchControls()
{
	uint32_t words[40] = {};
	size_t count = AppendVertexInputState(words, UINT64_C(0x200000), 16);
	const size_t vfOffset = count;
	words[count++] = UINT32_C(0x780c0000);
	words[count++] = 0;
	count += AppendDraw(words + count, 1, 3);
	words[count++] = UINT32_C(0x05000000);
	const Analyzer::BatchView view = {
		UINT64_C(0x9000), words, count * sizeof(uint32_t)
	};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};

	// Cut Index is a full dword and has no effect with both enables clear.
	const uint32_t cutIndices[] = {0, 0xff, 0xffff, UINT32_MAX, 0x05000000};
	for (uint32_t cutIndex : cutIndices) {
		words[vfOffset + 1] = cutIndex;
		assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis,
			&report) == Analyzer::Success);
		assert(analysis.drawCount == 1 && analysis.drawState.fetchRangeCount == 1);
		assert(analysis.drawState.fetchRanges[0].gpuAddress == UINT64_C(0x200010));
		assert(analysis.drawState.fetchRanges[0].byteSize == 36);
	}

	// Indexed cut, sequential cut and VertexID offset are independently
	// unsupported in this draw subset.
	const uint32_t unsupportedFlags[] = {0x100, 0x400, 0x800};
	for (uint32_t flag : unsupportedFlags) {
		words[vfOffset] = UINT32_C(0x780c0000) | flag;
		assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis,
			&report) == Analyzer::UnsupportedPacket);
		assert(report.dwordOffset == vfOffset && report.packet == words[vfOffset]);
		assert(analysis.drawCount == 0);
	}

	const uint32_t malformedHeaders[] = {0x780c0001, 0x780c1000, 0x780c8000};
	for (uint32_t header : malformedHeaders) {
		words[vfOffset] = header;
		assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis,
			&report) == Analyzer::MalformedPacket);
		assert(report.dwordOffset == vfOffset && report.packet == header);
	}

	words[vfOffset] = UINT32_C(0x780c0000);
	const Analyzer::BatchView truncated = {
		view.sourceGpuAddress, words, (vfOffset + 1) * sizeof(uint32_t)
	};
	assert(Analyzer::Analyze(&truncated, 1, AllowRange, NULL, analysis,
		&report) == Analyzer::MalformedPacket);
	assert(report.dwordOffset == vfOffset && report.packet == words[vfOffset]);
}


static void
TestTracksVertexFetchComponentPacking()
{
	uint32_t words[48] = {};
	size_t count = AppendVertexInputState(words, UINT64_C(0x200000), 16);
	const size_t packingOffset = count;
	words[count++] = UINT32_C(0x78550003);
	words[count++] = 7;
	words[count++] = 0;
	words[count++] = 0;
	words[count++] = 0;
	const size_t vfOffset = count;
	words[count++] = UINT32_C(0x780c0200);
	words[count++] = 0xffff;
	const size_t drawOffset = count;
	count += AppendDraw(words + count, 1, 3);
	words[count++] = UINT32_C(0x05000000);
	const Analyzer::BatchView view = {
		UINT64_C(0x9000), words, count * sizeof(uint32_t)
	};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};

	// ANV sends the packing masks before enabling component packing.
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis, &report)
		== Analyzer::Success);
	assert(analysis.drawState.fetchRangeCount == 1);
	assert(analysis.drawState.fetchRanges[0].byteSize == 36);

	// Each of the 32 vertex-element masks is a full nibble. The memory
	// bounds remain those of the entire vertex element.
	words[packingOffset + 1] = UINT32_C(0x12345678);
	words[packingOffset + 2] = UINT32_C(0x05000000);
	words[packingOffset + 3] = UINT32_C(0x9abcdef0);
	words[packingOffset + 4] = UINT32_MAX;
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis, &report)
		== Analyzer::Success);
	assert(analysis.drawState.fetchRangeCount == 1);
	assert(analysis.drawState.fetchRanges[0].gpuAddress == UINT64_C(0x200010));
	assert(analysis.drawState.fetchRanges[0].byteSize == 36);

	words[packingOffset] = UINT32_C(0x78550002);
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis, &report)
		== Analyzer::MalformedPacket);
	assert(report.dwordOffset == packingOffset);
	words[packingOffset] = UINT32_C(0x78550103);
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis, &report)
		== Analyzer::MalformedPacket);
	assert(report.dwordOffset == packingOffset);

	words[packingOffset] = UINT32_C(0x78550003);
	const Analyzer::BatchView truncated = {
		view.sourceGpuAddress, words, (packingOffset + 4) * sizeof(uint32_t)
	};
	assert(Analyzer::Analyze(&truncated, 1, AllowRange, NULL, analysis, &report)
		== Analyzer::MalformedPacket);
	assert(report.dwordOffset == packingOffset);

	// Supplying only VF cannot borrow packing state from an earlier batch.
	memset(words + packingOffset, 0, 5 * sizeof(uint32_t));
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis, &report)
		== Analyzer::IncompleteState);
	assert(report.dwordOffset == drawOffset && analysis.drawCount == 0);

	words[vfOffset] = UINT32_C(0x780c0000);
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis, &report)
		== Analyzer::Success);
}


static void
TestAnalyzesBoundedIndexedDirectDraw()
{
	uint32_t words[64] = {};
	size_t count = AppendVertexInputState(words, UINT64_C(0x200000), 16);
	words[count++] = UINT32_C(0x78550003);
	words[count++] = 1;
	words[count++] = 0;
	words[count++] = 0;
	words[count++] = 0;
	words[count++] = UINT32_C(0x780c0200);
	words[count++] = 0xffff;
	const size_t indexStateOffset = count;
	count += AppendIndexBuffer(words + count, UINT64_C(0x400000), 8, 1);
	const size_t drawOffset = count;
	count += AppendIndexedDraw(words + count, 1, 3, 0);
	words[count++] = UINT32_C(0x05000000);
	const Analyzer::BatchView view = {
		UINT64_C(0x9000), words, count * sizeof(uint32_t)
	};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	uint8_t indexBytes[] = {1, 0, 2, 0, 3, 0};
	const IndexSnapshotFixture indexSnapshot = {
		UINT64_C(0x400002), indexBytes, sizeof(indexBytes)
	};
	RangeLog ranges = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, &ranges, analysis, &report,
		Analyzer::RenderStageState::kBtpAlignmentUnknown, ReadIndexSnapshot,
		(void*)&indexSnapshot) == Analyzer::Success);
	assert(analysis.drawCount == 1 && analysis.drawState.singleDirectDraw);
	assert(analysis.drawState.indexed);
	assert(analysis.drawState.indexRange.gpuAddress == UINT64_C(0x400002));
	assert(analysis.drawState.indexRange.byteSize == 6);
	assert(analysis.drawState.fetchRangeCount == 1);
	assert(analysis.drawState.fetchRanges[0].gpuAddress == UINT64_C(0x200010));
	assert(analysis.drawState.fetchRanges[0].byteSize == 36);
	assert(ranges.calls == 2);
	assert(ranges.addresses[0] == UINT64_C(0x400002)
		&& ranges.byteCounts[0] == sizeof(indexBytes));
	assert(ranges.addresses[1] == UINT64_C(0x200010)
		&& ranges.byteCounts[1] == 36);

	uint32_t dwordIndexed[64];
	memcpy(dwordIndexed, words, count * sizeof(uint32_t));
	dwordIndexed[indexStateOffset + 1] &= ~(UINT32_C(3) << 8);
	dwordIndexed[indexStateOffset + 1] |= UINT32_C(2) << 8;
	dwordIndexed[indexStateOffset + 4] = 16;
	const uint8_t dwordIndices[] = {
		1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0
	};
	const IndexSnapshotFixture dwordIndexSnapshot = {
		UINT64_C(0x400004), dwordIndices, sizeof(dwordIndices)
	};
	const Analyzer::BatchView dwordIndexedView = {
		UINT64_C(0x9000), dwordIndexed, count * sizeof(uint32_t)
	};
	assert(Analyzer::Analyze(&dwordIndexedView, 1, AllowRange, NULL, analysis,
		&report, Analyzer::RenderStageState::kBtpAlignmentUnknown,
		ReadIndexSnapshot, (void*)&dwordIndexSnapshot)
		== Analyzer::Success);
	assert(analysis.drawState.indexBuffer.buffer.indexSize == 4);
	assert(analysis.drawState.indexRange.gpuAddress == UINT64_C(0x400004)
		&& analysis.drawState.indexRange.byteSize == 12);

	Analyzer::Analysis rejected = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, rejected, &report)
		== Analyzer::IndexSnapshotUnavailable);
	assert(rejected.drawCount == 0 && !rejected.drawState.captured);

	uint32_t malformed[64];
	memcpy(malformed, words, count * sizeof(uint32_t));
	malformed[indexStateOffset + 1] &= ~(UINT32_C(3) << 8);
	const Analyzer::BatchView malformedView = {
		UINT64_C(0x9000), malformed, count * sizeof(uint32_t)
	};
	assert(Analyzer::Analyze(&malformedView, 1, AllowRange, NULL, rejected,
		&report) == Analyzer::UnsupportedPacket);

	memcpy(malformed, words, count * sizeof(uint32_t));
	malformed[indexStateOffset + 4] = 2;
	assert(Analyzer::Analyze(&malformedView, 1, AllowRange, NULL, rejected,
		&report, Analyzer::RenderStageState::kBtpAlignmentUnknown,
		ReadIndexSnapshot, (void*)&indexSnapshot) == Analyzer::InvalidGeometry);

	indexBytes[4] = 7;
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, rejected, &report,
		Analyzer::RenderStageState::kBtpAlignmentUnknown, ReadIndexSnapshot,
		(void*)&indexSnapshot) == Analyzer::InvalidGeometry);
	indexBytes[4] = 3;

	memcpy(malformed, words, count * sizeof(uint32_t));
	malformed[drawOffset + 3] = 4;
	const Analyzer::BatchView outOfBoundsView = {
		UINT64_C(0x9000), malformed, count * sizeof(uint32_t)
	};
	assert(Analyzer::Analyze(&outOfBoundsView, 1, AllowRange, NULL, rejected,
		&report, Analyzer::RenderStageState::kBtpAlignmentUnknown,
		ReadIndexSnapshot, (void*)&indexSnapshot) == Analyzer::InvalidGeometry);
}

static void
TestRejectsActiveDepthStencilStatesAndAcceptsDisabled()
{
	const uint32_t depthStateWords[] = {UINT32_C(0x1), UINT32_C(0x53),
		UINT32_C(0xf3)};
	const auto analyze = [](uint32_t depthState,
		Analyzer::Report& report) {
		uint32_t words[128] = {};
		MakeSbaPacket(words, UINT64_C(0x100000), true);
		words[13] = 0x1001;
		size_t count = 22;
		const uint32_t clip[] = {
			0x78120002, 0x00040400, 0xd4000001, 0x0003ffe0
		};
		memcpy(words + count, clip, sizeof(clip));
		count += sizeof(clip) / sizeof(clip[0]);
		const uint32_t fixedState[] = {
			0x781e0003, 0, 0, 0, 0,
			0x784e0002, depthState, 0, 0,
			0x786c0004, 0x10000, 0, 0, 0, 0,
			0x786d1100, 4
		};
		memcpy(words + count, fixedState, sizeof(fixedState));
		const size_t depthStateOffset = count + 5;
		count += sizeof(fixedState) / sizeof(fixedState[0]);
		for (unsigned i = 0; i < Analyzer::DrawDynamicPolicy::kCount; ++i) {
			const auto descriptor = Analyzer::DrawDynamicPolicy::Describe(
				(Analyzer::DrawDynamicPolicy::Kind)i);
			words[count++] = descriptor.packet;
			words[count++] = (128 * i) | descriptor.flags;
		}
		count += AppendDrawReadyGeometry(words + count);
		count += AppendDrawPacket(words + count, 1);
		words[count++] = UINT32_C(0x05000000);

		const Analyzer::BatchView view = {
			UINT64_C(0x8000), words, count * sizeof(uint32_t)
		};
		Analyzer::Analysis analysis = {};
		const Analyzer::Result result = Analyzer::Analyze(&view, 1, AllowRange,
			NULL, analysis, &report, Analyzer::RenderStageState::kBtpAlignment32Byte);
		if (result == Analyzer::UnsupportedPacket)
			assert(report.packet == UINT32_C(0x784e0002)
				&& report.dwordOffset == depthStateOffset);
		else
			assert(result == Analyzer::Success && analysis.drawState.captured);
		return result;
	};
	for (size_t i = 0; i < sizeof(depthStateWords) / sizeof(depthStateWords[0]); ++i) {
		Analyzer::Report report = {};
		assert(analyze(depthStateWords[i], report)
			== Analyzer::UnsupportedPacket);
	}
	Analyzer::Report disabledReport = {};
	assert(analyze(0, disabledReport) == Analyzer::Success);
}

static void
TestCapturedSourceOverBlendSnapshot()
{
	uint32_t words[96] = {};
	size_t count = AppendDrawReadyGeometry(words);
	const size_t blend = count;
	words[count++] = UINT32_C(0x784d0000);
	words[count++] = UINT32_C(0x6198e680);
	count += AppendDrawPacket(words + count, 0);
	words[count++] = UINT32_C(0x05000000);
	const Analyzer::BatchView view = {UINT64_C(0xa900), words,
		count * sizeof(uint32_t)};
	RangeLog ranges = {};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, &ranges, analysis, &report)
		== Analyzer::Success);

	assert(analysis.drawState.psBlendKnown
		&& analysis.drawState.psBlend == UINT32_C(0x6198e680));
	const uint32_t unsupported[] = {UINT32_C(0x80000000), UINT32_C(0x00000100),
		UINT32_C(0x00004000), UINT32_C(0x00000200), UINT32_C(0x00000080)};
	for (uint32_t bit : unsupported) {
		words[blend + 1] = UINT32_C(0x6198e680) ^ bit;
		assert(Analyzer::Analyze(&view, 1, AllowRange, &ranges, analysis, &report)
			== Analyzer::UnsupportedPacket);
		assert(report.dwordOffset == blend && report.packet == UINT32_C(0x784d0000));
	}
	// A later opaque state must not replace the controls captured at this draw.
	words[blend + 1] = UINT32_C(0x6198e680);
	words[count - 1] = UINT32_C(0x784d0000);
	words[count++] = UINT32_C(0x418c6200);
	words[count++] = UINT32_C(0x05000000);
	const Analyzer::BatchView after = {view.sourceGpuAddress, words,
		count * sizeof(uint32_t)};
	assert(Analyzer::Analyze(&after, 1, AllowRange, &ranges, analysis, &report)
		== Analyzer::Success);
	assert(analysis.drawState.psBlendKnown
		&& analysis.drawState.psBlend == UINT32_C(0x6198e680));
}

static void
TestVertexWindows()
{
	Analyzer::VertexWindows windows = {};
	Analyzer::RenderStageState::SbeState sbe = {};
	for (unsigned offset = 0; offset < 64; ++offset) {
		for (unsigned length = 0; length < 64; ++length) {
			const unsigned start = (offset + length) & 31;
			const size_t end = 32 * (offset + length);
			windows.Set((start << 20) | (length << 11) | (offset << 4), 0);
			assert(windows.dispatchStart == start && windows.inputOffset == offset
				&& windows.inputLength == length && windows.Fits(end, sbe));
			assert(!end || !windows.Fits(end - 1, sbe));
			if (length >= 32)
				continue;
			windows.Set(0, (offset << 21) | (length << 16) | 0xa55a);
			assert(windows.outputOffset == offset && windows.outputLength == length
				&& windows.clipMask == 0xa5 && windows.cullMask == 0x5a
				&& !windows.dispatchStart && windows.Fits(end, sbe));
			assert(!end || !windows.Fits(end - 1, sbe));
		}
	}
	windows.Set(0, 0);
	sbe.vertexUrbEntryReadOffset = 1;
	sbe.vertexUrbEntryReadLength = 1;
	assert(!windows.Fits(63, sbe) && windows.Fits(64, sbe));
}


static void
TestZeroGlobalDepthOffset()
{
	uint32_t words[kN100Rm001R8TwoPassBatchDwords];
	memcpy(words, kN100Rm001R8TwoPassBatch, sizeof(words));
	const Analyzer::BatchView view = {UINT64_C(0xffffffea3000), words, sizeof(words)};
	Analyzer::Workspace workspace = {};
	Analyzer::StagedDrawAnalysis staged = {};
	Analyzer::Report report = {};
	auto parse = [&]() {
		return Analyzer::AnalyzeStagedTwoPassDraw(view, AllowRange, NULL,
			workspace, staged, &report, Analyzer::RenderStageState::kBtpAlignment32Byte,
			NULL, NULL, UINT64_C(0xfffffffb0000));
	};
	const size_t raster = 433;
	assert(words[raster] == 0x78500003 && words[raster + 1] == 0x04a11003);
	for (unsigned enables = 0; enables < 8; enables++) {
		words[raster + 1] = 0x04811003 | (enables << 7);
		assert(parse() == Analyzer::Success);
	}
	for (size_t field = 2; field <= 4; field++) {
		words[raster + field] = 0x3f800000;
		assert(parse() == Analyzer::UnsupportedPacket);
		assert(report.dwordOffset == raster && staged.count == 0);
		words[raster + field] = 0;
	}
	words[raster + 1] |= 1u << 10;
	assert(parse() == Analyzer::UnsupportedPacket && report.dwordOffset == raster);
}


static void
TestColorClearToDrawBarrier()
{
	using Batch = IntelN100Gen12BatchValidator;
	uint32_t words[] = {0x7a000204, 0x00103003, 0, 0, 0, 0};
	assert(Batch::IsColorClearToDrawBarrier(words, 6));
	assert(!Batch::IsColorClearToDrawBarrier(words, 5));
	for (size_t i = 2; i < 6; ++i) {
		words[i] = 1;
		assert(!Batch::IsColorClearToDrawBarrier(words, 6));
		words[i] = 0;
	}
	const uint32_t changedFlags[] = {0x1000, 2, 0x2000, 0x4000, 0x40000};
	for (uint32_t flag : changedFlags) {
		words[1] ^= flag;
		assert(!Batch::IsColorClearToDrawBarrier(words, 6));
		words[1] ^= flag;
	}
	words[0] = 0x7a000004;
	assert(!Batch::IsColorClearToDrawBarrier(words, 6));
	words[1] = 0x1002;
	assert(Batch::IsColorClearToDrawBarrier(words, 6));
}


int
main()
{
	TestZeroGlobalDepthOffset();
	TestColorClearToDrawBarrier();
	TestVertexWindows();
	TestCapturedSourceOverBlendSnapshot();
	TestCarriesStateAcrossExactPrimaryChainAndChecksFetchRange();
	TestDoesNotCarryStateBetweenAnalysisCallsAndZerosFailureOutput();
	TestRejectsOverlappingSourceRangesAndWrongChainTarget();
	TestMatchesBatchValidatorZeroPaddingContract();
	TestAppliesRepeatedPartialVertexBufferUpdatesAndDynamicFormats();
	TestAppliesSbaModifyEnableStateAcrossFollowupPacket();
	TestNullDepthRequiresApprovedScratchWriteBeforeDraw();
	TestValidatesCompleteVertexOnlyUrbAllocation();
	TestResolvesCompleteDynamicStateWithinEffectiveHeap();
	TestCanonicalVertexAddressAndTerminalIndirectStateDisable();
	TestAnalyzesExactV53DisabledVsRectListClearProbe();
	TestAnalyzesBoundedV56RectListCopy();
	TestV91PairedTiledReadback();
	TestCtsTriangleListDirectTarget();
	TestRejectsUnboundedDrawExecution();
	TestCapturesRenderStageAndSbaStateAtFirstDirectDraw();
	TestRejectsSbeSwizzleThatEscapesTheDeclaredOutputRange();
	TestRejectsReservedSbeSwizzleBits();
	TestPostDrawStateUpdatesDoNotChangeCapturedSnapshot();
	TestSecondDirectDrawClearsSingleDrawProperty();
	TestSingleDrawSnapshotDoesNotClaimReadinessWhenStateIsMissing();
	TestSnapshotRecordsExplicitlyDisabledUnsupportedStages();
	TestBtpPacketRequiresExplicitAlignmentMode();
	TestRejectsMalformedUnsupportedAndOwnerRejectedPacketsAtomically();
	TestRejectsPacketAndDrawCapacityEdges();
	TestRejectsInvalidSourceAlignmentRangeAndHostPointerOverflow();
	TestRejectsVertexInputRecordAndGeometryElementCapacityEdges();
	TestValidatesVertexFetchControls();
	TestTracksVertexFetchComponentPacking();
	TestAnalyzesBoundedIndexedDirectDraw();
	TestRejectsActiveDepthStencilStatesAndAcceptsDisabled();
	TestAcceptsSetupSbaAndRejectsUnrestoredLri();
	TestRejectsSetupOnlyStreamsWithBadAddressesOrRegisterDestinations();
	TestAnalyzesCapturedPushConstantPacketsAgainstDynamicHeap();
	return 0;
}
