// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#include <render/RcsHardwareProfile.h>
#include <render/RcsContextRestoreBatch.h>
#include <render/RcsContextImage.h>

using ProfileBuilder = NativeGpu::RcsHardwareProfile;
using RestoreBatch = NativeGpu::RcsContextRestoreBatch;
using RcsContextImage = NativeGpu::RcsContextImage;
using BtpAlignment = RestoreBatch::BtpAlignment;

int
main()
{
	ProfileBuilder::Snapshot snapshot = {};
	snapshot.identity = UINT32_C(0x46d18086);
	snapshot.revision = 0;
	snapshot.sliceEnable = 1;
	snapshot.geometryDssEnable = 1;
	snapshot.euDisable = 0;
	snapshot.vcsMask = 0;
	snapshot.mirrorFuse3 = 0;

	ProfileBuilder::Profile profile = {};
	assert(ProfileBuilder::Build(snapshot, profile));
	assert(profile.contextCount == 5);
	assert(!ProfileBuilder::HasScopedOperation(profile, UINT32_C(0x20d8),
		ProfileBuilder::Context));
	ProfileBuilder::Profile anvQueueProfile = {};
	assert(ProfileBuilder::BuildGfx120AnvQueueProfile(profile,
		anvQueueProfile));
	assert(anvQueueProfile.contextCount == 9);
	assert(profile.context[1].offset == UINT32_C(0x6604));
	assert(profile.context[1].set == UINT32_C(0xe004e000));
	assert(anvQueueProfile.context[5].offset == UINT32_C(0x20d8));
	assert(anvQueueProfile.context[5].set == UINT32_C(0x00100010));

	uint32_t batch[22] = {};
	size_t writtenDwords = 0;
	assert(RestoreBatch::Build(anvQueueProfile,
		BtpAlignment::kBtpAlignment32Byte, batch, 22,
		writtenDwords));
	assert(writtenDwords == 22);
	assert(batch[0] == UINT32_C(0x11000013));
	assert(batch[1] == UINT32_C(0x2580));
	assert(batch[2] == UINT32_C(0x04070402));
	assert(batch[3] == UINT32_C(0x6604));
	assert(batch[4] == UINT32_C(0xe004e000));
	assert(batch[9] == UINT32_C(0x7304));
	assert(batch[10] == UINT32_C(0x02000200));
	assert(batch[11] == UINT32_C(0x20d8));
	assert(batch[12] == UINT32_C(0x00100010));
	assert(batch[13] == UINT32_C(0x7010));
	assert(batch[14] == UINT32_C(0x40004000));
	assert(batch[15] == UINT32_C(0x2090));
	assert(batch[16] == UINT32_C(0x00200020));
	assert(batch[17] == UINT32_C(0xb134));
	assert(batch[18] == UINT32_C(0xb0000040));
	assert(batch[19] == UINT32_C(0x7008));
	assert(batch[20] == UINT32_C(0x04000000));
	assert(batch[21] == UINT32_C(0x05000000));

	uint32_t shortBatch[21] = {};
	shortBatch[0] = UINT32_C(0xfeedface);
	writtenDwords = 9;
	assert(!RestoreBatch::Build(anvQueueProfile, BtpAlignment::kBtpAlignment32Byte,
		shortBatch, 21, writtenDwords));
	assert(shortBatch[0] == UINT32_C(0xfeedface));
	assert(writtenDwords == 0);

	ProfileBuilder::Profile invalid = profile;
	invalid.context[0].scope = ProfileBuilder::Engine;
	uint32_t rejected[22] = {};
	rejected[0] = UINT32_C(0xfeedface);
	assert(!RestoreBatch::Build(invalid,
		BtpAlignment::kBtpAlignment32Byte, rejected, 22,
		writtenDwords));
	assert(rejected[0] == UINT32_C(0xfeedface));
	invalid = profile;
	invalid.context[0].offset = UINT32_C(0x7008);
	assert(!RestoreBatch::Build(invalid,
		BtpAlignment::kBtpAlignment32Byte, rejected, 22,
		writtenDwords));
	assert(rejected[0] == UINT32_C(0xfeedface));

	RcsContextImage::Input contextInput = {};
	contextInput.identity = UINT32_C(0x46d18086);
	contextInput.revision = 0;
	contextInput.contextGgtt = UINT64_C(0x100000);
	contextInput.ringGgtt = UINT64_C(0x200000);
	contextInput.pml4Dma = UINT64_C(0x4000);
	contextInput.ringBytes = 4096;
	contextInput.tail = 24;
	contextInput.contextRestoreProfile = &anvQueueProfile;
	contextInput.btpAlignment = BtpAlignment::kBtpAlignment32Byte;
	uint32_t contextImage[RcsContextImage::kBytes / sizeof(uint32_t)] = {};
	assert(RcsContextImage::Build(contextInput, contextImage,
		RcsContextImage::kBytes));
	const uint32_t* postRestore = contextImage + 15 * 1024;
	assert(postRestore[0] == UINT32_C(0x11000013));
	assert(postRestore[3] == UINT32_C(0x6604));
	assert(postRestore[4] == UINT32_C(0xe004e000));
	assert(postRestore[11] == UINT32_C(0x20d8));
	assert(postRestore[12] == UINT32_C(0x00100010));
	assert(postRestore[13] == UINT32_C(0x7010));
	assert(postRestore[14] == UINT32_C(0x40004000));
	assert(postRestore[15] == UINT32_C(0x2090));
	assert(postRestore[16] == UINT32_C(0x00200020));
	assert(postRestore[17] == UINT32_C(0xb134));
	assert(postRestore[18] == UINT32_C(0xb0000040));
	assert(postRestore[19] == UINT32_C(0x7008));
	assert(postRestore[20] == UINT32_C(0x04000000));
	assert(postRestore[21] == UINT32_C(0x05000000));

	contextInput.btpAlignment = BtpAlignment::kBtpAlignment256Byte;
	assert(RcsContextImage::Build(contextInput, contextImage,
		RcsContextImage::kBytes));
	assert(contextImage[15 * 1024 + 20] == UINT32_C(0x04000400));
	contextInput.btpAlignment = (BtpAlignment)2;
	contextImage[15 * 1024] = UINT32_C(0xfeedface);
	assert(!RcsContextImage::Build(contextInput, contextImage,
		RcsContextImage::kBytes));
	assert(contextImage[15 * 1024] == UINT32_C(0xfeedface));

	return 0;
}
