// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#include <render/RcsQueueBackingLayout.h>

using Layout = NativeGpu::RcsQueueBackingLayout;

int
main()
{
	const size_t expectedSizes[Layout::kSlotsPerBank] = {
		65536, 65536, 4096, 4096
	};
	size_t observedSizes[Layout::kAllocationCount] = {};
	unsigned observedCount = 0;
	assert(Layout::ForEach([&](unsigned index, unsigned bank, unsigned slot,
			size_t size) {
			assert(index == observedCount);
			assert(bank == index / Layout::kSlotsPerBank);
			assert(slot == index % Layout::kSlotsPerBank);
			assert(bank < Layout::kBankCount);
			assert(size == expectedSizes[slot]);
			observedSizes[index] = size;
			++observedCount;
			return true;
		}));
	assert(observedCount == Layout::kAllocationCount);
	for (unsigned bank = 0; bank < Layout::kBankCount; ++bank) {
		for (unsigned slot = 0; slot < Layout::kSlotsPerBank; ++slot) {
			assert(observedSizes[bank * Layout::kSlotsPerBank + slot]
				== expectedSizes[slot]);
		}
	}

	for (unsigned refusedIndex = 0;
			refusedIndex < Layout::kAllocationCount; ++refusedIndex) {
		unsigned reportedIndex = Layout::kAllocationCount;
		uint64_t reportedDetail = 0;
		int32_t reportedStatus = 0;
		const bool complete = Layout::ForEach([&](unsigned index, unsigned,
				unsigned slot, size_t size) {
			if (index == refusedIndex) {
				reportedIndex = index;
				reportedDetail = Layout::AllocationFailureDetail(index, size);
				reportedStatus = -777;
				return false;
			}
			assert(size == expectedSizes[slot]);
			return true;
		});
		assert(!complete);
		assert(reportedIndex == refusedIndex);
		assert(reportedStatus == -777);
		assert(reportedDetail == ((uint64_t(refusedIndex) << 32)
			| expectedSizes[refusedIndex % Layout::kSlotsPerBank]));
	}
	return 0;
}
