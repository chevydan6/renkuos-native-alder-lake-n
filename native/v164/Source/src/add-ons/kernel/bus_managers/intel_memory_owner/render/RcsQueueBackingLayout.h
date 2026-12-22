// SPDX-License-Identifier: MIT
#ifndef RCS_QUEUE_BACKING_LAYOUT_H
#define RCS_QUEUE_BACKING_LAYOUT_H

#include <stddef.h>
#include <stdint.h>

namespace NativeGpu {

class RcsQueueBackingLayout {
public:
	enum {
		kBankCount = 2,
		kSlotsPerBank = 4,
		kAllocationCount = kBankCount * kSlotsPerBank
	};

	static unsigned
	BankForIndex(unsigned index)
	{
		return index / kSlotsPerBank;
	}

	static unsigned
	SlotForIndex(unsigned index)
	{
		return index % kSlotsPerBank;
	}

	static size_t
	SizeForSlot(unsigned slot)
	{
		switch (slot) {
			case 0:
			case 1:
				return 65536;
			case 2:
			case 3:
				return 4096;
			default:
				return 0;
		}
	}

	template<typename Callback>
	static bool
	ForEach(Callback callback)
	{
		for (unsigned index = 0; index < kAllocationCount; ++index) {
			const unsigned bank = BankForIndex(index);
			const unsigned slot = SlotForIndex(index);
			if (!callback(index, bank, slot, SizeForSlot(slot)))
				return false;
		}
		return true;
	}

	static uint64_t
	AllocationFailureDetail(unsigned index, size_t size)
	{
		return (uint64_t(index) << 32) | size;
	}
};

} // namespace NativeGpu

#endif // RCS_QUEUE_BACKING_LAYOUT_H
