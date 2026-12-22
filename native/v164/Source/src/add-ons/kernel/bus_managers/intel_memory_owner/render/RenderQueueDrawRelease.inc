// SPDX-License-Identifier: MIT
static bool
RenderQueueUnbindOwnerSegments(IntelN100ClientVm* vm,
	IntelN100ClientVm::OwnerImageSegment* segments, uint32 count,
	bool deviceWrote)
{
	if (vm == NULL || segments == NULL || count == 0)
		return false;
	for (uint32 i = count; i > 0; --i) {
		IntelN100ClientVm::OwnerImageSegment& segment = segments[i - 1];
		if (segment.bound && !vm->Unbind(segment.handle,
				deviceWrote && segment.gpuWrites))
			return false;
		segment.bound = false;
	}
	return true;
}


// Both normal release and the deferred reaper hold sBufferLock.
// Keep the charge until the backing and completion record can both
// be dropped. An early allocation failure may leave drawBytes zero.
static bool
RenderQueueDeleteDrawAreaLocked(RenderBufferSession* session, RenderQueueStorage* storage)
{
	uint64 sessionBytes = session->vmPinnedBytes;
	uint64 globalBytes = sRenderVmPinnedBytes;
	if (storage->drawBound || (storage->frameCharge && (storage->drawArea < B_OK
		|| !IntelN100PinnedVmBudget::Release(sessionBytes, globalBytes, storage->frameCharge))))
		return false;
	if (storage->drawArea >= B_OK && delete_area(storage->drawArea) != B_OK)
		return false;
	storage->drawArea = -1;
	storage->drawAddress = NULL;
	storage->drawGpu = 0;
	storage->drawBytes = 0;
	storage->drawMappingBytes = 0;
	storage->drawSegmentCount = 0;
	storage->drawImage = {};
	storage->transfer.Unset();
	if (storage->frameCharge) {
		session->vmPinnedBytes = sessionBytes;
		sRenderVmPinnedBytes = globalBytes;
		storage->frameCharge = 0;
	}
	return true;
}

static bool
RenderQueueReleaseDrawImageLocked(RenderBufferSession* session,
	RenderQueueStorage* storage, uint64 lease, bool deviceWrote)
{
	if (session == NULL || session->vm == NULL || storage == NULL
		|| storage->ownerFaulted)
		return false;
	if (storage->drawBound && !(lease != 0
		? session->vm->UnbindKernelOwnedImageForLease(lease,
			storage->drawSegments, storage->drawSegmentCount, deviceWrote)
		: RenderQueueUnbindOwnerSegments(session->vm,
			storage->drawSegments, storage->drawSegmentCount, deviceWrote)))
		return false;
	storage->drawBound = false;
	return RenderQueueDeleteDrawAreaLocked(session, storage);
}
