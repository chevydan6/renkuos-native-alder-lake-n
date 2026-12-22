/* SPDX-License-Identifier: MIT */
#ifndef INTEL_EXTREME_DEKEL_HDMI_LANE_MODE_H
#define INTEL_EXTREME_DEKEL_HDMI_LANE_MODE_H
#include "AlderLakeDisplayRegisters.h"
#include "AlderLakeTypeCBackend.h"

// Legacy HDMI uses four lanes, both Dekel lane groups in X2 mode. Requires
// exclusive bank/register lock, powered PHY, ownership and disabled buffer.
// Inspired by icl_program_mg_dp_mode and WA14018221282 in Linux intel_ddi.c.
class DekelHdmiLaneMode {
public:
	DekelHdmiLaneMode(const AlderLakeTypeCIO& io, unsigned port)
		: fIO(io)
		, fPort(port)
		, fWritten(0)
	{
	}
	status_t Apply()
	{
		if (fWritten)
			return B_BUSY;
		if (fPort < 1 || fPort > 4 || !fIO.read || !fIO.write)
			return B_BAD_VALUE;
		uint32 value;
		status_t s = Read(AlderLakeRegisters::kTypeCStatusBase + (fPort - 1) * 4, &value);
		if (s != B_OK)
			return s;
		if (!(value & 4U))
			return B_BUSY;
		s = Read(AlderLakeRegisters::kTypeCBufferControlBase + (fPort - 1) * 0x100, &value);
		if (s != B_OK)
			return s;
		if ((value & 0x80000000U) || !(value & 0x40U))
			return B_BUSY;
		for (unsigned lane = 0; lane < 2; lane++) {
			s = ReadLane(lane, &fSaved[lane]);
			if (s != B_OK)
				return Fail(s);
		}
		for (unsigned lane = 0; lane < 2; lane++) {
			s = WriteLane(lane, (fSaved[lane] & ~0xc0U) | 0x80U);
			if (s != B_OK)
				return Fail(s);
			fWritten++;
		}
		for (unsigned lane = 0; lane < 2; lane++) {
			s = ReadLane(lane, &value);
			if (s != B_OK)
				return Fail(s);
			if ((value & 0xc0U) != 0x80U) {
				// Display12/13 WA14018221282: verify and rewrite dropped PHY write.
				s = WriteLane(lane, (value & ~0xc0U) | 0x80U);
				if (s != B_OK)
					return Fail(s);
				s = ReadLane(lane, &value);
				if (s != B_OK)
					return Fail(s);
				if ((value & 0xc0U) != 0x80U)
					return Fail(B_ERROR);
			}
		}
		return B_OK;
	}
	status_t Restore()
	{
		while (fWritten) {
			unsigned lane = fWritten - 1;
			uint32 value;
			status_t s = ReadLane(lane, &value);
			if (s != B_OK)
				return s;
			s = WriteLane(lane, (value & ~0xc0U) | (fSaved[lane] & 0xc0U));
			if (s != B_OK)
				return s;
			s = ReadLane(lane, &value);
			if (s != B_OK)
				return s;
			if ((value & 0xc0U) != (fSaved[lane] & 0xc0U))
				return B_ERROR;
			fWritten--;
		}
		return B_OK;
	}
	bool NeedsCleanup() const
	{
		return fWritten != 0;
	}

private:
	status_t Read(uint32 offset, uint32* value)
	{
		status_t s = fIO.read(fIO.cookie, offset, value);
		return s == B_OK && *value == 0xffffffffU ? B_ERROR : s;
	}
	status_t Select(unsigned lane)
	{
		return fIO.write(fIO.cookie, AlderLakeRegisters::kHipIndex0, lane << ((fPort - 1) * 8));
	}
	status_t ReadLane(unsigned lane, uint32* value)
	{
		status_t s = Select(lane);
		return s == B_OK ? Read(0x1680a0U + (fPort - 1) * 0x1000, value) : s;
	}
	status_t WriteLane(unsigned lane, uint32 value)
	{
		status_t s = Select(lane);
		return s == B_OK ? fIO.write(fIO.cookie, 0x1680a0U + (fPort - 1) * 0x1000, value) : s;
	}
	status_t Fail(status_t cause)
	{
		status_t s = Restore();
		return s == B_OK ? cause : s;
	}
	DekelHdmiLaneMode(const DekelHdmiLaneMode&);
	DekelHdmiLaneMode& operator=(const DekelHdmiLaneMode&);
	AlderLakeTypeCIO fIO;
	unsigned fPort, fWritten;
	uint32 fSaved[2];
};
#endif
