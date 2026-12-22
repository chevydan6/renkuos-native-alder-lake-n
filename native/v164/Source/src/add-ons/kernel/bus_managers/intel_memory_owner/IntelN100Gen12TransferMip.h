// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_TRANSFER_MIP_H
#define INTEL_N100_GEN12_TRANSFER_MIP_H

#include <stdint.h>

// Preflight only. GFX120 2D Y0, RGBA8, one plane and one layer. Follow
// ISL's standard 2D layout: level 1 below level 0, levels 2+ stacked to
// the right of level 1. Tile sharing does not imply texel overlap.
class IntelN100Gen12TransferMip {
public:
	struct Image {
		uint64_t address;
		uint64_t bytes;
		uint32_t width;
		uint32_t height;
		uint32_t pitch;
		uint32_t levels;
	};

	struct Rect {
		uint32_t x, y, width, height;
	};

	struct Pair {
		Image image;
		uint32_t level;
		Rect source, destination;
	};

	static bool Decode(const uint32_t (&src)[16], const uint32_t (&dst)[16],
		Pair& output)
	{
		output = {};
		for (unsigned i = 0; i < 16; ++i) {
			if (i != 5 && src[i] != dst[i])
				return false;
		}

		Pair pair = {};
		const uint32_t level = dst[5] & 15;
		if (!Layout(src, level, pair) || level == 0
			|| dst[5] != ((pair.image.levels << 8) | (level << 4) | level)
			|| src[5] != ((pair.image.levels << 8) | ((level - 1) << 4)))
			return false;
		output = pair;
		return true;
	}

	static bool DecodeBase(const uint32_t (&words)[16], Image& image)
	{
		image = {};
		Pair pair = {};
		if (!Layout(words, 0, pair) || words[5] != pair.image.levels << 8)
			return false;
		image = pair.image;
		return true;
	}

private:
	static bool Layout(const uint32_t (&src)[16], uint32_t level, Pair& pair)
	{
		// RGBA8 UNORM, HALIGN 8, VALIGN 4, no aux, offsets or array.
		if (src[0] != 0x231db000 || (src[1] & 0xffff8000) != 0xe0000000
			|| (src[2] & 0xc000c000) != 0 || (src[3] & 0xfffc0000) != 0
			|| src[4] != 0 || src[6] != 0 || src[7] != 0x09770000)
			return false;
		for (unsigned i = 10; i < 16; ++i) {
			if (src[i] != 0)
				return false;
		}

		Image image = {};
		const uint64_t raw = uint64_t(src[9]) << 32 | src[8];
		const uint64_t limit = UINT64_C(1) << 48;
		image.address = raw & (limit - 1);
		if (image.address == 0 || image.address % 4096 != 0
			|| (raw != image.address && (image.address < limit / 2
				|| raw != (image.address | ~(limit - 1)))))
			return false;
		image.width = (src[2] & 0x3fff) + 1;
		image.height = (src[2] >> 16) + 1;
		image.pitch = src[3] + 1;
		if (image.pitch % 128 != 0)
			return false;

		// Only full chains. The descriptor's 14-bit dimensions bound this
		// to 15 levels. Each sampled view exposes only the previous LOD.
		uint32_t longest = image.width > image.height ? image.width : image.height;
		for (; longest != 0; longest >>= 1)
			++image.levels;
		if (level >= image.levels)
			return false;
		uint32_t top = Align(image.height, 4);
		uint32_t left = 0, right = 0;
		uint32_t split = Align(Minify(image.width, 1), 8);
		for (uint32_t i = 0; i < image.levels; ++i) {
			Rect rect = {i < 2 ? 0 : split, i == 0 ? 0 : top + right,
				Minify(image.width, i), Minify(image.height, i)};
			if (rect.x + Align(rect.width, 8) > image.pitch / 4)
				return false;
			// Gen12 Y0 at 32 bpp has 32x32 pixel tiles. Match ISL's
			// isl_surf_get_image_range_B_tile for the last pixel of
			// each LOD. Keep intervening pitch gaps, but exclude any
			// whole tiles beyond the highest touched tile in the chain.
			const uint32_t lastRow = (rect.y + rect.height - 1) / 32;
			const uint32_t endColumn = Align(rect.x + rect.width, 32) / 32;
			const uint64_t end = uint64_t(lastRow) * 32 * image.pitch
				+ uint64_t(endColumn) * 4096;
			if (end > image.bytes)
				image.bytes = end;
			if (i == 1)
				left = Align(rect.height, 4);
			else if (i > 1)
				right += Align(rect.height, 4);
			if (i + 1 == level)
				pair.source = rect;
			if (i == level)
				pair.destination = rect;
		}
		const uint32_t rows = top + (left > right ? left : right);
		if (rows != (src[1] & 0x7fff) * 4)
			return false;
		if (!image.bytes || image.bytes > uint64_t(Align(rows, 32)) * image.pitch
			|| image.bytes > limit - image.address)
			return false;
		pair.image = image;
		pair.level = level;
		return true;
	}

	static uint32_t Minify(uint32_t n, uint32_t level)
	{
		return (n >> level) == 0 ? 1 : n >> level;
	}

	static uint32_t Align(uint32_t n, uint32_t alignment)
	{
		return (n + alignment - 1) & ~(alignment - 1);
	}
};

#endif
