/*
 * Copyright 2026 RenkuOS GPU Development.
 * Distributed under the terms of the MIT License.
 */
#ifndef INTEL_EXTREME_ALDER_LAKE_HDMI_SEQUENCE_H
#define INTEL_EXTREME_ALDER_LAKE_HDMI_SEQUENCE_H

#include "AlderLakeDisplayRegisters.h"
#include "AlderLakeDisplayPower.h"
#include "AlderLakeHdmiPipe.h"
#include "AlderLakeHdmiPowerPrerequisites.h"
#include "DekelHdmiPllProgrammer.h"
#include "DekelHdmiSignalProgrammer.h"
#include "DekelHdmiLaneMode.h"
#include "TypeCFiaLaneCount.h"
#include "DisplayPipeLease.h"
#include "TypeCHdmiBuffer.h"
#include "TypeCHdmiClock.h"
#include "TypeCHdmiTranscoderProgrammer.h"
#include "TypeCPortLease.h"

struct AlderLakeHdmiDdiFailure {
	uint32 values[7];
	uint32 validMask;
	uint32 attemptedMask;
	uint32 sentinelMask;
	status_t readStatus[7];
};

// Experimental orchestration. The caller must validate the device, firmware
// port mapping and signal preset; prepare pipe timings; hold display-core
// power, the exclusive port and pipe leases, and a shared lock for all
// register transactions. No MMIO backend or mode-setting hook is installed.
class AlderLakeHdmiSequence {
public:
	AlderLakeHdmiSequence(const AlderLakeTypeCIO& io, TypeCPowerWell& well, TypeCPortLease& lease,
		unsigned tcPort, unsigned pipe, unsigned attempts)
		: fWell(well)
		, fLease(lease)
		, fBackend(io, well, tcPort, attempts)
		, fPower(fBackend.LifecycleOps(), true)
		, fFia(io, tcPort), fPll(io, tcPort, attempts)
		, fClock(io, tcPort)
		, fLaneMode(io, tcPort), fTranscoder(io, pipe)
		, fSignal(io, tcPort)
		, fBuffer(io, tcPort, attempts)
		, fPort(tcPort)
		, fPipe(pipe)
		, fStarted(false)
		, fIO(io)
		, fPipeStage(NULL)
		, fPipeLease(NULL)
		, fDisplayPower(NULL)
		, fStage("idle"), fDdiFailure()
	{
	}

	status_t Begin(uint32 pixelClockKHz, uint32 referenceKHz, unsigned preset,
		bool loadgenWorkaround, bool positiveHSync, bool positiveVSync, bool laneReversal,
		AlderLakeHdmiPipe* pipeStage = NULL, const AlderLakeHdmiTiming* timing = NULL,
		DisplayPipeLease* pipeLease = NULL, AlderLakeDisplayPower* displayPower = NULL,
		bool dviCompatible = false)
	{
		fStage = "validation";
		fDdiFailure.validMask = fDdiFailure.attemptedMask = fDdiFailure.sentinelMask = 0;
		if (fStarted || fLease.IsHeld() || fPower.NeedsCleanup() || fPll.NeedsCleanup()
			|| fFia.NeedsCleanup() || fClock.NeedsCleanup() || fLaneMode.NeedsCleanup()
			|| fTranscoder.NeedsCleanup() || fSignal.NeedsCleanup()
			|| fBuffer.NeedsCleanup())
			return B_BUSY;
		if ((dviCompatible && pixelClockKHz > 165000) || fPort < 1 || fPort > 4
			|| fWell.Port() != fPort || fLease.Port() != fPort || fPipe > 2)
			return B_BAD_VALUE;
		if ((pipeStage == NULL) != (timing == NULL) || (pipeStage == NULL) != (pipeLease == NULL)
			|| (pipeStage == NULL) != (displayPower == NULL))
			return B_BAD_VALUE;
		if (pipeStage != NULL) {
			if (pipeStage->PipeIndex() != fPipe || pipeStage->NeedsCleanup()
				|| pipeLease->PipeIndex() != fPipe || pipeLease->IsHeld()
				|| displayPower->Port() != fPort || displayPower->PipeIndex() != fPipe
				|| displayPower->NeedsCleanup())
				return B_BUSY;
		}
		DekelHdmiPllPlan pllPlan;
		TypeCHdmiTranscoderPlan transPlan;
		DekelHdmiSignalPlan signalPlan;
		status_t status = BuildDekelHdmiPllPlan(pixelClockKHz, referenceKHz, &pllPlan);
		if (status != B_OK)
			return status;
		status = BuildAlderLakeMobileTypeCHdmiPlan(
			fPort, 8, positiveHSync, positiveVSync, &transPlan, dviCompatible);
		if (status != B_OK)
			return status;
		status = BuildDekelHdmiSignalPlan(preset, pixelClockKHz, loadgenWorkaround, &signalPlan);
		if (status != B_OK)
			return status;

		fStage = "port lease";
		status = fLease.Acquire();
		if (status != B_OK)
			return status;
		fStarted = true;
		fPipeStage = pipeStage;
		fPipeLease = pipeLease;
		if (fPipeLease != NULL) {
			fStage = "pipe lease";
			status = fPipeLease->Acquire();
			if (status != B_OK) {
				fPipeStage = NULL;
				fPipeLease = NULL;
				return Fail(status);
			}
		}
		fDisplayPower = displayPower;
		if (fDisplayPower != NULL) {
			fStage = "display power";
			status = fDisplayPower->AcquireParents();
			if (status != B_OK)
				return Fail(status);
		}
		fStage = "AUX/PHY ownership";
		status = fPower.Acquire();
		if (status != B_OK)
			return Fail(status);
		fStage = "FIA lane count";
		status = fFia.Apply();
		if (status != B_OK) return Fail(status);
		fStage = "Dekel PLL";
		status = fPll.Program(pllPlan);
		if (status != B_OK)
			return Fail(status);
		fStage = "port clock";
		status = fClock.Enable();
		if (status != B_OK)
			return Fail(status);
		if (fDisplayPower != NULL) {
			fStage = "DDI IO power";
			status = fDisplayPower->AcquireDdiIo();
			if (status != B_OK) {
				CaptureDdiFailure();
				return Fail(status);
			}
			status = CheckAlderLakeHdmiPowerPrerequisites(fIO, fPort, fPipe);
			if (status != B_OK)
				return Fail(status);
		}
		fStage = "legacy PHY lane mode";
		status = fLaneMode.Apply();
		if (status != B_OK) return Fail(status);
		if (fPipeStage != NULL) {
			fStage = "pipe timing";
			status = fPipeStage->Prepare(*timing);
			if (status != B_OK)
				return Fail(status);
		}
		fStage = "transcoder configure";
		status = fTranscoder.Configure(transPlan);
		if (status != B_OK)
			return Fail(status);
		fStage = "transcoder function";
		status = fTranscoder.Enable();
		if (status != B_OK)
			return Fail(status);
		if (fPipeStage != NULL) {
			fStage = "pipe enable";
			status = fPipeStage->Enable();
			if (status != B_OK)
				return Fail(status);
		}
		fStage = "PHY signal";
		status = fSignal.Apply(preset, pixelClockKHz, loadgenWorkaround);
		if (status != B_OK)
			return Fail(status);
		fStage = "DDI buffer";
		status = fBuffer.Enable(laneReversal);
		if (status != B_OK)
			return Fail(status);
		return B_OK;
	}

	status_t End()
	{
		if (!fStarted)
			return B_OK;
		// Stop on cleanup failure so dependent power and clock resources
		// stay held until the caller can retry the remaining cleanup.
		status_t status = fBuffer.Release();
		if (status != B_OK)
			return status;
		status = fSignal.Restore();
		if (status != B_OK)
			return status;
		if (fPipeStage != NULL) {
			status = fPipeStage->Release();
			if (status != B_OK)
				return status;
			fPipeStage = NULL;
		}
		status = fTranscoder.Release();
		if (status != B_OK)
			return status;
		status = fLaneMode.Restore();
		if (status != B_OK) return status;
		if (fDisplayPower != NULL) {
			status = fDisplayPower->ReleaseDdiIo();
			if (status != B_OK)
				return status;
		}
		status = fClock.Release();
		if (status != B_OK)
			return status;
		status = fPll.Release();
		if (status != B_OK)
			return status;
		status = fFia.Restore();
		if (status != B_OK) return status;
		status = fPower.Release();
		if (status != B_OK)
			return status;
		if (fDisplayPower != NULL) {
			status = fDisplayPower->Release();
			if (status != B_OK)
				return status;
			fDisplayPower = NULL;
		}
		if (fPipeLease != NULL) {
			status = fPipeLease->Release();
			if (status != B_OK)
				return status;
			fPipeLease = NULL;
		}
		status = fLease.Release();
		if (status != B_OK)
			return status;
		fStarted = false;
		return B_OK;
	}

	bool NeedsCleanup() const
	{
		return fStarted;
	}
	uint32 FiaInitialValue() const { return fFia.InitialValue(); }
	const AlderLakeHdmiDdiFailure& DdiFailure() const { return fDdiFailure; }
	const char* Stage() const
	{
		return fStage;
	}

private:
	// Only called after successful parent/AUX acquisition, PLL and clock setup.
	// Preserve evidence before cleanup removes power. No banked PHY access.
	void CaptureDdiFailure()
	{
		const uint32 offsets[] = {AlderLakeRegisters::kTypeCStatusBase + (fPort - 1) * 4,
			AlderLakeRegisters::kTypeCBufferControlBase + (fPort - 1) * 0x100, 0x46038U + (fPort - 1) * 8,
			0x4610cU + (fPort - 1) * 4, 0x164280U, AlderLakeRegisters::kAuxPowerDriver, fPort <= 2 ? 0x1638c0U : 0x16e8c0U};
		for (unsigned i = 0; i < 7; i++) {
			uint32 value = 0;
			fDdiFailure.attemptedMask |= 1U << i;
			status_t status = fIO.read(fIO.cookie, offsets[i], &value);
			fDdiFailure.readStatus[i] = status;
			fDdiFailure.values[i] = value;
			if (status == B_OK) {
				if (value == 0xffffffffU) fDdiFailure.sentinelMask |= 1U << i;
				else fDdiFailure.validMask |= 1U << i;
			}
		}
	}
	status_t Fail(status_t cause)
	{
		status_t cleanup = End();
		return cleanup == B_OK ? cause : cleanup;
	}
	AlderLakeHdmiSequence(const AlderLakeHdmiSequence&);
	AlderLakeHdmiSequence& operator=(const AlderLakeHdmiSequence&);
	TypeCPowerWell& fWell;
	TypeCPortLease& fLease;
	AlderLakeTypeCBackend fBackend;
	TypeCPowerLifecycle fPower;
	TypeCFiaLaneCount fFia;
	DekelHdmiPllProgrammer fPll;
	TypeCHdmiClock fClock;
	DekelHdmiLaneMode fLaneMode;
	TypeCHdmiTranscoderProgrammer fTranscoder;
	DekelHdmiSignalProgrammer fSignal;
	TypeCHdmiBuffer fBuffer;
	unsigned fPort, fPipe;
	bool fStarted;
	AlderLakeTypeCIO fIO;
	AlderLakeHdmiPipe* fPipeStage;
	DisplayPipeLease* fPipeLease;
	AlderLakeDisplayPower* fDisplayPower;
	const char* fStage;
	AlderLakeHdmiDdiFailure fDdiFailure;
};

#endif
