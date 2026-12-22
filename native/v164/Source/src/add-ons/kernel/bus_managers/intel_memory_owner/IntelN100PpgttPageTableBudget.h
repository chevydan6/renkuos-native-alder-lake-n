// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_PPGTT_PAGE_TABLE_BUDGET_H
#define INTEL_N100_PPGTT_PAGE_TABLE_BUDGET_H

#include <stdint.h>

// Page-table backing is retained after unbind, so it needs its own budget
// rather than sharing the budget for currently pinned buffer pages.
class IntelN100PpgttPageTableBudget {
public:
	static uint64_t PerSessionLimit()
	{
		return UINT64_C(4096);
	}

	static uint64_t TotalLimit()
	{
		return UINT64_C(16384);
	}

	static bool CanReserve(uint64_t sessionPages, uint64_t totalPages,
		uint64_t requestedPages, uint64_t sessionLimit, uint64_t totalLimit)
	{
		return requestedPages != 0 && sessionPages <= sessionLimit
			&& totalPages <= totalLimit
			&& requestedPages <= sessionLimit - sessionPages
			&& requestedPages <= totalLimit - totalPages;
	}

	static bool Reserve(uint64_t& sessionPages, uint64_t& totalPages,
		uint64_t requestedPages, uint64_t sessionLimit, uint64_t totalLimit)
	{
		if (!CanReserve(sessionPages, totalPages, requestedPages, sessionLimit,
				totalLimit))
			return false;
		sessionPages += requestedPages;
		totalPages += requestedPages;
		return true;
	}

	static bool Release(uint64_t& sessionPages, uint64_t& totalPages,
		uint64_t releasedPages)
	{
		if (releasedPages == 0 || sessionPages < releasedPages
			|| totalPages < releasedPages)
			return false;
		sessionPages -= releasedPages;
		totalPages -= releasedPages;
		return true;
	}
};

#endif // INTEL_N100_PPGTT_PAGE_TABLE_BUDGET_H
