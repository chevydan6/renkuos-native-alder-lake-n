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

	// Views over the owner's bounds shrink as a whole, keeping the aspect.
	static_assert(RENKU_MAX_WIDTH == Frame::MaxWidth && RENKU_MAX_HEIGHT == Frame::MaxHeight,
		"Mesa's surface cap must match the kernel frame workspace");
	struct { uint32_t vw, vh, w, h; } const views[] = {
		{1920, 1080, 1920, 1080}, {1280, 1024, 1280, 1024}, {2560, 1440, 1920, 1080},
		{2560, 1600, 1728, 1080}, {3840, 2160, 1920, 1080}, {3440, 1440, 1920, 803},
		{1080, 1920, 607, 1080}, {1920, 1200, 1728, 1080}, {2000, 100, 1920, 128},
		{200, 300, 200, 300}, {200, 200, 128, 128}, {UINT32_MAX, UINT32_MAX, 1080, 1080},
		{UINT32_MAX, 0, 1920, 128}, {0, UINT32_MAX, 128, 1080},
	};
	for (const auto& v : views) {
		uint32_t w = 0, h = 0;
		renku_render_extent(v.vw, v.vh, &w, &h);
		if (w != v.w || h != v.h)
			printf("FAIL view %ux%u -> %ux%u, want %ux%u\n", v.vw, v.vh, w, h, v.w, v.h);
		assert(w == v.w && h == v.h);
		assert(Frame{w, h}.FitsFrame());
	}
	printf("PASS aspect-preserving surface extents\n");
}
