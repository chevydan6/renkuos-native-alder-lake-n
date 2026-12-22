// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>

#include <IntelN100PinnedPages.h>

static const unsigned kPageCount = 8;

struct FakePageStore {
	alignas(4096) uint8_t memory[kPageCount][4096];
	bool pinned[kPageCount];
	unsigned pinCalls;
	unsigned unpinCalls;
	unsigned deviceWriteUnpins;
	unsigned failPinAt;
	unsigned failUnpinAt;

	FakePageStore()
		: memory(), pinned(), pinCalls(0), unpinCalls(0), deviceWriteUnpins(0),
		  failPinAt(0), failUnpinAt(0)
	{
	}

	static bool Pin(void* context, void* address, uint64_t& physical)
	{
		FakePageStore& store = *(FakePageStore*)context;
		++store.pinCalls;
		if (store.pinCalls == store.failPinAt)
			return false;
		uintptr_t base = (uintptr_t)&store.memory[0][0];
		uintptr_t value = (uintptr_t)address;
		if (value < base || value >= base + sizeof(store.memory)
			|| ((value - base) & 4095) != 0)
			return false;
		unsigned index = (value - base) / 4096;
		if (store.pinned[index])
			return false;
		store.pinned[index] = true;
		physical = UINT64_C(0x20000000) + (uint64_t)index * 4096;
		return true;
	}

	static bool Unpin(void* context, void* address, uint64_t physical,
		bool deviceWrote)
	{
		FakePageStore& store = *(FakePageStore*)context;
		++store.unpinCalls;
		if (deviceWrote)
			++store.deviceWriteUnpins;
		if (store.unpinCalls == store.failUnpinAt)
			return false;
		uintptr_t base = (uintptr_t)&store.memory[0][0];
		uintptr_t value = (uintptr_t)address;
		if (value < base || value >= base + sizeof(store.memory)
			|| ((value - base) & 4095) != 0)
			return false;
		unsigned index = (value - base) / 4096;
		if (!store.pinned[index])
			return false;
		if (physical != UINT64_C(0x20000000) + (uint64_t)index * 4096)
			return false;
		store.pinned[index] = false;
		return true;
	}

	static bool ValidatePage(void*, uint64_t physical)
	{
		return intel_n100_ppgtt_page(physical);
	}

	IntelN100PinnedPages::Backend Backend()
	{
		IntelN100PinnedPages::Backend backend = {
			this, Pin, Unpin, this, ValidatePage
		};
		return backend;
	}
	unsigned PinnedCount() const
	{
		unsigned count = 0;
		for (unsigned i = 0; i < kPageCount; ++i)
			count += pinned[i] ? 1 : 0;
		return count;
	}
};

static void
TestPinRangeProducesPpgttPagesAndReleasesThem()
{
	FakePageStore store;
	IntelN100PinnedPages pins;
	assert(pins.PinRange(&store.memory[2][0], 3 * 4096, store.Backend()));
	assert(pins.CurrentState() == IntelN100PinnedPages::Ready);
	assert(pins.Count() == 3 && store.PinnedCount() == 3);
	const IntelN100PpgttVm::Page* pages = pins.Pages();
	assert(pages != NULL);
	for (unsigned i = 0; i < 3; ++i) {
		assert(pages[i].cpu == (uint64_t*)&store.memory[i + 2][0]);
		assert(pages[i].dma == UINT64_C(0x20000000)
			+ (uint64_t)(i + 2) * 4096);
		assert(pages[i].token == (uint64_t)(uintptr_t)pages[i].cpu + 1);
	}
	assert(pins.Release(true));
	assert(pins.CurrentState() == IntelN100PinnedPages::Empty);
	assert(store.PinnedCount() == 0);
	assert(store.deviceWriteUnpins == 3);
}


static void
TestPinFailureRollsBackEarlierPages()
{
	FakePageStore store;
	store.failPinAt = 3;
	IntelN100PinnedPages pins;
	assert(!pins.PinRange(&store.memory[0][0], 4 * 4096, store.Backend()));
	assert(pins.CurrentState() == IntelN100PinnedPages::Empty);
	assert(store.PinnedCount() == 0);
	assert(store.deviceWriteUnpins == 0);
}


static void
TestFailedRollbackRetainsPinForRetry()
{
	FakePageStore store;
	store.failPinAt = 3;
	store.failUnpinAt = 1;
	IntelN100PinnedPages pins;
	assert(!pins.PinRange(&store.memory[0][0], 4 * 4096, store.Backend()));
	assert(pins.CurrentState() == IntelN100PinnedPages::Retained);
	assert(pins.Count() == 4 && store.PinnedCount() == 1);
	assert(pins.Pages() == NULL);
	assert(pins.Release());
	assert(pins.CurrentState() == IntelN100PinnedPages::Empty);
	assert(store.PinnedCount() == 0);
	assert(store.deviceWriteUnpins == 0);
}


static void
TestDirtyReleaseModeSurvivesUnpinRetry()
{
	FakePageStore store;
	IntelN100PinnedPages pins;
	assert(pins.PinRange(&store.memory[0][0], 4096, store.Backend()));
	store.failUnpinAt = store.unpinCalls + 1;
	assert(!pins.Release(true));
	assert(pins.CurrentState() == IntelN100PinnedPages::Retained);
	assert(store.deviceWriteUnpins == 1 && store.PinnedCount() == 1);
	assert(pins.Release(false));
	assert(store.deviceWriteUnpins == 2 && store.PinnedCount() == 0);
}


static void
TestInvalidPhysicalPageIsUnpinned()
{
	IntelN100PinnedPages pins;
	// The first fake PFN is changed to an address above the Gen12 39-bit limit.
	struct InvalidPageStore : FakePageStore {
		static bool PinInvalid(void* context, void* address, uint64_t& physical)
		{
			if (!FakePageStore::Pin(context, address, physical))
				return false;
			physical = UINT64_C(1) << 39;
			return true;
		}
		static bool UnpinInvalid(void* context, void* address, uint64_t,
			bool deviceWrote)
		{
			uintptr_t base = (uintptr_t)&((FakePageStore*)context)->memory[0][0];
			uintptr_t value = (uintptr_t)address;
			unsigned index = (value - base) / 4096;
			return FakePageStore::Unpin(context, address,
				UINT64_C(0x20000000) + (uint64_t)index * 4096, deviceWrote);
		}
	};
	InvalidPageStore invalid;
	IntelN100PinnedPages::Backend backend = {
		&invalid, InvalidPageStore::PinInvalid, InvalidPageStore::UnpinInvalid,
		&invalid, FakePageStore::ValidatePage
	};
	assert(!pins.PinRange(&invalid.memory[0][0], 4096, backend));
	assert(pins.CurrentState() == IntelN100PinnedPages::Empty);
	assert(invalid.PinnedCount() == 0);
}


int
main()
{
	TestPinRangeProducesPpgttPagesAndReleasesThem();
	TestPinFailureRollsBackEarlierPages();
	TestFailedRollbackRetainsPinForRetry();
	TestDirtyReleaseModeSurvivesUnpinRetry();
	TestInvalidPhysicalPageIsUnpinned();
	return 0;
}
