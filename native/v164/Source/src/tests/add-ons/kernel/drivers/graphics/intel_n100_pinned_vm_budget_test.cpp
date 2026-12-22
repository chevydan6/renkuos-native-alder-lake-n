// SPDX-License-Identifier: MIT
#include <assert.h>

#include <IntelN100PinnedVmBudget.h>

int
main()
{
	const uint64_t page = 4096;
	const uint64_t physical = UINT64_C(4) * 1024 * 1024 * 1024;
	const uint64_t clientLimit = IntelN100PinnedVmBudget::PerSessionLimit(physical);
	const uint64_t totalLimit = IntelN100PinnedVmBudget::TotalLimit(physical);
	assert(clientLimit == UINT64_C(384) * 1024 * 1024);
	assert(totalLimit == UINT64_C(512) * 1024 * 1024);
	assert(clientLimit < totalLimit);
	assert(IntelN100PinnedVmBudget::CanReserve(0, 0, page, physical));
	assert(IntelN100PinnedVmBudget::CanReserve(clientLimit - page,
		totalLimit - page, page, physical));
	assert(!IntelN100PinnedVmBudget::CanReserve(clientLimit, 0, page, physical));
	assert(!IntelN100PinnedVmBudget::CanReserve(0, totalLimit, page, physical));
	assert(!IntelN100PinnedVmBudget::CanReserve(0, 0, 0, physical));
	assert(!IntelN100PinnedVmBudget::CanReserve(clientLimit + 1, 0, page, physical));
	assert(!IntelN100PinnedVmBudget::CanReserve(0, totalLimit + 1, page, physical));
	assert(!IntelN100PinnedVmBudget::CanReserve(0, 0, clientLimit + 1, physical));
	// V66 RM001 before handle 30: six 2 MiB pools (12 MiB), one 2 MiB
	// shader pool, three 64 MiB user BOs (192 MiB), six 256 KiB BOs
	// (1.5 MiB), and eight small BOs/batches (52 KiB) = 207.55078125 MiB.
	const uint64_t v66Bound = UINT64_C(217632768);
	const uint64_t v66Request = UINT64_C(64) * 1024 * 1024;
	assert(v66Bound + v66Request == UINT64_C(284741632));
	assert(IntelN100PinnedVmBudget::CanReserve(v66Bound, v66Bound,
		v66Request, physical));
	assert(!IntelN100PinnedVmBudget::CanReserve(v66Bound, totalLimit,
		v66Request, physical));
	// Small systems keep a proportionate limit and never admit this trace.
	const uint64_t smallPhysical = UINT64_C(1024) * 1024 * 1024;
	assert(IntelN100PinnedVmBudget::PerSessionLimit(smallPhysical)
		== UINT64_C(128) * 1024 * 1024);
	assert(IntelN100PinnedVmBudget::TotalLimit(smallPhysical)
		== UINT64_C(256) * 1024 * 1024);
	assert(!IntelN100PinnedVmBudget::CanReserve(v66Bound, v66Bound,
		v66Request, smallPhysical));
	assert(!IntelN100PinnedVmBudget::CanReserve(0, 0, page, 0));
	uint64_t sessionCharge = v66Bound + v66Request;
	uint64_t totalCharge = sessionCharge;
	assert(IntelN100PinnedVmBudget::Release(sessionCharge, totalCharge,
		v66Request));
	assert(sessionCharge == v66Bound && totalCharge == v66Bound);
	assert(!IntelN100PinnedVmBudget::Release(sessionCharge, totalCharge,
		v66Bound + page));
	assert(sessionCharge == v66Bound && totalCharge == v66Bound);
	assert(IntelN100PinnedVmBudget::Release(sessionCharge, totalCharge,
		v66Bound));
	assert(sessionCharge == 0 && totalCharge == 0);
	return 0;
}
