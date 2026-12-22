// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_CPS_GROUP_H
#define INTEL_N100_GEN12_CPS_GROUP_H

#include <stddef.h>
#include <stdint.h>

// GFX120 uses one 32-byte CPS_STATE per viewport. This policy accepts
// ANV's constant 1x1 configuration and its zeroed unused fields only.
class IntelN100Gen12CpsGroup {
public:
	static constexpr size_t kAlignment = 32;
	static constexpr size_t kGroupBytes = 16 * 32;

	static bool Validate(const uint8_t* bytes, size_t size)
	{
		if (bytes == NULL || size != kGroupBytes)
			return false;
		const uint8_t entry[32] = {0x80, 0x10, 0x80};
		for (size_t i = 0; i < kGroupBytes; ++i) {
			if (bytes[i] != entry[i % sizeof(entry)])
				return false;
		}
		return true;
	}
};

#endif // INTEL_N100_GEN12_CPS_GROUP_H
