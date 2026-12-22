// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// Independent expected byte counts, including partial tiles at the edges.
struct ModeledExtent {
	uint32_t width, height, rgba, stencil;
};
static constexpr ModeledExtent kSizes[] = {
	{256, 256, 262144, 65536}, {320, 240, 393216, 131072},
	{512, 384, 786432, 262144}, {640, 480, 1310720, 393216},
	{800, 600, 2293760, 786432}, {1024, 768, 3145728, 786432},
	{1280, 720, 3932160, 983040}, {1600, 900, 6815744, 1835008},
	{1920, 1080, 8847360, 2621440}
};
