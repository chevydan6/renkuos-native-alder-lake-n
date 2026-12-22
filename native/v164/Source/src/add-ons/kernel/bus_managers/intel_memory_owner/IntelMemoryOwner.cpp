// SPDX-License-Identifier: MIT
#include <IntelMemoryOwner.h>
#include <IntelApertureLeaseState.h>
#include <KernelExport.h>
#include <PCI.h>
#include <kernel/lock.h>

// Deliberately one retained N100 record. v7 adds a single-use reset observation;
// no GPU publication or in-place recovery of uncertain ownership is exposed.
static mutex sLock;
static mutex sBufferLock;
static IntelApertureLeaseState sState;
static agp_gart_module_info* sGART;
static pci_module_info* sPCI;
static aperture_id sAperture = -1;
static intel_memory_owner_resources sResources;
struct OwnerDevice {
	uint8 bus, device, function;
	uint64 base, size;
};
static OwnerDevice sDevice;
static bool sRegistersUncached;
// One observation, sharing the memory owner's Request slot. All transitions
// require sLock. The operation pin spans admission through final PCI recheck.
enum ObservationPhase { ObservationIdle, ObservationChecking, ObservationActive,
	ObservationEnding, ObservationReading, ObservationHandshaking, ObservationUnknown };
static ObservationPhase sObservationPhase = ObservationIdle;
static bool sObservationBlocked;
static uint64 sObservationLease;
static IntelApertureLeaseState::Operation sObservationPin;
static IntelN100PciSnapshot sObservationSnapshot;
static IntelN100Forcewake sForcewake;
static IntelN100Forcewake::Report sHandshakeReport;
static IntelN100ForcewakeGroup sGroup;
static IntelN100ForcewakeGroup::Report sGroupReport;
static IntelN100Forcewake::Report sGroupBootstrapReport;
static bool sGroupAttempted;
static IntelN100BcsReset sBcsReset;
static IntelN100BcsReset::Report sResetReport;
static IntelN100ResetSafety sResetSafety;


static status_t
Status(IntelApertureLeaseState::Result result)
{
	switch (result) {
		case IntelApertureLeaseState::Success: return B_OK;
		case IntelApertureLeaseState::Busy: return B_BUSY;
		case IntelApertureLeaseState::Exhausted: return B_NO_MEMORY;
		default: return B_BAD_VALUE;
	}
}

// A ticket is ended under the owner mutex on every return path. Backend calls
// occur without this mutex; the pin and permanent module retain their targets.
class Operation {
public:
	Operation(uint64 lease, IntelApertureLeaseState::Access access)
		: fCanRetainBacking(access == IntelApertureLeaseState::Allocate
			|| access == IntelApertureLeaseState::Free),
		  fFailed(true)
	{
		mutex_lock(&sLock);
		fStatus = Status(sState.BeginOperation(lease, access, fTicket));
		mutex_unlock(&sLock);
	}
	~Operation()
	{
		if (fStatus != B_OK)
			return;
		mutex_lock(&sLock);
		sState.EndOperation(fTicket, fCanRetainBacking && fFailed);
		mutex_unlock(&sLock);
	}
	status_t InitCheck() const { return fStatus; }
	void Succeeded() { fFailed = false; }
private:
	Operation(const Operation&) = delete;
	Operation& operator=(const Operation&) = delete;
	IntelApertureLeaseState::Operation fTicket;
	status_t fStatus;
	bool fCanRetainBacking;
	bool fFailed;
};

static status_t
Query(uint64 lease, aperture_info* info)
{
	Operation operation(lease, IntelApertureLeaseState::Query);
	if (operation.InitCheck() != B_OK)
		return operation.InitCheck();
	if (info == NULL)
		return B_BAD_VALUE;
	return sGART->get_aperture_info(sAperture, info);
}

static status_t
Allocate(uint64 lease, size_t size, size_t alignment, uint32 flags,
	addr_t* base, phys_addr_t* physical)
{
	Operation operation(lease, IntelApertureLeaseState::Allocate);
	if (operation.InitCheck() != B_OK)
		return operation.InitCheck();
	status_t status = sGART->allocate_memory(sAperture, size, alignment,
		flags, base, physical);
	if (status == B_OK)
		operation.Succeeded();
	return status;
}

static status_t
Free(uint64 lease, addr_t base)
{
	Operation operation(lease, IntelApertureLeaseState::Free);
	if (operation.InitCheck() != B_OK)
		return operation.InitCheck();
	status_t status = sGART->free_memory(sAperture, base);
	if (status == B_OK)
		operation.Succeeded();
	return status;
}

static status_t
FinishDisplay(uint64 lease, bool initialized)
{
	mutex_lock(&sLock);
	status_t result = Status(sState.FinishInitialization(lease, initialized));
	mutex_unlock(&sLock);
	return result;
}


static bool
OwnerDeviceFromPci(const pci_info& pci, OwnerDevice& output)
{
	if (pci.vendor_id != 0x8086 || pci.device_id != 0x46d1
		|| pci.revision != 0)
		return false;
	phys_addr_t base = pci.u.h0.base_registers[0];
	uint64 size = pci.u.h0.base_register_sizes[0];
	if ((pci.u.h0.base_register_flags[0] & PCI_address_type)
		== PCI_address_type_64) {
		base |= (uint64)pci.u.h0.base_registers[1] << 32;
		size |= (uint64)pci.u.h0.base_register_sizes[1] << 32;
	}
	if ((pci.u.h0.base_register_flags[0] & PCI_address_space) != 0
		|| base == 0 || (base & (B_PAGE_SIZE - 1)) != 0 || size == 0
		|| (size & (B_PAGE_SIZE - 1)) != 0 || size > SIZE_MAX
		|| base > UINT64_MAX - size)
		return false;
	output = { pci.bus, pci.device, pci.function, base, size };
	return true;
}

static status_t NativeRcsDisplayClosing(uint64_t lease);
static status_t
ReleaseDisplay(uint64 lease)
{
	status_t nativeClose=NativeRcsDisplayClosing(lease);
	if(nativeClose!=B_OK)return nativeClose;
	mutex_lock(&sLock);
	IntelApertureLeaseState::Result release = sState.Release(lease);
	if (release == IntelApertureLeaseState::Busy)
		release = sState.AbortInitialization(lease);
	status_t result = Status(release);
	mutex_unlock(&sLock);
	// Success means lease revocation, including aborted initialization.
	// Existing operation tickets still retain their pins until completion.
	// Last close is not scanout-idle evidence. Keep MMIO, GART and backing.
	return result;
}

static status_t
BeginDisplay(uint8 bus, uint8 device, uint8 function, uint64* lease,
	intel_memory_owner_resources* resources)
{
	if (lease == NULL || resources == NULL)
		return B_BAD_VALUE;
	// Copy identity from our own PCI module reference, not driver storage.
	pci_info pci;
	bool found = false;
	for (uint32 index = 0; sPCI->get_nth_pci_info(index, &pci) == B_OK; index++) {
		if (pci.bus == bus && pci.device == device && pci.function == function) {
			found = true;
			break;
		}
	}
	OwnerDevice gpuDevice;
	if (!found || !OwnerDeviceFromPci(pci, gpuDevice))
		return B_NOT_SUPPORTED;

	uint64 id = 0;
	mutex_lock(&sLock);
	status_t status = Status(sState.BeginInitialization(id));
	mutex_unlock(&sLock);
	if (status != B_OK)
		return status;

	// Initializing prevents concurrent acquire/release. The lease is not
	// returned until every required resource is owned by this module.
	addr_t apertureBase = 0;
	sAperture = sGART->map_aperture(bus, device, function, 0, &apertureBase);
	if (sAperture < B_OK)
		status = sAperture;
	else
		status = Query(id, &sResources.aperture);

	if (status == B_OK) {
		void* address = NULL;
		sResources.registers_area = map_physical_memory("intel owner mmio",
			gpuDevice.base, (size_t)gpuDevice.size,
			B_ANY_KERNEL_ADDRESS | B_UNCACHED_MEMORY,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA | B_CLONEABLE_AREA,
			&address);
		if (sResources.registers_area < B_OK)
			status = sResources.registers_area;
		else {
			sResources.registers = (addr_t)address;
			sRegistersUncached = true;
			mutex_lock(&sLock);
			if (sDevice.size == 0) {
				sDevice = gpuDevice;
				// Publish the PCI identity before FinishDisplay exposes Ready.
			} else if (sDevice.bus != gpuDevice.bus
				|| sDevice.device != gpuDevice.device
				|| sDevice.function != gpuDevice.function
				|| sDevice.base != gpuDevice.base
				|| sDevice.size != gpuDevice.size)
				status = B_BUSY;
			mutex_unlock(&sLock);
		}
	}
	if (status != B_OK) {
		// No guessed teardown of inherited scanout or partial acquisition.
		FinishDisplay(id, false);
		ReleaseDisplay(id);
		return status;
	}
	*resources = sResources;
	*lease = id;
	return B_OK;
}

// PCI calls are outside sLock. The context is a module-owned local copy,
// never a pointer to the graphics driver's storage or user-supplied BDF.
static bool
ReadConfig(void* context, uint16_t offset, uint8_t size, uint32_t& value)
{
	OwnerDevice& device = *(OwnerDevice*)context;
	value = sPCI->read_pci_config(device.bus, device.device, device.function,
		offset, size);
	// This API has no transport status. The helper rejects raw all-ones reads.
	return true;
}

// Caller holds sLock. This retires bookkeeping, not hardware or backing.
static void
RetireObservation(bool failed)
{
	if (failed)
		sObservationBlocked = true;
	sState.Release(sObservationLease);
	sState.EndOperation(sObservationPin, false);
	sObservationLease = 0;
	sObservationPhase = ObservationIdle;
}

static status_t
BeginObservationPhase(uint64* lease, IntelN100PciSnapshot* output,
	ObservationPhase admittedPhase)
{
	if (lease == NULL || output == NULL)
		return B_BAD_VALUE;
	OwnerDevice device;
	mutex_lock(&sLock);
	if (sObservationBlocked || sObservationPhase != ObservationIdle) {
		mutex_unlock(&sLock);
		return B_BUSY;
	}
	status_t status = Status(sState.AcquireRequest(sObservationLease));
	if (status == B_OK) {
		status = Status(sState.BeginOperation(sObservationLease,
			IntelApertureLeaseState::Query, sObservationPin));
		if (status != B_OK) {
			sState.Release(sObservationLease);
			sObservationLease = 0;
			sObservationBlocked = true;
		}
	}
	if (status != B_OK) {
		mutex_unlock(&sLock);
		return status;
	}
	sObservationPhase = ObservationChecking;
	device = sDevice;
	mutex_unlock(&sLock);

	IntelN100PciSnapshot snapshot = {};
	IntelN100PciPower::Result result = IntelN100PciPower::Capture(ReadConfig,
		&device, device.base, device.size, snapshot);
	mutex_lock(&sLock);
	if (result != IntelN100PciPower::Success || !sState.DiagnosticAllowed()) {
		RetireObservation(true);
		mutex_unlock(&sLock);
		dprintf("intel_memory_owner: observation admission failed: pci=%u\n",
			(unsigned)result);
		return B_ERROR;
	}
	sObservationSnapshot = snapshot;
	sObservationPhase = admittedPhase;
	// Private kernel outputs, no user copy while holding the owner mutex.
	*output = snapshot;
	*lease = sObservationLease;
	mutex_unlock(&sLock);
	return B_OK;
}

static status_t
BeginObservation(uint64* lease, IntelN100PciSnapshot* output)
{
	return BeginObservationPhase(lease, output, ObservationActive);
}

static status_t
FinishObservation(uint64 lease, ObservationPhase expectedPhase, bool readFailed)
{
	OwnerDevice device;
	IntelN100PciSnapshot original;
	mutex_lock(&sLock);
	if (lease == 0 || lease != sObservationLease
		|| sObservationPhase != expectedPhase) {
		mutex_unlock(&sLock);
		return B_BAD_VALUE;
	}
	sObservationPhase = ObservationEnding;
	device = sDevice;
	original = sObservationSnapshot;
	mutex_unlock(&sLock);

	IntelN100PciSnapshot snapshot = {};
	IntelN100PciPower::Result result = IntelN100PciPower::Capture(ReadConfig,
		&device, device.base, device.size, snapshot);
	mutex_lock(&sLock);
	bool failed = readFailed || result != IntelN100PciPower::Success
		|| !IntelN100PciPower::Same(original, snapshot)
		|| !sState.DiagnosticAllowed();
	RetireObservation(failed);
	mutex_unlock(&sLock);
	if (failed) {
		dprintf("intel_memory_owner: observation retirement failed: pci=%u\n",
			(unsigned)result);
		return B_ERROR;
	}
	return B_OK;
}

static status_t
EndObservation(uint64 lease)
{
	return FinishObservation(lease, ObservationActive, false);
}

static bool
ReadGtAck(addr_t address, uint32& value)
{
	// N100 x86-64 only: explicit UC, aligned volatile 32-bit load and read
	// barriers (LFENCE). This is not a future GT write/posting protocol.
	memory_read_barrier();
	value = *(const volatile uint32*)address;
	memory_read_barrier();
	return value != UINT32_MAX;
}

static status_t
ObserveGtAck(IntelN100GtAckSample* output)
{
	if (output == NULL)
		return B_BAD_VALUE;
	uint64 lease = 0;
	IntelN100PciSnapshot pci = {};
	status_t status = BeginObservation(&lease, &pci);
	if (status != B_OK)
		return status;

	mutex_lock(&sLock);
	if (sObservationLease != lease || sObservationPhase != ObservationActive) {
		// No participating client may retire this module-owned lease.
		sObservationBlocked = true;
		mutex_unlock(&sLock);
		return B_ERROR;
	}
	sObservationPhase = ObservationReading;
	const addr_t offset = kIntelN100GtAckOffset;
	const addr_t base = sResources.registers;
	bool valid = sizeof(addr_t) == 8 && sRegistersUncached
		&& sResources.registers_area >= B_OK && base != 0 && (base & 3) == 0
		&& sDevice.size >= uint64(offset) + sizeof(uint32)
		&& base <= UINTPTR_MAX - offset - (sizeof(uint32) - 1)
		&& sState.DiagnosticAllowed();
	mutex_unlock(&sLock);

	IntelN100GtAckSample sample = {};
	bool read = valid && ReadGtAck(base + offset, sample.first)
		&& ReadGtAck(base + offset, sample.second);
	status = FinishObservation(lease, ObservationReading, !read);
	if (status == B_OK)
		*output = sample;
	return status;
}

// Stack context has no escaping pointer; the static owner/pin retains all
// backing throughout this synchronous transaction, including failed cleanup.
struct HandshakeContext {
	OwnerDevice device;
	IntelN100PciSnapshot original;
	uint64 lease;
	addr_t registers;
	IntelN100BcsInventory* inventory;
	uint32* mediaFuse;
	bool sampleUncertain;
	uint64 sampleDeadline, sampleLastTime;
};

static uint64_t
HandshakeTime(void*)
{
	bigtime_t time = system_time();
	return time < 0 ? UINT64_MAX : uint64_t(time);
}

static bool
HandshakeLive(void* data)
{
	HandshakeContext& context = *(HandshakeContext*)data;
	mutex_lock(&sLock);
	bool live = sObservationPhase == ObservationHandshaking
		&& sObservationLease == context.lease && sState.DiagnosticAllowed();
	mutex_unlock(&sLock);
	return live;
}

static bool sNativeExecutionActive;
static bool NativeHandshakePciStable(void* data);
static bool
HandshakePciStable(void* data)
{
	if(sNativeExecutionActive)return NativeHandshakePciStable(data);
	HandshakeContext& context = *(HandshakeContext*)data;
	IntelN100PciSnapshot snapshot = {};
	bool stable = IntelN100PciPower::Capture(ReadConfig, &context.device,
		context.device.base, context.device.size, snapshot) == IntelN100PciPower::Success
		&& IntelN100PciPower::Same(context.original, snapshot);
	mutex_lock(&sLock);
	stable = stable && sObservationPhase == ObservationHandshaking
		&& sObservationLease == context.lease && sRegistersUncached
		&& sResources.registers == context.registers;
	mutex_unlock(&sLock);
	// Deliberately independent of display-live: an admitted owned-bit cleanup
	// may still be needed after close. The permanent mapping and pin survive.
	return stable;
}

static bool
HandshakeRead(void* data, uint32_t& value)
{
	HandshakeContext& context = *(HandshakeContext*)data;
	return ReadGtAck(context.registers + kIntelN100GtAckOffset, value);
}

static bool
HandshakeWrite(void* data, uint32_t word)
{
	if (word != 0x00010001 && word != 0x00010000)
		return false;
	HandshakeContext& context = *(HandshakeContext*)data;
	// Ledger attempt precedes this callback. Return means CPU-issued only.
	// The state's mandatory ACK read is the same-device posting observation.
	memory_write_barrier();
	*(volatile uint32*)(context.registers + 0xa188) = word;
	memory_full_barrier();
	return true;
}

static void
HandshakePause(void*)
{
	// Interrupted sleeps remain bounded by monotonic deadlines and poll cap.
	snooze(100);
}

static bool
ReadInventoryRegister(void* data, uint32_t offset, uint32_t& value)
{
	HandshakeContext& context = *(HandshakeContext*)data;
	// v5 permits only the fixed media-disable fuse; v4 retains its original
	// five-offset allowlist. Neither endpoint accepts an offset from userspace.
	bool allowed = context.mediaFuse != NULL && offset == 0x9140;
	if (context.mediaFuse == NULL && context.inventory != NULL) {
		for (unsigned i = 0; i < 5; i++)
			allowed |= offset == kIntelN100BcsOffsets[i];
	}
	uint64 now = HandshakeTime(NULL);
	if (!allowed || (offset & 3) != 0
		|| uint64(offset) + sizeof(uint32) > context.device.size
		|| context.registers > UINTPTR_MAX - offset - 3
		|| now == UINT64_MAX || now < context.sampleLastTime
		|| now >= context.sampleDeadline) {
		context.sampleUncertain = true;
		return false;
	}
	context.sampleLastTime = now;
	if (!HandshakeLive(data))
		return false;
	memory_read_barrier();
	value = *(const volatile uint32*)(context.registers + offset);
	memory_read_barrier();
	now = HandshakeTime(NULL);
	if (value == UINT32_MAX || now == UINT64_MAX
		|| now < context.sampleLastTime || now >= context.sampleDeadline) {
		context.sampleUncertain = true;
		return false;
	}
	context.sampleLastTime = now;
	return true;
}

static IntelN100Forcewake::InspectionResult
InspectInventory(void* data, uint64_t deadline)
{
	HandshakeContext& context = *(HandshakeContext*)data;
	context.sampleDeadline = deadline;
	context.sampleLastTime = HandshakeTime(NULL);
	bool sampled = context.mediaFuse != NULL
		? ReadInventoryRegister(data, 0x9140, *context.mediaFuse)
		: intel_n100_sample_bcs(ReadInventoryRegister, data, *context.inventory);
	return context.sampleUncertain ? IntelN100Forcewake::InspectionUncertain
		: sampled ? IntelN100Forcewake::InspectionOk : IntelN100Forcewake::InspectionFailed;
}

struct GroupContext {
	HandshakeContext* handshake;
	IntelN100ResetDomains plan;
	uint64 resetDeadline, resetLastTime;
	IntelN100ResetSafety safety;
};

static bool
GroupSafe(void* data)
{
	HandshakeContext* context = ((GroupContext*)data)->handshake;
	return HandshakePciStable(context) && HandshakeLive(context);
}

static bool
GroupAccessAllowed(GroupContext& context, uint32 offset, bool write)
{
	bool allowed = false;
	for (unsigned i = 0; i < context.plan.count; i++)
		allowed |= offset == (write ? context.plan.domains[i].request : context.plan.domains[i].ack);
	return allowed && (offset & 3) == 0
		&& uint64(offset) + sizeof(uint32) <= context.handshake->device.size
		&& context.handshake->registers <= UINTPTR_MAX - offset - 3;
}

static bool
GroupRead(void* data, uint32_t offset, uint32_t& value)
{
	GroupContext& context = *(GroupContext*)data;
	if (!GroupAccessAllowed(context, offset, false))
		return false;
	memory_read_barrier();
	value = *(const volatile uint32*)(context.handshake->registers + offset);
	memory_read_barrier();
	return value != UINT32_MAX;
}

static bool
GroupWrite(void* data, uint32_t offset, uint32_t word)
{
	GroupContext& context = *(GroupContext*)data;
	if (!GroupAccessAllowed(context, offset, true) || (word != 0x10001 && word != 0x10000))
		return false;
	// The group ledger records attempted ownership before this callback.
	memory_write_barrier();
	*(volatile uint32*)(context.handshake->registers + offset) = word;
	memory_full_barrier();
	return true;
}

static bool
ResetClock(GroupContext& context)
{
	uint64 now = HandshakeTime(NULL);
	context.safety.now = now;
	context.safety.previous = context.resetLastTime;
	context.safety.deadline = context.resetDeadline;
	if (now == UINT64_MAX || now < context.resetLastTime) {
		context.safety.reason = IntelN100ResetSafety::Clock;
		return false;
	}
	if (now >= context.resetDeadline) {
		context.safety.reason = IntelN100ResetSafety::Deadline;
		return false;
	}
	context.resetLastTime = now;
	return true;
}

static bool NativeOwnerPower(GroupContext& context);
static bool
ResetOwnerPower(GroupContext& context)
{
	if(sNativeExecutionActive)return NativeOwnerPower(context);
	HandshakeContext& h = *context.handshake;
	IntelN100ResetSafety& s = context.safety;
	s.expected = h.original;
	s.observed = {};
	s.pciResult = IntelN100PciPower::Capture(ReadConfig, &h.device,
		h.device.base, h.device.size, s.observed);
	if (s.pciResult != IntelN100PciPower::Success) {
		s.reason = IntelN100ResetSafety::PciCapture;
		return false;
	}
	if (!IntelN100PciPower::Same(h.original, s.observed)) {
		s.reason = IntelN100ResetSafety::PciChanged;
		return false;
	}
	mutex_lock(&sLock);
	bool mapping = sObservationPhase == ObservationHandshaking
		&& sObservationLease == h.lease && sRegistersUncached
		&& sResources.registers == h.registers;
	bool owner = sState.DiagnosticAllowed();
	mutex_unlock(&sLock);
	if (!mapping || !owner) {
		s.reason = !mapping ? IntelN100ResetSafety::Mapping : IntelN100ResetSafety::Owner;
		return false;
	}
	return true;
}

static bool
ResetSafe(void* data)
{
	GroupContext& context = *(GroupContext*)data;
	context.safety.checks++;
	context.safety.phase = 1;
	if (!ResetClock(context) || !ResetOwnerPower(context))
		return false;
	const IntelN100ForcewakeGroup::Report& held = sGroup.LastReport();
	context.safety.groupStage = held.stage;
	context.safety.groupCount = held.count;
	if (held.error != IntelN100ForcewakeGroup::Ok
		|| held.stage != IntelN100ForcewakeGroup::Work || held.count != context.plan.count) {
		context.safety.reason = IntelN100ResetSafety::GroupLedger;
		return false;
	}
	context.safety.phase = 2;
	for (unsigned i = 0; i < context.plan.count; i++) {
		uint32 ack = 0;
		context.safety.domain = i;
		if (held.domains[i].ownership != IntelN100ForcewakeGroup::Held
			|| held.domains[i].ack != context.plan.domains[i].ack) {
			context.safety.reason = IntelN100ResetSafety::DomainLedger;
			return false;
		}
		if (!ResetClock(context))
			return false;
		context.safety.ackReads++;
		bool read = GroupRead(data, context.plan.domains[i].ack, ack);
		context.safety.ack[i] = ack;
		if (!read || (ack & 0x8001) != 1) {
			context.safety.reason = !read ? IntelN100ResetSafety::AckRead : IntelN100ResetSafety::AckState;
			return false;
		}
	}
	context.safety.phase = 3;
	return ResetOwnerPower(context) && ResetClock(context);
}

static bool
ResetAccessAllowed(GroupContext& context, uint32 offset)
{
	using Reset = IntelN100BcsReset;
	return (offset == Reset::kControl || offset == Reset::kMode
		|| offset == Reset::kPrefetch || offset == Reset::kPending
		|| offset == Reset::kResetControl || offset == Reset::kDomain)
		&& uint64(offset) + sizeof(uint32) <= context.handshake->device.size
		&& context.handshake->registers <= UINTPTR_MAX - offset - 3;
}

static bool
ResetRead(void* data, uint32_t offset, uint32_t& value)
{
	GroupContext& context = *(GroupContext*)data;
	if (!ResetAccessAllowed(context, offset))
		return false;
	memory_read_barrier();
	value = *(const volatile uint32*)(context.handshake->registers + offset);
	memory_read_barrier();
	return value != UINT32_MAX;
}

static bool
ResetWrite(void* data, uint32_t offset, uint32_t word)
{
	GroupContext& context = *(GroupContext*)data;
	using Reset = IntelN100BcsReset;
	bool allowed = (offset == Reset::kMode && word == 0x01000100)
		|| (offset == Reset::kPrefetch && word == 0x04000400)
		|| (offset == Reset::kResetControl && (word == 0x00010001 || word == 0x00010000))
		|| (offset == Reset::kDomain && word == 4);
	if (!allowed || !ResetAccessAllowed(context, offset))
		return false;
	// Reset helper records the attempted offset/word before this callback.
	memory_write_barrier();
	*(volatile uint32*)(context.handshake->registers + offset) = word;
	memory_full_barrier();
	return true;
}

static bool
ResetWork(void* data, uint64_t deadline)
{
	GroupContext& context = *(GroupContext*)data;
	context.resetDeadline = deadline;
	context.resetLastTime = HandshakeTime(NULL);
	IntelN100BcsReset::IO io = { data, HandshakeTime, ResetSafe, ResetRead,
		ResetWrite, HandshakePause };
	return sBcsReset.Run(io) == IntelN100BcsReset::Ok;
}

static status_t
RunGtTransaction(IntelN100Forcewake::Report* output, IntelN100BcsInventory* inventory,
	uint32* mediaFuse = NULL, IntelN100ForcewakeGroup::Report* groupOutput = NULL,
	IntelN100BcsReset::Report* resetOutput = NULL)
{
	if (output == NULL || (inventory != NULL && mediaFuse != NULL)
		|| (groupOutput != NULL && mediaFuse == NULL)
		|| (resetOutput != NULL && groupOutput == NULL))
		return B_BAD_VALUE;
	mutex_lock(&sLock);
	if (resetOutput != NULL)
		*resetOutput = sResetReport;
	if (groupOutput != NULL && sGroupAttempted) {
		*output = sGroupBootstrapReport;
		*groupOutput = sGroupReport;
		mutex_unlock(&sLock);
		return B_BUSY;
	}
	if (sObservationPhase == ObservationUnknown || (sObservationPhase == ObservationIdle
		&& (sForcewake.IsBlocked() || sHandshakeReport.error != IntelN100Forcewake::Ok))) {
		*output = sHandshakeReport;
		mutex_unlock(&sLock);
		return B_BUSY;
	}
	mutex_unlock(&sLock);
	uint64 lease = 0;
	IntelN100PciSnapshot original = {};
	status_t status = BeginObservationPhase(&lease, &original, ObservationHandshaking);
	if (status != B_OK)
		return status;

	HandshakeContext context;
	IntelN100BcsInventory observed = {};
	uint32 observedFuse = 0;
	mutex_lock(&sLock);
	if (groupOutput != NULL) {
		// Another caller may have completed between the initial check and
		// admission. Do not reset its ledger or enter the single-use helper.
		if (sGroupAttempted) {
			if (resetOutput != NULL)
				*resetOutput = sResetReport;
			*output = sGroupBootstrapReport;
			*groupOutput = sGroupReport;
			RetireObservation(false);
			mutex_unlock(&sLock);
			return B_BUSY;
		}
		sGroupAttempted = true;
		sResetReport = {};
		sResetSafety = {};
		sResetReport.error = IntelN100BcsReset::Unsafe;
		if (resetOutput != NULL)
			*resetOutput = sResetReport;
		sGroupBootstrapReport = {};
		sGroupBootstrapReport.error = IntelN100Forcewake::InvariantFailed;
		sGroupReport = {};
		sGroupReport.error = IntelN100ForcewakeGroup::Unsafe;
		*groupOutput = sGroupReport;
	}
	if (sObservationLease != lease || sObservationPhase != ObservationHandshaking) {
		sObservationBlocked = true;
		IntelN100Forcewake::Report report = {};
		report.error = IntelN100Forcewake::InvariantFailed;
		report.stage = IntelN100Forcewake::OwnerValidation;
		report.ownership = IntelN100Forcewake::NoRequest;
		sHandshakeReport = report;
		if (groupOutput != NULL)
			sGroupBootstrapReport = report;
		mutex_unlock(&sLock);
		*output = report;
		return B_ERROR; // Invariant breach: retain, never guess-retire.
	}
	sObservationPhase = ObservationHandshaking;
	context = { sDevice, original, lease, sResources.registers,
		inventory != NULL ? &observed : NULL,
		mediaFuse != NULL ? &observedFuse : NULL, false, 0, 0 };
	bool valid = sizeof(addr_t) == 8 && sRegistersUncached
		&& sResources.registers_area >= B_OK && context.registers != 0
		&& (context.registers & 3) == 0
		&& sDevice.size >= uint64(kIntelN100GtAckOffset) + sizeof(uint32)
		&& context.registers <= UINTPTR_MAX - kIntelN100GtAckOffset - 3
		&& sState.DiagnosticAllowed();
	mutex_unlock(&sLock);
	if (!valid) {
		IntelN100Forcewake::Report report = {};
		report.error = IntelN100Forcewake::InvalidMapping;
		report.ownership = IntelN100Forcewake::NoRequest;
		mutex_lock(&sLock);
		sHandshakeReport = report;
		RetireObservation(true);
		if (groupOutput != NULL)
			sGroupBootstrapReport = report;
		mutex_unlock(&sLock);
		*output = report;
		return B_ERROR;
	}

	IntelN100Forcewake::IO io = { &context, HandshakeTime, HandshakeRead,
		HandshakeWrite, HandshakePciStable, HandshakeLive, HandshakePause };
	IntelN100Forcewake::Error result = inventory != NULL || mediaFuse != NULL
		? sForcewake.RunWithInspection(io, InspectInventory) : sForcewake.Run(io);
	IntelN100Forcewake::Report report = sForcewake.LastReport();
	bool stable = report.ownership == IntelN100Forcewake::Released
		? HandshakePciStable(&context) : true;
	bool groupFailed = false;
	IntelN100ForcewakeGroup::Report groupReport = {};
	IntelN100ResetSafety resetSafety = {};
	if (groupOutput != NULL) {
		groupReport.error = IntelN100ForcewakeGroup::Unsafe;
		groupFailed = true;
		if (result == IntelN100Forcewake::Ok && stable
			&& report.ownership == IntelN100Forcewake::Released) {
			GroupContext groupContext = { &context, {}, 0, 0, {} };
			if (intel_n100_reset_domains(original.identity, uint8(original.classRevision),
				observedFuse, groupContext.plan)) {
				IntelN100ForcewakeGroup::IO groupIO = { &groupContext, HandshakeTime,
					GroupSafe, GroupRead, GroupWrite, HandshakePause };
				// v6 remains handshake-only. Only the fixed v7 endpoint selects
				// the trusted reset callback, never an operation from userspace.
				groupFailed = sGroup.Run(groupIO, original.identity,
					uint8(original.classRevision), observedFuse,
					resetOutput != NULL ? ResetWork : NULL) != IntelN100ForcewakeGroup::Ok;
				groupReport = sGroup.LastReport();
				resetSafety = groupContext.safety;
			} else
				groupReport.error = IntelN100ForcewakeGroup::InvalidPlan;
			stable = HandshakePciStable(&context);
		}
	}
	mutex_lock(&sLock);
	if (report.ownership == IntelN100Forcewake::Released
		&& (!stable || !sState.DiagnosticAllowed())) {
		report.error = stable ? IntelN100Forcewake::Cancelled : IntelN100Forcewake::PowerChanged;
		report.cleanup = report.error;
		report.stage = IntelN100Forcewake::OwnerValidation;
		report.ownership = IntelN100Forcewake::Unknown;
	}
	if (groupOutput != NULL) {
		if (!stable || !sState.DiagnosticAllowed()) {
			groupFailed = true;
			if (groupReport.error == IntelN100ForcewakeGroup::Ok)
				groupReport.error = IntelN100ForcewakeGroup::Unsafe;
		}
		sGroupReport = groupReport;
		sGroupBootstrapReport = report;
		*groupOutput = groupReport;
		if (resetOutput != NULL) {
			sResetSafety = resetSafety;
			if (sBcsReset.WasUsed())
				sResetReport = sBcsReset.LastReport();
			*resetOutput = sResetReport;
		}
	}
	sHandshakeReport = report;
	if (report.ownership == IntelN100Forcewake::Unknown || groupFailed) {
		sObservationBlocked = true;
		sObservationPhase = ObservationUnknown;
		// Do not retire the numeric request or operation pin. No in-place
		// forcewake recovery/reset protocol is exposed by this diagnostic.
		status = B_ERROR;
	} else {
		bool failed = result != IntelN100Forcewake::Ok;
		RetireObservation(failed);
		status = failed ? B_ERROR : B_OK;
	}
	mutex_unlock(&sLock);
	*output = report;
	if (status == B_OK && inventory != NULL)
		*inventory = observed;
	if (status == B_OK && mediaFuse != NULL)
		*mediaFuse = observedFuse;
	return status;
}

static status_t
RunHandshake(IntelN100Forcewake::Report* output)
{
	return RunGtTransaction(output, NULL);
}

static status_t
RunBcsInventory(IntelN100Forcewake::Report* report, IntelN100BcsInventory* inventory)
{
	if (report == NULL || inventory == NULL)
		return B_BAD_VALUE;
	return RunGtTransaction(report, inventory);
}

static status_t
RunMediaFuse(IntelN100Forcewake::Report* report, uint32* mediaFuse)
{
	if (report == NULL || mediaFuse == NULL)
		return B_BAD_VALUE;
	return RunGtTransaction(report, NULL, mediaFuse);
}

static status_t
RunGroupHandshake(IntelN100Forcewake::Report* bootstrap,
	IntelN100ForcewakeGroup::Report* group, uint32* mediaFuse)
{
	if (bootstrap == NULL || group == NULL || mediaFuse == NULL)
		return B_BAD_VALUE;
	return RunGtTransaction(bootstrap, NULL, mediaFuse, group);
}

static status_t
RunBcsReset(IntelN100Forcewake::Report* bootstrap,
	IntelN100ForcewakeGroup::Report* group, IntelN100BcsReset::Report* reset,
	uint32* mediaFuse)
{
	if (bootstrap == NULL || group == NULL || reset == NULL || mediaFuse == NULL)
		return B_BAD_VALUE;
	return RunGtTransaction(bootstrap, NULL, mediaFuse, group, reset);
}

static status_t
ReadResetSafety(IntelN100ResetSafety* output)
{
	if (output == NULL)
		return B_BAD_VALUE;
	mutex_lock(&sLock);
	if (!sGroupAttempted || (sObservationPhase != ObservationIdle
		&& sObservationPhase != ObservationUnknown)) {
		mutex_unlock(&sLock);
		return B_BUSY;
	}
	*output = sResetSafety;
	mutex_unlock(&sLock);
	return B_OK;
}

// A separate Request lease, never the display or observation lease. Only one
// kernel caller can borrow this fixed memory-only set at a time. The resident
// ledger survives caller/module failure; no destructor guesses ownership.
static uint64 sMappingLease;
static bool sMappingBusy, sMappingRetained;
static IntelApertureLeaseState::Operation sMappingPin;
static intel_memory_mapping_set sMappingSet;
static addr_t sMappingBacking[INTEL_MEMORY_MAPPING_COUNT];
static area_id sMappingAliasArea = -1;
static addr_t sMappingAliasBase;

static status_t
BeginMappingSet(intel_memory_mapping_set* output)
{
	if (output == NULL)
		return B_BAD_VALUE;
	mutex_lock(&sLock);
	if (sMappingBusy || sMappingLease != 0 || sMappingRetained
		|| sObservationBlocked || sObservationPhase != ObservationIdle) {
		mutex_unlock(&sLock);
		return B_BUSY;
	}
	status_t status = Status(sState.AcquireRequest(sMappingLease));
	if (status == B_OK) {
		status = Status(sState.BeginOperation(sMappingLease,
			IntelApertureLeaseState::Query, sMappingPin));
		if (status != B_OK) {
			sState.Release(sMappingLease);
			sMappingLease = 0;
		}
	}
	if (status != B_OK) {
		mutex_unlock(&sLock);
		return status;
	}
	sMappingBusy = true;
	sMappingSet = {};
	for (unsigned i = 0; i < INTEL_MEMORY_MAPPING_COUNT; i++)
		sMappingBacking[i] = 0;
	sMappingSet.token = sMappingLease;
	const uint64 lease = sMappingLease;
	mutex_unlock(&sLock);

	aperture_info aperture = {};
	status = Query(lease, &aperture);
	if (status == B_OK && (aperture.base == 0 || aperture.size == 0
		|| aperture.reserved_size > aperture.size
		|| aperture.base > UINTPTR_MAX - aperture.size))
		status = B_BAD_VALUE;
	// The display aperture has user permissions, even at its kernel virtual
	// address. Direct kernel accesses fault under SMAP. Clone its device cache
	// with kernel-only permissions; native VM cloning preserves the WC/UC type.
	// This is an alias of the SAME aperture, not a second GART owner or mapping.
	if (status == B_OK) {
		area_info sourceInfo;
		area_id sourceArea = area_for((void*)aperture.base);
		status = sourceArea < B_OK ? sourceArea : get_area_info(sourceArea, &sourceInfo);
		if (status == B_OK && ((addr_t)sourceInfo.address != aperture.base
			|| sourceInfo.size != aperture.size))
			status = B_BAD_VALUE;
		if (status == B_OK) {
			void* alias = NULL;
			sMappingAliasArea = clone_area("i915 private aperture", &alias,
				B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, sourceArea);
			status = sMappingAliasArea < B_OK ? sMappingAliasArea : B_OK;
			sMappingAliasBase = (addr_t)alias;
			if (status == B_OK) {
				area_info aliasInfo;
				status = get_area_info(sMappingAliasArea, &aliasInfo);
				if (status == B_OK && (alias == NULL
					|| sMappingAliasBase > UINTPTR_MAX - aperture.size
					|| (addr_t)aliasInfo.address != sMappingAliasBase
					|| aliasInfo.size != aperture.size
					|| (aliasInfo.protection & (B_READ_AREA | B_WRITE_AREA | B_EXECUTE_AREA)) != 0
					|| (aliasInfo.protection & (B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA))
						!= (B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA)))
					status = B_BAD_VALUE;
			}
		}
	}
	const size_t sizes[] = {4096, 4096, 4096, 65536};
	for (unsigned i = 0; status == B_OK && i < INTEL_MEMORY_MAPPING_COUNT; i++) {
		addr_t base = 0;
		// GART owns allocation, placement, 64-bit PTE writes, invalidation and
		// unbinding. Do not create another aperture or parallel GGTT writer.
		status = Allocate(lease, sizes[i], 4096, B_APERTURE_NON_RESERVED,
			&base, NULL);
		if (status != B_OK)
			break;
		intel_memory_mapping_buffer& buffer = sMappingSet.buffers[i];
		sMappingBacking[i] = base;
		buffer.size = sizes[i];
		if (base < aperture.base || base - aperture.base < aperture.reserved_size
			|| sizes[i] > aperture.size
			|| base - aperture.base > aperture.size - sizes[i] || (base & 4095) != 0) {
			status = B_BAD_VALUE;
			break;
		}
		buffer.ggtt_offset = base - aperture.base;
		buffer.cpu_aperture = sMappingAliasBase + buffer.ggtt_offset;
		for (unsigned j = 0; j < i; j++) {
			const intel_memory_mapping_buffer& previous = sMappingSet.buffers[j];
			if (buffer.ggtt_offset < previous.ggtt_offset + previous.size
				&& previous.ggtt_offset < buffer.ggtt_offset + buffer.size)
				status = B_BAD_VALUE;
		}
	}
	mutex_lock(&sLock);
	sMappingBusy = false;
	if (status != B_OK || !sState.DiagnosticAllowed()) {
		// This covers hidden partial-bind failure and closure during allocation.
		// No output/CPU access escapes. Known and hidden backing stays resident.
		sMappingRetained = true;
		mutex_unlock(&sLock);
		return status != B_OK ? status : B_BUSY;
	}
	*output = sMappingSet;
	mutex_unlock(&sLock);
	return B_OK;
}

static status_t
EndMappingSet(uint64 token)
{
	mutex_lock(&sLock);
	if (token == 0 || token != sMappingLease || sMappingRetained) {
		mutex_unlock(&sLock);
		return B_BAD_VALUE;
	}
	if (sMappingBusy) {
		mutex_unlock(&sLock);
		return B_BUSY;
	}
	sMappingBusy = true;
	mutex_unlock(&sLock);
	status_t status = B_OK;
	for (unsigned i = INTEL_MEMORY_MAPPING_COUNT; i-- > 0;) {
		intel_memory_mapping_buffer& buffer = sMappingSet.buffers[i];
		if (sMappingBacking[i] == 0)
			continue;
		status = Free(token, sMappingBacking[i]);
		if (status != B_OK)
			break;
		sMappingBacking[i] = 0;
		buffer = {};
	}
	if (status == B_OK && sMappingAliasArea >= B_OK) {
		status = delete_area(sMappingAliasArea);
		if (status == B_OK) {
			sMappingAliasArea = -1;
			sMappingAliasBase = 0;
		}
	}
	mutex_lock(&sLock);
	sMappingBusy = false;
	if (status == B_OK) {
		sState.Release(sMappingLease);
		sState.EndOperation(sMappingPin, false);
		sMappingLease = 0;
		sMappingSet = {};
	}
	mutex_unlock(&sLock);
	return status;
}

static status_t ObservationOperations(int32 operation, ...);
#include "NativeExecution.inc"
#include "NativeBufferObjects.inc"

// v1 acquires v0 through the module manager. Do not run v0's initialization a
// second time: both exports share one lock, PCI/GART references and ownership.
static status_t
ObservationOperations(int32 operation, ...)
{
	switch (operation) {
		case B_MODULE_INIT:
		{
			module_info* owner = NULL;
			return get_module(INTEL_MEMORY_OWNER_MODULE_NAME, &owner);
		}
		case B_MODULE_UNINIT:
			return B_BUSY;
		default:
			return B_BAD_VALUE;
	}
}

static status_t
StandardOperations(int32 operation, ...)
{
	switch (operation) {
		case B_MODULE_INIT:
		{
			status_t status = get_module(B_PCI_MODULE_NAME, (module_info**)&sPCI);
			if (status != B_OK)
				return status;
			status = get_module(B_AGP_GART_MODULE_NAME, (module_info**)&sGART);
			if (status != B_OK) {
				put_module(B_PCI_MODULE_NAME);
				return status;
			}
			mutex_init(&sLock, "intel memory owner");
			mutex_init(&sBufferLock, "intel render buffer objects");
			sResources.registers_area = -1;
			sRegistersUncached = false;
			return B_OK;
		}
		case B_MODULE_UNINIT:
			// No reviewed display-stop/hidden-backing recovery protocol exists.
			// B_KEEP_LOADED retains code as well as these module dependencies.
			return B_BUSY;
		default:
			return B_BAD_VALUE;
	}
}

static intel_memory_owner_module_info sModule = {
	{ INTEL_MEMORY_OWNER_MODULE_NAME, B_KEEP_LOADED, StandardOperations },
	BeginDisplay, FinishDisplay, ReleaseDisplay, Query, Allocate, Free
};

static intel_memory_observation_module_info sObservationModule = {
	{ INTEL_MEMORY_OBSERVATION_MODULE_NAME, B_KEEP_LOADED, ObservationOperations },
	BeginObservation, EndObservation
};

static intel_gt_observation_module_info sGtObservationModule = {
	{ INTEL_GT_OBSERVATION_MODULE_NAME, B_KEEP_LOADED, ObservationOperations },
	ObserveGtAck
};

static intel_gt_handshake_module_info sHandshakeModule = {
	{ INTEL_GT_HANDSHAKE_MODULE_NAME, B_KEEP_LOADED, ObservationOperations },
	RunHandshake
};

static intel_gt_engine_inventory_module_info sEngineInventoryModule = {
	{ INTEL_GT_ENGINE_INVENTORY_MODULE_NAME, B_KEEP_LOADED, ObservationOperations },
	RunBcsInventory
};

static intel_gt_media_fuse_module_info sMediaFuseModule = {
	{ INTEL_GT_MEDIA_FUSE_MODULE_NAME, B_KEEP_LOADED, ObservationOperations },
	RunMediaFuse
};

static intel_gt_group_handshake_module_info sGroupHandshakeModule = {
	{ INTEL_GT_GROUP_HANDSHAKE_MODULE_NAME, B_KEEP_LOADED, ObservationOperations },
	RunGroupHandshake
};

static intel_gt_bcs_reset_module_info sBcsResetModule = {
	{ INTEL_GT_BCS_RESET_MODULE_NAME, B_KEEP_LOADED, ObservationOperations },
	RunBcsReset
};

static intel_gt_reset_safety_module_info sResetSafetyModule = {
	{ INTEL_GT_RESET_SAFETY_MODULE_NAME, B_KEEP_LOADED, ObservationOperations },
	ReadResetSafety
};

static intel_memory_mapping_module_info sMappingModule = {
	{ INTEL_MEMORY_MAPPING_MODULE_NAME, B_KEEP_LOADED, ObservationOperations },
	BeginMappingSet, EndMappingSet
};

module_info* modules[] = {
	(module_info*)&sNativeExecutionModule,
	(module_info*)&sNativeRenderModule,
	(module_info*)&sNativeRenderLargeModule,
	(module_info*)&sNativeResourceModule,
	(module_info*)&sRenderBufferObjectsModule,
	(module_info*)&sRenderPrivateQueueModule,
	(module_info*)&sRenderBufferVmBindModule,
	(module_info*)&sMappingModule,
	(module_info*)&sModule, (module_info*)&sObservationModule,
	(module_info*)&sGtObservationModule, (module_info*)&sHandshakeModule,
	(module_info*)&sEngineInventoryModule, (module_info*)&sMediaFuseModule,
	(module_info*)&sGroupHandshakeModule, (module_info*)&sBcsResetModule,
	(module_info*)&sResetSafetyModule, NULL
};
