// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>

#include <IntelN100RenderQueue.h>


static void
TestQueueRetiresOnlyAfterCompletionAndOrderedContextAndTlbProof()
{
	IntelN100RenderQueue queue;
	assert(queue.Initialize());
	const uint64_t firstTickets[] = {11, 12};
	const uint64_t secondTickets[] = {21};
	uint64_t first = 0;
	uint64_t second = 0;
	assert(queue.Begin(101, firstTickets, 2, first));
	assert(queue.BeginPublicationAttempt(first));
	assert(queue.ConfirmPublished(first));
	assert(queue.Begin(202, secondTickets, 1, second));
	assert(queue.BeginPublicationAttempt(second));
	assert(queue.ConfirmPublished(second));

	assert(!queue.ObserveCompletion(3));
	assert(!queue.IsComplete(first));
	assert(queue.ObserveCompletion(second));
	assert(queue.IsComplete(first) && queue.IsComplete(second));
	assert(!queue.ConfirmRetirement(first, true, false));
	assert(queue.ConfirmRetirement(second, true, true));
	IntelN100RenderQueue::RetiredSubmission retired = {};
	assert(!queue.PeekReclaimable(retired));
	assert(queue.ConfirmRetirement(first, true, true));
	assert(queue.PeekReclaimable(retired));
	assert(retired.sequence == first && retired.rootLease == 101);
	assert(retired.ticketCount == 2 && retired.tickets[0] == 11
		&& retired.tickets[1] == 12 && !retired.abortedByReset);
	assert(queue.TakeReclaimable(retired));
	assert(retired.sequence == first);
	assert(queue.PeekReclaimable(retired) && retired.sequence == second);
	assert(queue.TakeReclaimable(retired));
	queue.CloseAdmission();
	assert(queue.CanDestroy());
}


static void
TestAmbiguousPublicationKeepsResourcesUntilResetAndTlbProof()
{
	IntelN100RenderQueue queue;
	assert(queue.Initialize());
	const uint64_t tickets[] = {31};
	uint64_t sequence = 0;
	assert(queue.Begin(303, tickets, 1, sequence));
	assert(queue.BeginPublicationAttempt(sequence));
	assert(queue.MarkPublicationAmbiguous(sequence));
	assert(queue.IsFaulted());
	assert(!queue.CanBeginSubmission());
	assert(!queue.ConfirmReset(false, true));
	assert(!queue.ConfirmReset(true, false));
	IntelN100RenderQueue::RetiredSubmission unproven = {};
	assert(queue.IsFaulted() && !queue.PeekReclaimable(unproven));
	assert(queue.ConfirmReset(true, true));
	IntelN100RenderQueue::RetiredSubmission retired = {};
	assert(queue.PeekReclaimable(retired));
	assert(retired.sequence == sequence && retired.abortedByReset);
	assert(queue.TakeReclaimable(retired));
	queue.CloseAdmission();
	assert(queue.CanDestroy());
}


int
main()
{
	TestQueueRetiresOnlyAfterCompletionAndOrderedContextAndTlbProof();
	TestAmbiguousPublicationKeepsResourcesUntilResetAndTlbProof();
	return 0;
}
