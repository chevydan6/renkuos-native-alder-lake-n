/*
 * Copyright 2026 RenkuOS GPU Development.
 * Distributed under the terms of the MIT License.
 */
#ifndef INTEL_EXTREME_TYPE_C_POWER_LIFECYCLE_H
#define INTEL_EXTREME_TYPE_C_POWER_LIFECYCLE_H

#include <SupportDefs.h>
#include <stddef.h>

// The platform backend supplies the actual power-well, readiness and PHY
// operations. The caller must hold exclusive ownership of this port for the
// entire lifecycle and serialize backend operations across the shared power
// domain. Release and ownership mutations must leave their resource unchanged
// on failure. acquirePower must report whether cleanup remains necessary
// even when acquisition fails.
struct TypeCPowerOps {
	void* cookie;
	status_t (*acquirePower)(void* cookie, bool* held);
	status_t (*releasePower)(void* cookie);
	status_t (*isOwned)(void* cookie, bool* owned);
	status_t (*setOwned)(void* cookie, bool owned);
	status_t (*isReady)(void* cookie, bool* ready);
};

class TypeCPowerLifecycle {
public:
	explicit TypeCPowerLifecycle(const TypeCPowerOps& ops, bool ownershipBeforePower = false)
		: fOps(ops)
		, fPowerHeld(false)
		, fOwnershipTaken(false)
		, fActive(false)
		, fOwnershipBeforePower(ownershipBeforePower)
	{
	}

	status_t Acquire()
	{
		if (fActive || fPowerHeld || fOwnershipTaken)
			return B_BUSY;
		if (fOps.acquirePower == NULL || fOps.releasePower == NULL || fOps.isOwned == NULL
			|| fOps.setOwned == NULL || fOps.isReady == NULL)
			return B_BAD_VALUE;

		if (fOwnershipBeforePower)
			return AcquireOwnershipFirst();

		bool powerHeld = false;
		status_t status = fOps.acquirePower(fOps.cookie, &powerHeld);
		fPowerHeld = powerHeld;
		if (status != B_OK)
			return status;
		if (!fPowerHeld)
			return B_ERROR;

		bool owned = false;
		status = fOps.isOwned(fOps.cookie, &owned);
		if (status == B_OK && !owned) {
			status = fOps.setOwned(fOps.cookie, true);
			if (status == B_OK)
				fOwnershipTaken = true;
		}

		bool ready = false;
		if (status == B_OK)
			status = fOps.isReady(fOps.cookie, &ready);
		if (status == B_OK && !ready)
			status = B_ERROR;
		if (status != B_OK) {
			status_t cleanup = Release();
			return cleanup == B_OK ? status : cleanup;
		}

		fActive = true;
		return B_OK;
	}

	status_t Release()
	{
		fActive = false;
		if (fOwnershipBeforePower && fPowerHeld) {
			status_t status = fOps.releasePower(fOps.cookie);
			if (status != B_OK)
				return status;
			fPowerHeld = false;
		}
		if (fOwnershipTaken) {
			status_t status = fOps.setOwned(fOps.cookie, false);
			if (status != B_OK)
				return status;
			fOwnershipTaken = false;
		}
		if (fPowerHeld) {
			status_t status = fOps.releasePower(fOps.cookie);
			if (status != B_OK)
				return status;
			fPowerHeld = false;
		}
		return B_OK;
	}

	bool NeedsCleanup() const
	{
		return fPowerHeld || fOwnershipTaken || fActive;
	}

private:
	// ADL-P/N takes display ownership with parent power held, verifies TCSS
	// readiness, then blocks TC cold through the AUX well and checks uC health.
	status_t AcquireOwnershipFirst()
	{
		bool owned = false;
		status_t status = fOps.isOwned(fOps.cookie, &owned);
		if (status == B_OK && !owned) {
			status = fOps.setOwned(fOps.cookie, true);
			if (status == B_OK)
				fOwnershipTaken = true;
		}
		bool ready = false;
		if (status == B_OK)
			status = fOps.isReady(fOps.cookie, &ready);
		if (status == B_OK && !ready)
			status = B_ERROR;
		if (status == B_OK) {
			bool held = false;
			status = fOps.acquirePower(fOps.cookie, &held);
			fPowerHeld = held;
			if (status == B_OK && !held)
				status = B_ERROR;
		}
		if (status != B_OK) {
			status_t cleanup = Release();
			return cleanup == B_OK ? status : cleanup;
		}
		fActive = true;
		return B_OK;
	}
	TypeCPowerLifecycle(const TypeCPowerLifecycle&);
	TypeCPowerLifecycle& operator=(const TypeCPowerLifecycle&);

	TypeCPowerOps fOps;
	bool fPowerHeld;
	bool fOwnershipTaken;
	bool fActive;
	bool fOwnershipBeforePower;
};

#endif
