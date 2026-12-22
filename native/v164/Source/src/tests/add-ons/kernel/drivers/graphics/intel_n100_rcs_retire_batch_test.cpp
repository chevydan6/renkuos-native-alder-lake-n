// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include <render/RcsRetireBatch.h>

static void
TestBuildsThreeOwnerCookieStoresAndTerminator()
{
	uint32_t words[NativeGpu::RcsRetireBatch::kDwordCount + 2];
	for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
		words[i] = 0xdeadbeef;
	size_t written = 0;

	assert(NativeGpu::RcsRetireBatch::Build(words, sizeof(words) / sizeof(words[0]),
		UINT64_C(0x123456780), UINT32_C(0x89abcdef), 17, written));
	assert(written == NativeGpu::RcsRetireBatch::kDwordCount);
	assert(words[0] == 0x10000002 && words[1] == 0x23456780
		&& words[2] == 1 && words[3] == 0x89abcdef);
	assert(words[4] == 0x10000002 && words[5] == 0x23456784
		&& words[6] == 1 && words[7] == ~UINT32_C(0x89abcdef));
	assert(words[8] == 0x10000002 && words[9] == 0x23456788
		&& words[10] == 1 && words[11] == 17);
	assert(words[12] == 0x05000000);
	assert(words[13] == 0xdeadbeef && words[14] == 0xdeadbeef);
}


static void
TestRejectsInvalidInputsWithoutWriting()
{
	uint32_t words[NativeGpu::RcsRetireBatch::kDwordCount + 1];
	for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
		words[i] = 0xdeadbeef;
	size_t written = 99;
	assert(!NativeGpu::RcsRetireBatch::Build(NULL,
		NativeGpu::RcsRetireBatch::kDwordCount, 0x1000, 1, 1, written));
	assert(written == 0);
	written = 99;
	assert(!NativeGpu::RcsRetireBatch::Build(words,
		NativeGpu::RcsRetireBatch::kDwordCount - 1, 0x1000, 1, 1, written));
	assert(written == 0);
	assert(!NativeGpu::RcsRetireBatch::Build(words,
		NativeGpu::RcsRetireBatch::kDwordCount, 0x1001, 1, 1, written));
	assert(!NativeGpu::RcsRetireBatch::Build(words,
		NativeGpu::RcsRetireBatch::kDwordCount, UINT64_C(1) << 48,
		1, 1, written));
	assert(!NativeGpu::RcsRetireBatch::Build(words,
		NativeGpu::RcsRetireBatch::kDwordCount,
		(UINT64_C(1) << 48) - 8, 1, 1, written));
	assert(!NativeGpu::RcsRetireBatch::Build(words,
		NativeGpu::RcsRetireBatch::kDwordCount, 0x1000, 1, 0, written));
	assert(!NativeGpu::RcsRetireBatch::Build(words,
		SIZE_MAX / sizeof(uint32_t) + 1, 0x1000, 1, 1, written));
	uint32_t* overflowing = reinterpret_cast<uint32_t*>(UINTPTR_MAX - 3);
	assert(!NativeGpu::RcsRetireBatch::Build(overflowing,
		NativeGpu::RcsRetireBatch::kDwordCount, 0x1000, 1, 1, written));
	assert(words[0] == 0xdeadbeef
		&& words[NativeGpu::RcsRetireBatch::kDwordCount] == 0xdeadbeef);
}


static void
TestRejectsMisalignedOutputWithoutWriting()
{
	uint8_t bytes[NativeGpu::RcsRetireBatch::kByteCount + 1];
	memset(bytes, 0xa5, sizeof(bytes));
	size_t written = 99;
	uint32_t* output = reinterpret_cast<uint32_t*>(bytes + 1);
	assert(!NativeGpu::RcsRetireBatch::Build(output,
		NativeGpu::RcsRetireBatch::kDwordCount, 0x1000, 1, 1, written));
	assert(written == 0);
	for (size_t i = 0; i < sizeof(bytes); ++i)
		assert(bytes[i] == 0xa5);
}


int
main()
{
	TestBuildsThreeOwnerCookieStoresAndTerminator();
	TestRejectsInvalidInputsWithoutWriting();
	TestRejectsMisalignedOutputWithoutWriting();
	return 0;
}
