// SPDX-License-Identifier: MIT
#ifndef NATIVE_GPU_RCS_RETIRE_BATCH_H
#define NATIVE_GPU_RCS_RETIRE_BATCH_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace NativeGpu {

// CPU-only builder for an owner-controlled retire batch. The three
// MI_STORE_DATA_IMM packets follow the restricted Gen12 dword PPGTT form in
// IntelN100Gen12BatchValidator.h, pinned there to Mesa 26.3.0
// src/intel/genxml/gen120.xml; MI_BATCH_BUFFER_END matches the owner-built
// ring in NativeRender.inc and the Gen12 context batch. Building these words
// does not establish that the address is mapped, that the batch is visible, or
// that the GPU executes the stores or terminator. The caller must prove those
// hardware and ownership conditions before relying on the cookie.
class RcsRetireBatch {
public:
	static constexpr size_t kStoreDwordCount = 4;
	static constexpr size_t kStoreCount = 3;
	static constexpr size_t kDwordCount = kStoreDwordCount * kStoreCount + 1;
	static constexpr size_t kByteCount = kDwordCount * sizeof(uint32_t);
	static constexpr uint64_t kPpgttAddressLimit = UINT64_C(1) << 48;
	static constexpr uint32_t kMiStoreDataImmediate = UINT32_C(0x10000002);
	static constexpr uint32_t kMiBatchBufferEnd = UINT32_C(0x05000000);

	// Store nonce, its complement, and sequence in three consecutive PPGTT
	// dwords, then terminate. Output capacity is measured in dwords. On failure,
	// no output words are changed and *_dwordsWritten is zero when available.
	static bool Build(uint32_t* output, size_t outputDwordCapacity,
		uint64_t cookieGpuAddress, uint32_t nonce, uint32_t sequence,
		size_t& dwordsWritten)
	{
		dwordsWritten = 0;
		if (output == NULL || outputDwordCapacity < kDwordCount
			|| outputDwordCapacity > SIZE_MAX / sizeof(uint32_t)
			|| (reinterpret_cast<uintptr_t>(output)
				& (alignof(uint32_t) - 1)) != 0
			|| reinterpret_cast<uintptr_t>(output)
				> UINTPTR_MAX - outputDwordCapacity * sizeof(uint32_t)
			|| sequence == 0 || (cookieGpuAddress & (sizeof(uint32_t) - 1)) != 0
			|| cookieGpuAddress >= kPpgttAddressLimit
			|| cookieGpuAddress > kPpgttAddressLimit - kStoreCount * sizeof(uint32_t))
			return false;

		uint32_t batch[kDwordCount];
		for (size_t i = 0; i < kStoreCount; ++i) {
			const uint64_t address = cookieGpuAddress + i * sizeof(uint32_t);
			const size_t offset = i * kStoreDwordCount;
			batch[offset] = kMiStoreDataImmediate;
			batch[offset + 1] = uint32_t(address);
			batch[offset + 2] = uint32_t(address >> 32);
			batch[offset + 3] = i == 0 ? nonce
				: i == 1 ? ~nonce : sequence;
		}
		batch[kDwordCount - 1] = kMiBatchBufferEnd;
		memcpy(output, batch, sizeof(batch));
		dwordsWritten = kDwordCount;
		return true;
	}
};

} // namespace NativeGpu

#endif // NATIVE_GPU_RCS_RETIRE_BATCH_H
