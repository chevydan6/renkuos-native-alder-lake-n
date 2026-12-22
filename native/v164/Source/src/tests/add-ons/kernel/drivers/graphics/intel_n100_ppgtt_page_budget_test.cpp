// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include <IntelN100PpgttVm.h>
#include <IntelN100PpgttPageTableBudget.h>

static const unsigned kFakePageCount = 16;
static const uint64_t kFakeDmaBase = UINT64_C(0x1000000);
static const uint64_t kTestSessionLimit = 8;
static const uint64_t kTestTotalLimit = 16;
static const uint64_t kTwoMiB = UINT64_C(2) * 1024 * 1024;

struct SharedBudget {
	uint64_t pages;
	uint64_t limit;

	explicit SharedBudget(uint64_t pageLimit)
		: pages(0), limit(pageLimit)
	{
	}
};

struct FakePageAllocator {
	alignas(4096) uint64_t pages[kFakePageCount][512];
	bool used[kFakePageCount];
	SharedBudget& globalBudget;
	uint64_t sessionPages;
	uint64_t sessionLimit;
	unsigned allocationAttempts;
	unsigned allocations;
	unsigned frees;
	unsigned failAtAllocation;
	unsigned failAtFree;
	unsigned freeAttempts;
	bool failAllocationWithDescriptor;

	FakePageAllocator(SharedBudget& global, uint64_t pageLimit)
		: pages(), used(), globalBudget(global), sessionPages(0),
		  sessionLimit(pageLimit), allocationAttempts(0), allocations(0), frees(0),
		  failAtAllocation(0), failAtFree(0), freeAttempts(0),
		  failAllocationWithDescriptor(false)
	{
	}

	static bool Retain(void*)
	{
		return true;
	}

	static void Release(void*)
	{
	}

	static bool Allocate(void* context, IntelN100PpgttVm::Page& page)
	{
		FakePageAllocator& allocator = *(FakePageAllocator*)context;
		if (!IntelN100PpgttPageTableBudget::Reserve(allocator.sessionPages,
				allocator.globalBudget.pages, 1, allocator.sessionLimit,
				allocator.globalBudget.limit))
			return false;

		++allocator.allocationAttempts;
		bool fail = allocator.allocationAttempts == allocator.failAtAllocation;
		if (fail && !allocator.failAllocationWithDescriptor) {
			assert(IntelN100PpgttPageTableBudget::Release(
				allocator.sessionPages, allocator.globalBudget.pages, 1));
			return false;
		}

		for (unsigned i = 0; i < kFakePageCount; ++i) {
			if (allocator.used[i])
				continue;
			allocator.used[i] = true;
			++allocator.allocations;
			page.token = i + 1;
			page.cpu = allocator.pages[i];
			page.dma = kFakeDmaBase + (uint64_t)i * 4096;
			return !fail;
		}

		assert(IntelN100PpgttPageTableBudget::Release(
			allocator.sessionPages, allocator.globalBudget.pages, 1));
		return false;
	}

	static bool Free(void* context, uint64_t token)
	{
		FakePageAllocator& allocator = *(FakePageAllocator*)context;
		++allocator.freeAttempts;
		if (allocator.freeAttempts == allocator.failAtFree)
			return false;
		if (token == 0 || token > kFakePageCount || !allocator.used[token - 1])
			return false;
		if (!IntelN100PpgttPageTableBudget::Release(
				allocator.sessionPages, allocator.globalBudget.pages, 1))
			return false;
		allocator.used[token - 1] = false;
		++allocator.frees;
		return true;
	}

	IntelN100PpgttVm::Backend Backend()
	{
		IntelN100PpgttVm::Backend backend = {
			this, Retain, Release, Allocate, Free
		};
		return backend;
	}
};

alignas(4096) static uint64_t sDataPage[512];

static IntelN100PpgttVm::Page
DataPage()
{
	IntelN100PpgttVm::Page page = {};
	page.token = UINT64_C(0x10000);
	page.cpu = sDataPage;
	page.dma = UINT64_C(0x40000000);
	return page;
}


static void
TestProductionBudgetBoundaries()
{
	uint64_t sessionPages =
		IntelN100PpgttPageTableBudget::PerSessionLimit() - 1;
	uint64_t totalPages =
		IntelN100PpgttPageTableBudget::TotalLimit() - 1;
	assert(IntelN100PpgttPageTableBudget::Reserve(sessionPages, totalPages, 1,
		IntelN100PpgttPageTableBudget::PerSessionLimit(),
		IntelN100PpgttPageTableBudget::TotalLimit()));
	assert(sessionPages == IntelN100PpgttPageTableBudget::PerSessionLimit());
	assert(totalPages == IntelN100PpgttPageTableBudget::TotalLimit());
	assert(!IntelN100PpgttPageTableBudget::Reserve(sessionPages, totalPages, 1,
		IntelN100PpgttPageTableBudget::PerSessionLimit(),
		IntelN100PpgttPageTableBudget::TotalLimit()));
	assert(sessionPages == IntelN100PpgttPageTableBudget::PerSessionLimit());
	assert(totalPages == IntelN100PpgttPageTableBudget::TotalLimit());
}


static void
TestSparseWindowChurnUsesAndRetainsExpectedPageBudget()
{
	assert(IntelN100PpgttPageTableBudget::PerSessionLimit() == 4096);
	assert(IntelN100PpgttPageTableBudget::TotalLimit() == 16384);
	SharedBudget globalBudget(kTestTotalLimit);
	FakePageAllocator allocator(globalBudget, kTestSessionLimit);
	IntelN100PpgttVm vm;
	assert(vm.Initialize(allocator.Backend(), IntelN100DirectoryUncached));
	IntelN100PpgttVm::Page page = DataPage();
	const uint64_t firstWindow = kTwoMiB;
	unsigned allocations = allocator.allocationAttempts;

	assert(vm.MapPages(firstWindow, &page, 1, 3, true));
	assert(vm.PageTablePageCount() == 4);
	assert(allocator.sessionPages == 4 && globalBudget.pages == 4);
	assert(vm.UnmapPages(firstWindow, 1));

	// The final 4 KiB page in this 2 MiB bucket uses the same PT page.
	assert(vm.MapPages(firstWindow + kTwoMiB - 4096, &page, 1, 3, true));
	assert(vm.PageTablePageCount() == 4);
	assert(allocator.allocationAttempts == allocations + 3);
	assert(vm.UnmapPages(firstWindow + kTwoMiB - 4096, 1));

	// The next bucket begins at the exact 2 MiB boundary and needs one PT page.
	for (unsigned window = 1; window < 5; ++window) {
		const uint64_t address = firstWindow + window * kTwoMiB;
		assert(vm.MapPages(address, &page, 1, 3, true));
		assert(vm.UnmapPages(address, 1));
		assert(vm.PageTablePageCount() == 4 + window);
		assert(allocator.sessionPages == 4 + window);
		assert(globalBudget.pages == 4 + window);
	}
	assert(allocator.sessionPages == kTestSessionLimit);

	// A retained window can still be reused at the quota, but the next new
	// 2 MiB window must fail before allocating another table page.
	const unsigned attemptsAtLimit = allocator.allocationAttempts;
	const uint64_t lastExistingWindow = firstWindow + 4 * kTwoMiB;
	assert(vm.MapPages(lastExistingWindow, &page, 1, 3, true));
	assert(vm.UnmapPages(lastExistingWindow, 1));
	assert(!vm.MapPages(firstWindow + 5 * kTwoMiB, &page, 1, 3, true));
	assert(vm.CurrentState() == IntelN100PpgttVm::Ready);
	assert(vm.PageTablePageCount() == kTestSessionLimit);
	assert(allocator.allocationAttempts == attemptsAtLimit);
	assert(allocator.sessionPages == kTestSessionLimit);
	assert(globalBudget.pages == kTestSessionLimit);
	assert(vm.Release());
	assert(allocator.sessionPages == 0 && globalBudget.pages == 0);
	assert(allocator.allocations == allocator.frees);
}


static void
TestGlobalPageBudgetRejectsAllocationWithoutDamagingOtherVm()
{
	SharedBudget globalBudget(5);
	FakePageAllocator firstAllocator(globalBudget, 8);
	FakePageAllocator secondAllocator(globalBudget, 8);
	IntelN100PpgttVm firstVm;
	IntelN100PpgttVm secondVm;
	assert(firstVm.Initialize(firstAllocator.Backend(),
		IntelN100DirectoryUncached));
	IntelN100PpgttVm::Page page = DataPage();
	assert(firstVm.MapPages(kTwoMiB, &page, 1, 3, true));
	assert(firstVm.UnmapPages(kTwoMiB, 1));
	assert(globalBudget.pages == 4);
	assert(secondVm.Initialize(secondAllocator.Backend(),
		IntelN100DirectoryUncached));
	assert(globalBudget.pages == 5);

	const unsigned attemptsAtLimit = secondAllocator.allocationAttempts;
	const uint64_t secondAddress = UINT64_C(1) << 39;
	assert(!secondVm.MapPages(secondAddress, &page, 1, 3, true));
	assert(secondVm.CurrentState() == IntelN100PpgttVm::Ready);
	assert(secondVm.PageTablePageCount() == 1);
	assert(secondAllocator.allocationAttempts == attemptsAtLimit);
	assert(globalBudget.pages == 5);

	assert(firstVm.Release());
	assert(globalBudget.pages == 1);
	assert(secondVm.MapPages(secondAddress, &page, 1, 3, true));
	assert(secondVm.UnmapPages(secondAddress, 1));
	assert(secondVm.Release());
	assert(globalBudget.pages == 0);
}


static void
TestFailedRollbackFreeRemainsChargedUntilReleaseRetry()
{
	SharedBudget globalBudget(16);
	FakePageAllocator allocator(globalBudget, 8);
	IntelN100PpgttVm vm;
	assert(vm.Initialize(allocator.Backend(), IntelN100DirectoryUncached));
	allocator.failAtAllocation = allocator.allocationAttempts + 2;
	allocator.failAtFree = 1;
	IntelN100PpgttVm::Page page = DataPage();
	assert(!vm.MapPages(UINT64_C(1) << 39, &page, 1, 3, true));
	assert(vm.CurrentState() == IntelN100PpgttVm::Retained);
	assert(vm.PageTablePageCount() == 2);
	assert(allocator.sessionPages == 2 && globalBudget.pages == 2);

	assert(vm.Release());
	assert(vm.CurrentState() == IntelN100PpgttVm::Empty);
	assert(allocator.sessionPages == 0 && globalBudget.pages == 0);
	assert(allocator.allocations == allocator.frees);
}


static void
TestFailedReleaseFreeRemainsChargedUntilRetry()
{
	SharedBudget globalBudget(16);
	FakePageAllocator allocator(globalBudget, 8);
	IntelN100PpgttVm vm;
	assert(vm.Initialize(allocator.Backend(), IntelN100DirectoryUncached));
	allocator.failAtFree = allocator.freeAttempts + 1;

	assert(!vm.Release());
	assert(vm.CurrentState() == IntelN100PpgttVm::Retained);
	assert(vm.PageTablePageCount() == 1);
	assert(allocator.sessionPages == 1 && globalBudget.pages == 1);

	assert(vm.Release());
	assert(vm.CurrentState() == IntelN100PpgttVm::Empty);
	assert(allocator.sessionPages == 0 && globalBudget.pages == 0);
}


static void
TestAllocationFailureWithDescriptorKeepsCharge()
{
	// This VM intentionally remains reachable: an ambiguous descriptor cannot
	// be freed safely, and the production close reaper likewise retains it.
	static SharedBudget globalBudget(16);
	static FakePageAllocator allocator(globalBudget, 8);
	allocator.failAtAllocation = 1;
	allocator.failAllocationWithDescriptor = true;
	static IntelN100PpgttVm vm;

	assert(!vm.Initialize(allocator.Backend(), IntelN100DirectoryUncached));
	assert(vm.CurrentState() == IntelN100PpgttVm::Ambiguous);
	assert(vm.PageTablePageCount() == 1);
	assert(allocator.sessionPages == 1 && globalBudget.pages == 1);
	assert(!vm.Release());
	assert(allocator.sessionPages == 1 && globalBudget.pages == 1);
}


int
main()
{
	TestProductionBudgetBoundaries();
	TestSparseWindowChurnUsesAndRetainsExpectedPageBudget();
	TestGlobalPageBudgetRejectsAllocationWithoutDamagingOtherVm();
	TestFailedRollbackFreeRemainsChargedUntilReleaseRetry();
	TestFailedReleaseFreeRemainsChargedUntilRetry();
	TestAllocationFailureWithDescriptorKeepsCharge();
	return 0;
}
