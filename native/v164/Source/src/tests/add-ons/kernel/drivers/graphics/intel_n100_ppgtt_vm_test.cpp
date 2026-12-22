#include <assert.h>
#include <stdint.h>
#include <string.h>

#include <IntelN100PpgttVm.h>

static const unsigned kFakePageCount = 32;
static const uint64_t kFakeDmaBase = UINT64_C(0x1000000);

struct FakePageAllocator {
	alignas(4096) uint64_t pages[kFakePageCount][512];
	bool used[kFakePageCount];
	unsigned allocationAttempts;
	unsigned allocations;
	unsigned frees;
	unsigned failAtAllocation;
	unsigned freeAttempts;
	unsigned failAtFree;
	unsigned retains;
	unsigned releases;

	FakePageAllocator()
		: pages(), used(), allocationAttempts(0), allocations(0), frees(0),
		  failAtAllocation(0), freeAttempts(0), failAtFree(0), retains(0),
		  releases(0)
	{
	}

	static bool Retain(void* context)
	{
		FakePageAllocator& allocator = *(FakePageAllocator*)context;
		++allocator.retains;
		return true;
	}

	static void Release(void* context)
	{
		FakePageAllocator& allocator = *(FakePageAllocator*)context;
		++allocator.releases;
	}

	static bool Allocate(void* context, IntelN100PpgttVm::Page& page)
	{
		FakePageAllocator& allocator = *(FakePageAllocator*)context;
		++allocator.allocationAttempts;
		if (allocator.allocationAttempts == allocator.failAtAllocation)
			return false;

		for (unsigned i = 0; i < kFakePageCount; ++i) {
			if (allocator.used[i])
				continue;
			allocator.used[i] = true;
			++allocator.allocations;
			page.token = i + 1;
			page.cpu = allocator.pages[i];
			page.dma = kFakeDmaBase + (uint64_t)i * 4096;
			return true;
		}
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

alignas(4096) static uint64_t sDataPages[3][512];

static IntelN100PpgttVm::Page
DataPage(unsigned index)
{
	IntelN100PpgttVm::Page page = {};
	page.token = UINT64_C(0x10000) + index;
	page.cpu = sDataPages[index];
	page.dma = UINT64_C(0x40000000) + (uint64_t)index * 4096;
	return page;
}


static uint64_t*
FakeTableForDma(FakePageAllocator& allocator, uint64_t dma)
{
	if (dma < kFakeDmaBase || ((dma - kFakeDmaBase) & 4095) != 0)
		return NULL;
	const uint64_t index = (dma - kFakeDmaBase) / 4096;
	return index < kFakePageCount ? allocator.pages[index] : NULL;
}


static uint64_t
FakePde(FakePageAllocator& allocator, uint64_t address)
{
	uint64_t* table = allocator.pages[0];
	for (unsigned level = 0; level < 2; ++level) {
		const unsigned index = (address >> (39 - 9 * level)) & 0x1ff;
		table = FakeTableForDma(allocator, table[index] & ~UINT64_C(4095));
		if (table == NULL)
			return 0;
	}
	return table[(address >> 21) & 0x1ff];
}


static void
TestMapUnmapAndTranslateAcrossPageTableBoundary()
{
	FakePageAllocator allocator;
	IntelN100PpgttVm vm;
	assert(vm.Initialize(allocator.Backend(), IntelN100DirectoryUncached));
	uint64_t root = 0;
	assert(vm.Root(root) && root == kFakeDmaBase);

	IntelN100PpgttVm::Page pages[] = {DataPage(0), DataPage(1)};
	assert(vm.MapPages(0x1ff000, pages, 2, 3, true));

	uint64_t physical = 0;
	bool writable = false;
	assert(vm.Translate(0x1ff123, physical, writable));
	assert(physical == pages[0].dma + 0x123 && writable);
	assert(vm.Translate(0x200000, physical, writable));
	assert(physical == pages[1].dma && writable);

	unsigned pageTableCount = vm.PageTablePageCount();
	assert(!vm.MapPages(0x1ff000, pages, 2, 3, true));
	assert(vm.PageTablePageCount() == pageTableCount);
	assert(!vm.UnmapPages(0x1ff000, 3));
	assert(vm.Translate(0x1ff000, physical, writable));

	assert(vm.UnmapPages(0x200000, 1));
	assert(!vm.Translate(0x200000, physical, writable));
	assert(vm.Translate(0x1ff000, physical, writable));
	assert(vm.UnmapPages(0x1ff000, 1));
	assert(!vm.Translate(0x1ff000, physical, writable));

	assert(vm.Release());
	assert(allocator.allocations == allocator.frees);
	assert(allocator.releases == 1);
}


static void
TestHighGpuAddressAndRangeValidation()
{
	FakePageAllocator allocator;
	IntelN100PpgttVm vm;
	assert(vm.Initialize(allocator.Backend(), IntelN100DirectoryUncached));
	IntelN100PpgttVm::Page page = DataPage(2);
	const uint64_t highAddress = (UINT64_C(1) << 47) + 0x12345000;
	assert(vm.MapPages(highAddress, &page, 1, 1, false));
	uint64_t physical = 0;
	bool writable = true;
	assert(vm.Translate(highAddress, physical, writable));
	assert(physical == page.dma && !writable);

	unsigned count = vm.PageTablePageCount();
	assert(!vm.MapPages(UINT64_C(1) << 48, &page, 1, 1, false));
	page.dma = UINT64_C(1) << 39;
	assert(!vm.MapPages(highAddress + 4096, &page, 1, 1, false));
	assert(vm.PageTablePageCount() == count);
	assert(vm.Release());
}


static void
TestAllocationFailureLeavesNoPartialMapping()
{
	FakePageAllocator allocator;
	IntelN100PpgttVm vm;
	assert(vm.Initialize(allocator.Backend(), IntelN100DirectoryUncached));
	const unsigned initialTables = vm.PageTablePageCount();
	allocator.failAtAllocation = allocator.allocationAttempts + 3;
	IntelN100PpgttVm::Page page = DataPage(0);
	const uint64_t address = UINT64_C(1) << 39;
	assert(!vm.MapPages(address, &page, 1, 3, true));
	assert(vm.CurrentState() == IntelN100PpgttVm::Ready);
	assert(vm.PageTablePageCount() == initialTables);
	uint64_t physical = 0;
	bool writable = false;
	assert(!vm.Translate(address, physical, writable));
	assert(allocator.frees == 2);

	allocator.failAtAllocation = 0;
	assert(vm.MapPages(address, &page, 1, 3, true));
	assert(vm.Translate(address, physical, writable));
	assert(physical == page.dma && writable);
	assert(vm.Release());
	assert(allocator.allocations == allocator.frees);
}


static void
TestRootAllocationFailureReleasesBackendLease()
{
	FakePageAllocator allocator;
	allocator.failAtAllocation = 1;
	IntelN100PpgttVm vm;
	assert(!vm.Initialize(allocator.Backend(), IntelN100DirectoryUncached));
	assert(vm.CurrentState() == IntelN100PpgttVm::Empty);
	assert(allocator.retains == 1);
	assert(allocator.releases == 1);
	assert(allocator.allocations == 0 && allocator.frees == 0);
}


static void
TestFailedRollbackRetainsPagesForReleaseRetry()
{
	FakePageAllocator allocator;
	IntelN100PpgttVm vm;
	assert(vm.Initialize(allocator.Backend(), IntelN100DirectoryUncached));
	allocator.failAtAllocation = allocator.allocationAttempts + 2;
	allocator.failAtFree = 1;
	IntelN100PpgttVm::Page page = DataPage(1);
	assert(!vm.MapPages(UINT64_C(1) << 39, &page, 1, 3, true));
	assert(vm.CurrentState() == IntelN100PpgttVm::Retained);
	assert(vm.PageTablePageCount() == 2);
	uint64_t root = 0;
	assert(!vm.Root(root));

	assert(vm.Release());
	assert(vm.CurrentState() == IntelN100PpgttVm::Empty);
	assert(allocator.allocations == allocator.frees);
	assert(allocator.releases == 1);
}


static void
TestNullRangeUsesReadZeroWriteDropTwoMiBLeaves()
{
	FakePageAllocator allocator;
	IntelN100PpgttVm vm;
	assert(vm.Initialize(allocator.Backend(), IntelN100DirectoryUncached));
	const uint64_t address = UINT64_C(64) << 30;
	const uint64_t length = UINT64_C(8) << 30;
	assert(vm.MapNullRange(address, length));
	assert(vm.CurrentState() == IntelN100PpgttVm::Ready);
	assert(allocator.allocations == 10);

	const uint64_t nullPde = UINT64_C(1) | (UINT64_C(1) << 1)
		| (UINT64_C(1) << 7) | (UINT64_C(1) << 9);
	assert(FakePde(allocator, address) == nullPde);
	assert(FakePde(allocator, address + length - (UINT64_C(2) << 20))
		== nullPde);
	assert(FakePde(allocator, address + length) == 0);

	IntelN100PpgttVm::Page page = DataPage(0);
	assert(!vm.MapPages(address, &page, 1, 3, true));
	assert(vm.CurrentState() == IntelN100PpgttVm::Ready);
	assert(vm.UnmapNullRange(address, length));
	assert(FakePde(allocator, address) == 0);
	assert(vm.MapPages(address, &page, 1, 3, true));
	assert(vm.UnmapPages(address, 1));
	assert(vm.Release());
	assert(allocator.allocations == allocator.frees);
}


static void
TestNullRangeValidationAndAllocationRollback()
{
	FakePageAllocator allocator;
	IntelN100PpgttVm vm;
	assert(vm.Initialize(allocator.Backend(), IntelN100DirectoryUncached));
	const uint64_t address = UINT64_C(64) << 30;
	const uint64_t length = UINT64_C(8) << 30;
	assert(!vm.MapNullRange(address + 4096, length));
	assert(!vm.MapNullRange(address, length - 4096));

	allocator.failAtAllocation = allocator.allocationAttempts + 5;
	assert(!vm.MapNullRange(address, length));
	assert(vm.CurrentState() == IntelN100PpgttVm::Ready);
	assert(vm.PageTablePageCount() == 1);
	assert(allocator.allocations == allocator.frees + 1);
	assert(FakePde(allocator, address) == 0);

	allocator.failAtAllocation = 0;
	assert(vm.MapNullRange(address, length));
	assert(vm.UnmapNullRange(address, length));
	assert(vm.Release());
	assert(allocator.allocations == allocator.frees);
}


static void
TestNullRangeCanReplaceAnEmptyPageTableAndRestoreIt()
{
	FakePageAllocator allocator;
	IntelN100PpgttVm vm;
	assert(vm.Initialize(allocator.Backend(), IntelN100DirectoryUncached));
	const uint64_t address = UINT64_C(64) << 30;
	const uint64_t length = UINT64_C(8) << 30;
	IntelN100PpgttVm::Page page = DataPage(1);
	assert(vm.MapPages(address, &page, 1, 3, true));
	assert(vm.UnmapPages(address, 1));
	assert(vm.MapNullRange(address, length));
	assert(FakePde(allocator, address)
		== (UINT64_C(1) | (UINT64_C(1) << 1)
			| (UINT64_C(1) << 7) | (UINT64_C(1) << 9)));
	assert(vm.UnmapNullRange(address, length));
	assert(vm.MapPages(address, &page, 1, 3, true));
	assert(vm.UnmapPages(address, 1));
	assert(vm.Release());
	assert(allocator.allocations == allocator.frees);
}


int
main()
{
	TestMapUnmapAndTranslateAcrossPageTableBoundary();
	TestHighGpuAddressAndRangeValidation();
	TestAllocationFailureLeavesNoPartialMapping();
	TestRootAllocationFailureReleasesBackendLease();
	TestFailedRollbackRetainsPagesForReleaseRetry();
	TestNullRangeUsesReadZeroWriteDropTwoMiBLeaves();
	TestNullRangeValidationAndAllocationRollback();
	TestNullRangeCanReplaceAnEmptyPageTableAndRestoreIt();
	return 0;
}
