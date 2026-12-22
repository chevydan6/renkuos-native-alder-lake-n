// SPDX-License-Identifier: MIT
#include <assert.h>

#include <IntelN100Gen12TransferRanges.h>

struct Owner {
	uint64_t handle;
	bool clientOwned;
	uint64_t allocationBase;
	uint64_t allocationBytes;
	uint64_t requestedAddress;
	size_t requestedBytes;
	uint64_t offset;
};


int
main()
{
	IntelN100Gen12TransferRanges<5> ranges;
	Owner source = {1, true, 0x1000, 0x2000, 0x1100, 256, 256};
	Owner first = {2, true, 0x10000, 0x4000, 0x12000, 4096, 8192};
	Owner second = {2, true, 0x10000, 0x4000, 0x10000, 4096, 0};
	assert(!ranges.Append(0, 1, source, first));
	assert(ranges.Append(0, 0, source, first));
	assert(!ranges.Append(1, 0, source, first));
	assert(!ranges.Append(1, 1, source, second));
	assert(!ranges.Append(1, 2, source, first));
	assert(ranges.Append(1, 1, source, first));
	assert(ranges.Append(2, 0, source, second));
	second.requestedBytes = 12288;
	assert(!ranges.Append(3, 1, source, second));
	assert(ranges.At(1)->target.bytes == 4096 && ranges.Draws() == 3);
	second.requestedBytes = 8192;
	assert(ranges.Append(3, 1, source, second));
	assert(ranges.Append(4, 2, source, second));
	assert(ranges.Count() == 2 && ranges.Draws() == 5);
	assert(ranges.At(1)->firstDraw == 2 && ranges.At(1)->lastLevel == 2);
	assert(!ranges.Append(5, 3, source, second));
	ranges.Reset();
	assert(ranges.At(0) == NULL && ranges.Draws() == 0);

	assert(!ranges.Append(0, 0, first, second));
	assert(ranges.Append(0, 0, source, second));
	Owner overlap = {3, true, 0x11000, 4096, 0x11000, 4096, 0};
	assert(!ranges.Append(1, 0, overlap, first));
	assert(!ranges.Append(1, 0, source, overlap));
	first.clientOwned = false;
	assert(!ranges.Append(1, 0, source, first));
	first.clientOwned = true;
	first.requestedBytes = 8193;
	assert(!ranges.Append(1, 0, source, first));
	first.requestedBytes = 4096;
	++first.offset;
	assert(!ranges.Append(1, 0, source, first));
	assert(ranges.Count() == 1 && ranges.Draws() == 1);
	return 0;
}
