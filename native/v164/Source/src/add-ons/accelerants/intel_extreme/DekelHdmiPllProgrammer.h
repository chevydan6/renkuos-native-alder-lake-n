/*
 * Copyright 2026 RenkuOS GPU Development.
 * Distributed under the terms of the MIT License.
 */
#ifndef INTEL_EXTREME_DEKEL_HDMI_PLL_PROGRAMMER_H
#define INTEL_EXTREME_DEKEL_HDMI_PLL_PROGRAMMER_H

#include "AlderLakeDisplayRegisters.h"
#include "AlderLakeTypeCBackend.h"
#include "DekelHdmiPll.h"

// Experimental: the caller must hold the validated TC port, display power,
// and a shared lock covering all HIP-index operations for this entire
// transaction. No display may be consuming the PLL during Program() or
// Release(). Register callbacks must not mutate a register on failure. No
// hardware mapping or caller is provided by this class.
class DekelHdmiPllProgrammer {
public:
	DekelHdmiPllProgrammer(const AlderLakeTypeCIO& io, unsigned tcPort,
		unsigned attempts)
		: fIO(io), fPort(tcPort), fAttempts(attempts), fPowerHeld(false),
		  fEnabled(false), fApplied(0)
	{
	}

	status_t Program(const DekelHdmiPllPlan& plan)
	{
		if (fPowerHeld || fEnabled || fApplied != 0)
			return B_BUSY;
		if (fPort < 1 || fPort > 4 || fAttempts == 0 || fIO.read == NULL
			|| fIO.write == NULL || fIO.pause == NULL)
			return B_BAD_VALUE;
		if (plan.dcoKHz < 7992000 || plan.dcoKHz > 10000000
			|| (plan.highSpeedDivider != 2 && plan.highSpeedDivider != 3
				&& plan.highSpeedDivider != 5 && plan.highSpeedDivider != 7)
			|| plan.secondaryDivider < 1 || plan.secondaryDivider > 10)
			return B_BAD_VALUE;
		const uint32 offsets[] = {0x212c, 0x20d8, 0x20d4, 0x2200,
			0x2204, 0x2210, 0x2214, 0x2218};
		const uint32 masks[] = {0x00000700U, 0x0000ff00U, 0x0001ff00U,
			0x001fffffU, 0x001f00ffU, 0xe0ff3a00U, 0x7fffff00U,
			0x0000ffffU};
		for (unsigned i = 0; i < 8; i++) {
			if (plan.updates[i].internalOffset != offsets[i]
				|| plan.updates[i].mask != masks[i]
				|| (plan.updates[i].value & ~plan.updates[i].mask) != 0)
				return B_BAD_VALUE;
		}
		fPlan = plan;
		uint32 control;
		status_t status = Read(ControlOffset(), &control);
		if (status != B_OK)
			return status;
		// Never take over a PLL that firmware or another display is using.
		if ((control & (kEnable | kLock | kPowerRequest | kPowerState)) != 0)
			return B_BUSY;
		status = fIO.write(fIO.cookie, ControlOffset(), control | kPowerRequest);
		if (status != B_OK)
			return status;
		fPowerHeld = true;
		status = Wait(kPowerState, true);
		if (status != B_OK)
			return Fail(status);

		for (unsigned i = 0; i < 8; i++) {
			uint32 oldValue;
			status = ReadPhy(fPlan.updates[i].internalOffset, &oldValue);
			if (status != B_OK)
				return Fail(status);
			fSaved[i] = oldValue & fPlan.updates[i].mask;
			uint32 next = (oldValue & ~fPlan.updates[i].mask)
				| fPlan.updates[i].value;
			status = WritePhy(fPlan.updates[i].internalOffset, next);
			if (status != B_OK)
				return Fail(status);
			fApplied++;
		}

		status = Read(ControlOffset(), &control);
		if (status != B_OK)
			return Fail(status);
		status = fIO.write(fIO.cookie, ControlOffset(), control | kEnable);
		if (status != B_OK)
			return Fail(status);
		fEnabled = true;
		status = Wait(kLock, true);
		return status == B_OK ? B_OK : Fail(status);
	}

	status_t Release()
	{
		status_t status;
		uint32 control;
		if (fEnabled) {
			status = Read(ControlOffset(), &control);
			if (status != B_OK) return status;
			status = fIO.write(fIO.cookie, ControlOffset(), control & ~kEnable);
			if (status != B_OK) return status;
			status = Wait(kLock, false);
			if (status != B_OK) return status;
			fEnabled = false;
		}
		while (fApplied != 0) {
			unsigned i = fApplied - 1;
			uint32 value;
			status = ReadPhy(fPlan.updates[i].internalOffset, &value);
			if (status != B_OK) return status;
			value = (value & ~fPlan.updates[i].mask) | fSaved[i];
			status = WritePhy(fPlan.updates[i].internalOffset, value);
			if (status != B_OK) return status;
			fApplied--;
		}
		if (fPowerHeld) {
			status = Read(ControlOffset(), &control);
			if (status != B_OK) return status;
			status = fIO.write(fIO.cookie, ControlOffset(), control & ~kPowerRequest);
			if (status != B_OK) return status;
			status = Wait(kPowerState, false);
			if (status != B_OK) return status;
			fPowerHeld = false;
		}
		return B_OK;
	}

	bool NeedsCleanup() const { return fPowerHeld || fEnabled || fApplied != 0; }

private:
	enum { kEnable = 1U << 31, kLock = 1U << 30,
		kPowerRequest = 1U << 27, kPowerState = 1U << 26 };
	uint32 ControlOffset() const { return 0x46038U + (fPort - 1) * 8U; }
	uint32 PhyOffset(uint32 offset) const
		{ return 0x168000U + (fPort - 1) * 0x1000U + (offset & 0xfffU); }

	status_t Read(uint32 offset, uint32* value)
	{
		status_t status = fIO.read(fIO.cookie, offset, value);
		return status == B_OK && *value == 0xffffffffU ? B_ERROR : status;
	}
	status_t Select(uint32 offset)
	{
		return fIO.write(fIO.cookie, AlderLakeRegisters::kHipIndex0,
			((offset >> 12) & 0xfU) << ((fPort - 1) * 8));
	}
	status_t ReadPhy(uint32 offset, uint32* value)
	{
		status_t status = Select(offset);
		return status == B_OK ? Read(PhyOffset(offset), value) : status;
	}
	status_t WritePhy(uint32 offset, uint32 value)
	{
		status_t status = Select(offset);
		return status == B_OK ? fIO.write(fIO.cookie, PhyOffset(offset), value) : status;
	}
	status_t Wait(uint32 mask, bool set)
	{
		for (unsigned i = 0; i < fAttempts; i++) {
			uint32 value;
			status_t status = Read(ControlOffset(), &value);
			if (status != B_OK) return status;
			if (((value & mask) != 0) == set) return B_OK;
			fIO.pause(fIO.cookie);
		}
		return B_TIMED_OUT;
	}
	status_t Fail(status_t cause)
	{
		status_t cleanup = Release();
		return cleanup == B_OK ? cause : cleanup;
	}

	DekelHdmiPllProgrammer(const DekelHdmiPllProgrammer&);
	DekelHdmiPllProgrammer& operator=(const DekelHdmiPllProgrammer&);
	AlderLakeTypeCIO fIO;
	unsigned fPort;
	unsigned fAttempts;
	bool fPowerHeld;
	bool fEnabled;
	unsigned fApplied;
	DekelHdmiPllPlan fPlan;
	uint32 fSaved[8];
};

#endif
