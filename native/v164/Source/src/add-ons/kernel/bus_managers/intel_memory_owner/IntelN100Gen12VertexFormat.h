// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_VERTEX_FORMAT_H
#define INTEL_N100_GEN12_VERTEX_FORMAT_H

#include <stdint.h>


// Maps a deliberately small whitelist of GFX120 raw ISL SURFACE_FORMAT IDs
// to byte-addressable vertex-fetch sizes. These are hardware format IDs, not
// Vulkan VkFormat values. The whitelist is based on Mesa 26.3.0 isl.h,
// isl_format_layout.csv, and GFX120 vertex-fetch support in isl_format.c; it
// includes only reviewed formats with 1x1x1 layouts whose bpb is divisible by
// eight.
class IntelN100Gen12VertexFormat {
public:
	struct Info {
		uint32_t byteSize;
		// Conservative alignment when VK_EXT_legacy_vertex_attributes is not
		// enabled: component width for regular formats, whole packed size for
		// packed formats. This remains safe when the feature is enabled, though
		// that feature also permits some unaligned non-64-bit formats.
		uint32_t alignment;
	};

	// rawFormat is the nine-bit SourceElementFormat value from
	// VERTEX_ELEMENT_STATE. Returns false for IDs outside this explicit subset;
	// on failure, info is reset to {0, 0}.
	static bool Lookup(uint32_t rawFormat, Info& info)
	{
		info.byteSize = 0;
		info.alignment = 0;

		uint32_t byteSize = 0;
		uint32_t alignment = 0;
		switch (rawFormat) {
			// 8-bit scalar, RG, RGB, and RGBA formats: 1/2/3/4 bytes.
			case 320: case 321: case 322: case 323: case 329: case 330:
				byteSize = 1; alignment = 1; break;
			case 262: case 263: case 264: case 265: case 284: case 285:
				byteSize = 2; alignment = 1; break;
			case 403: case 404: case 405: case 406: case 456: case 457:
				byteSize = 3; alignment = 1; break;
			case 192: case 199: case 201: case 202: case 203: case 244:
			case 245:
				byteSize = 4; alignment = 1; break;

			// 16-bit scalar, RG, RGB, and RGBA formats: 2/4/6/8 bytes.
			case 266: case 267: case 268: case 269: case 270: case 286:
			case 287:
				byteSize = 2; alignment = 2; break;
			case 204: case 205: case 206: case 207: case 208: case 246:
			case 247:
				byteSize = 4; alignment = 2; break;
			case 411: case 412: case 413: case 414: case 415: case 432:
			case 433:
				byteSize = 6; alignment = 2; break;
			case 128: case 129: case 130: case 131: case 132: case 147:
			case 148:
				byteSize = 8; alignment = 2; break;

			// 32-bit scalar, RG, RGB, and RGBA formats: 4/8/12/16 bytes.
			case 214: case 215: case 216: case 241: case 242: case 248:
			case 249:
				byteSize = 4; alignment = 4; break;
			case 133: case 134: case 135: case 139: case 140: case 149:
			case 150:
				byteSize = 8; alignment = 4; break;
			case 64: case 65: case 66: case 67: case 68: case 69: case 70:
				byteSize = 12; alignment = 4; break;
			// Code zero is a valid RGBA32 float format, not an unknown sentinel.
			case 0: case 1: case 2: case 3: case 4: case 7: case 8:
				byteSize = 16; alignment = 4; break;

			// 64-bit component formats always retain eight-byte alignment.
			case 141: case 161:
				byteSize = 8; alignment = 8; break;
			case 5: case 33:
				byteSize = 16; alignment = 8; break;
			case 445:
				byteSize = 24; alignment = 8; break;
			case 407: case 444:
				byteSize = 32; alignment = 8; break;

			// Explicit 32-bit packed layouts: their strict alignment is 4 bytes.
			case 194: case 196: case 197: case 209: case 211: case 243:
			case 435: case 436: case 437: case 438: case 440: case 441:
			case 442: case 443:
				byteSize = 4; alignment = 4; break;

			default:
				return false;
		}

		info.byteSize = byteSize;
		info.alignment = alignment;
		return true;
	}
};

#endif // INTEL_N100_GEN12_VERTEX_FORMAT_H
