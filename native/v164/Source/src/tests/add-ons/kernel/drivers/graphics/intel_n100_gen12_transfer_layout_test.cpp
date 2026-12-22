// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>

#include <IntelN100Gen12TransferLayout.h>

using Ranges = IntelN100Gen12TransferRanges<8>;
using Layout = IntelN100Gen12TransferLayout<8>;

struct Owner {
	uint64_t handle;
	bool clientOwned;
	uint64_t allocationBase;
	uint64_t allocationBytes;
	uint64_t requestedAddress;
	size_t requestedBytes;
	uint64_t offset;
};

static Owner
MakeOwner(uint64_t handle, uint64_t base, uint64_t size, uint64_t offset,
	size_t bytes)
{
	return {handle, true, base, size, base + offset, bytes, offset};
}

static void
TestCoalescesPageSourcesAndPreservesPayloadOffsets()
{
	Ranges ranges;
	Owner source0 = MakeOwner(1, 0x10000, 0x10000, 0x1100, 0x64);
	Owner target0 = MakeOwner(2, 0x40000, 0x20000, 0x4000, 0x1000);
	Owner target0Mip = MakeOwner(2, 0x40000, 0x20000, 0x4000, 0x2000);
	Owner source1 = MakeOwner(1, 0x10000, 0x10000, 0x1f00, 0x300);
	Owner target1 = MakeOwner(2, 0x40000, 0x20000, 0x6000, 0x1000);
	assert(ranges.Append(0, 0, source0, target0));
	assert(ranges.Append(1, 1, source0, target0Mip));
	assert(ranges.Append(2, 0, source1, target1));

	Layout layout;
	assert(layout.Build(ranges));
	assert(layout.SourceCount() == 1 && layout.TargetCount() == 2
		&& layout.ImageCount() == 2);
	const Layout::SourceRelocation* source = layout.SourceAt(0);
	assert(source != NULL && source->handle == 1 && source->base == 0x10000
		&& source->size == 0x10000 && source->ownerPageOffset == 0x1000
		&& source->ownerPageBytes == 0x2000 && source->storageOffset == 0);

	const Layout::ImageRelocation* first = layout.ImageAt(0);
	const Layout::ImageRelocation* second = layout.ImageAt(1);
	assert(first != NULL && first->sourceIndex == 0 && first->targetIndex == 0
		&& first->sourceStorageOffset == 0x100
		&& first->sourceBytes == 0x64 && first->targetStorageOffset == 0x2000
		&& first->targetBytes == 0x2000 && first->firstDraw == 0
		&& first->lastLevel == 1);
	assert(second != NULL && second->sourceIndex == 0
		&& second->sourceStorageOffset == 0xf00
		&& second->sourceBytes == 0x300
		&& second->targetStorageOffset == 0x4000
		&& second->targetBytes == 0x1000);

	const Layout::TargetRelocation* firstTarget = layout.TargetAt(0);
	const Layout::TargetRelocation* secondTarget = layout.TargetAt(1);
	assert(firstTarget != NULL && secondTarget != NULL);
	assert(firstTarget->owner.handle == secondTarget->owner.handle
		&& firstTarget->owner.base == secondTarget->owner.base
		&& firstTarget->owner.size == secondTarget->owner.size);
	assert(firstTarget->owner.offset == 0x4000
		&& firstTarget->owner.bytes == 0x2000
		&& firstTarget->RequestedAddress() == 0x44000);
	assert(secondTarget->owner.offset == 0x6000
		&& secondTarget->owner.bytes == 0x1000
		&& secondTarget->RequestedAddress() == 0x46000);
	assert(firstTarget->owner.offset + firstTarget->owner.bytes
		== secondTarget->owner.offset);
	assert(firstTarget->storageOffset == 0x2000
		&& firstTarget->storageBytes == 0x2000
		&& firstTarget->relocatedOffset == 0x2000);
	assert(secondTarget->storageOffset == 0x4000
		&& secondTarget->storageBytes == 0x1000
		&& secondTarget->relocatedOffset == 0x4000);
	assert(layout.StorageRequired() == 0x5000);
	assert(layout.SourceAt(1) == NULL && layout.TargetAt(2) == NULL
		&& layout.ImageAt(2) == NULL);
}

static void
TestRejectsPageAliasingEvenWhenLogicalRangesAreDisjoint()
{
	Ranges sourceTargetSamePage;
	Owner source = MakeOwner(1, 0x80000, 0x4000, 0x100, 0x100);
	Owner target = MakeOwner(2, 0x80000, 0x4000, 0x300, 0x100);
	assert(source.requestedAddress + source.requestedBytes
		<= target.requestedAddress);
	assert(sourceTargetSamePage.Append(0, 0, source, target));
	Layout layout;
	assert(!layout.Build(sourceTargetSamePage));
	assert(layout.StorageRequired() == 0 && layout.ImageCount() == 0);

	Ranges targetPageOverlap;
	Owner source0 = MakeOwner(10, 0x10000, 0x4000, 0, 0x100);
	Owner target0 = MakeOwner(20, 0x40000, 0x4000, 0x100, 0x100);
	Owner source1 = MakeOwner(11, 0x20000, 0x4000, 0, 0x100);
	Owner target1 = MakeOwner(21, 0x40000, 0x4000, 0x300, 0x100);
	assert(targetPageOverlap.Append(0, 0, source0, target0));
	assert(targetPageOverlap.Append(1, 0, source1, target1));
	assert(!layout.Build(targetPageOverlap));
}

static void
TestRejectsUnmappablePageEnvelopesAndIdentityChanges()
{
	Layout layout;
	Ranges outsideAllocation;
	Owner source = MakeOwner(1, 0x10000, 0x500, 0x100, 0x100);
	Owner target = MakeOwner(2, 0x40000, 0x2000, 0, 0x1000);
	assert(outsideAllocation.Append(0, 0, source, target));
	assert(!layout.Build(outsideAllocation));

	Ranges unalignedAllocation;
	Owner unaligned = MakeOwner(3, 0x10001, 0x4000, 0x100, 0x100);
	Owner target2 = MakeOwner(4, 0x50000, 0x2000, 0, 0x1000);
	assert(unalignedAllocation.Append(0, 0, unaligned, target2));
	assert(!layout.Build(unalignedAllocation));

	Ranges changedIdentity;
	Owner source0 = MakeOwner(5, 0x10000, 0x4000, 0x1000, 0x100);
	Owner target0 = MakeOwner(6, 0x40000, 0x4000, 0, 0x1000);
	Owner source1 = MakeOwner(5, 0x20000, 0x4000, 0x1000, 0x100);
	Owner target1 = MakeOwner(7, 0x50000, 0x4000, 0, 0x1000);
	assert(changedIdentity.Append(0, 0, source0, target0));
	assert(changedIdentity.Append(1, 0, source1, target1));
	assert(!layout.Build(changedIdentity));
}

static void
TestCoalescesOnlyAdjacentSameAllocationSources()
{
	Ranges ranges;
	Owner source0 = MakeOwner(1, 0x10000, 0x10000, 0x1100, 0x100);
	Owner target0 = MakeOwner(2, 0x40000, 0x10000, 0x4000, 0x1000);
	Owner source1 = MakeOwner(1, 0x10000, 0x10000, 0x2100, 0x100);
	Owner target1 = MakeOwner(2, 0x40000, 0x10000, 0x8000, 0x1000);
	assert(ranges.Append(0, 0, source0, target0));
	assert(ranges.Append(1, 0, source1, target1));
	Layout layout;
	assert(layout.Build(ranges));
	assert(layout.SourceCount() == 1);
	assert(layout.SourceAt(0)->ownerPageOffset == 0x1000
		&& layout.SourceAt(0)->ownerPageBytes == 0x2000
		&& layout.SourceAt(0)->storageOffset == 0);
	assert(layout.ImageAt(0)->sourceStorageOffset == 0x100);
	assert(layout.ImageAt(1)->sourceStorageOffset == 0x1100);
	assert(layout.StorageRequired() == 0x4000);
}

static void
TestKeepsSourcesWithPageHolesSeparate()
{
	Ranges ranges;
	Owner source0 = MakeOwner(1, 0x10000, 0x10000, 0x1100, 0x100);
	Owner target0 = MakeOwner(2, 0x40000, 0x10000, 0x4000, 0x1000);
	Owner source1 = MakeOwner(1, 0x10000, 0x10000, 0x3100, 0x100);
	Owner target1 = MakeOwner(2, 0x40000, 0x10000, 0x8000, 0x1000);
	assert(ranges.Append(0, 0, source0, target0));
	assert(ranges.Append(1, 0, source1, target1));
	Layout layout;
	assert(layout.Build(ranges));
	assert(layout.SourceCount() == 2);
	assert(layout.SourceAt(0)->ownerPageOffset == 0x1000
		&& layout.SourceAt(0)->ownerPageBytes == 0x1000
		&& layout.SourceAt(0)->storageOffset == 0);
	assert(layout.SourceAt(1)->ownerPageOffset == 0x3000
		&& layout.SourceAt(1)->ownerPageBytes == 0x1000
		&& layout.SourceAt(1)->storageOffset == 0x1000);
	assert(layout.ImageAt(0)->sourceStorageOffset == 0x100);
	assert(layout.ImageAt(1)->sourceStorageOffset == 0x1100);
	assert(layout.StorageRequired() == 0x4000);
}

static void
TestPreservesTargetInPageOffset()
{
	Ranges ranges;
	Owner source = MakeOwner(1, 0x10000, 0x4000, 0x1000, 0x100);
	Owner target = MakeOwner(2, 0x40000, 0x8000, 0x4100, 0x100);
	assert(ranges.Append(0, 0, source, target));
	Layout layout;
	assert(layout.Build(ranges));
	const Layout::TargetRelocation* relocation = layout.TargetAt(0);
	assert(relocation != NULL && relocation->ownerPageOffset == 0x4000
		&& relocation->ownerPageBytes == 0x1000
		&& relocation->storageOffset == 0x1000
		&& relocation->relocatedOffset == 0x1100);
	assert(layout.ImageAt(0)->targetStorageOffset == 0x1100
		&& layout.ImageAt(0)->targetBytes == 0x100);
	assert(layout.StorageRequired() == 0x2000);
}

static void
TestStandardTileAlignment()
{
	Ranges ranges;
	const Owner src = MakeOwner(1, 0x10000, 0x10000, 0, 0x1000);
	const Owner yf = MakeOwner(2, 0x20000, 0x10000, 0, 45056);
	const Owner ys = MakeOwner(3, 0x30000, 0x20000, 0, 65536);
	assert(ranges.Append(0, 0, src, yf));
	Layout layout;
	assert(layout.Build(ranges) && layout.TargetAlignment() == 4096);
	assert(layout.StorageRequired() == 4096 + 45056);
	assert(!ranges.Append(1, 0, src, yf, true));
	assert(!ranges.Append(1, 0, src, MakeOwner(3, 0x30000, 0x20000, 4096, 65536), true));
	assert(ranges.Append(1, 0, src, ys, true));
	assert(!ranges.Append(2, 1, src, ys, false));
	assert(layout.Build(ranges) && layout.TargetAlignment() == 65536);
	assert(layout.TargetAt(0)->storageBytes == 45056);
	assert(layout.TargetAt(1)->storageOffset == 4096 + 65536);
	assert(layout.StorageRequired() == 4096 + 2 * 65536);
}


static void
TestDisjointRegionsShareOnlyIdenticalTargets()
{
	Ranges ranges;
	auto source = MakeOwner(1, 0x10000, 4096, 0, 40);
	auto target = MakeOwner(2, 0x20000, 131072, 0, 65536);
	auto other = MakeOwner(2, 0x20000, 131072, 65536, 65536);
	const Ranges::Region a = {125, 22, 2, 5, 128, 128};
	assert(!ranges.Append(0, 0, source, target, false, a));
	assert(!ranges.Append(0, 0, source, target, true, {127, 22, 2, 5, 128, 128}));
	assert(ranges.Append(0, 0, source, target, true, a));
	assert(!ranges.Append(1, 1, source, target, true));
	assert(ranges.Append(1, 0, source, other, true, a));
	assert(!ranges.Append(2, 0, source, target, true));
	assert(!ranges.Append(2, 0, source, target, true, {124, 26, 2, 5, 128, 128}));
	assert(!ranges.Append(2, 0, source, target, true, {120, 22, 2, 5, 124, 128}));
	assert(ranges.Append(2, 0, source, target, true, {123, 22, 2, 5, 128, 128}));
	assert(!ranges.Append(3, 0, source, target, true, {122, 22, 2, 5, 128, 128}));
	assert(ranges.Append(3, 0, source, target, true, {125, 27, 2, 5, 128, 128}));
	Layout layout;
	assert(layout.Build(ranges) && layout.TargetCount() == 2 && layout.ImageCount() == 4);
	assert(layout.ImageAt(1)->targetIndex == 1);
	assert(layout.ImageAt(2)->targetIndex == 0 && layout.ImageAt(3)->targetIndex == 0);
	assert(layout.ImageAt(0)->targetStorageOffset == layout.ImageAt(3)->targetStorageOffset);
	assert(layout.StorageRequired() == 4096 + 2 * 65536);
}


int
main()
{
	TestDisjointRegionsShareOnlyIdenticalTargets();
	TestCoalescesPageSourcesAndPreservesPayloadOffsets();
	TestRejectsPageAliasingEvenWhenLogicalRangesAreDisjoint();
	TestRejectsUnmappablePageEnvelopesAndIdentityChanges();
	TestCoalescesOnlyAdjacentSameAllocationSources();
	TestKeepsSourcesWithPageHolesSeparate();
	TestPreservesTargetInPageOffset();
	TestStandardTileAlignment();
	return 0;
}
