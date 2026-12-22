/* SPDX-License-Identifier: MIT */
#ifndef INTEL_EXTREME_DISPLAY_PIPE_LEASE_H
#define INTEL_EXTREME_DISPLAY_PIPE_LEASE_H
#include <SupportDefs.h>
#include <stddef.h>

// Shared mask requires the same accelerant lock for every operation. The
// caller must validate the shared-info layout before constructing this lease.
// A crashed owner is not reclaimed automatically: reset/recovery is required.
class DisplayPipeLease {
public:
	DisplayPipeLease(uint32* mask, unsigned pipe)
		: fMask(mask)
		, fPipe(pipe)
		, fHeld(false)
	{
	}
	status_t Acquire()
	{
		if (fHeld)
			return B_BUSY;
		if (fMask == NULL || fPipe > 2)
			return B_BAD_VALUE;
		uint32 bit = 1U << fPipe;
		if ((*fMask & bit) != 0)
			return B_BUSY;
		*fMask |= bit;
		fHeld = true;
		return B_OK;
	}
	status_t Release()
	{
		if (!fHeld)
			return B_OK;
		uint32 bit = 1U << fPipe;
		if ((*fMask & bit) == 0)
			return B_ERROR;
		*fMask &= ~bit;
		fHeld = false;
		return B_OK;
	}
	bool IsHeld() const
	{
		return fHeld;
	}
	unsigned PipeIndex() const
	{
		return fPipe;
	}

private:
	DisplayPipeLease(const DisplayPipeLease&);
	DisplayPipeLease& operator=(const DisplayPipeLease&);
	uint32* fMask;
	unsigned fPipe;
	bool fHeld;
};
#endif
