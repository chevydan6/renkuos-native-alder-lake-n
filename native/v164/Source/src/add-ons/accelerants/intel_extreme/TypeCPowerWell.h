/*
 * Copyright 2026 RenkuOS GPU Development.
 * Distributed under the terms of the MIT License.
 */
#ifndef INTEL_EXTREME_TYPE_C_POWER_WELL_H
#define INTEL_EXTREME_TYPE_C_POWER_WELL_H

#include <SupportDefs.h>
#include <stddef.h>

// The caller must serialize every register user and make all users of a well
// share this instance, including across accelerant teams. A failing write must
// leave the register unchanged. The caller supplies a validated register and
// port; this class maps no hardware.
struct TypeCPowerWellOps {
	void* cookie;
	status_t (*read)(void* cookie, uint32* value);
	status_t (*write)(void* cookie, uint32 value);
	void (*pause)(void* cookie);
};

class TypeCPowerWell {
public:
	TypeCPowerWell(const TypeCPowerWellOps& ops, unsigned port,
		unsigned attempts)
		: fOps(ops), fPort(port), fAttempts(attempts), fHeld(false),
		  fOwnRequest(false), fReferences(0)
	{
	}

	status_t Acquire()
	{
		if (fHeld) {
			// Zero references means a previous failed acquisition is still
			// awaiting cleanup, not an active shared power reference.
			if (fReferences == 0 || fReferences == 0xffffffffU)
				return B_BUSY;
			fReferences++;
			return B_OK;
		}
		// Alder Lake-P exposes up to four Type-C AUX wells, indexed 3-6.
		if (fPort < 1 || fPort > 4 || fAttempts == 0 || fOps.read == NULL
			|| fOps.write == NULL || fOps.pause == NULL)
			return B_BAD_VALUE;

		uint32 value;
		status_t status = fOps.read(fOps.cookie, &value);
		if (status != B_OK)
			return status;
		if (value == 0xffffffffU)
			return B_ERROR;

		const uint32 request = RequestMask();
		if ((value & request) == 0) {
			status = fOps.write(fOps.cookie, value | request);
			if (status != B_OK)
				return status;
			fOwnRequest = true;
		}
		fHeld = true;

		for (unsigned i = 0; i < fAttempts; i++) {
			status = fOps.read(fOps.cookie, &value);
			if (status != B_OK || value == 0xffffffffU) {
				if (status == B_OK)
					status = B_ERROR;
				break;
			}
			if ((value & StateMask()) != 0) {
				fReferences = 1;
				return B_OK;
			}
			fOps.pause(fOps.cookie);
		}
		if (status == B_OK)
			status = B_TIMED_OUT;
		status_t cleanup = Release();
		return cleanup == B_OK ? status : cleanup;
	}

	status_t Release()
	{
		if (!fHeld)
			return B_OK;
		if (fReferences > 1) {
			fReferences--;
			return B_OK;
		}
		if (fOwnRequest) {
			uint32 value;
			status_t status = fOps.read(fOps.cookie, &value);
			if (status != B_OK)
				return status;
			if (value == 0xffffffffU)
				return B_ERROR;
			status = fOps.write(fOps.cookie, value & ~RequestMask());
			if (status != B_OK)
				return status;
			fOwnRequest = false;
		}
		fHeld = false;
		fReferences = 0;
		return B_OK;
	}

	bool IsHeld() const { return fHeld; }
	unsigned Port() const { return fPort; }

private:
	uint32 StateMask() const { return 1U << (2 * (fPort + 2)); }
	uint32 RequestMask() const { return 2U << (2 * (fPort + 2)); }
	TypeCPowerWell(const TypeCPowerWell&);
	TypeCPowerWell& operator=(const TypeCPowerWell&);

	TypeCPowerWellOps fOps;
	unsigned fPort;
	unsigned fAttempts;
	bool fHeld;
	bool fOwnRequest;
	uint32 fReferences;
};

#endif
