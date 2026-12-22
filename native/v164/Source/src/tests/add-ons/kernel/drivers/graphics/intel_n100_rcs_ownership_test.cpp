// SPDX-License-Identifier: MIT
#include <assert.h>

#include <render/RcsOwnership.h>

using Ownership = NativeGpu::RcsOwnership;

static void
Grant(Ownership& owner)
{
	assert(owner.DisplayOpened(1));
	assert(owner.AcknowledgeHandoff(1, 1, Ownership::N100DisplayOnlyV1));
	assert(owner.Current() == Ownership::Granted);
}

int
main()
{
	// An uncontained failure is still permanent.
	{
		Ownership owner;
		Grant(owner);
		assert(owner.Begin(1, 1, 1) == Ownership::Accepted);
		assert(owner.Finish(1, 1, 1, false));
		assert(owner.Current() == Ownership::Lost);
		assert(owner.Begin(1, 1, 2) == Ownership::Unavailable);
	}

	// A contained fault keeps the backing hold and admits only recovery.
	{
		Ownership owner;
		Grant(owner);
		assert(!owner.Fault(1, 1, 1));
		assert(owner.Begin(1, 1, 1) == Ownership::Accepted);
		assert(!owner.Fault(1, 1, 2));
		assert(owner.Fault(1, 1, 1));
		assert(!owner.Fault(1, 1, 1));
		assert(owner.Faulted() && owner.HoldsBacking());
		assert(owner.Current() == Ownership::Granted);
		assert(owner.Begin(1, 1, 2) == Ownership::Unavailable);
		assert(owner.BeginRecovery(1, 1, 1) == Ownership::Unavailable);
		assert(owner.BeginRecovery(2, 1, 2) == Ownership::Unavailable);
		assert(owner.BeginRecovery(1, 1, 2) == Ownership::Accepted);
		// The faulted request can no longer finish; the recovery can.
		assert(!owner.Finish(1, 1, 1, true));
		assert(owner.Finish(1, 1, 2, true));
		assert(!owner.Faulted() && !owner.HoldsBacking());
		assert(owner.Begin(1, 1, 3) == Ownership::Accepted);
		assert(owner.Finish(1, 1, 3, true));
	}

	// A failed recovery is permanent.
	{
		Ownership owner;
		Grant(owner);
		assert(owner.Begin(1, 1, 1) == Ownership::Accepted);
		assert(owner.Fault(1, 1, 1));
		assert(owner.BeginRecovery(1, 1, 2) == Ownership::Accepted);
		assert(owner.Finish(1, 1, 2, false));
		assert(owner.Current() == Ownership::Lost);
		assert(owner.BeginRecovery(1, 1, 3) == Ownership::Unavailable);
	}

	// Display withdrawal while faulted drains and keeps the hold, as before.
	{
		Ownership owner;
		Grant(owner);
		assert(owner.Begin(1, 1, 1) == Ownership::Accepted);
		assert(owner.Fault(1, 1, 1));
		assert(owner.Withdraw(1, 1));
		assert(owner.Current() == Ownership::Draining && owner.HoldsBacking());
		assert(owner.BeginRecovery(1, 1, 2) == Ownership::Unavailable);
	}
	return 0;
}
