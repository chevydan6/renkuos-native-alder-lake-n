/* SPDX-License-Identifier: MIT */
#ifndef INTEL_EXTREME_ALDER_LAKE_CLONE_PLANE_PROGRAMMER_H
#define INTEL_EXTREME_ALDER_LAKE_CLONE_PLANE_PROGRAMMER_H
#include "AlderLakePlaneClone.h"
#include "AlderLakeTypeCBackend.h"

// Pipe B primary only. Caller owns the display/pipe lease and has validated the
// complete free DDB inventory, framebuffer backing and matching source plan.
// Pipe B must keep running until Restore() has disabled/latch-drained its plane.
class AlderLakeClonePlaneProgrammer {
public:
	AlderLakeClonePlaneProgrammer(const AlderLakeTypeCIO& io, unsigned attempts)
		: fIO(io)
		, fAttempts(attempts)
		, fChanged(0)
		, fEnabled(false)
		, fControl(0)
		, fSurface(0)
		, fUnderrunBefore(0)
		, fUnderrunAfter(0)
	{
	}
	status_t Apply(const AlderLakeClonePlan& p)
	{
		if (NeedsCleanup())
			return B_BUSY;
		if (!fIO.read || !fIO.write || !fIO.pause || !fAttempts || p.ddb != 0x07ff0000U
			|| p.minimumBlocks > 2048 || p.stride != 120 || p.size != 0x0437077f
			|| p.pipeSize != 0x077f0437 || p.color != 0x2000 || (p.surface & 4095)
			|| p.control != 0x94000008U)
			return B_BAD_VALUE;
		status_t s = Read(0x71180, &fControl);
		if (s != B_OK)
			return s;
		if (fControl & 0x80000000U)
			return B_BUSY;
		s = Read(0x7119c, &fSurface);
		if (s != B_OK)
			return s;
		if (fSurface != p.surface)
			return B_BAD_VALUE;
		for (unsigned i = 0; i < 20; i++) {
			s = Read(Offset(i), &fSaved[i]);
			if (s != B_OK)
				return s;
		}
		if (fSaved[19] != 0)
			return B_BUSY;
		s = Read(0x71064, &fUnderrunBefore);
		if (s != B_OK)
			return s;
		// Sticky prior faults would hide a repeated fault of the same type.
		// Refuse this experiment rather than clearing interrupt/debug state.
		if (fUnderrunBefore & 0x3f3f3f3fU)
			return B_BUSY;
		uint32 values[20] = { p.pipeSize, fSaved[1] & ~0x80000000U, 0, fSaved[3] & ~0x80000000U, 0,
			p.stride, p.position, p.size, p.offset, p.color, p.wm0, 0, 0, 0, 0, 0, p.sagv, 0, 0,
			p.ddb };
		for (unsigned i = 0; i < 20; i++) {
			s = fIO.write(fIO.cookie, Offset(i), values[i]);
			if (s != B_OK)
				return Fail(s);
			fChanged |= 1U << i;
		}
		// Linux skl_plane_update_arm: control immediately before surface, because
		// enabling an initially disabled control can self-arm.
		s = fIO.write(fIO.cookie, 0x71180, p.control);
		if (s != B_OK)
			return Fail(s);
		fEnabled = true;
		s = fIO.write(fIO.cookie, 0x7119c, p.surface);
		if (s != B_OK)
			return Fail(s);
		s = WaitFrame();
		if (s != B_OK)
			return Fail(s);
		uint32 value;
		s = Read(0x71180, &value);
		if (s != B_OK)
			return Fail(s);
		if (!(value & 0x80000000U))
			return Fail(B_ERROR);
		s = Read(0x71064, &fUnderrunAfter);
		if (s != B_OK)
			return Fail(s);
		if ((fUnderrunAfter & ~fUnderrunBefore) & 0x3f3f3f3fU)
			return Fail(B_ERROR);
		return B_OK;
	}
	status_t Restore()
	{
		if (fEnabled) {
			status_t s = fIO.write(fIO.cookie, 0x71180, fControl & ~0x80000000U);
			if (s != B_OK)
				return s;
			s = fIO.write(fIO.cookie, 0x7119c, fSurface);
			if (s != B_OK)
				return s;
			s = WaitFrame();
			if (s != B_OK)
				return s;
			fEnabled = false;
		}
		for (unsigned n = 20; n > 5; n--) {
			unsigned i = n - 1;
			if (!(fChanged & (1U << i)))
				continue;
			status_t s = fIO.write(fIO.cookie, Offset(i), fSaved[i]);
			if (s != B_OK)
				return s;
			fChanged &= ~(1U << i);
		}
		// Scaler control first, window size last to arm the saved configuration.
		for (unsigned n = 2; n > 0; n--) {
			unsigned i = n == 2 ? 3 : 1;
			uint32 bits = (1U << i) | (1U << (i + 1));
			if (!(fChanged & bits))
				continue;
			status_t s = fIO.write(fIO.cookie, Offset(i), fSaved[i]);
			if (s != B_OK)
				return s;
			s = fIO.write(fIO.cookie, Offset(i + 1), fSaved[i + 1]);
			if (s != B_OK)
				return s;
			fChanged &= ~bits;
		}
		if (fChanged & 1) {
			status_t s = fIO.write(fIO.cookie, Offset(0), fSaved[0]);
			if (s != B_OK)
				return s;
			fChanged &= ~1U;
		}
		return B_OK;
	}
	bool NeedsCleanup() const
	{
		return fEnabled || fChanged;
	}
	uint32 UnderrunBefore() const
	{
		return fUnderrunBefore;
	}
	uint32 UnderrunAfter() const
	{
		return fUnderrunAfter;
	}

private:
	static uint32 Offset(unsigned i)
	{
		const uint32 offsets[20] = { 0x6101c, 0x68980, 0x68974, 0x68a80, 0x68a74, 0x71188, 0x7118c,
			0x71190, 0x711a4, 0x711cc, 0x71240, 0x71244, 0x71248, 0x7124c, 0x71250, 0x71254,
			0x71258, 0x7125c, 0x71268, 0x7127c };
		return offsets[i];
	}
	status_t Read(uint32 offset, uint32* value)
	{
		status_t s = fIO.read(fIO.cookie, offset, value);
		return s == B_OK && *value == 0xffffffffU ? B_ERROR : s;
	}
	status_t WaitFrame()
	{
		uint32 before;
		status_t s = Read(0x71040, &before);
		if (s != B_OK)
			return s;
		for (unsigned i = 0; i < fAttempts; i++) {
			uint32 value;
			s = Read(0x71040, &value);
			if (s != B_OK)
				return s;
			if (value != before)
				return B_OK;
			fIO.pause(fIO.cookie);
		}
		return B_TIMED_OUT;
	}
	status_t Fail(status_t cause)
	{
		status_t s = Restore();
		return s == B_OK ? cause : s;
	}
	AlderLakeClonePlaneProgrammer(const AlderLakeClonePlaneProgrammer&);
	AlderLakeClonePlaneProgrammer& operator=(const AlderLakeClonePlaneProgrammer&);
	AlderLakeTypeCIO fIO;
	unsigned fAttempts;
	uint32 fChanged;
	bool fEnabled;
	uint32 fControl, fSurface, fSaved[20], fUnderrunBefore, fUnderrunAfter;
};
#endif
