/* SPDX-License-Identifier: MIT */
#ifndef INTEL_EXTREME_ALDER_LAKE_DISPLAY_POWER_H
#define INTEL_EXTREME_ALDER_LAKE_DISPLAY_POWER_H
#include "AlderLakeDisplayRegisters.h"
#include "AlderLakeTypeCBackend.h"

// Shared references[9] and ownedRequests must be common to every accelerant
// instance and protected by accelerant_lock. First five slots are PW1, PW2,
// pipe A/B/C; final four slots are DDI_IO_TC1..4. Pin only already-powered main
// wells: cold enabling them requires fuse/IRQ/workaround handling not provided
// here. DDI_IO may transition on. DC states must already be disabled; no DMC
// state is changed. A crashed holder requires separate recovery.
class AlderLakeDisplayPower {
public:
	AlderLakeDisplayPower(const AlderLakeTypeCIO& io, uint32* references, uint32* ownedRequests,
		unsigned port, unsigned pipe, unsigned attempts)
		: fIO(io)
		, fReferences(references)
		, fOwned(ownedRequests)
		, fPort(port)
		, fPipe(pipe)
		, fAttempts(attempts)
		, fAcquired(0), fFailureRegister(0), fFailureValue(0),
		  fFailureMask(0), fFailureExpected(0)
	{
	}
	status_t Acquire()
	{
		status_t status = AcquireParents();
		if (status != B_OK)
			return status;
		status = AcquireDdiIo();
		return status == B_OK ? status : Fail(status);
	}
	status_t AcquireParents()
	{
		if (fAcquired)
			return B_BUSY;
		fFailureRegister = fFailureValue = fFailureMask = fFailureExpected = 0;
		if (!fReferences || !fOwned || fPort < 1 || fPort > 4 || fPipe > 2 || !fAttempts
			|| !fIO.read || !fIO.write || !fIO.pause)
			return B_BAD_VALUE;
		uint32 dc;
		status_t status = Read(AlderLakeRegisters::kDcStateEnable, &dc);
		if (status != B_OK)
			return status;
		if (dc & 0x2000000bU)
			return B_BUSY;
		status = AcquireUntil(3);
		return status == B_OK ? status : Fail(status);
	}
	// After PHY ownership, PLL and port clock. On failure leave all held
	// references intact so the sequence can disable consumers before release.
	status_t AcquireDdiIo()
	{
		return fAcquired == 3 ? AcquireUntil(4) : B_BAD_VALUE;
	}
	status_t ReleaseDdiIo()
	{
		return ReleaseUntil(3);
	}
	status_t Release()
	{
		return ReleaseUntil(0);
	}
	uint32 FailureRegister() const { return fFailureRegister; }
	uint32 FailureValue() const { return fFailureValue; }
	uint32 FailureMask() const { return fFailureMask; }
	uint32 FailureExpected() const { return fFailureExpected; }
	unsigned Port() const
	{
		return fPort;
	}
	unsigned PipeIndex() const
	{
		return fPipe;
	}
	bool NeedsCleanup() const
	{
		return fAcquired != 0;
	}

private:
	status_t AcquireUntil(unsigned target)
	{
		for (unsigned stage = fAcquired; stage < target; stage++) {
			unsigned slot = Slot(stage);
			uint32 bit = 1U << slot;
			if (fReferences[slot] == 0xffffffffU || (!fReferences[slot] && (*fOwned & bit)))
				return B_BUSY;
			uint32 value;
			status_t s = Read(Register(slot), &value);
			if (s != B_OK)
				return s;
			uint32 request = Request(slot), state = request >> 1;
			// Parent state must already be on; request pins it for this lifetime.
			if (slot < 5 && !(value & state))
				return B_BUSY;
			if (fReferences[slot]) {
				if ((value & (request | state)) != (request | state))
					return B_ERROR;
				fReferences[slot]++;
				fAcquired++;
				continue;
			}
			if (!(value & request)) {
				s = fIO.write(fIO.cookie, Register(slot), value | request);
				if (s != B_OK)
					return s;
				*fOwned |= bit;
			}
			fReferences[slot] = 1;
			fAcquired++;
			s = Wait(slot, true);
			if (s != B_OK)
				return s;
		}
		return B_OK;
	}
	status_t ReleaseUntil(unsigned target)
	{
		while (fAcquired > target) {
			unsigned slot = Slot(fAcquired - 1);
			uint32 bit = 1U << slot;
			if (!fReferences[slot])
				return B_ERROR;
			if (fReferences[slot] > 1) {
				fReferences[slot]--;
				fAcquired--;
				continue;
			}
			if (*fOwned & bit) {
				uint32 value;
				status_t s = Read(Register(slot), &value);
				if (s != B_OK)
					return s;
				s = fIO.write(fIO.cookie, Register(slot), value & ~Request(slot));
				if (s != B_OK)
					return s;
				s = Wait(slot, false);
				if (s != B_OK)
					return s;
				*fOwned &= ~bit;
			}
			fReferences[slot] = 0;
			fAcquired--;
		}
		return B_OK;
	}
	unsigned Slot(unsigned stage) const
	{
		return stage < 2 ? stage : stage == 2 ? 2 + fPipe : 4 + fPort;
	}
	static uint32 Register(unsigned slot)
	{
		return slot < 5 ? AlderLakeRegisters::kMainPowerDriver : AlderLakeRegisters::kDdiPowerDriver;
	}
	static unsigned Index(unsigned slot)
	{
		return slot < 2 ? slot : slot < 5 ? slot + 3 : slot - 2;
	}
	static uint32 Request(unsigned slot)
	{
		return 2U << (2 * Index(slot));
	}
	status_t Read(uint32 offset, uint32* value)
	{
		status_t s = fIO.read(fIO.cookie, offset, value);
		return s == B_OK && *value == 0xffffffffU ? B_ERROR : s;
	}
	status_t Wait(unsigned slot, bool on)
	{
		uint32 request = Request(slot), mask = on ? request | (request >> 1) : request;
		uint32 lastValue = 0;
		for (unsigned i = 0; i < fAttempts; i++) {
			uint32 value;
			status_t s = Read(Register(slot), &value);
			if (s != B_OK)
				return s;
			lastValue = value;
			if ((value & mask) == (on ? mask : 0))
				return B_OK;
			fIO.pause(fIO.cookie);
		}
		if (fFailureRegister == 0) {
			fFailureRegister = Register(slot);
			fFailureValue = lastValue;
			fFailureMask = mask;
			fFailureExpected = on ? mask : 0;
		}
		return B_TIMED_OUT;
	}
	status_t Fail(status_t cause)
	{
		status_t s = Release();
		return s == B_OK ? cause : s;
	}
	AlderLakeDisplayPower(const AlderLakeDisplayPower&);
	AlderLakeDisplayPower& operator=(const AlderLakeDisplayPower&);
	AlderLakeTypeCIO fIO;
	uint32* fReferences;
	uint32* fOwned;
	unsigned fPort, fPipe, fAttempts, fAcquired;
	uint32 fFailureRegister, fFailureValue, fFailureMask, fFailureExpected;
};
#endif
