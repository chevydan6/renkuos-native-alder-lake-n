// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_FAKE_VM_BACKEND_H
#define INTEL_N100_FAKE_VM_BACKEND_H

#include <IntelN100ClientVm.h>

static const unsigned kPageCount = 80;

template<unsigned PageCount>
struct SizedFakeVmBackend {
	alignas(4096) uint64_t tablePages[64][512];
	bool tableUsed[64];
	alignas(4096) uint8_t backingPages[PageCount][4096];
	bool pagePinned[PageCount];
	unsigned tableAllocationAttempts;
	unsigned tableAllocations;
	unsigned tableFrees;
	unsigned pinCalls;
	unsigned unpinCalls;
	unsigned dirtyUnpins;
	unsigned failTableAt;
	unsigned failPinAt;
	unsigned failUnpinAt;
	uint64_t deniedPhysical;

	SizedFakeVmBackend()
		: tablePages(), tableUsed(), backingPages(), pagePinned(),
		  tableAllocationAttempts(0), tableAllocations(0), tableFrees(0),
		  pinCalls(0), unpinCalls(0), dirtyUnpins(0), failTableAt(0),
		  failPinAt(0), failUnpinAt(0), deniedPhysical(0)
	{
	}

	static bool Retain(void*) { return true; }
	static void Release(void*) {}

	static bool AllocateTable(void* context, IntelN100PpgttVm::Page& page)
	{
		SizedFakeVmBackend& backend = *(SizedFakeVmBackend*)context;
		if (++backend.tableAllocationAttempts == backend.failTableAt)
			return false;
		for (unsigned i = 0; i < 64; ++i) {
			if (backend.tableUsed[i])
				continue;
			backend.tableUsed[i] = true;
			page.token = i + 1;
			page.cpu = backend.tablePages[i];
			page.dma = UINT64_C(0x1000000) + (uint64_t)i * 4096;
			++backend.tableAllocations;
			return true;
		}
		return false;
	}

	static bool FreeTable(void* context, uint64_t token)
	{
		SizedFakeVmBackend& backend = *(SizedFakeVmBackend*)context;
		if (token == 0 || token > 64 || !backend.tableUsed[token - 1])
			return false;
		backend.tableUsed[token - 1] = false;
		++backend.tableFrees;
		return true;
	}

	static bool Pin(void* context, void* address, uint64_t& physical)
	{
		SizedFakeVmBackend& backend = *(SizedFakeVmBackend*)context;
		if (++backend.pinCalls == backend.failPinAt)
			return false;
		uintptr_t base = (uintptr_t)&backend.backingPages[0][0];
		uintptr_t value = (uintptr_t)address;
		if (value < base || value >= base + sizeof(backend.backingPages)
			|| ((value - base) & 4095) != 0)
			return false;
		unsigned index = (value - base) / 4096;
		if (backend.pagePinned[index])
			return false;
		backend.pagePinned[index] = true;
		physical = UINT64_C(0x40000000) + (uint64_t)index * 4096;
		return true;
	}

	static bool Unpin(void* context, void* address, uint64_t physical,
		bool deviceWrote)
	{
		SizedFakeVmBackend& backend = *(SizedFakeVmBackend*)context;
		++backend.unpinCalls;
		if (deviceWrote)
			++backend.dirtyUnpins;
		if (backend.unpinCalls == backend.failUnpinAt)
			return false;
		uintptr_t base = (uintptr_t)&backend.backingPages[0][0];
		uintptr_t value = (uintptr_t)address;
		if (value < base || value >= base + sizeof(backend.backingPages)
			|| ((value - base) & 4095) != 0)
			return false;
		unsigned index = (value - base) / 4096;
		if (!backend.pagePinned[index]
			|| physical != UINT64_C(0x40000000) + (uint64_t)index * 4096)
			return false;
		backend.pagePinned[index] = false;
		return true;
	}

	static bool ValidatePage(void* context, uint64_t physical)
	{
		SizedFakeVmBackend& backend = *(SizedFakeVmBackend*)context;
		return intel_n100_ppgtt_page(physical)
			&& physical != backend.deniedPhysical;
	}

	IntelN100ClientVm::Backend Backend()
	{
		IntelN100ClientVm::Backend backend = {
			this, Retain, Release, AllocateTable, FreeTable, Pin, Unpin,
			this, ValidatePage
		};
		return backend;
	}
	unsigned PinnedCount() const
	{
		unsigned count = 0;
		for (unsigned i = 0; i < PageCount; ++i)
			count += pagePinned[i] ? 1 : 0;
		return count;
	}
};

using FakeVmBackend = SizedFakeVmBackend<kPageCount>;

#endif
