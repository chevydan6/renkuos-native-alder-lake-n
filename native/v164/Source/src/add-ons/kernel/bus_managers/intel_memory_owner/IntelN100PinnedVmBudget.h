// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_PINNED_VM_BUDGET_H
#define INTEL_N100_PINNED_VM_BUDGET_H

#include <stdint.h>

// Retain at least 7/8 of accessible RAM outside one render session and 3/4
// outside all render sessions. Keep the original 512 MiB global hard cap.
class IntelN100PinnedVmBudget {
public:
	static uint64_t PerSessionLimit(uint64_t physicalBytes)
	{
		const uint64_t cap = UINT64_C(384) * 1024 * 1024;
		const uint64_t share = physicalBytes / 8;
		return share < cap ? share : cap;
	}

	static uint64_t TotalLimit(uint64_t physicalBytes)
	{
		const uint64_t cap = UINT64_C(512) * 1024 * 1024;
		const uint64_t share = physicalBytes / 4;
		return share < cap ? share : cap;
	}

	static bool CanReserve(uint64_t sessionBytes, uint64_t totalBytes,
		uint64_t requestedBytes, uint64_t physicalBytes)
	{
		const uint64_t sessionLimit = PerSessionLimit(physicalBytes);
		const uint64_t totalLimit = TotalLimit(physicalBytes);
		return requestedBytes != 0 && sessionBytes <= sessionLimit
			&& totalBytes <= totalLimit
			&& requestedBytes <= sessionLimit - sessionBytes
			&& requestedBytes <= totalLimit - totalBytes;
	}

	static bool Release(uint64_t& sessionBytes, uint64_t& totalBytes,
		uint64_t releasedBytes)
	{
		if (releasedBytes == 0 || sessionBytes < releasedBytes
			|| totalBytes < releasedBytes)
			return false;
		sessionBytes -= releasedBytes;
		totalBytes -= releasedBytes;
		return true;
	}
};

#endif // INTEL_N100_PINNED_VM_BUDGET_H
