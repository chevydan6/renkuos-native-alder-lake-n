/*
 * Copyright 2026 RenkuOS GPU Development.
 * Distributed under the terms of the MIT License.
 */
#ifndef INTEL_EXTREME_TYPE_C_PORT_LEASE_H
#define INTEL_EXTREME_TYPE_C_PORT_LEASE_H

#include <SupportDefs.h>
#include <stddef.h>

// The mask must live in memory shared by all accelerant teams. Callers must
// hold the same cross-team lock for Acquire/Release and all port transitions.
// A crashed lease holder needs a separate recovery policy; no automatic
// reclamation is attempted here.
class TypeCPortLease {
public:
	TypeCPortLease(uint32* sharedMask, unsigned tcPort)
		: fMask(sharedMask), fPort(tcPort), fHeld(false) {}

	status_t Acquire()
	{
		if (fHeld) return B_BUSY;
		if (fMask == NULL || fPort < 1 || fPort > 4) return B_BAD_VALUE;
		uint32 bit = 1U << (fPort - 1);
		if ((*fMask & bit) != 0) return B_BUSY;
		*fMask |= bit;
		fHeld = true;
		return B_OK;
	}

	status_t Release()
	{
		if (!fHeld) return B_OK;
		uint32 bit = 1U << (fPort - 1);
		if ((*fMask & bit) == 0) return B_ERROR;
		*fMask &= ~bit;
		fHeld = false;
		return B_OK;
	}

	bool IsHeld() const { return fHeld; }
	unsigned Port() const { return fPort; }

private:
	TypeCPortLease(const TypeCPortLease&);
	TypeCPortLease& operator=(const TypeCPortLease&);
	uint32* fMask;
	unsigned fPort;
	bool fHeld;
};

#endif
