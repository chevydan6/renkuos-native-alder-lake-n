// SPDX-License-Identifier: MIT
// Compile-only target check against the actual owner storage and OS APIs.
// Never link this translation unit with the driver.
#include "IntelMemoryOwner.cpp"

RenderQueueFramePreparation::Result
CheckFramePreparation(RenderBufferSession& session, RenderQueueStorage& storage,
	uint64 lease, uint64 ticket, const IntelN100ClientVm::ClientRange& selection,
	uint64 scratch)
{
	return RenderQueueFramePreparation::Prepare(session, storage, lease, ticket, selection, scratch);
}
