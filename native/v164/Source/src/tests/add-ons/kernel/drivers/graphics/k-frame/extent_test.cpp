// SPDX-License-Identifier: MIT
#include "IntelN100Gen12DepthAttachmentState.h"
#include "IntelN100Gen12FrameView.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

using State = IntelN100Gen12DepthAttachmentState;
using View = IntelN100Gen12FrameView;

// Modeled single-layer ISL packets. BE itself used a 256-square swapchain.
int main()
{
	const State::Extent size = {640, 480}, mismatch = {640, 479};
	uint32_t w[] = {
		0x78050006, 0x310009ff, 0x400000, 0, 0x03be04fe, 4, 0x84000000, 128,
		0x78060006, 0x300002ff, 0x540000, 0, 0x03be04fe, 4, 0x84000000, 128,
		0x78070003, 0x08000000, 0, 0, 0, 0x78040001, 0, 0
	};
	State::Pair pair;
	assert(!State::DecodePair(w, 24, pair));
	assert(!State::DecodePair(w, 24, pair, &mismatch));
	for (unsigned i : {1, 4, 7, 9, 12, 15}) {
		w[i] ^= 1;
		assert(!State::DecodePair(w, 24, pair, &size) && !pair.depth.bytes);
		w[i] ^= 1;
	}
	w[10] -= 65536;
	assert(!State::DecodePair(w, 24, pair, &size));
	w[10] += 65536;
	assert(State::DecodePair(w, 24, pair, &size));
	assert(pair.depth.rowPitch == 2560 && pair.depth.bytes == 1310720);
	assert(pair.stencil.rowPitch == 768 && pair.stencil.bytes == 393216);
	assert(!State::RelocatePair(w, 24, pair, 0x800000, 640 * 480 * 4,
		0x940000, 393216, &size));
	assert(!State::RelocatePair(w, 24, pair, 0x800000, 1310720,
		0x940000, 393215, &size));
	assert(w[2] == 0x400000 && w[10] == 0x540000);
	assert(State::RelocatePair(w, 24, pair, 0x800000, 1310720,
		0x940000, 393216, &size));
	assert(w[2] == 0x800000 && w[10] == 0x940000);
	const State::Extent shortFrame = {640, 360};
	w[4] = w[12] = (359u << 17) | (639u << 1);
	assert(!State::DecodePair(w, 24, pair, &shortFrame));
	w[7] = 96;
	assert(State::DecodePair(w, 24, pair, &shortFrame));
	assert(pair.depth.bytes == 983040 && pair.stencil.bytes == 393216);

	uint32_t color[16] = {0x231d7000, 0xe0000080, 0x01df027f,
		2559, 0, 0x00080100, 0, 0x09770000, 0x600000};
	const auto* raw = reinterpret_cast<const uint8_t*>(color);
	View::Range range;
	assert(!View::Decode(raw, sizeof(color), View::Color, range));
	assert(!View::Decode(raw, sizeof(color), View::Color, range, false, mismatch));
	for (auto role : {View::Color, View::Sampled}) {
		assert(View::Decode(raw, sizeof(color), role, range, role == View::Sampled, size));
		assert(range.bytes == 1310720 && View::Fits(range, 0x600000, 1310720));
		assert(!View::Fits(range, 0x600000, 1310719));
	}
	for (unsigned i : {1, 2, 3, 8}) {
		color[i] ^= 1;
		assert(!View::Decode(raw, sizeof(color), View::Color, range, false, size));
		color[i] ^= 1;
	}
	uint32_t clear[24] = {};
	for (unsigned i = 0; i < 24; ++i)
		clear[i] = i >= 8 && i < 16 ? 0 : w[i];
	clear[8] = 0x78060006;
	clear[9] = 0xe0000000;
	clear[13] = 4;
	State::Footprint depth;
	assert(State::DecodeSetup(clear, 24, depth, &shortFrame) && depth.bytes == 983040);
	assert(!State::DecodeSetup(clear, 24, depth));
	assert(!State::DecodeSetup(clear, 24, depth, &size));
	const uint32_t empty[16] = {0xf31c3000, 0x04000000, 0x01df027f};
	raw = reinterpret_cast<const uint8_t*>(empty);
	assert(View::Decode(raw, sizeof(empty), View::Null, range, false, size));
	assert(!View::Decode(raw, sizeof(empty), View::Null, range, false, mismatch));
	const State::Extent invalid = {0xffffffff, 480};
	assert(!invalid.Valid() && !invalid.Stencil().Bytes() && !invalid.RgbaOrDepth().Bytes());
	puts("PASS modeled TileYs extents, separate QPitch, padded bounds and relocation");
}
