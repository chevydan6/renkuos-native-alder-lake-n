/*
 * Copyright 2026 RenkuOS GPU Development.
 * Distributed under the terms of the MIT License.
 */
#ifndef INTEL_EXTREME_ALDER_LAKE_TYPE_C_BACKEND_H
#define INTEL_EXTREME_ALDER_LAKE_TYPE_C_BACKEND_H

#include "AlderLakeDisplayRegisters.h"
#include "TypeCPowerLifecycle.h"
#include "TypeCPowerWell.h"

// Register I/O is supplied by the caller. This backend must only be used for
// a verified Alder Lake-P/N Type-C port after display-core power is held.
// All users must share the power-well object, hold an exclusive port lease,
// and serialize register access across teams. No mapping is made here.
struct AlderLakeTypeCIO {
	void* cookie;
	status_t (*read)(void* cookie, uint32 offset, uint32* value);
	status_t (*write)(void* cookie, uint32 offset, uint32 value);
	void (*pause)(void* cookie);
};

class AlderLakeTypeCBackend {
public:
	AlderLakeTypeCBackend(const AlderLakeTypeCIO& io, TypeCPowerWell& well,
		unsigned tcPort, unsigned attempts)
		: fIO(io), fWell(well), fPort(tcPort), fAttempts(attempts)
	{
	}

	TypeCPowerOps LifecycleOps()
	{
		TypeCPowerOps ops = {this, AcquirePower, ReleasePower, IsOwned,
			SetOwned, IsReady};
		return ops;
	}

private:
	bool Valid() const
	{
		return fPort >= 1 && fPort <= 4 && fWell.Port() == fPort && fAttempts > 0
			&& fIO.read != NULL && fIO.write != NULL && fIO.pause != NULL;
	}

	uint32 BufferOffset() const { return AlderLakeRegisters::kTypeCBufferControlBase + (fPort - 1) * 0x100U; }
	uint32 StatusOffset() const { return AlderLakeRegisters::kTypeCStatusBase + (fPort - 1) * 4U; }
	uint32 PhyHealthOffset() const { return AlderLakeRegisters::kDekelHealthBase + (fPort - 1) * 0x1000U; }

	status_t Read(uint32 offset, uint32* value)
	{
		if (!Valid() || value == NULL)
			return B_BAD_VALUE;
		status_t status = fIO.read(fIO.cookie, offset, value);
		if (status == B_OK && *value == 0xffffffffU)
			return B_ERROR;
		return status;
	}

	status_t CheckPhyHealth()
	{
		// Ports 1-4 share HIP index register 0. Serialization must cover
		// selecting the bank and reading the aperture as one operation.
		const uint32 index = 2U << ((fPort - 1) * 8);
		for (unsigned i = 0; i < fAttempts; i++) {
			status_t status = fIO.write(fIO.cookie, AlderLakeRegisters::kHipIndex0, index);
			if (status != B_OK)
				return status;
			uint32 value;
			status = Read(PhyHealthOffset(), &value);
			if (status != B_OK)
				return status;
			if ((value & (1U << 15)) != 0)
				return B_OK;
			fIO.pause(fIO.cookie);
		}
		return B_TIMED_OUT;
	}

	static status_t AcquirePower(void* cookie, bool* held)
	{
		AlderLakeTypeCBackend& self = *(AlderLakeTypeCBackend*)cookie;
		if (!self.Valid() || held == NULL)
			return B_BAD_VALUE;
		bool wasHeld = self.fWell.IsHeld();
		status_t status = self.fWell.Acquire();
		*held = status == B_OK || (!wasHeld && self.fWell.IsHeld());
		if (status == B_OK) {
			status = self.CheckPhyHealth();
			if (status != B_OK) {
				status_t cleanup = self.fWell.Release();
				*held = cleanup != B_OK;
				if (cleanup != B_OK)
					return cleanup;
			}
		}
		return status;
	}

	static status_t ReleasePower(void* cookie)
	{
		return ((AlderLakeTypeCBackend*)cookie)->fWell.Release();
	}

	static status_t IsOwned(void* cookie, bool* owned)
	{
		AlderLakeTypeCBackend& self = *(AlderLakeTypeCBackend*)cookie;
		if (owned == NULL)
			return B_BAD_VALUE;
		uint32 value;
		status_t status = self.Read(self.BufferOffset(), &value);
		if (status == B_OK)
			*owned = (value & (1U << 6)) != 0;
		return status;
	}

	static status_t SetOwned(void* cookie, bool owned)
	{
		AlderLakeTypeCBackend& self = *(AlderLakeTypeCBackend*)cookie;
		uint32 value;
		status_t status = self.Read(self.BufferOffset(), &value);
		if (status != B_OK)
			return status;
		uint32 next = owned ? value | (1U << 6) : value & ~(1U << 6);
		return next == value ? B_OK : self.fIO.write(self.fIO.cookie,
			self.BufferOffset(), next);
	}

	static status_t IsReady(void* cookie, bool* ready)
	{
		AlderLakeTypeCBackend& self = *(AlderLakeTypeCBackend*)cookie;
		if (!self.Valid() || ready == NULL)
			return B_BAD_VALUE;
		*ready = false;
		for (unsigned i = 0; i < self.fAttempts; i++) {
			uint32 value;
			status_t status = self.Read(self.StatusOffset(), &value);
			if (status != B_OK)
				return status;
			if ((value & (1U << 2)) != 0) {
				*ready = true;
				return B_OK;
			}
			self.fIO.pause(self.fIO.cookie);
		}
		return B_TIMED_OUT;
	}

	AlderLakeTypeCBackend(const AlderLakeTypeCBackend&);
	AlderLakeTypeCBackend& operator=(const AlderLakeTypeCBackend&);

	AlderLakeTypeCIO fIO;
	TypeCPowerWell& fWell;
	unsigned fPort;
	unsigned fAttempts;
};

#endif
