// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include <IntelN100ClientVm.h>
#include <IntelN100Gen12CompletionOutputs.h>
#include <IntelN100Gen12Geometry.h>
#include <IntelN100Gen12DepthAttachment.h>
#include <IntelN100SubmissionArena.h>
#include "render/RenderQueueAuxiliaryLayout.h"
#include "intel_n100_rm001_r8_two_pass_fixture.h"

#include "intel_n100_fake_vm_backend.h"

static bool
AllowMappedPage(void*, uint64_t)
{
	return true;
}


static bool
RejectMappedPage(void* context, uint64_t page)
{
	return page != *(const uint64_t*)context;
}


static void
TestKernelOwnedRangeAllocatorSkipsClientAndNullMappings()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	const uint64_t addressLimit = UINT64_C(1) << 48;
	const uint64_t nullBytes = UINT64_C(8) << 30;
	const uint64_t nullAddress = addressLimit - nullBytes;
	const uint64_t clientAddress = nullAddress - 4096;
	assert(vm.BindNullRange(nullAddress, nullBytes));
	assert(vm.Bind(10, &backend.backingPages[0][0], clientAddress, 4096,
		3, true));

	uint64_t queueAddress = 0;
	assert(vm.BindKernelOwnedAtFreeRange(20, &backend.backingPages[1][0],
		8192, 3, true, queueAddress));
	assert(queueAddress != 0 && (queueAddress & 4095) == 0);
	assert(queueAddress < clientAddress);
	assert(queueAddress + 8192 <= clientAddress);
	assert(!vm.ClientBufferRangeAllowed(queueAddress, 8192, false));
	assert(vm.BindingMatches(20, &backend.backingPages[1][0], queueAddress,
		8192, true));
	assert(!vm.BindKernelOwnedAtFreeRange(20,
		&backend.backingPages[3][0], 4096, 3, true, queueAddress));
	assert(queueAddress == 0);
	assert(vm.Unbind(20, false));
	assert(vm.Unbind(10, false));
	assert(vm.UnbindNullRange(nullAddress, nullBytes));
	assert(vm.Release());
}


static void
TestLowOwnerRangePlacement()
{
	using VM = IntelN100ClientVm;
	FakeVmBackend backend;
	VM vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	const uint64_t limit = UINT64_C(1) << 47;
	const uint64_t nullBytes = UINT64_C(8) << 30;
	const uint64_t client = limit - nullBytes - 4096;
	assert(vm.BindNullRange(limit - nullBytes, nullBytes));
	assert(vm.Bind(10, backend.backingPages[0], client, 4096, 3, false));
	uint64_t root, lease;
	assert(vm.AcquireRoot(root, lease));
	uint64_t base = 1;
	assert(!vm.FindOwnerRangeForLease(0, 8192, 65536, 4096, base) && !base);
	assert(!vm.FindOwnerRangeForLease(lease + 1, 8192, 65536, 4096, base) && !base);
	assert(!vm.FindOwnerRangeForLease(lease, 8191, 65536, 4096, base) && !base);
	assert(!vm.FindOwnerRangeForLease(lease, 8192, 12288, 4096, base) && !base);
	assert(!vm.FindOwnerRangeForLease(lease, 8192, 65536, 8192, base) && !base);
	assert(!vm.FindOwnerRangeForLease(lease, limit - 4096, 4096, 0, base) && !base);
	assert(vm.FindOwnerRangeForLease(lease, 8192, 65536, 4096, base));
	assert(base + 8192 <= client && (base + 4096) % 65536 == 0);
	assert(vm.BindingCount() == 1 && backend.PinnedCount() == 1);
	assert(vm.BindKernelOwnedForLease(lease, 11, backend.backingPages[1],
		base + 4096, 4096, 3, false));
	VM::OwnerImageSegment part = {};
	part.logicalBytes = part.mappingBytes = 8192;
	part.command = true;
	assert(vm.BindPlannedOwnerImageForLease(lease, backend.backingPages[2],
		8192, 8192, &part, 1, 3, base) == VM::OwnerImageBindInvalid);
	assert(!part.bound && vm.BindingCount() == 2 && backend.PinnedCount() == 2);
	uint64_t replacement;
	assert(vm.FindOwnerRangeForLease(lease, 8192, 65536, 4096, replacement));
	assert(replacement + 8192 <= base + 4096 && (replacement + 4096) % 65536 == 0);
	assert(vm.BindPlannedOwnerImageForLease(lease, backend.backingPages[2],
		8192, 8192, &part, 1, 3, replacement) == VM::OwnerImageBindSuccess);
	assert(vm.UnbindKernelOwnedImageForLease(lease, &part, 1, false));
	assert(vm.ReleaseRoot(lease, true));
	assert(!vm.FindOwnerRangeForLease(lease, 8192, 65536, 4096, base) && !base);
	assert(vm.Unbind(11, false) && vm.Unbind(10, false));
	assert(vm.UnbindNullRange(limit - nullBytes, nullBytes) && vm.Release());
}


static void
TestKernelOwnedImageBindsContiguousSegmentsWithExactPermissions()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	IntelN100ClientVm::OwnerImageSegment segments[2] = {};
	segments[0].imageOffset = 0;
	segments[0].logicalBytes = 32;
	segments[0].mappingBytes = 4096;
	segments[0].gpuWrites = false;
	segments[0].command = true;
	segments[1].imageOffset = 4096;
	segments[1].logicalBytes = 128;
	segments[1].mappingBytes = 4096;
	segments[1].gpuWrites = true;
	segments[1].command = false;
	uint64_t gpuBase = 0;
	assert(vm.BindKernelOwnedImage(&backend.backingPages[10][0], 4224,
		8192, segments, 2, 3, gpuBase)
		== IntelN100ClientVm::OwnerImageBindSuccess);
	assert(gpuBase != 0 && (gpuBase & 4095) == 0);
	assert(segments[0].bound && segments[1].bound);
	assert(segments[0].cpuAddress == &backend.backingPages[10][0]);
	assert(segments[1].cpuAddress == &backend.backingPages[11][0]);
	assert(segments[0].gpuAddress == gpuBase);
	assert(segments[1].gpuAddress == gpuBase + 4096);
	assert(vm.KernelOwnedSegmentMatches(segments[0].handle,
		segments[0].cpuAddress,
		segments[0].gpuAddress, segments[0].mappingBytes, false));
	assert(vm.KernelOwnedSegmentMatches(segments[1].handle,
		segments[1].cpuAddress,
		segments[1].gpuAddress, segments[1].mappingBytes, true));
	assert(!vm.KernelOwnedSegmentMatches(segments[0].handle,
		segments[0].cpuAddress,
		segments[0].gpuAddress, segments[0].mappingBytes, true));
	assert(!vm.KernelOwnedSegmentMatches(segments[0].handle,
		segments[0].cpuAddress, segments[0].gpuAddress, 32, false));
	assert(vm.KernelOwnedImageMatches(&backend.backingPages[10][0], gpuBase,
		4224, 8192, segments, 2));
	assert(!vm.KernelOwnedImageMatches(&backend.backingPages[10][0],
		gpuBase + 4096, 4224, 8192, segments, 2));
	uint64_t root = 0;
	uint64_t lease = 0;
	assert(vm.AcquireRoot(root, lease));
	IntelN100ClientVm::OwnerImageSegment blocked[1] = {};
	blocked[0].imageOffset = 0;
	blocked[0].logicalBytes = 4096;
	blocked[0].mappingBytes = 4096;
	blocked[0].command = true;
	uint64_t blockedGpu = 1;
	assert(vm.BindKernelOwnedImage(&backend.backingPages[12][0], 4096,
		4096, blocked, 1, 3, blockedGpu)
		== IntelN100ClientVm::OwnerImageBindInvalid);
	assert(blockedGpu == 0 && !blocked[0].bound);
	blockedGpu = 0;
	assert(vm.BindKernelOwnedImageForLease(lease,
		&backend.backingPages[12][0], 4096, 4096, blocked, 1, 3,
		blockedGpu) == IntelN100ClientVm::OwnerImageBindSuccess);
	assert(vm.RootStateFor(lease) == IntelN100ClientVm::RootLeaseAcquired);
	assert(vm.UnbindKernelOwnedImageForLease(lease, blocked, 1, false));
	assert(vm.RootStateFor(lease) == IntelN100ClientVm::RootLeaseAcquired);
	IntelN100ClientVm::OwnerImageSegment retireAndCookie[2] = {};
	retireAndCookie[0].handle = 301;
	retireAndCookie[0].imageOffset = 0;
	retireAndCookie[0].logicalBytes = 52;
	retireAndCookie[0].mappingBytes =
		IntelN100RenderQueueAuxiliaryLayout::kPageBytes;
	retireAndCookie[0].command = true;
	retireAndCookie[1].handle = 302;
	retireAndCookie[1].imageOffset =
		IntelN100RenderQueueAuxiliaryLayout::kCookieOffset;
	retireAndCookie[1].logicalBytes =
		IntelN100RenderQueueAuxiliaryLayout::kCookieBytes;
	retireAndCookie[1].mappingBytes =
		IntelN100RenderQueueAuxiliaryLayout::kPageBytes;
	retireAndCookie[1].gpuWrites = true;
	uint64_t auxiliaryGpu = 0;
	assert(IntelN100RenderQueueAuxiliaryLayout::BindForLease(vm, lease,
		&backend.backingPages[14][0], retireAndCookie, 2, 3, auxiliaryGpu)
		== IntelN100ClientVm::OwnerImageBindSuccess);
	assert(IntelN100RenderQueueAuxiliaryLayout::ImageMatchesForLease(vm,
		&backend.backingPages[14][0], auxiliaryGpu, retireAndCookie, 2));
	assert(!retireAndCookie[0].gpuWrites && retireAndCookie[0].command
		&& retireAndCookie[1].gpuWrites && !retireAndCookie[1].command);
	assert(vm.UnbindKernelOwnedImageForLease(lease, retireAndCookie, 2, true));
	assert(vm.ReleaseRoot(lease, true));
	assert(vm.Unbind(segments[1].handle, false));
	assert(vm.Unbind(segments[0].handle, false));
	assert(vm.Release());
	assert(backend.PinnedCount() == 0);
}


static void
TestKernelOwnedImageAlignsRequestedTargetAcrossCollision()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	const uint64_t limit = UINT64_C(1) << 48;
	const size_t targetAlignment = 65536;
	const size_t targetOffset = 4096;
	const uint64_t occupied = limit - targetAlignment;
	assert(vm.BindKernelOwned(700, &backend.backingPages[9][0], occupied,
		4096, 3, false));
	uint64_t root = 0;
	uint64_t lease = 0;
	assert(vm.AcquireRoot(root, lease));
	IntelN100ClientVm::OwnerImageSegment segments[2] = {};
	segments[0].logicalBytes = 32;
	segments[0].mappingBytes = 4096;
	segments[0].command = true;
	segments[1].imageOffset = targetOffset;
	segments[1].logicalBytes = 4096;
	segments[1].mappingBytes = 4096;
	segments[1].gpuWrites = true;
	uint64_t gpuBase = 1;
	const unsigned pinned = backend.PinnedCount();
	assert(vm.BindKernelOwnedImageForLease(lease, &backend.backingPages[10][0],
		8192, 8192, segments, 2, 3, gpuBase, targetAlignment, 8192)
		== IntelN100ClientVm::OwnerImageBindInvalid);
	assert(gpuBase == 0 && backend.PinnedCount() == pinned);
	assert(vm.BindKernelOwnedImageForLease(lease, &backend.backingPages[10][0],
		8192, 8192, segments, 2, 3, gpuBase, 3 * 4096, targetOffset)
		== IntelN100ClientVm::OwnerImageBindInvalid);
	assert(gpuBase == 0 && backend.PinnedCount() == pinned);
	segments[0].mappingBytes = 8192;
	segments[1].imageOffset = 8192;
	assert(vm.BindKernelOwnedImageForLease(lease, &backend.backingPages[10][0],
		12288, 12288, segments, 2, 3, gpuBase, targetAlignment, targetOffset)
		== IntelN100ClientVm::OwnerImageBindInvalid);
	assert(gpuBase == 0 && backend.PinnedCount() == pinned);
	segments[0].mappingBytes = 4096;
	segments[1].imageOffset = targetOffset;
	assert(vm.BindKernelOwnedImageForLease(lease, &backend.backingPages[10][0],
		8192, 8192, segments, 2, 3, gpuBase, targetAlignment, targetOffset)
		== IntelN100ClientVm::OwnerImageBindSuccess);
	assert(segments[1].gpuAddress == limit - 2 * targetAlignment);
	assert(segments[0].gpuAddress == segments[1].gpuAddress - targetOffset);
	assert(vm.KernelOwnedImageMatches(&backend.backingPages[10][0], gpuBase,
		8192, 8192, segments, 2));
	assert(vm.KernelOwnedSegmentMatches(700, &backend.backingPages[9][0],
		occupied, 4096, false));
	assert(vm.UnbindKernelOwnedImageForLease(lease, segments, 2, false));
	assert(vm.ReleaseRoot(lease, true));
	assert(vm.Unbind(700, false));
	assert(vm.Release());
	assert(backend.PinnedCount() == 0);
}


static void
TestKernelOwnedImageRejectsMalformedPlanBeforePinning()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	IntelN100ClientVm::OwnerImageSegment segments[2] = {};
	segments[0].imageOffset = 0;
	segments[0].logicalBytes = 32;
	segments[0].mappingBytes = 4096;
	segments[0].command = true;
	segments[1].imageOffset = 8192;
	segments[1].logicalBytes = 16;
	segments[1].mappingBytes = 4096;
	uint64_t gpuBase = 1;
	assert(vm.BindKernelOwnedImage(&backend.backingPages[20][0], 8208,
		12288, segments, 2, 3, gpuBase)
		== IntelN100ClientVm::OwnerImageBindInvalid);
	assert(gpuBase == 0 && backend.pinCalls == 0);
	assert(vm.BindingCount() == 0 && backend.PinnedCount() == 0);

	segments[1].imageOffset = 4096;
	segments[1].logicalBytes = 0;
	assert(vm.BindKernelOwnedImage(&backend.backingPages[20][0], 8208,
		8192, segments, 2, 3, gpuBase)
		== IntelN100ClientVm::OwnerImageBindInvalid);
	segments[1].logicalBytes = 16;
	segments[0].gpuWrites = true;
	assert(vm.BindKernelOwnedImage(&backend.backingPages[20][0], 8208,
		8192, segments, 2, 3, gpuBase)
		== IntelN100ClientVm::OwnerImageBindInvalid);
	segments[0].gpuWrites = false;
	segments[0].command = false;
	assert(vm.BindKernelOwnedImage(&backend.backingPages[20][0], 8208,
		8192, segments, 2, 3, gpuBase)
		== IntelN100ClientVm::OwnerImageBindInvalid);
	assert(backend.pinCalls == 0 && vm.BindingCount() == 0);
	assert(vm.Release());
}


static void
TestKernelOwnedImageLeaseBindingRollsBackBeforePublication()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	assert(vm.Bind(10, &backend.backingPages[5][0], 0x500000, 4096, 3, true));
	uint64_t root = 0;
	uint64_t lease = 0;
	assert(vm.AcquireRoot(root, lease));

	IntelN100ClientVm::OwnerImageSegment segments[2] = {};
	segments[0].imageOffset = 0;
	segments[0].logicalBytes = 32;
	segments[0].mappingBytes = 4096;
	segments[0].command = true;
	segments[1].imageOffset = 4096;
	segments[1].logicalBytes = 16;
	segments[1].mappingBytes = 4096;
	uint64_t gpuBase = 0;
	backend.failPinAt = backend.pinCalls + 2;
	assert(vm.BindKernelOwnedImageForLease(lease,
		&backend.backingPages[25][0], 4112, 8192, segments, 2, 3,
		gpuBase) == IntelN100ClientVm::OwnerImageBindFailedRolledBack);
	assert(gpuBase == 0 && vm.BindingCount() == 1);
	assert(vm.RootStateFor(lease) == IntelN100ClientVm::RootLeaseAcquired);
	assert(backend.PinnedCount() == 1);
	assert(vm.ReleaseRoot(lease, true));
	assert(vm.Unbind(10, false));
	assert(vm.Release());
	assert(backend.PinnedCount() == 0);
}


static void
TestKernelOwnedImageRejectsInvalidBackingBoundsBeforePinning()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	IntelN100ClientVm::OwnerImageSegment segment = {};
	segment.imageOffset = 0;
	segment.logicalBytes = 64;
	segment.mappingBytes = 4096;
	segment.command = true;
	uint64_t gpuBase = 1;
	assert(vm.BindKernelOwnedImage(&backend.backingPages[45][1], 64,
		4096, &segment, 1, 3, gpuBase)
		== IntelN100ClientVm::OwnerImageBindInvalid);
	assert(vm.BindKernelOwnedImage(&backend.backingPages[45][0], 64,
		4095, &segment, 1, 3, gpuBase)
		== IntelN100ClientVm::OwnerImageBindInvalid);
	assert(vm.BindKernelOwnedImage(&backend.backingPages[45][0], 4097,
		4096, &segment, 1, 3, gpuBase)
		== IntelN100ClientVm::OwnerImageBindInvalid);
	assert(vm.BindKernelOwnedImage(reinterpret_cast<void*>(UINTPTR_MAX - 4095),
		64, 8192, &segment, 1, 3, gpuBase)
		== IntelN100ClientVm::OwnerImageBindInvalid);
	assert(vm.BindKernelOwnedImage(&backend.backingPages[45][0], 64,
		4096, &segment, IntelN100ClientVm::kMaximumOwnerImageSegments + 1,
		3, gpuBase) == IntelN100ClientVm::OwnerImageBindInvalid);
	assert(backend.pinCalls == 0 && vm.BindingCount() == 0);
	assert(vm.Release());
}


static void
TestKernelOwnedImagePartialBindFailureRollsBack()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	IntelN100ClientVm::OwnerImageSegment segments[2] = {};
	segments[0].imageOffset = 0;
	segments[0].logicalBytes = 32;
	segments[0].mappingBytes = 4096;
	segments[0].command = true;
	segments[1].imageOffset = 4096;
	segments[1].logicalBytes = 16;
	segments[1].mappingBytes = 4096;
	backend.failPinAt = 2;
	uint64_t gpuBase = 0;
	assert(vm.BindKernelOwnedImage(&backend.backingPages[25][0], 4112,
		8192, segments, 2, 3, gpuBase)
		== IntelN100ClientVm::OwnerImageBindFailedRolledBack);
	assert(gpuBase == 0 && !segments[0].bound && !segments[1].bound);
	assert(vm.CurrentState() == IntelN100ClientVm::Ready);
	assert(vm.BindingCount() == 0 && backend.PinnedCount() == 0);
	assert(vm.Release());
}


static void
TestKernelOwnedImageRollbackRetainsAmbiguousBackingAndPoisonsVm()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	IntelN100ClientVm::OwnerImageSegment segments[2] = {};
	segments[0].imageOffset = 0;
	segments[0].logicalBytes = 32;
	segments[0].mappingBytes = 4096;
	segments[0].command = true;
	segments[1].imageOffset = 4096;
	segments[1].logicalBytes = 16;
	segments[1].mappingBytes = 4096;
	backend.failPinAt = 2;
	backend.failUnpinAt = 1;
	uint64_t gpuBase = 0;
	assert(vm.BindKernelOwnedImage(&backend.backingPages[30][0], 4112,
		8192, segments, 2, 3, gpuBase)
		== IntelN100ClientVm::OwnerImageBindRollbackFailedRetained);
	assert(gpuBase != 0 && segments[0].bound && !segments[1].bound);
	assert(vm.CurrentState() == IntelN100ClientVm::Retained);
	assert(backend.PinnedCount() == 1);
	assert(vm.HasBinding(segments[0].handle));
	assert(!vm.Bind(99, &backend.backingPages[40][0], UINT64_C(0x5000000),
		4096, 3, false));
	uint64_t root = 0;
	uint64_t lease = 0;
	assert(!vm.AcquireRoot(root, lease));
	assert(root == 0 && lease == 0);
	assert(vm.Unbind(segments[0].handle, false));
	assert(backend.PinnedCount() == 0);
	assert(vm.Release());
}


#ifdef N100_OWNER_UNBIND_TEST
using uint32 = uint32_t;
#include "owner_unbind.inc"
#endif


static void
TestLeasedImageUnbindRetry(bool deferred = false)
{
	using VM = IntelN100ClientVm;
	for (unsigned failed = 1; failed <= 3; ++failed) {
		FakeVmBackend backend;
		VM vm;
		assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
		assert(vm.Bind(90, backend.backingPages[8], 0x200000, 4096, 3, false));
		uint64_t root, lease;
		assert(vm.AcquireRoot(root, lease));
		VM::OwnerImageSegment parts[3] = {};
		for (unsigned i = 0; i < 3; ++i) {
			parts[i].imageOffset = i * 4096;
			parts[i].logicalBytes = parts[i].mappingBytes = 4096;
			parts[i].command = i == 0;
			parts[i].gpuWrites = i == 1;
		}
		assert(vm.BindPlannedOwnerImageForLease(lease, backend.backingPages[0],
			12288, 12288, parts, 3, 3, 0x300000) == VM::OwnerImageBindSuccess);
		backend.failUnpinAt = failed;
		assert(!vm.UnbindKernelOwnedImageForLease(lease, parts, 3, true));
		assert(vm.BindingCount() == 5 - failed && backend.PinnedCount() == 5 - failed);
		assert(!vm.UnbindKernelOwnedImageForLease(lease + 1, parts, 3, true));
		for (unsigned i = 0; i < 3; ++i) {
			const bool retained = i <= 3 - failed;
			assert(parts[i].bound == retained && !!parts[i].handle == retained
				&& !!parts[i].gpuAddress == retained && !!parts[i].cpuAddress == retained);
		}
		auto& pending = parts[3 - failed];
		const auto saved = pending;
		pending.gpuWrites = !saved.gpuWrites;
		assert(!vm.UnbindKernelOwnedImageForLease(lease, parts, 3, true));
		pending = saved;
		pending.gpuAddress += 4096;
		assert(!vm.UnbindKernelOwnedImageForLease(lease, parts, 3, true));
		pending = saved;
		pending.mappingBytes += 4096;
		assert(!vm.UnbindKernelOwnedImageForLease(lease, parts, 3, true));
		pending = saved;
		assert(backend.unpinCalls == failed);
#ifdef N100_OWNER_UNBIND_TEST
		if (deferred) {
			assert(!RenderQueueUnbindOwnerSegments(&vm, parts, 3, true));
			assert(vm.ReleaseRoot(lease, true));
			assert(RenderQueueUnbindOwnerSegments(&vm, parts, 3, true));
		} else
#endif
		{
			assert(vm.UnbindKernelOwnedImageForLease(lease, parts, 3, true));
			assert(vm.ReleaseRoot(lease, true));
		}
		assert(vm.BindingCount() == 1 && backend.PinnedCount() == 1);
		assert(backend.unpinCalls == 4 && backend.dirtyUnpins == (failed == 2 ? 2u : 1u));
		for (const auto& part : parts)
			assert(!part.bound && (deferred
				|| (!part.handle && !part.cpuAddress && !part.gpuAddress)));
		assert(vm.Unbind(90, false) && vm.Release());
	}
}


static void
TestPlannedOwnerImageCancellationAndRetention()
{
	using VM = IntelN100ClientVm;
	FakeVmBackend backend;
	VM vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	assert(vm.Bind(91, backend.backingPages[0], 0x200000, 4096, 3, false));
	uint64_t root, lease;
	assert(vm.AcquireRoot(root, lease));
	VM::OwnerImageSegment parts[2] = {};
	parts[0].logicalBytes = 32;
	parts[0].mappingBytes = 4096;
	parts[0].command = true;
	parts[1].imageOffset = 4096;
	parts[1].logicalBytes = 16;
	parts[1].mappingBytes = 4096;
	parts[1].gpuWrites = true;
	auto bind = [&](uint64_t token) {
		return vm.BindPlannedOwnerImageForLease(token, backend.backingPages[1],
			4112, 8192, parts, 2, 3, 0x300000);
	};
	assert(bind(lease) == VM::OwnerImageBindSuccess);
	assert(parts[0].gpuAddress == 0x300000 && parts[1].gpuAddress == 0x301000);
	assert(vm.UnbindKernelOwnedImageForLease(lease, parts, 2, false));
	assert(backend.PinnedCount() == 1 && vm.ReleaseRoot(lease, true));
	const uint64_t stale = lease;
	assert(vm.AcquireRoot(root, lease) && stale != lease);
	assert(bind(stale) == VM::OwnerImageBindInvalid);
	backend.failPinAt = backend.pinCalls + 2;
	backend.failUnpinAt = backend.unpinCalls + 1;
	assert(bind(lease) == VM::OwnerImageBindRollbackFailedRetained);
	assert(vm.CurrentState() == VM::Retained && backend.PinnedCount() == 2);
	assert(parts[0].bound && vm.HasBinding(parts[0].handle) && !parts[1].bound);
	assert(bind(lease) == VM::OwnerImageBindInvalid);
	assert(!vm.ClaimTransferCompletion(lease) && !vm.BeginRootPublication(lease));
	assert(vm.RootStateFor(lease) == VM::RootLeaseAcquired);
	assert(vm.CanRetryOwnerUnpins(lease, parts, 2));
	assert(!vm.CanRetryOwnerUnpins(stale, parts, 2));
	assert(!vm.CanRetryOwnerUnpins(lease, parts + 1, 1));
	parts[0].gpuWrites = true;
	assert(!vm.CanRetryOwnerUnpins(lease, parts, 2));
	parts[0].gpuWrites = false;
	assert(vm.ReleaseRoot(lease, true));
	assert(!vm.CanRetryOwnerUnpins(lease, parts, 2));
	assert(vm.Unbind(parts[0].handle, false) && vm.Unbind(91, false));
	assert(backend.PinnedCount() == 0 && vm.Release());
}


static void
TestResolveClientRangeForSnapshotChecksLeaseAndOwnership()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	const uint64_t clientAddress = UINT64_C(0x1ff000);
	const uint64_t kernelAddress = UINT64_C(0x300000);
	const uint64_t readOnlyAddress = UINT64_C(0x400000);
	const uint64_t adjacentClientAddress = clientAddress + 2 * 4096;
	assert(vm.Bind(11, &backend.backingPages[0][0], clientAddress,
		2 * 4096, 3, true));
	assert(vm.BindKernelOwned(12, &backend.backingPages[2][0], kernelAddress,
		4096, 3, true));
	assert(vm.Bind(13, &backend.backingPages[3][0], readOnlyAddress,
		4096, 3, false));
	assert(vm.Bind(14, &backend.backingPages[4][0], adjacentClientAddress,
		4096, 3, true));
	uint64_t root = 0;
	uint64_t lease = 0;
	assert(vm.AcquireRoot(root, lease));

	IntelN100ClientVm::ClientRange range = {};
	assert(!vm.ResolveClientRangeForSnapshot(lease + 100,
		clientAddress + 16, 32, false, range));
	assert(range.handle == 0 && range.allocationBytes == 0);
	assert(vm.ResolveClientRangeForSnapshot(lease, clientAddress + 16, 32,
		false, range));
	assert(range.handle == 11);
	assert(range.allocationBase == clientAddress);
	assert(range.allocationBytes == 2 * 4096);
	assert(range.requestedAddress == clientAddress + 16);
	assert(range.requestedBytes == 32 && range.offset == 16);

	uint8_t copiedBytes[32] = {};
	for (size_t i = 0; i < sizeof(copiedBytes); ++i)
		backend.backingPages[0][64 + i] = uint8_t(0x80 + i);
	assert(vm.CopyClientRangeForSnapshot(lease, clientAddress + 64,
		sizeof(copiedBytes), copiedBytes, range));
	assert(range.handle == 11 && range.offset == 64);
	assert(range.requestedAddress == clientAddress + 64);
	assert(range.requestedBytes == sizeof(copiedBytes));
	for (size_t i = 0; i < sizeof(copiedBytes); ++i)
		assert(copiedBytes[i] == uint8_t(0x80 + i));
	backend.backingPages[0][64] = 0;
	assert(copiedBytes[0] == 0x80);

	memset(copiedBytes, 0xa5, sizeof(copiedBytes));
	assert(!vm.CopyClientRangeForSnapshot(lease + 100,
		clientAddress + 64, sizeof(copiedBytes), copiedBytes, range));
	assert(range.handle == 0 && range.requestedBytes == 0);
	assert(copiedBytes[0] == 0xa5);
	assert(!vm.CopyClientRangeForSnapshot(lease, clientAddress + 64,
		sizeof(copiedBytes), NULL, range));
	assert(range.handle == 0 && range.requestedBytes == 0);

	assert(!vm.ResolveClientRangeForSnapshot(lease, kernelAddress, 16, false,
		range));
	assert(range.handle == 0 && range.requestedBytes == 0);
	assert(!vm.CopyClientRangeForSnapshot(lease, kernelAddress,
		sizeof(copiedBytes), copiedBytes, range));
	assert(range.handle == 0 && range.requestedBytes == 0);
	assert(!vm.ResolveClientRangeForSnapshot(lease, clientAddress + 8190, 8,
		false, range));
	assert(range.handle == 0);
	assert(vm.ResolveClientRangeForSnapshot(lease, adjacentClientAddress + 4,
		16, false, range));
	assert(range.handle == 14 && range.offset == 4);
	assert(!vm.ResolveClientRangeForSnapshot(lease, UINT64_C(1) << 48, 1,
		false, range));
	assert(range.handle == 0);
	assert(!vm.ResolveClientRangeForSnapshot(lease,
		(UINT64_C(1) << 48) - 4, 8, false, range));
	assert(range.handle == 0);
	assert(vm.ResolveClientRangeForSnapshot(lease, readOnlyAddress, 16, false,
		range));
	assert(range.handle == 13 && range.offset == 0);
	assert(!vm.ResolveClientRangeForSnapshot(lease, readOnlyAddress, 16, true,
		range));
	assert(range.handle == 0);
	assert(vm.ResolveClientRangeForSnapshot(lease, clientAddress + 4096, 8,
		true, range));
	assert(range.handle == 11 && range.offset == 4096);

	// The submit ABI names its command BO by owner handle and byte offset,
	// rather than exposing a GPU virtual address. Resolve that exact binding
	// under the same root lease before copying command bytes for validation.
	assert(vm.ResolveClientBufferRangeForSnapshot(lease, 11, 16, 32,
		false, range));
	assert(range.handle == 11 && range.allocationBase == clientAddress);
	assert(range.allocationBytes == 2 * 4096);
	assert(range.requestedAddress == clientAddress + 16);
	assert(range.requestedBytes == 32 && range.offset == 16);
	assert(!vm.ResolveClientBufferRangeForSnapshot(lease + 100, 11, 16,
		32, false, range));
	assert(range.handle == 0 && range.requestedAddress == 0);
	assert(!vm.ResolveClientBufferRangeForSnapshot(lease, 99, 0, 32,
		false, range));
	assert(range.handle == 0);
	assert(!vm.ResolveClientBufferRangeForSnapshot(lease, 11,
		2 * 4096 - 4, 8, false, range));
	assert(range.handle == 0);
	assert(!vm.ResolveClientBufferRangeForSnapshot(lease, 12, 0, 16,
		false, range));
	assert(range.handle == 0);
	assert(vm.ResolveClientBufferRangeForSnapshot(lease, 13, 0, 16,
		false, range));
	assert(!vm.ResolveClientBufferRangeForSnapshot(lease, 13, 0, 16,
		true, range));
	assert(range.handle == 0);

	for (size_t i = 0; i < sizeof(copiedBytes); ++i)
		backend.backingPages[0][96 + i] = uint8_t(0x40 + i);
	assert(vm.CopyClientBufferRangeForSnapshot(lease, 11, 96,
		sizeof(copiedBytes), copiedBytes, range));
	assert(range.handle == 11 && range.requestedAddress == clientAddress + 96);
	assert(range.requestedBytes == sizeof(copiedBytes) && range.offset == 96);
	for (size_t i = 0; i < sizeof(copiedBytes); ++i)
		assert(copiedBytes[i] == uint8_t(0x40 + i));
	backend.backingPages[0][96] = 0;
	assert(copiedBytes[0] == 0x40);
	memset(copiedBytes, 0xa5, sizeof(copiedBytes));
	assert(!vm.CopyClientBufferRangeForSnapshot(lease, 11,
		2 * 4096 - 4, 8, copiedBytes, range));
	assert(range.handle == 0 && range.requestedBytes == 0);
	assert(copiedBytes[0] == 0xa5);

	assert(vm.BeginRootPublication(lease));
	assert(vm.ConfirmRootPublished(lease));
	assert(vm.ConfirmRootRetired(lease));
	assert(!vm.ResolveClientRangeForSnapshot(lease, clientAddress, 16, false,
		range));
	assert(range.handle == 0);
	assert(!vm.CopyClientRangeForSnapshot(lease, clientAddress,
		sizeof(copiedBytes), copiedBytes, range));
	assert(range.handle == 0 && range.requestedBytes == 0);
	assert(vm.ReleaseRoot(lease, true));
	assert(vm.Unbind(11, false));
	assert(vm.Unbind(12, false));
	assert(vm.Unbind(13, false));
	assert(vm.Unbind(14, false));
	assert(vm.Release());
}


static void
TestNullRangeRejectsClientOverlapAndRequiresNoRootLeaseToUnbind()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	const uint64_t nullAddress = UINT64_C(64) << 30;
	const uint64_t nullBytes = UINT64_C(8) << 30;
	assert(!vm.BindNullRange(nullAddress + 4096, nullBytes));
	assert(!vm.BindNullRange(nullAddress, nullBytes - (UINT64_C(2) << 20)));
	assert(vm.Bind(40, &backend.backingPages[0][0],
		nullAddress + (UINT64_C(2) << 20), 4096, 3, true));
	assert(!vm.BindNullRange(nullAddress, nullBytes));
	assert(vm.Unbind(40, false));

	const uint64_t clientAddress = nullAddress + nullBytes;
	assert(vm.Bind(41, &backend.backingPages[1][0], clientAddress, 4096,
		3, true));
	uint64_t root = 0;
	uint64_t lease = 0;
	assert(vm.AcquireRoot(root, lease));
	assert(!vm.BindNullRange(nullAddress, nullBytes));
	assert(vm.ReleaseRoot(lease, true));
	assert(vm.Unbind(41, false));

	assert(vm.BindNullRange(nullAddress, nullBytes));
	assert(!vm.BindNullRange(nullAddress, nullBytes));
	assert(!vm.MappedGpuRangeAllowed(nullAddress, 4096, false));
	assert(!vm.ClientBufferRangeAllowed(nullAddress, 4096, false));

	const unsigned pinCalls = backend.pinCalls;
	assert(!vm.Bind(42, &backend.backingPages[0][0],
		nullAddress + (UINT64_C(2) << 20), 4096, 3, true));
	assert(backend.pinCalls == pinCalls);

	assert(vm.Bind(43, &backend.backingPages[1][0], clientAddress, 4096,
		3, true));
	assert(vm.AcquireRoot(root, lease));
	assert(!vm.UnbindNullRange(nullAddress, nullBytes));
	assert(!vm.Unbind(43, false));
	assert(vm.ReleaseRoot(lease, true));

	assert(vm.UnbindNullRange(nullAddress, nullBytes));
	assert(vm.Bind(44, &backend.backingPages[2][0],
		nullAddress + (UINT64_C(2) << 20), 4096, 3, true));
	assert(vm.Unbind(44, false));
	assert(vm.Unbind(43, false));
	assert(vm.Release());
	assert(backend.PinnedCount() == 0);
	assert(backend.tableAllocations == backend.tableFrees);
}


static void
TestReleaseCleansUpNullRangeWithoutActiveRootLeases()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	assert(vm.BindNullRange(UINT64_C(64) << 30, UINT64_C(8) << 30));
	assert(vm.Release());
	assert(vm.CurrentState() == IntelN100ClientVm::Empty);
	assert(backend.tableAllocations == backend.tableFrees);
}


static void
TestBindMapsPagesAndUnbindMarksWrites()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	uint64_t root = 0;
	uint64_t rootLease = 0;
	assert(!vm.AcquireRoot(root, rootLease));
	uint64_t address = UINT64_C(0x1ff000);
	assert(vm.Bind(11, &backend.backingPages[0][0], address, 2 * 4096, 3, true));
	assert(vm.AcquireRoot(root, rootLease) && root == UINT64_C(0x1000000));
	assert(rootLease != 0);
	assert(vm.MappedGpuRangeAllowed(address + 4095, 2, true));
	assert(vm.MappedGpuRangeAllowed(address + 4095, 2, false));
	assert(!vm.MappedGpuRangeAllowed(address + 8191, 2, false));
	assert(!vm.MappedGpuRangeAllowed(address + 0x10000, 1, false));
	assert(!vm.MappedGpuRangeAllowed((UINT64_C(1) << 48) - 1, 2, false));
	assert(vm.MappedPagesAllowed(NULL, AllowMappedPage));
	uint64_t deniedPage = UINT64_C(0x40000000);
	assert(!vm.MappedPagesAllowed(&deniedPage, RejectMappedPage));
	deniedPage = UINT64_C(0x1000000);
	assert(!vm.MappedPagesAllowed(&deniedPage, RejectMappedPage));
	assert(vm.HasBinding(11) && !vm.HasBinding(12));
	uint64_t secondRoot = 0, secondLease = 0;
	assert(vm.AcquireRoot(secondRoot, secondLease));
	assert(secondRoot == root && secondLease != rootLease);
	assert(vm.RootLeaseCount() == 2);
	assert(vm.HasRootLease(rootLease) && vm.HasRootLease(secondLease));
	assert(vm.RootLeaseAllowsAccess(rootLease));
	assert(vm.RootLeaseAllowsAccess(secondLease));
	assert(vm.RootLeaseActive());
	uint8_t* backing = (uint8_t*)backend.backingPages;
	memcpy(backing + 4090, "abcdefghijklmnop", 16);
	uint8_t commandSnapshot[16] = {};
	assert(vm.CopyMappedRange(address + 4090, commandSnapshot,
		sizeof(commandSnapshot)));
	assert(memcmp(commandSnapshot, "abcdefghijklmnop",
		sizeof(commandSnapshot)) == 0);
	memset(backing + 4090, 'z', sizeof(commandSnapshot));
	assert(memcmp(commandSnapshot, "abcdefghijklmnop",
		sizeof(commandSnapshot)) == 0);
	assert(!vm.CopyMappedRange(address + 8192 - 8, commandSnapshot,
		sizeof(commandSnapshot)));
	assert(!vm.CopyMappedRange(address + 0x10000, commandSnapshot,
		sizeof(commandSnapshot)));
	assert(!vm.CopyMappedRange((UINT64_C(1) << 48) - 8, commandSnapshot,
		sizeof(commandSnapshot)));
	assert(!vm.CopyMappedRange(address, NULL, sizeof(commandSnapshot)));
	assert(!vm.CopyMappedRange(address, commandSnapshot, 0));
	assert(!vm.Bind(12, &backend.backingPages[2][0], 0x400000, 4096, 3,
		true));
	assert(!vm.Unbind(11, true));
	assert(!vm.Release());
	assert(!vm.ReleaseRoot(rootLease, false));
	assert(!vm.Unbind(11, true));
	assert(vm.BeginRootPublication(secondLease));
	assert(vm.RootLeaseAllowsAccess(secondLease));
	assert(vm.ConfirmRootPublished(secondLease));
	assert(vm.RootLeaseAllowsAccess(secondLease));
	assert(vm.ConfirmRootRetired(secondLease));
	assert(!vm.RootLeaseAllowsAccess(secondLease));
	assert(vm.HasRootLease(secondLease));
	assert(vm.ReleaseRoot(secondLease, true));
	assert(vm.RootLeaseActive() && vm.RootLeaseCount() == 1);
	assert(vm.HasRootLease(rootLease) && !vm.HasRootLease(secondLease));
	assert(vm.RootLeaseAllowsAccess(rootLease));
	assert(!vm.ReleaseRoot(secondLease, true));
	assert(!vm.Unbind(11, true));
	assert(vm.ReleaseRoot(rootLease, true));
	assert(!vm.RootLeaseActive() && vm.RootLeaseCount() == 0);
	assert(!vm.HasRootLease(rootLease) && !vm.HasRootLease(secondLease));
	assert(!vm.ReleaseRoot(rootLease, true));
	uint64_t physical = 0;
	bool writable = false;
	assert(vm.Translate(address + 0x123, physical, writable));
	assert(physical == UINT64_C(0x40000123) && writable);
	assert(backend.PinnedCount() == 2);
	assert(!vm.Bind(12, &backend.backingPages[2][0], address, 4096, 3, true));
	assert(backend.PinnedCount() == 2);
	assert(vm.Unbind(11, true));
	assert(!vm.HasBinding(11));
	assert(!vm.AcquireRoot(root, rootLease));
	assert(!vm.Translate(address, physical, writable));
	assert(backend.PinnedCount() == 0 && backend.dirtyUnpins == 2);
	assert(vm.Release());
	assert(backend.tableAllocations == backend.tableFrees);
}


static void
TestMappedGpuRangeEnforcesWritePermissions()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	const uint64_t address = UINT64_C(0x600000);
	assert(vm.Bind(41, &backend.backingPages[0][0], address, 4096, 3, false));
	assert(vm.MappedGpuRangeAllowed(address, 4096, false));
	assert(!vm.MappedGpuRangeAllowed(address, 1, true));
	assert(!vm.MappedGpuRangeAllowed(address + 4095, 2, false));
	assert(vm.Unbind(41, false));
	assert(vm.Release());
}


static void
TestCompletionWritebackRequiresPublishedWritableClientRange()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	assert(vm.Bind(61, &backend.backingPages[0][0], 0x880000, 4096, 3, true));
	assert(vm.Bind(62, &backend.backingPages[1][0], 0x890000, 4096, 3, false));
	uint64_t root = 0;
	uint64_t lease = 0;
	assert(vm.AcquireRoot(root, lease));
	uint32_t output[] = {0x12345678, 0xabcdef01};
	assert(!vm.WriteClientRangeForCompletion(lease, 0x880000, output,
		sizeof(output)));
	assert(vm.BeginRootPublication(lease));
	assert(vm.ConfirmRootPublished(lease));
	assert(!vm.WriteClientRangeForCompletion(lease, 0x890000, output,
		sizeof(output)));
	assert(vm.WriteClientRangeForCompletion(lease, 0x880000, output,
		sizeof(output)));
	assert(memcmp(&backend.backingPages[0][0], output, sizeof(output)) == 0);
	assert(vm.ConfirmRootRetired(lease));
	assert(!vm.WriteClientRangeForCompletion(lease, 0x880000, output,
		sizeof(output)));
	assert(vm.ReleaseRoot(lease, true));
	assert(vm.Unbind(61, false));
	assert(vm.Unbind(62, false));
	assert(vm.Release());
}


static void
TestDifferentSizedRenderOutputsAreCopiedTogether()
{
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	using Outputs = IntelN100Gen12CompletionOutputs;
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	const size_t sceneBytes = 8 * 4 * 4;
	const size_t presentBytes = 64 * 24 * 4;
	assert(vm.Bind(61, backend.backingPages[0], 0x880000, 4096, 3, true));
	assert(vm.Bind(62, backend.backingPages[1], 0x890000, 8192, 3, true));
	uint64_t root = 0, lease = 0;
	assert(vm.AcquireRoot(root, lease));
	alignas(4096) uint8_t owner[16384] = {};
	memset(owner + 4096, 0xa3, sceneBytes);
	memset(owner + 8192, 0xbc, presentBytes);
	Snapshot::OwnerImage image = {};
	image.cpuBase = owner;
	image.gpuBase = 0x900000;
	image.imageMappingBytes = sizeof(owner);
	image.commandMappingBytes = 4096;
	image.lifetimeToken = lease;
	image.resourceCount = 2;
	// Store the presentation span first to ensure pairing cannot use enumeration order.
	image.resources[0] = {owner + 8192, image.gpuBase + 8192, presentBytes, 8192, true,
		Snapshot::kRenderTarget, 0x890010, presentBytes, {}, {}, 0};
	image.resources[1] = {owner + 4096, image.gpuBase + 4096, sceneBytes, 4096, true,
		Snapshot::kRenderTarget, 0x880020, sceneBytes, {}, {}, 0};
	Outputs::Expected expected[] = {{Snapshot::kRenderTarget, 61, 0x880020, sceneBytes},
		{Snapshot::kRenderTarget, 62, 0x890010, presentBytes}};
	Outputs outputs = {};
	++expected[1].handle;
	assert(!outputs.Capture(vm, lease, image, expected, 2) && outputs.count == 0);
	--expected[1].handle;
	assert(outputs.Capture(vm, lease, image, expected, 2));
	assert(!vm.WriteClientOutputsForCompletion(lease, outputs.outputs, outputs.count));
	Outputs sameBuffer = {};
	auto suballocations = image;
	// Both GPU targets now occupy different subranges in BO 62.
	suballocations.resources[1].sourceGpu = 0x891900;
	Outputs::Expected suballocExpected[] = {
		{Snapshot::kRenderTarget, 62, 0x891900, sceneBytes}, expected[1]};
	assert(sameBuffer.Capture(vm, lease, suballocations, suballocExpected, 2));
	auto overlapping = suballocations;
	overlapping.resources[1].sourceGpu = 0x890040;
	Outputs::Expected overlapExpected[] = {
		{Snapshot::kRenderTarget, 62, 0x890040, sceneBytes}, expected[1]};
	Outputs rejected = {};
	assert(!rejected.Capture(vm, lease, overlapping, overlapExpected, 2) && rejected.count == 0);
	assert(vm.BeginRootPublication(lease) && vm.ConfirmRootPublished(lease));
	++outputs.outputs[1].handle;
	assert(!vm.WriteClientOutputsForCompletion(lease, outputs.outputs, outputs.count));
	--outputs.outputs[1].handle;
	assert(backend.backingPages[0][32] == 0 && backend.backingPages[1][16] == 0);
	assert(vm.WriteClientOutputsForCompletion(lease, outputs.outputs, outputs.count));
	assert(memcmp(backend.backingPages[0] + 32, owner + 4096, sceneBytes) == 0);
	assert(memcmp(backend.backingPages[1] + 16, owner + 8192, 4096 - 16) == 0);
	assert(memcmp(backend.backingPages[2], owner + 8192 + 4096 - 16,
		presentBytes - (4096 - 16)) == 0);
	assert(backend.backingPages[0][31] == 0 && backend.backingPages[0][32 + sceneBytes] == 0);
	assert(backend.backingPages[1][15] == 0 && backend.backingPages[2][presentBytes - (4096 - 16)] == 0);
	memset(backend.backingPages[1], 0, sizeof(backend.backingPages[1]));
	memset(backend.backingPages[2], 0, sizeof(backend.backingPages[2]));
	auto savedOutput = sameBuffer.outputs[0];
	sameBuffer.outputs[0].gpuAddress = 0x890040;
	assert(!vm.WriteClientOutputsForCompletion(lease, sameBuffer.outputs, sameBuffer.count));
	assert(backend.backingPages[1][16] == 0 && backend.backingPages[1][64] == 0);
	sameBuffer.outputs[0] = savedOutput;
	assert(vm.WriteClientOutputsForCompletion(lease, sameBuffer.outputs, sameBuffer.count));
	assert(memcmp(backend.backingPages[2] + 0x900, owner + 4096, sceneBytes) == 0);
	assert(memcmp(backend.backingPages[1] + 16, owner + 8192, 4096 - 16) == 0);
	assert(memcmp(backend.backingPages[2], owner + 8192 + 4096 - 16,
		presentBytes - (4096 - 16)) == 0);
	assert(vm.ConfirmRootRetired(lease));
	assert(!vm.WriteClientOutputsForCompletion(lease, outputs.outputs, outputs.count));
	assert(vm.ReleaseRoot(lease, true) && vm.Unbind(61, true) && vm.Unbind(62, true) && vm.Release());
}


static void
TestDepthAttachmentPrivateImageAndCompletion()
{
	using Depth = IntelN100Gen12DepthAttachment;
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	using Vm = IntelN100ClientVm;
	FakeVmBackend backend;
	Vm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	const size_t bytes = Depth::kBaseAlignment;
	const uint64_t allocation = 0xe00000;
	const uint64_t client = allocation + bytes;
	const uint64_t readOnly = allocation + 2 * bytes;
	assert(vm.Bind(75, backend.backingPages[0], allocation, 2 * bytes, 3, true));
	assert(vm.Bind(76, backend.backingPages[50], readOnly, bytes, 3, false));
	memset(backend.backingPages[16], 0x27, bytes);
	uint64_t root = 0, lease = 0;
	assert(vm.AcquireRoot(root, lease));

	uint32_t setup[] = {
		0x78050006, 0x310001ff, (uint32_t)client, 0, 0x00fe00fe, 4, 0x84000000, 32,
		0x78060006, 0xe0000000, 0, 0, 0, 4, 0, 0,
		0x78070003, 0x08000000, 0, 0, 0,
		0x78040001, 0, 0
	};
	Depth::Attachment depth;
	assert(Depth::DecodeSetup(setup, Depth::kSetupDwords, depth));
	assert(depth.base == client && depth.bytes == bytes);
	Vm::ClientRange resolved = {};
	assert(vm.ResolveClientRangeForSnapshot(lease, client, bytes, true, resolved));
	depth.owner = {resolved.handle, true, resolved.allocationBase,
		resolved.allocationBytes, resolved.requestedAddress, resolved.requestedBytes,
		resolved.offset};
	assert(depth.owner.offset == bytes);

	Vm::OwnerImageSegment segments[2] = {};
	segments[0].logicalBytes = sizeof(setup);
	segments[0].mappingBytes = 4096;
	segments[0].command = true;
	segments[1].logicalBytes = bytes;
	segments[1].mappingBytes = bytes;
	segments[1].imageOffset = 4096;
	segments[1].gpuWrites = true;
	uint64_t imageBase = 0;
	void* ownerCpu = backend.backingPages[32];
	assert(vm.BindKernelOwnedImageForLease(lease, ownerCpu, 4096 + bytes,
		4096 + bytes, segments, 2, 3, imageBase, Depth::kBaseAlignment, 4096)
		== Vm::OwnerImageBindSuccess);
	assert(!Depth::StagePixels(vm, lease + 1, depth, segments[1]));
	assert(!Depth::StagePixels(vm, lease, depth, segments[0]));
	auto wrong = depth;
	wrong.owner.handle = 76;
	assert(!Depth::StagePixels(vm, lease, wrong, segments[1]));
	wrong.base = readOnly;
	wrong.owner = {76, true, readOnly, bytes, readOnly, bytes, 0};
	assert(!Depth::StagePixels(vm, lease, wrong, segments[1]));
	auto bogus = segments[1];
	bogus.cpuAddress = backend.backingPages[16];
	assert(!Depth::StagePixels(vm, lease, depth, bogus));
	assert(Depth::StagePixels(vm, lease, depth, segments[1]));
	assert(memcmp(segments[1].cpuAddress, backend.backingPages[16], bytes) == 0);
	auto* staged = static_cast<uint32_t*>(segments[0].cpuAddress);
	memcpy(staged, setup, sizeof(setup));
	assert(Depth::Relocate(staged, Depth::kSetupDwords, depth,
		segments[1].gpuAddress, segments[1].logicalBytes));
	assert(setup[2] == client && staged[2] != setup[2]);
	assert(vm.KernelOwnedImageMatches(ownerCpu, imageBase, 4096 + bytes,
		4096 + bytes, segments, 2));

	Snapshot::OwnerImage image = {};
	image.cpuBase = ownerCpu;
	image.gpuBase = imageBase;
	image.imageMappingBytes = 4096 + bytes;
	image.commandMappingBytes = 4096;
	image.lifetimeToken = lease;
	image.resourceCount = 1;
	image.resources[0] = {segments[1].cpuAddress, segments[1].gpuAddress,
		bytes, bytes, true, Snapshot::kDepthAttachment, client, bytes, {}, {}, 0};
	IntelN100Gen12CompletionOutputs outputs = {};
	const IntelN100Gen12CompletionOutputs::Expected expected = {
		Snapshot::kDepthAttachment, 75, client, bytes
	};
	assert(outputs.Capture(vm, lease, image, &expected, 1));
	assert(!vm.WriteClientOutputsForCompletion(lease, outputs.outputs, outputs.count));
	memset(segments[1].cpuAddress, 0x83, bytes);
	assert(backend.backingPages[16][0] == 0x27);
	assert(vm.BeginRootPublication(lease) && vm.ConfirmRootPublished(lease));
	assert(!Depth::StagePixels(vm, lease, depth, segments[1]));
	assert(vm.WriteClientOutputsForCompletion(lease, outputs.outputs, outputs.count));
	assert(memcmp(segments[1].cpuAddress, backend.backingPages[16], bytes) == 0);
	assert(backend.backingPages[15][4095] == 0);
	assert(vm.ConfirmRootRetired(lease));
	assert(vm.ReleaseRoot(lease, true));
	assert(vm.Unbind(segments[1].handle, true) && vm.Unbind(segments[0].handle, false));
	assert(vm.Unbind(75, true) && vm.Unbind(76, false) && vm.Release());
	assert(backend.PinnedCount() == 0);
}


static void
TestGeometryAdmissionSnapshotsIndicesAndRequiresOwnedRanges()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	const uint64_t indexAddress = UINT64_C(0x200000);
	const uint64_t vertexAddress = UINT64_C(0x300000);
	assert(vm.Bind(51, &backend.backingPages[0][0], indexAddress, 4096, 3,
		true));
	assert(vm.Bind(52, &backend.backingPages[1][0], vertexAddress, 4096, 3,
		true));
	const uint64_t kernelAddress = UINT64_C(0x400000);
	assert(vm.BindKernelOwned(53, &backend.backingPages[2][0], kernelAddress,
		4096, 3, true));
	const uint64_t scratchAddress = UINT64_C(0x500000);
	assert(vm.BindKernelOwned(54, &backend.backingPages[3][0], scratchAddress,
		4096, 3, true));
	const uint8_t indexData[] = {0, 0, 2, 0, 1, 0};
	memcpy(backend.backingPages[0], indexData, sizeof(indexData));

	uint64_t root = 0;
	uint64_t lease = 0;
	assert(vm.AcquireRoot(root, lease));
	const IntelN100Gen12Geometry::Draw draw = {true, 0, 0, 0, 3, 0};
	const IntelN100Gen12Geometry::IndexBuffer indexBuffer = {
		indexAddress, 4096, 2
	};
	const IntelN100Gen12Geometry::VertexBuffer vertexBuffers[] = {
		{0, vertexAddress, 4096, 16}
	};
	const IntelN100Gen12Geometry::VertexElement elements[] = {
		{0, 0, 8, 4},
		{0, 8, 4, 4}
	};
	uint8_t* snapshot = &backend.backingPages[3][0];
	IntelN100Gen12Geometry::Plan plan = {};
	assert(vm.AnalyzeGen12Geometry(lease, draw,
		&indexBuffer, snapshot, scratchAddress, sizeof(backend.backingPages[3]),
		vertexBuffers, 1, elements, 2, plan)
		== IntelN100Gen12Geometry::Success);
	assert(memcmp(snapshot, indexData, sizeof(indexData)) == 0);
	assert(plan.vertexRangeCount == 1 && plan.vertexRanges[0].gpuAddress
		== vertexAddress && plan.vertexRanges[0].byteSize == 44);
	assert(plan.ownerIndexGpuAddress == scratchAddress
		&& plan.indexByteSize == sizeof(indexData));
	assert(vm.AnalyzeGen12Geometry(lease, draw,
		&indexBuffer, snapshot, scratchAddress, sizeof(indexData) - 1,
		vertexBuffers, 1, elements, 2, plan)
		== IntelN100Gen12Geometry::InsufficientScratch);
	assert(plan.vertexRangeCount == 0 && plan.indexByteSize == 0);
	assert(vm.AnalyzeGen12Geometry(lease, draw,
		&indexBuffer, snapshot, scratchAddress + 1,
		sizeof(backend.backingPages[3]), vertexBuffers, 1, elements, 2, plan)
		== IntelN100Gen12Geometry::InvalidAddress);
	assert(plan.vertexRangeCount == 0);

	memset(backend.backingPages[0], 0, sizeof(indexData));
	assert(memcmp(snapshot, indexData, sizeof(indexData)) == 0);
	assert(vm.AnalyzeGen12Geometry(lease, draw,
		&indexBuffer, &backend.backingPages[4][0], scratchAddress,
		sizeof(backend.backingPages[4]), vertexBuffers, 1, elements, 2, plan)
		== IntelN100Gen12Geometry::UnmappedResource);
	assert(plan.vertexRangeCount == 0);

	IntelN100Gen12Geometry::VertexBuffer unownedBuffers[] = {
		{0, UINT64_C(0x500000), 4096, 16}
	};
	assert(vm.AnalyzeGen12Geometry(lease, draw,
		&indexBuffer, snapshot, scratchAddress,
		sizeof(backend.backingPages[3]), unownedBuffers, 1, elements, 2, plan)
		== IntelN100Gen12Geometry::UnmappedResource);
	assert(plan.vertexRangeCount == 0);
	IntelN100Gen12Geometry::VertexBuffer kernelOwnedBuffers[] = {
		{0, kernelAddress, 4096, 16}
	};
	assert(vm.AnalyzeGen12Geometry(lease, draw, &indexBuffer, snapshot,
		scratchAddress,
		sizeof(backend.backingPages[3]), kernelOwnedBuffers, 1, elements, 2,
		plan) == IntelN100Gen12Geometry::UnmappedResource);
	assert(plan.vertexRangeCount == 0);
	assert(vm.AnalyzeGen12Geometry(0, draw, &indexBuffer,
		snapshot, scratchAddress, sizeof(backend.backingPages[3]), vertexBuffers,
		1, elements, 2, plan)
		== IntelN100Gen12Geometry::NoActiveLease);
	assert(vm.BeginRootPublication(lease));
	assert(vm.ConfirmRootPublished(lease));
	assert(vm.ConfirmRootRetired(lease));
	assert(vm.AnalyzeGen12Geometry(lease, draw,
		&indexBuffer, snapshot, scratchAddress, sizeof(backend.backingPages[3]),
		vertexBuffers, 1, elements, 2, plan)
		== IntelN100Gen12Geometry::NoActiveLease);

	assert(vm.ReleaseRoot(lease, true));
	assert(vm.Unbind(51, false));
	assert(vm.Unbind(52, false));
	assert(vm.Unbind(53, false));
	assert(vm.Unbind(54, false));
	assert(vm.Release());
}


static void
TestFailedPinRollbackRetainsBindingForRetry()
{
	FakeVmBackend backend;
	backend.failPinAt = 2;
	backend.failUnpinAt = 1;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	assert(!vm.Bind(21, &backend.backingPages[0][0], 0x800000, 2 * 4096, 3,
		true));
	assert(backend.PinnedCount() == 1);
	assert(vm.Unbind(21, false));
	assert(backend.PinnedCount() == 0);
	assert(vm.Release());
}


static void
TestRejectedPhysicalPageTracksFailedRollback()
{
	FakeVmBackend backend;
	backend.deniedPhysical = UINT64_C(0x40001000);
	backend.failUnpinAt = 1;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	assert(!vm.Bind(25, &backend.backingPages[0][0], 0x800000,
		2 * 4096, 3, true));
	assert(vm.HasBinding(25));
	assert(backend.PinnedCount() == 1);
	assert(vm.Unbind(25, false));
	assert(backend.PinnedCount() == 0);
	assert(vm.Release());
}


static void
TestPageTableAllocationFailureDoesNotLeavePinsOrMappings()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	backend.failTableAt = backend.tableAllocationAttempts + 2;
	const uint64_t address = UINT64_C(1) << 39;
	assert(!vm.Bind(31, &backend.backingPages[0][0], address, 4096, 3, true));
	uint64_t physical = 0;
	bool writable = false;
	assert(!vm.Translate(address, physical, writable));
	assert(backend.PinnedCount() == 0);
	assert(vm.CurrentState() == IntelN100ClientVm::Ready);
	backend.failTableAt = 0;
	assert(vm.Release());
	assert(backend.tableAllocations == backend.tableFrees);
}


static void
TestRejectsInvalidGpuRangesBeforePinning()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	assert(!vm.Bind(41, &backend.backingPages[0][0], UINT64_C(1) << 48,
		4096, 3, true));
	assert(!vm.Bind(42, &backend.backingPages[0][0], 0x800001, 4096, 3, true));
	assert(backend.pinCalls == 0 && backend.PinnedCount() == 0);
	assert(vm.Release());
}


static void
TestReplacementArenaRejectsTicketsIssuedByPreviousArena()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	const uint64_t gpu = UINT64_C(0x2000000);
	const IntelN100SubmissionArena::SlotConfig slot = {
		201, gpu, backend.backingPages[1], 4096};
	assert(vm.BindKernelOwned(slot.bindingHandle, slot.cpuAddress, gpu,
		slot.capacity, 3, false));
	uint64_t staleTicket = 0;
	{
		IntelN100SubmissionArena previous;
		assert(previous.Initialize(vm, &slot, 1));
		assert(previous.Acquire(staleTicket));
		assert(previous.Cancel(staleTicket));
		assert(previous.Uninitialize());
	}

	IntelN100SubmissionArena replacement;
	assert(replacement.Initialize(vm, &slot, 1));
	uint64_t currentTicket = 0;
	assert(replacement.Acquire(currentTicket));
	assert(!replacement.Cancel(staleTicket));
	assert(replacement.StateFor(staleTicket) == IntelN100SubmissionArena::Free);
	assert(replacement.StateFor(currentTicket) == IntelN100SubmissionArena::Acquired);
	assert(replacement.OutstandingCount() == 1 && replacement.FreeSlotCount() == 0);
	assert(replacement.Cancel(currentTicket));
	assert(replacement.Uninitialize());
	assert(vm.Unbind(slot.bindingHandle, false));
	assert(vm.Release());
}


static void
TestSubmissionArenaReportsIndexScratchPoolExhaustion()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	const uint64_t sourceAddress = UINT64_C(0x1000000);
	const uint64_t commandAddress = UINT64_C(0x2000000);
	const uint64_t scratchAddress = UINT64_C(0x3000000);
	assert(vm.Bind(101, &backend.backingPages[0][0], sourceAddress, 4096, 3,
		true));
	assert(vm.BindKernelOwned(201, &backend.backingPages[1][0],
		commandAddress, 4096, 3, false));
	assert(vm.BindKernelOwned(202, &backend.backingPages[2][0],
		commandAddress + 4096, 4096, 3, false));
	assert(vm.BindKernelOwned(203, &backend.backingPages[3][0],
		commandAddress + 8192, 4096, 3, false));
	assert(vm.BindKernelOwned(204, &backend.backingPages[4][0],
		scratchAddress, 4096, 3, false));

	IntelN100SubmissionArena::SlotConfig commandSlots[] = {
		{201, commandAddress, &backend.backingPages[1][0], 4096},
		{202, commandAddress + 4096, &backend.backingPages[2][0], 4096},
		{203, commandAddress + 8192, &backend.backingPages[3][0], 4096}
	};
	IntelN100SubmissionArena::IndexScratchConfig scratchSlots[] = {
		{204, scratchAddress, &backend.backingPages[4][0], 4096}
	};
	IntelN100SubmissionArena arena;
	assert(arena.Initialize(vm, commandSlots, 3, scratchSlots, 1));
	const uint32_t terminalBatch[] = {0x05000000};
	memcpy(&backend.backingPages[0][0], terminalBatch,
		sizeof(terminalBatch));
	const uint16_t indices[] = {0, 1};
	memcpy(&backend.backingPages[0][512], indices, sizeof(indices));
	const IntelN100Gen12Geometry::Draw draw = {true, 0, 0, 0, 2, 0};
	const IntelN100Gen12Geometry::IndexBuffer indexBuffer = {
		sourceAddress + 512, 64, 2
	};
	const IntelN100Gen12Geometry::VertexBuffer vertexBuffers[] = {
		{0, sourceAddress + 1024, 128, 4}
	};
	const IntelN100Gen12Geometry::VertexElement vertexElements[] = {
		{0, 0, 4, 4}
	};
	uint64_t root = 0;
	uint64_t lease = 0;
	assert(vm.AcquireRoot(root, lease));
	uint64_t firstTicket = 0;
	uint64_t secondTicket = 0;
	assert(arena.Acquire(firstTicket));
	assert(arena.Acquire(secondTicket));
	assert(arena.Snapshot(firstTicket, lease, sourceAddress,
		sizeof(terminalBatch)));
	assert(arena.Snapshot(secondTicket, lease, sourceAddress,
		sizeof(terminalBatch)));
	IntelN100Gen12Geometry::Plan firstPlan = {};
	assert(arena.AnalyzeGeometry(firstTicket, draw, &indexBuffer,
		vertexBuffers, 1, vertexElements, 1, firstPlan)
		== IntelN100Gen12Geometry::Success);
	assert(arena.FreeIndexScratchCount() == 0);
	assert(arena.ValidateAndMark(firstTicket));
	uint64_t firstGpuAddress = 0;
	assert(arena.Submit(firstTicket, lease, firstGpuAddress));

	IntelN100Gen12Geometry::Plan blockedPlan = {};
	assert(arena.AnalyzeGeometry(secondTicket, draw, &indexBuffer,
		vertexBuffers, 1, vertexElements, 1, blockedPlan)
		== IntelN100Gen12Geometry::InsufficientScratch);
	assert(blockedPlan.ownerIndexGpuAddress == 0
		&& blockedPlan.indexByteSize == 0
		&& blockedPlan.vertexRangeCount == 0);
	assert(arena.FreeSlotCount() == 1 && arena.FreeIndexScratchCount() == 0);
	assert(!arena.GetGeometryPlan(secondTicket, blockedPlan));

	assert(arena.Retire(firstTicket, lease, true));
	assert(arena.FreeIndexScratchCount() == 1);
	IntelN100Gen12Geometry::Plan secondPlan = {};
	assert(arena.AnalyzeGeometry(secondTicket, draw, &indexBuffer,
		vertexBuffers, 1, vertexElements, 1, secondPlan)
		== IntelN100Gen12Geometry::Success);
	assert(secondPlan.ownerIndexGpuAddress == scratchAddress);
	assert(arena.Cancel(secondTicket));
	assert(arena.FreeSlotCount() == 3 && arena.FreeIndexScratchCount() == 1);
	assert(vm.ReleaseRoot(lease, true));
	assert(arena.Uninitialize());
	assert(vm.Unbind(101, true));
	assert(vm.Unbind(201, false));
	assert(vm.Unbind(202, false));
	assert(vm.Unbind(203, false));
	assert(vm.Unbind(204, false));
	assert(vm.Release());
}


static void
TestSubmissionArenaSnapshotsIntoImmutableKernelSlots()
{
	const uint32_t firstCommand[] = {0x00000001, 0x05000000};
	const uint32_t secondCommand[] = {0x05000000};
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	const uint64_t sourceAddress = UINT64_C(0x1000000);
	const uint64_t firstSlotAddress = UINT64_C(0x2000000);
	const uint64_t secondSlotAddress = firstSlotAddress + 4096;
	const uint64_t thirdSlotAddress = secondSlotAddress + 4096;
	const uint64_t firstIndexScratchAddress = UINT64_C(0x3000000);
	const uint64_t secondIndexScratchAddress = firstIndexScratchAddress + 4096;
	const uint64_t oversizedScratchAddress = UINT64_C(0x4000000);
	const size_t oversizedScratchCapacity =
		IntelN100Gen12Geometry::kMaxIndexSnapshotBytes + 4096;
	assert(vm.Bind(101, &backend.backingPages[0][0], sourceAddress, 4096, 3,
		true));
	assert(vm.BindKernelOwned(201, &backend.backingPages[1][0],
		firstSlotAddress, 4096, 3, false));
	assert(vm.BindKernelOwned(202, &backend.backingPages[2][0],
		secondSlotAddress, 4096, 3, false));
	assert(vm.BindKernelOwned(203, &backend.backingPages[3][0],
		firstIndexScratchAddress, 8192, 3, false));
	assert(vm.BindKernelOwned(205, &backend.backingPages[5][0],
		oversizedScratchAddress, oversizedScratchCapacity, 3, false));
	assert(vm.BindKernelOwned(206, &backend.backingPages[70][0],
		thirdSlotAddress, 4096, 3, false));
	assert(vm.BindingMatches(201, &backend.backingPages[1][0],
		firstSlotAddress, 4096, true));
	assert(!vm.BindingMatches(101, &backend.backingPages[0][0],
		sourceAddress, 4096, true));
	assert(!vm.BindingMatches(201, &backend.backingPages[2][0],
		firstSlotAddress, 4096, true));

	IntelN100SubmissionArena::SlotConfig slots[] = {
		{201, firstSlotAddress, &backend.backingPages[1][0], 4096},
		{202, secondSlotAddress, &backend.backingPages[2][0], 4096}
	};
	IntelN100SubmissionArena::IndexScratchConfig indexScratchSlots[] = {
		{203, firstIndexScratchAddress, &backend.backingPages[3][0], 4096},
		{203, secondIndexScratchAddress, &backend.backingPages[4][0], 4096}
	};
	IntelN100SubmissionArena arena;
	IntelN100SubmissionArena::SlotConfig userSlot = {
		101, sourceAddress, &backend.backingPages[0][0], 4096
	};
	assert(!arena.Initialize(vm, &userSlot, 1));
	IntelN100SubmissionArena::SlotConfig mismatchedSlot = {
		201, firstSlotAddress + 4096, &backend.backingPages[1][0], 4096
	};
	assert(!arena.Initialize(vm, &mismatchedSlot, 1));
	IntelN100SubmissionArena::IndexScratchConfig userScratch = {
		101, sourceAddress, &backend.backingPages[0][0], 4096
	};
	assert(!arena.Initialize(vm, slots, 2, &userScratch, 1));
	IntelN100SubmissionArena::IndexScratchConfig overlappingScratch = {
		201, firstSlotAddress, &backend.backingPages[1][0], 4096
	};
	assert(!arena.Initialize(vm, slots, 2, &overlappingScratch, 1));
	IntelN100SubmissionArena::IndexScratchConfig oversizedScratch = {
		205, oversizedScratchAddress, &backend.backingPages[5][0],
		oversizedScratchCapacity
	};
	assert(!arena.Initialize(vm, slots, 2, &oversizedScratch, 1));
	IntelN100SubmissionArena::IndexScratchConfig maximumScratch = {
		205, oversizedScratchAddress, &backend.backingPages[5][0],
		IntelN100Gen12Geometry::kMaxIndexSnapshotBytes
	};
	IntelN100SubmissionArena maximumScratchArena;
	assert(maximumScratchArena.Initialize(vm, slots, 2, &maximumScratch, 1));
	assert(maximumScratchArena.FreeIndexScratchCount() == 1);
	assert(maximumScratchArena.Uninitialize());
	assert(arena.Initialize(vm, slots, 2, indexScratchSlots, 2));
	IntelN100SubmissionArena secondArena;
	IntelN100SubmissionArena::SlotConfig disjointSlot = {
		206, thirdSlotAddress, &backend.backingPages[70][0], 4096
	};
	// An independent arena must not claim the same VM scratch range, even if
	// its command slot is disjoint from the first arena's slots.
	assert(!secondArena.Initialize(vm, &disjointSlot, 1,
		&indexScratchSlots[0], 1));
	// The arena keeps its own copy; caller storage may be reused after setup.
	slots[0].cpuAddress = &backend.backingPages[3][0];
	assert(arena.FreeSlotCount() == 2);
	assert(arena.FreeIndexScratchCount() == 2);
	assert(vm.Unbind(201, false));
	uint64_t staleRoot = 0, staleLease = 0, staleTicket = 0;
	assert(vm.AcquireRoot(staleRoot, staleLease));
	assert(arena.Acquire(staleTicket));
	assert(!arena.Snapshot(staleTicket, staleLease, sourceAddress, 13));
	assert(arena.Cancel(staleTicket));
	assert(vm.ReleaseRoot(staleLease, true));
	assert(vm.BindKernelOwned(201, &backend.backingPages[1][0],
		firstSlotAddress, 4096, 3, false));

	uint64_t rootA = 0, leaseA = 0, rootB = 0, leaseB = 0;
	assert(vm.AcquireRoot(rootA, leaseA));
	assert(vm.AcquireRoot(rootB, leaseB));
	assert(rootA == rootB && leaseA != leaseB);

	memcpy(&backend.backingPages[0][0], firstCommand, sizeof(firstCommand));
	uint64_t firstTicket = 0;
	assert(arena.Acquire(firstTicket));
	assert(!arena.Snapshot(firstTicket, leaseB + UINT64_C(100),
		sourceAddress, sizeof(firstCommand)));
	assert(arena.Snapshot(firstTicket, leaseA, sourceAddress,
		sizeof(firstCommand)));
	const uint8_t firstIndexData[] = {0, 0, 1, 0};
	const uint8_t secondIndexData[] = {0, 0, 2, 0};
	memcpy(&backend.backingPages[0][512], firstIndexData,
		sizeof(firstIndexData));
	const IntelN100Gen12Geometry::Draw indexedDraw = {
		true, 0, 0, 0, 2, 0
	};
	const IntelN100Gen12Geometry::IndexBuffer indexBuffer = {
		sourceAddress + 512, 256, 2
	};
	const IntelN100Gen12Geometry::VertexBuffer vertexBuffers[] = {
		{0, sourceAddress + 1024, 128, 4}
	};
	const IntelN100Gen12Geometry::VertexElement vertexElements[] = {
		{0, 0, 4, 4}
	};
	IntelN100Gen12Geometry::Plan firstGeometryPlan = {};
	assert(arena.AnalyzeGeometry(firstTicket, indexedDraw, &indexBuffer,
		vertexBuffers, 1, vertexElements, 1, firstGeometryPlan)
		== IntelN100Gen12Geometry::Success);
	assert(firstGeometryPlan.ownerIndexGpuAddress
		== firstIndexScratchAddress);
	assert(arena.FreeIndexScratchCount() == 1);
	IntelN100Gen12Geometry::Plan storedGeometryPlan = {};
	assert(arena.GetGeometryPlan(firstTicket, storedGeometryPlan));
	assert(storedGeometryPlan.ownerIndexGpuAddress
		== firstGeometryPlan.ownerIndexGpuAddress);
	uint8_t immutableFirstIndexData[sizeof(firstIndexData)];
	memcpy(immutableFirstIndexData, &backend.backingPages[3][0],
		sizeof(immutableFirstIndexData));
	memcpy(&backend.backingPages[0][512], secondIndexData,
		sizeof(secondIndexData));
	IntelN100Gen12Geometry::Plan duplicateGeometryPlan = {};
	assert(arena.AnalyzeGeometry(firstTicket, indexedDraw, &indexBuffer,
		vertexBuffers, 1, vertexElements, 1, duplicateGeometryPlan)
		== IntelN100Gen12Geometry::InvalidArgument);
	assert(memcmp(&backend.backingPages[3][0], immutableFirstIndexData,
		sizeof(immutableFirstIndexData)) == 0);
	const void* snapshot = NULL;
	size_t snapshotSize = 0;
	IntelN100ClientVm::ClientRange selected = {};
	assert(vm.ResolveClientBufferRangeForSnapshot(leaseA, 101, 0, sizeof(firstCommand), false, selected));
	auto rejectsSnapshot = [&](const IntelN100ClientVm& owner, uint64_t lease,
		uint64_t ticket, const IntelN100ClientVm::ClientRange& range) {
		snapshot = firstCommand;
		snapshotSize = 1;
		assert(!arena.GetSnapshot(owner, lease, ticket, range, &snapshot, &snapshotSize));
		assert(snapshot == NULL && snapshotSize == 0);
	};
	IntelN100ClientVm otherOwner;
	rejectsSnapshot(otherOwner, leaseA, firstTicket, selected);
	rejectsSnapshot(vm, leaseB, firstTicket, selected);
	rejectsSnapshot(vm, leaseA, staleTicket, selected);
	auto wrong = selected;
	++wrong.handle;
	rejectsSnapshot(vm, leaseA, firstTicket, wrong);
	wrong = selected;
	++wrong.offset;
	rejectsSnapshot(vm, leaseA, firstTicket, wrong);
	wrong = selected;
	--wrong.requestedBytes;
	rejectsSnapshot(vm, leaseA, firstTicket, wrong);
	assert(arena.GetSnapshot(vm, leaseA, firstTicket, selected, &snapshot, &snapshotSize));
	assert(snapshotSize == sizeof(firstCommand)
		&& memcmp(snapshot, firstCommand, sizeof(firstCommand)) == 0);
	memset(&backend.backingPages[0][0], 'x', sizeof(firstCommand));
	assert(memcmp(snapshot, firstCommand, sizeof(firstCommand)) == 0);
	uint32_t* privateSnapshot = (uint32_t*)snapshot;
	privateSnapshot[0] = 0x11000001; // MI_LOAD_REGISTER_IMM is not allowed.
	assert(!arena.ValidateAndMark(firstTicket));
	assert(arena.StateFor(firstTicket) == IntelN100SubmissionArena::Staged);
	uint64_t prematureGpuAddress = 0;
	assert(!arena.Submit(firstTicket, leaseA, prematureGpuAddress));
	assert(prematureGpuAddress == 0);
	memcpy(privateSnapshot, firstCommand, sizeof(firstCommand));
	assert(arena.ValidateAndMark(firstTicket));
	uint64_t firstGpuAddress = 0;
	assert(!arena.Submit(firstTicket, leaseB, firstGpuAddress));
	assert(arena.Submit(firstTicket, leaseA, firstGpuAddress));
	assert(firstGpuAddress == firstSlotAddress);

	memcpy(&backend.backingPages[0][64], secondCommand, sizeof(secondCommand));
	uint64_t secondTicket = 0;
	assert(arena.Acquire(secondTicket));
	assert(arena.Snapshot(secondTicket, leaseB, sourceAddress + 64,
		sizeof(secondCommand)));
	IntelN100Gen12Geometry::Plan secondGeometryPlan = {};
	assert(arena.AnalyzeGeometry(secondTicket, indexedDraw, &indexBuffer,
		vertexBuffers, 1, vertexElements, 1, secondGeometryPlan)
		== IntelN100Gen12Geometry::Success);
	assert(secondGeometryPlan.ownerIndexGpuAddress
		== secondIndexScratchAddress);
	assert(arena.FreeIndexScratchCount() == 0);
	assert(memcmp(&backend.backingPages[3][0], immutableFirstIndexData,
		sizeof(immutableFirstIndexData)) == 0);
	assert(memcmp(&backend.backingPages[4][0], secondIndexData,
		sizeof(secondIndexData)) == 0);
	assert(arena.ValidateAndMark(secondTicket));
	uint64_t secondGpuAddress = 0;
	assert(arena.Submit(secondTicket, leaseB, secondGpuAddress));
	assert(secondGpuAddress == secondSlotAddress);
	assert(!arena.Retire(secondTicket, leaseA, true));
	assert(!arena.Retire(secondTicket, leaseB, false));
	assert(arena.FreeSlotCount() == 0);
	assert(arena.FreeIndexScratchCount() == 0);
	IntelN100Gen12Geometry::Plan retainedGeometryPlan = {};
	assert(arena.GetGeometryPlan(secondTicket, retainedGeometryPlan));
	assert(retainedGeometryPlan.ownerIndexGpuAddress
		== secondIndexScratchAddress);
	uint64_t unavailableTicket = 0;
	assert(!arena.Acquire(unavailableTicket));

	assert(arena.Retire(firstTicket, leaseA, true));
	assert(arena.FreeSlotCount() == 1);
	assert(arena.FreeIndexScratchCount() == 1);
	assert(!arena.GetGeometryPlan(firstTicket, storedGeometryPlan));
	uint64_t cancelTicket = 0;
	assert(arena.Acquire(cancelTicket));
	assert(arena.Snapshot(cancelTicket, leaseA, sourceAddress + 64,
		sizeof(secondCommand)));
	IntelN100Gen12Geometry::Plan canceledGeometryPlan = {};
	assert(arena.AnalyzeGeometry(cancelTicket, indexedDraw, &indexBuffer,
		vertexBuffers, 1, vertexElements, 1, canceledGeometryPlan)
		== IntelN100Gen12Geometry::Success);
	assert(arena.FreeIndexScratchCount() == 0);
	assert(arena.Cancel(cancelTicket));
	assert(arena.FreeIndexScratchCount() == 1);
	uint64_t reusedSlotTicket = 0;
	assert(arena.Acquire(reusedSlotTicket));
	assert(reusedSlotTicket != cancelTicket);
	assert(arena.StateFor(cancelTicket) == IntelN100SubmissionArena::Free);
	assert(!arena.Cancel(cancelTicket));
	assert(arena.StateFor(reusedSlotTicket)
		== IntelN100SubmissionArena::Acquired);
	assert(arena.Cancel(reusedSlotTicket));
	assert(vm.ReleaseRoot(leaseA, true));
	assert(arena.Retire(secondTicket, leaseB, true));
	assert(vm.ReleaseRoot(leaseB, true));
	assert(arena.FreeSlotCount() == 2);
	assert(arena.FreeIndexScratchCount() == 2);

	// A primary BBS chain is copied, checked against the supplied source order,
	// and rewritten to point only at the matching kernel-owned slot.
	const uint32_t firstChain[] = {
		0x18800101, uint32_t(sourceAddress + 256), 0, 0
	};
	const uint32_t lastChain[] = {0x05000000};
	memcpy(&backend.backingPages[0][128], firstChain, sizeof(firstChain));
	memcpy(&backend.backingPages[0][256], lastChain, sizeof(lastChain));
	uint64_t chainRoot = 0, chainLease = 0;
	assert(vm.AcquireRoot(chainRoot, chainLease));
	uint64_t chainTickets[2] = {};
	assert(arena.Acquire(chainTickets[0]));
	assert(arena.Acquire(chainTickets[1]));
	IntelN100SubmissionArena::ChainEntry chain[] = {
		{chainTickets[0], sourceAddress + 128, sizeof(firstChain)},
		{chainTickets[1], sourceAddress + 256, sizeof(lastChain)}
	};
	IntelN100Gen12BatchValidator::Report chainReport = {};
	IntelN100SubmissionArena::ChainEntry invalidChain[] = {
		{chainTickets[0], sourceAddress + 129, sizeof(firstChain)},
		{chainTickets[1], sourceAddress + 256, sizeof(lastChain)}
	};
	assert(!arena.SnapshotChain(chainLease, invalidChain, 2, &chainReport));
	assert(chainReport.result == IntelN100Gen12BatchValidator::InvalidAddress
		&& chainReport.batchIndex == 0
		&& chainReport.gpuAddress == sourceAddress + 129);
	assert(arena.SnapshotChain(chainLease, chain, 2, &chainReport));
	assert(chainReport.result == IntelN100Gen12BatchValidator::Success
		&& chainReport.batchIndex == 1);
	const uint32_t* relocated = (const uint32_t*)&backend.backingPages[1][0];
	assert(relocated[0] == 0x18800101
		&& relocated[1] == uint32_t(secondSlotAddress)
		&& relocated[2] == uint32_t(secondSlotAddress >> 32));
	uint64_t wrongOrder[] = {chainTickets[1], chainTickets[0]};
	uint64_t chainAddresses[2] = {};
	assert(!arena.SubmitChain(wrongOrder, 2, chainLease, chainAddresses, 2));
	assert(arena.StateFor(chainTickets[0]) == IntelN100SubmissionArena::Validated);
	assert(arena.SubmitChain(chainTickets, 2, chainLease, chainAddresses, 2));
	assert(chainAddresses[0] == firstSlotAddress
		&& chainAddresses[1] == secondSlotAddress);
	assert(!arena.Retire(chainTickets[0], chainLease, true));
	assert(!arena.RetireChain(chainTickets, 2, chainLease, false));
	assert(arena.StateFor(chainTickets[0]) == IntelN100SubmissionArena::Retained
		&& arena.StateFor(chainTickets[1]) == IntelN100SubmissionArena::Retained);
	assert(arena.RetireChain(chainTickets, 2, chainLease, true));
	assert(vm.ReleaseRoot(chainLease, true));
	assert(arena.FreeSlotCount() == 2);

	uint64_t retiredRoot = 0, retiredLease = 0, retiredTicket = 0;
	assert(vm.AcquireRoot(retiredRoot, retiredLease));
	assert(arena.Acquire(retiredTicket));
	assert(arena.Snapshot(retiredTicket, retiredLease, sourceAddress + 256,
		sizeof(lastChain)));
	assert(arena.ValidateAndMark(retiredTicket));
	assert(vm.BeginRootPublication(retiredLease));
	assert(vm.ConfirmRootPublished(retiredLease));
	assert(vm.ConfirmRootRetired(retiredLease));
	uint64_t retiredGpuAddress = 0;
	assert(!arena.Submit(retiredTicket, retiredLease, retiredGpuAddress));
	assert(retiredGpuAddress == 0);
	assert(arena.Cancel(retiredTicket));
	assert(vm.ReleaseRoot(retiredLease, true));

	uint64_t invalidTicket = 0;
	assert(arena.Acquire(invalidTicket));
	assert(!arena.Uninitialize());
	assert(!arena.Snapshot(invalidTicket, 0, sourceAddress,
		sizeof(firstCommand)));
	assert(!arena.Snapshot(invalidTicket, leaseA, sourceAddress, 4097));
	assert(arena.Cancel(invalidTicket));
	assert(arena.Uninitialize());
	slots[0].cpuAddress = &backend.backingPages[1][0];
	{
		IntelN100SubmissionArena transientArena;
		assert(transientArena.Initialize(vm, slots, 2, indexScratchSlots, 2));
	}
	// Idle destruction releases the VM claim, allowing a different arena to
	// attach without sharing lifetime state.
	assert(secondArena.Initialize(vm, &disjointSlot, 1,
		&indexScratchSlots[0], 1));
	assert(secondArena.Uninitialize());
	assert(secondArena.Initialize(vm, &disjointSlot, 1,
		&indexScratchSlots[0], 1));
	assert(vm.Unbind(101, true));
	assert(vm.Unbind(201, false));
	assert(vm.Unbind(202, false));
	assert(vm.Unbind(203, false));
	assert(vm.Unbind(205, false));
	assert(vm.Unbind(206, false));
	// The arena retains its VM association even after configured mappings are
	// removed; the VM cannot be released until the arena detaches.
	assert(!vm.Release());
	assert(secondArena.Uninitialize());
	assert(vm.Release());
}


static size_t
AppendRenderState(uint32_t* words, uint64_t vertexAddress)
{
	size_t count = 0;
	words[count++] = UINT32_C(0x78080003);
	words[count++] = (UINT32_C(1) << 16) | (UINT32_C(1) << 14) | 16;
	words[count++] = (uint32_t)vertexAddress;
	words[count++] = (uint32_t)(vertexAddress >> 32);
	words[count++] = 128;
	words[count++] = UINT32_C(0x78090001);
	words[count++] = (UINT32_C(1) << 25) | (216U << 16);
	words[count++] = (UINT32_C(1) << 28) | (UINT32_C(2) << 24)
		| (UINT32_C(2) << 20) | (UINT32_C(2) << 16);
	words[count++] = UINT32_C(0x78490001);
	words[count++] = 0;
	words[count++] = 1;
	words[count++] = UINT32_C(0x784a0000);
	words[count++] = 0;
	words[count++] = UINT32_C(0x78560001);
	words[count++] = 0;
	words[count++] = 0;
	words[count++] = UINT32_C(0x784b0000);
	words[count++] = 4;
	return count;
}


static size_t
AppendIndexBuffer(uint32_t* words, uint64_t address, uint32_t byteSize)
{
	words[0] = UINT32_C(0x780a0003);
	words[1] = UINT32_C(1) | (UINT32_C(1) << 8)
		| (UINT32_C(1) << 11);
	words[2] = (uint32_t)address;
	words[3] = (uint32_t)(address >> 32);
	words[4] = byteSize;
	return 5;
}


static size_t
AppendIndexedPrimitive(uint32_t* words, uint32_t firstIndex,
	uint32_t indexCount)
{
	const uint32_t packet[] = {
		UINT32_C(0x7b000808), UINT32_C(1) << 8, indexCount, firstIndex,
		1, 0, 0, 0, 0, 0
	};
	memcpy(words, packet, sizeof(packet));
	return sizeof(packet) / sizeof(packet[0]);
}


static void
TestTwoPassArenaFreezesBothIndexSelections()
{
	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	const uint64_t commandGpu = UINT64_C(0xffffffea3000);
	const uint64_t indexGpu = UINT64_C(0x1400000);
	const uint64_t slotGpu = UINT64_C(0x2000000);
	const uint64_t scratchGpu = slotGpu + 4096;
	assert(vm.Bind(100, backend.backingPages[0], commandGpu, 4096, 3, true));
	assert(vm.Bind(101, backend.backingPages[1], indexGpu, 4096, 3, true));
	assert(vm.Bind(102, backend.backingPages[8], UINT64_C(0xffffffea5000),
		11 * 4096, 3, true));
	assert(vm.BindKernelOwned(200, backend.backingPages[2], slotGpu, 4096, 3, false));
	assert(vm.BindKernelOwned(201, backend.backingPages[3], scratchGpu, 4096, 3, false));
	IntelN100SubmissionArena::SlotConfig slot = {200, slotGpu, backend.backingPages[2], 4096};
	IntelN100SubmissionArena::IndexScratchConfig scratch = {201, scratchGpu, backend.backingPages[3], 4096};
	IntelN100SubmissionArena arena;
	assert(arena.Initialize(vm, &slot, 1, &scratch, 1));

	const uint16_t indices[] = {0, 1, 2, 2, 1, 0};
	memcpy(backend.backingPages[1], indices, sizeof(indices));
	uint32_t* command = (uint32_t*)(backend.backingPages[0] + 64);
	size_t words = 0;
	size_t secondFirstIndex = 0;
	for (size_t i = 0; i < kN100Rm001R8TwoPassBatchDwords; ++i) {
		// Replace the two triangle primitives with indexed triangle primitives.
		if (i == 494 || i == 930) {
			words += AppendIndexBuffer(command + words, indexGpu, sizeof(indices));
			if (i == 930)
				secondFirstIndex = words + 3;
			words += AppendIndexedPrimitive(command + words, i == 494 ? 0 : 3, 3);
			i += 9;
		} else
			command[words++] = kN100Rm001R8TwoPassBatch[i];
	}
	uint64_t root, lease, ticket;
	assert(vm.AcquireRoot(root, lease) && arena.Acquire(ticket));
	IntelN100ClientVm::ClientRange selected = {};
	assert(vm.ResolveClientBufferRangeForSnapshot(lease, 100, 64,
		words * sizeof(uint32_t), false, selected));
	assert(arena.Snapshot(ticket, lease, selected.requestedAddress, selected.requestedBytes));
	memset(command, 0, selected.requestedBytes);
	IntelN100SubmissionArena::ChainEntry entry = {ticket, selected.requestedAddress, selected.requestedBytes};
	Analyzer::Workspace workspace = {};
	Analyzer::Analysis analysis = {};
	Analyzer::StagedDrawAnalysis staged = {};
	Analyzer::Report report = {};
	assert(arena.AnalyzeRenderStream(lease, &entry, 1, workspace, analysis, &report,
		Analyzer::RenderStageState::kBtpAlignment32Byte, UINT64_C(0xfffffffb0000),
		&staged, false, true) == Analyzer::Success);
	assert(staged.count == 4 && staged.operations[1].indexed && staged.operations[3].indexed);
	assert(arena.FreeIndexScratchCount() == 0);
	memset(backend.backingPages[1], 0xff, sizeof(indices));
	uint16_t copied[3] = {};
	for (unsigned pass = 0; pass < 2; ++pass) {
		assert(arena.CopyRenderResource(vm, lease, ticket, indexGpu + pass * sizeof(copied),
			sizeof(copied), copied, true));
		assert(memcmp(copied, indices + pass * 3, sizeof(copied)) == 0);
	}
	assert(!arena.CopyRenderResource(vm, lease, ticket, indexGpu + 2,
		sizeof(copied), copied, true));
	const void* frozen = NULL;
	size_t frozenBytes = 0;
	assert(arena.GetSnapshot(vm, lease, ticket, selected, &frozen, &frozenBytes));
	assert(frozenBytes == selected.requestedBytes);
	memcpy(command, frozen, frozenBytes);
	assert(arena.Cancel(ticket) && arena.FreeIndexScratchCount() == 1);
	// A new command selects two partially overlapping index ranges.
	memcpy(backend.backingPages[1], indices, sizeof(indices));
	command[secondFirstIndex] = 1;
	uint64_t replacement;
	assert(arena.Acquire(replacement) && replacement != ticket);
	assert(arena.Snapshot(replacement, lease, selected.requestedAddress, selected.requestedBytes));
	assert(!arena.CopyRenderResource(vm, lease, ticket, indexGpu, sizeof(copied), copied, false));
	assert(!arena.CopyRenderResource(vm, lease, ticket, indexGpu, sizeof(copied), copied, true));
	entry.ticket = replacement;
	assert(arena.AnalyzeRenderStream(lease, &entry, 1, workspace, analysis, &report,
		Analyzer::RenderStageState::kBtpAlignment32Byte, UINT64_C(0xfffffffb0000),
		&staged, false, true) == Analyzer::IndexSnapshotUnavailable);
	assert(arena.FreeIndexScratchCount() == 1);
	assert(!arena.CopyRenderResource(vm, lease, replacement, indexGpu, sizeof(copied), copied, true));
	assert(arena.Cancel(replacement));
	assert(vm.ReleaseRoot(lease, true) && arena.Uninitialize());
	assert(vm.Unbind(200, false) && vm.Unbind(201, false));
	assert(vm.Unbind(100, false) && vm.Unbind(101, false) && vm.Unbind(102, false));
	assert(vm.Release());
}


static void
TestSubmissionArenaAnalyzesIndexedDirectDrawFromOwnedIndexCopy()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	const uint64_t commandSource = UINT64_C(0x1000000);
	const uint64_t vertexAddress = UINT64_C(0x1200000);
	const uint64_t indexAddress = UINT64_C(0x1400000);
	const uint64_t commandSlotAddress = UINT64_C(0x2000000);
	const uint64_t scratchAddress = UINT64_C(0x2001000);
	assert(vm.Bind(101, &backend.backingPages[0][0], commandSource, 4096, 3,
		true));
	assert(vm.Bind(102, &backend.backingPages[2][0], vertexAddress, 4096, 3,
		true));
	assert(vm.Bind(103, &backend.backingPages[3][0], indexAddress, 4096, 3,
		true));
	assert(vm.BindKernelOwned(201, &backend.backingPages[1][0],
		commandSlotAddress, 4096, 3, false));
	assert(vm.BindKernelOwned(202, &backend.backingPages[4][0],
		scratchAddress, 4096, 3, false));
	IntelN100SubmissionArena::SlotConfig slots[] = {
		{201, commandSlotAddress, &backend.backingPages[1][0], 4096}
	};
	IntelN100SubmissionArena::IndexScratchConfig scratchSlots[] = {
		{202, scratchAddress, &backend.backingPages[4][0], 4096}
	};
	IntelN100SubmissionArena arena;
	assert(arena.Initialize(vm, slots, 1, scratchSlots, 1));

	uint16_t indices[] = {0, 1, 2, 3};
	memcpy(&backend.backingPages[3][512], indices, sizeof(indices));
	uint32_t command[64] = {};
	size_t commandDwords = AppendRenderState(command, vertexAddress);
	commandDwords += AppendIndexBuffer(command + commandDwords,
		indexAddress + 512, sizeof(indices));
	commandDwords += AppendIndexedPrimitive(command + commandDwords, 1, 3);
	command[commandDwords++] = UINT32_C(0x05000000);
	memcpy(&backend.backingPages[0][0], command,
		commandDwords * sizeof(uint32_t));

	uint64_t root = 0;
	uint64_t lease = 0;
	assert(vm.AcquireRoot(root, lease));
	uint64_t ticket = 0;
	assert(arena.Acquire(ticket));
	assert(arena.Snapshot(ticket, lease, commandSource,
		commandDwords * sizeof(uint32_t)));
	IntelN100SubmissionArena::ChainEntry entry = {
		ticket, commandSource, commandDwords * sizeof(uint32_t)
	};
	IntelN100Gen12RenderStreamAnalyzer::Analysis analysis = {};
	IntelN100Gen12RenderStreamAnalyzer::Report report = {};
	assert(arena.AnalyzeRenderStream(lease, &entry, 1, analysis, &report)
		== IntelN100Gen12RenderStreamAnalyzer::Success);
	assert(analysis.drawCount == 1 && analysis.drawState.indexed);
	assert(analysis.drawState.indexRange.gpuAddress == indexAddress + 514);
	assert(analysis.drawState.indexRange.byteSize == 6);
	uint16_t staged[3] = {};
	const uint16_t replacement[] = {3, 0, 1};
	memcpy(&backend.backingPages[3][514], replacement, sizeof(replacement));
	assert(arena.CopyRenderIndexSnapshot(ticket, lease, indexAddress + 514,
		sizeof(staged), staged));
	assert(memcmp(staged, indices + 1, sizeof(staged)) == 0);
	assert(!arena.CopyRenderIndexSnapshot(ticket, lease, indexAddress + 512,
		sizeof(staged), staged));
	assert(!arena.CopyRenderIndexSnapshot(ticket, lease, indexAddress + 514,
		sizeof(staged) - 1, staged));
	assert(!arena.CopyRenderIndexSnapshot(ticket, lease + 1, indexAddress + 514,
		sizeof(staged), staged));
	memcpy(&backend.backingPages[3][512], indices, sizeof(indices));
	assert(analysis.drawState.fetchRangeCount == 1);
	assert(analysis.drawState.fetchRanges[0].gpuAddress == vertexAddress + 16);
	assert(analysis.drawState.fetchRanges[0].byteSize == 36);
	assert(arena.FreeIndexScratchCount() == 0);
	assert(arena.AnalyzeRenderStream(lease, &entry, 1, analysis, &report)
		== IntelN100Gen12RenderStreamAnalyzer::IndexSnapshotUnavailable);
	assert(analysis.drawCount == 0 && arena.FreeIndexScratchCount() == 0);
	assert(arena.Cancel(ticket));
	assert(arena.FreeIndexScratchCount() == 1);
	assert(!arena.CopyRenderIndexSnapshot(ticket, lease, indexAddress + 514,
		sizeof(staged), staged));

	// A second nonempty indexed draw would overwrite the first snapshot.
	const size_t secondDrawOffset = commandDwords - 1;
	commandDwords = secondDrawOffset + AppendIndexedPrimitive(
		command + secondDrawOffset, 0, 1);
	command[commandDwords++] = UINT32_C(0x05000000);
	memcpy(&backend.backingPages[0][0], command,
		commandDwords * sizeof(uint32_t));
	assert(arena.Acquire(ticket));
	entry = {ticket, commandSource, commandDwords * sizeof(uint32_t)};
	assert(arena.Snapshot(ticket, lease, commandSource, entry.byteCount));
	assert(arena.AnalyzeRenderStream(lease, &entry, 1, analysis, &report)
		== IntelN100Gen12RenderStreamAnalyzer::IndexSnapshotUnavailable);
	assert(report.dwordOffset == secondDrawOffset);
	assert(report.gpuAddress == indexAddress + 512);
	assert(analysis.drawCount == 0 && !analysis.drawState.captured);
	assert(arena.FreeIndexScratchCount() == 1);
	assert(memcmp(&backend.backingPages[4][0], indices + 1, 6) == 0);
	assert(arena.Cancel(ticket));
	assert(vm.ReleaseRoot(lease, true));
	assert(arena.Uninitialize());
	assert(vm.Unbind(101, false));
	assert(vm.Unbind(102, false));
	assert(vm.Unbind(103, false));
	assert(vm.Unbind(201, false));
	assert(vm.Unbind(202, false));
	assert(vm.Release());
}


static void
TestSubmissionArenaAnalyzesOnlyMatchingStagedClientSnapshots()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	const uint64_t firstSource = UINT64_C(0x1000000);
	const uint64_t secondSource = UINT64_C(0x1200000);
	const uint64_t vertexAddress = UINT64_C(0x1400000);
	const uint64_t firstSlotAddress = UINT64_C(0x2000000);
	const uint64_t secondSlotAddress = UINT64_C(0x2001000);
	const uint64_t kernelSource = UINT64_C(0x3000000);
	assert(vm.Bind(101, &backend.backingPages[0][0], firstSource, 4096, 3,
		true));
	assert(vm.Bind(102, &backend.backingPages[5][0], secondSource, 4096, 3,
		true));
	assert(vm.Bind(103, &backend.backingPages[2][0], vertexAddress, 4096, 3,
		true));
	assert(vm.BindKernelOwned(201, &backend.backingPages[1][0],
		firstSlotAddress, 4096, 3, false));
	assert(vm.BindKernelOwned(202, &backend.backingPages[3][0],
		secondSlotAddress, 4096, 3, false));
	assert(vm.BindKernelOwned(203, &backend.backingPages[4][0],
		kernelSource, 4096, 3, false));
	IntelN100SubmissionArena::SlotConfig slots[] = {
		{201, firstSlotAddress, &backend.backingPages[1][0], 4096},
		{202, secondSlotAddress, &backend.backingPages[3][0], 4096}
	};
	IntelN100SubmissionArena arena;
	assert(arena.Initialize(vm, slots, 2));

	uint32_t firstCommand[32] = {};
	size_t firstCount = AppendRenderState(firstCommand, vertexAddress);
	firstCommand[firstCount++] = UINT32_C(0x78260000);
	firstCommand[firstCount++] = UINT32_C(0x2460);
	firstCommand[firstCount++] = UINT32_C(0x18800101);
	firstCommand[firstCount++] = (uint32_t)secondSource;
	firstCommand[firstCount++] = (uint32_t)(secondSource >> 32);
	firstCommand[firstCount++] = 0; // permitted BBS alignment padding
	uint32_t secondCommand[11] = {
		UINT32_C(0x7b000808), 0, 3, 1, 1, 0, 0, 1, 0, 0,
		UINT32_C(0x05000000)
	};
	memcpy(&backend.backingPages[0][0], firstCommand,
		firstCount * sizeof(uint32_t));
	memcpy(&backend.backingPages[5][0], secondCommand,
		sizeof(secondCommand));
	uint64_t root = 0;
	uint64_t lease = 0;
	assert(vm.AcquireRoot(root, lease));
	uint64_t firstTicket = 0;
	uint64_t secondTicket = 0;
	assert(arena.Acquire(firstTicket));
	assert(arena.Acquire(secondTicket));
	assert(arena.Snapshot(firstTicket, lease, firstSource,
		firstCount * sizeof(uint32_t)));
	assert(arena.Snapshot(secondTicket, lease, secondSource,
		sizeof(secondCommand)));
	IntelN100SubmissionArena::ChainEntry entries[] = {
		{firstTicket, firstSource, firstCount * sizeof(uint32_t)},
		{secondTicket, secondSource, sizeof(secondCommand)}
	};
	IntelN100Gen12RenderStreamAnalyzer::Analysis analysis = {};
	IntelN100Gen12RenderStreamAnalyzer::Report report = {};
	assert(arena.AnalyzeRenderStream(lease, entries, 2, analysis, &report)
		== IntelN100Gen12RenderStreamAnalyzer::MalformedPacket);
	assert(report.packet == UINT32_C(0x78260000));
	assert(arena.StateFor(firstTicket) == IntelN100SubmissionArena::Staged);
	assert(arena.StateFor(secondTicket) == IntelN100SubmissionArena::Staged);
	assert(arena.AnalyzeRenderStream(lease, entries, 2, analysis, &report,
		IntelN100Gen12RenderStreamAnalyzer::RenderStageState::
			kBtpAlignment32Byte)
		== IntelN100Gen12RenderStreamAnalyzer::Success);
	assert(analysis.drawCount == 1 && analysis.fetchRangeCount == 1);
	assert(analysis.drawState.captured);
	assert(analysis.drawState.renderStages.vertex.bindingTablePointerKnown);
	assert(analysis.drawState.renderStages.vertex.bindingTablePointerOffset
		== UINT32_C(0x2460));
	assert(arena.StateFor(firstTicket) == IntelN100SubmissionArena::Staged);
	assert(arena.StateFor(secondTicket) == IntelN100SubmissionArena::Staged);
	assert(arena.FreeIndexScratchCount() == 0);
	IntelN100Gen12Geometry::Plan noPlan = {};
	assert(!arena.GetGeometryPlan(firstTicket, noPlan));
	uint64_t prematureAddress = 1;
	assert(!arena.Submit(firstTicket, lease, prematureAddress));
	assert(prematureAddress == 0);

	IntelN100SubmissionArena::ChainEntry mismatched = entries[0];
	++mismatched.byteCount;
	assert(arena.AnalyzeRenderStream(lease, &mismatched, 1, analysis, &report)
		== IntelN100Gen12RenderStreamAnalyzer::SnapshotMismatch);
	assert(analysis.drawCount == 0 && report.segmentIndex == 0);
	assert(arena.StateFor(firstTicket) == IntelN100SubmissionArena::Staged);
	mismatched = entries[0];
	mismatched.sourceGpuAddress += 8;
	assert(arena.AnalyzeRenderStream(lease, &mismatched, 1, analysis, &report)
		== IntelN100Gen12RenderStreamAnalyzer::SnapshotMismatch);
	assert(analysis.drawCount == 0);
	assert(arena.StateFor(firstTicket) == IntelN100SubmissionArena::Staged);

	assert(arena.Cancel(firstTicket));
	assert(arena.Cancel(secondTicket));
	uint64_t privateSourceTicket = 0;
	assert(arena.Acquire(privateSourceTicket));
	assert(arena.Snapshot(privateSourceTicket, lease, secondSlotAddress,
		sizeof(uint32_t)));
	IntelN100SubmissionArena::ChainEntry privateSourceEntry = {
		privateSourceTicket, secondSlotAddress, sizeof(uint32_t)
	};
	assert(arena.AnalyzeRenderStream(lease, &privateSourceEntry, 1, analysis,
		&report) == IntelN100Gen12RenderStreamAnalyzer::InvalidOwnerMapping);
	assert(arena.StateFor(privateSourceTicket)
		== IntelN100SubmissionArena::Staged);
	assert(arena.Cancel(privateSourceTicket));

	uint32_t kernelCommand[] = {UINT32_C(0x05000000)};
	memcpy(&backend.backingPages[4][0], kernelCommand,
		sizeof(kernelCommand));
	uint64_t kernelTicket = 0;
	assert(arena.Acquire(kernelTicket));
	assert(arena.Snapshot(kernelTicket, lease, kernelSource,
		sizeof(kernelCommand)));
	IntelN100SubmissionArena::ChainEntry kernelEntry = {
		kernelTicket, kernelSource, sizeof(kernelCommand)
	};
	assert(arena.AnalyzeRenderStream(lease, &kernelEntry, 1, analysis, &report)
		== IntelN100Gen12RenderStreamAnalyzer::InvalidOwnerMapping);
	assert(analysis.packetCount == 0);
	assert(arena.StateFor(kernelTicket) == IntelN100SubmissionArena::Staged);
	assert(arena.Cancel(kernelTicket));

	uint32_t kernelFetchCommand[32] = {};
	size_t kernelFetchCount = AppendRenderState(kernelFetchCommand,
		kernelSource);
	kernelFetchCommand[kernelFetchCount++] = UINT32_C(0x7b000808);
	kernelFetchCommand[kernelFetchCount++] = 0;
	kernelFetchCommand[kernelFetchCount++] = 3;
	kernelFetchCommand[kernelFetchCount++] = 0;
	kernelFetchCommand[kernelFetchCount++] = 1;
	kernelFetchCommand[kernelFetchCount++] = 0;
	kernelFetchCommand[kernelFetchCount++] = 0;
	kernelFetchCommand[kernelFetchCount++] = 0;
	kernelFetchCommand[kernelFetchCount++] = 0;
	kernelFetchCommand[kernelFetchCount++] = 0;
	kernelFetchCommand[kernelFetchCount++] = UINT32_C(0x05000000);
	memcpy(&backend.backingPages[0][0], kernelFetchCommand,
		kernelFetchCount * sizeof(uint32_t));
	uint64_t fetchTicket = 0;
	assert(arena.Acquire(fetchTicket));
	assert(arena.Snapshot(fetchTicket, lease, firstSource,
		kernelFetchCount * sizeof(uint32_t)));
	IntelN100SubmissionArena::ChainEntry fetchEntry = {
		fetchTicket, firstSource, kernelFetchCount * sizeof(uint32_t)
	};
	assert(arena.AnalyzeRenderStream(lease, &fetchEntry, 1, analysis, &report)
		== IntelN100Gen12RenderStreamAnalyzer::OwnerRejected);
	assert(report.packet == UINT32_C(0x7b000808));
	assert(analysis.drawCount == 0);
	assert(arena.StateFor(fetchTicket) == IntelN100SubmissionArena::Staged);
	assert(arena.Cancel(fetchTicket));

	assert(vm.ReleaseRoot(lease, true));
	assert(arena.Uninitialize());
	assert(vm.Unbind(101, false));
	assert(vm.Unbind(102, false));
	assert(vm.Unbind(103, false));
	assert(vm.Unbind(201, false));
	assert(vm.Unbind(202, false));
	assert(vm.Unbind(203, false));
	assert(vm.Release());
}


// Client range checks decide from the containing binding instead of walking
// every page. Compare them with the page walk across binding edges, gaps,
// read-only and kernel-owned mappings.
static void
TestClientRangeChecksMatchPageWalk()
{
	FakeVmBackend backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	const uint64_t base = UINT64_C(0x7ff000000000);
	struct Mapping { uint64_t handle; size_t page; uint64_t address;
		size_t bytes; bool writable; bool kernelOwned; };
	const Mapping mappings[] = {
		{10, 0, base, 3 * 4096, true, false},
		{11, 3, base + 3 * 4096, 2 * 4096, false, false},
		{12, 5, base + 6 * 4096, 4096, true, true},
		{13, 6, base + 7 * 4096, 2 * 4096, true, false},
		{14, 8, base + (UINT64_C(1) << 21) - 4096, 2 * 4096, false, false}
	};
	for (const Mapping& m : mappings) {
		assert(m.kernelOwned
			? vm.BindKernelOwned(m.handle, backend.backingPages[m.page],
				m.address, m.bytes, 3, m.writable)
			: vm.Bind(m.handle, backend.backingPages[m.page], m.address,
				m.bytes, 3, m.writable));
	}
	uint64_t root = 0;
	uint64_t lease = 0;
	assert(vm.AcquireRoot(root, lease));
	const uint64_t starts[] = {base - 4096, base, base + 1, base + 4095,
		base + 2 * 4096 + 17, base + 3 * 4096, base + 5 * 4096,
		base + 6 * 4096, base + 7 * 4096 + 8,
		base + (UINT64_C(1) << 21) - 4096, base + (UINT64_C(1) << 21) - 4,
		base + (UINT64_C(1) << 21)};
	const size_t lengths[] = {1, 4, 4095, 4096, 4097, 2 * 4096,
		3 * 4096, 5 * 4096, 9 * 4096};
	unsigned allowed = 0;
	for (uint64_t start : starts) {
		for (size_t length : lengths) {
			for (int writes = 0; writes < 2; ++writes) {
				const Mapping* owner = NULL;
				for (const Mapping& m : mappings) {
					if (!m.kernelOwned && start >= m.address
						&& start + length <= m.address + m.bytes)
						owner = &m;
				}
				const bool expected = owner != NULL
					&& vm.MappedGpuRangeAllowed(start, length, writes != 0);
				assert(vm.ClientBufferRangeAllowed(start, length, writes != 0)
					== expected);
				IntelN100ClientVm::ClientRange range = {};
				assert(vm.ResolveClientRangeForSnapshot(lease, start, length,
					writes != 0, range) == expected);
				assert(!expected || (range.handle == owner->handle
					&& range.requestedAddress == start
					&& range.offset == start - owner->address));
				if (owner != NULL) {
					assert(vm.ResolveClientBufferRangeForSnapshot(lease,
						owner->handle, start - owner->address, length,
						writes != 0, range) == expected);
				}
				allowed += expected;
			}
		}
	}
	assert(allowed != 0);
	assert(vm.ReleaseRoot(lease, true));
	for (const Mapping& m : mappings)
		assert(vm.Unbind(m.handle, false));
	assert(vm.Release());
}


int
main()
{
	TestBindMapsPagesAndUnbindMarksWrites();
	TestClientRangeChecksMatchPageWalk();
	TestKernelOwnedRangeAllocatorSkipsClientAndNullMappings();
	TestLowOwnerRangePlacement();
	TestKernelOwnedImageBindsContiguousSegmentsWithExactPermissions();
	TestKernelOwnedImageAlignsRequestedTargetAcrossCollision();
	TestKernelOwnedImageRejectsMalformedPlanBeforePinning();
	TestKernelOwnedImageLeaseBindingRollsBackBeforePublication();
	TestKernelOwnedImageRejectsInvalidBackingBoundsBeforePinning();
	TestKernelOwnedImagePartialBindFailureRollsBack();
	TestKernelOwnedImageRollbackRetainsAmbiguousBackingAndPoisonsVm();
	TestLeasedImageUnbindRetry();
#ifdef N100_OWNER_UNBIND_TEST
	TestLeasedImageUnbindRetry(true);
#endif
	TestPlannedOwnerImageCancellationAndRetention();
	TestResolveClientRangeForSnapshotChecksLeaseAndOwnership();
	TestMappedGpuRangeEnforcesWritePermissions();
	TestCompletionWritebackRequiresPublishedWritableClientRange();
	TestDifferentSizedRenderOutputsAreCopiedTogether();
	TestDepthAttachmentPrivateImageAndCompletion();
	TestGeometryAdmissionSnapshotsIndicesAndRequiresOwnedRanges();
	TestFailedPinRollbackRetainsBindingForRetry();
	TestRejectedPhysicalPageTracksFailedRollback();
	TestPageTableAllocationFailureDoesNotLeavePinsOrMappings();
	TestRejectsInvalidGpuRangesBeforePinning();
	TestReplacementArenaRejectsTicketsIssuedByPreviousArena();
	TestSubmissionArenaSnapshotsIntoImmutableKernelSlots();
	TestSubmissionArenaReportsIndexScratchPoolExhaustion();
	TestSubmissionArenaAnalyzesOnlyMatchingStagedClientSnapshots();
	TestTwoPassArenaFreezesBothIndexSelections();
	TestSubmissionArenaAnalyzesIndexedDirectDrawFromOwnedIndexCopy();
	TestNullRangeRejectsClientOverlapAndRequiresNoRootLeaseToUnbind();
	TestReleaseCleansUpNullRangeWithoutActiveRootLeases();
	return 0;
}
