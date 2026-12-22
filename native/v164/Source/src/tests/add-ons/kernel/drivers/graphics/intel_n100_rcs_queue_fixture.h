// SPDX-License-Identifier: MIT
#pragma once
#include <assert.h>
#include <render/RcsQueueImage.h>

using QueueImage = NativeGpu::RcsQueueImage;
using ProfileBuilder = NativeGpu::RcsHardwareProfile;

static ProfileBuilder::Profile sProfile;
static ProfileBuilder::Profile sAnvQueueProfile;

struct Fixture {
	alignas(4096) uint32_t clientContext[QueueImage::kContextDwords];
	alignas(4096) uint32_t retireContext[QueueImage::kContextDwords];
	alignas(4096) uint32_t clientRing[QueueImage::kRingDwords];
	alignas(4096) uint32_t retireRing[QueueImage::kRingDwords];
	alignas(4096) uint32_t retireBatch[QueueImage::kRetireBatchDwords];
};

static QueueImage::Input
MakeInput()
{
	QueueImage::Input input = {};
	input.identity = 0x46d18086;
	input.revision = 0;
	input.clientContextGgtt = 0x100000;
	input.retireContextGgtt = 0x110000;
	input.clientRingGgtt = 0x120000;
	input.retireRingGgtt = 0x121000;
	input.hwspGgtt = 0x130000;
	input.pml4Dma = 0x2000000;
	input.rpcs = 0;
	input.clientBatchGpu = UINT64_C(0x1200400000);
	input.clientBatchMappingBytes = 0x1000;
	input.retireBatchGpu = UINT64_C(0x1200410000);
	input.retireBatchMappingBytes = 0x1000;
	input.cookieGpu = UINT64_C(0x1200411000);
	input.cookieMappingBase = input.cookieGpu;
	input.cookieMappingBytes = 0x1000;
	input.clientTag = 12;
	input.retireTag = 13;
	input.nonce = 0x12345678;
	input.sequence = 7;
	ProfileBuilder::Snapshot snapshot = {};
	snapshot.identity = input.identity;
	snapshot.revision = input.revision;
	snapshot.sliceEnable = 1;
	snapshot.geometryDssEnable = 1;
	snapshot.vcsMask = 0;
	assert(ProfileBuilder::Build(snapshot, sProfile));
	assert(sProfile.contextCount == 5);
	assert(ProfileBuilder::BuildGfx120AnvQueueProfile(sProfile,
		sAnvQueueProfile));
	assert(sAnvQueueProfile.contextCount == 9);
	input.contextRestoreProfile = &sAnvQueueProfile;
	input.btpAlignment = NativeGpu::RcsContextRestoreBatch::
		kBtpAlignment32Byte;
	return input;
}
