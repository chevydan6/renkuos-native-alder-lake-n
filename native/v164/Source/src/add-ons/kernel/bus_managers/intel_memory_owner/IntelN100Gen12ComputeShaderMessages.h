// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_COMPUTE_SHADER_MESSAGES_H
#define INTEL_N100_GEN12_COMPUTE_SHADER_MESSAGES_H

#include <stddef.h>
#include <stdint.h>


// Decode the SEND forms in the GFX120 compute pipeline. This is only a
// message decoder. Authorization requires independently proving active
// lanes, control flow, scoreboard dependencies and resource provenance.
class IntelN100Gen12ComputeShaderMessages {
public:
	enum Kind {
		MetadataBlockRead,
		BufferDwordRead,
		BufferDwordWrite,
		FlatThreeDwordRead,
		ThreadEnd
	};

	struct Message {
		Kind kind;
		unsigned bindingIndex;
		unsigned addressGrf;
		unsigned valueGrf;
		unsigned responseGrf;
	};

	static const size_t kInstructionBytes = 16;

	static bool Decode(const uint8_t* bytes, size_t length, Message& message)
	{
		message = {};
		if (bytes == NULL || length < kInstructionBytes)
			return false;

		const uint32_t control = Word(bytes);
		const uint32_t destination = Word(bytes + 4);
		const uint32_t source0 = Word(bytes + 8);
		const uint32_t source1 = Word(bytes + 12);
		const uint32_t sfid = source0 >> 28;
		const bool unmasked = (control & 0x80000000) != 0;
		const bool eot = (destination & 4) != 0;

		// One SIMD8 M0 SEND with immediate descriptors, direct GRFs, no
		// predicate and no extended address controls. SWSB is analyzed by
		// the caller because it also depends on adjacent instructions.
		if ((control & 0x7fff00ff) != 0x00030031
			|| (destination & 0x000307fb) != 0
			|| ((source0 | source1) & 0x10000) != 0
			|| (source0 & 0xff) > 0x1f
			|| (source1 & 0xff) > 0x1f)
			return false;

		const uint32_t desc = ((source1 >> 26) & 0x3) << 30
			| ((source0 >> 3) & 0x1f) << 25
			| ((destination >> 19) & 0x1f) << 20
			| ((source1 >> 17) & 0x1ff) << 11
			| ((source0 >> 17) & 0x7ff);
		const uint32_t exDesc = (source1 & 0xf0000000)
			| (source1 & 3) << 26 | (source0 & 3) << 24
			| ((destination >> 3) & 0x1fff) << 11
			| ((source1 >> 3) & 0x1f) << 6;

		const unsigned dst = destination >> 24;
		const unsigned addr = (source0 >> 8) & 0xff;
		const unsigned value = (source1 >> 8) & 0xff;
		const bool dstGrf = (destination & (1u << 18)) != 0;
		const bool addrGrf = (source0 & 4) != 0;
		const bool valueGrf = (source1 & 4) != 0;
		if (!addrGrf || addr >= 128 || (valueGrf && value >= 128)
			|| (dstGrf && dst >= 128))
			return false;

		if (!eot && !valueGrf && value == 0 && dstGrf && exDesc == 0) {
			if (unmasked && sfid == 9 && (desc & ~0xffu) == 0x02184000) {
				message = {MetadataBlockRead, desc & 255, addr, 0, dst};
				return true;
			}
			if (!unmasked && sfid == 12 && (desc & ~0xffu) == 0x02106e00) {
				message = {BufferDwordRead, desc & 255, addr, 0, dst};
				return true;
			}
			if (!unmasked && sfid == 12 && desc == 0x043468fd
				&& addr < 127 && dst < 126) {
				message = {FlatThreeDwordRead, 0, addr, 0, dst};
				return true;
			}
		}
		if (!eot && !unmasked && !dstGrf && dst == 0 && valueGrf
			&& sfid == 12 && exDesc == 64 && (desc & ~0xffu) == 0x02026e00) {
			message = {BufferDwordWrite, desc & 255, addr, value, 0};
			return true;
		}
		if (eot && unmasked && !dstGrf && dst == 0 && !valueGrf
			&& value == 0 && sfid == 7 && addr >= 112
			&& exDesc == 0 && desc == 0x02000000) {
			message = {ThreadEnd, 0, addr, 0, 0};
			return true;
		}
		return false;
	}

private:
	static uint32_t Word(const uint8_t* bytes)
	{
		return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8
			| (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
	}
};

#endif
