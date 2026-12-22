/* SPDX-License-Identifier: MIT */
#ifndef INTEL_EXTREME_ALDER_LAKE_HDMI_CONTEXT_H
#define INTEL_EXTREME_ALDER_LAKE_HDMI_CONTEXT_H
#include "AlderLakeDisplayRegisters.h"
#include "AlderLakeCloneMmio.h"
#include "AlderLakeClonePlaneProgrammer.h"
#include "AlderLakeHdmiFirmware.h"
#include "AlderLakeHdmiSequence.h"
#include "AlderLakeTypeCMmio.h"

// Per-port diagnostic raster context. All methods require accelerant_lock.
// Owns persistent pipe/port leases and shared power references. Raster start
// enables no planes; an optional validated Finish stage clones the primary.
// Caller validates firmware, mapping,
// mode flags and sink timing before construction.
class AlderLakeHdmiContext {
public:
	AlderLakeHdmiContext(volatile uint8* base, size_t bytes, intel_shared_info& shared,
		const AlderLakeHdmiFirmware& firmware, unsigned pipe)
		: fFirmware(firmware)
		, fPipeIndex(pipe)
		, fShared(shared)
		, fMmio(base, bytes, firmware.tcPort, pipe, true)
		, fIO(fMmio.Ops())
		, fWell(WellOps(this), firmware.tcPort, 500)
		, fPortLease(&shared.type_c_port_leases, firmware.tcPort)
		, fPipeLease(&shared.display_pipe_leases, pipe)
		, fDisplayPower(fIO, shared.display_power_references, &shared.display_power_owned_requests,
			  firmware.tcPort, pipe, 500)
		, fPipe(fIO, pipe, 500)
		, fSequence(fIO, fWell, fPortLease, firmware.tcPort, pipe, 500)
		, fCloneMmio(base, bytes)
		, fCloneIO(fCloneMmio.Ops())
		, fClone(fCloneIO, 10000)
		, fCloneRequested(false)
		, fCloneAllocationBytes(0)
		, fActive(false)
		, fConfigured(false)
		, fStopping(false)
		, fHSync(false)
		, fVSync(false)
		, fStage("idle")
	{
	}
	status_t Start(const AlderLakeHdmiTiming& timing, bool hsync, bool vsync)
	{
		fStage = "prior cleanup";
		if (fActive || fStopping || fSequence.NeedsCleanup())
			return B_BUSY;
		if (fPipeIndex > 2 || fFirmware.tcPort < 1 || fFirmware.tcPort > 4)
			return B_BAD_VALUE;
		// Inspect only already-powered pipe registers. Do not touch an active
		// firmware pipe or any plane/cursor that may fetch memory.
		fStage = "parent power";
		uint32 main, dc;
		status_t s = fIO.read(fIO.cookie, AlderLakeRegisters::kMainPowerDriver, &main);
		if (s != B_OK)
			return s;
		s = fIO.read(fIO.cookie, AlderLakeRegisters::kDcStateEnable, &dc);
		if (s != B_OK)
			return s;
		uint32 states = 1U | (1U << 2) | (1U << (2 * (fPipeIndex + 5)));
		if (main == 0xffffffffU || dc == 0xffffffffU || (main & states) != states
			|| (dc & 0x2000000bU))
			return B_BUSY;
		fStage = "pipe disabled";
		uint32 control;
		s = fIO.read(fIO.cookie, AlderLakeRegisters::kPipeControlBase + fPipeIndex * 0x1000U, &control);
		if (s != B_OK)
			return s;
		if (control & 0xc0000000U)
			return B_BUSY;
		fStage = "all planes disabled";
		for (unsigned plane = 0; plane < 7; plane++) {
			s = fIO.read(fIO.cookie, AlderLakeRegisters::kPrimaryPlaneControlBase + fPipeIndex * 0x1000U
				+ plane * 0x100U, &control);
			if (s != B_OK)
				return s;
			if (control == 0xffffffffU || (control & 0x80000000U))
				return B_BUSY;
		}
		fStage = "cursor disabled";
		s = fIO.read(fIO.cookie, AlderLakeRegisters::kCursorControlBase + fPipeIndex * 0x1000U, &control);
		if (s != B_OK)
			return s;
		if (control == 0xffffffffU || (control & 0x3fU))
			return B_BUSY;
		s = fSequence.Begin(fFirmware.pixelClockKHz, fFirmware.referenceKHz, fFirmware.preset,
			fFirmware.loadgenWorkaround, hsync, vsync, fFirmware.laneReversal, &fPipe, &timing,
			&fPipeLease, &fDisplayPower, true);
		fStage = fSequence.Stage();
		if (s == B_OK) {
			fActive = true;
			fConfigured = true;
			fTiming = timing;
			fHSync = hsync;
			fVSync = vsync;
		} else if (fSequence.NeedsCleanup())
			fStopping = true;
		return s;
	}
	status_t Stop()
	{
		fStopping = true;
		status_t s = fClone.Restore();
		if (s != B_OK)
			return s;
		s = fSequence.End();
		if (s == B_OK) {
			fActive = false;
			fStopping = false;
		}
		return s;
	}
	status_t Resume()
	{
		if (fStopping)
			return B_BUSY;
		if (fActive)
			return B_OK;
		if (!fConfigured)
			return B_ERROR;
		status_t status = Start(fTiming, fHSync, fVSync);
		if (status == B_OK && fCloneRequested)
			status = EnableClone(fCloneAllocationBytes);
		return status;
	}
	bool IsActive() const
	{
		return fActive && !fStopping;
	}
	bool NeedsCleanup() const
	{
		return fClone.NeedsCleanup() || fSequence.NeedsCleanup();
	}
	status_t EnableClone(uint32 allocationBytes)
	{
		fStage = "desktop validation";
		if (!IsActive() || fPipeIndex != 1 || fClone.NeedsCleanup())
			return B_BUSY;
		uint32 main, dc;
		status_t status = fIO.read(fIO.cookie, AlderLakeRegisters::kMainPowerDriver, &main);
		if (status != B_OK)
			return status;
		status = fIO.read(fIO.cookie, AlderLakeRegisters::kDcStateEnable, &dc);
		if (status != B_OK || dc != 0 || main == 0xffffffffU)
			return B_BUSY;
		uint32 powered = 0;
		for (unsigned pipe = 0; pipe < 4; pipe++) {
			uint32 state = 1U << (2 * (pipe + 5));
			if ((main & (state | 1U)) == (state | 1U))
				powered |= 1U << pipe;
		}
		if ((powered & 3) != 3)
			return B_BUSY;
		fCloneMmio.SetPoweredPipes(powered);
		// Wait for the source surface/stride update from this modeset to latch.
		status = WaitSourceFrame();
		if (status != B_OK)
			return status;
		const display_mode& mode = fShared.current_mode;
		if (fShared.bits_per_pixel != 32 || mode.virtual_width != 1920
			|| mode.virtual_height != 1080 || fShared.bytes_per_row != 7680
			|| allocationBytes != 7680U * 1080U || !fShared.frame_buffer
			|| (addr_t)fShared.frame_buffer < (addr_t)fShared.graphics_memory
			|| (addr_t)fShared.frame_buffer - (addr_t)fShared.graphics_memory
				!= fShared.frame_buffer_offset)
			return B_BAD_VALUE;
		AlderLakeCloneInput in = { };
		in.frameBufferOffset = fShared.frame_buffer_offset;
		in.allocationBytes = allocationBytes;
		in.apertureBytes = fShared.graphics_memory_size;
		in.width = 1920;
		in.height = 1080;
		in.bytesPerRow = fShared.bytes_per_row;
		in.targetPixelCeilKHz = fFirmware.pixelClockKHz + 1;
#ifdef RENKUOS_N100_NATIVE_CLONE
		in.nativeClone = fFirmware.nativeClone;
#endif
		fStage = "desktop source plane";
		const uint32 offsets[] = { AlderLakeRegisters::kPrimaryPlaneControlBase, 0x701cc, 0x70188, 0x7018c, 0x70190,
			0x701a4, 0x7019c,
			0x70240, 0x70258, AlderLakeRegisters::kPipeTimingBase, 0x61000, 0x6000c, 0x6100c, 0x6001c };
		uint32* fields[] = { &in.sourceControl, &in.sourceColor, &in.sourceStride,
			&in.sourcePosition, &in.sourceSize, &in.sourceOffset, &in.sourceSurface, &in.sourceWm0,
			&in.sourceSagv, &in.sourceHTotal, &in.targetHTotal, &in.sourceVTotal, &in.targetVTotal,
			&in.sourcePipeSize };
		for (unsigned i = 0; i < B_COUNT_OF(offsets); i++) {
			status = CloneRead(offsets[i], fields[i]);
			if (status != B_OK)
				return status;
		}
		fStage = "desktop clock proof";
		uint32 cfg0, cfg1, pll, ssc, m, n, clock, trans;
		if (CloneRead(0x46010, &pll) != B_OK || (pll & 0xcc000000U) != 0xcc000000U
			|| CloneRead(0x164284, &cfg0) != B_OK || CloneRead(0x164288, &cfg1) != B_OK
			|| CloneRead(0x164b10, &ssc) != B_OK || (ssc & 0x200U) || CloneRead(0x60040, &m) != B_OK
			|| CloneRead(0x60044, &n) != B_OK || CloneRead(0x164280, &clock) != B_OK
			|| (clock & (3U | (1U << 10))) || CloneRead(0x60400, &trans) != B_OK
			|| (trans & 0xff700000U) != 0x8a000000U)
			return B_BAD_VALUE;
		status = DecodeAlderLakeComboPixelFloor(cfg0, cfg1, fFirmware.referenceKHz, m & 0xffffffU,
			n & 0xffffffU, &in.sourcePixelFloorKHz);
		if (status != B_OK)
			return status;
#ifdef RENKUOS_N100_NATIVE_CLONE
		if (in.nativeClone) {
			fStage = "native clock proof";
			if (cfg0 != 0xb555a5 || cfg1 != 0x88 || (m & 0xffffffU) != 0x41cac
				|| (n & 0xffffffU) != 0x80000)
				return B_BAD_VALUE;
			fStage = "native timing proof";
			if (!AlderLakeCloneTimingsMatch(in))
				return B_BAD_VALUE;
		}
#endif
		fStage = "desktop DDB routing";
		status = CloneRead(0x4438c, &in.mbusControl);
		if (status != B_OK)
			return status;
		uint32 dbox;
		if (CloneRead(0x7103c, &dbox) != B_OK || (dbox & 0x01ffff0fU) != 0x01038804U)
			return B_BAD_VALUE;
		const uint32 dbuf[] = { 0x45008, 0x44fe8, 0x44300, 0x44304 };
		for (unsigned i = 0; i < 4; i++) {
			uint32 value;
			status = CloneRead(dbuf[i], &value);
			if (status != B_OK)
				return status;
			if ((value & 0xc0000000U) == 0xc0000000U)
				in.poweredSlices |= 1U << i;
		}
		in.ddbCount = 32;
		for (unsigned pipe = 0; pipe < 4; pipe++) {
			if (!(powered & (1U << pipe)))
				continue;
			uint32 control;
			status = CloneRead(AlderLakeRegisters::kPipeControlBase + pipe * 0x1000, &control);
			if (status != B_OK)
				return status;
			if (control & 0x80000000U)
				in.activePipes |= 1U << pipe;
			status = CloneRead(0x7017c + pipe * 0x1000, &in.ddb[pipe * 8 + 7]);
			if (status != B_OK)
				return status;
			for (unsigned plane = 0; plane < 7; plane++) {
				status
					= CloneRead(0x7027c + pipe * 0x1000 + plane * 0x100, &in.ddb[pipe * 8 + plane]);
				if (status != B_OK)
					return status;
				if (pipe == 1) {
					status = CloneRead(AlderLakeRegisters::kPrimaryPlaneControlBase + pipe * 0x1000 + plane * 0x100, &control);
					if (status != B_OK || (control & 0x80000000U))
						return B_BUSY;
				}
			}
		}
#ifdef RENKUOS_N100_NATIVE_CLONE
		if (in.nativeClone)
			fStage = "native plane and watermark proof";
#endif
		AlderLakeClonePlan plan;
		status = BuildAlderLakeClonePlan(in, &plan);
		if (status != B_OK)
			return status;
		fStage = "desktop plane programming";
		status = fClone.Apply(plan);
		if (status != B_OK && fClone.NeedsCleanup())
			fStopping = true;
		if (status == B_OK) {
			fCloneRequested = true;
			fCloneAllocationBytes = allocationBytes;
		}
		return status;
	}
#ifdef RENKUOS_N100_NATIVE_CLONE
	bool NativeClone() const
	{
		return fFirmware.nativeClone;
	}
#endif
	uint32 CloneUnderrunBefore() const
	{
		return fClone.UnderrunBefore();
	}
	uint32 CloneUnderrunAfter() const
	{
		return fClone.UnderrunAfter();
	}
	uint32 PowerFailureRegister() const
	{
		return fDisplayPower.FailureRegister();
	}
	uint32 PowerFailureValue() const
	{
		return fDisplayPower.FailureValue();
	}
	uint32 PowerFailureMask() const
	{
		return fDisplayPower.FailureMask();
	}
	uint32 PowerFailureExpected() const
	{
		return fDisplayPower.FailureExpected();
	}
	uint32 FiaInitialValue() const
	{
		return fSequence.FiaInitialValue();
	}
	const AlderLakeHdmiDdiFailure& DdiFailure() const
	{
		return fSequence.DdiFailure();
	}
	const char* Stage() const
	{
		return fStage;
	}

private:
	status_t CloneRead(uint32 offset, uint32* value)
	{
		status_t status = fCloneIO.read(fCloneIO.cookie, offset, value);
		return status == B_OK && *value == 0xffffffffU ? B_ERROR : status;
	}
	status_t WaitSourceFrame()
	{
		uint32 before;
		status_t status = CloneRead(0x70040, &before);
		if (status != B_OK)
			return status;
		for (unsigned i = 0; i < 10000; i++) {
			uint32 value;
			status = CloneRead(0x70040, &value);
			if (status != B_OK)
				return status;
			if (value != before)
				return B_OK;
			fCloneIO.pause(fCloneIO.cookie);
		}
		return B_TIMED_OUT;
	}
	static status_t WellRead(void* p, uint32* value)
	{
		AlderLakeHdmiContext& c = *(AlderLakeHdmiContext*)p;
		return c.fIO.read(c.fIO.cookie, AlderLakeRegisters::kAuxPowerDriver, value);
	}
	static status_t WellWrite(void* p, uint32 value)
	{
		AlderLakeHdmiContext& c = *(AlderLakeHdmiContext*)p;
		return c.fIO.write(c.fIO.cookie, AlderLakeRegisters::kAuxPowerDriver, value);
	}
	static void Pause(void* p)
	{
		AlderLakeHdmiContext& c = *(AlderLakeHdmiContext*)p;
		c.fIO.pause(c.fIO.cookie);
	}
	static TypeCPowerWellOps WellOps(void* cookie)
	{
		TypeCPowerWellOps ops = { cookie, WellRead, WellWrite, Pause };
		return ops;
	}
	AlderLakeHdmiContext(const AlderLakeHdmiContext&);
	AlderLakeHdmiContext& operator=(const AlderLakeHdmiContext&);
	AlderLakeHdmiFirmware fFirmware;
	unsigned fPipeIndex;
	intel_shared_info& fShared;
	AlderLakeTypeCMmio fMmio;
	AlderLakeTypeCIO fIO;
	TypeCPowerWell fWell;
	TypeCPortLease fPortLease;
	DisplayPipeLease fPipeLease;
	AlderLakeDisplayPower fDisplayPower;
	AlderLakeHdmiPipe fPipe;
	AlderLakeHdmiSequence fSequence;
	AlderLakeCloneMmio fCloneMmio;
	AlderLakeTypeCIO fCloneIO;
	AlderLakeClonePlaneProgrammer fClone;
	bool fCloneRequested;
	uint32 fCloneAllocationBytes;
	bool fActive, fConfigured, fStopping, fHSync, fVSync;
	AlderLakeHdmiTiming fTiming;
	const char* fStage;
};
#endif
