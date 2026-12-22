// SPDX-License-Identifier: MIT
#include <assert.h>
#include <initializer_list>
#include <string.h>

#include <IntelN100Gen12TransferMip.h>

using Mip = IntelN100Gen12TransferMip;

static void
TestAdjacentViews()
{
	uint32_t src[16] = {0x231db000, 0xe0000004, 0x70007, 127, 0, 0x400,
		0, 0x09770000, 0xfcc00000, 0xffffeffe};
	uint32_t dst[16];
	memcpy(dst, src, sizeof(dst));
	Mip::Pair pair;
	const Mip::Rect levels[] = {
		{0, 0, 8, 8}, {0, 8, 4, 4}, {8, 8, 2, 2}, {8, 12, 1, 1}
	};
	for (unsigned i = 1; i < 4; ++i) {
		src[5] = 0x400 + 16 * (i - 1);
		dst[5] = 0x400 + 17 * i;
		assert(Mip::Decode(src, dst, pair));
		assert(pair.level == i && pair.image.bytes == 4096);
		assert(pair.image.address == UINT64_C(0xeffefcc00000));
		assert(pair.source.x == levels[i - 1].x && pair.source.y == levels[i - 1].y);
		assert(pair.destination.x == levels[i].x && pair.destination.y == levels[i].y);
		assert(pair.destination.width == levels[i].width
			&& pair.destination.height == levels[i].height);
	}
	for (unsigned i = 0; i < 16; ++i) {
		dst[i] ^= 1;
		assert(!Mip::Decode(src, dst, pair));
		assert(pair.level == 0 && pair.image.bytes == 0);
		dst[i] ^= 1;
	}
	src[5] = 0x400;
	assert(!Mip::Decode(src, dst, pair));
	dst[5] = 0x411;
	const uint32_t bad[][2] = {{0, 0x231d7000}, {1, 0xe0000003}, {2, 0x7003f},
		{3, 63}, {4, 1}, {6, 1}, {7, 0}, {8, 1}, {9, 0xfffeeffe}, {15, 1}};
	for (const auto& mutation : bad) {
		const uint32_t index = mutation[0];
		const uint32_t saved = src[index];
		src[index] = dst[index] = mutation[1];
		assert(!Mip::Decode(src, dst, pair));
		src[index] = dst[index] = saved;
	}
	// A 4 KiB Yf tail is a different layout, even though Tile Mode is Y-major.
	src[5] |= 1u << 18;
	dst[5] |= 1u << 18;
	assert(!Mip::Decode(src, dst, pair));
}


static void
TestOddDimensions()
{
	uint32_t src[16] = {0x231db000, 0xe000000c, 0x1c0015, 127, 0, 0x510,
		0, 0x09770000, 0xfcc1a000, 0xffffeffe};
	uint32_t dst[16];
	memcpy(dst, src, sizeof(dst));
	dst[5] = 0x522;
	Mip::Pair pair;
	assert(Mip::Decode(src, dst, pair));
	assert(pair.image.bytes == 8192 && pair.image.levels == 5);
	assert(pair.source.width == 11 && pair.source.height == 14);
	assert(pair.destination.width == 5 && pair.destination.height == 7);
	assert(pair.destination.x == 16 && pair.destination.y == 32);
	src[8] = dst[8] = 0xfffff000;
	src[9] = dst[9] = 0xffffffff;
	assert(!Mip::Decode(src, dst, pair));
}


static void
TestLinearUploadChain()
{
	// Mesa Gfx120 ISL, one layer. LOD 2 reaches column 2 of the
	// second row. The final three levels stop in column 1.
	const Mip::Rect levels[] = {
		{0, 0, 101, 25}, {0, 28, 50, 12}, {56, 28, 25, 6}, {56, 36, 12, 3},
		{56, 40, 6, 1}, {56, 44, 3, 1}, {56, 48, 1, 1}
	};
	uint32_t view[16] = {0x231db000, 0xe000000d, 0x180064, 511,
		0, 0x700, 0, 0x09770000, 0x100000};
	Mip::Image base;
	assert(Mip::DecodeBase(view, base) && base.bytes == 28672
		&& base.width == 101 && base.height == 25 && base.pitch == 512
		&& base.levels == 7 && base.address == 0x100000);
	uint32_t dst[16];
	memcpy(dst, view, sizeof(dst));
	for (unsigned level = 1; level < 7; ++level) {
		view[5] = 0x700 + 16 * (level - 1);
		dst[5] = 0x700 + 17 * level;
		Mip::Pair pair;
		assert(Mip::Decode(view, dst, pair) && pair.image.bytes == base.bytes);
		assert(pair.source.x == levels[level - 1].x && pair.source.y == levels[level - 1].y
			&& pair.source.width == levels[level - 1].width
			&& pair.source.height == levels[level - 1].height);
		assert(pair.destination.x == levels[level].x && pair.destination.y == levels[level].y
			&& pair.destination.width == levels[level].width
			&& pair.destination.height == levels[level].height);
		assert(!Mip::DecodeBase(dst, base) && !base.bytes);
		view[5] = 0x700;
		assert(Mip::DecodeBase(view, base));
	}
	for (unsigned i : {0u, 1u, 3u, 4u, 5u, 6u, 7u, 8u, 10u, 15u}) {
		view[i] ^= 1;
		assert(!Mip::DecodeBase(view, base) && !base.bytes);
		view[i] ^= 1;
	}
}


static void
TestTrailingTiles()
{
	// ISL single-layer RGBA8 Y0. The occupied region is a prefix of
	// the allocation including pitch gaps, not a sum of LOD areas.
	const struct {
		uint32_t width, height, levels, pitch, rows, tiles;
	} cases[] = {
		{8, 8, 4, 128, 16, 1},
		{22, 29, 5, 128, 48, 2},
		{101, 25, 7, 512, 52, 7},
		{320, 240, 9, 1280, 368, 116},
	};
	for (const auto& item : cases) {
		const uint32_t bytes = item.tiles * 4096;
		uint32_t src[16] = {0x231db000, 0xe0000000 | item.rows / 4,
			((item.height - 1) << 16) | (item.width - 1), item.pitch - 1,
			0, item.levels << 8, 0, 0x09770000, 0u - bytes, 0xffffffff};
		Mip::Image base;
		assert(Mip::DecodeBase(src, base) && base.bytes == bytes);
		assert(base.address + bytes == (UINT64_C(1) << 48));
		uint32_t dst[16];
		memcpy(dst, src, sizeof(dst));
		for (unsigned level = 1; level < item.levels; ++level) {
			src[5] = (item.levels << 8) | ((level - 1) << 4);
			dst[5] = (item.levels << 8) | (level * 17);
			Mip::Pair pair;
			assert(Mip::Decode(src, dst, pair) && pair.image.bytes == bytes);
		}
		src[5] = item.levels << 8;
		src[8] += 4096;
		if (src[8] == 0)
			src[9] = 0;
		assert(!Mip::DecodeBase(src, base) && !base.bytes);
	}
}


int
main()
{
	TestAdjacentViews();
	TestOddDimensions();
	TestLinearUploadChain();
	TestTrailingTiles();
	return 0;
}
