// SPDX-License-Identifier: MIT
// Include the patched Mesa src/vulkan/wsi directory when compiling.
#include "renku_resize_policy.h"
#include "IntelN100Gen12FrameExtent.h"
#include "modeled_extents.h"
#include <cassert>
#include <cstdio>

int main()
{
	using Frame = IntelN100Gen12FrameExtent;
	for (const auto& size : kSizes) {
		const bool small = size.width <= 256 && size.height <= 256;
		const Frame actual = {renku_render_axis(size.width, 1920, small),
			renku_render_axis(size.height, 1080, small)};
		assert(actual.width == size.width && actual.height == size.height);
		assert(actual.FitsFrame() && actual.RgbaOrDepth().Bytes() == size.rgba
			&& actual.Stencil().Bytes() == size.stencil);
		printf("PASS WSI and owner geometry %ux%u\n", actual.width, actual.height);
	}
	assert(renku_render_axis(255, 1920, true) == 128);
	assert(renku_render_axis(256, 1080, true) == 256);
	assert(renku_render_axis(UINT32_MAX, 1920, false) == Frame::MaxWidth);
	assert(renku_render_axis(UINT32_MAX, 1080, false) == Frame::MaxHeight);
}
