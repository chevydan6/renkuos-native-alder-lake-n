// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_LINEAR_COPY_LAYOUT_H
#define INTEL_N100_GEN12_LINEAR_COPY_LAYOUT_H

#include <string.h>

#include "IntelN100Gen12Geometry.h"
#include "IntelN100Gen12TypedReadPolicy.h"

// Bounds and input layouts for the full V57 and short Q2-009-C linear
// BLORP copies. These checks require already copied descriptor and vertex
// bytes. Separate validation establishes owner permissions and shader effects.
class IntelN100Gen12LinearCopyLayout {
public:
	typedef IntelN100Gen12TypedReadPolicy LayoutPolicy;

	struct Surface {
		const uint8_t* state;
		size_t stateBytes;
		uint64_t allocationId;
		uint64_t allocationBase;
		uint64_t allocationBytes;
	};

	struct Footprints {
		LayoutPolicy::SurfaceRead source;
		LayoutPolicy::SurfaceRead destination;
	};

	static bool Validate(const Surface& source, const Surface& destination,
		const uint8_t* positions, size_t positionBytes,
		const uint8_t* constants, size_t constantBytes, Footprints& output)
	{
		return ValidateCopy(source, destination, positions, positionBytes, constants,
			constantBytes, false, output);
	}

	static bool ValidateShort(const Surface& source, const Surface& destination,
		const uint8_t* positions, size_t positionBytes,
		const uint8_t* constants, size_t constantBytes, Footprints& output)
	{
		return ValidateCopy(source, destination, positions, positionBytes, constants,
			constantBytes, true, output);
	}

	// Q2-009-C fs-0100.bin. The sampler and target effects alone do not
	// establish the arithmetic between LD_LZ and RT_WRITE. Pin the exact
	// SIMD8 program, including the affine coordinate calculation.
	static const size_t kShortProgramBytes = 240;
	static bool IsShortCopyProgram(const void* bytes, size_t size)
	{
		static const uint8_t program[] = {
			0x40, 0x00, 0x04, 0x80, 0x10, 0x81, 0x05, 0x02, 0x44, 0x01, 0x14, 0x04,
			0x10, 0x10, 0x00, 0x11, 0x61, 0x00, 0x03, 0x00, 0x60, 0x0a, 0x05, 0x08,
			0x64, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x00, 0x80,
			0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x61, 0x00, 0x03, 0x00, 0x10, 0x01, 0x05, 0x00, 0x05, 0x02, 0x44, 0x00,
			0x00, 0x00, 0x00, 0x00, 0x61, 0x00, 0x03, 0x00, 0x10, 0x01, 0x05, 0x01,
			0x45, 0x02, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x02, 0x03, 0x00,
			0xa0, 0x01, 0x01, 0x21, 0x05, 0x00, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x61, 0x02, 0x03, 0x00, 0xa0, 0x01, 0x01, 0x20, 0x05, 0x01, 0x46, 0x00,
			0x00, 0x00, 0x00, 0x00, 0x5b, 0x01, 0x03, 0x00, 0xa0, 0x02, 0x04, 0x03,
			0xe4, 0x04, 0x0a, 0x0a, 0x01, 0x21, 0x64, 0x04, 0x5b, 0x00, 0x03, 0x00,
			0xa0, 0x02, 0x04, 0x04, 0xe4, 0x05, 0x0a, 0x0a, 0x01, 0x20, 0x64, 0x05,
			0x61, 0x02, 0x03, 0x00, 0x60, 0x0a, 0x05, 0x05, 0x05, 0x03, 0x46, 0x00,
			0x00, 0x00, 0x00, 0x00, 0x61, 0x02, 0x03, 0x00, 0x60, 0x0a, 0x05, 0x07,
			0x05, 0x04, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00, 0x31, 0x90, 0x03, 0x00,
			0x00, 0x00, 0x24, 0x7c, 0x0c, 0x05, 0x02, 0x20, 0x14, 0x07, 0xe8, 0x00,
			0x01, 0x20, 0x00, 0x80, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x00, 0x00, 0x00, 0x00, 0x61, 0x03, 0x04, 0x80, 0xa0, 0x4a, 0x01, 0x20,
			0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x32, 0x01, 0x03, 0x00,
			0x04, 0x00, 0x00, 0x00, 0x24, 0x7c, 0x00, 0x58, 0x00, 0x00, 0xc4, 0x00,
		};
		static_assert(sizeof(program) == kShortProgramBytes, "short copy program size");
		return bytes != NULL && size == sizeof(program) && memcmp(bytes, program, size) == 0;
	}

private:
	static bool ValidateCopy(const Surface& source, const Surface& destination,
		const uint8_t* positions, size_t positionBytes,
		const uint8_t* constants, size_t constantBytes, bool shortCopy, Footprints& output)
	{
		output = {};
		Footprints decoded = {};
		if (source.allocationId == 0 || destination.allocationId == 0
			|| source.allocationId == destination.allocationId
			|| !Decode(source, shortCopy, LayoutPolicy::kCopySource, decoded.source)
			|| !Decode(destination, shortCopy, LayoutPolicy::kCopyDestination, decoded.destination))
			return false;
		const auto& src = decoded.source;
		const auto& dst = decoded.destination;
		if (src.width != dst.width || src.height != dst.height
			|| src.rowPitchBytes != dst.rowPitchBytes || src.requiredBytes != dst.requiredBytes
			|| (src.baseAddress < dst.baseAddress + dst.requiredBytes
				&& dst.baseAddress < src.baseAddress + src.requiredBytes)
			|| !IntelN100Gen12Geometry::ValidateFullScreenRectangle(positions,
				positionBytes, dst.width, dst.height)
			|| !IntelN100Gen12Geometry::ValidateIdentityCopyConstants(constants, constantBytes, shortCopy))
			return false;
		output = decoded;
		return true;
	}

	static bool Decode(const Surface& surface, bool shortCopy,
		LayoutPolicy::ShortCopyRole role, LayoutPolicy::SurfaceRead& decoded)
	{
		const bool valid = shortCopy
			? LayoutPolicy::DecodeShortLinearUint(surface.state, surface.stateBytes, role, decoded)
			: LayoutPolicy::DecodePackedLinearRgba32Uint(surface.state, surface.stateBytes, decoded);
		return valid
			&& LayoutPolicy::ValidateAllocation(decoded, surface.allocationBase,
				surface.allocationBytes);
	}

};

#endif // INTEL_N100_GEN12_LINEAR_COPY_LAYOUT_H
