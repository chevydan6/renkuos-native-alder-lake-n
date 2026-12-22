// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_TRANSFER_YF_H
#define INTEL_N100_GEN12_TRANSFER_YF_H

#include <stdint.h>

// Gfx120 standard Y tiling. One RGBA8 UNORM layer, one sample, no
// compression. See Mesa 26.3.0 isl.c, isl_choose_miptail_start_level,
// get_image_offset_sa_gfx4_2d and isl_surf_get_image_range_B_tile.
class IntelN100Gen12TransferYf {
public:
	static const uint64_t kGpuLimit = UINT64_C(1) << 48;
	// Compatibility constants for the original J atlas diagnostic.
	static const uint32_t kLevelCount = 8;
	static const uint32_t kUsedBytes = 94208;
	static const uint32_t kQPitchRows = 192;
	static const uint32_t kTileBytes = 4096;
	static const uint32_t kTileWidthPixels = 32;
	static const uint32_t kTileHeightRows = 32;
	static const uint32_t kPitchBytes = 512;

	struct Level {
		uint32_t x, y, width, height;
		uint64_t begin, end;
	};
	struct Image {
		uint64_t base, bytes;
		uint32_t width, height, pitch, rows, tile, tail, levels;
	};

	// A tightly packed RGBA source can cover a subrectangle of a single
	// level Ys image. Placement is proved separately from frozen vertices.
	static bool FitsRegion(const uint32_t (&src)[16], const uint32_t (&dst)[16])
	{
		Image image;
		Level rect;
		return src[0] == 0x231d4000 && Inspect(dst, true, 0, image, rect)
			&& image.tile == 128 && image.levels == 1
			&& (src[2] & 0x3fff) < image.width && (src[2] >> 16) < image.height;
	}

	static bool Decode(const uint32_t (&words)[16], bool destination,
		uint32_t level, uint64_t& base, uint64_t& bytes)
	{
		base = bytes = 0;
		Image image;
		Level rect;
		if (!Inspect(words, destination, level, image, rect))
			return false;
		base = image.base;
		bytes = image.bytes;
		return true;
	}

	static bool Inspect(const uint32_t (&words)[16], bool destination,
		uint32_t level, Image& image, Level& rect)
	{
		image = {};
		rect = {};
		Image candidate = {};
		Level selected = {};
		if (level >= 15 || (words[5] & 255) != ((level << 4) | (destination ? level : 0))
			|| !Layout(words, level, candidate, selected))
			return false;
		image = candidate;
		rect = selected;
		return true;
	}

	static bool DecodePair(const uint32_t (&src)[16], const uint32_t (&dst)[16],
		uint32_t level, uint64_t& base, uint64_t& bytes)
	{
		base = bytes = 0;
		if (!level || level >= 15 || src[5] != ((dst[5] & ~255u) | ((level - 1) << 4)))
			return false;
		for (unsigned i = 0; i < 16; ++i) {
			if (i != 5 && src[i] != dst[i])
				return false;
		}
		return Decode(dst, true, level, base, bytes);
	}

	// A full sampled view has minimum LOD zero and exposes every
	// level of the allocation. It is distinct from a blit source view.
	static bool DecodeView(const uint32_t (&words)[16], uint64_t& bytes)
	{
		bytes = 0;
		Image image = {};
		Level rect = {};
		if (!Layout(words, 0, image, rect) || (words[5] & 255) != image.levels - 1)
			return false;
		bytes = image.bytes;
		return true;
	}

	// Original J fixture. Use the same geometry as descriptor inspection.
	static bool GetLevelTileHull(uint32_t level, uint32_t& offsetBytes, uint32_t& bytes)
	{
		offsetBytes = bytes = 0;
		if (level >= kLevelCount)
			return false;
		Image image = {0, 0, 128, 128, kPitchBytes, kQPitchRows, kTileWidthPixels, 3, kLevelCount};
		Level rect = {};
		if (!Geometry(level, image, rect) || image.bytes != kUsedBytes)
			return false;
		offsetBytes = uint32_t(rect.begin);
		bytes = uint32_t(rect.end - rect.begin);
		return true;
	}

private:
	static uint32_t Minify(uint32_t n, unsigned level)
	{
		return n >> level ? n >> level : 1;
	}

	static uint32_t Align(uint32_t n, uint32_t tile)
	{
		return (n + tile - 1) & ~(tile - 1);
	}

	static bool Geometry(uint32_t selected, Image& image, Level& rect)
	{
		const uint32_t tile = image.tile;
		const uint64_t tileBytes = uint64_t(tile) * tile * 4;
		const uint64_t rowBytes = uint64_t(image.pitch) * tile;
		const uint32_t top = Align(image.height, tile);
		uint32_t split = 0, left = 0, right = 0;
		uint32_t x = 0, y = 0;
		if (selected >= image.levels)
			return false;
		for (unsigned i = 0; i < image.levels; ++i) {
			Level r = {x, y, Minify(image.width, i), Minify(image.height, i), 0, 0};
			if (i >= image.tail) {
				// 32 bpp column of icl_std_y_2d_miptail_offset_el.
				// Yf starts at slot 4, Ys at slot 0. All tail levels
				// are relative to the same tile-aligned origin.
				static const uint8_t slots[][2] = {
					{64,0}, {0,64}, {32,0}, {0,32}, {16,0}, {8,16}, {0,24},
					{0,16}, {8,8}, {8,0}, {0,8}, {0,0}, {0,4}, {4,0}, {4,4}
				};
				const unsigned slot = (tile == 32 ? 4 : 0) + i - image.tail;
				if (slot >= sizeof(slots) / sizeof(slots[0])
					|| slots[slot][0] + r.width > tile || slots[slot][1] + r.height > tile)
					return false;
				r.x += slots[slot][0];
				r.y += slots[slot][1];
			}
			if (r.x + r.width > image.pitch / 4 || r.y + r.height > image.rows)
				return false;
			r.begin = (r.y / tile) * rowBytes + (r.x / tile) * tileBytes;
			r.end = ((r.y + r.height - 1) / tile) * rowBytes
				+ (Align(r.x + r.width, tile) / tile) * tileBytes;
			if (r.end > image.bytes)
				image.bytes = r.end;
			if (i == selected)
				rect = r;
			if (i > image.tail)
				continue;
			// Upper row holds level zero, lower left level one. Stack
			// subsequent levels to its right up to the shared tail.
			if (i == 1) {
				split = Align(r.width, tile);
				left = Align(r.height, tile);
			} else if (i >= 2)
				right += Align(r.height, tile);
			if (i < image.tail) {
				x = split;
				y = top + right;
			}
		}
		const uint32_t lower = split + (right ? Align(Minify(image.width, 2), tile) : 0);
		const uint32_t upper = Align(image.width, tile);
		return image.pitch == 4 * (upper > lower ? upper : lower)
			&& image.rows == top + (left > right ? left : right)
			&& image.bytes && image.bytes <= uint64_t(image.pitch) * image.rows;
	}

	static bool Layout(const uint32_t (&w)[16], uint32_t level, Image& image, Level& rect)
	{
		if (w[0] != 0x231d7000 || (w[1] & 0xffff8000) != 0xe0000000
			|| (w[2] & 0xc000c000) || (w[3] & 0xfffc0000)
			|| w[4] || w[6] || w[7] != 0x09770000)
			return false;
		for (unsigned i = 10; i < 16; ++i) {
			if (w[i])
				return false;
		}
		const uint32_t mode = w[5] & ~0xfffu;
		if (mode != 0x40000 && mode != 0x80000)
			return false;
		image.tile = mode == 0x40000 ? 32 : 128;
		image.width = (w[2] & 0x3fff) + 1;
		image.height = (w[2] >> 16) + 1;
		image.pitch = w[3] + 1;
		image.rows = (w[1] & 0x7fff) * 4;
		// The standard-tile upload subset has whole four-texel groups
		// in each dimension. Other linear copy geometries are separate.
		if ((image.width | image.height) & 3)
			return false;
		const uint64_t raw = (uint64_t(w[9]) << 32) | w[8];
		const uint64_t half = kGpuLimit / 2;
		image.base = raw & (kGpuLimit - 1);
		if (!image.base || image.base % (image.tile * image.tile * 4)
			|| raw != (image.base < half ? image.base : image.base | ~(kGpuLimit - 1)))
			return false;

		// Single-level lightmaps have no tail and no lower row.
		// Otherwise require the complete chain through the 1x1 mip.
		const uint32_t tail = (w[5] >> 8) & 15;
		if (tail == 1 && image.rows == Align(image.height, image.tile))
			image.levels = 1;
		else {
			uint32_t n = image.width > image.height ? image.width : image.height;
			for (; n; n >>= 1)
				++image.levels;
		}
		// The first tail level must fit in the right half of one tile.
		while (image.tail < image.levels && (Minify(image.width, image.tail) > image.tile / 2
			|| Minify(image.height, image.tail) > image.tile))
			++image.tail;
		return tail == image.tail && Geometry(level, image, rect)
			&& image.bytes <= (image.base < half ? half : kGpuLimit) - image.base;
	}
};
#endif
