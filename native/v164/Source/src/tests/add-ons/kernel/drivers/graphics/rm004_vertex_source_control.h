// SPDX-License-Identifier: MIT
// Source-derived control ONLY, never physical capture evidence.
// RenkuMark src/workloads.cpp draw_rgb_triangle and src/modules/rm004.cpp record.
// Three vertices per draw, 24-byte stride: vec2 position, vec3 color, alpha.
static const uint32 kRm004_base[18] = {
	0x00000000, 0xbf47ae14, 0x3f800000, 0x00000000, 0x00000000, 0x3f800000,
	0xbf4a3d71, 0x3f3d70a4, 0x00000000, 0x3f800000, 0x00000000, 0x3f800000,
	0x3f4a3d71, 0x3f3d70a4, 0x00000000, 0x00000000, 0x3f800000, 0x3f800000,
};
static const uint32 kRm004_overlay[18] = {
	0xbe800000, 0xbe800000, 0x3f800000, 0x3f800000, 0x00000000, 0x3f000000,
	0x3e800000, 0xbe800000, 0x3f800000, 0x3f800000, 0x00000000, 0x3f000000,
	0x00000000, 0x3e800000, 0x3f800000, 0x3f800000, 0x00000000, 0x3f000000,
};
