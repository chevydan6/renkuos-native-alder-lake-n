// SPDX-License-Identifier: MIT
// Compiled with the target kernel headers. The Linux host supplies only the
// page-store, logging and user-copy ABI. No device callbacks run.
#include "IntelMemoryOwner.cpp"
#include "intel_n100_fake_rcs_owner.h"
#include "intel_n100_rm001_r8_two_pass_fixture.h"
#include "intel_n100_rm001_v62_two_pass_fixture.h"
#include "intel_n100_rm001_v62_shader_fixture.h"
#include "intel_n100_rm001_r7_shader_fixture.h"
#include "intel_n100_v78_wsi_copy_fixture.h"
#include "rm006_batch_fixture.h"
#include "rm006_fragment_fixture.h"
#include "rm006_v81t_vertex_fixture.h"
#include "rm006_v91_transform_fixture.h"
#include "rm002_replay_fixture.h"
#include "rm003_replay_fixture.h"
#include "rm003_vertex_source_control.h"
#include "rm004_replay_fixture.h"
#include "rm004_vertex_source_control.h"
#include "rm005_replay_fixture.h"

extern "C" status_t
get_system_info(system_info* info)
{
	if (info == NULL)
		return B_BAD_VALUE;
	memset(info, 0, sizeof(*info));
	info->max_pages = (UINT64_C(4) * 1024 * 1024 * 1024) / B_PAGE_SIZE;
	return B_OK;
}

extern "C" void set_store_faults(bool, bool);
extern "C" int posix_memalign(void**, size_t, size_t);
extern "C" void test_failure(const char*, int);
#define REQUIRE(c) do { if (!(c)) test_failure(#c, __LINE__); } while (0)

namespace {
using Vm = IntelN100ClientVm;
using Arena = IntelN100SubmissionArena;
using Analyzer = IntelN100Gen12RenderStreamAnalyzer;

static void
CheckVmPinChargeRelease()
{
	REQUIRE(sRenderVmPinnedBytes == 0);
	RenderBufferSession session = {};
	RenderBufferObject object = {};
	object.allocationSize = UINT64_C(64) * 1024 * 1024;
	session.vmPinnedBytes = object.allocationSize;
	sRenderVmPinnedBytes = object.allocationSize;
	RenderBufferReleaseVmPinChargeLocked(&session, object);
	REQUIRE(session.vmPinnedBytes == 0 && sRenderVmPinnedBytes == 0);
}

// The V77 capture fixture maps two 2 MiB pools and one 64 MiB image BO.
static void* sPins[1 + 192 * 256];
static void* sFailOutputPage;
static size_t sFailOutputMapOrdinal;
static size_t sOutputMapAttempts;
static size_t sOutputMapSuccesses;
static size_t sOutputUnmapCalls;
static bool sFailOwnerPin;
static unsigned sPinFailures;
static size_t sMappedPages;

extern "C" bool
renku_vm_map_pinned_output_page(uint64 physical, void** cpu, void** handle)
{
	++sOutputMapAttempts;
	if (sFailOutputMapOrdinal != 0
		&& sOutputMapAttempts == sFailOutputMapOrdinal)
		return false;
	const size_t i = (physical - UINT64_C(0x40000000)) / 4096;
	if (i >= sizeof(sPins) / sizeof(sPins[0]) || sPins[i] == NULL
		|| sPins[i] == sFailOutputPage)
		return false;
	*cpu = sPins[i];
	*handle = sPins + i;
	++sMappedPages;
	++sOutputMapSuccesses;
	return true;
}

extern "C" void
renku_vm_unmap_pinned_output_page(void* cpu, void* handle)
{
	REQUIRE(sMappedPages != 0 && *(void**)handle == cpu);
	--sMappedPages;
	++sOutputUnmapCalls;
}

static int sSourceEvent;
static uint8* sHeap;
static uint8* sScene;
static uint8* sPresent;
static uint8* sV62Instruction;
static uint8* sV62Dynamic;
static uint8* sV62Surface;
static uint8* sV62InternalSurface;
static uint8* sV62BindlessSurface;
static bool sSourceChanged;
static bool sForbidClientReads;
static RenderQueueStorage* sCopyStorage;
static const void* sCopyScene;
static const size_t kCubeTextureBytes = 64 * 64 * 4;
static uint8* sCubeTexture;
static uint8* sExternalConstant;
static bool sOmitCubeTexture;
static bool sMissingTextureRead;
static const uint8* sUnprintedVertex;
static bool sUnprintedVertexRead;
static bool sUseCapturedSourceVertices;
static const void* sCopyPresent;
static size_t sCopyTargetBytes;
static bool sSceneRead;
static bool sPresentReadFailed;

extern "C" void
source_test_event(bool bind, const void* source)
{
	if (!bind)
		REQUIRE(!sForbidClientReads);
	if (sSourceEvent == 32 && bind) {
		sForbidClientReads = true;
		memset(sCubeTexture, 0xb4, kCubeTextureBytes);
		if (sExternalConstant != NULL)
			memset(sExternalConstant, 0xab, 64);
	} else if (sSourceEvent == 8 && bind) {
		sForbidClientReads = true;
		memset(sHeap + 4096, 0xad, 0x10000 - 4096);
		memset(sScene, 0xe1, 262144);
		memset(sPresent, 0xe2, 262144);
	} else if (sSourceEvent == 11 && bind) {
		sForbidClientReads = true;
		memset(sV62Instruction + 0x340, 0xad, 32);
		memset(sV62Instruction + 0x440, 0xae, 32);
		memset(sV62Dynamic + 0x4c260, 0xaf, 16);
		memset(sV62Dynamic + 0x4c2c0, 0xb0, 48);
		memset(sV62Surface, 0xb1, 4096);
		memset(sV62InternalSurface, 0xb2, 8192);
		memset(sV62BindlessSurface, 0xb3, 4096);
	} else if (sSourceEvent == 9 && !bind && source == sHeap + 0xb000) {
		// The effect policy reports identical results for both instruction
		// encodings, as checked independently by this scenario.
		sHeap[0xb001] ^= 0x01;
	} else
		return;
	sSourceEvent = 0;
	sSourceChanged = true;
}

extern "C" bool
fail_second_pass_copy(const void* source, size_t bytes)
{
	if (sOmitCubeTexture && (uintptr_t)source >= (uintptr_t)sCubeTexture
		&& (uintptr_t)source - (uintptr_t)sCubeTexture < kCubeTextureBytes) {
		sMissingTextureRead = true;
		return true;
	}
	if (sExternalConstant != NULL && source == sExternalConstant && bytes == 64)
		return false;
	if (sUnprintedVertex != NULL && (uintptr_t)source >= (uintptr_t)sUnprintedVertex) {
		const size_t offset = (uintptr_t)source - (uintptr_t)sUnprintedVertex;
		if (offset < 4096) {
			const bool first = offset < 72 && bytes <= 72 - offset;
			const bool second = offset >= 80 && offset < 152 && bytes <= 152 - offset;
			const bool permitted = sCubeTexture != NULL
				? offset < 240 && bytes <= 240 - offset : first || second;
			if (!sUseCapturedSourceVertices || !permitted) {
				sUnprintedVertexRead = true;
				return true;
			}
		}
	}
	if (sCopyStorage == NULL || bytes != sCopyTargetBytes)
		return false;
	if (source == sCopyScene)
		sSceneRead = true;
	if (source != sCopyPresent)
		return false;
	REQUIRE(sSceneRead && !sPresentReadFailed);
	sPresentReadFailed = true;
	return true;
}

struct Memory {
	alignas(4096) uint64 tables[192][512];
	bool used[192];
	uint64 pinCount;
	uint64 unpinCount;
	static bool Retain(void*) { return true; }
	static void Release(void*) {}
	static bool Table(void* opaque, IntelN100PpgttVm::Page& page)
	{
		Memory& m = *(Memory*)opaque;
		for (unsigned i = 0; i < 192; ++i) {
			if (m.used[i])
				continue;
			m.used[i] = true;
			page = {i + 1, m.tables[i], UINT64_C(0x1000000) + 4096 * i};
			return true;
		}
		return false;
	}
	static bool FreeTable(void* opaque, uint64 token)
	{
		Memory& m = *(Memory*)opaque;
		if (token == 0 || token > 192 || !m.used[token - 1])
			return false;
		m.used[token - 1] = false;
		return true;
	}
	static bool Pin(void* opaque, void* address, uint64& physical)
	{
		Memory& m = *(Memory*)opaque;
		if (sFailOwnerPin) {
			++sPinFailures;
			return false;
		}
		if (m.pinCount + 1 >= sizeof(sPins) / sizeof(sPins[0]))
			return false;
		physical = UINT64_C(0x40000000) + 4096 * ++m.pinCount;
		sPins[m.pinCount] = address;
		return true;
	}
	static bool Unpin(void* opaque, void* address, uint64 physical, bool)
	{
		const size_t i = (physical - UINT64_C(0x40000000)) / 4096;
		if (i >= sizeof(sPins) / sizeof(sPins[0]) || sPins[i] != address)
			return false;
		sPins[i] = NULL;
		++((Memory*)opaque)->unpinCount;
		return true;
	}
	static bool Valid(void*, uint64 p) { return intel_n100_ppgtt_page(p); }
};

// V77 client log values. VM bindings, lease, and backing pages are host fixtures.
static int
CheckV77SampleCapture()
{
	using OwnerRange = IntelN100Gen12SampledResourceResolver::OwnerRange;
	static Memory memory = {};
	static Vm vm;
	const Vm::Backend backend = {&memory, Memory::Retain, Memory::Release,
		Memory::Table, Memory::FreeTable, Memory::Pin, Memory::Unpin,
		&memory, Memory::Valid};
	alignas(4096) static uint8 table[2 << 20], surfaces[2 << 20], image[64 << 20];
	alignas(4096) static uint8 retainedDraw[4096];
	const uint64 tableBase = UINT64_C(0xc0000000);
	const uint64 surfaceBase = UINT64_C(0x140000000);
	const uint64 imageBase = UINT64_C(0xeffefbe00000);
	const uint64 batchSurfaceBase = tableBase + 0x40000;
	const uint32 entry = 0x7ffc0040;
	const uint32 descriptor[] = {0x331d7000, 0xe0000060, 0x017f01ff, 0x000007ff,
		0, 0x00080100, 0, 0x09770000, 0xfbe00000, 0xffffeffe, 0, 0, 0, 0, 0, 0};
	memcpy(table + 0x40068, &entry, sizeof(entry));
	memcpy(surfaces + 0x40, descriptor, sizeof(descriptor));
	REQUIRE(vm.Initialize(backend, IntelN100DirectoryUncached));
	{
		RenderBufferSession owner = {};
		owner.vm = &vm;
		static RenderQueueStorage storage;
		const uint64 savedHandle = sRenderBufferNextHandle;
		sRenderBufferNextHandle = 1000;
		auto ensure = [&](size_t bytes) {
			return RenderQueueEnsureArenaLocked(&owner, &storage, bytes);
		};
		REQUIRE(ensure(0) == B_BAD_VALUE && ensure(1048580) == B_BAD_VALUE);
		REQUIRE(ensure(16384) == B_OK && storage.arena->CommandCapacity(0) == 131072);
		const uint64 first = storage.commandHandle;
		uint64 ticket = 0;
		REQUIRE(storage.arena->Acquire(ticket));
		REQUIRE(ensure(131076) == B_BUSY && first == storage.commandHandle);
		REQUIRE(storage.arena->Cancel(ticket));
		// A retained draw image must continue to block command/index growth.
		REQUIRE(vm.BindKernelOwned(900, retainedDraw, UINT64_C(0x800000),
			sizeof(retainedDraw), 3, false));
		storage.drawSegments[0] = {900, 0, sizeof(retainedDraw), sizeof(retainedDraw),
			false, false, retainedDraw, UINT64_C(0x800000), true};
		storage.drawSegmentCount = 1;
		storage.drawBound = true;
		storage.drawAddress = retainedDraw;
		storage.drawGpu = UINT64_C(0x800000);
		storage.drawBytes = sizeof(retainedDraw);
		storage.drawMappingBytes = sizeof(retainedDraw);
		REQUIRE(ensure(131076) == B_BUSY && storage.commandHandle == first
			&& storage.drawBound && vm.HasBinding(900));
		REQUIRE(vm.Unbind(900, false));
		storage.drawBound = false;
		storage.drawSegmentCount = 0;
		storage.drawSegments[0] = {};
		storage.drawAddress = NULL;
		storage.drawGpu = 0;
		storage.drawBytes = 0;
		storage.drawMappingBytes = 0;
		storage.frameCharge = 4096;
		REQUIRE(ensure(131076) == B_BUSY && storage.commandHandle == first);
		storage.frameCharge = 0;
		storage.ownerFaulted = true;
		REQUIRE(ensure(131076) == B_BUSY && storage.commandHandle == first);
		storage.ownerFaulted = false;
		storage.rcsFaulted = true;
		REQUIRE(ensure(131076) == B_BUSY && storage.commandHandle == first);
		storage.rcsFaulted = false;
		storage.retireContextActive = true;
		REQUIRE(ensure(131076) == B_BUSY && storage.commandHandle == first);
		storage.retireContextActive = false;

		// Auxiliary retirement/cookie pages have their own lifetime. A valid
		// bind survives command-arena growth after its root lease is released.
		REQUIRE(RenderQueueEnsureAuxiliaryLocked(&storage) == B_OK);
		uint64 root = 0, lease = 0;
		REQUIRE(vm.AcquireRoot(root, lease));
		REQUIRE(RenderQueueBindAuxiliaryForLease(&owner, &storage, lease));
		REQUIRE(ensure(131076) == B_BUSY && storage.commandHandle == first);
		REQUIRE(vm.ReleaseRoot(lease, true));
		REQUIRE(ensure(131076) == B_OK && storage.arena->CommandCapacity(0) == 262144);
		REQUIRE(ensure(895180) == B_OK && storage.arena->CommandCapacity(0) == 1048576);
		REQUIRE(storage.auxiliaryBound && storage.auxiliaryArea >= B_OK
			&& vm.HasBinding(storage.auxiliarySegments[0].handle)
			&& vm.HasBinding(storage.auxiliarySegments[1].handle));
		REQUIRE(vm.AcquireRoot(root, lease));
		REQUIRE(RenderQueueBindAuxiliaryForLease(&owner, &storage, lease));
		REQUIRE(vm.ReleaseRoot(lease, true));
		const uint64 last = storage.commandHandle;
		REQUIRE(last > first && ensure(1048576) == B_OK && ensure(4) == B_OK
			&& storage.commandHandle == last && vm.BindingCount() == 4);
		REQUIRE(RenderQueueReleaseArenaLocked(&owner, &storage) && !vm.BindingCount());
		REQUIRE(!storage.auxiliaryBound && storage.auxiliaryArea < B_OK
			&& storage.auxiliaryAddress == NULL);
		sRenderBufferNextHandle = savedHandle;
	}
	REQUIRE(vm.Bind(5, table, tableBase, sizeof(table), 3, true));
	REQUIRE(vm.Bind(4, surfaces, surfaceBase, sizeof(surfaces), 3, true));
	REQUIRE(vm.Bind(26, image, imageBase, sizeof(image), 3, true));
	uint64 root = 0, lease = 0;
	REQUIRE(vm.AcquireRoot(root, lease));
	RenderBufferSession session = {};
	session.vm = &vm;
	RenderQueueTargetValidationContext context = {&session, lease};
	OwnerRange owner = {};
	uint32 copiedEntry = 0, copiedDescriptor[16] = {};
	REQUIRE(RenderQueueCopySampledState(&context, batchSurfaceBase + 0x68,
		sizeof(copiedEntry), &copiedEntry, owner));
	REQUIRE(copiedEntry == entry && owner.handle == 5 && owner.offset == 0x40068
		&& owner.allocationBase == tableBase && owner.allocationBytes == sizeof(table));
	REQUIRE(RenderQueueCopySampledState(&context, batchSurfaceBase + copiedEntry,
		sizeof(copiedDescriptor), copiedDescriptor, owner));
	REQUIRE(memcmp(copiedDescriptor, descriptor, sizeof(descriptor)) == 0
		&& owner.handle == 4 && owner.offset == 0x40
		&& owner.allocationBase == surfaceBase && owner.allocationBytes == sizeof(surfaces));
	using Policy = IntelN100Gen12SampledSurfaceState;
	Policy::SurfaceState state = {};
	Policy::SurfaceFootprint footprint = {};
	REQUIRE(Policy::Decode((const uint8*)copiedDescriptor, sizeof(copiedDescriptor), state));
	REQUIRE(Policy::ComputeFootprint(state, footprint));
	REQUIRE(state.baseAddress == imageBase && footprint.mainImageBytes == 786432);
	REQUIRE(RenderQueueResolveSampledRead(&context, state.baseAddress, footprint.mainImageBytes, owner));
	REQUIRE(owner.handle == 26 && owner.offset == 0 && owner.allocationBytes == sizeof(image));
	REQUIRE(!RenderQueueResolveSampledRead(&context, imageBase + sizeof(image) - 1, 2, owner));
	REQUIRE(vm.ReleaseRoot(lease, true));
	REQUIRE(!RenderQueueCopySampledState(&context, surfaceBase + 0x40,
		sizeof(copiedDescriptor), copiedDescriptor, owner));
	REQUIRE(vm.Unbind(26, false) && vm.Unbind(4, false) && vm.Unbind(5, false));
	REQUIRE(vm.Release() && memory.pinCount == memory.unpinCount);
	return 0;
}

#include "intel_n100_short_copy_test.inc"
// A successful close can leave a session pending. Observe it only
// from this single-threaded host fixture after the real reaper returns.
static status_t
ObserveHostClose(uint64 id)
{
	const status_t result = RenderBufferClose(id);
	mutex_lock(&sBufferLock);
	const auto* pending = FindRenderBufferSessionLocked(id);
	if (result == B_OK && pending != NULL) {
		const auto* queues = pending->queues;
		const auto* vm = pending->vm;
		dprintf("HOST pending id=%" B_PRIu64 " team=%" B_PRId32 " retire_active=%u "
			"owner_faulted=%u outstanding_tickets=%u root_leases=%u "
			"bindings=%u client_objects_present=%u\n",
			id, (int32)pending->owner, unsigned(queues && queues->retireContextActive),
			unsigned(queues && queues->ownerFaulted),
			queues && queues->arena ? queues->arena->OutstandingCount() : 0u,
			vm ? vm->RootLeaseCount() : 0u, vm ? vm->BindingCount() : 0u,
			unsigned(pending->objects != NULL));
	}
	mutex_unlock(&sBufferLock);
	return result;
}


#include "k-frame/owner_classification_test.inc"
#include "intel_n100_cts_owner_replay.h"

enum V78CopyScenario {
	kV78CopySucceeds, kV78CopyAliased, kV78CopyTruncated, kV78CopyChangedGeometry
};


static int
CheckV78StandaloneCopy(V78CopyScenario scenario)
{
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	using Resolver = IntelN100Gen12SampledResourceResolver;
	static Memory memory = {};
	static Vm vm;
	const Vm::Backend backend = {&memory, Memory::Retain, Memory::Release,
		Memory::Table, Memory::FreeTable, Memory::Pin, Memory::Unpin,
		&memory, Memory::Valid};
	alignas(4096) static uint8 command[4096], slot[4096], instruction[4096];
	alignas(4096) static uint8 table[4096], surfaces[4096], bindless[4096];
	alignas(4096) static uint8 dynamic[0x4e000], scratch[4096];
	alignas(4096) static uint8 source[262144], destination[262144];
	const uint64 commandGpu = UINT64_C(0xeffeffffb000);
	const uint64 scratchGpu = UINT64_C(0xeffeffffe000);
	const uint64 sourceGpu = UINT64_C(0xeffefff70000);
	const uint64 targetGpu = UINT64_C(0xeffefffb0000);
	const size_t commandBytes = sizeof(kN100V78StandaloneCopyBatch);
	uint32 sourceState[16];
	memcpy(sourceState, kN100V78CopySourceSurface, sizeof(sourceState));
	if (scenario == kV78CopyAliased)
		sourceState[8] = kN100V78CopyDestinationSurface[8];
	memcpy(command, kN100V78StandaloneCopyBatch, commandBytes);
	memcpy(instruction, kN100V78StandaloneCopyFragment, sizeof(kN100V78StandaloneCopyFragment));
	memcpy(table, kN100V78CopyBindingTable, sizeof(kN100V78CopyBindingTable));
	memcpy(surfaces, kN100V78CopyDestinationSurface, sizeof(kN100V78CopyDestinationSurface));
	memcpy(surfaces + 64, sourceState, sizeof(sourceState));
	memcpy(dynamic + 0x4c000, kN100V78CopyPositions, sizeof(kN100V78CopyPositions));
	memcpy(dynamic + 0x4c040, kN100V78CopyVaryings, sizeof(kN100V78CopyVaryings));
	memcpy(dynamic + 0x440c0, kN100V78CopySampler, sizeof(kN100V78CopySampler));
	memcpy(dynamic + 0x44040, kN100V78CopyCcViewports, sizeof(kN100V78CopyCcViewports));
	memcpy(dynamic + 0x44080, kN100V78CopyColorCalc, sizeof(kN100V78CopyColorCalc));
	memcpy(dynamic + 0x48000, kN100V78CopyBlend, sizeof(kN100V78CopyBlend));
	// Retained sampler points at offset zero; the log has no border bytes.
	// The model supplies a zero border, as in the existing typed readback fixture.
	memset(source, 0x4a, sizeof(source));
	REQUIRE(vm.Initialize(backend, IntelN100DirectoryUncached));
	REQUIRE(vm.Bind(100, command, commandGpu, sizeof(command), 3, true));
	const size_t sourceBytes = scenario == kV78CopyTruncated ? sizeof(source) - 4096 : sizeof(source);
	REQUIRE(vm.Bind(101, source, sourceGpu, sourceBytes, 3, true));
	REQUIRE(vm.Bind(102, destination, targetGpu, sizeof(destination), 3, true));
	REQUIRE(vm.Bind(103, scratch, scratchGpu, sizeof(scratch), 3, true));
	REQUIRE(vm.BindKernelOwned(104, slot, 0x2000000, sizeof(slot), 3, false));
	REQUIRE(vm.Bind(105, instruction, UINT64_C(0x300000000), sizeof(instruction), 3, true));
	REQUIRE(vm.Bind(106, table, UINT64_C(0xc0000000), sizeof(table), 3, true));
	REQUIRE(vm.Bind(107, surfaces, UINT64_C(0x100000000), sizeof(surfaces), 3, true));
	REQUIRE(vm.Bind(108, bindless, UINT64_C(0x140000000), sizeof(bindless), 3, true));
	REQUIRE(vm.Bind(109, dynamic, UINT64_C(0x3c0000000), sizeof(dynamic), 3, true));
	static Arena arena;
	const Arena::SlotConfig slotConfig = {104, 0x2000000, slot, sizeof(slot)};
	REQUIRE(arena.Initialize(vm, &slotConfig, 1));
	uint64 root = 0, lease = 0, ticket = 0;
	REQUIRE(vm.AcquireRoot(root, lease));
	Vm::ClientRange selected = {};
	REQUIRE(vm.ResolveClientBufferRangeForSnapshot(lease, 100, 0, commandBytes, false, selected));
	REQUIRE(arena.Acquire(ticket) && arena.Snapshot(ticket, lease, commandGpu, commandBytes));
	const Arena::ChainEntry entry = {ticket, commandGpu, commandBytes};
	static RenderQueuePreflight proof = {};
	Analyzer::Report report = {};
	REQUIRE(arena.AnalyzeRenderStream(lease, &entry, 1, proof.workspace, proof.analysis,
		&report, Analyzer::RenderStageState::kBtpAlignment32Byte, scratchGpu + 0x100)
		== Analyzer::Success);
	REQUIRE(proof.analysis.IsSingleTypedDraw() && proof.analysis.rectangleCopy.valid);
	static RenderQueueStorage storage;
	storage.arena = &arena;
	RenderBufferSession session = {};
	session.vm = &vm;
	const auto bindingsBefore = vm.BindingCount();
	const bool authorized = RenderQueueValidateDrawShaders(&session, &storage, lease,
		proof.analysis, &proof);
	if (scenario == kV78CopyAliased || scenario == kV78CopyTruncated) {
		const auto reason = scenario == kV78CopyAliased
			? Resolver::kAliasedImageAndRenderTarget : Resolver::kOwnerResolveFailed;
		REQUIRE(!authorized && proof.drawTrace.operation == INTEL_RENDER_DRAW_SAMPLED_RESOURCES
			&& proof.drawTrace.reason == reason);
		REQUIRE(!storage.drawBound && storage.drawImage.cpuBase == NULL
			&& vm.BindingCount() == bindingsBefore && vm.RootStateFor(lease) == Vm::RootLeaseAcquired);
	} else {
		REQUIRE(authorized && storage.shaderEvidenceCount == 1
			&& storage.renderTargetMetadataCount == 1);
		const auto& evidence = storage.shaderEvidence[0];
		const Snapshot::ShaderSpan fragment = {&evidence.analysis, evidence.gpuAddress,
			evidence.programBytes, true};
		const auto& target = storage.renderTargetMetadata[0];
		const Snapshot::SampledResourceView sampled = {&proof.sampledInput, &proof.sampledOutput,
			proof.sampledStaging, sizeof(proof.sampledStaging)};
		REQUIRE(Snapshot::PlanDraw(commandGpu, commandBytes, 1, proof.analysis,
			{}, fragment, target, sampled, proof.drawPlan) == Snapshot::kSuccess);
		REQUIRE(RenderQueueBindDrawImageForLease(&session, &storage, lease, proof.drawPlan));
		const void* frozenCommand = NULL;
		size_t frozenBytes = 0;
		REQUIRE(arena.GetSnapshot(vm, lease, ticket, selected, &frozenCommand, &frozenBytes)
			&& frozenBytes == commandBytes);
		RenderQueueOwnerSnapshotContext context = {&session, lease, &target, &proof,
			&arena, ticket};
		if (scenario == kV78CopyChangedGeometry)
			dynamic[0x4c040 + 19] ^= 0x80;
		const auto built = Snapshot::BuildDraw((const uint32*)frozenCommand, commandBytes, commandGpu,
			1, proof.drawPlan, proof.analysis, {}, fragment, target, sampled, lease,
			storage.drawGpu, storage.drawAddress, storage.drawMappingBytes,
			RenderQueueCopyOwnerRange, RenderQueueRevalidateOwnerImage,
			&context, storage.drawImage, proof.sampledRecheck);
		if (scenario == kV78CopyChangedGeometry) {
			REQUIRE(built == Snapshot::kInvalidProof && storage.drawImage.cpuBase == NULL);
			REQUIRE(vm.RootStateFor(lease) == Vm::RootLeaseAcquired);
			REQUIRE(RenderQueueReleaseDrawImageLocked(&session, &storage, lease, false));
			REQUIRE(vm.BindingCount() == bindingsBefore);
		} else {
			REQUIRE(built == Snapshot::kSuccess);
			bool foundSource = false;
			for (size_t i = 0; i < storage.drawImage.resourceCount; ++i) {
				const auto& span = storage.drawImage.resources[i];
				if (span.kind != Snapshot::kSampledImage)
					continue;
				REQUIRE(!foundSource && !span.gpuWrites && span.sourceGpu == sourceGpu
					&& span.byteSize == sizeof(source) && span.ownerGpu % 65536 == 0
					&& memcmp(span.ownerCpu, source, sizeof(source)) == 0);
				foundSource = true;
			}
			REQUIRE(foundSource);
			RenderQueueTransactionContext request = {};
			request.session = &session;
			request.storage = &storage;
			request.lease = lease;
			REQUIRE(RenderQueueCaptureCompletionOutputs(&session, &storage, lease, proof,
				request.completionOutputs, request.clientTargetGpu, request.clientTargetBytes,
				request.ownerTargetCpu));
			REQUIRE(request.completionOutputs.count == 1 && request.clientTargetGpu == targetGpu
				&& request.clientTargetBytes == sizeof(destination));
			memset(request.ownerTargetCpu, 0x39, sizeof(destination));
			REQUIRE(!RenderQueueWritebackOutput(&request) && destination[0] == 0);
			REQUIRE(vm.BeginRootPublication(lease) && vm.ConfirmRootPublished(lease));
			REQUIRE(RenderQueueWritebackOutput(&request) && vm.ConfirmRootRetired(lease));
			for (size_t i = 0; i < sizeof(source); ++i)
				REQUIRE(source[i] == 0x4a && destination[i] == 0x39);
		}
	}
	REQUIRE(arena.Cancel(ticket) && vm.ReleaseRoot(lease, true));
	if (scenario == kV78CopySucceeds)
		REQUIRE(RenderQueueReleaseDrawImageLocked(&session, &storage, 0, true));
	REQUIRE(arena.Uninitialize());
	for (uint64 i = 100; i <= 109; ++i)
		REQUIRE(vm.Unbind(i, false));
	REQUIRE(vm.Release() && memory.pinCount == memory.unpinCount);
	return 0;
}

// Exercises the captured seven-operation V81W batch through the lease-backed
// submission arena. Mesh/index bytes and VM mappings are reconstructed host
// fixtures; only the captured command words and addresses are physical inputs.
static int
CheckRm006ArenaGrammar(bool omitUniformAllocation)
{
	static Memory memory = {};
	static Vm vm;
	const Vm::Backend backend = {&memory, Memory::Retain, Memory::Release,
		Memory::Table, Memory::FreeTable, Memory::Pin, Memory::Unpin,
		&memory, Memory::Valid};
	const uint64 commandGpu = UINT64_C(0xeffeffff1000);
	alignas(4096) static uint8 table[4096];
	const uint64 meshBase = UINT64_C(0x744000000);
	alignas(4096) static uint8 command[8192], dynamic[0x200000], color[0xc0000],
		uniforms[4096], meshes[0x60000], sync[4096], slot[8192], scratch[65536];
	memcpy(command, kRm006Batch, sizeof(kRm006Batch));
	REQUIRE(vm.Initialize(backend, IntelN100DirectoryUncached));
	REQUIRE(vm.Bind(1, command, commandGpu, sizeof(command), 3, true));
	REQUIRE(vm.Bind(2, dynamic, UINT64_C(0x3c0000000), sizeof(dynamic), 3, true));
	REQUIRE(vm.Bind(3, color, UINT64_C(0xeffefbee0000), sizeof(color), 3, true));
	if (!omitUniformAllocation)
		REQUIRE(vm.Bind(4, uniforms, UINT64_C(0x7400c0000), sizeof(uniforms), 3, true));
	REQUIRE(vm.Bind(5, meshes, meshBase, sizeof(meshes), 3, true));
	REQUIRE(vm.Bind(6, sync, UINT64_C(0xeffeffffe000), sizeof(sync), 3, true));
	REQUIRE(vm.Bind(9, table, UINT64_C(0xc0040000), sizeof(table), 3, true));
	uint16 sphere[6762];
	size_t index = 0;
	for (unsigned face = 0; face < 6; ++face) {
		for (unsigned y = 0; y < 23; ++y) {
			const unsigned first = face * 24 * 24 + y * 24;
			for (unsigned x = 0; x < 24; ++x) {
				sphere[index++] = first + x;
				sphere[index++] = first + x + 24;
			}
			sphere[index++] = UINT16_MAX;
		}
	}
	REQUIRE(index == B_COUNT_OF(sphere));
	const size_t offsets[] = {0x5c000, 0x1c000, 0x3c000};
	for (size_t draw = 0; draw < B_COUNT_OF(offsets); ++draw)
		memcpy(meshes + offsets[draw], sphere, sizeof(sphere));
	const Arena::SlotConfig commands = {7, 0x2000000, slot, sizeof(slot)};
	const Arena::IndexScratchConfig scratchConfig = {8, 0x2100000,
		scratch, sizeof(scratch)};
	static_assert(3 * sizeof(sphere) == 40572,
		"three RM006 index snapshots require 40,572 bytes");
	REQUIRE(3 * sizeof(sphere) <= scratchConfig.capacity);
	REQUIRE(vm.BindKernelOwned(7, slot, commands.gpuAddress, sizeof(slot), 3, false));
	REQUIRE(vm.BindKernelOwned(8, scratch, scratchConfig.gpuAddress,
		scratchConfig.capacity, 3, false));
	static Arena arena;
	REQUIRE(arena.Initialize(vm, &commands, 1, &scratchConfig, 1));
	uint64 root = 0, lease = 0, ticket = 0;
	REQUIRE(vm.AcquireRoot(root, lease) && arena.Acquire(ticket));
	REQUIRE(arena.Snapshot(ticket, lease, commandGpu, sizeof(kRm006Batch)));
	const Arena::ChainEntry entry = {ticket, commandGpu, sizeof(kRm006Batch)};
	Analyzer::Workspace workspace = {};
	Analyzer::Analysis analysis = {};
	Analyzer::StagedDrawAnalysis staged = {};
	Analyzer::Report report = {};
	const Arena::ChainEntry wrongTicket = {ticket + 1, commandGpu,
		sizeof(kRm006Batch)};
	REQUIRE(arena.AnalyzeRenderStream(lease, &wrongTicket, 1, workspace, analysis,
		&report, Analyzer::RenderStageState::kBtpAlignment32Byte,
		UINT64_C(0xeffeffffe100), &staged, false, true, 2, true)
		== Analyzer::NotStaged);
	REQUIRE(arena.AnalyzeRenderStream(lease + 1, &entry, 1, workspace, analysis,
		&report, Analyzer::RenderStageState::kBtpAlignment32Byte,
		UINT64_C(0xeffeffffe100), &staged, false, true, 2, true)
		== Analyzer::InvalidLease);
	REQUIRE(arena.AnalyzeRenderStream(lease, &entry, 1, workspace, analysis,
		&report, Analyzer::RenderStageState::kBtpAlignment32Byte,
		UINT64_C(0xeffeffffe100), &staged, false, true, 3, true)
		== Analyzer::InvalidArgument);
	REQUIRE(staged.count == 0 && arena.FreeIndexScratchCount() == 1);
	// Follow the production schedule selection, without supplying the
	// seven-operation depth grammar as a hint to the analyzer.
	const uint64 scratchGpu = UINT64_C(0xeffeffffe100);
	const auto initial = arena.AnalyzeRenderStream(lease, &entry, 1,
		workspace, analysis, &report, Analyzer::RenderStageState::kBtpAlignment32Byte,
		scratchGpu);
	REQUIRE(initial == Analyzer::UnsupportedPacket && report.packet == UINT32_C(0x784e0002));
	const auto result = RenderQueueAnalyzeStagedFallbacks(arena, lease, entry,
		workspace, analysis, report, initial, scratchGpu, staged,
		report.packet == UINT32_C(0x784e0002));
	dprintf("RM006 arena result=%u dword=%zu packet=0x%08x count=%zu\n",
		unsigned(result), report.dwordOffset, report.packet, size_t(staged.count));
	if (omitUniformAllocation) {
		REQUIRE(result == Analyzer::UnsupportedPacket && report.dwordOffset == 682
			&& staged.count == 0);
	} else {
		REQUIRE(result == Analyzer::Success && staged.count == 7
			&& staged.ExpectedCount() == 7 && staged.sceneDepthClear
			&& staged.additionalSceneDraws == 2);
		const uint32_t expectedBtp[] = {0x40, 0x80, 0xa0};
		for (size_t i = 0; i < B_COUNT_OF(expectedBtp); ++i)
			REQUIRE(staged.operations[staged.TriangleIndex() + i]
				.renderStages.vertex.bindingTablePointerOffset == expectedBtp[i]);
		// The command encodes instruction-relative offsets. Shader evidence
		// from the VM resolver uses absolute addresses, including at presentation.
		using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;
		const size_t draws[] = {2, 3, 4, 6};
		for (size_t i : draws) {
			REQUIRE(staged.GetOperation(i, analysis));
			auto& draw = analysis.drawState;
			RenderQueueShaderEvidence evidence = {};
			evidence.stage = ShaderPolicy::kVertexStage;
			evidence.gpuAddress = i == 6 ? UINT64_C(0x300000d80) : UINT64_C(0x300000180);
			REQUIRE(RenderQueueLightingShaderMatches(draw, evidence));
			evidence.gpuAddress = draw.renderStages.vertex.kernelStartPointer;
			REQUIRE(!RenderQueueLightingShaderMatches(draw, evidence));
			evidence.stage = ShaderPolicy::kFragmentStage;
			evidence.gpuAddress = i == 6 ? UINT64_C(0x300000ec0) : UINT64_C(0x300000500);
			REQUIRE(RenderQueueLightingShaderMatches(draw, evidence));
			evidence.gpuAddress += 64;
			REQUIRE(!RenderQueueLightingShaderMatches(draw, evidence));
			evidence.gpuAddress -= 64;
			for (auto& enabled : draw.renderStages.pixel.dispatchEnabled)
				enabled = false;
			REQUIRE(!RenderQueueLightingShaderMatches(draw, evidence));
		}
		// V81W command sites, reconstructed V81T shader and V91 transforms.
		// Bindings, descriptor locations, lease and ticket are host fixtures.
		static RenderQueuePreflight proof = {};
		static RenderQueueStorage storage;
		storage.arena = &arena;
		RenderBufferSession session = {};
		session.vm = &vm;
		proof.staged = staged;
		Vm::ClientRange selected = {};
		REQUIRE(vm.ResolveClientBufferRangeForSnapshot(lease, 1, 0,
			sizeof(kRm006Batch), false, selected));
		const void* frozen = NULL;
		size_t bytes = 0;
		REQUIRE(arena.GetSnapshot(vm, lease, ticket, selected, &frozen, &bytes));
		REQUIRE(bytes == sizeof(kRm006Batch));
		for (size_t i = 2; i <= 4; ++i) {
			REQUIRE(staged.GetOperation(i, analysis));
			auto& evidence = proof.stagedVertices[i];
			evidence.stage = ShaderPolicy::kVertexStage;
			evidence.gpuAddress = UINT64_C(0x300000180);
			REQUIRE(ShaderPolicy::FindProgramSpan(kRm006V81tVertexProgram,
				sizeof(kRm006V81tVertexProgram), evidence.stage, evidence.analysis,
				evidence.programBytes) == ShaderPolicy::Success);
			const size_t sphereIndex = i - 2;
			const size_t btp = expectedBtp[sphereIndex];
			const uint32 slotOffset = 0x200 + sphereIndex * 64;
			const size_t uniformOffset = 0x4c0 + sphereIndex * 64;
			const uint64 payload = UINT64_C(0x7400c0000) + uniformOffset;
			uint32 descriptor[16] = {0x87fd4000, 0x60000000, 47};
			descriptor[8] = uint32(payload);
			descriptor[9] = uint32(payload >> 32);
			descriptor[11] = 48;
			memcpy(table + btp + 12, &slotOffset, sizeof(slotOffset));
			memcpy(table + slotOffset, descriptor, sizeof(descriptor));
			memcpy(uniforms + uniformOffset, kRm006V91TransformWords[sphereIndex], 48);
			auto resolve = [&](uint64 rootLease, uint64 selectedTicket) {
				return RenderQueueResolveStagedRawRead(&session, &storage,
					rootLease, selectedTicket, selected, frozen, bytes, i, analysis, proof);
			};
			REQUIRE(!resolve(lease + 1, ticket) && !resolve(lease, ticket + 1));
			REQUIRE(!proof.rawReads[i].valid && proof.stagedRawViews[i].output == NULL);
			REQUIRE(resolve(lease, ticket));
			const auto& read = proof.rawReads[i];
			REQUIRE(read.valid && read.input.btpAlignmentBytes == 32
				&& read.output.rootLease == lease && read.output.ticket == ticket
				&& read.output.operationIndex == i && read.output.payloadAddress == payload
				&& read.output.bindingEntryAddress == UINT64_C(0xc0040000) + btp + 12
				&& read.output.descriptorAddress == UINT64_C(0xc0040000) + slotOffset
				&& read.output.descriptorOwner.handle == 9 && read.output.payloadOwner.handle == 4);
			memset(uniforms + uniformOffset, 0x55, 48);
			memset(table + slotOffset, 0, sizeof(descriptor));
			REQUIRE(memcmp(read.bytes + read.output.payloadOffset,
				kRm006V91TransformWords[sphereIndex], 48) == 0);
			REQUIRE(memcmp(read.bytes + read.output.descriptorOffset,
				descriptor, sizeof(descriptor)) == 0);
			REQUIRE(!resolve(lease, ticket));
			REQUIRE(!read.valid && proof.stagedRawViews[i].output == NULL);
		}
		memset(meshes, 0x5a, sizeof(meshes));
		uint16 copied[6762];
		for (size_t i = 0; i < B_COUNT_OF(offsets); ++i) {
			REQUIRE(arena.CopyRenderIndexSnapshot(ticket, lease, meshBase + offsets[i],
				sizeof(copied), copied));
			REQUIRE(memcmp(copied, sphere, sizeof(copied)) == 0);
		}
		REQUIRE(!arena.CopyRenderIndexSnapshot(ticket + 1, lease, meshBase + offsets[0],
			sizeof(copied), copied));
		REQUIRE(!arena.CopyRenderIndexSnapshot(ticket, lease + 1, meshBase + offsets[0],
			sizeof(copied), copied));
		REQUIRE(!arena.CopyRenderIndexSnapshot(ticket, lease, meshBase + offsets[0] + 1,
			sizeof(copied), copied));
	}
	REQUIRE(arena.Cancel(ticket));
	REQUIRE(vm.ReleaseRoot(lease, true) && arena.Uninitialize());
	for (uint64 handle = 1; handle <= 6; ++handle) {
		if (omitUniformAllocation && handle == 4)
			continue;
		REQUIRE(vm.Unbind(handle, false));
	}
	REQUIRE(vm.Unbind(9, false));
	REQUIRE(vm.Unbind(7, false) && vm.Unbind(8, false));
	REQUIRE(vm.Release() && memory.pinCount == memory.unpinCount);
	return 0;
}


static void
CheckDrawImageRollback(RenderBufferSession& session, uint64 lease)
{
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	static Snapshot::StagedDrawPlan plan = {};
	plan.targetGpuAlignment = 4096;
	plan.imageBytes = plan.imageMappingBytes = 8192;
	plan.spanCount = 2;
	plan.spans[0].kind = Snapshot::kCommand;
	plan.spans[1].kind = Snapshot::kRenderTarget;
	for (size_t i = 0; i < 2; ++i) {
		plan.spans[i].logicalBytes = plan.spans[i].mappingBytes = 4096;
		plan.spans[i].imageOffset = i * 4096;
		plan.spans[i].gpuWrites = i == 1;
	}
	for (unsigned mode = 0; mode < 4; ++mode) {
		const bool nullAddress = mode < 2;
		const bool failedDelete = (mode & 1) != 0;
		RenderQueueStorage storage;
		set_store_faults(nullAddress, failedDelete);
		sFailOwnerPin = !nullAddress;
		unsigned failures = sPinFailures;
		const unsigned bindings = session.vm->BindingCount();
		REQUIRE(!RenderQueueBindDrawImageForLease(&session, &storage, lease, plan));
		REQUIRE(!storage.drawBound && session.vm->BindingCount() == bindings);
		REQUIRE((sPinFailures != failures) == !nullAddress);
		REQUIRE(storage.ownerFaulted == failedDelete);
		REQUIRE(storage.drawArea == (failedDelete ? 42 : -1));
		REQUIRE((storage.drawAddress != NULL) == (failedDelete && !nullAddress));
		set_store_faults(false, false);
		sFailOwnerPin = false;
		if (failedDelete)
			REQUIRE(delete_area(storage.drawArea) == B_OK);
	}
	// Model a tiled surface after a page-sized command/state prefix.
	// The GPU address of the target must be aligned independently of
	// the start of the allocation. Include a post-sync page at the end.
	plan.targetGpuAlignment = 65536;
	plan.spanCount = 3;
	plan.spans[2].logicalBytes = plan.spans[2].mappingBytes = 4096;
	plan.spans[2].gpuWrites = true;
	plan.spans[2].kind = Snapshot::kPostSyncScratch;
	plan.spans[1].logicalBytes = plan.spans[1].mappingBytes = 0x80000;
	for (size_t pages = 1; pages <= 16; ++pages) {
		RenderQueueStorage storage;
		const unsigned bindings = session.vm->BindingCount();
		const size_t offset = pages * 4096;
		plan.spans[0].logicalBytes = plan.spans[0].mappingBytes = offset;
		plan.spans[1].imageOffset = offset;
		plan.spans[2].imageOffset = offset + 0x80000;
		plan.imageBytes = plan.imageMappingBytes = offset + 0x81000;
		REQUIRE(RenderQueueBindDrawImageForLease(&session, &storage, lease, plan));
		REQUIRE((storage.drawGpu + offset) % 65536 == 0 && storage.drawBound);
		REQUIRE(RenderQueueReleaseDrawImageLocked(&session, &storage, lease, false));
		REQUIRE(session.vm->BindingCount() == bindings);
	}
	// A common nonzero residue permits both targets to share one base.
	plan.spans[2].kind = Snapshot::kRenderTarget;
	plan.spans[0].logicalBytes = plan.spans[0].mappingBytes = 4096;
	plan.spans[1].imageOffset = 4096;
	plan.spans[2].imageOffset = 4096 + 0x80000;
	plan.imageBytes = plan.imageMappingBytes = 4096 + 0x81000;
	RenderQueueStorage storage;
	REQUIRE(RenderQueueBindDrawImageForLease(&session, &storage, lease, plan));
	REQUIRE((storage.drawGpu + 4096) % 65536 == 0);
	REQUIRE(RenderQueueReleaseDrawImageLocked(&session, &storage, lease, false));

	// Two targets separated by one page cannot both be 64 KiB aligned.
	plan.spans[1].mappingBytes = plan.spans[1].logicalBytes = 4096;
	plan.spans[2].imageOffset = 8192;
	plan.imageBytes = plan.imageMappingBytes = 12288;
	REQUIRE(!RenderQueueBindDrawImageForLease(&session, &storage, lease, plan));
	REQUIRE(storage.drawArea < B_OK && !storage.drawBound);
}


static void
CheckReadbackShaderEvidence()
{
	static RenderQueuePreflight proof = {};
	proof.sampledOutput.pairCount = 1;
	proof.sampledOutput.stage = IntelN100Gen12SampledResourceResolver::kFragmentStage;
	for (unsigned mode = 0; mode < 4; ++mode) {
		proof.staged.textured = mode == 1;
		proof.staged.twoPass = mode >= 2;
		proof.staged.twoPassReadback = mode == 3;
		const size_t finalOp = mode == 3 ? 4 : (mode == 0 ? 2 : 3);
		auto& shader = proof.stagedFragments[finalOp];
		shader.programBytes = 16;
		REQUIRE(RenderQueueBindStagedReadbackEvidence(proof));
		REQUIRE(proof.sampledInput.shader.analysis == &shader.analysis);
		shader.programBytes = 0;
		proof.stagedFragments[proof.staged.TriangleIndex()].programBytes = 16;
		REQUIRE(!RenderQueueBindStagedReadbackEvidence(proof));
		proof.stagedFragments[proof.staged.TriangleIndex()].programBytes = 0;
	}
}


static void
CheckSampleClassification()
{
	Analyzer::StagedDrawAnalysis staged = {};
	staged.textured = true;
	staged.count = staged.ExpectedCount();
	staged.operations[staged.TriangleIndex()].captured = true;
	staged.operations[staged.TriangleIndex()].singleDirectDraw = true;
	Analyzer::Analysis operation = {};
	REQUIRE(staged.GetOperation(staged.TriangleIndex(), operation));
	REQUIRE(operation.uploadedTextureSample);
	staged.textured = false;
	staged.twoPass = true;
	staged.operations[staged.SecondTriangleIndex()].captured = true;
	staged.operations[staged.SecondTriangleIndex()].singleDirectDraw = true;
	REQUIRE(staged.GetOperation(staged.SecondTriangleIndex(), operation));
	REQUIRE(!operation.uploadedTextureSample);
}

static void
FillClientHeap(uint8* base, bool capturedShaders = false)
{
	// The captured batch starts one page into this BO. Give each target its
	// own surface descriptor in the same physical binding-table allocation.
	const uint32 fs[] = {0x00040032, 4, 0x50007044, 0x00c40000};
	const uint32 sample[] = {0x00030031, 0x000c0000, 0x20040014, 0x00800000};
	const uint32 vs[] = {0x00030031, 4, 0x600e7024, 0x02200000};
	const float rect[] = {256, 256, 0, 0, 256, 0, 0, 0, 0};
	memcpy(base + 0x1000, kN100Rm001R8TwoPassBatch, sizeof(kN100Rm001R8TwoPassBatch));
	memcpy(base + 0x2000, fs, sizeof(fs));
	memcpy(base + 0x4000, rect, sizeof(rect));
	memcpy(base + 0x5000, vs, sizeof(vs));
	memcpy(base + 0x6000, fs, sizeof(fs));
	memcpy(base + 0x9000, rect, sizeof(rect));
	memcpy(base + 0xa000, vs, sizeof(vs));
	memcpy(base + 0xb000, sample, sizeof(sample));
	memcpy(base + 0xb010, fs, sizeof(fs));
	if (capturedShaders) {
		memcpy(base + 0x2000, kN100R7ClearFragment, sizeof(kN100R7ClearFragment));
		memcpy(base + 0x5000, kN100R7SceneVertex, sizeof(kN100R7SceneVertex));
		memcpy(base + 0x6000, kN100R7SceneFragment, sizeof(kN100R7SceneFragment));
		memcpy(base + 0xa000, kN100R7PresentVertex, sizeof(kN100R7PresentVertex));
		memcpy(base + 0xb000, kN100R7PresentFragment, sizeof(kN100R7PresentFragment));
	}
	uint32* table = (uint32*)(base + 0xc000);
	table[0x20 / 4] = table[0x40 / 4] = 0x100;
	table[0x60 / 4] = table[0x80 / 4] = 0x200;
	table[0x88 / 4] = 0x2c0;
	const uint32 scene[] = {0x231d7000, 0xe0000040, 0x00ff00ff, 1023,
		0, 0x80100, 0, 0x09770000, 0x40000000, 0, 0, 0, 0, 0, 0, 0};
	memcpy(base + 0xc100, scene, sizeof(scene));
	memcpy(base + 0xc200, scene, sizeof(scene));
	table[(0x200 + 32) / 4] = 0x41000000;
	memcpy(base + 0xc2c0, scene, sizeof(scene));
	const uint32 sampler[] = {(1U << 14) | (1U << 17) | (1U << 20)
		| (2U << 27) | (1U << 30), 0, 0x540, 2U | (1U << 3)};
	memcpy(base + 0xd4a0, sampler, sizeof(sampler));
}

// Check the completion-proof builder independently of single-pass command
// decoding. Real target metadata comes from resolving client descriptors.
static void
CheckSinglePassOutputs(RenderBufferSession& session, const RenderQueuePreflight& built,
	uint64 lease, uint32* presentDescriptor)
{
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	using Target = IntelN100Gen12RenderTargetValidator;
	using Completion = IntelN100Gen12CompletionOutputs;
	static RenderQueueStorage single;
	static RenderQueuePreflight proof = {};
	static uint8 owner[4096 + 3 * 262144];
	single.drawImage.cpuBase = owner;
	single.drawImage.gpuBase = 0x80000000;
	single.drawImage.lifetimeToken = lease;
	single.drawImage.commandMappingBytes = 4096;
	single.drawImage.imageMappingBytes = sizeof(owner);

	Analyzer::Analysis clear = {};
	REQUIRE(built.staged.GetOperation(2, clear));
	const auto& shader = built.stagedFragments[2];
	Target::ShaderEvidence evidence = {&shader.analysis, shader.gpuAddress, shader.programBytes, true};
	RenderQueueTargetValidationContext client = {&session, lease};
	Target::Metadata upload;
	uint32 saved = presentDescriptor[8];
	presentDescriptor[8] = 0x42000000;
	REQUIRE(Target::Resolve(clear, evidence, RenderQueueCopyTargetState,
		RenderQueueResolveWritableTarget, &client, upload) == Target::kSuccess);
	presentDescriptor[8] = saved;

	const Target::Metadata targets[] = {built.stagedTargets[0], built.stagedTargets[2], upload};
	const Snapshot::ResourceKind kinds[] = {Snapshot::kRenderTarget,
		Snapshot::kReadbackBuffer, Snapshot::kUploadedTexture};
	for (size_t i = 0; i < 3; ++i) {
		const auto& target = targets[i].Target();
		auto& r = single.drawImage.resources[i];
		size_t offset = 4096 + i * 262144;
		r.kind = kinds[i];
		r.ownerGpu = single.drawImage.gpuBase + offset;
		r.ownerCpu = owner + offset;
		r.sourceGpu = target.requestedAddress;
		r.sourceBytes = r.byteSize = r.mappingBytes = target.requestedBytes;
		r.gpuWrites = true;
	}
	single.renderTargetMetadata[0] = targets[0];
	for (unsigned mode = 0; mode < 2; ++mode) {
		proof.staged.textured = mode != 0;
		proof.staged.count = proof.staged.ExpectedCount();
		proof.stagedTargets[0] = upload;
		proof.stagedTargets[proof.staged.ClearIndex()] = targets[0];
		proof.stagedTargets[proof.staged.TriangleIndex()] = targets[0];
		proof.stagedTargets[proof.staged.ReadbackIndex()] = targets[1];
		single.drawImage.resourceCount = 2 + mode;
		Completion outputs = {};
		uint64 finalGpu;
		size_t finalSize;
		void* finalCpu;
		REQUIRE(RenderQueueCaptureCompletionOutputs(&session, &single, lease, proof,
			outputs, finalGpu, finalSize, finalCpu));
		REQUIRE(outputs.count == single.drawImage.resourceCount);
		for (size_t i = 0; i < outputs.count; ++i) {
			bool matched = false;
			for (size_t j = 0; j < outputs.count; ++j) {
				const auto& out = outputs.outputs[j];
				matched |= out.handle == targets[i].Target().handle
					&& out.gpuAddress == targets[i].Target().requestedAddress
					&& out.length == targets[i].Target().requestedBytes;
			}
			REQUIRE(matched);
		}
		if (mode == 0) {
			single.drawImage.resources[1].sourceGpu = upload.Target().requestedAddress;
			REQUIRE(!RenderQueueCaptureCompletionOutputs(&session, &single, lease, proof,
				outputs, finalGpu, finalSize, finalCpu));
			single.drawImage.resources[1].sourceGpu = targets[1].Target().requestedAddress;
		}
	}
}

static void
CheckCompletion(RenderBufferSession& session, RenderQueueStorage& storage, uint64 lease,
	const RenderQueuePreflight& preflight, uint8* scene, uint8* present, size_t bytes)
{
	RenderQueueTransactionContext request = {};
	request.session = &session;
	request.storage = &storage;
	request.lease = lease;
	REQUIRE(RenderQueueCaptureCompletionOutputs(&session, &storage, lease, preflight,
		request.completionOutputs, request.clientTargetGpu, request.clientTargetBytes,
		request.ownerTargetCpu));
	REQUIRE(request.completionOutputs.count == 2 && request.clientTargetGpu == 0x41000000
		&& request.clientTargetBytes == bytes && request.ownerTargetCpu != NULL);
	for (size_t i = 0; i < request.completionOutputs.count; ++i) {
		const auto& output = request.completionOutputs.outputs[i];
		REQUIRE(output.length == bytes && output.gpuAddress == (i == 0 ? 0x40000000 : 0x41000000));
		memset((void*)output.ownerBytes, i == 0 ? 0x51 : 0xa2, bytes);
	}
	REQUIRE(!RenderQueueWritebackOutput(&request));
	// Simulate the lifecycle event that authorizes the CPU writeback. The
	// graphics engine itself is not run by this host test.
	REQUIRE(session.vm->BeginRootPublication(lease) && session.vm->ConfirmRootPublished(lease));
	sFailOutputPage = present;
	REQUIRE(!RenderQueueWritebackOutput(&request) && sMappedPages == 0);
	for (size_t i = 0; i < bytes; ++i)
		REQUIRE(scene[i] == 0 && present[i] == 0);
	sFailOutputPage = NULL;
	REQUIRE(RenderQueueWritebackOutput(&request) && sMappedPages == 0);
	for (size_t i = 0; i < bytes; ++i)
		REQUIRE(scene[i] == 0x51 && present[i] == 0xa2);
	REQUIRE(session.vm->ConfirmRootRetired(lease));
}

static void
CopyPreparedShaderEvidence(const RenderQueuePreflight& preflight, const RenderQueueStorage& storage,
	RenderQueueTwoPassSources& frozen,
	IntelN100Gen12OwnerSnapshot::ShaderSpan (&vertices)[kRenderQueueMaxStagedOperations],
	IntelN100Gen12OwnerSnapshot::ShaderSpan (&fragments)[kRenderQueueMaxStagedOperations])
{
	for (size_t i = 0; i < preflight.staged.count; ++i) {
		const auto& op = preflight.stagedPlan.operations[i];
		if (op.fragmentProgram == 0)
			continue;
		const auto& fs = storage.drawImage.resources[op.fragmentProgram - 1];
		const auto& fe = preflight.stagedFragments[i];
		fragments[i] = {&fe.analysis, fe.gpuAddress, fe.programBytes, true};
		memcpy(frozen.shaders[i].fragment, fs.ownerCpu, fs.sourceBytes);
		if (op.vertexProgram != 0) {
			const auto& vs = storage.drawImage.resources[op.vertexProgram - 1];
			const auto& ve = preflight.stagedVertices[i];
			vertices[i] = {&ve.analysis, ve.gpuAddress, ve.programBytes, true};
			memcpy(frozen.shaders[i].vertex, vs.ownerCpu, vs.sourceBytes);
		}
	}
}

static void
CheckFrozenStateRanges(RenderBufferSession& session, RenderQueueStorage& storage,
	uint64 lease, uint64 ticket, const Vm::ClientRange& selected,
	RenderQueuePreflight& preflight, uint64 heapGpu, uint8* heap)
{
	using Sources = RenderQueueTwoPassSources;
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	static Sources frozen;
	Snapshot::ShaderSpan vertices[kRenderQueueMaxStagedOperations] = {};
	Snapshot::ShaderSpan fragments[kRenderQueueMaxStagedOperations] = {};
	CopyPreparedShaderEvidence(preflight, storage, frozen, vertices, fragments);
	// Check optional indirect sources independently of packet generation:
	// the captured R8 batch does not request a coarse-pixel group.
	auto& staged = preflight.staged;
	const auto originalCps = staged.cpsPointer;
	const uint64 originalAddress = staged.cpsAddress;
	const auto originalPush = staged.operations[0].pushConstants[0];
	staged.cpsPointer.valid = true;
	staged.cpsAddress = heapGpu + 0xf000;
	auto& push = staged.operations[0].pushConstants[0];
	push.valid = true;
	push.packet.ranges[0].address = heapGpu + 0xfa00;
	push.packet.ranges[0].bytes = 32;
	uint8 cps[IntelN100Gen12CpsGroup::kGroupBytes];
	uint8 constants[32];
	memset(heap + 0xf000, 0x23, sizeof(cps));
	memset(heap + 0xfa00, 0x45, sizeof(constants));
	RenderQueueOwnerSnapshotContext context = {
		&session, lease, &preflight.stagedTargets[0], &preflight, storage.arena, ticket, &frozen};
	auto wrongSelection = selected;
	++wrongSelection.requestedAddress;
	REQUIRE(!RenderQueueCaptureTwoPassSources(context, wrongSelection, vertices, fragments));
	REQUIRE(!frozen.sealed && frozen.bytes == NULL && frozen.count == 0);
	// A second live root lease on this VM must not authorize the first
	// lease's command ticket, even though its client mappings are identical.
	const unsigned rootsBefore = session.vm->RootLeaseCount();
	const unsigned bindingsBefore = session.vm->BindingCount();
	const auto ticketStateBefore = storage.arena->StateFor(ticket);
	const size_t ticketsBefore = storage.arena->OutstandingCount();
	const uint64 sessionPinsBefore = session.vmPinnedBytes;
	const uint64 totalPinsBefore = sRenderVmPinnedBytes;
	uint64 otherRoot = 0, otherLease = 0;
	REQUIRE(session.vm->AcquireRoot(otherRoot, otherLease));
	REQUIRE(otherRoot != 0 && otherLease != lease);
	REQUIRE(session.vm->RootStateFor(otherLease) == Vm::RootLeaseAcquired);
	REQUIRE(session.vm->RootStateFor(lease) == Vm::RootLeaseAcquired);
	REQUIRE(session.vm->RootLeaseCount() == rootsBefore + 1);
	auto wrongLeaseContext = context;
	wrongLeaseContext.lease = otherLease;
	REQUIRE(!RenderQueueCaptureTwoPassSources(wrongLeaseContext, selected,
		vertices, fragments));
	REQUIRE(!frozen.sealed && frozen.bytes == NULL && frozen.count == 0
		&& frozen.used == 0 && frozen.capacity == 0);
	REQUIRE(session.vm->BindingCount() == bindingsBefore
		&& storage.arena->StateFor(ticket) == ticketStateBefore
		&& storage.arena->OutstandingCount() == ticketsBefore);
	REQUIRE(session.vmPinnedBytes == sessionPinsBefore
		&& sRenderVmPinnedBytes == totalPinsBefore);
	// Rejection must not poison a subsequent capture with the ticket's lease.
	REQUIRE(RenderQueueCaptureTwoPassSources(context, selected, vertices, fragments));
	memset(constants, 0xa5, sizeof(constants));
	REQUIRE(!RenderQueueCopyFrozenTwoPassRange(&wrongLeaseContext,
		heapGpu + 0xfa00, sizeof(constants), constants));
	for (const auto value : constants) REQUIRE(value == 0xa5);
	REQUIRE(session.vm->ReleaseRoot(otherLease, true));
	REQUIRE(session.vm->RootLeaseCount() == rootsBefore
		&& session.vm->RootStateFor(lease) == Vm::RootLeaseAcquired);
	REQUIRE(session.vm->BindingCount() == bindingsBefore
		&& storage.arena->StateFor(ticket) == ticketStateBefore
		&& storage.arena->OutstandingCount() == ticketsBefore);
	REQUIRE(session.vmPinnedBytes == sessionPinsBefore
		&& sRenderVmPinnedBytes == totalPinsBefore);
	memset(heap + 0xf000, 0x67, sizeof(cps));
	memset(heap + 0xfa00, 0x89, sizeof(constants));
	REQUIRE(RenderQueueCopyFrozenTwoPassRange(&context, staged.cpsAddress, sizeof(cps), cps));
	REQUIRE(RenderQueueCopyFrozenTwoPassRange(&context, heapGpu + 0xfa00, sizeof(constants), constants));
	for (const auto v : cps) REQUIRE(v == 0x23);
	for (const auto v : constants) REQUIRE(v == 0x45);
	REQUIRE(!RenderQueueCopyFrozenTwoPassRange(&context, heapGpu + 0xfa00, 1, constants));
	REQUIRE(!RenderQueueCopyFrozenTwoPassRange(&context, heapGpu + 0xfe00, 32, constants));
	++context.ticket;
	REQUIRE(!RenderQueueCopyFrozenTwoPassRange(&context, heapGpu + 0xfa00, 32, constants));
	staged.cpsPointer = originalCps;
	staged.cpsAddress = originalAddress;
	push = originalPush;
}


static void
CheckR8SyncBoundaryOwnerImage(const RenderQueuePreflight& proof,
	const RenderQueueStorage& storage)
{
	// R8 stopped with ACTHD at dword 510, immediately after the render
	// flush at 504. The captured V62 command and V65 decoded log show the
	// same packet headers and control words at their 479/485 boundary.
	const uint32* source = kN100Rm001R8TwoPassBatch;
	const uint32* retired = (const uint32*)storage.drawImage.cpuBase;
	const uint32* v62 = kN100Rm001V62TwoPassBatch;
	const auto& plan = proof.stagedPlan;
	const auto& scratch = storage.drawImage.resources[plan.scratch - 1];
	REQUIRE(proof.staged.renderFlush.valid
		&& proof.staged.renderFlush.dwordOffset == 504);
	REQUIRE(proof.staged.samplerInvalidate.valid
		&& proof.staged.samplerInvalidate.dwordOffset == 510);
	for (size_t i = 0; i < 2; ++i) {
		REQUIRE(source[504 + i] == v62[479 + i]);
		REQUIRE(source[510 + i] == v62[485 + i]);
		REQUIRE(retired[504 + i] == source[504 + i]);
		REQUIRE(retired[510 + i] == source[510 + i]);
	}
	REQUIRE(retired[506] == (uint32)scratch.ownerGpu);
	REQUIRE(retired[507] == (uint32)(scratch.ownerGpu >> 32));
	REQUIRE(retired[508] == source[508]);
	REQUIRE(retired[509] == source[509]);
}


static int
CheckV62Prepare(int scenario)
{
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	static Memory memory = {};
	static Vm vm;
	const Vm::Backend backend = {&memory, Memory::Retain, Memory::Release,
		Memory::Table, Memory::FreeTable, Memory::Pin, Memory::Unpin,
		&memory, Memory::Valid};
	REQUIRE(vm.Initialize(backend, IntelN100DirectoryUncached));
	// Replay the physical command verbatim. These owned test BOs supply the
	// shader, state and vertex ranges at its encoded addresses.
	alignas(4096) static uint8 command[8192], slot[8192], scratch[4096], vb[4096];
	alignas(4096) static uint8 instruction[8192], surfacePool[0x41000], dynamic[0x4e000];
	alignas(4096) static uint8 internalSurface[8192], bindlessSurface[4096];
	alignas(4096) static uint8 scene[262144], present[262144], linear[262144];
	const uint64 commandGpu = UINT64_C(0xeffeffff8000);
	const uint64 scratchGpu = UINT64_C(0xeffeffffe000);
	// Scenario 22 moves the active table block inside its BO as in V77.
	const uint32 blockOffset = scenario == 22 ? 0x40000 : 0;
	uint8* surface = surfacePool + blockOffset;
	const bool physicalResources = scenario == 22 || scenario == 11 || scenario == 20
		|| (scenario >= 14 && scenario <= 16);
	const uint64 sceneClientGpu = physicalResources ? UINT64_C(0xeffefff30000) : 0x40000000;
	const uint64 presentClientGpu = physicalResources ? UINT64_C(0xeffefffb0000) : 0x41000000;
	const uint64 linearClientGpu = physicalResources ? UINT64_C(0xeffefff70000) : 0x42000000;
	const size_t commandBytes = sizeof(kN100Rm001V62TwoPassBatch);
	memcpy(command, kN100Rm001V62TwoPassBatch, commandBytes);
	if (blockOffset != 0) {
		uint32* words = (uint32*)command;
		REQUIRE(words[13] == 0x61010014 && words[17] == 0xc0000041);
		words[17] += blockOffset;
	}
	const uint32 fs[] = {0x00040032, 4, 0x50007044, 0x00c40000};
	const uint32 vs[] = {0x00030031, 4, 0x600e7024, 0x02200000};
	const uint32 sample[] = {0x00030031, 0x000c0000, 0x20040014, 0x00800000};
	const uint32 loadLz[] = {0x00039031, 0x7c240000, 0x2002050c, 0x00e80714};
	memcpy(instruction, vs, sizeof(vs));
	memcpy(instruction + 0x100, fs, sizeof(fs));
	memcpy(instruction + 0x1c0, vs, sizeof(vs));
	memcpy(instruction + 0x340, sample, sizeof(sample));
	memcpy(instruction + 0x350, fs, sizeof(fs));
	memcpy(instruction + 0x3c0, fs, sizeof(fs));
	memcpy(instruction + 0x440, loadLz, sizeof(loadLz));
	memcpy(instruction + 0x450, fs, sizeof(fs));
	if (physicalResources) {
		memset(instruction, 0, sizeof(instruction));
		memcpy(instruction, kN100V62SceneVertex, sizeof(kN100V62SceneVertex));
		memcpy(instruction + 0x100, kN100V62SceneFragment,
			sizeof(kN100V62SceneFragment));
		memcpy(instruction + 0x1c0, kN100V62PresentVertex,
			sizeof(kN100V62PresentVertex));
		memcpy(instruction + 0x340, kN100V62PresentFragment,
			sizeof(kN100V62PresentFragment));
		memcpy(instruction + 0x3c0, kN100V62ClearFragment,
			sizeof(kN100V62ClearFragment));
		memcpy(instruction + 0x440, kN100V62CopyFragment,
			sizeof(kN100V62CopyFragment));
	}
	const float rect[] = {256, 256, 0, 0, 256, 0, 0, 0, 0};
	const float identity[] = {0, 0, 0, 0, 1, 0.5, 1, 0.5, 0, 0, 0, 0};
	memcpy(dynamic + 0x4c000, rect, sizeof(rect));
	memcpy(dynamic + 0x4c200, rect, sizeof(rect));
	memcpy(dynamic + 0x4c280, rect, sizeof(rect));
	memcpy(dynamic + 0x4c2c0, identity, sizeof(identity));
	const uint32 sampler[] = {(1U << 14) | (1U << 17) | (1U << 20)
		| (2U << 27) | (1U << 30), 0, 0x540, 2U | (1U << 3)};
	const uint32 copySampler[] = {0x24000, 0, 0x580, 0x7e492};
	memcpy(dynamic + 0x4c260, sampler, sizeof(sampler));
	memcpy(dynamic + 0x440c0, copySampler, sizeof(copySampler));
	if (physicalResources) {
		const uint32 physicalSampler[] = {0x50100000, 0x00000001, 0x00048240, 0x00000092};
		const uint32 physicalCopySampler[] = {0x00024000, 0, 0, 0x0007e492};
		const uint32 firstClear[] = {0, 0, 0, 0, 0, 0, 0, 0x3f800000};
		const uint32 secondClear[] = {0, 0, 0, 0, 0x3d989899, 0x3e868687,
			0x3f179798, 0x3f800000};
		memcpy(dynamic + 0x4c260, physicalSampler, sizeof(physicalSampler));
		memcpy(dynamic + 0x440c0, physicalCopySampler, sizeof(physicalCopySampler));
		memcpy(dynamic + 0x4c040, firstClear, sizeof(firstClear));
		memcpy(dynamic + 0x4c240, secondClear, sizeof(secondClear));
	}
	uint32 sceneState[] = {0x231d7000, 0xe0000040, 0x00ff00ff, 1023,
		0, 0x80100, 0, 0x09770000, 0x40000000, 0, 0, 0, 0, 0, 0, 0};
	uint32* table = (uint32*)surface;
	table[0x00 / 4] = table[0x20 / 4] = 0x100;
	table[0x40 / 4] = table[0x60 / 4] = 0x200;
	table[0x68 / 4] = 0x100;
	table[0x80 / 4] = 0x300;
	table[0x84 / 4] = scenario == 12 ? 0x100 : 0x200;
	memcpy(surface + 0x100, sceneState, sizeof(sceneState));
	sceneState[8] = 0x41000000;
	memcpy(surface + 0x200, sceneState, sizeof(sceneState));
	sceneState[0] &= ~(3U << 12);
	sceneState[5] = 0x100;
	sceneState[8] = 0x42000000;
	memcpy(surface + 0x300, sceneState, sizeof(sceneState));
	if (physicalResources) {
		uint32 physicalTile[] = {0x231d7000, 0xe0000040, 0x00ff00ff,
			0x000003ff, 0, 0x00080100, 0, 0x09770000,
			0xfff30000, 0xffffeffe, 0, 0, 0, 0, 0, 0};
		const uint32 physicalBuffer[] = {0x87fd4000, 0x60000000, 0x3f, 0, 0, 0, 0, 0,
			0xbfffffc0, 2, 0, 0x40, 0, 0, 0, 0};
		uint32* physicalTable = (uint32*)surface;
		physicalTable[0x00 / 4] = 0x40001080;
		physicalTable[0x20 / 4] = 0x40001040;
		physicalTable[0x40 / 4] = 0x40001140;
		physicalTable[0x60 / 4] = 0x40001100;
		physicalTable[0x64 / 4] = 0x40000000;
		physicalTable[0x68 / 4] = 0x80000040;
		physicalTable[0x80 / 4] = 0x40001180;
		physicalTable[0x84 / 4] = 0x400011c0;
		if (blockOffset != 0) {
			const size_t entryOffsets[] = {0, 0x20, 0x40, 0x60, 0x64, 0x68, 0x80, 0x84};
			for (size_t entryOffset : entryOffsets)
				physicalTable[entryOffset / 4] -= blockOffset;
			REQUIRE(physicalTable[0x68 / 4] == 0x7ffc0040);
		}
		memcpy(internalSurface, physicalBuffer, sizeof(physicalBuffer));
		memcpy(internalSurface + 0x1040, physicalTile, sizeof(physicalTile));
		memcpy(internalSurface + 0x1080, physicalTile, sizeof(physicalTile));
		memcpy(bindlessSurface + 0x40, physicalTile, sizeof(physicalTile));
		uint32* p = physicalTile;
		p[8] = 0xfffb0000;
		memcpy(internalSurface + 0x1100, p, sizeof(physicalTile));
		memcpy(internalSurface + 0x1140, p, sizeof(physicalTile));
		memcpy(internalSurface + 0x11c0, p, sizeof(physicalTile));
		p[0] = 0x231d4000;
		p[5] = 0x100;
		p[8] = 0xfff70000;
		memcpy(internalSurface + 0x1180, p, sizeof(physicalTile));
		if (scenario == 20) {
			// The producer draw views and both sampled views are singleton
			// arrays; the two clear views remain plain 2D surfaces.
			((uint32*)(internalSurface + 0x1040))[0] |= UINT32_C(0x10000000);
			((uint32*)(bindlessSurface + 0x40))[0] |= UINT32_C(0x10000000);
			((uint32*)(internalSurface + 0x1100))[0] |= UINT32_C(0x10000000);
			((uint32*)(internalSurface + 0x11c0))[0] |= UINT32_C(0x10000000);
		}
		if (scenario == 14)
			physicalTable[0x68 / 4] = 0x80000080; // No descriptor at this address.
		if (scenario == 15) {
			physicalTable[0x68 / 4] = 0x80000080;
			memcpy(bindlessSurface + 0x80, internalSurface + 0x1100,
				sizeof(physicalTile)); // Redirect sample to the present target.
		}
		if (scenario == 16) {
			physicalTable[0x68 / 4] = 0x40000040;
			memcpy(internalSurface + 0x40, bindlessSurface + 0x40,
				sizeof(physicalTile)); // A valid descriptor in the wrong BO.
		}
	}
	if (scenario == 13)
		dynamic[0x4c2c0 + 20] ^= 1;
	REQUIRE(vm.Bind(100, command, commandGpu, sizeof(command), 3, true));
	REQUIRE(vm.Bind(101, scene, sceneClientGpu, sizeof(scene), 3, true));
	REQUIRE(vm.Bind(102, present, presentClientGpu, sizeof(present), 3, true));
	REQUIRE(vm.Bind(103, scratch, scratchGpu, sizeof(scratch), 3, true));
	REQUIRE(vm.BindKernelOwned(104, slot, 0x2000000, sizeof(slot), 3, false));
	REQUIRE(vm.Bind(105, linear, linearClientGpu, sizeof(linear), 3, true));
	if (physicalResources) {
		REQUIRE(vm.Bind(110, internalSurface, UINT64_C(0x100000000),
			sizeof(internalSurface), 3, true));
		REQUIRE(vm.Bind(111, bindlessSurface, UINT64_C(0x140000000),
			sizeof(bindlessSurface), 3, true));
	}
	REQUIRE(vm.Bind(106, instruction, UINT64_C(0x300000000), sizeof(instruction), 3, true));
	REQUIRE(vm.Bind(107, surfacePool, UINT64_C(0xc0000000), blockOffset + 4096, 3, true));
	REQUIRE(vm.Bind(108, dynamic, UINT64_C(0x3c0000000), sizeof(dynamic), 3, true));
	REQUIRE(vm.Bind(109, vb, UINT64_C(0xeffeffffa000), sizeof(vb), 3, true));
	static Arena arena;
	const Arena::SlotConfig config = {104, 0x2000000, slot, sizeof(slot)};
	REQUIRE(arena.Initialize(vm, &config, 1));
	uint64 root = 0, lease = 0, ticket = 0;
	REQUIRE(vm.AcquireRoot(root, lease));
	Vm::ClientRange selected = {};
	REQUIRE(vm.ResolveClientBufferRangeForSnapshot(lease, 100, 0, commandBytes, false, selected));
	REQUIRE(arena.Acquire(ticket) && arena.Snapshot(ticket, lease, commandGpu, commandBytes));
	memset(command, 0xad, commandBytes);
	const Arena::ChainEntry entry = {ticket, commandGpu, commandBytes};
	Analyzer::Report report = {};
	static RenderQueuePreflight proof = {};
	REQUIRE(arena.AnalyzeRenderStream(lease, &entry, 1, proof.workspace, proof.analysis,
		&report, Analyzer::RenderStageState::kBtpAlignment32Byte, scratchGpu + 0x100,
		&proof.staged, false, true) == Analyzer::Success);
	REQUIRE(proof.staged.twoPassReadback && proof.staged.count == 5);
	static RenderQueueStorage storage;
	storage.arena = &arena;
	RenderBufferSession session = {};
	session.vm = &vm;
	bool bound = false;
	const auto bindingsBefore = vm.BindingCount();
	if (scenario == 11) {
		static RenderQueuePreflight rejectedProof;
		static RenderQueueStorage rejectedStorage;
		rejectedStorage.arena = &arena;
		rejectedProof = proof;
		const uint64 physical = RenderBufferPhysicalBytes();
		const uint64 sessionLimit = IntelN100PinnedVmBudget::PerSessionLimit(physical);
		const uint64 totalLimit = IntelN100PinnedVmBudget::TotalLimit(physical);
		const uint64 fixed = sizeof(RenderQueueTwoPassSources);
		// Reject before allocating the fixed object, then establish the image
		// plan while the combined peak still exceeds the global ceiling.
		session.vmPinnedBytes = sessionLimit;
		REQUIRE(!RenderQueuePrepareStagedImage(&session, &rejectedStorage, lease, ticket,
			selected, rejectedProof, bound));
		REQUIRE(session.vmPinnedBytes == sessionLimit && sRenderVmPinnedBytes == 0);
		REQUIRE(rejectedProof.stagedPlan.imageMappingBytes == 0);
		session.vmPinnedBytes = 0;
		sRenderVmPinnedBytes = totalLimit - fixed;
		REQUIRE(!RenderQueuePrepareStagedImage(&session, &rejectedStorage, lease, ticket,
			selected, rejectedProof, bound));
		REQUIRE(sRenderVmPinnedBytes == totalLimit - fixed && session.vmPinnedBytes == 0);
		const uint64 mappingBytes = rejectedProof.stagedPlan.imageMappingBytes;
		REQUIRE(mappingBytes != 0 && mappingBytes < totalLimit - fixed);
		// This headroom admits either packed sources or the mapping separately,
		// but not their simultaneous peak.
		const uint64 occupied = totalLimit - fixed - mappingBytes;
		sRenderVmPinnedBytes = occupied;
		rejectedProof = proof;
		RenderQueueClearPreflightEvidence(&rejectedStorage);
		REQUIRE(!RenderQueuePrepareStagedImage(&session, &rejectedStorage, lease, ticket,
			selected, rejectedProof, bound));
		REQUIRE(rejectedProof.stagedPlan.imageMappingBytes == mappingBytes);
		REQUIRE(sRenderVmPinnedBytes == occupied && session.vmPinnedBytes == 0);
		REQUIRE(!bound && rejectedStorage.drawArea < B_OK
			&& rejectedStorage.frameCharge == 0 && rejectedStorage.drawImage.cpuBase == NULL
			&& vm.BindingCount() == bindingsBefore
			&& vm.RootStateFor(lease) == Vm::RootLeaseAcquired);
		sRenderVmPinnedBytes = 0;
	}
	if (scenario == 11 || scenario == 22) {
		sV62Instruction = instruction;
		sV62Dynamic = dynamic;
		sV62Surface = surface;
		sV62InternalSurface = internalSurface;
		sV62BindlessSurface = bindlessSurface;
		sSourceEvent = 11;
	}
	const bool built = RenderQueuePrepareStagedImage(&session, &storage, lease, ticket, selected,
		proof, bound);
	if (scenario == 11 || scenario == 22) {
		if (!built) {
			dprintf("V62 owner prepare failed at operation %u reason %u operand %#" B_PRIx64 "\n",
				(unsigned)proof.drawTrace.operation, (unsigned)proof.drawTrace.reason, proof.drawTrace.operand);
		}
		REQUIRE(built && bound && storage.drawImage.lifetimeToken == lease);
		REQUIRE(storage.frameCharge == storage.drawMappingBytes
			&& session.vmPinnedBytes == storage.frameCharge
			&& sRenderVmPinnedBytes == storage.frameCharge);
		REQUIRE(sSourceChanged && sForbidClientReads);
		sForbidClientReads = false;
		REQUIRE(proof.stagedRevalidated.twoPassReadback && proof.stagedRevalidated.count == 5);
		REQUIRE(proof.stagedVertices[1].programBytes == sizeof(kN100V62SceneVertex));
		REQUIRE(proof.stagedVertices[3].programBytes == sizeof(kN100V62PresentVertex));
		REQUIRE(proof.stagedFragments[0].programBytes == sizeof(kN100V62ClearFragment));
		REQUIRE(proof.stagedFragments[1].programBytes == sizeof(kN100V62SceneFragment));
		REQUIRE(proof.stagedFragments[2].programBytes == sizeof(kN100V62ClearFragment));
		REQUIRE(proof.stagedFragments[3].programBytes == sizeof(kN100V62PresentFragment));
		REQUIRE(proof.stagedFragments[4].programBytes == sizeof(kN100V62CopyFragment));
		REQUIRE(proof.textureSample.input.shader.analysis == &proof.stagedFragments[3].analysis);
		REQUIRE(proof.sampledInput.shader.analysis == &proof.stagedFragments[4].analysis);
		const auto& frozenPlan = proof.stagedPlan;
		const auto& frozenHeap = storage.drawImage.resources[frozenPlan.surfaceHeap - 1];
		const auto& frozenScene = storage.drawImage.resources[frozenPlan.attachment - 1];
		const uint8* sampledDescriptor = (const uint8*)frozenHeap.ownerCpu
			+ frozenPlan.sampled.payloads[0].surfaceBlockOffset;
		IntelN100Gen12SampledSurfaceState::SurfaceState relocatedSample = {};
		REQUIRE(IntelN100Gen12SampledSurfaceState::Decode(sampledDescriptor, 64,
			relocatedSample));
		REQUIRE(relocatedSample.baseAddress == frozenScene.ownerGpu);
		REQUIRE(IntelN100Gen12SampledSurfaceState::FitsAllocation(relocatedSample,
			frozenScene.ownerGpu, frozenScene.byteSize));
		REQUIRE(((const uint32*)((const uint8*)frozenHeap.ownerCpu
			+ frozenPlan.sampled.pixelTableOffset))[2]
			== frozenPlan.sampled.payloads[0].surfaceBlockOffset);
		RenderQueueTransactionContext request = {};
		request.session = &session;
		request.storage = &storage;
		request.lease = lease;
		auto& sceneSpan = storage.drawImage.resources[proof.stagedPlan.operations[0].targetSpan - 1];
		const uint64 sceneGpu = sceneSpan.sourceGpu;
		sceneSpan.sourceGpu = presentClientGpu;
		REQUIRE(!RenderQueueCaptureCompletionOutputs(&session, &storage, lease, proof,
			request.completionOutputs, request.clientTargetGpu, request.clientTargetBytes,
			request.ownerTargetCpu) && request.completionOutputs.count == 0);
		sceneSpan.sourceGpu = sceneGpu;
		REQUIRE(RenderQueueCaptureCompletionOutputs(&session, &storage, lease, proof,
			request.completionOutputs, request.clientTargetGpu, request.clientTargetBytes,
			request.ownerTargetCpu));
		REQUIRE(request.completionOutputs.count == 1 && request.clientTargetGpu == linearClientGpu
			&& request.clientTargetBytes == sizeof(linear));
		for (size_t i = 0; i < storage.drawImage.resourceCount; ++i) {
			auto& span = storage.drawImage.resources[i];
			if (span.kind == Snapshot::kReadbackBuffer || span.kind == Snapshot::kRenderTarget)
				memset(span.ownerCpu, 0x8f, span.byteSize);
		}
		REQUIRE(!RenderQueueWritebackOutput(&request));
		REQUIRE(vm.BeginRootPublication(lease) && vm.ConfirmRootPublished(lease));
		sFailOutputPage = linear + 4096;
		REQUIRE(!RenderQueueWritebackOutput(&request) && sMappedPages == 0);
		for (size_t i = 0; i < sizeof(linear); ++i)
			REQUIRE(linear[i] == 0);
		sFailOutputPage = NULL;
		REQUIRE(RenderQueueWritebackOutput(&request) && sMappedPages == 0);
		for (size_t i = 0; i < sizeof(linear); ++i)
			REQUIRE(scene[i] == 0 && present[i] == 0 && linear[i] == 0x8f);
		REQUIRE(vm.ConfirmRootRetired(lease));
	} else {
		if (scenario >= 14) {
			REQUIRE(proof.drawTrace.operation == (scenario == 16
				? INTEL_RENDER_DRAW_PLAN : INTEL_RENDER_DRAW_SAMPLED_RESOURCES));
			if (scenario == 14 || scenario == 20)
				REQUIRE(proof.drawTrace.reason
					== IntelN100Gen12SampledResourceResolver::kInvalidDescriptor);
			else if (scenario == 15)
				REQUIRE(proof.drawTrace.reason
					== IntelN100Gen12SampledResourceResolver::kAliasedImageAndRenderTarget);
			else
				REQUIRE(proof.drawTrace.reason == Snapshot::kInvalidProof);
		}
		REQUIRE(!built && storage.drawImage.cpuBase == NULL);
		if (bound) {
			for (size_t i = 0; i < storage.drawMappingBytes; ++i)
				REQUIRE(((const uint8*)storage.drawAddress)[i] == 0);
			REQUIRE(RenderQueueReleaseDrawImageLocked(&session, &storage, lease, false));
		}
		REQUIRE(vm.BindingCount() == bindingsBefore && vm.RootStateFor(lease) == Vm::RootLeaseAcquired);
	}
	REQUIRE(arena.Cancel(ticket) && vm.ReleaseRoot(lease, true));
	if (built)
		REQUIRE(RenderQueueReleaseDrawImageLocked(&session, &storage, 0, true));
	REQUIRE(storage.frameCharge == 0 && session.vmPinnedBytes == 0
		&& sRenderVmPinnedBytes == 0);
	REQUIRE(arena.Uninitialize());
	for (uint64 i = 100; i <= 109; ++i)
		REQUIRE(vm.Unbind(i, false));
	if (physicalResources)
		REQUIRE(vm.Unbind(110, false) && vm.Unbind(111, false));
	REQUIRE(vm.Release() && memory.pinCount == memory.unpinCount);
	return 0;
}

// Model one complete owner lifetime on the host: a real client VM binding and
// SubmissionArena ticket are staged, referenced by the real queue ledger,
// completed/retired, then ticket and root lease are released. The owner session
// remains retained while its RCS context is active; only a handoff carrying
// both trusted reset proofs may run the production reaper and reclaim it.
static bool
SimulateConfirmedResetHandoff(bool contextStopped, bool tlbInvalidated)
{
	if (!contextStopped || !tlbInvalidated)
		return false;
	return NativeBufferObjectsRcsResetRecovery();
}


static int
CheckTicketRetireResetAndSessionReclamation(bool closeBeforeReset, bool rejectNext = false)
{
	static Memory memory = {};
	static unsigned retained = 0, released = 0;
	const auto retain = [](void* data) {
		REQUIRE(data == &memory && retained == 0 && released == 0);
		++retained;
		return true;
	};
	const auto release = [](void* data) {
		REQUIRE(data == &memory && retained == 1 && released == 0);
		REQUIRE(memory.pinCount == memory.unpinCount);
		for (bool used : memory.used)
			REQUIRE(!used);
		++released;
	};
	const Vm::Backend backend = {&memory, retain, release,
		Memory::Table, Memory::FreeTable, Memory::Pin, Memory::Unpin,
		&memory, Memory::Valid};
	Vm* vm = new(std::nothrow) Vm;
	REQUIRE(vm != NULL && vm->Initialize(backend, IntelN100DirectoryUncached));
	void* clientAddress = NULL;
	const status_t clientArea = renku_vm_page_store_create(B_PAGE_SIZE,
		&clientAddress);
	REQUIRE(clientArea == 42 && clientAddress != NULL);
	uint32_t* clientBatch = static_cast<uint32_t*>(clientAddress);
	clientBatch[0] = 0; // MI_NOOP
	clientBatch[1] = UINT32_C(0x05000000); // terminal MI_BATCH_BUFFER_END
	const uint64 clientGpu = UINT64_C(0x5000000);
	REQUIRE(vm->Bind(1, clientAddress, clientGpu, B_PAGE_SIZE, 3, true));

	alignas(4096) static uint8 ownerCommand[B_PAGE_SIZE];
	const uint64 ownerGpu = UINT64_C(0x2000000);
	REQUIRE(vm->BindKernelOwned(2, ownerCommand, ownerGpu,
		B_PAGE_SIZE, 3, false));
	const Arena::SlotConfig slot = {2, ownerGpu, ownerCommand,
		B_PAGE_SIZE};
	IntelN100SubmissionArena* arena = new(std::nothrow) Arena;
	REQUIRE(arena != NULL && arena->Initialize(*vm, &slot, 1));

	RenderBufferSession* session = static_cast<RenderBufferSession*>(
		calloc(1, sizeof(RenderBufferSession)));
	REQUIRE(session != NULL);
	session->id = 92;
	session->owner = 32;
	session->vmUsedByDevice = true;
	session->vmPinnedBytes = B_PAGE_SIZE;
	session->allocatedBytes = B_PAGE_SIZE;
	session->objectCount = 1;
	session->vm = vm;
	RenderBufferObject* object = static_cast<RenderBufferObject*>(
		calloc(1, sizeof(RenderBufferObject)));
	REQUIRE(object != NULL);
	object->handle = 1;
	object->logicalSize = B_PAGE_SIZE;
	object->allocationSize = B_PAGE_SIZE;
	object->backingArea = clientArea;
	object->backingAddress = clientAddress;
	object->mappingArea = -1;
	session->objects = object;
	sRenderVmPinnedBytes = B_PAGE_SIZE;

	RenderQueueStorage* storage = new(std::nothrow) RenderQueueStorage;
	RenderQueueInstance* instance = new(std::nothrow) RenderQueueInstance;
	REQUIRE(storage != NULL && instance != NULL);
	auto& queue = instance->queue;
	REQUIRE(queue.Initialize());
	uint32 queueSlot = 0;
	REQUIRE(storage->handles.Insert(1, &queue, &queueSlot));
	storage->instances[queueSlot] = instance;
	storage->instanceCount = 1;
	storage->arena = arena;
	storage->arenaInitialized = true;
	storage->commandHandle = 2;
	storage->commandAddress = ownerCommand;
	storage->commandGpuAddress = ownerGpu;
	storage->retireContextActive = true;
	session->queues = storage;
	REQUIRE(sRenderBufferSessions == NULL && sRenderBufferSessionCount == 0
		&& sRenderVmPinnedBytes == B_PAGE_SIZE);
	sRenderBufferSessions = session;
	sRenderBufferSessionCount = 1;
	sRenderQueuePriorSession = session;
	sRenderQueuePriorStorage = storage;

	uint64 root = 0, lease = 0, ticket = 0;
	REQUIRE(vm->AcquireRoot(root, lease));
	REQUIRE(arena->Acquire(ticket) && ticket != 0);
	REQUIRE(arena->Snapshot(ticket, lease, clientGpu, 2 * sizeof(uint32_t)));
	REQUIRE(arena->StateFor(ticket) == Arena::Staged
		&& arena->OutstandingCount() == 1);
	uint64 sequence = 0;
	REQUIRE(queue.Begin(lease, &ticket, 1, sequence));
	// Production records this pair immediately after a successful queue Begin.
	// The fixture submits directly to the ledger, so mirror that caller state
	// for the session-reclaim receipt emitted by the real reaper below.
	REQUIRE(sequence == 1);
	session->lastQueueHandle = 1;
	session->lastQueueSequence = sequence;
	REQUIRE(queue.BeginPublicationAttempt(sequence));
	REQUIRE(vm->BeginRootPublication(lease)
		&& vm->ConfirmRootPublished(lease));
	REQUIRE(queue.ConfirmPublished(sequence));
	REQUIRE(queue.ObserveCompletion(sequence)
		&& queue.IsComplete(sequence));
	IntelN100RenderQueue::RetiredSubmission retired = {};
	if (rejectNext) {
		REQUIRE(!queue.ConfirmRetirement(sequence, false, true));
		REQUIRE(!queue.ConfirmRetirement(sequence, true, false));
		REQUIRE(!queue.PeekReclaimable(retired) && !vm->ReleaseRoot(lease, true));
		REQUIRE(!vm->Unbind(1, false) && !vm->Unbind(2, false));
		REQUIRE(vm->BindingCount() == 2 && arena->OutstandingCount() == 1);
	}
	// Model the trusted completion and TLB handoff. As in the owner, release
	// the retired root before consuming the ledger entry and staged ticket.
	REQUIRE(vm->ConfirmRootRetired(lease) && vm->ReleaseRoot(lease, true)
		&& vm->RootLeaseCount() == 0);
	REQUIRE(queue.ConfirmRetirement(sequence, true, true));
	REQUIRE(queue.PeekReclaimable(retired)
		&& retired.rootLease == lease && retired.ticketCount == 1
		&& retired.tickets[0] == ticket);
	REQUIRE(queue.TakeReclaimable(retired) && queue.CanBeginSubmission());
	REQUIRE(arena->Cancel(ticket) && arena->OutstandingCount() == 0);
	REQUIRE(retained == 1 && released == 0);

	if (rejectNext) {
		// Model the pre-Begin cleanup boundary after a successful transaction.
		// This truncated client stream is a deliberate rejection, not game data.
		const uint64 oldLease = lease, oldTicket = ticket;
		REQUIRE(vm->AcquireRoot(root, lease) && lease != oldLease);
		REQUIRE(arena->Acquire(ticket) && ticket != oldTicket);
		clientBatch[1] = 0; // Missing batch end.
		REQUIRE(arena->Snapshot(ticket, lease, clientGpu, 2 * sizeof(uint32_t)));
		static RenderQueuePreflight proof = {};
		const Arena::ChainEntry entry = {ticket, clientGpu, 2 * sizeof(uint32_t)};
		REQUIRE(arena->AnalyzeRenderStream(lease, &entry, 1, proof.workspace,
			proof.analysis) != Analyzer::Success);
		REQUIRE(vm->RootStateFor(lease) == Vm::RootLeaseAcquired);
		REQUIRE(!vm->ReleaseRoot(oldLease, true) && !arena->Cancel(oldTicket));
		REQUIRE(!vm->Unbind(1, false) && !vm->Unbind(2, false));
		REQUIRE(!storage->ownerFaulted && !storage->drawBound);
		// Mirror the production failure epilogue for a staged, unbound image.
		storage->renderTargetMetadataLease = lease;
		storage->renderTargetMetadataCount = 1;
		storage->shaderEvidenceCount = 1;
		REQUIRE(arena->Cancel(ticket) && !arena->Cancel(ticket));
		RenderQueueClearPreflightEvidence(storage);
		REQUIRE(storage->renderTargetMetadataLease == 0
			&& storage->renderTargetMetadataCount == 0 && storage->shaderEvidenceCount == 0);
		REQUIRE(!RenderQueueReleaseArenaLocked(session, storage, lease));
		REQUIRE(vm->ReleaseRoot(lease, true) && !vm->ReleaseRoot(lease, true));
		REQUIRE(vm->RootLeaseCount() == 0 && vm->BindingCount() == 2
			&& arena->OutstandingCount() == 0 && memory.unpinCount == 0);
		REQUIRE(queue.LastSubmitted() == 1 && queue.CanBeginSubmission()
			&& session->lastQueueHandle == 1 && session->lastQueueSequence == 1);
		REQUIRE(queue.TryAcquireWaiter());
		REQUIRE(ObserveHostClose(session->id) == B_OK);
		REQUIRE(session->queues == storage && storage->instanceCount == 1
			&& storage->retireContextActive && !queue.CanBeginSubmission());
		REQUIRE(queue.ReleaseWaiter() && !queue.ReleaseWaiter());
	}

	if (closeBeforeReset) {
		// Close the session while the hardware context is still active. The
		// userspace BO can retire now, but the arena must remain pinned.
		REQUIRE(ObserveHostClose(session->id) == B_OK);
		REQUIRE(sRenderBufferSessions == session && session->closing
			&& session->queues != NULL && session->queues->arena == arena
			&& session->queues->closing && arena->OutstandingCount() == 0
			&& vm->RootLeaseCount() == 0 && session->objects == object
			&& vm->HasBinding(1) && vm->HasBinding(2)
			&& sRenderVmPinnedBytes == B_PAGE_SIZE);
		REQUIRE(session->queues->handles.IsEmpty()
			&& session->queues->instanceCount == 0
			&& session->queues->retireContextActive);
		// A partial or empty reset proof cannot reclaim anything; both proof bits
		// are required before the production recovery callback may run.
		REQUIRE(!SimulateConfirmedResetHandoff(false, true));
		REQUIRE(!SimulateConfirmedResetHandoff(true, false));
		REQUIRE(!SimulateConfirmedResetHandoff(false, false));
		REQUIRE(sRenderBufferSessions == session && session->queues != NULL
			&& session->queues->retireContextActive && vm->HasBinding(1)
			&& vm->HasBinding(2) && session->objects == object
			&& sRenderVmPinnedBytes == B_PAGE_SIZE);
		REQUIRE(retained == 1 && released == 0);
		const uint64 closedId = session->id;
		REQUIRE(SimulateConfirmedResetHandoff(true, true));
		// Recovery reaps the closed session before returning. The old pointer
		// is invalid and a repeated close must reject the retired ID.
		REQUIRE(sRenderBufferSessions == NULL && sRenderBufferSessionCount == 0);
		REQUIRE(RenderBufferClose(closedId) == B_BAD_VALUE);
	} else {
		// Reset first retires context ownership but leaves an open session intact.
		REQUIRE(SimulateConfirmedResetHandoff(true, true));
		REQUIRE(sRenderQueuePriorSession == NULL && sRenderQueuePriorStorage == NULL
			&& sRenderBufferSessions == session && !session->closing
			&& !session->vmUsedByDevice && session->queues == storage
			&& !storage->retireContextActive && arena->OutstandingCount() == 0
			&& vm->HasBinding(1) && vm->HasBinding(2));
		// Inject a teardown refusal. Close must retain the arena and both backing
		// mappings without publishing a partial session reclaim; a retry after the
		// transient refusal clears must finish the same close transaction.
		storage->ownerFaulted = true;
		REQUIRE(ObserveHostClose(session->id) == B_OK);
		REQUIRE(sRenderBufferSessions == session && session->closing
			&& storage->closing && session->queues == storage
			&& storage->arena == arena && vm->HasBinding(1)
			&& vm->HasBinding(2) && session->objects == object
			&& sRenderVmPinnedBytes == B_PAGE_SIZE);
		storage->ownerFaulted = false;
		REQUIRE(ObserveHostClose(session->id) == B_OK);
	}
	REQUIRE(sRenderQueuePriorSession == NULL && sRenderQueuePriorStorage == NULL);
	REQUIRE(sRenderBufferSessions == NULL && sRenderBufferSessionCount == 0
		&& sRenderVmPinnedBytes == 0);
	REQUIRE(memory.pinCount == memory.unpinCount && retained == 1 && released == 1);
	dprintf("lifecycle scenario %u final: sessions=%" B_PRIu32
		" vm_pins=%" B_PRIu64 " pin_calls=%" B_PRIu64
		" unpin_calls=%" B_PRIu64 "\n",
		unsigned(rejectNext ? 68 : closeBeforeReset ? 59 : 60), sRenderBufferSessionCount,
		sRenderVmPinnedBytes, memory.pinCount, memory.unpinCount);
	return 0;
}

enum CapturedWorkload { kCube, kDepth, kBlend, kMrt };

struct PrepareFixture {
	const char* name;
	const CapturedBinding* bindings;
	size_t bindingCount;
	const CapturedWords* words;
	size_t wordCount;
	uint64 vertexHandle;
	uint64 commandHandle;
	size_t commandBytes;
};

static const PrepareFixture kPrepareFixtures[] = {
	{"RM002", kRm002Bindings, B_COUNT_OF(kRm002Bindings), kRm002Words, B_COUNT_OF(kRm002Words),
		9468, 9470, 3792},
	{"RM003", kRm003Bindings, B_COUNT_OF(kRm003Bindings), kRm003Words, B_COUNT_OF(kRm003Words),
		28, 30, 4688},
	{"RM004", kRm004Bindings, B_COUNT_OF(kRm004Bindings), kRm004Words, B_COUNT_OF(kRm004Words),
		58, 60, 3848},
	{"RM005", kRm005Bindings, B_COUNT_OF(kRm005Bindings), kRm005Words, B_COUNT_OF(kRm005Words),
		89, 92, 4768},
};

// RenkuMark src/modules/rm002.cpp (SHA-256
// 11026dcc30511fc2b99c97ad71c76edd28d2ad2478e225d902a473316442d8fc).
// These vertices are a source-derived control. The capture did not print them.
static const float kCubeVertices[][5] = {
	{-.55f,-.55f,.45f,0,0}, {.55f,-.55f,.45f,1,0}, {.55f,.55f,.45f,1,1},
	{-.55f,-.55f,.45f,0,0}, {.55f,.55f,.45f,1,1}, {-.55f,.55f,.45f,0,1},
	{.55f,-.55f,.45f,0,0}, {.85f,-.3f,.7f,1,0}, {.85f,.8f,.7f,1,1},
	{.55f,-.55f,.45f,0,0}, {.85f,.8f,.7f,1,1}, {.55f,.55f,.45f,0,1}
};

// The physical decoder did not record the client texture. Exercise both an
// arbitrary byte pattern and a reconstruction of the RM002 checker in Y0.
static uint8
CubeTextureByte(size_t offset, bool checker)
{
	if (!checker)
		return (uint8)(offset * 29 + 0x37);
	// A 128-byte by 32-row Y0 tile stores 16-byte columns. The
	// 256-byte RGBA row pitch covers two adjacent tiles.
	const size_t tile = offset / 4096;
	const size_t withinTile = offset % 4096;
	const size_t x = (tile % 2) * 32 + (withinTile / 512) * 4
		+ (withinTile % 16) / 4;
	const size_t y = (tile / 2) * 32 + (withinTile % 512) / 16;
	static const uint8 seam[4] = {255, 0, 255, 255};
	static const uint8 warm[4] = {245, 150, 12, 255};
	static const uint8 cool[4] = {8, 35, 230, 255};
	if (x % 8 == 0 || y % 8 == 0)
		return seam[offset % 4];
	if ((x / 8 + y / 8) % 2 == 0)
		return warm[offset % 4];
	return cool[offset % 4];
}

static void
FillCubeTextureControl(bool checker)
{
	for (size_t i = 0; i < kCubeTextureBytes; ++i)
		sCubeTexture[i] = CubeTextureByte(i, checker);
}


static void
CheckPreparedCube(RenderQueueOwnerSnapshotContext& context, const Vm::ClientRange& selected,
	bool checker)
{
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	auto& proof = *context.preflight;
	const auto& plan = proof.stagedPlan;
	const auto& image = context.storage->drawImage;
	REQUIRE(plan.sceneInputSampled.enabled && image.lifetimeToken == context.lease);
	REQUIRE(plan.sceneInputTexture != 0 && plan.sceneInputTexture <= image.resourceCount);
	const auto& texture = image.resources[plan.sceneInputTexture - 1];
	REQUIRE(texture.kind == Snapshot::kSampledImage && !texture.gpuWrites
		&& texture.sourceGpu == UINT64_C(0xeffefbec0000) && texture.byteSize == kCubeTextureBytes);
	auto* owned = (uint8*)texture.ownerCpu;
	REQUIRE(sSourceChanged && sForbidClientReads);
	uint64 signature = UINT64_C(14695981039346656037);
	for (size_t i = 0; i < texture.byteSize; ++i) {
		REQUIRE(owned[i] == CubeTextureByte(i, checker) && sCubeTexture[i] == 0xb4);
		signature = (signature ^ owned[i]) * UINT64_C(1099511628211);
	}
	if (checker) {
		// Independent Mesa ISL linear-to-Y0 conversion of the application texture.
		REQUIRE(signature == UINT64_C(0x360785b83937c2a5));
		dprintf("RM002 reconstructed Y0 texture: 16384 bytes fnv1a=360785b83937c2a5\n");
	}

	// The synchronous builder discarded its frozen sources. Capture another
	// proof from the same ticket before testing corruption of the built image.
	sForbidClientReads = false;
	FillCubeTextureControl(checker);
	if (sExternalConstant != NULL) {
		for (size_t i = 0; i < 64; ++i)
			REQUIRE(sExternalConstant[i] == 0xab);
		memset(sExternalConstant, 0x5a, 64);
	}
	static RenderQueueTwoPassSources frozen;
	context.frozenSources = &frozen;
	Snapshot::ShaderSpan vertices[kRenderQueueMaxStagedOperations] = {};
	Snapshot::ShaderSpan fragments[kRenderQueueMaxStagedOperations] = {};
	CopyPreparedShaderEvidence(proof, *context.storage, frozen, vertices, fragments);
	REQUIRE(RenderQueueCaptureTwoPassSources(context, selected, vertices, fragments));
	memset(sCubeTexture, 0xc5, kCubeTextureBytes);
	if (sExternalConstant != NULL)
		memset(sExternalConstant, 0xab, 64);
	sForbidClientReads = true;
	auto validate = [&]() {
		return RenderQueueRevalidateStagedImage(&context, image,
			(const uint32*)image.cpuBase, selected.requestedBytes);
	};
	REQUIRE(validate());
	const uint64 lease = context.lease;
	uint64 otherRoot = 0, otherLease = 0;
	REQUIRE(context.session->vm->AcquireRoot(otherRoot, otherLease));
	context.lease = otherLease;
	REQUIRE(!validate());
	context.lease = lease;
	REQUIRE(context.session->vm->ReleaseRoot(otherLease, true));
	++context.ticket;
	REQUIRE(!validate());
	--context.ticket;
	auto* surface = (uint8*)image.resources[plan.surfaceHeap - 1].ownerCpu;
	// Retarget the descriptor to the writable scene, leaving the pixels intact.
	auto* descriptor = (uint32*)(surface + plan.sceneInputTextureDescriptorOffset);
	const uint32 low = descriptor[8];
	descriptor[8] = (uint32)image.resources[plan.attachment - 1].ownerGpu;
	REQUIRE(!validate());
	descriptor[8] = low;
	owned[texture.byteSize - 1] ^= 1;
	REQUIRE(!validate());
	owned[texture.byteSize - 1] ^= 1;
	REQUIRE(validate());
	sForbidClientReads = false;
	dprintf("RM002 verified frozen texture, client rewrite, lease/ticket, descriptor and pixel corruption\n");
}

static int
CheckCapturedPrepare(bool useSourceVertices, CapturedWorkload workload, bool omitTexture = false,
	bool checker = false, bool mixedConstants = false)
{
	static Memory memory = {};
	static Vm vm;
	const Vm::Backend backend = {&memory, Memory::Retain, Memory::Release,
		Memory::Table, Memory::FreeTable, Memory::Pin, Memory::Unpin, &memory, Memory::Valid};
	REQUIRE(vm.Initialize(backend, IntelN100DirectoryUncached));
	const auto& fixture = kPrepareFixtures[workload];
	const bool cube = workload == kCube;
	const bool blend = workload == kBlend;
	const bool mrt = workload == kMrt;
	const bool depth = workload == kDepth;
	const char* name = fixture.name;
	const auto* bindings = fixture.bindings;
	const size_t bindingCount = fixture.bindingCount;
	const auto* words = fixture.words;
	const size_t wordCount = fixture.wordCount;
	void* areas[bindingCount] = {};
	for (size_t i = 0; i < bindingCount; ++i) {
		const auto& binding = bindings[i];
		REQUIRE(posix_memalign(&areas[i], 4096, binding.bytes) == 0);
		REQUIRE(areas[i] != NULL);
		memset(areas[i], 0, binding.bytes);
		REQUIRE(vm.Bind(binding.handle, areas[i], binding.address, binding.bytes, 3, true));
		if (cube && binding.handle == 9466) {
			sCubeTexture = (uint8*)areas[i] + 0xc0000;
			sOmitCubeTexture = omitTexture || !useSourceVertices;
			if (!sOmitCubeTexture)
				FillCubeTextureControl(checker);
		}
		if (binding.handle == fixture.vertexHandle) {
			auto* vertex = static_cast<uint8*>(areas[i]) + (mrt ? 0x180000 : 0xc0000);
			sUnprintedVertex = vertex;
			sUseCapturedSourceVertices = useSourceVertices;
			if (cube && useSourceVertices)
				memcpy(vertex, kCubeVertices, sizeof(kCubeVertices));
			else if (mrt && useSourceVertices)
				memcpy(vertex, kRm004_base, sizeof(kRm004_base)); // draw_rgb_triangle
			else if (useSourceVertices) {
				memcpy(vertex, blend ? kRm004_base : kRm003_nearv, 72);
				memcpy(vertex + 80, blend ? kRm004_overlay : kRm003_farv, 72);
			}
		}
	}
	for (size_t w = 0; w < wordCount; ++w) {
		const auto& word = words[w];
		bool loaded = false;
		for (size_t i = 0; i < bindingCount; ++i) {
			const auto& binding = bindings[i];
			if (word.address >= binding.address
				&& word.address - binding.address <= binding.bytes - sizeof(word.word)) {
				memcpy((uint8*)areas[i] + word.address - binding.address, &word.word, sizeof(word.word));
				loaded = true;
				break;
			}
		}
		REQUIRE(loaded);
	}
	if (mixedConstants) {
		// The cube supplies the draw and its dynamic VS slot. The additional
		// address and length are those printed for RM006 PS slot 2 on V81T.
		for (size_t i = 0; i < bindingCount; ++i) {
			if (bindings[i].handle == fixture.commandHandle) {
				auto* packet = (uint32*)areas[i] + 461;
				REQUIRE(packet[0] == 0x78150409 && packet[2] == 0x10000);
				packet[2] = 0x10002;
				packet[7] = 0x400c0460;
				packet[8] = 7;
			}
			if (bindings[i].handle == fixture.vertexHandle) {
				REQUIRE(bindings[i].address == UINT64_C(0x740000000)
					&& bindings[i].bytes >= 0xc0460 + 64);
				sExternalConstant = (uint8*)areas[i] + 0xc0460;
				memset(sExternalConstant, 0x5a, 64);
			}
		}
	}
	alignas(4096) static uint8 slot[8192];
	const uint64 commandGpu = mrt ? UINT64_C(0xeffeffe6e000) : UINT64_C(0xeffeffff1000);
	const uint64 scratchGpu = UINT64_C(0xeffeffffe100);
	const uint64 privateGpu = 0x2000000;
	REQUIRE(vm.BindKernelOwned(900, slot, privateGpu, sizeof(slot), 3, false));
	static Arena arena;
	const Arena::SlotConfig config = {900, privateGpu, slot, sizeof(slot)};
	REQUIRE(arena.Initialize(vm, &config, 1));
	uint64 root = 0, lease = 0, ticket = 0;
	REQUIRE(vm.AcquireRoot(root, lease));
	Vm::ClientRange selected = {};
	const size_t commandBytes = fixture.commandBytes;
	REQUIRE(vm.ResolveClientBufferRangeForSnapshot(lease, fixture.commandHandle, 0,
		commandBytes, false, selected));
	REQUIRE(arena.Acquire(ticket) && arena.Snapshot(ticket, lease, commandGpu, commandBytes));
	const Arena::ChainEntry entry = {ticket, commandGpu, commandBytes};
	Analyzer::Report report = {};
	static RenderQueuePreflight proof = {};
	REQUIRE(arena.AnalyzeRenderStream(lease, &entry, 1, proof.workspace, proof.analysis,
		&report, Analyzer::RenderStageState::kBtpAlignment32Byte, scratchGpu,
		&proof.staged, false, true, cube || mrt ? 0 : 1, depth, mrt) == Analyzer::Success);
	REQUIRE(proof.staged.sceneDepthClear == depth
		&& proof.staged.count == (cube ? 4u : blend ? 5u : 6u));
	dprintf("Captured %s analyzer: operations=%u, depth-clear=%u, extra-scene-draws=%u\n",
		name, (unsigned)proof.staged.count, (unsigned)proof.staged.sceneDepthClear,
		(unsigned)proof.staged.additionalSceneDraws);
	static RenderQueueStorage storage;
	storage.arena = &arena;
	RenderBufferSession session = {};
	session.vm = &vm;
	bool bound = false;
	if (cube && !sOmitCubeTexture)
		sSourceEvent = 32;
	const bool built = RenderQueuePrepareStagedImage(&session, &storage, lease, ticket,
		selected, proof, bound);
	dprintf("%s %s preflight: built=%u bound=%u operation=%u status=%d reason=%u operand=%#" B_PRIx64
		" missing-vertex-read=%u missing-texture-read=%u\n", name,
		omitTexture ? "missing-texture" : (useSourceVertices ? "source-control" : "exact-capture"),
		(unsigned)built, (unsigned)bound,
		(unsigned)proof.drawTrace.operation, (int)proof.drawTrace.status,
		(unsigned)proof.drawTrace.reason, proof.drawTrace.operand,
		(unsigned)sUnprintedVertexRead, (unsigned)sMissingTextureRead);
	const size_t firstDraw = proof.staged.TriangleIndex();
	const size_t lastDraw = proof.staged.LastSceneDrawIndex();
	dprintf("Captured %s scene evidence: first VS=%zu, last target=%#" B_PRIx64
		", last VS=%zu, temporary shader evidence=%" B_PRIu32 "\n",
		name, proof.stagedVertices[firstDraw].programBytes,
		proof.stagedTargets[lastDraw].Target().requestedAddress,
		proof.stagedVertices[lastDraw].programBytes, storage.shaderEvidenceCount);
	REQUIRE(vm.RootStateFor(lease) == Vm::RootLeaseAcquired);
	const bool expectImage = useSourceVertices && !omitTexture;
	REQUIRE(built == expectImage && bound == expectImage);
	REQUIRE(sMissingTextureRead == omitTexture);
	REQUIRE(sUnprintedVertexRead == !useSourceVertices);
	if (built)
		REQUIRE(proof.UsesPushConstants() == (depth || cube || mrt));
	if (built && cube) {
		RenderQueueOwnerSnapshotContext context = {&session, lease, &proof.stagedTargets[0],
			&proof, &arena, ticket, NULL, &storage};
		CheckPreparedCube(context, selected, checker);
		if (mixedConstants) {
			auto& image = storage.drawImage;
			const auto& plan = proof.stagedPlan;
			const auto& dynamic = image.resources[plan.dynamicHeap - 1];
			const size_t offset = plan.operations[firstDraw].pushOffsets[0][2];
			REQUIRE(offset <= dynamic.byteSize && 64 <= dynamic.byteSize - offset);
			auto* bytes = (uint8*)dynamic.ownerCpu + offset;
			for (size_t i = 0; i < 64; ++i)
				REQUIRE(bytes[i] == 0x5a && sExternalConstant[i] == 0xab);
			bytes[63] ^= 1;
			REQUIRE(!RenderQueueRevalidateStagedImage(&context, image,
				(uint32*)image.cpuBase, commandBytes));
			bytes[63] ^= 1;
			REQUIRE(RenderQueueRevalidateStagedImage(&context, image,
				(uint32*)image.cpuBase, commandBytes));
		}
	} else if (built && mrt) {
		const auto& plan = proof.stagedPlan;
		const auto& staged = proof.staged;
		auto& image = storage.drawImage;
		REQUIRE(image.lifetimeToken == lease);
		RenderQueueOwnerSnapshotContext context = {&session, lease,
			&proof.stagedTargets[0], &proof, &arena, ticket, NULL, &storage};
		auto validate = [&]() {
			return RenderQueueRevalidateStagedImage(&context, image,
				(const uint32*)image.cpuBase, commandBytes);
		};
		REQUIRE(validate());
		auto* surface = (uint8*)image.resources[plan.surfaceHeap - 1].ownerCpu;
		auto* left = (uint32*)(surface + plan.operations[staged.SecondTriangleIndex()].bindingTableOffset);
		auto* right = (uint32*)(surface + plan.operations[staged.LastPresentationIndex()].bindingTableOffset);
		auto* draw = (uint32*)(surface + plan.operations[staged.TriangleIndex()].bindingTableOffset);
		auto rejectRewrite = [&](uint32& field, uint32 replacement) {
			const uint32 before = field;
			REQUIRE(before != replacement);
			field = replacement;
			REQUIRE(!validate());
			field = before;
			REQUIRE(validate());
		};
		rejectRewrite(draw[1], draw[0]);
		rejectRewrite(right[2], left[2]);
		rejectRewrite(right[1], right[0]); // Unused BTI must stay empty.
		const auto& rightOp = plan.operations[staged.LastPresentationIndex()];
		auto* dynamic = (uint8*)image.resources[plan.dynamicHeap - 1].ownerCpu;
		auto* sampler = (uint32*)(dynamic + rightOp.samplerOffset);
		auto* border = (uint32*)(dynamic + rightOp.borderOffset);
		auto* viewport = (uint32*)(dynamic
			+ rightOp.dynamicOffsets[Analyzer::DrawDynamicPolicy::kSfViewport]);
		auto* scissor = (uint32*)(dynamic
			+ rightOp.dynamicOffsets[Analyzer::DrawDynamicPolicy::kScissor]);
		rejectRewrite(sampler[2], plan.operations[staged.SecondTriangleIndex()].borderOffset);
		rejectRewrite(border[0], border[0] ^ 1);
		rejectRewrite(viewport[3], viewport[0]); // Left panel's x translation.
		rejectRewrite(scissor[0], 0); // Overlap the left panel.
		auto* sampled = (uint32*)(surface + right[2]);
		auto* secondaryTarget = (uint32*)(surface + draw[1]);
		rejectRewrite(sampled[8], sampled[8] ^ 0x10000);
		rejectRewrite(secondaryTarget[8], secondaryTarget[8] ^ 0x10000);
		auto& secondary = image.resources[plan.secondaryAttachment - 1];
		const size_t sourceBytes = secondary.sourceBytes;
		REQUIRE(sourceBytes > 0 && secondary.gpuWrites);
		secondary.sourceBytes--;
		REQUIRE(!validate());
		secondary.sourceBytes = sourceBytes;
		secondary.gpuWrites = false;
		REQUIRE(!validate());
		secondary.gpuWrites = true;
		const auto secondaryProof = proof.secondarySceneTarget;
		proof.secondarySceneTarget = proof.stagedTargets[staged.TriangleIndex()];
		REQUIRE(!validate());
		proof.secondarySceneTarget = secondaryProof;
		REQUIRE(validate());
		IntelN100Gen12CompletionOutputs outputs = {};
		uint64 finalGpu = 0;
		size_t finalBytes = 0;
		void* finalCpu = NULL;
		REQUIRE(RenderQueueCaptureCompletionOutputs(&session, &storage, lease, proof,
			outputs, finalGpu, finalBytes, finalCpu));
		REQUIRE(outputs.count == 3 && outputs.outputs[0].handle == 86
			&& outputs.outputs[1].handle == 86 && outputs.outputs[0].length == 786432
			&& outputs.outputs[1].length == 786432
			&& outputs.outputs[0].gpuAddress + 786432 == outputs.outputs[1].gpuAddress
			&& outputs.outputs[2].gpuAddress == finalGpu && finalBytes == 262144);
		dprintf("RM005 two scene outputs, window output and independent post-copy mutations verified\n");
	} else if (built && blend) {
		REQUIRE(storage.drawImage.lifetimeToken == lease);
		RenderQueueOwnerSnapshotContext context = {&session, lease,
			&proof.stagedTargets[0], &proof, &arena, ticket, NULL, &storage};
		auto* ownedCommand = (uint32*)storage.drawImage.cpuBase;
		REQUIRE(RenderQueueRevalidateStagedImage(&context, storage.drawImage,
			ownedCommand, commandBytes));
		REQUIRE(ownedCommand[490] == UINT32_C(0x6198e680));
		ownedCommand[490] ^= 1;
		REQUIRE(!RenderQueueRevalidateStagedImage(&context, storage.drawImage,
			ownedCommand, commandBytes));
		ownedCommand[490] ^= 1;
		const auto& dynamic = storage.drawImage.resources[
			proof.stagedPlan.dynamicHeap - 1];
		const size_t blendOffset = proof.stagedPlan.operations[lastDraw].dynamicOffsets[
			Analyzer::DrawDynamicPolicy::kBlend];
		REQUIRE(blendOffset + 68 <= dynamic.byteSize);
		auto* blendState = (uint32*)((uint8*)dynamic.ownerCpu + blendOffset);
		REQUIRE(blendState[0] == UINT32_C(0x40000000)
			&& blendState[1] == UINT32_C(0x8e603300) && blendState[2] == 11);
		blendState[1] ^= 1;
		REQUIRE(!RenderQueueRevalidateStagedImage(&context, storage.drawImage,
			ownedCommand, commandBytes));
		blendState[1] ^= 1;
		REQUIRE(RenderQueueRevalidateStagedImage(&context, storage.drawImage,
			ownedCommand, commandBytes));
		dprintf("RM004 owner-image revalidation: positive=1 direct-corruption-rejected=1 "
			"indirect-corruption-rejected=1 restored=1\n");
	} else if (built)
		REQUIRE(storage.drawImage.lifetimeToken == lease);
	else
		REQUIRE(storage.drawImage.cpuBase == NULL);
	if (bound)
		REQUIRE(RenderQueueReleaseDrawImageLocked(&session, &storage, lease, false));
	REQUIRE(arena.Cancel(ticket) && vm.ReleaseRoot(lease, true) && arena.Uninitialize());
	REQUIRE(vm.Unbind(900, false));
	for (size_t i = 0; i < bindingCount; ++i) {
		REQUIRE(vm.Unbind(bindings[i].handle, false));
		free(areas[i]);
	}
	sUnprintedVertex = NULL;
	REQUIRE(vm.Release());
	REQUIRE(memory.pinCount == memory.unpinCount);
	REQUIRE(storage.drawAddress == NULL && !storage.drawBound
		&& storage.drawImage.cpuBase == NULL);
	dprintf("%s cleanup: pins=%" B_PRIu64 " unpins=%" B_PRIu64
		" draw-image-cleared=1 root-released=1\n", name,
		memory.pinCount, memory.unpinCount);
	return 0;
}


// Exercise the retained RM006 batch through the real lease-backed arena.
// The backing pages and sphere elements are reconstructed. The command
// bytes, selected index addresses and lengths came from the N100.
static int
CheckRm006IndexScratch(bool undersized, bool distinctPayloads, bool faultAndReset)
{
	static Memory memory = {};
	static Vm vm;
	const Vm::Backend backend = {&memory, Memory::Retain, Memory::Release,
		Memory::Table, Memory::FreeTable, Memory::Pin, Memory::Unpin, &memory, Memory::Valid};
	REQUIRE(vm.Initialize(backend, IntelN100DirectoryUncached));
	const uint64 cmd = UINT64_C(0xeffeffff1000);
	const uint64 meshBase = UINT64_C(0x744000000);
	alignas(4096) static uint8 command[8192], dynamic[0x200000], color[0xc0000],
		uniforms[4096], meshes[0x60000], sync[4096], slot[8192], scratch[65536];
	memcpy(command, kRm006Batch, sizeof(kRm006Batch));
	REQUIRE(vm.Bind(1, command, cmd, sizeof(command), 3, true));
	REQUIRE(vm.Bind(2, dynamic, UINT64_C(0x3c0000000), sizeof(dynamic), 3, true));
	REQUIRE(vm.Bind(3, color, UINT64_C(0xeffefbee0000), sizeof(color), 3, true));
	REQUIRE(vm.Bind(4, uniforms, UINT64_C(0x7400c0000), sizeof(uniforms), 3, true));
	REQUIRE(vm.Bind(5, meshes, meshBase, sizeof(meshes), 3, true));
	REQUIRE(vm.Bind(6, sync, UINT64_C(0xeffeffffe000), sizeof(sync), 3, true));

	uint16 sphere[6762];
	size_t count = 0;
	for (unsigned face = 0; face < 6; ++face) {
		for (unsigned y = 0; y < 23; ++y) {
			const unsigned first = face * 24 * 24 + y * 24;
			for (unsigned x = 0; x < 24; ++x) {
				sphere[count++] = first + x;
				sphere[count++] = first + x + 24;
			}
			sphere[count++] = UINT16_MAX;
		}
	}
	REQUIRE(count == sizeof(sphere) / sizeof(sphere[0]));
	const size_t offsets[] = {0x5c000, 0x1c000, 0x3c000};
	const size_t faceIndices = count / 6;
	for (size_t draw = 0; draw < 3; ++draw) {
		auto* selected = (uint16*)(meshes + offsets[draw]);
		// Only the synthetic identity control permutes whole face blocks.
		const size_t shift = distinctPayloads ? draw * faceIndices : 0;
		for (size_t i = 0; i < count; ++i)
			selected[i] = sphere[(i + shift) % count];
	}

	const size_t capacity = undersized ? 32768 : sizeof(scratch);
	const Arena::SlotConfig commands = {7, 0x2000000, slot, sizeof(slot)};
	const Arena::IndexScratchConfig indices = {8, 0x2100000, scratch, capacity};
	REQUIRE(vm.BindKernelOwned(7, slot, commands.gpuAddress, sizeof(slot), 3, false));
	REQUIRE(vm.BindKernelOwned(8, scratch, indices.gpuAddress, capacity, 3, false));
	static Arena arena;
	REQUIRE(arena.Initialize(vm, &commands, 1, &indices, 1));
	uint64 root, lease, ticket;
	REQUIRE(vm.AcquireRoot(root, lease) && arena.Acquire(ticket));
	REQUIRE(arena.Snapshot(ticket, lease, cmd, sizeof(kRm006Batch)));
	const Arena::ChainEntry entry = {ticket, cmd, sizeof(kRm006Batch)};
	static RenderQueuePreflight proof;
	Analyzer::Report report = {};
	const auto result = arena.AnalyzeRenderStream(lease, &entry, 1, proof.workspace,
		proof.analysis, &report, Analyzer::RenderStageState::kBtpAlignment32Byte,
		UINT64_C(0xeffeffffe100), &proof.staged, false, true, 2, true);
	dprintf("RM006 frozen sphere indices: scratch=%zu result=%u dword=%zu operations=%zu\n",
		capacity, unsigned(result), report.dwordOffset, size_t(proof.staged.count));
	REQUIRE(result == (undersized ? Analyzer::IndexSnapshotUnavailable : Analyzer::Success));
	REQUIRE(proof.staged.count == (undersized ? 0u : 7u));
	static uint16 copied[6762];
	memset(meshes, 0x5a, sizeof(meshes));
	for (size_t draw = 0; draw < 3; ++draw) {
		REQUIRE(arena.CopyRenderIndexSnapshot(ticket, lease, meshBase + offsets[draw],
			sizeof(copied), copied) == !undersized);
		if (!undersized) {
			const size_t shift = distinctPayloads ? draw * faceIndices : 0;
			for (size_t i = 0; i < count; ++i)
				REQUIRE(copied[i] == sphere[(i + shift) % count]);
		}
	}
	REQUIRE(!arena.CopyRenderIndexSnapshot(ticket, lease, meshBase + offsets[0] + 2,
		sizeof(copied) - 2, copied));
	if (faultAndReset) {
		// The render owner keeps this arena ticket staged until the RCS
		// ledger proves completion or the trusted recovery path confirms reset.
		static RenderQueueStorage storage;
		static RenderQueueInstance instance;
		storage.arena = &arena;
		storage.instances[IntelN100RenderQueueHandleTable::kMaxQueues - 1] = &instance;
		storage.instanceCount = 1; // A previously closed queue left a hole.
		auto& queue = instance.queue;
		uint64 sequence = 0;
		REQUIRE(queue.Initialize() && queue.Begin(lease, &ticket, 1, sequence));
		REQUIRE(queue.BeginPublicationAttempt(sequence) && queue.ConfirmPublished(sequence));
		queue.MarkDeviceLost();
		REQUIRE(!queue.ConfirmReset(false, true) && !queue.ConfirmReset(true, false));
		IntelN100RenderQueue::RetiredSubmission retired = {};
		REQUIRE(!queue.PeekReclaimable(retired) && arena.OutstandingCount() == 1);
		for (size_t offset : offsets)
			REQUIRE(arena.CopyRenderIndexSnapshot(ticket, lease, meshBase + offset,
				sizeof(copied), copied));
		// This exercises the owner ledger with a simulated confirmed reset.
		REQUIRE(RenderQueueDrainAfterConfirmedResetLocked(storage));
		REQUIRE(arena.OutstandingCount() == 0 && queue.CanDestroy());
	} else
		REQUIRE(arena.Cancel(ticket));
	REQUIRE(!arena.CopyRenderIndexSnapshot(ticket, lease, meshBase + offsets[0],
		sizeof(copied), copied));
	if (distinctPayloads) {
		uint64 reusedTicket = 0;
		REQUIRE(arena.Acquire(reusedTicket) && reusedTicket != ticket);
		REQUIRE(arena.Snapshot(reusedTicket, lease, cmd, sizeof(kRm006Batch)));
		for (size_t offset : offsets) {
			REQUIRE(!arena.CopyRenderIndexSnapshot(ticket, lease, meshBase + offset,
				sizeof(copied), copied));
			REQUIRE(!arena.CopyRenderIndexSnapshot(reusedTicket, lease, meshBase + offset,
				sizeof(copied), copied));
		}
		REQUIRE(arena.Cancel(reusedTicket));
	}
	REQUIRE(vm.ReleaseRoot(lease, true) && arena.Uninitialize());
	for (uint64 handle = 1; handle <= 8; ++handle)
		REQUIRE(vm.Unbind(handle, false));
	REQUIRE(vm.Release() && memory.pinCount == memory.unpinCount);
	return 0;
}


// Reconstructed end-to-end RM006 probe. The V81W command words are exact;
// owner VM allocations, target descriptors, transforms and shader uploads are
// synthetic/reconstructed. This is a production-entry-path diagnostic, not a
// physical V81W resource-map reproduction.
static int
CheckRm006PrepareProbe(bool wrongPresentClearSize = false, bool windowTarget = false)
{
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	dprintf("RM006 reconstructed Prepare probe: start\n");
	static Memory memory = {};
	static Vm vm;
	const Vm::Backend backend = {&memory, Memory::Retain, Memory::Release,
		Memory::Table, Memory::FreeTable, Memory::Pin, Memory::Unpin,
		&memory, Memory::Valid};
	REQUIRE(vm.Initialize(backend, IntelN100DirectoryUncached));
	void *command = NULL, *dynamic = NULL, *depth = NULL, *uniforms = NULL;
	void *meshes = NULL, *scratch = NULL, *surfacePool = NULL, *instruction = NULL;
	void *scene = NULL, *present = NULL;
	// V96 binds both uniform and geometry pools as 64 MiB allocations.
	// Preserve the interior transform offsets in the window cases.
	const size_t uniformOffset = windowTarget ? 0xc0000 : 0;
	const size_t allocationBytes[] = {8192, 0x200000, 786432,
		windowTarget ? 0x4000000u : 0x10000u, windowTarget ? 0x4000000u : 0x60000u,
		4096, 0x200000, 0x20000, 1048576, windowTarget ? 262144u : 1048576u};
	void** allocations[] = {&command, &dynamic, &depth, &uniforms, &meshes,
		&scratch, &surfacePool, &instruction, &scene, &present};
	for (size_t i = 0; i < B_COUNT_OF(allocationBytes); ++i) {
		REQUIRE(posix_memalign(allocations[i], 4096, allocationBytes[i]) == 0);
		REQUIRE(*allocations[i] != NULL);
		memset(*allocations[i], 0, allocationBytes[i]);
	}
	const uint64 commandGpu = UINT64_C(0xeffeffff1000);
	const uint64 dynamicGpu = UINT64_C(0x3c0000000);
	const uint64 depthGpu = UINT64_C(0xeffefbee0000);
	const uint64 uniformsGpu = UINT64_C(0x7400c0000);
	const uint64 meshGpu = UINT64_C(0x744000000);
	const uint64 scratchGpu = UINT64_C(0xeffeffffe000);
	const uint64 surfacePoolGpu = UINT64_C(0xc0000000);
	const uint64 instructionGpu = UINT64_C(0x300000000);
	const uint64 sceneGpu = UINT64_C(0xeffee0000000);
	const uint64 presentGpu = UINT64_C(0xeffee0200000);
	memcpy(command, kRm006Batch, sizeof(kRm006Batch));
	for (size_t i = 0; i < B_COUNT_OF(kRm003Words); ++i) {
		const auto& word = kRm003Words[i];
		if (word.address >= dynamicGpu
			&& word.address - dynamicGpu <= allocationBytes[1] - sizeof(word.word))
			memcpy((uint8*)dynamic + word.address - dynamicGpu, &word.word,
				sizeof(word.word));
	}
	memcpy((uint8*)instruction + 0x100, kN100R7ClearFragment,
		sizeof(kN100R7ClearFragment));
	memcpy((uint8*)instruction + 0x180, kRm006V81tVertexProgram,
		sizeof(kRm006V81tVertexProgram));
	memcpy((uint8*)instruction + 0x500, kV81TRm006Fragment,
		sizeof(kV81TRm006Fragment));
	memcpy((uint8*)instruction + 0xd80, kN100R7PresentVertex,
		sizeof(kN100R7PresentVertex));
	memcpy((uint8*)instruction + 0xec0, kN100R7PresentFragment,
		sizeof(kN100R7PresentFragment));
	for (size_t i = 0; i < 3; ++i)
		memcpy((uint8*)uniforms + uniformOffset + 0x4c0 + i * 0x40,
			kRm006V91TransformWords[i], sizeof(kRm006V91TransformWords[i]));
	memset((uint8*)uniforms + uniformOffset + 0x80, 0x41, 64);
	memset((uint8*)uniforms + uniformOffset + 0x460, 0x62, 64);
	for (size_t i = 0; i < 3; ++i)
		memset((uint8*)dynamic + (i == 0 ? 0x58260 : i == 1 ? 0x584e0 : 0x58760),
			(uint8)(0x30 + i), 64);
	// These operation-local present-clear fetches are absent from the RM003
	// dynamic-state reconstruction. Seed bounded R7-compatible geometry bytes
	// at the exact V81W addresses; they remain synthetic fixture data.
	uint32 clearPosition[] = {0x44000000, 0x43c00000, 0, 0,
		0x43c00000, 0, 0, 0, 0};
	// V96 logs a 256x256 swapchain and the same 5128-byte batch as V81W.
	// Use the RM004 window layout to reconstruct the missing indirect state.
	if (windowTarget)
		clearPosition[0] = clearPosition[1] = clearPosition[4] = 0x43800000;
	if (wrongPresentClearSize)
		clearPosition[0] = windowTarget ? 0x44000000 : 0x43800000;
	memcpy((uint8*)dynamic + 0x58a00, clearPosition,
		sizeof(clearPosition));
	memcpy((uint8*)dynamic + 0x58a40, kN100V78CopyVaryings, 32);
	memcpy((uint8*)dynamic + 0x58a80, (uint8*)dynamic + 0x58100, 64);
	if (windowTarget) {
		const uint32 viewport[] = {
			0x43000000, 0x43000000, 0x3f800000, 0x43000000,
			0x43000000, 0, 0, 0, 0xc3000000, 0x43000000,
			0xc3000000, 0x43000000, 0, 0x437f0000, 0, 0x437f0000};
		memcpy((uint8*)dynamic + 0x58a80, viewport, sizeof(viewport));
	}
	const uint32 fullScissor[] = {0, windowTarget ? 0x00ff00ffu : (383u << 16) | 511u};
	memcpy((uint8*)dynamic + 0x58ac0, fullScissor, sizeof(fullScissor));
	memcpy((uint8*)dynamic + 0x58200, kN100V78CopyBlend,
		sizeof(kN100V78CopyBlend));
	const uint32 r7Sampler[] = {(1U << 14) | (1U << 17) | (1U << 20)
		| (2U << 27) | (1U << 30), 0, 0x540, 2U | (1U << 3)};
	memcpy((uint8*)dynamic + 0x58ae0, r7Sampler, sizeof(r7Sampler));

	uint32 targetDescriptor[16] = {0x231d7000, 0xe0000060, 0x017f01ff,
		0x000007ff, 0, 0x00080100, 0, 0x09770000, 0, 0xffffeffe};
	const auto setBase = [](uint32* state, uint64 address) {
		state[8] = (uint32)address;
		state[9] = (uint32)(address >> 32);
		if ((address & (UINT64_C(1) << 47)) != 0)
			state[9] |= UINT32_C(0xffff0000);
	};
	setBase(targetDescriptor, sceneGpu);
	uint8* heap = (uint8*)surfacePool + (0xc0040000 - surfacePoolGpu);
	const auto setEntry = [&](uint32 offset, uint32 value) {
		memcpy(heap + offset, &value, sizeof(value));
	};
	setEntry(0x20, 0x2c0); // scene clear target
	setEntry(0x60, 0x140); // all three scene draws
	setBase(targetDescriptor, presentGpu);
	setEntry(0xc0, 0x300); // presentation clear target
	setEntry(0xe0, 0x180); // presentation draw target
	setBase(targetDescriptor, sceneGpu);
	setEntry(0xe8, 0x1c0); // R7 presentation shader samples BTI 2
	for (size_t i = 0; i < 3; ++i) {
		const uint32 offset = (uint32[]){0x200, 0x240, 0x280}[i];
		const uint32 entry = offset;
		setEntry((uint32[]){0x40, 0x80, 0xa0}[i] + 12, entry);
		uint32 raw[16] = {0x87fd4000, 0x60000000, 0x2f};
		setBase(raw, uniformsGpu + 0x4c0 + i * 0x40);
		raw[11] = 0x30;
		memcpy(heap + offset, raw, sizeof(raw));
	}
	setBase(targetDescriptor, sceneGpu);
	memcpy(heap + 0x140, targetDescriptor, sizeof(targetDescriptor));
	memcpy(heap + 0x1c0, targetDescriptor, sizeof(targetDescriptor));
	setBase(targetDescriptor, presentGpu);
	if (windowTarget) {
		targetDescriptor[1] = 0xe0000040;
		targetDescriptor[2] = 0x00ff00ff;
		targetDescriptor[3] = 0x000003ff;
	}
	memcpy(heap + 0x180, targetDescriptor, sizeof(targetDescriptor));
	// Preserve each target's singleton array view when clearing, while the
	// draw uses a non-array view of the same allocation.
	targetDescriptor[0] |= UINT32_C(1) << 28;
	memcpy(heap + 0x300, targetDescriptor, sizeof(targetDescriptor));
	memcpy(targetDescriptor, heap + 0x140, sizeof(targetDescriptor));
	targetDescriptor[0] |= UINT32_C(1) << 28;
	setBase(targetDescriptor, sceneGpu);
	memcpy(heap + 0x2c0, targetDescriptor, sizeof(targetDescriptor));

	const struct { uint64 handle, address; size_t bytes; void* area; } client[] = {
		{1, commandGpu, allocationBytes[0], command},
		{2, dynamicGpu, allocationBytes[1], dynamic},
		{3, depthGpu, allocationBytes[2], depth},
		{4, uniformsGpu - uniformOffset, allocationBytes[3], uniforms},
		{5, meshGpu, allocationBytes[4], meshes},
		{6, scratchGpu, allocationBytes[5], scratch},
		{7, surfacePoolGpu, allocationBytes[6], surfacePool},
		{8, instructionGpu, allocationBytes[7], instruction},
		{9, sceneGpu, allocationBytes[8], scene},
		{10, presentGpu, allocationBytes[9], present}
	};
	for (const auto& binding : client)
		REQUIRE(vm.Bind(binding.handle, binding.area, binding.address,
			binding.bytes, 3, true));
	uint16 sphere[6762];
	size_t indexCount = 0;
	for (unsigned face = 0; face < 6; ++face) {
		for (unsigned y = 0; y < 23; ++y) {
			const unsigned first = face * 24 * 24 + y * 24;
			for (unsigned x = 0; x < 24; ++x) {
				sphere[indexCount++] = first + x;
				sphere[indexCount++] = first + x + 24;
			}
			sphere[indexCount++] = UINT16_MAX;
		}
	}
	const size_t indexOffsets[] = {0x5c000, 0x1c000, 0x3c000};
	for (size_t i = 0; i < 3; ++i)
		memcpy((uint8*)meshes + indexOffsets[i], sphere, sizeof(sphere));
	alignas(4096) static uint8 slot[8192], indexScratch[65536];
	const Arena::SlotConfig commandSlot = {900, 0x2000000, slot, sizeof(slot)};
	const Arena::IndexScratchConfig scratchSlot = {901, 0x2100000,
		indexScratch, sizeof(indexScratch)};
	REQUIRE(vm.BindKernelOwned(900, slot, commandSlot.gpuAddress,
		commandSlot.capacity, 3, false));
	REQUIRE(vm.BindKernelOwned(901, indexScratch,
		scratchSlot.gpuAddress, scratchSlot.capacity, 3, false));
	static Arena arena;
	REQUIRE(arena.Initialize(vm, &commandSlot, 1, &scratchSlot, 1));
	uint64 root = 0, lease = 0, ticket = 0;
	REQUIRE(vm.AcquireRoot(root, lease) && arena.Acquire(ticket));
	REQUIRE(arena.Snapshot(ticket, lease, commandGpu, sizeof(kRm006Batch)));
	Vm::ClientRange selected = {};
	REQUIRE(vm.ResolveClientBufferRangeForSnapshot(lease, 1, 0,
		sizeof(kRm006Batch), false, selected));
	const Arena::ChainEntry entry = {ticket, commandGpu, sizeof(kRm006Batch)};
	Analyzer::Report report = {};
	static RenderQueuePreflight proof = {};
	REQUIRE(arena.AnalyzeRenderStream(lease, &entry, 1, proof.workspace,
		proof.analysis, &report, Analyzer::RenderStageState::kBtpAlignment32Byte,
		scratchGpu + 0x100, &proof.staged, false, true, 2, true)
		== Analyzer::Success);
	// Assert V81W op5/op6's exact captured dynamic/fetch references. Their
	// backing bytes below are reconstructed synthetic inputs, never claimed as
	// captured physical allocation contents.
	const auto& presentClear = proof.staged.operations[5];
	REQUIRE(presentClear.captured && presentClear.rectangleClear
		&& presentClear.fetchRangeCount == 2);
	bool sawPresentPositions = false, sawPresentVaryings = false;
	for (size_t i = 0; i < presentClear.fetchRangeCount; ++i) {
		const auto& range = presentClear.fetchRanges[i];
		sawPresentPositions |= range.gpuAddress == dynamicGpu + 0x58a00
			&& range.byteSize == sizeof(clearPosition);
		sawPresentVaryings |= range.gpuAddress == dynamicGpu + 0x58a40
			&& range.byteSize == 32;
	}
	REQUIRE(sawPresentPositions && sawPresentVaryings
		&& memcmp((uint8*)dynamic + 0x58a00, clearPosition,
			sizeof(clearPosition)) == 0
		&& memcmp((uint8*)dynamic + 0x58a40, kN100V78CopyVaryings, 32) == 0);
	const uint64_t expectedPresentDynamic[] = {dynamicGpu + 0x58a80,
		dynamicGpu + 0x58140, dynamicGpu + 0x58ac0,
		dynamicGpu + 0x581c0, dynamicGpu + 0x58200};
	const auto& presentDraw = proof.staged.operations[6];
	REQUIRE(presentDraw.captured && presentDraw.singleDirectDraw
		&& presentDraw.dynamicState.count == B_COUNT_OF(expectedPresentDynamic));
	size_t presentDynamicIndex = 0;
	for (size_t kind = 0; kind < Analyzer::DrawDynamicPolicy::kCount; ++kind) {
		const auto& reference = presentDraw.dynamicState.references[kind];
		if (!reference.location.valid)
			continue;
		const auto descriptor = Analyzer::DrawDynamicPolicy::Describe(
			(Analyzer::DrawDynamicPolicy::Kind)kind);
		REQUIRE(presentDynamicIndex < B_COUNT_OF(expectedPresentDynamic)
			&& reference.address == expectedPresentDynamic[presentDynamicIndex++]
			&& reference.address >= dynamicGpu
			&& reference.address - dynamicGpu <= allocationBytes[1] - descriptor.bytes);
	}
	REQUIRE(presentDynamicIndex == B_COUNT_OF(expectedPresentDynamic)
		&& presentDraw.renderStages.pixel.samplerStatePointerOffset == 0x58ae0);
	static RenderQueueStorage storage;
	storage.drawArea = -1;
	storage.auxiliaryArea = -1;
	storage.arena = &arena;
	sRenderBufferNextHandle = 1000;
	RenderBufferSession session = {};
	session.vm = &vm;
	const unsigned bindingsBeforeBuild = vm.BindingCount();
	const uint64 pinsBeforeBuild = memory.pinCount - memory.unpinCount;
	bool bound = false;
	const bool built = RenderQueuePrepareStagedImage(&session, &storage, lease,
		ticket, selected, proof, bound);
	dprintf("RM006 probe metadata: lease=%" B_PRIu64 " metadataLease=%" B_PRIu64 " count=%" B_PRIu32 " evidence=%" B_PRIu32 " stagedOps=%" B_PRIuSIZE "\n",
		lease, storage.renderTargetMetadataLease,
		storage.renderTargetMetadataCount, storage.shaderEvidenceCount,
		proof.staged.count);
	for (uint32 e = 0; e < storage.shaderEvidenceCount; ++e)
		dprintf("RM006 probe evidence[%" B_PRIu32 "]: stage=%" B_PRIu32 " gpu=%#" B_PRIx64 " pairs=%" B_PRIuSIZE " writes=%" B_PRIuSIZE "\n",
			e, storage.shaderEvidence[e].stage,
			storage.shaderEvidence[e].gpuAddress,
			storage.shaderEvidence[e].analysis.uniquePairCount,
			storage.shaderEvidence[e].analysis.renderTargetWriteCount);
	dprintf("RM006 reconstructed production Prepare: built=%u bound=%u area=%" B_PRId32 " drawGpu=%#" B_PRIx64 " op=%u reason=%u status=%d operand=%#" B_PRIx64 " shaders=%" B_PRIu32 " targets=%" B_PRIu32 " sampled-pairs=%" B_PRIuSIZE " sampled-valid=%u\n",
		(unsigned)built, (unsigned)bound, storage.drawArea, storage.drawGpu, (unsigned)proof.drawTrace.operation,
		(unsigned)proof.drawTrace.reason, built ? (int)B_OK : (int)proof.drawTrace.status,
		proof.drawTrace.operand, storage.shaderEvidenceCount,
		storage.renderTargetMetadataCount, proof.sampledOutput.pairCount,
		(unsigned)proof.sampledInputValid);
	if (wrongPresentClearSize) {
		REQUIRE(!built && bound
			&& proof.drawTrace.operation == INTEL_RENDER_DRAW_BUILD_IMAGE
			&& proof.drawTrace.reason == Snapshot::kInvalidProof
			&& storage.drawImage.cpuBase == NULL && storage.drawBound);
		// Build allocated and bound a private image before validating the copied
		// full-screen clear. The rejected transaction is released exactly once.
		REQUIRE(RenderQueueReleaseDrawImageLocked(&session, &storage, lease, false));
		REQUIRE(!storage.drawBound && storage.drawImage.cpuBase == NULL
			&& storage.drawSegmentCount == 0 && storage.drawArea == -1
			&& vm.BindingCount() == bindingsBeforeBuild
			&& memory.pinCount - memory.unpinCount == pinsBeforeBuild);
		dprintf("RM006 wrong-size op5 rectangle: rejected at Build; released once; "
			"bindings=%u/%u pins=%" B_PRIu64 "/%" B_PRIu64 " (baseline)\n",
			vm.BindingCount(), bindingsBeforeBuild,
			memory.pinCount - memory.unpinCount, pinsBeforeBuild);
	} else {
		REQUIRE(built && bound && storage.drawImage.cpuBase != NULL);
		REQUIRE(proof.staged.count == 7 && proof.staged.sceneDepthClear
			&& proof.staged.twoPass && !proof.staged.twoPassReadback
			&& proof.staged.SecondTriangleIndex() == 6);
		REQUIRE(proof.stagedPlan.twoPass && proof.stagedPlan.spanCount != 0
			&& proof.stagedPlan.depth != Snapshot::StagedDrawPlan::kNoStagedSpan
			&& proof.stagedPlan.attachment != Snapshot::StagedDrawPlan::kNoStagedSpan
			&& proof.stagedPlan.secondaryAttachment == 0
			&& proof.stagedPlan.depth != 0 && proof.stagedPlan.attachment != 0
			&& proof.stagedPlan.readback != 0 && proof.stagedPlan.surfaceHeap != 0
			&& proof.stagedPlan.depth < proof.stagedPlan.spanCount
			&& proof.stagedPlan.attachment < proof.stagedPlan.spanCount
			&& proof.stagedPlan.readback < proof.stagedPlan.spanCount
			&& proof.stagedPlan.surfaceHeap < proof.stagedPlan.spanCount
			&& storage.drawImage.resourceCount == proof.stagedPlan.spanCount - 1);
		const auto& plan = proof.stagedPlan;
		const auto& image = storage.drawImage;
		REQUIRE(plan.operations[0].targetSpan == plan.depth
			&& plan.operations[1].targetSpan == plan.attachment
			&& plan.operations[5].targetSpan == plan.readback
			&& plan.operations[6].targetSpan == plan.readback
			&& plan.operations[6].sampledSourceSpan == plan.attachment);
		for (size_t op = 1; op <= 4; ++op)
			REQUIRE(plan.operations[op].targetSpan == plan.attachment);
		for (size_t op = 5; op <= 6; ++op)
			REQUIRE(plan.operations[op].targetSpan == plan.readback);
		const auto* heapCopy = (const uint8*)image.resources[plan.surfaceHeap - 1].ownerCpu;
		for (size_t op = 1; op <= 6; ++op) {
			const auto& layout = plan.operations[op];
			const uint32 entry = Snapshot::RawReadDword(heapCopy + layout.bindingTableOffset);
			REQUIRE(entry == layout.targetDescriptorOffset
				&& entry + 64 <= image.resources[plan.surfaceHeap - 1].byteSize);
			REQUIRE(((heapCopy[entry + 3] & 0x10) != 0) == (op == 1 || op == 5));
		}
		const auto& sceneOwner = image.resources[plan.attachment - 1];
		const auto& presentOwner = image.resources[plan.readback - 1];
		const auto& depthOwner = image.resources[plan.depth - 1];
		REQUIRE(sceneOwner.kind == Snapshot::kRenderTarget
			&& sceneOwner.sourceGpu == sceneGpu && sceneOwner.gpuWrites
			&& presentOwner.kind == Snapshot::kRenderTarget
			&& presentOwner.sourceGpu == presentGpu && presentOwner.gpuWrites
			&& depthOwner.kind == Snapshot::kDepthAttachment
			&& depthOwner.sourceGpu == depthGpu && depthOwner.gpuWrites);
		Snapshot::ShaderSpan rawVertexSpans[
			Analyzer::StagedDrawAnalysis::kMaxOperationCount] = {};
		for (size_t op = 2; op <= 4; ++op) {
			const auto& operation = plan.operations[op];
			const auto& raw = plan.rawReads[op];
			const uint32 expectedBtpOffsets[] = {0x40, 0x80, 0xa0};
			REQUIRE(operation.targetSpan == plan.attachment
				&& operation.indexBuffer != 0 && operation.rawPayloadSpan != 0
				&& operation.indexBuffer < plan.spanCount
				&& operation.rawPayloadSpan < plan.spanCount
				&& operation.rawPayloadSpan != plan.operations[op - 1].rawPayloadSpan
				&& operation.vertexBindingTableOffset == expectedBtpOffsets[op - 2]
				&& operation.vertexBindingTableOffset
					== raw.bindingTablePointerOffset
				&& operation.rawDescriptorOffset != 0
				&& plan.spans[operation.rawPayloadSpan].kind == Snapshot::kRawBufferRead
				&& plan.spans[operation.indexBuffer].kind == Snapshot::kIndexBuffer
				&& plan.spans[operation.indexBuffer].sourceGpu == raw.indexRange.gpuAddress
				&& plan.spans[operation.indexBuffer].sourceBytes == raw.indexRange.byteSize
				&& plan.spans[operation.rawPayloadSpan].sourceGpu == raw.payloadAddress
				&& raw.payloadOwner.allocationBase == uniformsGpu - uniformOffset
				&& raw.payloadOwner.allocationBytes == allocationBytes[3]
				&& raw.payloadOwner.offset == uniformOffset + 0x4c0 + (op - 2) * 0x40
				&& raw.operationIndex == op && raw.rootLease == lease
				&& raw.ticket == ticket);
			const auto& payload = image.resources[operation.rawPayloadSpan - 1];
			REQUIRE(payload.kind == Snapshot::kRawBufferRead
				&& payload.sourceGpu == raw.payloadAddress && payload.byteSize == 48
				&& memcmp(payload.ownerCpu, raw.staging + 68, 48) == 0);
			const auto& surface = image.resources[plan.surfaceHeap - 1];
			REQUIRE(Snapshot::RawReadDword((const uint8*)surface.ownerCpu
				+ operation.vertexBindingTableOffset + 12)
				== operation.rawDescriptorOffset);
			const auto& shader = proof.stagedVertices[op];
			REQUIRE(shader.programBytes == raw.shaderBytes
				&& shader.gpuAddress == raw.shaderAddress);
			rawVertexSpans[op] = {&shader.analysis, shader.gpuAddress,
				shader.programBytes, true};
		}
		REQUIRE(plan.rawReads[2].payloadAddress != plan.rawReads[4].payloadAddress
			&& plan.operations[2].indexBuffer != plan.operations[4].indexBuffer
			&& plan.operations[2].rawPayloadSpan != plan.operations[4].rawPayloadSpan
			&& plan.rawReads[2].payloadAddress != plan.rawReads[3].payloadAddress
			&& plan.rawReads[3].payloadAddress != plan.rawReads[4].payloadAddress
			&& plan.operations[2].indexBuffer != plan.operations[3].indexBuffer
			&& plan.operations[3].indexBuffer != plan.operations[4].indexBuffer);
		REQUIRE(Snapshot::ValidateRm006RawRelocations(image, proof.staged,
			rawVertexSpans, plan, lease, ticket));
		REQUIRE(Snapshot::ValidateRm006RawCommandBtp(image, proof.staged,
			proof.stagedRevalidated, plan, lease, ticket));
		// Completion captures the scene target, final presentation target, and depth
		// attachment from the exact owner image under this still-live lease.
		IntelN100Gen12CompletionOutputs completion = {};
		uint64 finalTargetGpu = 0;
		size_t finalTargetBytes = 0;
		void* finalTargetCpu = NULL;
		REQUIRE(!RenderQueueCaptureCompletionOutputs(&session, &storage, lease + 1,
			proof, completion, finalTargetGpu, finalTargetBytes, finalTargetCpu));
		REQUIRE(completion.count == 0 && finalTargetGpu == 0
			&& finalTargetBytes == 0 && finalTargetCpu == NULL);
		REQUIRE(RenderQueueCaptureCompletionOutputs(&session, &storage, lease, proof,
			completion, finalTargetGpu, finalTargetBytes, finalTargetCpu));
		const size_t windowBytes = (windowTarget ? 256 * 256 : 512 * 384) * 4;
		REQUIRE(completion.count == 3 && finalTargetGpu == presentGpu
			&& finalTargetCpu != NULL && finalTargetBytes == windowBytes);
		const uint64 expectedCompletionGpu[] = {sceneGpu, presentGpu, depthGpu};
		for (size_t i = 0; i < B_COUNT_OF(expectedCompletionGpu); ++i) {
			bool found = false;
			for (size_t j = 0; j < completion.count; ++j) {
				const auto& output = completion.outputs[j];
				if (output.gpuAddress == expectedCompletionGpu[i]) {
					REQUIRE(output.handle != 0 && output.ownerBytes != NULL
						&& output.length == (i == 1 ? finalTargetBytes : 512 * 384 * 4));
					found = true;
					if (output.gpuAddress == finalTargetGpu) {
						REQUIRE(output.ownerBytes == finalTargetCpu
							&& output.length == finalTargetBytes);
					}
				}
			}
			REQUIRE(found);
		}
		REQUIRE(depthOwner.sourceBytes == 512 * 384 * 4);
		// Build's synchronous revalidation context has gone out of scope. Re-capture
		// its immutable non-RAW sources under the same live lease/ticket so these
		// post-Build corruption controls exercise the production copied-image
		// validator with the same source snapshot contract.
		static RenderQueueTwoPassSources frozen;
		Snapshot::ShaderSpan vertices[kRenderQueueMaxStagedOperations] = {};
		Snapshot::ShaderSpan fragments[kRenderQueueMaxStagedOperations] = {};
		CopyPreparedShaderEvidence(proof, storage, frozen, vertices, fragments);
		const void* frozenCommand = NULL;
		size_t frozenCommandBytes = 0;
		REQUIRE(arena.GetSnapshot(vm, lease, ticket, selected,
			&frozenCommand, &frozenCommandBytes));
		RenderQueueRawReadContext rawRead = {&session, &storage, lease, ticket,
			selected, frozenCommand, frozenCommandBytes};
		RenderQueueOwnerSnapshotContext context = {&session, lease,
			&proof.stagedTargets[1], &proof, &arena, ticket, &frozen, &storage,
			rawRead};
		REQUIRE(RenderQueueCaptureTwoPassSources(context, selected, vertices, fragments));
		auto validate = [&]() {
			return RenderQueueRevalidateStagedImage(&context, storage.drawImage,
				(const uint32*)storage.drawImage.cpuBase, sizeof(kRm006Batch));
		};
		REQUIRE(validate());
		// The copied-image validator must keep both depth setup packets bound
		// to the staged depth span. Substitute a different, valid owner target
		// address while retaining the setup geometry; analysis alone can decode
		// this packet, so rejection proves the captured depth sequence association.
		const auto depthSetup = proof.stagedRevalidated.operations[2].depth.setup;
		REQUIRE(depthSetup.valid && depthSetup.segmentIndex == 0
			&& depthSetup.dwordOffset + 4 <= sizeof(kRm006Batch) / sizeof(uint32));
		auto* copiedDepthSetup = (uint32*)image.cpuBase + depthSetup.dwordOffset;
		const uint32 savedDepthBaseLow = copiedDepthSetup[2];
		const uint32 savedDepthBaseHigh = copiedDepthSetup[3];
		uint64 wrongDepthBase = sceneOwner.ownerGpu;
		if ((wrongDepthBase & (Snapshot::Depth::kGpuLimit >> 1)) != 0)
			wrongDepthBase |= ~(Snapshot::Depth::kGpuLimit - 1);
		REQUIRE(wrongDepthBase != savedDepthBaseLow
			+ (uint64(savedDepthBaseHigh) << 32));
		copiedDepthSetup[2] = (uint32)wrongDepthBase;
		copiedDepthSetup[3] = (uint32)(wrongDepthBase >> 32);
		REQUIRE(!validate());
		copiedDepthSetup[2] = savedDepthBaseLow;
		copiedDepthSetup[3] = savedDepthBaseHigh;
		REQUIRE(validate());
		// A draw cannot substitute the clear's different view of the same BO.
		for (size_t op = 2; op <= 6; op += 4) {
			const auto& layout = plan.operations[op];
			auto* table = (uint32*)((uint8*)image.resources[plan.surfaceHeap - 1].ownerCpu
				+ layout.bindingTableOffset);
			const uint32 saved = table[0];
			table[0] = plan.operations[op - 1].targetDescriptorOffset;
			REQUIRE(table[0] != saved && !validate());
			table[0] = saved;
			REQUIRE(validate());
		}
		const size_t raw2 = plan.operations[2].rawPayloadSpan;
		const size_t raw3 = plan.operations[3].rawPayloadSpan;
		REQUIRE(raw2 != 0 && raw3 != 0 && raw2 != raw3);
		auto* rawBytes = (uint8*)image.resources[raw2 - 1].ownerCpu;
		REQUIRE(rawBytes != NULL && image.resources[raw2 - 1].byteSize == 48);
		rawBytes[17] ^= 1;
		REQUIRE(!validate());
		rawBytes[17] ^= 1;
		REQUIRE(validate());
		// Swapping sphere-2 and sphere-3 BTI3 descriptors must not make each
		// operation accept the other operation's transform allocation.
		auto* surface = (uint8*)image.resources[plan.surfaceHeap - 1].ownerCpu;
		const uint32 btp2 = plan.operations[2].vertexBindingTableOffset;
		const uint32 btp3 = plan.operations[3].vertexBindingTableOffset;
		REQUIRE(surface != NULL && btp2 + 16 <= image.resources[plan.surfaceHeap - 1].byteSize
			&& btp3 + 16 <= image.resources[plan.surfaceHeap - 1].byteSize);
		auto* entry2 = (uint32*)(surface + btp2 + 12);
		auto* entry3 = (uint32*)(surface + btp3 + 12);
		const uint32 saved2 = *entry2;
		const uint32 saved3 = *entry3;
		REQUIRE(saved2 != saved3);
		*entry2 = saved3;
		*entry3 = saved2;
		REQUIRE(!validate());
		*entry2 = saved2;
		*entry3 = saved3;
		REQUIRE(validate());
		// Changing one copied index-buffer address to another sphere's owner range
		// must fail the per-operation index association check.
		const auto indexSite = proof.stagedRevalidated.operations[2].indexBuffer.addressLocation;
		REQUIRE(indexSite.valid && indexSite.segmentIndex == 0
			&& indexSite.dwordOffset < sizeof(kRm006Batch) / sizeof(uint32));
		auto* copiedCommand = (uint32*)image.cpuBase;
		const uint32 savedIndexAddress = copiedCommand[indexSite.dwordOffset];
		const uint64 wrongIndexGpu = image.resources[plan.operations[3].indexBuffer - 1].ownerGpu;
		const uint64 sourceIndexGpu = image.resources[plan.operations[2].indexBuffer - 1].ownerGpu;
		REQUIRE((sourceIndexGpu >> 32) == (wrongIndexGpu >> 32)
			&& (uint32)sourceIndexGpu == savedIndexAddress
			&& (uint32)wrongIndexGpu != savedIndexAddress);
		copiedCommand[indexSite.dwordOffset] = (uint32)wrongIndexGpu;
		REQUIRE(!validate());
		copiedCommand[indexSite.dwordOffset] = savedIndexAddress;
		REQUIRE(validate());
		dprintf("RM006 copied-image revalidation: RAW-payload=reject/restore-pass "
			"sphere-BTI-swap=reject/restore-pass index-owner-swap=reject/restore-pass\n");
		REQUIRE(RenderQueueReleaseDrawImageLocked(&session, &storage, lease, false));
		REQUIRE(vm.BindingCount() == bindingsBeforeBuild && storage.drawImage.cpuBase == NULL
			&& storage.drawAddress == NULL && !storage.drawBound);
		REQUIRE(memory.pinCount - memory.unpinCount == pinsBeforeBuild);
	}
	REQUIRE(arena.Cancel(ticket) && vm.ReleaseRoot(lease, true) && arena.Uninitialize());
	for (const auto& binding : client)
		REQUIRE(vm.Unbind(binding.handle, false));
	REQUIRE(vm.Unbind(900, false) && vm.Unbind(901, false));
	void* areasToFree[] = {command, dynamic, depth, uniforms, meshes, scratch,
		surfacePool, instruction, scene, present};
	for (void* area : areasToFree)
		free(area);
	REQUIRE(vm.Release() && memory.pinCount == memory.unpinCount);
	if (wrongPresentClearSize)
		dprintf("RM006 failure cleanup: final pins=%" B_PRIu64 " unpins=%" B_PRIu64 "\n",
			memory.pinCount, memory.unpinCount);
	return 0;
}

// Two final close/reset orderings with a simulated, previously established
// hardware reset. No extra GPU client is opened to force a reap.
static int
CheckFinalSessionAfterReset(bool closeFirst)
{
	const uint64 id = 91;
	REQUIRE(sRenderBufferSessions == NULL && sRenderBufferSessionCount == 0);
	RenderBufferSession* session = (RenderBufferSession*)calloc(1, sizeof(RenderBufferSession));
	REQUIRE(session != NULL);
	session->id = id;
	session->owner = 32;
	session->vmUsedByDevice = true;
	session->queues = new(std::nothrow) RenderQueueStorage();
	REQUIRE(session->queues != NULL);
	session->queues->closing = closeFirst;
	session->queues->retireContextActive = true;
	sRenderBufferSessions = session;
	sRenderBufferSessionCount = 1;
	sRenderQueuePriorSession = session;
	sRenderQueuePriorStorage = session->queues;
	if (closeFirst) {
		REQUIRE(RenderBufferClose(id) == B_OK);
		REQUIRE(sRenderBufferSessions == session && session->queues->retireContextActive);
	}
	// A constructed ledger by itself never proves a new bootstrap is safe.
	new (&sRenderQueueTransaction) NativeGpu::RcsOwnerTransaction;
	sRenderQueueTransactionConstructed = true;
	REQUIRE(!RenderQueueBootstrapLedgerReady());
	REQUIRE(NativeBufferObjectsRcsResetRecovery());
	REQUIRE(RenderQueueBootstrapLedgerReady());
	REQUIRE(sRenderQueuePriorSession == NULL && sRenderQueuePriorStorage == NULL);
	if (!closeFirst) {
		REQUIRE(sRenderBufferSessions == session && session->vmUsedBeforeReset);
		session->queues->closing = true;
		REQUIRE(RenderBufferClose(id) == B_OK);
	}
	REQUIRE(sRenderBufferSessions == NULL && sRenderBufferSessionCount == 0);
	return 0;
}

static int
CheckServiceTiming()
{
	uint32 count = 0;
	for (uint64 i = 0; i <= 36945; i++) {
		if (RenderQueueServiceTiming::ShouldSample(i))
			count++;
		if (i == 6)
			REQUIRE(count == 4);
		if (i == 363)
			REQUIRE(count == 50);
	}
	REQUIRE(count == 51);
	REQUIRE(!RenderQueueServiceTiming::ShouldSample(UINT64_MAX));
	REQUIRE(RenderQueueServiceTiming::ShouldSample(32));
	REQUIRE(RenderQueueServiceTiming::ShouldSample(355));
	REQUIRE(!RenderQueueServiceTiming::ShouldSample(356));

	RenderBufferSession session = {};
	session.id = UINT64_C(4294967297);
	session.owner = 32;
	RenderQueueServiceTiming timing = {};
	RenderQueueTransactionContext request = {};
	request.session = &session;
	request.service = &timing;
	request.queueHandle = UINT64_C(4294967298);
	request.queueSequence = 363;
	request.sequence = 5084;
	request.setupOnly = true;
	RenderQueueLifecycleGpuComplete(&request);
	REQUIRE(session.lifecycleReceipt.completeTimeUs == 0 && timing.completeCpu == 0);

	request.setupOnly = false;
	timing.prepareTimeUs = system_time();
	timing.prepareCpu = 1;
	timing.imageTimeUs = system_time();
	timing.imageCpu = 2;
	session.lifecycleReceipt.submitTimeUs = system_time();
	timing.submitCpu = 0;
	timing.cacheUsBefore = UINT64_C(4294967299);
	timing.cacheCallsBefore = 19;
	sNativeMetrics.cache_us = timing.cacheUsBefore + 1;
	sNativeMetrics.cache_calls = timing.cacheCallsBefore + 1;
	RenderQueueLifecycleGpuComplete(&request);
	REQUIRE(timing.completeCpu == 3 && !session.lifecycleReceipt.valid);
	session.lifecycleReceipt.ticketReleaseTimeUs = system_time();
	session.lifecycleReceipt.valid = true;
	const auto& receipt = session.lifecycleReceipt;
	uint8 original[sizeof(receipt)];
	memcpy(original, &receipt, sizeof(receipt));
	REQUIRE(timing.CacheValid(receipt));
	timing.Log(session, 1);
	REQUIRE(memcmp(original, &receipt, sizeof(receipt)) == 0);

	timing.cacheUsAfter++;
	REQUIRE(!timing.CacheValid(receipt));
	timing.cacheUsAfter = 0;
	REQUIRE(!timing.CacheValid(receipt));
	timing.cacheUsAfter = timing.cacheUsBefore;
	timing.cacheCallsBefore = UINT32_MAX;
	timing.cacheCallsAfter = 0;
	REQUIRE(!timing.CacheValid(receipt));
	timing.Log(session, 1);
	return 0;
}

#include "rm005_dual_readback_host_test.inc"
#include "intel_n100_cts_triangle_list_fixture.h"

static void
SetCtsTriangleBits(uint8* instruction, unsigned high, unsigned low, uint32 value)
{
	for (unsigned bit = low; bit <= high; ++bit) {
		const uint8 mask = (uint8)(1U << (bit & 7));
		if ((value >> (bit - low)) & 1U)
			instruction[bit / 8] |= mask;
		else
			instruction[bit / 8] &= (uint8)~mask;
	}
}


static void
EncodeCtsTriangleVertex(uint8* program)
{
	memset(program, 0, 32);
	SetCtsTriangleBits(program, 6, 0, 64);
	SetCtsTriangleBits(program, 18, 16, 3);
	SetCtsTriangleBits(program, 50, 50, 1);
	SetCtsTriangleBits(program, 66, 66, 1);
	SetCtsTriangleBits(program, 98, 98, 1);
	uint8* instruction = program + 16;
	SetCtsTriangleBits(instruction, 6, 0, 49);
	SetCtsTriangleBits(instruction, 18, 16, 3);
	SetCtsTriangleBits(instruction, 34, 34, 1);
	SetCtsTriangleBits(instruction, 66, 66, 1);
	SetCtsTriangleBits(instruction, 79, 72, 112);
	SetCtsTriangleBits(instruction, 95, 92, 6);
	const uint32 descriptor = (3U << 25) | (1U << 19) | (1U << 15)
		| (2U << 4) | 7U;
	SetCtsTriangleBits(instruction, 123, 122, descriptor >> 30);
	SetCtsTriangleBits(instruction, 71, 67, (descriptor >> 25) & 0x1fU);
	SetCtsTriangleBits(instruction, 55, 51, (descriptor >> 20) & 0x1fU);
	SetCtsTriangleBits(instruction, 121, 113, (descriptor >> 11) & 0x1ffU);
	SetCtsTriangleBits(instruction, 91, 81, descriptor & 0x7ffU);
}


static void
EncodeCtsTriangleFragment(uint8* program)
{
	memset(program, 0, 16);
	SetCtsTriangleBits(program, 6, 0, 50);
	SetCtsTriangleBits(program, 18, 16, 4);
	SetCtsTriangleBits(program, 66, 66, 1);
	SetCtsTriangleBits(program, 79, 72, 112);
	SetCtsTriangleBits(program, 95, 92, 5);
	const uint32 descriptor = (8U << 25) | (1U << 12) | (12U << 14);
	SetCtsTriangleBits(program, 123, 122, descriptor >> 30);
	SetCtsTriangleBits(program, 71, 67, (descriptor >> 25) & 0x1fU);
	SetCtsTriangleBits(program, 55, 51, (descriptor >> 20) & 0x1fU);
	SetCtsTriangleBits(program, 121, 113, (descriptor >> 11) & 0x1ffU);
	SetCtsTriangleBits(program, 91, 81, descriptor & 0x7ffU);
}


static void
EncodeCtsTriangleTarget(uint8* bytes, uint64 targetGpu)
{
	using Surface = IntelN100Gen12SampledSurfaceState;
	auto write = [&](size_t offset, uint32 value) {
		memcpy(bytes + offset, &value, sizeof(value));
	};
	memset(bytes, 0, Surface::kRenderSurfaceStateBytes);
	write(0, (uint32)Surface::kTileYMajor << 12 | UINT32_C(1) << 14
		| UINT32_C(1) << 16 | (uint32)Surface::kFormatR8G8B8A8Unorm << 18
		| (uint32)Surface::kSurfaceType2D << 29);
	write(4, UINT32_C(64) | UINT32_C(96) << 24 | UINT32_C(1) << 31);
	write(8, UINT32_C(255) | UINT32_C(255) << 16);
	write(12, UINT32_C(1023));
	write(20, UINT32_C(0x00080100));
	write(28, UINT32_C(0x09770000));
	write(32, (uint32)targetGpu);
	write(36, (uint32)(targetGpu >> 32));
}


static bool
AllowCtsFixtureRange(void*, uint64, size_t)
{
	return true;
}


static int
CheckCtsTriangleListProductionPrepare()
{
	static Memory memory = {};
	static Vm vm;
	const Vm::Backend backend = {&memory, Memory::Retain, Memory::Release,
		Memory::Table, Memory::FreeTable, Memory::Pin, Memory::Unpin,
		&memory, Memory::Valid};
	REQUIRE(vm.Initialize(backend, IntelN100DirectoryUncached));
	static const uint64 commandGpu = UINT64_C(0xeffeffff8000);
	static const uint64 instructionGpu = UINT64_C(0x300000000);
	static const uint64 surfaceGpu = UINT64_C(0xc0000000);
	static const uint64 dynamicGpu = UINT64_C(0x3c0000000);
	static const uint64 vertexGpu = UINT64_C(0xeffeffffa000);
	static const uint64 targetGpu = UINT64_C(0x40000000);
	static const uint64 scratchPageGpu = UINT64_C(0xeffeffffe000);
	static const size_t targetBytes = 262144;
	static const size_t commandBytes = sizeof(kN100CtsTriangleListBatch);
	alignas(4096) static uint8 command[4096];
	alignas(4096) static uint8 instruction[4096];
	alignas(4096) static uint8 surface[4096];
	alignas(4096) static uint8 dynamic[0x50000];
	alignas(4096) static uint8 vertices[4096];
	alignas(4096) static uint8 target[targetBytes];
	alignas(4096) static uint8 scratch[4096];
	alignas(4096) static uint8 slot[8192];
	memset(command, 0, sizeof(command));
	memcpy(command, kN100CtsTriangleListBatch, commandBytes);
	memset(instruction, 0, sizeof(instruction));
	memcpy(instruction, kN100R7PresentVertex, sizeof(kN100R7PresentVertex));
	memcpy(instruction + 0x200, kN100R7ClearFragment,
		sizeof(kN100R7ClearFragment));
	memcpy(instruction + 0x140, kN100R7ClearFragment,
		sizeof(kN100R7ClearFragment));
	memset(surface, 0, sizeof(surface));
	const uint32 descriptorOffset = 0x100;
	const uint32 bindingEntry = descriptorOffset;
	memcpy(surface, &bindingEntry, sizeof(bindingEntry));
	memcpy(surface + 0x20, &bindingEntry, sizeof(bindingEntry));
	EncodeCtsTriangleTarget(surface + descriptorOffset, targetGpu);
	memset(dynamic, 0, sizeof(dynamic));
	const float rectangle[9] = {256, 256, 0, 0, 256, 0, 0, 0, 0};
	memcpy(dynamic + 0x4c000, rectangle, sizeof(rectangle));
	memcpy(dynamic + 0x4c040, rectangle, sizeof(rectangle));
	memset(vertices, 0, sizeof(vertices));
	memset(target, 0, sizeof(target));
	memset(scratch, 0, sizeof(scratch));
	REQUIRE(vm.Bind(201, command, commandGpu, sizeof(command), 3, true));
	REQUIRE(vm.Bind(202, instruction, instructionGpu, sizeof(instruction), 3, true));
	REQUIRE(vm.Bind(203, surface, surfaceGpu, sizeof(surface), 3, true));
	REQUIRE(vm.Bind(204, dynamic, dynamicGpu, sizeof(dynamic), 3, true));
	REQUIRE(vm.Bind(205, vertices, vertexGpu, sizeof(vertices), 3, true));
	REQUIRE(vm.Bind(206, target, targetGpu, sizeof(target), 3, true));
	REQUIRE(vm.Bind(207, scratch, scratchPageGpu, sizeof(scratch), 3, true));
	REQUIRE(vm.BindKernelOwned(208, slot, UINT64_C(0x2000000), sizeof(slot), 3, false));
	static Arena arena;
	const Arena::SlotConfig slotConfig = {208, UINT64_C(0x2000000), slot, sizeof(slot)};
	REQUIRE(arena.Initialize(vm, &slotConfig, 1));
	uint64 root = 0, lease = 0, ticket = 0;
	REQUIRE(vm.AcquireRoot(root, lease));
	Vm::ClientRange selected = {};
	REQUIRE(vm.ResolveClientBufferRangeForSnapshot(lease, 201, 0,
		commandBytes, false, selected));
	REQUIRE(selected.requestedAddress == commandGpu);
	REQUIRE(arena.Acquire(ticket)
		&& arena.Snapshot(ticket, lease, selected.requestedAddress, commandBytes));
	const void* frozenCommand = NULL;
	size_t frozenBytes = 0;
	REQUIRE(arena.GetSnapshot(vm, lease, ticket, selected, &frozenCommand,
		&frozenBytes) && frozenBytes == commandBytes
		&& memcmp(frozenCommand, kN100CtsTriangleListBatch, commandBytes) == 0);
	memset(command, 0xad, commandBytes);
	const Arena::ChainEntry entry = {ticket, commandGpu, commandBytes};
	Analyzer::Report report = {};
	static RenderQueuePreflight proof = {};
	const uint64 scratchGpu = scratchPageGpu + 0x100;
	Analyzer::StagedDrawAnalysis directStaged = {};
	Analyzer::Workspace directWorkspace = {};
	Analyzer::BatchView directView = {commandGpu,
		(const uint32*)frozenCommand, frozenBytes};
	const auto directAnalyzed = Analyzer::AnalyzeStagedDraw(directView,
		AllowCtsFixtureRange, NULL, directWorkspace, directStaged, NULL,
		Analyzer::RenderStageState::kBtpAlignment32Byte, NULL, NULL, scratchGpu);
	if (directAnalyzed != Analyzer::Success)
		dprintf("CTS triangle unrestricted analyzer failed result=%u\n",
			(unsigned)directAnalyzed);
	REQUIRE(directAnalyzed == Analyzer::Success);
	const auto analyzed = arena.AnalyzeRenderStream(lease, &entry, 1, proof.workspace,
		proof.analysis, &report, Analyzer::RenderStageState::kBtpAlignment32Byte,
		scratchGpu, &proof.staged, false, false);
	if (analyzed != Analyzer::Success)
		dprintf("CTS triangle analyzer failed result=%u offset=%" B_PRIuSIZE
			" packet=%" B_PRIu32 " address=%016" B_PRIx64 "\n",
			(unsigned)report.result, report.dwordOffset, report.packet,
			report.gpuAddress);
	REQUIRE(analyzed == Analyzer::Success);
	REQUIRE(proof.staged.attachmentOnly && proof.staged.count == 2);
	if (proof.staged.cpsPointer.valid) {
		REQUIRE(proof.staged.cpsAddress >= dynamicGpu
			&& proof.staged.cpsAddress - dynamicGpu <= sizeof(dynamic)
			&& IntelN100Gen12CpsGroup::kGroupBytes
				<= sizeof(dynamic) - (size_t)(proof.staged.cpsAddress - dynamicGpu));
		// This captured batch uses ANV's accepted constant 1x1 CPS group.
		const uint8 entry[32] = {0x80, 0x10, 0x80};
		uint8* cps = dynamic + (size_t)(proof.staged.cpsAddress - dynamicGpu);
		for (size_t i = 0; i < IntelN100Gen12CpsGroup::kGroupBytes; ++i)
			cps[i] = entry[i % sizeof(entry)];
	}
	static RenderQueueStorage storage;
	storage.arena = &arena;
	RenderBufferSession session = {};
	session.vm = &vm;
	bool bound = false;
	const bool built = RenderQueuePrepareStagedImage(&session, &storage, lease,
		ticket, selected, proof, bound);
	if (!built)
		dprintf("CTS triangle production prepare failed operation=%u reason=%d result=%u operand=%#" B_PRIx64 "\n",
			(unsigned)proof.drawTrace.operation, (int)proof.drawTrace.status,
			(unsigned)proof.drawTrace.reason, proof.drawTrace.operand);
	REQUIRE(built && bound && storage.drawBound
		&& storage.drawImage.lifetimeToken == lease
		&& proof.stagedRevalidated.attachmentOnly
		&& storage.renderTargetMetadataLease == lease
		&& storage.renderTargetMetadataCount == 1);
	REQUIRE(((const uint32*)storage.drawImage.cpuBase)[0]
		== ((const uint32*)kN100CtsTriangleListBatch)[0]);
	RenderQueueOwnerSnapshotContext validation = {&session, lease,
		&proof.stagedTargets[proof.staged.ClearIndex()], &proof, &arena,
		ticket, NULL, &storage};
	REQUIRE(RenderQueueRevalidateStagedImage(&validation, storage.drawImage,
		(const uint32*)storage.drawImage.cpuBase, commandBytes));
	IntelN100Gen12CompletionOutputs outputs = {};
	uint64 finalTargetGpu = 0;
	size_t finalTargetBytes = 0;
	void* finalTargetCpu = NULL;
	REQUIRE(RenderQueueCaptureCompletionOutputs(&session, &storage, lease, proof,
		outputs, finalTargetGpu, finalTargetBytes, finalTargetCpu));
	REQUIRE(outputs.count == 1 && outputs.outputs[0].handle == 206
		&& outputs.outputs[0].gpuAddress == targetGpu
		&& outputs.outputs[0].length == targetBytes
		&& finalTargetGpu == targetGpu && finalTargetBytes == targetBytes
		&& finalTargetCpu != NULL);
	// The client command and source heaps may change after prepare; validation
	// must continue to use the owner image captured for this lease and ticket.
	memset(instruction, 0xa5, sizeof(instruction));
	memset(surface, 0x5a, sizeof(surface));
	memset(dynamic, 0x3c, sizeof(dynamic));
	REQUIRE(RenderQueueRevalidateStagedImage(&validation, storage.drawImage,
		(const uint32*)storage.drawImage.cpuBase, commandBytes));
	// Model device stores only in the private target. The client target
	// must receive the bytes through the production completion callback.
	static uint8 expected[targetBytes];
	static uint8 readback[targetBytes];
	for (size_t i = 0; i < targetBytes; ++i)
		expected[i] = uint8((i * 13 + (i / 4096) * 17) ^ 0x5a);
	memcpy(finalTargetCpu, expected, targetBytes);
	RenderQueueTransactionContext request = {};
	request.session = &session;
	request.storage = &storage;
	request.lease = lease;
	request.ticket = ticket;
	request.completionOutputs = outputs;
	request.clientTargetGpu = finalTargetGpu;
	request.clientTargetBytes = finalTargetBytes;
	request.ownerTargetCpu = finalTargetCpu;
	REQUIRE(!RenderQueueWritebackOutput(&request));
	Vm::ClientRange readRange = {};
	REQUIRE(vm.CopyClientBufferRangeForSnapshot(lease, 206, 0, targetBytes,
		readback, readRange));
	for (uint8 value : readback)
		REQUIRE(value == 0);

	IntelN100RenderQueue queue;
	request.queue = &queue;
	REQUIRE(queue.Initialize() && queue.Begin(lease, &ticket, 1, request.queueSequence)
		&& queue.BeginPublicationAttempt(request.queueSequence));
	static TestRcs::Model model;
	model.Initialize(vm, lease, TestRcs::NoFailure);
	model.request.generation = request.queueSequence;
	request.sequence = model.request.sequence;
	model.fake.outputContext = &request;
	model.fake.outputCallback = RenderQueueWritebackOutput;
	REQUIRE(model.transaction.Run(vm, lease, model.engine, model.engineIo,
		model.csbIo, model.evidenceIo, model.tlbIo, model.request));
	const auto& result = model.transaction.LastReport();
	REQUIRE(result.clientSwitchedAway && result.cookieMatched && result.engineIdleAndErrorClear
		&& result.outputWritten && result.tlbInvalidated && result.rootRetired
		&& result.rootReleased && !result.resourcesRetained && sMappedPages == 0);
	REQUIRE(queue.ConfirmPublished(request.queueSequence)
		&& queue.ObserveCompletion(request.queueSequence)
		&& queue.ConfirmRetirement(request.queueSequence, true, true)
		&& RenderQueueReclaimSubmission(request) && queue.CanBeginSubmission());
	REQUIRE(!RenderQueueWritebackOutput(&request));
	REQUIRE(arena.Cancel(ticket) && arena.OutstandingCount() == 0);
	REQUIRE(RenderQueueReleaseDrawImageLocked(&session, &storage, 0, true));
	REQUIRE(storage.frameCharge == 0 && session.vmPinnedBytes == 0
		&& sRenderVmPinnedBytes == 0);

	uint64 freshRoot = 0;
	uint64 freshLease = 0;
	REQUIRE(vm.AcquireRoot(freshRoot, freshLease) && freshLease != lease);
	REQUIRE(!vm.CopyClientBufferRangeForSnapshot(lease, 206, 0, targetBytes,
		readback, readRange));
	REQUIRE(vm.CopyClientBufferRangeForSnapshot(freshLease, 206, 0, targetBytes,
		readback, readRange));
	REQUIRE(readRange.handle == 206 && readRange.requestedAddress == targetGpu
		&& readRange.requestedBytes == targetBytes && memcmp(readback, expected, targetBytes) == 0);
	REQUIRE(vm.ReleaseRoot(freshLease, true) && arena.Uninitialize());
	dprintf("CTS triangle owner completion retired and verified modeled owner-target bytes under a fresh lease\n");
	for (uint64 handle = 201; handle <= 208; ++handle)
		REQUIRE(vm.Unbind(handle, false));
	REQUIRE(vm.Release() && memory.pinCount == memory.unpinCount);
	REQUIRE(storage.drawAddress == NULL && !storage.drawBound
		&& storage.drawImage.cpuBase == NULL);
	dprintf("CTS triangle production preflight used one ticket, froze sources, built and reanalyzed owner image, and captured one completion output\n");
	return 0;
}

extern "C" int
run_owner_prepare_test(int scenario)
{
	if (scenario == 117)
		return CheckCtsOwnerReplay();
	if (scenario == 116)
		return CheckCtsTriangleListProductionPrepare();
	if (scenario >= 100 && scenario <= 111) {
		// UINT4 rows across page boundaries and one over-limit view.
		static const uint32 widths[] = {1, 3, 5, 63, 255, 256, 257, 1023,
			4097, 16383, 16384, 16385};
		return CheckShortCopy(kInterior, widths[scenario - 100]);
	}
	if (scenario >= 112 && scenario <= 115) {
		static const ShortCopyCase invalid[] = {kTruncatedSource,
			kTruncatedTarget, kAliased, kCorruptShader};
		return CheckShortCopy(invalid[scenario - 112], 257);
	}
	if (scenario >= 91 && scenario <= 99)
		return CheckFrameClassification(scenario == 92, scenario == 93, scenario == 94,
			scenario == 95, scenario == 96 || scenario == 97, scenario == 97, scenario);
	if (scenario >= 69 && scenario <= 90)
		return CheckShortCopy(ShortCopyCase(scenario - 69));
	if (scenario == 67)
		return CheckServiceTiming();
	if (scenario == 68)
		return CheckTicketRetireResetAndSessionReclamation(true, true);
	if (scenario == 59)
		return CheckTicketRetireResetAndSessionReclamation(true);
	if (scenario == 60)
		return CheckTicketRetireResetAndSessionReclamation(false);
	if (scenario == 61)
		return CheckRm006ArenaGrammar(false);
	if (scenario == 62)
		return CheckRm006ArenaGrammar(true);
	if (scenario == 65 || scenario == 66)
		return CheckRm006PrepareProbe(scenario == 66, true);
	if (scenario == 63)
		return CheckRm006PrepareProbe();
	if (scenario == 64)
		return CheckRm006PrepareProbe(true);
	if (scenario >= 43 && scenario <= 57)
		return CheckDualReadback((DualReadbackCase)(scenario - 43));
	if (scenario == 42)
		return CheckCapturedPrepare(true, kMrt);
	if (scenario == 40 || scenario == 41)
		return CheckFinalSessionAfterReset(scenario == 40);
	if (scenario >= 36 && scenario <= 39)
		return CheckRm006IndexScratch(scenario == 37, scenario >= 38, scenario == 39);
	if (scenario == 35)
		return CheckCapturedPrepare(true, kCube, false, false, true);
	if (scenario == 27 || scenario == 28)
		return CheckCapturedPrepare(scenario == 28, kDepth);
	if (scenario == 29 || scenario == 30)
		return CheckCapturedPrepare(scenario == 30, kBlend);
	if (scenario >= 31 && scenario <= 34)
		return CheckCapturedPrepare(scenario != 31, kCube, scenario == 33, scenario == 34);
	if (scenario == 21)
		return CheckV77SampleCapture();
	if (scenario >= 23 && scenario <= 26)
		return CheckV78StandaloneCopy((V78CopyScenario)(scenario - 23));
	CheckVmPinChargeRelease();
	CheckSampleClassification();
	CheckReadbackShaderEvidence();
	if ((scenario >= 11 && scenario <= 16) || scenario == 20 || scenario == 22)
		return CheckV62Prepare(scenario);
	static Memory memory = {};
	static Vm vm;
	const Vm::Backend backend = {&memory, Memory::Retain, Memory::Release,
		Memory::Table, Memory::FreeTable, Memory::Pin, Memory::Unpin,
		&memory, Memory::Valid};
	REQUIRE(vm.Initialize(backend, IntelN100DirectoryUncached));
	alignas(4096) static uint8 heap[0x10000];
	alignas(4096) static uint8 scene[262144], present[262144], uploaded[262144], slot[4096], scratch[4096];
	const uint64 heapGpu = UINT64_C(0xffffffea2000);
	const uint64 commandGpu = heapGpu + 4096;
	const size_t commandBytes = sizeof(kN100Rm001R8TwoPassBatch);
	const uint64 scratchGpu = UINT64_C(0xfffffffb0000);
	FillClientHeap(heap, scenario >= 17 && scenario <= 19);
	if (scenario == 18 || scenario == 19) {
		// R7's draw and sampled views of each target set the singleton
		// SurfaceArray bit; its clear views do not. Keep all four views.
		uint32* table = (uint32*)(heap + 0xc000);
		memcpy(heap + 0xc180, heap + 0xc100, 64);
		memcpy(heap + 0xc280, heap + 0xc200, 64);
		((uint32*)(heap + 0xc180))[0] |= UINT32_C(0x10000000);
		((uint32*)(heap + 0xc280))[0] |= UINT32_C(0x10000000);
		((uint32*)(heap + 0xc2c0))[0] |= UINT32_C(0x10000000);
		table[0x40 / 4] = 0x180;
		table[0x80 / 4] = 0x280;
		if (scenario == 19)
			((uint32*)(heap + 0xc180))[1] ^= UINT32_C(0x01000000); // different MOCS
	}
	REQUIRE(vm.Bind(100, heap, heapGpu, sizeof(heap), 3, true));
	REQUIRE(vm.Bind(101, scene, 0x40000000, sizeof(scene), 3, true));
	REQUIRE(vm.Bind(102, present, 0x41000000, sizeof(present), 3, true));
	REQUIRE(vm.Bind(103, scratch, scratchGpu, sizeof(scratch), 3, true));
	REQUIRE(vm.Bind(105, uploaded, 0x42000000, sizeof(uploaded), 3, true));
	REQUIRE(vm.BindKernelOwned(104, slot, 0x2000000, sizeof(slot), 3, false));
	static Arena arena;
	const Arena::SlotConfig config = {104, 0x2000000, slot, sizeof(slot)};
	REQUIRE(arena.Initialize(vm, &config, 1));
	uint64 root = 0, lease = 0, ticket = 0;
	REQUIRE(vm.AcquireRoot(root, lease));
	Vm::ClientRange selected = {};
	REQUIRE(vm.ResolveClientBufferRangeForSnapshot(lease, 100, 4096,
		commandBytes, false, selected));
	REQUIRE(selected.requestedAddress == commandGpu);
	REQUIRE(arena.Acquire(ticket));
	REQUIRE(arena.Snapshot(ticket, lease, selected.requestedAddress, commandBytes));
	memset(heap + 4096, 0xa5, commandBytes);

	static RenderQueuePreflight preflight = {};
	const Arena::ChainEntry entry = {ticket, commandGpu, commandBytes};
	Analyzer::Report report = {};
	const auto analyzed = arena.AnalyzeRenderStream(lease, &entry, 1,
		preflight.workspace, preflight.analysis, &report,
		Analyzer::RenderStageState::kBtpAlignment32Byte, scratchGpu,
		&preflight.staged, false, true);
	REQUIRE(analyzed == Analyzer::Success);
	static RenderQueueStorage storage;
	RenderBufferSession session = {};
	session.vm = &vm;
	storage.arena = &arena;
	if (scenario == 0)
		CheckDrawImageRollback(session, lease);
	// Each scenario runs in a fresh process. Only client memory and the
	// selected ticket/handle change. All admission checks run in the owner.
	uint64 originalTicket = ticket;
	if (scenario == 1) // invalid first-pass fragment
		memset(heap + 0x6000, 0, 16);
	if (scenario == 2) // invalid second-pass fragment
		memset(heap + 0xb010, 0, 16);
	if (scenario == 3) // second clear geometry disagrees at build time
		memset(heap + 0x9000, 0, 36);
	if (scenario == 4) // wrong command handle for the same selected bytes
		selected.handle = 101;
	if (scenario == 5) { // reuse the slot and present the previous ticket
		REQUIRE(arena.Cancel(ticket));
		REQUIRE(arena.Acquire(ticket));
		REQUIRE(ticket != originalTicket);
		// Make the replacement snapshot fully valid before presenting the old ticket.
		memcpy(heap + 4096, kN100Rm001R8TwoPassBatch, commandBytes);
		REQUIRE(arena.Snapshot(ticket, lease, commandGpu, commandBytes));
		memset(heap + 4096, 0xa5, commandBytes);
	}
	if (scenario == 6) // sampled scene aliases the present target
		((uint32*)(heap + 0xc2c0))[8] = 0x41000000;
	if (scenario == 3 || scenario == 7) {
		memset(scene, 0x51, sizeof(scene));
		memset(present, 0xa2, sizeof(present));
	}
	if (scenario == 7) {
		// A stale second-pass proof claims one additional URB cache line.
		// The frozen command and shader still build, but analyzing the copied
		// command independently must recover the original allocation.
		const size_t op = preflight.staged.SecondTriangleIndex();
		preflight.staged.operations[op].vertexUrbEntryBytes += 64;
	}
	const unsigned bindingsBeforeBuild = vm.BindingCount();
	const uint64 pinsBeforeBuild = memory.pinCount - memory.unpinCount;
	bool bound = false;
	if (scenario == 8 || scenario == 9) {
		sHeap = heap;
		sScene = scene;
		sPresent = present;
		sSourceEvent = scenario;
	}
	if (scenario == 10) {
		sCopyStorage = &storage;
		sCopyScene = scene;
		sCopyPresent = present;
		sCopyTargetBytes = sizeof(present);
	}
	const bool failedConstruction = scenario == 7;
	const bool failedCapture = scenario == 10;
	if (scenario == 3 || failedConstruction || failedCapture) {
		memset(scene, 0x51, sizeof(scene));
		memset(present, 0xa2, sizeof(present));
	}
	bool built = RenderQueuePrepareStagedImage(&session, &storage, lease,
		originalTicket, selected, preflight, bound);
	if (scenario == 0 || scenario == 8 || scenario == 17 || scenario == 18) {
		if (!built)
			dprintf("prepare operation %u reason %d operand %#lx\n",
				preflight.drawTrace.operation, preflight.drawTrace.reason,
				(unsigned long)preflight.drawTrace.operand);
		REQUIRE(built && bound && storage.drawBound);
		REQUIRE(preflight.stagedRevalidated.twoPass && preflight.stagedRevalidated.count == 4);
		REQUIRE(storage.drawImage.lifetimeToken == lease);
		if (scenario == 17 || scenario == 18) {
			// R7 physical shaders in the earlier R8 four-op owner shape.
			// The V67 3928-byte command and remaining resources differ.
			REQUIRE(preflight.stagedFragments[0].programBytes
				== sizeof(kN100R7ClearFragment));
			REQUIRE(preflight.stagedVertices[1].programBytes
				== sizeof(kN100R7SceneVertex));
			REQUIRE(preflight.stagedFragments[1].programBytes
				== sizeof(kN100R7SceneFragment));
			REQUIRE(preflight.stagedVertices[3].programBytes
				== sizeof(kN100R7PresentVertex));
			REQUIRE(preflight.stagedFragments[3].programBytes
				== sizeof(kN100R7PresentFragment));
			REQUIRE(preflight.stagedFragments[3].analysis.samplerSendCount == 1);
		}
		if (scenario == 18) {
			const auto& plan = preflight.stagedPlan;
			const auto& image = storage.drawImage;
			const uint8* surface = (const uint8*)image.resources[plan.surfaceHeap - 1].ownerCpu;
			const uint32* clearScene = (const uint32*)(surface + plan.attachmentDescriptorOffset);
			const uint32* drawScene = (const uint32*)(surface + plan.sceneDrawDescriptorOffset);
			const uint32* clearPresent = (const uint32*)(surface + plan.presentClearDescriptorOffset);
			const uint32* drawPresent = (const uint32*)(surface + plan.readbackDescriptorOffset);
			REQUIRE((clearScene[0] ^ drawScene[0]) == UINT32_C(0x10000000));
			REQUIRE((clearPresent[0] ^ drawPresent[0]) == UINT32_C(0x10000000));
			for (size_t i = 0; i < 4; ++i) {
				const auto& op = plan.operations[i];
				const uint32* table = (const uint32*)(surface + op.bindingTableOffset);
				REQUIRE(table[preflight.stagedTargets[i].BindingTableIndex()]
					== op.targetDescriptorOffset);
			}
			uint32* sceneDrawTable = (uint32*)((uint8*)surface
				+ plan.operations[1].bindingTableOffset);
			const size_t sceneDrawBti = preflight.stagedTargets[1].BindingTableIndex();
			const uint32 savedEntry = sceneDrawTable[sceneDrawBti];
			sceneDrawTable[sceneDrawBti] = plan.attachmentDescriptorOffset;
			REQUIRE(!IntelN100Gen12OwnerSnapshot::ValidateStagedTwoPassRelocations(image, plan,
				preflight.staged, preflight.stagedRevalidated, preflight.stagedTargets));
			sceneDrawTable[sceneDrawBti] = savedEntry;
			uint8* drawView = (uint8*)surface + plan.sceneDrawDescriptorOffset;
			drawView[3] ^= 0x10;
			REQUIRE(!IntelN100Gen12OwnerSnapshot::ValidateStagedTwoPassRelocations(image, plan,
				preflight.staged, preflight.stagedRevalidated, preflight.stagedTargets));
			drawView[3] ^= 0x10;
			REQUIRE(IntelN100Gen12OwnerSnapshot::ValidateStagedTwoPassRelocations(image, plan,
				preflight.staged, preflight.stagedRevalidated, preflight.stagedTargets));
			static IntelN100Gen12OwnerSnapshot::StagedDrawPlan corruptPlan;
			corruptPlan = plan;
			corruptPlan.sceneDrawDescriptorOffset =
				(uint32)image.resources[plan.surfaceHeap - 1].byteSize - 32;
			REQUIRE(!IntelN100Gen12OwnerSnapshot::ValidateStagedTwoPassRelocations(image,
				corruptPlan, preflight.staged, preflight.stagedRevalidated,
				preflight.stagedTargets));
			corruptPlan = plan;
			corruptPlan.presentClearDescriptorOffset =
				(uint32)image.resources[plan.surfaceHeap - 1].byteSize - 32;
			REQUIRE(!IntelN100Gen12OwnerSnapshot::ValidateStagedTwoPassRelocations(image,
				corruptPlan, preflight.staged, preflight.stagedRevalidated,
				preflight.stagedTargets));
		}
		if (scenario == 0 || scenario == 17 || scenario == 18) {
			CheckR8SyncBoundaryOwnerImage(preflight, storage);
			CheckFrozenStateRanges(session, storage, lease, ticket, selected, preflight, heapGpu, heap);
			if (scenario != 18)
				CheckSinglePassOutputs(session, preflight, lease, (uint32*)(heap + 0xc200));
			CheckCompletion(session, storage, lease, preflight, scene, present, sizeof(scene));
		} else {
			REQUIRE(sSourceChanged && sForbidClientReads);
			sForbidClientReads = false;
			const auto& plan = preflight.stagedPlan;
			const auto& image = storage.drawImage;
			const auto cleared = [&](size_t index) {
				const uint8* bytes = (const uint8*)image.resources[index - 1].ownerCpu;
				for (size_t j = 0; j < 262144; ++j)
					REQUIRE(bytes[j] == 0);
			};
			cleared(plan.attachment);
			cleared(plan.readback);
			REQUIRE(((const uint32*)image.resources[plan.operations[3].fragmentProgram - 1].ownerCpu)[0] == 0x00030031);
		}
	} else {
		REQUIRE(!built);
		if (scenario == 9) {
			REQUIRE(sSourceChanged);
			using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;
			ShaderPolicy::Analysis after = {};
			const auto& before = preflight.stagedFragments[3];
			REQUIRE(ShaderPolicy::Analyze(heap + 0xb000, before.programBytes, after)
				== ShaderPolicy::Success);
			REQUIRE(memcmp(&after, &before.analysis, sizeof(after)) == 0);
			REQUIRE(preflight.drawTrace.reason == IntelN100Gen12OwnerSnapshot::kInvalidProof);
			REQUIRE(vm.RootStateFor(lease) == Vm::RootLeaseAcquired);
			REQUIRE(vm.BindingCount() == bindingsBeforeBuild);
			REQUIRE(memory.pinCount - memory.unpinCount == pinsBeforeBuild);
		}
		if (scenario == 10) {
			REQUIRE(sPresentReadFailed && sSceneRead);
			REQUIRE(preflight.drawTrace.reason == IntelN100Gen12OwnerSnapshot::kInvalidProof);
			REQUIRE(preflight.stagedRevalidated.count == 0);
			IntelN100Gen12CompletionOutputs outputs = {};
			uint64 finalGpu = 0;
			size_t finalBytes = 0;
			void* finalCpu = NULL;
			REQUIRE(!RenderQueueCaptureCompletionOutputs(&session, &storage, lease, preflight,
				outputs, finalGpu, finalBytes, finalCpu));
			REQUIRE(outputs.count == 0 && finalGpu == 0 && finalBytes == 0 && finalCpu == NULL);
			REQUIRE(!bound && !storage.drawBound && storage.drawArea < B_OK);
			REQUIRE(vm.BindingCount() == bindingsBeforeBuild);
			REQUIRE(memory.pinCount - memory.unpinCount == pinsBeforeBuild);
			REQUIRE(vm.RootStateFor(lease) == Vm::RootLeaseAcquired);
			REQUIRE(arena.OutstandingCount() == 1 && arena.StateFor(ticket) == Arena::Staged);
			for (size_t i = 0; i < sizeof(scene); ++i)
				REQUIRE(scene[i] == 0x51 && present[i] == 0xa2);
		}
		REQUIRE(storage.drawImage.resourceCount == 0 && preflight.image.lifetimeToken == 0);
		if (scenario == 7) {
			REQUIRE(preflight.drawTrace.reason == IntelN100Gen12OwnerSnapshot::kRevalidationFailed);
			REQUIRE(preflight.stagedRevalidated.count == 4 && preflight.stagedRevalidated.twoPass);
			const size_t op = preflight.staged.SecondTriangleIndex();
			REQUIRE(preflight.stagedRevalidated.operations[op].vertexUrbEntryBytes + 64
				== preflight.staged.operations[op].vertexUrbEntryBytes);
			REQUIRE(vm.RootStateFor(lease) == Vm::RootLeaseAcquired && vm.RootLeaseCount() == 1);
			REQUIRE(arena.OutstandingCount() == 1 && arena.StateFor(ticket) == Arena::Staged);
			REQUIRE(storage.drawBound && storage.drawArea >= B_OK && !storage.ownerFaulted);
			REQUIRE(vm.BindingCount() > bindingsBeforeBuild);
			REQUIRE(storage.drawImage.cpuBase == NULL && preflight.image.cpuBase == NULL);
		}
		if (scenario == 3 || failedConstruction) {
			REQUIRE(bound && preflight.drawTrace.operation == INTEL_RENDER_DRAW_BUILD_IMAGE);
			const uint8* destination = (const uint8*)storage.drawAddress;
			for (size_t i = 0; i < storage.drawMappingBytes; ++i)
				REQUIRE(destination[i] == 0);
		} else {
			REQUIRE(!bound && !storage.drawBound && storage.drawArea < B_OK);
		}
		if (scenario == 4 || scenario == 5)
			REQUIRE(preflight.drawTrace.operation == INTEL_RENDER_DRAW_COMMAND_SNAPSHOT);
	}
	if (scenario == 5) {
		const void* replacement = NULL;
		size_t replacementBytes = 0;
		REQUIRE(arena.OutstandingCount() == 1 && arena.StateFor(ticket) == Arena::Staged);
		REQUIRE(arena.GetSnapshot(vm, lease, ticket, selected, &replacement, &replacementBytes));
		REQUIRE(replacementBytes == commandBytes
			&& memcmp(replacement, kN100Rm001R8TwoPassBatch, commandBytes) == 0);
		REQUIRE(vm.BindingCount() == bindingsBeforeBuild);
		REQUIRE(memory.pinCount - memory.unpinCount == pinsBeforeBuild);

		static RenderQueuePreflight replacementProof = {};
		const Arena::ChainEntry replacementEntry = {ticket, commandGpu, commandBytes};
		REQUIRE(arena.AnalyzeRenderStream(lease, &replacementEntry, 1,
			replacementProof.workspace, replacementProof.analysis, &report,
			Analyzer::RenderStageState::kBtpAlignment32Byte, scratchGpu,
			&replacementProof.staged, false, true) == Analyzer::Success);
		built = RenderQueuePrepareStagedImage(&session, &storage, lease, ticket,
			selected, replacementProof, bound);
		REQUIRE(built && bound && storage.drawBound);
		REQUIRE(storage.drawImage.lifetimeToken == lease);
		REQUIRE(replacementProof.stagedRevalidated.twoPass
			&& replacementProof.stagedRevalidated.count == 4);
	}
	if (bound && !built)
		REQUIRE(RenderQueueReleaseDrawImageLocked(&session, &storage, lease, false));
	if (scenario == 3 || failedConstruction) {
		REQUIRE(storage.drawArea < B_OK && storage.drawAddress == NULL && !storage.drawBound);
		REQUIRE(vm.BindingCount() == bindingsBeforeBuild);
		REQUIRE(memory.pinCount - memory.unpinCount == pinsBeforeBuild);
		REQUIRE(!storage.retireContextActive && !storage.ownerFaulted);
		for (size_t i = 0; i < sizeof(scene); ++i)
			REQUIRE(scene[i] == 0x51 && present[i] == 0xa2);
		REQUIRE(arena.StateFor(ticket) == Arena::Staged && vm.RootStateFor(lease) == Vm::RootLeaseAcquired);
	}
	REQUIRE(arena.Cancel(ticket));
	REQUIRE(vm.ReleaseRoot(lease, true));
	if (failedConstruction || failedCapture)
		REQUIRE(arena.OutstandingCount() == 0 && vm.RootLeaseCount() == 0);
	if (built)
		REQUIRE(RenderQueueReleaseDrawImageLocked(&session, &storage, 0, true));
	REQUIRE(arena.Uninitialize());
	for (uint64 i = 100; i <= 105; ++i)
		REQUIRE(vm.Unbind(i, false));
	REQUIRE(vm.Release());
	REQUIRE(memory.pinCount == memory.unpinCount);
	return 0;
}
}
