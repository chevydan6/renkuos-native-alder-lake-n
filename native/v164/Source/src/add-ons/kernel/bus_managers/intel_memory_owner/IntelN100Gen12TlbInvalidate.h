// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_TLB_INVALIDATE_H
#define INTEL_N100_GEN12_TLB_INVALIDATE_H

#include <stddef.h>
#include <stdint.h>

// Bounded Gen12 MMIO invalidation request. Callers serialize GT reset and
// invalidation, hold the required forcewake domains, and prove the selected
// engine is safe to access. This helper does not publish or retire a VM root.
class IntelN100Gen12TlbInvalidate {
public:
	static const uint32_t kRenderRegister = 0xced8;
	static const uint32_t kBlitterRegister = 0xcee4;
	static const uint32_t kOaRegister = 0xceec;

	static const unsigned kMaximumPolls = 4096;

	enum Result {
		Success,
		Invalid,
		Unsafe,
		WriteFailed,
		ReadFailed,
		Timeout
	};

	struct Io {
		void* context;
		bool (*safe)(void*);
		bool (*read)(void*, uint32_t, uint32_t&);
		bool (*write)(void*, uint32_t, uint32_t);
		void (*pause)(void*);
	};

	static Result Run(const Io& io, uint32_t registerOffset,
		bool applyOaWorkaround, unsigned pollLimit)
	{
		if (io.safe == NULL || io.read == NULL || io.write == NULL
			|| io.pause == NULL || !IsEngineRegister(registerOffset)
			|| pollLimit == 0 || pollLimit > kMaximumPolls)
			return Invalid;

		if (!io.safe(io.context))
			return Unsafe;
		if (!io.write(io.context, registerOffset, 1))
			return WriteFailed;
		if (!io.safe(io.context))
			return Unsafe;

		// i915 applies Wa_2207587034 through the OA register when an affected
		// engine is awake. Keep the caller's platform decision explicit.
		if (applyOaWorkaround) {
			if (!io.safe(io.context))
				return Unsafe;
			if (!io.write(io.context, kOaRegister, 1))
				return WriteFailed;
			if (!io.safe(io.context))
				return Unsafe;
		}

		for (unsigned poll = 0; poll < pollLimit; ++poll) {
			if (!io.safe(io.context))
				return Unsafe;
			uint32_t value = 0;
			if (!io.read(io.context, registerOffset, value))
				return ReadFailed;
			if ((value & 1) == 0)
				return io.safe(io.context) ? Success : Unsafe;
			if (poll + 1 < pollLimit)
				io.pause(io.context);
		}

		return Timeout;
	}

private:
	static bool IsEngineRegister(uint32_t registerOffset)
	{
		return registerOffset == kRenderRegister
			|| registerOffset == kBlitterRegister;
	}
};

#endif // INTEL_N100_GEN12_TLB_INVALIDATE_H
