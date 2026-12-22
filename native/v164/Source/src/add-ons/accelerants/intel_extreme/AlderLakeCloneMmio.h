/* SPDX-License-Identifier: MIT */
#ifndef INTEL_EXTREME_ALDER_LAKE_CLONE_MMIO_H
#define INTEL_EXTREME_ALDER_LAKE_CLONE_MMIO_H
#include "AlderLakeDisplayRegisters.h"
#include "AlderLakeTypeCBackend.h"
#include <OS.h>
// Existing validated BAR only. Reads require the caller's proven powered-pipe
// mask. Writes are confined to pipe B's primary and its two scalers.
class AlderLakeCloneMmio {
public:
	AlderLakeCloneMmio(volatile uint8* base, size_t size)
		: fBase(base)
		, fSize(size)
		, fMask(0)
	{
	}
	void SetPoweredPipes(uint32 mask)
	{
		fMask = mask & 15;
	}
	AlderLakeTypeCIO Ops()
	{
		AlderLakeTypeCIO io = { this, Read, Write, Pause };
		return io;
	}

private:
	bool Valid(uint32 o) const
	{
		return fBase && !(o & 3) && fSize >= 4 && o <= fSize - 4;
	}
	bool WriteAllowed(uint32 o) const
	{
		if (!(fMask & 2))
			return false;
		const uint32 offsets[] = { 0x6101c, 0x68980, 0x68974, 0x68a80, 0x68a74, 0x71180, 0x7119c,
			0x71188, 0x7118c, 0x71190, 0x711a4, 0x711cc, 0x71240, 0x71244, 0x71248, 0x7124c,
			0x71250, 0x71254, 0x71258, 0x7125c, 0x71268, 0x7127c };
		for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++)
			if (o == offsets[i])
				return true;
		return false;
	}
	bool ReadAllowed(uint32 o) const
	{
		if (o == AlderLakeRegisters::kMainPowerDriver || o == AlderLakeRegisters::kDcStateEnable
			|| o == 0x4438c || o == 0x45008 || o == 0x44fe8
			|| o == 0x44300 || o == 0x44304 || o == 0x46010 || o == 0x164284 || o == 0x164288
			|| o == 0x164b10 || o == 0x164280)
			return true;
		if (WriteAllowed(o))
			return true;
		for (unsigned pipe = 0; pipe < 4; pipe++) {
			if (!(fMask & (1U << pipe)))
				continue;
			uint32 d = pipe * 0x1000;
			if (o == AlderLakeRegisters::kPipeControlBase + d || o == AlderLakeRegisters::kCursorControlBase + d
				|| o == 0x7017c + d || o == 0x70040 + d
				|| o == 0x70064 + d || o == AlderLakeRegisters::kPipeTimingBase + d || o == 0x6000c + d || o == 0x6001c + d
				|| o == 0x60040 + d || o == 0x60044 + d || o == 0x60400 + d || o == 0x7003c + d)
				return true;
			for (unsigned plane = 0; plane < 7; plane++) {
				uint32 p = d + plane * 0x100;
				if (o == AlderLakeRegisters::kPrimaryPlaneControlBase + p || o == 0x7027c + p)
					return true;
			}
			const uint32 primary[]
				= { 0x701cc, 0x70188, 0x7018c, 0x70190, 0x701a4, 0x7019c, 0x70240, 0x70258 };
			for (unsigned i = 0; i < sizeof(primary) / sizeof(primary[0]); i++)
				if (o == primary[i] + d)
					return true;
		}
		return false;
	}
	static status_t Read(void* p, uint32 o, uint32* v)
	{
		AlderLakeCloneMmio& m = *(AlderLakeCloneMmio*)p;
		if (!v || !m.Valid(o) || !m.ReadAllowed(o))
			return B_BAD_VALUE;
		*v = *(volatile uint32*)(m.fBase + o);
		return B_OK;
	}
	static status_t Write(void* p, uint32 o, uint32 v)
	{
		AlderLakeCloneMmio& m = *(AlderLakeCloneMmio*)p;
		if (!m.Valid(o) || !m.WriteAllowed(o))
			return B_BAD_VALUE;
		*(volatile uint32*)(m.fBase + o) = v;
		return B_OK;
	}
	static void Pause(void*)
	{
		snooze(10);
	}
	volatile uint8* fBase;
	size_t fSize;
	uint32 fMask;
};
#endif
