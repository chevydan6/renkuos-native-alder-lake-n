// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "intel_n100_rcs_queue_fixture.h"

static void
TestRetireRoot()
{
	Fixture fixture = {};
	auto input = MakeInput();
	QueueImage::Output output = {};
	auto build = [&]() {
		return QueueImage::Build(input, fixture.clientContext,
			sizeof(fixture.clientContext), fixture.retireContext,
			sizeof(fixture.retireContext), fixture.clientRing,
			sizeof(fixture.clientRing), fixture.retireRing,
			sizeof(fixture.retireRing), fixture.retireBatch,
			sizeof(fixture.retireBatch), output);
	};
	auto root = [](const uint32_t* context) {
		return (uint64_t(context[1024 + 0x31]) << 32) | context[1024 + 0x33];
	};

	// Distinct high and low halves catch truncation and swapped contexts.
	const uint64_t limit = UINT64_C(1) << 39;
	input.pml4Dma = UINT64_C(0x1234567000);
	assert(input.retirePml4Dma == 0 && build());
	assert(root(fixture.clientContext) == input.pml4Dma);
	assert(root(fixture.retireContext) == input.pml4Dma);
	Fixture expected = fixture;
	input.retirePml4Dma = limit - 4096;
	assert(build());
	assert(root(fixture.clientContext) == input.pml4Dma);
	assert(root(fixture.retireContext) == input.retirePml4Dma);
	// No other context words, ring instructions or retire stores change.
	expected.retireContext[1024 + 0x31] = uint32_t(input.retirePml4Dma >> 32);
	expected.retireContext[1024 + 0x33] = uint32_t(input.retirePml4Dma);
	assert(!memcmp(fixture.clientContext, expected.clientContext, QueueImage::kContextBytes));
	assert(!memcmp(fixture.retireContext, expected.retireContext, QueueImage::kContextBytes));
	assert(!memcmp(fixture.clientRing, expected.clientRing, QueueImage::kRingBytes));
	assert(!memcmp(fixture.retireRing, expected.retireRing, QueueImage::kRingBytes));
	assert(!memcmp(fixture.retireBatch, expected.retireBatch, sizeof(expected.retireBatch)));

	const uint64_t invalid[] = {0x1001, limit, UINT64_MAX - 4095};
	for (uint64_t address : invalid) {
		input.retirePml4Dma = address;
		assert(!build() && !output.clientDescriptor && !output.retireDescriptor);
		input.retirePml4Dma = 4096;
		input.pml4Dma = address;
		assert(!build() && !output.clientDescriptor && !output.retireDescriptor);
		input.pml4Dma = limit - 4096;
	}
	assert(build() && root(fixture.clientContext) == limit - 4096
		&& root(fixture.retireContext) == 4096);
	input.retirePml4Dma = input.pml4Dma;
	assert(!build() && !output.clientDescriptor && !output.retireDescriptor);
}


int
main()
{
	TestRetireRoot();
	Fixture fixture = {};
	QueueImage::Input input = MakeInput();
	QueueImage::Output output = {};
	assert(QueueImage::Build(input, fixture.clientContext,
		sizeof(fixture.clientContext), fixture.retireContext,
		sizeof(fixture.retireContext), fixture.clientRing,
		sizeof(fixture.clientRing), fixture.retireRing,
		sizeof(fixture.retireRing), fixture.retireBatch,
		sizeof(fixture.retireBatch), output));
	assert(output.clientDescriptor != output.retireDescriptor);
	assert(output.clientTag == input.clientTag);
	assert(output.retireTag == input.retireTag);
	assert(output.cookieGpu == input.cookieGpu);
	assert(output.hwspGgtt == input.hwspGgtt);
	assert(fixture.clientRing[0] == 0x04000001);
	assert(fixture.clientRing[2] == uint32_t(input.clientBatchGpu));
	assert(fixture.clientRing[3] == uint32_t(input.clientBatchGpu >> 32));
	assert(fixture.clientRing[4] == 0x04000001);
	assert(fixture.clientRing[5] == 0x02800000);
	assert(fixture.retireRing[4] == 0x04000001);
	assert(fixture.retireRing[5] == 0x02800000);
	assert(fixture.retireRing[2] == uint32_t(input.retireBatchGpu));
	assert(fixture.retireRing[3] == uint32_t(input.retireBatchGpu >> 32));
	assert(fixture.retireBatch[1] == uint32_t(input.cookieGpu));
	assert(fixture.retireBatch[3] == input.nonce);
	assert(fixture.retireBatch[7] == ~input.nonce);
	assert(fixture.retireBatch[11] == input.sequence);
	assert(fixture.retireBatch[QueueImage::kRetireBatchDwords - 1]
		== NativeGpu::RcsRetireBatch::kMiBatchBufferEnd);
	assert(fixture.clientContext[15 * 1024] == UINT32_C(0x11000013));
	assert(fixture.clientContext[15 * 1024 + 4] == UINT32_C(0xe004e000));
	assert(fixture.clientContext[15 * 1024 + 11] == UINT32_C(0x20d8));
	assert(fixture.clientContext[15 * 1024 + 12] == UINT32_C(0x00100010));
	for (size_t i = 13; i < 19; ++i)
		assert(fixture.clientContext[15 * 1024 + i]
			== fixture.retireContext[15 * 1024 + i]);
	assert(fixture.clientContext[15 * 1024 + 13] == UINT32_C(0x7010));
	assert(fixture.clientContext[15 * 1024 + 15] == UINT32_C(0x2090));
	assert(fixture.clientContext[15 * 1024 + 17] == UINT32_C(0xb134));
	assert(fixture.clientContext[15 * 1024 + 19] == UINT32_C(0x7008));
	assert(fixture.clientContext[15 * 1024 + 20] == UINT32_C(0x04000000));
	assert(fixture.clientContext[15 * 1024 + 21] == UINT32_C(0x05000000));
	assert(fixture.retireContext[15 * 1024] == UINT32_C(0x11000013));
	assert(fixture.retireContext[15 * 1024 + 11] == UINT32_C(0x20d8));
	assert(fixture.retireContext[15 * 1024 + 12] == UINT32_C(0x00100010));
	assert(fixture.retireContext[15 * 1024 + 19] == UINT32_C(0x7008));
	assert(fixture.retireContext[15 * 1024 + 20] == UINT32_C(0x04000000));

	// A freshly restored depth client must see ANV's inert WM_HZ_OP
	// before entering its first batch. Rotation through a previously used
	// ring must not retain that preamble for the next color-only client.
	const uint32_t depthStart[] = {
		0x04000001, 0, // arbitration and qword alignment
		0x7a000204, 0x00101000, 0, 0, 0, 0,
		0x7a000204, 0x00103001, 0, 0, 0, 0,
		0x69041310, // PIPELINE_SELECT 3D
		0x78500003, 0x00800000, 0, 0, 0, // RASTER DX10.1
		0x780d0000, 0, // MULTISAMPLE single sample
		0x78520003, 0, 0, 0, 0, // WM_HZ_OP all overrides off
		0x18800101, uint32_t(input.clientBatchGpu),
		uint32_t(input.clientBatchGpu >> 32), 0x04000001, 0x02800000
	};
	const uint32_t plainStart[] = {0x04000001, 0x18800101,
		uint32_t(input.clientBatchGpu), uint32_t(input.clientBatchGpu >> 32),
		0x04000001, 0x02800000};
	const uint32_t retireStart[] = {0x04000001, 0x18800101,
		uint32_t(input.retireBatchGpu), uint32_t(input.retireBatchGpu >> 32),
		0x04000001, 0x02800000};
	for (int depth = 1; depth >= 0; --depth) {
		input.initializeDepthState = depth != 0;
		assert(QueueImage::Build(input, fixture.clientContext,
			sizeof(fixture.clientContext), fixture.retireContext,
			sizeof(fixture.retireContext), fixture.clientRing,
			sizeof(fixture.clientRing), fixture.retireRing,
			sizeof(fixture.retireRing), fixture.retireBatch,
			sizeof(fixture.retireBatch), output));
		const size_t bytes = depth ? sizeof(depthStart) : sizeof(plainStart);
		assert(fixture.clientContext[1024 + 7] == bytes);
		assert(memcmp(fixture.clientRing, depth ? depthStart : plainStart, bytes) == 0);
		for (size_t i = bytes / 4; i < QueueImage::kRingDwords; ++i)
			assert(fixture.clientRing[i] == 0);
		assert(fixture.retireContext[1024 + 7] == sizeof(retireStart));
		assert(memcmp(fixture.retireRing, retireStart, sizeof(retireStart)) == 0);
	}
	// The first ten dwords match the physical ANV startup allocation.
	// The owner then empties all five stage lengths before the client batch.
	const uint32_t allocation[] = {0x79120000, 6, 0x79130000, 0x60006,
		0x79140000, 0xc0006, 0x79150000, 0x120006, 0x79160000, 0x180008,
		0x786d1f00, 4};
	input.allocatePushConstants = true;
	for (int depth = 0; depth < 2; ++depth) {
		input.initializeDepthState = depth != 0;
		assert(QueueImage::Build(input, fixture.clientContext,
			sizeof(fixture.clientContext), fixture.retireContext,
			sizeof(fixture.retireContext), fixture.clientRing,
			sizeof(fixture.clientRing), fixture.retireRing,
			sizeof(fixture.retireRing), fixture.retireBatch,
			sizeof(fixture.retireBatch), output));
		const size_t beforeAlloc = depth ? 27 : 15;
		assert(memcmp(fixture.clientRing, depthStart, beforeAlloc * 4) == 0);
		assert(memcmp(fixture.clientRing + beforeAlloc, allocation, sizeof(allocation)) == 0);
		const size_t beforeBatch = beforeAlloc + sizeof(allocation) / 4;
		assert(memcmp(fixture.clientRing + beforeBatch, plainStart + 1, 5 * 4) == 0);
		assert(fixture.clientContext[1024 + 7] == (beforeBatch + 5) * 4);
		assert(fixture.retireContext[1024 + 7] == sizeof(retireStart));
		assert(memcmp(fixture.retireRing, retireStart, sizeof(retireStart)) == 0);
	}
	QueueImage::Output rejected = {};
	input.retireContextGgtt = input.clientContextGgtt;
	assert(!QueueImage::Build(input, fixture.clientContext,
		sizeof(fixture.clientContext), fixture.retireContext,
		sizeof(fixture.retireContext), fixture.clientRing,
		sizeof(fixture.clientRing), fixture.retireRing,
		sizeof(fixture.retireRing), fixture.retireBatch,
		sizeof(fixture.retireBatch), rejected));
	assert(rejected.clientDescriptor == 0 && rejected.retireDescriptor == 0);

	input = MakeInput();
	input.btpAlignment = static_cast<NativeGpu::RcsContextRestoreBatch::
		BtpAlignment>(2);
	assert(!QueueImage::Build(input, fixture.clientContext,
		sizeof(fixture.clientContext), fixture.retireContext,
		sizeof(fixture.retireContext), fixture.clientRing,
		sizeof(fixture.clientRing), fixture.retireRing,
		sizeof(fixture.retireRing), fixture.retireBatch,
		sizeof(fixture.retireBatch), rejected));

	input = MakeInput();
	assert(!QueueImage::Build(input, fixture.clientContext,
		sizeof(fixture.clientContext), fixture.retireContext,
		sizeof(fixture.retireContext), fixture.clientRing,
		sizeof(fixture.clientRing), fixture.clientRing,
		sizeof(fixture.clientRing), fixture.retireBatch,
		sizeof(fixture.retireBatch), rejected));

	input = MakeInput();
	input.retireBatchGpu = input.clientBatchGpu;
	assert(!QueueImage::Build(input, fixture.clientContext,
		sizeof(fixture.clientContext), fixture.retireContext,
		sizeof(fixture.retireContext), fixture.clientRing,
		sizeof(fixture.clientRing), fixture.retireRing,
		sizeof(fixture.retireRing), fixture.retireBatch,
		sizeof(fixture.retireBatch), rejected));

	input = MakeInput();
	input.cookieMappingBase = input.retireBatchGpu;
	input.cookieGpu = input.cookieMappingBase;
	assert(!QueueImage::Build(input, fixture.clientContext,
		sizeof(fixture.clientContext), fixture.retireContext,
		sizeof(fixture.retireContext), fixture.clientRing,
		sizeof(fixture.clientRing), fixture.retireRing,
		sizeof(fixture.retireRing), fixture.retireBatch,
		sizeof(fixture.retireBatch), rejected));
	return 0;
}
