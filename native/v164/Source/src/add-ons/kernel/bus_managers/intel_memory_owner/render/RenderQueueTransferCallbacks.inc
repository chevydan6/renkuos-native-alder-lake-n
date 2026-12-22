// SPDX-License-Identifier: MIT
// Included after the owner transaction context and queue storage definitions.
static RenderQueueTransferCompletion::Identity
RenderQueueTransferIdentity(const RenderQueueTransactionContext& request)
{
	return {request.session->vm, request.lease, request.queueHandle,
		request.ticket, request.queueSequence, request.sequence, request.nonce};
}


static bool
RenderQueueTransferBound(const RenderQueueTransactionContext& request)
{
	const auto& storage = *request.storage;
	const auto& image = storage.drawImage;
	return request.transferSubmission && !request.setupOnly && storage.drawBound
		&& storage.transfer.IsSet() && !storage.ownerFaulted
		&& image.lifetimeToken == request.lease && image.cpuBase == storage.drawAddress
		&& image.gpuBase == storage.drawGpu && image.imageBytes == storage.drawBytes
		&& image.imageMappingBytes == storage.drawMappingBytes
		&& request.session->vm->KernelOwnedImageMatches(image.cpuBase, image.gpuBase,
			image.imageBytes, image.imageMappingBytes, storage.drawSegments,
			storage.drawSegmentCount);
}


static bool
RenderQueueArmTransfer(RenderQueueTransactionContext& request)
{
	IntelN100RenderQueue::Reservation slot = {};
	return RenderQueueTransferBound(request)
		&& request.queue->GetReservation(request.queueSequence, slot)
		&& slot.rootLease == request.lease && slot.ticketCount == 1
		&& slot.tickets[0] == request.ticket
		&& request.storage->transfer->Arm(RenderQueueTransferIdentity(request));
}


static bool
RenderQueueWriteTransfer(RenderQueueTransactionContext& request,
	const NativeGpu::RcsOwnerTransaction::Report& report)
{
	using Transaction = NativeGpu::RcsOwnerTransaction;
	return report.stage == Transaction::VerifyingIdle && report.published
		&& report.clientActivated && report.resourcesRetained
		&& report.csb.events.generation == request.queueSequence
		&& report.csb.events.tag == request.clientTag
		&& RenderQueueTransferBound(request)
		&& request.storage->transfer->WriteBack(RenderQueueTransferIdentity(request),
			{request.sequence, report.clientSwitchedAway, report.cookieMatched,
				report.engineIdleAndErrorClear});
}


static bool
RenderQueueRetireTransfer(void* context,
	const NativeGpu::RcsOwnerTransaction::Report& report)
{
	auto& request = *static_cast<RenderQueueTransactionContext*>(context);
	return report.stage == NativeGpu::RcsOwnerTransaction::RetiringRoot
		&& report.outputWritten && report.resourcesRetained
		&& RenderQueueTransferBound(request)
		&& request.storage->transfer->ConfirmRetired(RenderQueueTransferIdentity(request),
			report.tlbInvalidated, report.rootRetired);
}


static bool
RenderQueueReclaimSubmission(RenderQueueTransactionContext& request)
{
	IntelN100RenderQueue::RetiredSubmission retired = {};
	if (!request.queue->PeekReclaimable(retired)
		|| retired.sequence != request.queueSequence
		|| retired.rootLease != request.lease || retired.ticketCount != 1
		|| retired.tickets[0] != request.ticket || retired.abortedByReset)
		return false;
	if (request.transferSubmission
		&& (!RenderQueueTransferBound(request)
			|| !request.storage->transfer->CanAccountTerminal(
				RenderQueueTransferIdentity(request))))
		return false;
	return request.queue->TakeReclaimable(retired)
		&& (!request.transferSubmission
			|| request.storage->transfer->AccountTerminal(RenderQueueTransferIdentity(request)));
}
