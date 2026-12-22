// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include <IntelN100Gen12TransferYf.h>

using Yf = IntelN100Gen12TransferYf;

static void
MakeSurface(uint32_t (&words)[16], bool destination, uint32_t level,
	uint64_t rawBase = UINT64_C(0xffffeffefcc03000))
{
	memset(words, 0, sizeof(words));
	words[0] = UINT32_C(0x231d7000);
	words[1] = UINT32_C(0xe0000030);
	words[2] = UINT32_C(0x007f007f);
	words[3] = UINT32_C(0x000001ff);
	words[5] = (destination ? level : 0) | (level << 4)
		| (UINT32_C(3) << 8) | (UINT32_C(1) << 18);
	words[7] = UINT32_C(0x09770000);
	words[8] = uint32_t(rawBase);
	words[9] = uint32_t(rawBase >> 32);
}

static void
TestCapturedChainAndLevelHulls()
{
	static const uint32_t kOffsets[Yf::kLevelCount] = {
		0, 65536, 73728, 90112, 90112, 90112, 90112, 90112
	};
	static const uint32_t kBytes[Yf::kLevelCount] = {
		65536, 24576, 4096, 4096, 4096, 4096, 4096, 4096
	};
	const uint64_t expectedBase = UINT64_C(0xeffefcc03000);

	for (uint32_t level = 0; level < Yf::kLevelCount; ++level) {
		uint32_t destination[16];
		uint32_t source[16];
		MakeSurface(destination, true, level);
		MakeSurface(source, false, level);
		uint64_t base = 0;
		uint64_t bytes = 0;
		assert(Yf::Decode(destination, true, level, base, bytes));
		assert(base == expectedBase && bytes == Yf::kUsedBytes);
		assert(Yf::Decode(source, false, level, base, bytes));
		assert(base == expectedBase && bytes == Yf::kUsedBytes);

		uint32_t offset = 0;
		uint32_t span = 0;
		assert(Yf::GetLevelTileHull(level, offset, span));
		assert(offset == kOffsets[level] && span == kBytes[level]);
		assert(uint64_t(offset) + span <= Yf::kUsedBytes);
	}
	uint32_t offset = 0;
	uint32_t span = 0;
	assert(!Yf::GetLevelTileHull(Yf::kLevelCount, offset, span));
	assert(offset == 0 && span == 0);
}

static void
TestMiptailSlotsAreDisjointAndFitBeforeNextImage()
{
	// Mesa 26.3.0 ICL_Yf 2D RGBA8 tail offsets are relative to the tail
	// base (64,160): LOD 3..7 => (16,0), (8,16), (0,24), (0,16), (8,8).
	static const uint32_t kX[] = {80, 72, 64, 64, 72};
	static const uint32_t kY[] = {160, 176, 184, 176, 168};
	static const uint32_t kSize[] = {16, 8, 4, 2, 1};
	for (unsigned i = 0; i < 5; ++i) {
		assert(kX[i] + kSize[i] <= 96);
		assert(kY[i] + kSize[i] <= 192);
		for (unsigned j = 0; j < i; ++j) {
			const bool separated = kX[i] + kSize[i] <= kX[j]
				|| kX[j] + kSize[j] <= kX[i]
				|| kY[i] + kSize[i] <= kY[j]
				|| kY[j] + kSize[j] <= kY[i];
			assert(separated);
		}
	}

	// The following 1 MiB image starts at resource offset 106496, while this
	// Yf surface starts at 12288. The last occupied tail tile ends at exactly
	// that boundary: 106496 - 12288 = 94208.
	assert(Yf::kUsedBytes == 106496 - 12288);
	assert(Yf::kUsedBytes < Yf::kPitchBytes * Yf::kQPitchRows);
}

static void
TestRejectsMalformedDescriptorsAndAddresses()
{
	uint32_t valid[16];
	MakeSurface(valid, true, 3);
	uint64_t base = 1;
	uint64_t bytes = 1;
	assert(Yf::Decode(valid, true, 3, base, bytes));

	static const unsigned kBadDwords[] = {0, 1, 2, 3, 4, 5, 6, 7, 10, 15};
	for (unsigned i = 0; i < sizeof(kBadDwords) / sizeof(kBadDwords[0]); ++i) {
		uint32_t mutated[16];
		memcpy(mutated, valid, sizeof(mutated));
		mutated[kBadDwords[i]] ^= 1;
		assert(!Yf::Decode(mutated, true, 3, base, bytes));
		assert(base == 0 && bytes == 0);
	}

	assert(!Yf::Decode(valid, false, 3, base, bytes));
	assert(!Yf::Decode(valid, true, 2, base, bytes));
	assert(!Yf::Decode(valid, true, 8, base, bytes));

	uint32_t malformed[16];
	MakeSurface(malformed, true, 3, UINT64_C(0x0001effefcc03000));
	assert(!Yf::Decode(malformed, true, 3, base, bytes));
	MakeSurface(malformed, true, 3, UINT64_C(0xffffeffefcc03001));
	assert(!Yf::Decode(malformed, true, 3, base, bytes));
	MakeSurface(malformed, true, 3,
		UINT64_C(0xfffffffffffff000));
	assert(!Yf::Decode(malformed, true, 3, base, bytes));
	MakeSurface(malformed, true, 3,
		UINT64_C(0x00007ffffffff000));
	assert(!Yf::Decode(malformed, true, 3, base, bytes));
}

// Mesa 26.3.0 ISL, Gfx120 device 46d1. These dimensions have different
// tile sizes, tail starts and last occupied tiles despite the same format.
static void
TestStandardChains()
{
	struct Shape {
		unsigned w, h, pitch, rows, levels, tail, bytes, tile;
		unsigned tailX, tailY, tailOffset;
	};
	const Shape shapes[] = {
		{64, 128, 256, 192, 8, 2, 45056, 32, 48, 128, 36864},
		{64, 64, 256, 96, 7, 2, 24576, 32, 48, 64, 20480},
		{16, 24, 128, 32, 5, 0, 4096, 32, 16, 0, 0},
		{128, 128, 512, 128, 1, 1, 65536, 128, 0, 0, 0},
		{256, 256, 1024, 384, 9, 2, 393216, 128, 192, 256, 327680}
	};
	for (const auto& s : shapes) {
		const unsigned mode = (s.tile == 32 ? 0x40000 : 0x80000) | s.tail << 8;
		uint32_t dst[16] = {0x231d7000, 0xe0000000 | (s.rows / 4),
			(s.h - 1) << 16 | (s.w - 1), s.pitch - 1, 0, mode, 0, 0x9770000, 0x100000};
		uint32_t src[16];
		memcpy(src, dst, sizeof(src));
		uint64_t base, size;
		Yf::Level rows[9] = {};
		for (unsigned l = 0; l < s.levels; ++l) {
			dst[5] = mode | 17 * l;
			Yf::Image image;
			auto& a = rows[l];
			assert(Yf::Inspect(dst, true, l, image, a));
			assert(image.levels == s.levels && image.bytes == s.bytes && image.tile == s.tile);
			assert(a.begin < a.end && a.end <= s.bytes);
			if (l == s.tail)
				assert(a.x == s.tailX && a.y == s.tailY && a.begin == s.tailOffset);
			if (l >= s.tail)
				assert(a.begin == s.tailOffset && a.end == a.begin + s.tile * s.tile * 4);
			for (unsigned j = 0; j < l; ++j) {
				const auto& b = rows[j];
				assert(a.x + a.width <= b.x || b.x + b.width <= a.x
					|| a.y + a.height <= b.y || b.y + b.height <= a.y);
			}
			if (l) {
				src[5] = mode | ((l - 1) << 4);
				assert(Yf::DecodePair(src, dst, l, base, size));
				assert(base == 0x100000 && size == s.bytes);
				for (unsigned i = 0; i < 16; ++i) {
					src[i] ^= 1;
					assert(!Yf::DecodePair(src, dst, l, base, size) && !base && !size);
					src[i] ^= 1;
				}
			}
		}
		dst[5] = mode | (s.levels - 1);
		assert(Yf::DecodeView(dst, size) && size == s.bytes);
		dst[5] ^= 1;
		assert(!Yf::DecodeView(dst, size));
		dst[5] = mode;
		dst[8] += s.tile * s.tile * 2;
		assert(!Yf::Decode(dst, true, 0, base, size));
		dst[8] = 0x100000;
		for (unsigned i = 0; i < 16; ++i) {
			// Bit 32 simply relocates to another aligned canonical address.
			// Mutate a canonical extension bit in the high address word.
			const uint32_t mask = i == 9 ? 0x80000000u : 1u;
			dst[i] ^= mask;
			assert(!Yf::Decode(dst, true, 0, base, size));
			dst[i] ^= mask;
		}
		dst[5] ^= 0x100;
		assert(!Yf::Decode(dst, true, 0, base, size));
	}
}


int
main()
{
	TestStandardChains();
	TestCapturedChainAndLevelHulls();
	TestMiptailSlotsAreDisjointAndFitBeforeNextImage();
	TestRejectsMalformedDescriptorsAndAddresses();
	return 0;
}
