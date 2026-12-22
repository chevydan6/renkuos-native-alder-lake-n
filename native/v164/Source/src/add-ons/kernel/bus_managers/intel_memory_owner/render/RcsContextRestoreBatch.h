// SPDX-License-Identifier: MIT
#ifndef NATIVE_GPU_RCS_CONTEXT_RESTORE_BATCH_H
#define NATIVE_GPU_RCS_CONTEXT_RESTORE_BATCH_H

#include <stddef.h>
#include <stdint.h>

#include "RcsHardwareProfile.h"

namespace NativeGpu {

// Emits the hardware-profile context workaround state into an owner-owned
// post-context-restore batch, then reasserts the owner's GT_MODE binding-table
// alignment. The caller must bind this batch only through the kernel-built
// BB_PER_CTX_PTR field. GT_MODE is a masked write: bit 26 is the field mask,
// and bit 10 selects 256-byte mode; clear selects 32-byte mode.
class RcsContextRestoreBatch {
public:
	enum BtpAlignment {
		kBtpAlignmentUnspecified = 0,
		kBtpAlignment32Byte = 1,
		kBtpAlignment256Byte = 3
	};

	static const size_t kMaxDwords =
		2 + 2 * (RcsHardwareProfile::kMaxContextOperations + 1);

	static bool IsValidBtpAlignment(BtpAlignment alignment)
	{
		return alignment == kBtpAlignment32Byte
			|| alignment == kBtpAlignment256Byte;
	}

	static bool IsValid(const RcsHardwareProfile::Profile& profile,
		size_t capacityDwords)
	{
		if (profile.contextCount == 0
			|| profile.contextCount > RcsHardwareProfile::kMaxContextOperations
			|| profile.engineCount > 9 || profile.gtCount > 5)
			return false;

		for (unsigned i = 0; i < profile.contextCount; ++i) {
			const RcsHardwareProfile::Operation& operation = profile.context[i];
			if (operation.scope != RcsHardwareProfile::Context
				|| (operation.offset & 3) != 0
				|| operation.offset == UINT32_C(0x7008)
				|| (operation.kind != RcsHardwareProfile::Masked16
					&& operation.kind != RcsHardwareProfile::WriteOnly))
				return false;
			for (unsigned j = 0; j < i; ++j) {
				if (profile.context[j].offset == operation.offset)
					return false;
			}
		}

		const size_t requiredDwords = 2 + 2 * (profile.contextCount + 1);
		return capacityDwords >= requiredDwords && requiredDwords <= kMaxDwords;
	}

	static bool Build(const RcsHardwareProfile::Profile& profile,
		BtpAlignment alignment, uint32_t* output, size_t capacityDwords,
		size_t& writtenDwords)
	{
		writtenDwords = 0;
		if (output == NULL || !IsValidBtpAlignment(alignment)
			|| !IsValid(profile, capacityDwords))
			return false;
		const size_t requiredDwords = 2 + 2 * (profile.contextCount + 1);

		output[0] = UINT32_C(0x11000000)
			| (2 * (profile.contextCount + 1) - 1);
		for (unsigned i = 0; i < profile.contextCount; ++i) {
			output[1 + 2 * i] = profile.context[i].offset;
			output[2 + 2 * i] = profile.context[i].set;
		}
		const size_t alignmentOperation = 1 + 2 * profile.contextCount;
		output[alignmentOperation] = UINT32_C(0x7008); // GT_MODE
		output[alignmentOperation + 1] = UINT32_C(0x04000000)
			| (alignment == kBtpAlignment256Byte ? UINT32_C(0x00000400) : 0);
		output[alignmentOperation + 2] = UINT32_C(0x05000000);
		writtenDwords = requiredDwords;
		return true;
	}

	static bool Build(const RcsHardwareProfile::Profile* profile,
		BtpAlignment alignment, uint32_t* output, size_t capacityDwords,
		size_t& writtenDwords)
	{
		writtenDwords = 0;
		if (profile != NULL)
			return Build(*profile, alignment, output, capacityDwords,
				writtenDwords);
		if (output == NULL || !IsValidBtpAlignment(alignment)
			|| capacityDwords < 4)
			return false;
		output[0] = UINT32_C(0x11000003);
		output[1] = UINT32_C(0x7008);
		output[2] = UINT32_C(0x04000000)
			| (alignment == kBtpAlignment256Byte ? UINT32_C(0x00000400) : 0);
		output[3] = UINT32_C(0x05000000);
		writtenDwords = 4;
		return true;
	}
};

} // namespace NativeGpu

#endif // NATIVE_GPU_RCS_CONTEXT_RESTORE_BATCH_H
