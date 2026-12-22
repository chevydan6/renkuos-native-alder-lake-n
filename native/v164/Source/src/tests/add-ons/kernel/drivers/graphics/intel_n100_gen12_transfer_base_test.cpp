// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#include <IntelN100Gen12TransferBase.h>

using Transfer = IntelN100Gen12TransferBase;

static void
MakeLinearSource(uint32_t words[16], bool rgba8, uint32_t width,
	uint32_t height, uint64_t base)
{
	for (size_t i = 0; i < 16; ++i)
		words[i] = 0;
	const uint32_t bytesPerPixel = rgba8 ? 4 : 8;
	const uint32_t qPitch = (height + 3) / 4;
	words[0] = rgba8 ? UINT32_C(0x231d4000) : UINT32_C(0x220d4000);
	words[1] = UINT32_C(0xe0000000) | qPitch;
	words[2] = ((height - 1) << 16) | (width - 1);
	words[3] = width * bytesPerPixel - 1;
	words[5] = UINT32_C(0x00000100);
	words[7] = UINT32_C(0x09770000);
	words[8] = (uint32_t)base;
	words[9] = (uint32_t)(base >> 32);
}

static void
MakeY0Uint16Target(uint32_t words[16], uint32_t width, uint32_t height,
	uint64_t base)
{
	for (size_t i = 0; i < 16; ++i)
		words[i] = 0;
	const uint32_t pitch = ((width * 8 + 127) / 128) * 128;
	words[0] = UINT32_C(0x220d7000);
	words[1] = UINT32_C(0xe0000000) | ((height + 3) / 4);
	words[2] = ((height - 1) << 16) | (width - 1);
	words[3] = pitch - 1;
	words[5] = UINT32_C(0x00000100);
	words[7] = UINT32_C(0x09770000);
	words[8] = (uint32_t)base;
	words[9] = (uint32_t)(base >> 32);
}

static void
TestLinearRgba8SourceAndTightBounds()
{
	uint32_t words[16];
	MakeLinearSource(words, true, 128, 128,
		UINT64_C(0xffffeffefffc0000));
	uint64_t address = 0;
	uint64_t bytes = 0;
	assert(Transfer::DecodeSource(words, true, address, bytes));
	assert(address == UINT64_C(0xeffefffc0000));
	assert(bytes == UINT64_C(128) * 128 * 4);
	words[2] ^= 0xc000c000;
	assert(!Transfer::DecodeSource(words, true, address, bytes));
	assert(address == 0 && bytes == 0);
	words[2] ^= 0xc000c000;

	words[3]--; // Source rows must be exactly width * four bytes.
	assert(!Transfer::DecodeSource(words, true, address, bytes));
	assert(address == 0 && bytes == 0);
	MakeLinearSource(words, true, 128, 128, UINT64_C(0xeffefffc0000));
	assert(!Transfer::DecodeSource(words, false, address, bytes));
	words[0] |= UINT32_C(1) << 28; // SurfaceArray is out of scope.
	assert(!Transfer::DecodeSource(words, true, address, bytes));
}

static void
TestLinearUint16SourceAndDimensions()
{
	uint32_t words[16];
	MakeLinearSource(words, false, 64, 32, UINT64_C(0xffffeffefffd0000));
	uint64_t address = 0;
	uint64_t bytes = 0;
	assert(Transfer::DecodeSource(words, false, address, bytes));
	assert(address == UINT64_C(0xeffefffd0000));
	assert(bytes == UINT64_C(64) * 32 * 8);

	words[1]++; // QPitch must describe the encoded height.
	assert(!Transfer::DecodeSource(words, false, address, bytes));
	MakeLinearSource(words, false, Transfer::kMaxDimension, 1,
		UINT64_C(0xeffefffd0000));
	assert(Transfer::DecodeSource(words, false, address, bytes));
	assert(bytes == uint64_t(Transfer::kMaxDimension) * 8);
	MakeLinearSource(words, false, Transfer::kMaxDimension + 1, 1,
		UINT64_C(0xeffefffd0000));
	assert(!Transfer::DecodeSource(words, false, address, bytes));
}

static void
TestY0Uint16TargetTileShapeAndBounds()
{
	uint32_t words[16];
	MakeY0Uint16Target(words, 65, 33, UINT64_C(0xffffeffefff00000));
	uint64_t address = 0;
	uint64_t bytes = 0;
	assert(Transfer::DecodeUint16Target(words, address, bytes));
	assert(address == UINT64_C(0xeffefff00000));
	assert(bytes == UINT64_C(640) * 64);
	words[2] ^= 0xc000c000;
	assert(!Transfer::DecodeUint16Target(words, address, bytes));
	assert(address == 0 && bytes == 0);
	words[2] ^= 0xc000c000;

	words[0] = UINT32_C(0x220d4000); // Linear is not a Y0 target.
	assert(!Transfer::DecodeUint16Target(words, address, bytes));
	assert(address == 0 && bytes == 0);
	MakeY0Uint16Target(words, 65, 33, UINT64_C(0xeffefff00000));
	words[3] += 128; // Target pitch must be the exact Y0 row alignment.
	assert(!Transfer::DecodeUint16Target(words, address, bytes));
	MakeY0Uint16Target(words, 65, 33, UINT64_C(0xeffefff00000));
	words[1]++; // QPitch must match height.
	assert(!Transfer::DecodeUint16Target(words, address, bytes));
	MakeY0Uint16Target(words, 65, 33, UINT64_C(0xeffefff00001));
	assert(!Transfer::DecodeUint16Target(words, address, bytes));
}

static void
TestRejectsMalformedControlsAndAddressOverflow()
{
	uint32_t words[16];
	uint64_t address = 0;
	uint64_t bytes = 0;
	MakeLinearSource(words, false, 1, 1, UINT64_C(0xeffefffd0000));
	words[10] = 1;
	assert(!Transfer::DecodeSource(words, false, address, bytes));
	MakeLinearSource(words, true, 3, 1, UINT64_C(0xfffffffffffffff8));
	assert(!Transfer::DecodeSource(words, true, address, bytes));
	MakeY0Uint16Target(words, 1, 33, UINT64_C(0xfffffffffffff000));
	assert(!Transfer::DecodeUint16Target(words, address, bytes));
	MakeY0Uint16Target(words, 1, 1, UINT64_C(0xeffefff00000));
	words[6] = 1; // Auxiliary surface controls are unsupported.
	assert(!Transfer::DecodeUint16Target(words, address, bytes));
}

int
main()
{
	TestLinearRgba8SourceAndTightBounds();
	TestLinearUint16SourceAndDimensions();
	TestY0Uint16TargetTileShapeAndBounds();
	TestRejectsMalformedControlsAndAddressOverflow();
	return 0;
}
