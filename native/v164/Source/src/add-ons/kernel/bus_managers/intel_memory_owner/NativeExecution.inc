// SPDX-License-Identifier: MIT
// Copyright © 2014, 2016 Intel Corporation
// Native integration Copyright (c) 2026 chevydan6
// Ported-from: Linux/v6.6/drivers/gpu/drm/i915/gt/intel_mocs.c
// Ported-from-license: MIT
// Native fixed-workload integration; included inside IntelMemoryOwner.cpp after
// its mapping helpers. All code, ledgers, mappings and callbacks stay in that
// B_KEEP_LOADED image. No pointer into an unloadable bridge is retained.
#include <ACPI.h>
#include <new>
#include "IntelDmarReserved.h"
#include "IntelVtdObservation.h"
#include "IntelN100Gen12TlbInvalidate.h"
#include "IntelN100PpgttTree.h"
#include "native_page_bridge.h"
#include "ExecutionModule.h"
#include "CopyRequestImage.h"
#include "BcsEngine.h"
#include "NativePciPower.h"
#include "OwnedBuffers.h"
#include "RequestLifecycle.h"
#include "BcsRecovery.h"

extern bool gKernelShutdown;
static bool sNativeRenderActive, sNativeRenderInitialized;
static bool NativeRenderRawRead(void*,uint32_t,uint32_t&);
static bool NativeRenderRawWrite(void*,uint32_t,uint32_t);
static bool NativeRenderSafe(void*);
static bool NativeRenderResumeHardware();

static NativeGpu::RequestLifecycle sNativeLifecycle;
static uint32_t sNativeClients;
static status_t sNativeLastStatus=B_OK;
static native_gpu_request_metrics sNativeMetrics, sNativeLastMetrics;
#ifdef NATIVE_RENDER_PROFILE_TIMING
static bigtime_t sNativeRenderVisibleUs;
static uint32_t sNativeRenderVisibleCalls;
#endif
static bool sNativeRecovered,sNativeResetObserved,sNativeRebuild;
static bool sNativeHideCompletion;
static bool sNativeTestTimeout,sNativeTransitionBusy;
static bool sNativeRenderPoolPreparing;
static NativeGpu::BcsRecovery sNativeRecovery;

static native_gpu_copy sNativeCopy;
static uint32_t sNativeExpected[1024];
static bool sNativePageHold;
static bool sNativeReady, sNativeInitialized, sNativeRetired;
static bool sNativeMappingReady, sNativeGroupReusable;
static uint32_t sNativeSequence, sNativeCursor;
// The lifecycle gate is acquired before touching any request backing. Only
// complete retirement + power release permits reuse; failure retains memory.
static native_gpu_execution_report sNativeReport;
static IntelN100PpgttTree sNativeTree;
static NativeGpu::BcsEngine sNativeEngine;
static IntelN100CsbReader sNativeCsb;
static acpi_module_info* sNativeAcpi;
static void* sNativeDmarTable;
static uint8 sNativeDmar[4096];
static IntelDmarReserved sNativeReserved;
static IntelDmarInventory sNativeInventory;
static area_id sNativeDmaAreas[16];
static addr_t sNativeDmaRegisters[16];
enum NativeDmaAdmissionState { NativeDmaUninitialized, NativeDmaChecking,
	NativeDmaReady, NativeDmaFailed };
static NativeDmaAdmissionState sNativeDmaAdmissionState = NativeDmaUninitialized;
static status_t sNativeDmaAdmissionStatus = B_NO_INIT;
static uint32_t* sNativeSource;
static uint32_t* sNativeDestination;
// Bootstrap/inspection uses the same access anchors as native group work.
// Full initial capability admission remains unchanged. Volatile Status/PME
// bits must not spuriously invalidate the forcewake ACK wait. Preserve the
// original independent-of-display cleanup and live mapping/lease checks.
static bool NativeHandshakePciStable(void* data)
{
	auto& context=*(HandshakeContext*)data;
	IntelN100PciSnapshot observed={};
	bool stable=native_gpu_pci_power(ReadConfig,&context.device,context.original,observed);
	mutex_lock(&sLock);
	stable=stable && sObservationPhase==ObservationHandshaking
		&& sObservationLease==context.lease && sRegistersUncached
		&& sResources.registers==context.registers;
	mutex_unlock(&sLock);
	return stable;
}
static bool NativeOwnerPower(GroupContext& context)
{
	auto& h=*context.handshake;
	auto& s=context.safety;s.expected=h.original;s.observed={};
	if(!native_gpu_pci_power(ReadConfig,&h.device,h.original,s.observed)){
		s.pciResult=IntelN100PciPower::Unstable;s.reason=IntelN100ResetSafety::PciChanged;return false;
	}
	s.pciResult=IntelN100PciPower::Success;
	mutex_lock(&sLock);
	bool mapping=sObservationPhase==ObservationHandshaking && sObservationLease==h.lease
		&& sRegistersUncached && sResources.registers==h.registers;
	bool owner=sState.DiagnosticAllowed();mutex_unlock(&sLock);
	if(!mapping || !owner){s.reason=!mapping?IntelN100ResetSafety::Mapping:IntelN100ResetSafety::Owner;return false;}
	return true;
}

// This initial controlled-boot backend admits CPU physical identity ONLY when
// every enumerated remapping unit currently has translation disabled. It never
// disables VT-d or invents an identity map for an enabled IOMMU. Rechecked while
// working, not inferred from the historical observer's cached result.
static bool NativeDmaStillDirect()
{
	// Admission already verified each unit's stable identity and capabilities.
	// Keep this repeated hot-path check to one GSTS read per unit.
	if (sNativeInventory.unitCount > kIntelVtdMaximumUnits)
		return false;
	IntelVtdTranslation translations[kIntelVtdMaximumUnits];
	for (unsigned i=0;i<sNativeInventory.unitCount;i++) {
		if (!sNativeDmaRegisters[i]) return false;
		memory_read_barrier();
		uint32 status = *(const volatile uint32*)
			(sNativeDmaRegisters[i] + 0x1c);
		memory_read_barrier();
		translations[i] = intel_vtd_status_translation(status);
	}
	return intel_vtd_all_disabled(translations, sNativeInventory.unitCount);
}
static bool NativeVtdRead(void* p,uint32_t offset,uint32_t& value)
{
	if (offset!=0 && offset!=8 && offset!=12 && offset!=16 && offset!=20 && offset!=0x1c)
		return false;
	memory_read_barrier();
	value=*(const volatile uint32*)((addr_t)p+offset);
	memory_read_barrier();
	return value!=UINT32_MAX;
}
static status_t NativeDiscoverGpu()
{
	pci_info pci = {};
	OwnerDevice candidate = {};
	bool found = false;
	for (uint32 index = 0; sPCI->get_nth_pci_info(index, &pci) == B_OK;
		index++) {
		if (pci.vendor_id != 0x8086 || pci.device_id != 0x46d1)
			continue;
		if (!OwnerDeviceFromPci(pci, candidate))
			return B_NOT_SUPPORTED;
		found = true;
		break;
	}
	if (!found)
		return B_NOT_SUPPORTED;

	mutex_lock(&sLock);
	status_t status = B_OK;
	if (sDevice.size == 0)
		sDevice = candidate;
	else if (sDevice.bus != candidate.bus || sDevice.device != candidate.device
		|| sDevice.function != candidate.function
		|| sDevice.base != candidate.base || sDevice.size != candidate.size)
		status = B_BUSY;
	mutex_unlock(&sLock);
	return status;
}


// Read-only DMA-domain admission. It does not open the display path or write
// GPU registers, so headless clients can validate a VM before queue support is
// added. Failed partial MMIO mappings are retained and never retried in place.
static status_t NativeDmaAdmitHardware()
{
	status_t status = NativeDiscoverGpu();
	if (status != B_OK)
		return status;
	status=get_module(B_ACPI_MODULE_NAME,(module_info**)&sNativeAcpi);
	if (status!=B_OK) return status;
	status=sNativeAcpi->get_table("DMAR",0,&sNativeDmarTable);
	if (status!=B_OK || !sNativeDmarTable) return status!=B_OK?status:B_BAD_DATA;
	// Public ACPI ABI has no put_table: retain one boot-lifetime reference.
	uint32 length=dmar_u32((const uint8*)sNativeDmarTable+4);
	if (length<48 || length>sizeof(sNativeDmar)) return B_NOT_SUPPORTED;
	memcpy(sNativeDmar,sNativeDmarTable,length);
	if (!intel_dmar_inventory(sNativeDmar,length,&sNativeInventory)
		|| !intel_dmar_reserved(sNativeDmar,length,&sNativeReserved)
		|| !sNativeInventory.unitCount) return B_BAD_DATA;
	bool gpuCovered=false;
	for (unsigned i=0;i<sNativeInventory.unitCount;i++) {
		const auto& unit=sNativeInventory.units[i];
		if (unit.segment!=0 || !unit.registers || (unit.registers&4095)
			|| unit.registers>UINT64_MAX-4095) return B_NOT_SUPPORTED;
		for (unsigned j=0;j<i;j++)
			if (unit.registers==sNativeInventory.units[j].registers) return B_BAD_DATA;
		gpuCovered |= (unit.flags&1)!=0;
		for (unsigned offset=unit.offset+16;offset<unit.offset+unit.length;) {
			const uint8* scope=sNativeDmar+offset;
			if (scope[0]==1 && scope[1]==8 && scope[5]==0 && scope[6]==2 && scope[7]==0)
				gpuCovered=true;
			offset+=scope[1];
		}
	}
	if (!gpuCovered || sDevice.bus!=0 || sDevice.device!=2 || sDevice.function!=0)
		return B_NOT_SUPPORTED;
	for (unsigned i=0;i<sNativeInventory.unitCount;i++) {
		void* address=NULL;
		sNativeDmaAreas[i]=map_physical_memory("native GPU VTd status",
			sNativeInventory.units[i].registers,4096,B_ANY_KERNEL_ADDRESS|B_UNCACHED_MEMORY,
			B_KERNEL_READ_AREA,&address);
		if (sNativeDmaAreas[i]<B_OK) return sNativeDmaAreas[i];
		sNativeDmaRegisters[i]=(addr_t)address;
		if (!address || ((addr_t)address&4095) || (addr_t)address>UINTPTR_MAX-4095)
			return B_BAD_DATA;
		IntelVtdSample sample={};
		if (!intel_vtd_sample(NativeVtdRead,address,sample)
			|| intel_vtd_translation(sample)!=IntelVtdDisabled) return B_NOT_SUPPORTED;
	}
	return NativeDmaStillDirect()?B_OK:B_NOT_SUPPORTED;
}


static status_t NativeDmaAdmit()
{
	mutex_lock(&sLock);
	if (sNativeDmaAdmissionState == NativeDmaReady) {
		mutex_unlock(&sLock);
		return B_OK;
	}
	if (sNativeDmaAdmissionState == NativeDmaChecking) {
		mutex_unlock(&sLock);
		return B_BUSY;
	}
	if (sNativeDmaAdmissionState == NativeDmaFailed) {
		status_t status = sNativeDmaAdmissionStatus;
		mutex_unlock(&sLock);
		return status;
	}
	sNativeDmaAdmissionState = NativeDmaChecking;
	mutex_unlock(&sLock);

	status_t status = NativeDmaAdmitHardware();
	mutex_lock(&sLock);
	sNativeDmaAdmissionStatus = status;
	sNativeDmaAdmissionState = status == B_OK
		? NativeDmaReady : NativeDmaFailed;
	mutex_unlock(&sLock);
	return status;
}
// Shared boot-retained mapping and DMA admission, independent of BCS tables.
static status_t NativeEnsureMapping()
{
	mutex_lock(&sLock);
	bool ready=sNativeMappingReady;
	mutex_unlock(&sLock);
	if(ready)return B_OK;
 status_t status=BeginMappingSet(&sMappingSet);
 if(status!=B_OK)return status;
 mutex_lock(&sLock);sMappingRetained=true;mutex_unlock(&sLock);
 status=NativeDmaAdmit();
	if(status==B_OK){mutex_lock(&sLock);sNativeMappingReady=true;mutex_unlock(&sLock);}
 return status;
}
static bool NativeHold(void*) { if(sNativePageHold)return false;sNativePageHold=true;return true; }
static void NativeDrop(void*) { sNativePageHold=false; }
static bool NativeAllocate(void*,IntelN100PpgttTree::Page& page)
{
	void* cpu=NULL;uint64_t physical=0;
	int32_t area=renku_vm_page_run_create(4096,&cpu,&physical);
	if(area<B_OK)return false;
	page={uint64_t(uint32_t(area))+1,(uint64_t*)cpu,physical};
	// Invalid output remains recorded by the tree; never lose ownership.
	if(!intel_dmar_page_allowed(sNativeReserved,physical))page.dma=UINT64_MAX;
	return true;
}
static bool NativeFree(void*,uint64_t token)
{ return renku_vm_page_run_delete(int32_t(uint32_t(token-1)))==B_OK; }
static bool NativeOffset(GroupContext& context,uint32_t offset)
{
	bool allowed=(offset>=0x22000 && offset<=0x22550)
		|| (offset>=0x4000 && offset<=0x40fc)
		|| (offset>=0x4800 && offset<=0x481c)
		|| (offset>=0xb020 && offset<=0xb09c)
		|| offset==0xcee4 || offset==0xceec || offset==0xcec4;
	return allowed && !(offset&3) && uint64(offset)+4<=context.handshake->device.size
		&& context.handshake->registers<=UINTPTR_MAX-offset-3;
}
static bool NativeRead(void* data,uint32_t offset,uint32_t& value)
{
 if(sNativeRenderActive)return NativeRenderRawRead(data,offset,value);
	auto& context=*(GroupContext*)data;
	if(!NativeOffset(context,offset))return false;
	memory_read_barrier();
	value=*(const volatile uint32*)(context.handshake->registers+offset);
	memory_read_barrier();
	return value!=UINT32_MAX;
}
static bool NativeWrite(void* data,uint32_t offset,uint32_t value)
{
 if(sNativeRenderActive)return NativeRenderRawWrite(data,offset,value);
	auto& context=*(GroupContext*)data;
	if(!NativeOffset(context,offset))return false;
	memory_write_barrier();
	*(volatile uint32*)(context.handshake->registers+offset)=value;
	memory_full_barrier();
	return true;
}
static bool NativeSafe(void* data)
{
 if(sNativeRenderActive)return NativeRenderSafe(data);
	if(gKernelShutdown || !ResetSafe(data) || !NativeDmaStillDirect())return false;
	uint32_t error=0,fault=0;
	if(!NativeRead(data,0x220b0,error) || !NativeRead(data,0xcec4,fault))return false;
	sNativeReport.error_register=error;sNativeReport.fault_register=fault;
	return error==0 && !(fault&1);
}
static bool NativeVisible(void*)
{
	// WB page tables/data and WC GART aliases share the GPU-owned backing.
	// Match the native GART's x86 flush contract before publication; after GPU
	// completion this also invalidates CPU copies before checking BLT output.
	bigtime_t start=system_time();
	asm volatile("mfence; wbinvd; mfence" ::: "memory");
	bigtime_t elapsed=system_time()-start;
	sNativeMetrics.cache_us+=elapsed;++sNativeMetrics.cache_calls;
#ifdef NATIVE_RENDER_PROFILE_TIMING
	if(sNativeRenderActive){sNativeRenderVisibleUs+=elapsed;++sNativeRenderVisibleCalls;}
#endif
	return true;
}
static bool NativeStoreChecked(void* data,uint32_t offset,uint32_t value)
{ return NativeSafe(data) && NativeWrite(data,offset,value) && NativeSafe(data); }
static bool NativeCachePolicy(void* data)
{
	// Linux v6.6 intel_mocs.c::gen12_mocs_table (ADL-P/ADL-N), defaults index2.
	// Intel copyright 2016; MIT. Global control and packed L3 tables are distinct.
	uint32_t control[64],l3[64];
	for(unsigned i=0;i<64;i++){control[i]=0x37;l3[i]=0x30;}
	const uint32_t c[]={0x37,5,5,0x37,0x17,0x17,0x27,0x27,0x77,0x77,
		0x57,0x57,0x67,0x67,0x4005,0x4005,0x60037,0x737,0x337,0x137,0x3b7,0x7b7};
	for(unsigned i=0;i<22;i++){control[i+2]=c[i];l3[i+2]=(i==0 || i>=16 || (i&1))?0x30:0x10;}
	// Entries3..5 precede the repeating UC/WB pairs at6..17.
	l3[3]=l3[5]=0x10;l3[4]=0x30;
	control[48]=0x37;control[49]=5;control[50]=0x37;control[51]=5;
	l3[48]=l3[49]=0x30;l3[50]=l3[51]=0x10;
	control[60]=control[62]=control[63]=0x37;control[61]=5;
	l3[60]=l3[62]=l3[63]=0x10;l3[61]=0x30;
	for(unsigned i=0;i<64;i++)if(!NativeStoreChecked(data,0x4000+4*i,control[i]))return false;
	for(unsigned i=0;i<32;i++)if(!NativeStoreChecked(data,0xb020+4*i,l3[2*i]|(l3[2*i+1]<<16)))return false;
	const uint32_t pat[]={3,1,2,0,3,3,3,3}; // tgl_setup_private_ppat(), same ADL-N path.
	for(unsigned i=0;i<8;i++)if(!NativeStoreChecked(data,0x4800+4*i,pat[i]))return false;
	uint32_t value=0;
	if(!NativeRead(data,0x400c,value) || value!=5
		|| !NativeRead(data,0x480c,value) || value!=0)return false;
	// BCS0/RCS use their Gen12 invalidate registers. The OA workaround choice
	// remains explicit until N100's exact stepping policy is independently
	// confirmed; this preserves the existing bring-up sequence.
	IntelN100Gen12TlbInvalidate::Io invalidateIo={data,NativeSafe,NativeRead,
		NativeWrite,HandshakePause};
	uint32_t invalidate=sNativeRenderActive
		?IntelN100Gen12TlbInvalidate::kRenderRegister
		:IntelN100Gen12TlbInvalidate::kBlitterRegister;
	return IntelN100Gen12TlbInvalidate::Run(invalidateIo,invalidate,true,128)
		==IntelN100Gen12TlbInvalidate::Success;
}
static bool NativeStatus32(void*,uint32_t offset,uint32_t& value)
{
	if(offset!=kN100CsbWrite)return false;
	uint32_t raw=*(const volatile uint32_t*)(sMappingSet.buffers[1].cpu_aperture+offset);
	sNativeReport.csb_tail_raw=raw;
	// Linux process_csb reads this field into u8; upper dword bits are not
	// part of its cursor. Keep the raw word for the actual hardware report.
	value=sNativeHideCompletion?sNativeCursor:uint8_t(raw);
	return true;
}
static bool NativeStatus64(void*,uint32_t offset,uint64_t& value)
{
	if(offset<kN100CsbBuffer || offset>=kN100CsbBuffer+12*8 || (offset&7))return false;
	value=*(const volatile uint64_t*)(sMappingSet.buffers[1].cpu_aperture+offset);
	return true;
}
static bool NativeAcquire(void*) { memory_full_barrier();return true; }
static uint32_t NativeHash(const uint32_t* cpu)
{ uint32_t h=2166136261u;for(unsigned i=0;i<1024;i++)h=(h^cpu[i])*16777619u;return h; }
static bool NativeCollectOutput(void* data)
{
	if(!NativeSafe(data) || !NativeVisible(data))return false;
	auto& r=sNativeReport;
	const volatile uint32_t* result=(const volatile uint32_t*)sMappingSet.buffers[2].cpu_aperture;
	const volatile uint32_t* status=(const volatile uint32_t*)sMappingSet.buffers[1].cpu_aperture;
	r.observed_nonce=result[0];r.observed_complement=result[1];r.observed_sequence=status[0x40];
	r.csb_tail_raw=status[kN100CsbWrite/4];
	for(unsigned i=0;i<4;i++)NativeStatus64(NULL,kN100CsbBuffer+8*i,r.csb_words[i]);
	r.source_hash=NativeHash(sNativeSource);r.destination_hash=NativeHash(sNativeDestination);
	r.copy_matched=0;
	for(unsigned y=0;y<sNativeCopy.height;y++)
		for(unsigned x=0;x<sNativeCopy.width;x++)
			if(sNativeSource[y*(sNativeCopy.source_pitch/4)+x]
				==sNativeDestination[y*(sNativeCopy.destination_pitch/4)+x])r.copy_matched++;
	return NativeRead(data,0x2209c,r.mode);
}
static bool NativeGroupSafe(void* data)
{
	auto& context=*(GroupContext*)data;
	// Same checks as GroupSafe, using the existing diagnostic owner adapter so
	// an actual failed check preserves its PCI/mapping/owner reason and values.
	if(!ResetOwnerPower(context))return false;
	return true;
}
static void NativeCompletionPause(void* data)
{++sNativeMetrics.sleeps;HandshakePause(data);}
static bool NativeCopyWork(void* data,uint64_t deadline)
{
	auto& context=*(GroupContext*)data;
	sNativeReport.stage=6;
	context.resetDeadline=deadline;context.resetLastTime=HandshakeTime(NULL);
	if(!sNativeResetObserved){
		if(!ResetWork(data,deadline))return false;
		sNativeResetObserved=true;
	}
	if(sNativeRebuild){
		sNativeEngine.~BcsEngine();new (&sNativeEngine) NativeGpu::BcsEngine;
		sNativeCursor=0;sNativeInitialized=false;sNativeRebuild=false;
	}
	sNativeReport.reset=B_OK;
	if(!NativeSafe(data))return false;
	sNativeReport.stage=7;
	uint64_t root=0;if(!sNativeTree.Root(root))return false;
	auto& h=*context.handshake;
	NativeGpu::ImageInput in={h.original.identity,uint32_t(uint8_t(h.original.classRevision)),{},
		root,sNativeReport.nonce,sNativeReport.sequence,
		1+(sNativeReport.sequence-1)%0x7fe};
	for(unsigned i=0;i<4;i++)in.ggtt[i]=sMappingSet.buffers[i].ggtt_offset;
	NativeGpu::ImageBuffers cpu={(uint32_t*)sMappingSet.buffers[0].cpu_aperture,
		(uint32_t*)sMappingSet.buffers[1].cpu_aperture,(uint32_t*)sMappingSet.buffers[2].cpu_aperture,
		(uint32_t*)sMappingSet.buffers[3].cpu_aperture};
	NativeGpu::ImageOutput image;
	if(!NativeGpu::BuildCopyRequestImage(in,cpu,image,!sNativeInitialized,sNativeCopy.width,
		sNativeCopy.height,sNativeCopy.source_pitch,sNativeCopy.destination_pitch))return false;
	// The HWSP cursor may become visible before its entry write. Poison only
	// the next two consumed/free slots so wraparound cannot expose old tags.
	for(unsigned i=1;i<=2;i++) {
		unsigned slot=(sNativeCursor+i)%kN100CsbEntries;
		cpu.status[(kN100CsbBuffer+8*slot)/4]=UINT32_MAX;
		cpu.status[(kN100CsbBuffer+8*slot)/4+1]=UINT32_MAX;
	}
	sNativeReport.ring_tail=image.tail;
	sNativeReport.stage=8;
	if(!NativeVisible(data) || (!sNativeInitialized && !NativeCachePolicy(data)))return false;
	sNativeReport.stage=9;
	// Explicitly align native MMIO/software/HWSP cursors at0. This leaves
	// slots1/2 for the observed N100 activation/idle records; slot0 stays poison.
	if(!sNativeInitialized)cpu.status[kN100CsbWrite/4]=0;
	NativeGpu::BcsEngine::IO io={data,HandshakeTime,NativeSafe,NativeRead,NativeWrite,NativeVisible};
	if(!sNativeInitialized) {
		if(!sNativeEngine.Initialize(io,in.identity,in.revision,in.ggtt[1],deadline,0))return false;
		sNativeInitialized=true;
	} else if(!sNativeRetired || !sNativeEngine.Rearm(io,deadline))return false;
	sNativeRetired=false;
	sNativeReport.stage=10;
	bigtime_t published=system_time();
	bool submitted=sNativeEngine.Publish(io,image.descriptor);
	sNativeMetrics.submit_us=system_time()-published;
	if(!submitted)return false;
	sNativeReport.engine=B_OK;
	sNativeReport.stage=11;
	IntelN100CsbReader::Io csb={data,HandshakeTime,NativeSafe,NativeStatus32,
		NativeStatus64,NativeAcquire,NativeCompletionPause,NULL,NULL};
	uint64_t now=HandshakeTime(NULL);
	// Leave time within the held forcewake group's 100ms operation budget for
	// bounded recovery and release. Current successful copies take about 3ms.
	uint64_t waitBudget=deadline>now+20000?deadline-now-20000:0;
	if(waitBudget>20000)waitBudget=20000;
	bool observed=waitBudget && sNativeCsb.Run(csb,sMappingLease,in.tag,waitBudget,2048,sNativeCursor);
	sNativeMetrics.wait_us=sNativeCsb.LastReport().elapsed;
	sNativeMetrics.polls=sNativeCsb.LastReport().polls;
	if(!observed){
		auto error=sNativeCsb.LastReport().error;
		sNativeReport.status=error==IntelN100CsbReader::Deadline
			|| error==IntelN100CsbReader::PollLimit?B_TIMED_OUT:B_IO_ERROR;
		NativeCollectOutput(data);
		return false;
	}
	sNativeReport.csb=B_OK;
	sNativeReport.activation=sNativeCsb.LastReport().events.raw[0];
	sNativeReport.completion=sNativeCsb.LastReport().events.raw[1];
	sNativeReport.stage=12;
	if(!NativeCollectOutput(data))return false;
	if(sNativeReport.observed_nonce!=in.nonce || sNativeReport.observed_complement!=~in.nonce
		|| sNativeReport.observed_sequence!=in.sequence)return false;
	sNativeReport.stage=13;
	if(sNativeReport.copy_matched!=sNativeReport.copy_words)return false;
	// Verify untouched destination bytes as well as the copied rectangle.
	for(unsigned i=0;i<1024;i++)if(sNativeDestination[i]!=sNativeExpected[i])return false;
	uint32_t mode=0;
	if(!NativeRead(data,0x2209c,mode) || !(mode&0x200) || !NativeSafe(data))return false;
	sNativeReport.mode=mode;
	// CSB switched to idle, matching post-flush breadcrumb and complete data,
	// then engine-idle/error/owner checks: no GPU access to this context remains.
	// Keep its mappings pinned, and preserve the consumed CSB tail (i915 process_csb software head).
	sNativeCursor=sNativeCsb.LastReport().tail;
	sNativeRetired=true;
	sNativeReport.stage=14;
	return true;
}
static bool NativeRecoverySafe(void* data)
{return ResetSafe(data) && NativeDmaStillDirect();}
static bool NativeRecoveryWrite(void* data,uint32_t offset,uint32_t value)
{
	// Preserve the cold-reset adapter unchanged. The active reset adds the
	// Intel catastrophic-error acknowledge, inaccessible to ordinary submits.
	if(offset==0x220d0 && value==0x00040004){
		auto& context=*(GroupContext*)data;
		if(!ResetAccessAllowed(context,offset))return false;
		memory_write_barrier();
		*(volatile uint32_t*)(context.handshake->registers+offset)=value;
		memory_full_barrier();return true;
	}
	return ResetWrite(data,offset,value);
}
static bool NativeResetEngine(void* data,uint64_t deadline)
{
	auto& context=*(GroupContext*)data;
	context.resetDeadline=deadline;context.resetLastTime=HandshakeTime(NULL);
	// Recovery is attempted while this group's forcewake ledger is still Held
	// and its operation deadline is live. A failed group cannot be reused later
	// merely by reconstructing its software ledger.
	sNativeRecovery.~BcsRecovery();new (&sNativeRecovery) NativeGpu::BcsRecovery;
	NativeGpu::BcsRecovery::IO io={data,HandshakeTime,NativeRecoverySafe,ResetRead,
		NativeRecoveryWrite,HandshakePause};
	bool reset=sNativeRecovery.Run(io)==NativeGpu::BcsRecovery::Ok;
	const auto& report=sNativeRecovery.LastReport();
	sNativeMetrics.recovery_stage=report.stage;sNativeMetrics.recovery_error=report.error;
	sNativeMetrics.reset_rounds=report.resetRounds;
	if(!reset || !NativeRecoverySafe(data))return false;
	// This adapter owns BCS0, not the full GT error domain. Do not clear a
	// shared fault that could belong to another engine. Persistent device errors
	// leave admission Lost even if the BCS reset itself completed.
	uint32_t fault=0,error=0;
	if(!NativeRead(data,0xcec4,fault))return false;
	if((fault&1)
		|| !NativeRead(data,0x220b0,error) || error || !NativeRecoverySafe(data))return false;
	return true;
}
static bool NativeWork(void* data,uint64_t deadline)
{
	if(NativeCopyWork(data,deadline))return true;
	if(sNativeReport.status==B_ERROR)sNativeReport.status=B_IO_ERROR;
	if(!sNativeResetObserved || !NativeResetEngine(data,deadline))return false;
	sNativeRecovered=true;
	return true; // permit normal power release; the copy itself remains failed
}
static status_t RunNativeCopy(const native_gpu_copy* copy,const uint32_t* source,
	uint32_t* destination,native_gpu_execution_report* output)
{
	if(!output)return B_BAD_VALUE;
	*output={};output->version=1;output->status=B_BAD_VALUE;
	if(copy && (!source || !destination || source==destination
		|| !NativeGpu::ValidCopy(copy->width,copy->height,copy->source_pitch,copy->destination_pitch)))
		return B_BAD_VALUE;
	// Competing clients wait boundedly outside the device lock. The active
	// request remains synchronous; an interrupted waiter has published nothing.
	bigtime_t queued=system_time();
	NativeGpu::RequestLifecycle::Admission admission;
	for(;;){
		mutex_lock(&sLock);
		if(sNativeRenderPoolPreparing){
			mutex_unlock(&sLock);
			output->status=B_BUSY;
			return B_BUSY;
		}
		if(gKernelShutdown)sNativeLifecycle.Freeze(NativeGpu::RequestLifecycle::Shutdown);
		admission=sNativeSequence==UINT32_MAX?NativeGpu::RequestLifecycle::Unavailable
			:sNativeLifecycle.Begin();
		if(admission!=NativeGpu::RequestLifecycle::Busy || system_time()-queued>=250000)break;
		mutex_unlock(&sLock);
		status_t wait=snooze(1000);
		if(wait!=B_OK){output->status=wait;return wait;}
	}
	if(admission!=NativeGpu::RequestLifecycle::Accepted){
		output->status=admission==NativeGpu::RequestLifecycle::Busy?B_BUSY:B_DEV_NOT_READY;
		mutex_unlock(&sLock);return output->status;
	}
	// All accepted exits, including allocation/bootstrap failures, must close
	// admission or prove retirement. No CPU pointer survives this scope.
	struct RequestScope {
		bigtime_t start=system_time();
		bool recovered=false;
		~RequestScope() {
			mutex_lock(&sLock);
			sNativeLastStatus=sNativeReport.status;
			sNativeMetrics.total_us=system_time()-start;
			sNativeLastMetrics=sNativeMetrics;
			sNativeLifecycle.Finish(sNativeReport.status==B_OK,recovered);
			mutex_unlock(&sLock);
		}
	} requestScope;
	sNativeMetrics={};sNativeMetrics.queue_us=system_time()-queued;sNativeRecovered=false;
	sNativeHideCompletion=sNativeTestTimeout;sNativeTestTimeout=false;
	sNativeCopy=copy?*copy:native_gpu_copy{1,2,1024,1,4096,4096,{}};
	++sNativeSequence;
	if(sNativeSequence==NativeGpu::kPoison)++sNativeSequence;
	sNativeReport={};sNativeReport.version=1;sNativeReport.status=B_ERROR;
	sNativeReport.mapping=sNativeReport.dma=sNativeReport.tables=sNativeReport.bootstrap
		=sNativeReport.group=sNativeReport.reset=sNativeReport.engine=sNativeReport.csb=B_ERROR;
	mutex_unlock(&sLock);
	auto& r=sNativeReport;
	r.stage=1;
	if(!sNativeReady) {
	r.mapping=NativeEnsureMapping();
 if(r.mapping!=B_OK){*output=r;return r.status;}
 r.dma=B_OK;
	r.stage=3;
	IntelN100PpgttTree::Backend backend={NULL,NativeHold,NativeDrop,NativeAllocate,NativeFree};
	if(!sNativeTree.Build(backend,0x200000,2,3,3,IntelN100DirectoryUncached)){
		*output=r;return r.status;
	}
	r.tables=B_OK;r.pages=sNativeTree.RecordedPages();
	IntelN100PpgttTree::Page page={};
	if(!sNativeTree.Describe(8,page)){*output=r;return r.status;}
	sNativeSource=(uint32_t*)page.cpu;
	if(!sNativeTree.Describe(9,page)){*output=r;return r.status;}
	sNativeDestination=(uint32_t*)page.cpu;
	sNativeReady=true;
	}
	r.mapping=r.dma=r.tables=B_OK;r.pages=sNativeTree.RecordedPages();r.retained=1;
	r.nonce=(uint32_t(system_time())^sNativeSequence)|1;
	if(r.nonce==NativeGpu::kPoison || ~r.nonce==NativeGpu::kPoison)r.nonce^=0x915;
	r.sequence=sNativeSequence;r.copy_words=sNativeCopy.width*sNativeCopy.height;
	// CPU -> GPU: copy only from kernel-owned, session-locked staging. The
	// publication path flushes WB data and WC request stores with NativeVisible.
	for(unsigned i=0;i<1024;i++){
		sNativeSource[i]=copy?source[i]:r.nonce^(0x9e3779b9u*i);
		sNativeDestination[i]=copy?destination[i]:NativeGpu::kPoison;
		sNativeExpected[i]=sNativeDestination[i];
	}
	for(unsigned y=0;y<sNativeCopy.height;y++)
		for(unsigned x=0;x<sNativeCopy.width;x++)
			sNativeExpected[y*(sNativeCopy.destination_pitch/4)+x]=sNativeSource[y*(sNativeCopy.source_pitch/4)+x];
	r.stage=4;
	IntelN100PciSnapshot original={};
	if(IntelN100PciPower::Capture(ReadConfig,&sDevice,sDevice.base,sDevice.size,original)
		!=IntelN100PciPower::Success){*output=r;return r.status;}
	r.identity=original.identity;r.revision=uint8_t(original.classRevision);
	mutex_lock(&sLock);
	if(sObservationBlocked || sObservationPhase!=ObservationIdle || (sGroupAttempted && !sNativeGroupReusable)
		|| !sState.DiagnosticAllowed()) {mutex_unlock(&sLock);*output=r;return B_BUSY;}
	// Previous group is recreated only after its successful release and retirement.
	if(sNativeGroupReusable){sGroup.~IntelN100ForcewakeGroup();new (&sGroup) IntelN100ForcewakeGroup;}
	sNativeGroupReusable=false;
	sNativeCsb.~IntelN100CsbReader();new (&sNativeCsb) IntelN100CsbReader;
	sGroupAttempted=true;sObservationPhase=ObservationHandshaking;
	sObservationLease=sMappingLease;sObservationSnapshot=original;
	sNativeExecutionActive=true;
	mutex_unlock(&sLock);
	uint32 mediaFuse=0;
	HandshakeContext h={sDevice,original,sMappingLease,sResources.registers,NULL,&mediaFuse,false,0,0};
	IntelN100Forcewake::IO io={&h,HandshakeTime,HandshakeRead,HandshakeWrite,
		HandshakePciStable,HandshakeLive,HandshakePause};
	r.stage=5;
	r.bootstrap=sForcewake.RunWithInspection(io,InspectInventory)==IntelN100Forcewake::Ok?B_OK:B_ERROR;
	bool success=false;
	GroupContext context={&h,{},0,0,{}};
	if(r.bootstrap==B_OK && NativeOwnerPower(context)
		&& intel_n100_reset_domains(original.identity,uint8(original.classRevision),mediaFuse,context.plan)) {
		IntelN100ForcewakeGroup::IO groupIO={&context,HandshakeTime,NativeGroupSafe,GroupRead,GroupWrite,HandshakePause};
		r.group=sGroup.Run(groupIO,original.identity,uint8(original.classRevision),mediaFuse,NativeWork)
			==IntelN100ForcewakeGroup::Ok?B_OK:B_ERROR;
		bool released=r.group==B_OK && NativeOwnerPower(context) && NativeDmaStillDirect();
		sNativeGroupReusable=released;
		success=released && r.stage==14;
		requestScope.recovered=released && sNativeRecovered;
	}
	r.bootstrap_stage=sForcewake.LastReport().stage;r.bootstrap_error=sForcewake.LastReport().error;
	r.group_stage=sGroup.LastReport().stage;r.group_error=sGroup.LastReport().error;
	r.reset_stage=sBcsReset.LastReport().stage;r.reset_error=sBcsReset.LastReport().error;
	r.safety_reason=context.safety.reason;r.safety_phase=context.safety.phase;r.safety_domain=context.safety.domain;
	r.pci_result=context.safety.pciResult;
	r.expected_command=context.safety.expected.command;r.observed_command=context.safety.observed.command;
	r.expected_status=context.safety.expected.status;r.observed_status=context.safety.observed.status;
	r.expected_pm=context.safety.expected.pmControl;r.observed_pm=context.safety.observed.pmControl;
	r.group_domain=sGroup.LastReport().domain;
	for(unsigned i=0;i<sGroup.LastReport().count;i++){
		r.group_reads+=sGroup.LastReport().domains[i].reads;
		r.group_writes+=sGroup.LastReport().domains[i].writes;
	}
	if(r.stage>=9){
		r.engine_stage=sNativeEngine.LastReport().stage;r.engine_error=sNativeEngine.LastReport().error;
		if(r.stage>=10)r.load_attempted=sNativeEngine.LastReport().loadAttempted;
	}
	r.csb_error=sNativeCsb.LastReport().error;
	mutex_lock(&sLock);
	if(success || requestScope.recovered){
		sObservationPhase=ObservationIdle;sObservationLease=0;
		if(success)r.status=B_OK;
		else{sNativeRebuild=true;sNativeRetired=true;}
	}
	else{sObservationPhase=ObservationUnknown;sObservationBlocked=true;}
	// Never RetireObservation(): this transaction uses the mapping lease/pin,
	// not a second observation lease. Both request backing and code stay alive.
	*output=r;
	status_t status=r.status;
	if(success){
		// GPU -> CPU: NativeCollectOutput invalidated CPU caches after ordered
		// completion. Only full retirement + power release exposes new data.
		if(copy)memcpy(destination,sNativeDestination,kNativeBufferBytes);
	}
	mutex_unlock(&sLock);
	return status;
}
static status_t RunNativeExecution(native_gpu_execution_report* output)
{ return RunNativeCopy(NULL,NULL,NULL,output); }
static status_t NativeLifecycleStatus(native_gpu_lifecycle_report* output)
{
	if(!output)return B_BAD_VALUE;
	mutex_lock(&sLock);
	*output={1,uint32_t(sNativeLifecycle.Current()),sNativeClients,sNativeSequence,
		sNativeLastStatus,0,sNativeLifecycle.Generation(),sNativeLifecycle.Completed(),
		sNativeLifecycle.Failed(),sNativeLastMetrics};
	mutex_unlock(&sLock);return B_OK;
}
static void NativeSessionOpened()
{mutex_lock(&sLock);++sNativeClients;mutex_unlock(&sLock);}
static void NativeSessionClosed()
{mutex_lock(&sLock);if(sNativeClients)--sNativeClients;mutex_unlock(&sLock);}
static bool NativeResumeHardware()
{
	// A cold device has no published backing. First submission still performs
	// full initial admission. Existing backing needs a real reset before any
	// context/HWSP rewrite, even though this boundary does not put the OS in S3.
	if(!NativeRenderResumeHardware())return false;
	if(!sNativeReady)return true;
	IntelN100PciSnapshot original={};
	if(IntelN100PciPower::Capture(ReadConfig,&sDevice,sDevice.base,sDevice.size,original)
		!=IntelN100PciPower::Success || !NativeDmaStillDirect())return false;
	mutex_lock(&sLock);
	bool allowed=!sObservationBlocked && sObservationPhase==ObservationIdle
		&& (!sGroupAttempted || sNativeGroupReusable) && sState.DiagnosticAllowed();
	if(!allowed){mutex_unlock(&sLock);return false;}
	sGroup.~IntelN100ForcewakeGroup();new (&sGroup) IntelN100ForcewakeGroup;
	sNativeGroupReusable=false;
	sGroupAttempted=true;sObservationPhase=ObservationHandshaking;
	sObservationLease=sMappingLease;sObservationSnapshot=original;sNativeExecutionActive=true;
	mutex_unlock(&sLock);
	uint32 mediaFuse=0;
	HandshakeContext h={sDevice,original,sMappingLease,sResources.registers,NULL,&mediaFuse,false,0,0};
	IntelN100Forcewake::IO io={&h,HandshakeTime,HandshakeRead,HandshakeWrite,
		HandshakePciStable,HandshakeLive,HandshakePause};
	GroupContext context={&h,{},0,0,{}};
	bool success=false;
	if(sForcewake.RunWithInspection(io,InspectInventory)==IntelN100Forcewake::Ok
		&& NativeOwnerPower(context)
		&& intel_n100_reset_domains(original.identity,uint8(original.classRevision),mediaFuse,context.plan)){
		IntelN100ForcewakeGroup::IO groupIO={&context,HandshakeTime,NativeGroupSafe,GroupRead,GroupWrite,HandshakePause};
		success=sGroup.Run(groupIO,original.identity,uint8(original.classRevision),mediaFuse,NativeResetEngine)
			==IntelN100ForcewakeGroup::Ok && NativeOwnerPower(context) && NativeDmaStillDirect();
	}
	mutex_lock(&sLock);
	sNativeExecutionActive=false;
	if(success){
		sNativeGroupReusable=true;
		sObservationPhase=ObservationIdle;sObservationLease=0;
		sNativeRebuild=true;sNativeRetired=true;sNativeResetObserved=true;
	}else{sObservationPhase=ObservationUnknown;sObservationBlocked=true;}
	mutex_unlock(&sLock);return success;
}
static status_t NativeLifecycleTransition(uint32_t action)
{
	using L=NativeGpu::RequestLifecycle;
	if(action<NATIVE_GPU_QUIESCE || action>NATIVE_GPU_TEST_TIMEOUT)return B_BAD_VALUE;
	mutex_lock(&sLock);
	if(sNativeTransitionBusy || sNativeRenderPoolPreparing){
		mutex_unlock(&sLock);return B_BUSY;
	}
	sNativeTransitionBusy=true;
	struct TransitionScope {
		~TransitionScope(){mutex_lock(&sLock);sNativeTransitionBusy=false;mutex_unlock(&sLock);}
	} transitionScope;
	if(action==NATIVE_GPU_RESUME){
		if(sNativeLifecycle.Current()!=L::Suspended || gKernelShutdown){
			mutex_unlock(&sLock);return B_DEV_NOT_READY;
		}
		mutex_unlock(&sLock);
		bool validated=NativeResumeHardware();
		mutex_lock(&sLock);bool resumed=sNativeLifecycle.Resume(validated);
		mutex_unlock(&sLock);return resumed?B_OK:B_DEV_NOT_READY;
	}
	if(action==NATIVE_GPU_TEST_TIMEOUT){
		bool ready=sNativeLifecycle.Current()==L::Cold || sNativeLifecycle.Current()==L::Ready;
		if(ready && !gKernelShutdown)sNativeTestTimeout=true;
		mutex_unlock(&sLock);return ready && !gKernelShutdown?B_OK:B_DEV_NOT_READY;
	}
	L::State target=action==NATIVE_GPU_SHUTDOWN?L::Shutdown:L::Suspended;
	bool frozen=sNativeLifecycle.Freeze(target);
	mutex_unlock(&sLock);
	if(!frozen)return B_DEV_NOT_READY;
	bigtime_t start=system_time();
	for(;;){
		mutex_lock(&sLock);L::State state=sNativeLifecycle.Current();mutex_unlock(&sLock);
		if(state!=L::Quiescing)return state==target?B_OK:B_DEV_NOT_READY;
		if(system_time()-start>=250000)return B_TIMED_OUT;
		status_t wait=snooze(1000);if(wait!=B_OK)return wait;
	}
}
static native_gpu_execution_module sNativeExecutionModule={
	{NATIVE_GPU_EXECUTION_MODULE,B_KEEP_LOADED,ObservationOperations},RunNativeExecution,RunNativeCopy,
	NativeLifecycleStatus,NativeSessionOpened,NativeSessionClosed,NativeLifecycleTransition
};

#include "NativeRender.inc"
