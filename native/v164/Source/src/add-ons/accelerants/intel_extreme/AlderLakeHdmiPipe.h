/* SPDX-License-Identifier: MIT */
#ifndef INTEL_EXTREME_ALDER_LAKE_HDMI_PIPE_H
#define INTEL_EXTREME_ALDER_LAKE_HDMI_PIPE_H
#include "AlderLakeDisplayRegisters.h"
#include "AlderLakeTypeCBackend.h"

struct AlderLakeHdmiTiming {
	uint32 hDisplay;
	uint32 hSyncStart;
	uint32 hSyncEnd;
	uint32 hTotal;
	uint32 vDisplay;
	uint32 vSyncStart;
	uint32 vSyncEnd;
	uint32 vTotal;
};
// Injected-I/O pipe stage. Caller owns the pipe, power domains and global
// modesetting lock. Refuses active firmware pipes; never disables an unowned
// pipe. Transcoder function and port clocks must precede Enable(), while the
// DDI buffer must be disabled before Release(). PIPE_MISC must agree with the
// RGB8 DVI transcoder. Failed cleanup retains the saved state for a retry.
class AlderLakeHdmiPipe {
public:
	AlderLakeHdmiPipe(const AlderLakeTypeCIO& io, unsigned pipe, unsigned attempts)
		: fIO(io)
		, fPipe(pipe)
		, fAttempts(attempts)
		, fSavedControl(0)
		, fSavedMisc(0)
		, fMiscWritten(false)
		, fWrittenTimings(0)
		, fPrepared(false)
		, fEnabled(false)
	{
	}

	status_t Prepare(const AlderLakeHdmiTiming& timing)
	{
		if (NeedsCleanup())
			return B_BUSY;
		if (fPipe > 2 || fAttempts == 0 || !fIO.read || !fIO.write || !fIO.pause
			|| !IsValidTiming(timing.hDisplay, timing.hSyncStart, timing.hSyncEnd, timing.hTotal)
			|| !IsValidTiming(timing.vDisplay, timing.vSyncStart, timing.vSyncEnd, timing.vTotal))
			return B_BAD_VALUE;
		status_t status = Read(ControlRegister(), &fSavedControl);
		if (status != B_OK)
			return status;
		if (fSavedControl & (kPipeEnable | kPipeActive))
			return B_BUSY;
		status = Read(MiscRegister(), &fSavedMisc);
		if (status != B_OK)
			return status;
		for (unsigned i = 0; i < 6; i++) {
			status = Read(TimingRegister(i), &fSavedTimings[i]);
			if (status != B_OK)
				return status;
		}
		// Hardware order: horizontal total, blank, sync; vertical total,
		// blank, sync. The blanking interval begins at the visible edge.
		uint32 values[6] = {
			PackTiming(timing.hDisplay, timing.hTotal),
			PackTiming(timing.hDisplay, timing.hTotal),
			PackTiming(timing.hSyncStart, timing.hSyncEnd),
			PackTiming(timing.vDisplay, timing.vTotal),
			PackTiming(timing.vDisplay, timing.vTotal),
			PackTiming(timing.vSyncStart, timing.vSyncEnd)
		};
		for (unsigned i = 0; i < 6; i++) {
			status = fIO.write(fIO.cookie, TimingRegister(i), values[i]);
			if (status != B_OK)
				return Fail(status);
			fWrittenTimings++;
		}
		// PIPE_MISC BPC is independent of TRANS_DDI_FUNC_CTL. ADLP value
		// 4 in bits 7:5 means 12bpc, not 8bpc. Set RGB, 8bpc and no
		// dithering before enabling the owned inactive pipe. Linux
		// intel_display_regs.h PIPE_MISC documents these exact fields.
		status = fIO.write(fIO.cookie, MiscRegister(), fSavedMisc & ~Rgb8FormatMask());
		if (status != B_OK)
			return Fail(status);
		fMiscWritten = true;
		uint32 misc;
		status = Read(MiscRegister(), &misc);
		if (status != B_OK || (misc & Rgb8FormatMask()) != 0)
			return Fail(status != B_OK ? status : B_ERROR);
		status = fIO.write(fIO.cookie, ControlRegister(), fSavedControl & ~kInterlaceMask);
		if (status != B_OK)
			return Fail(status);
		fPrepared = true;
		return B_OK;
	}

	status_t Enable()
	{
		if (!fPrepared || fEnabled)
			return B_BAD_VALUE;
		status_t status = fIO.write(fIO.cookie, ControlRegister(), (fSavedControl & ~kInterlaceMask) | kPipeEnable);
		if (status != B_OK)
			return status;
		fEnabled = true;
		status = WaitForActiveState(true);
		return status == B_OK ? status : Fail(status);
	}

	status_t Release()
	{
		if (fEnabled) {
			status_t status = fIO.write(fIO.cookie, ControlRegister(), fSavedControl & ~kInterlaceMask);
			if (status != B_OK)
				return status;
			status = WaitForActiveState(false);
			if (status != B_OK)
				return status;
			fEnabled = false;
		}
		if (fPrepared) {
			status_t status = fIO.write(fIO.cookie, ControlRegister(), fSavedControl);
			if (status != B_OK)
				return status;
			fPrepared = false;
		}
		if (fMiscWritten) {
			uint32 misc;
			status_t status = Read(MiscRegister(), &misc);
			if (status != B_OK)
				return status;
			status = fIO.write(fIO.cookie, MiscRegister(),
				(misc & ~Rgb8FormatMask()) | (fSavedMisc & Rgb8FormatMask()));
			if (status != B_OK)
				return status;
			status = Read(MiscRegister(), &misc);
			if (status != B_OK || (misc & Rgb8FormatMask()) != (fSavedMisc & Rgb8FormatMask()))
				return status != B_OK ? status : B_ERROR;
			fMiscWritten = false;
		}
		while (fWrittenTimings) {
			unsigned i = fWrittenTimings - 1;
			status_t status = fIO.write(fIO.cookie, TimingRegister(i), fSavedTimings[i]);
			if (status != B_OK)
				return status;
			fWrittenTimings--;
		}
		return B_OK;
	}
	unsigned PipeIndex() const
	{
		return fPipe;
	}
	bool NeedsCleanup() const
	{
		return fPrepared || fEnabled || fWrittenTimings || fMiscWritten;
	}

private:
	static const uint32 kPipeEnable = 1U << 31;
	static const uint32 kPipeActive = 1U << 30;
	static const uint32 kInterlaceMask = 7U << 21;

	static bool IsValidTiming(uint32 a, uint32 b, uint32 c, uint32 d)
	{
		return a > 0 && a <= b && b < c && c <= d && d <= 65536;
	}
	static uint32 PackTiming(uint32 low, uint32 high)
	{
		return ((high - 1) << 16) | (low - 1);
	}
	uint32 TimingRegister(unsigned i) const
	{
		return AlderLakeRegisters::kPipeTimingBase + fPipe * 0x1000U + i * 4;
	}
	static uint32 Rgb8FormatMask()
	{
		// YUV420 enable/full blend, output YUV, BPC, dither enable/type.
		// Preserve all other fields, including inherited firmware bit24.
		return (3U << 26) | (1U << 11) | (7U << 5) | (7U << 2);
	}
	uint32 MiscRegister() const
	{
		return AlderLakeRegisters::kPipeMiscBase + fPipe * 0x1000U;
	}
	uint32 ControlRegister() const
	{
		return AlderLakeRegisters::kPipeControlBase + fPipe * 0x1000U;
	}
	status_t Read(uint32 offset, uint32* value)
	{
		status_t status = fIO.read(fIO.cookie, offset, value);
		return status == B_OK && *value == 0xffffffffU ? B_ERROR : status;
	}
	status_t WaitForActiveState(bool enabled)
	{
		for (unsigned i = 0; i < fAttempts; i++) {
			uint32 value;
			status_t status = Read(ControlRegister(), &value);
			if (status != B_OK)
				return status;
			if (bool(value & kPipeActive) == enabled)
				return B_OK;
			fIO.pause(fIO.cookie);
		}
		return B_TIMED_OUT;
	}
	status_t Fail(status_t cause)
	{
		status_t status = Release();
		return status == B_OK ? cause : status;
	}
	AlderLakeHdmiPipe(const AlderLakeHdmiPipe&);
	AlderLakeHdmiPipe& operator=(const AlderLakeHdmiPipe&);
	AlderLakeTypeCIO fIO;
	unsigned fPipe;
	unsigned fAttempts;
	uint32 fSavedControl;
	uint32 fSavedTimings[6];
	uint32 fSavedMisc;
	bool fMiscWritten;
	unsigned fWrittenTimings;
	bool fPrepared;
	bool fEnabled;
};
#endif
