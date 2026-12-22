// SPDX-License-Identifier: MIT
// Native CPU-visible buffer objects plus a kernel-internal software VM binder.
// The software VM keeps its root private; hardware publication and execution
// remain separate, unimplemented gates.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <AutoDeleter.h>
#include <RenderDevice.h>
#include <RenderQueueModule.h>
#include <KernelExport.h>
#include <OS.h>
#include <smp.h>
#include "IntelN100ClientVm.h"
#include "render/RenderQueueStartup.h"
#include "IntelN100Gen12RenderStreamAnalyzer.h"
#include "IntelN100Gen12RenderTargetValidator.h"
#include "IntelN100Gen12SampledResourceResolver.h"
#include "IntelN100Gen12ShaderEffectPolicy.h"
#include "IntelN100Gen12TransferMip.h"
#include "IntelN100Gen12TransferRanges.h"
#include "IntelN100Gen12TransferVertices.h"
#include "IntelN100Gen12TransferPayload.h"
#include "IntelN100Gen12TransferState.h"
#include "IntelN100Gen12TransferImage.h"
#include "IntelN100Gen12TransferBatch.h"
#include "IntelN100Gen12ComputePlan.h"
#include "IntelN100Gen12TransferCompletion.h"
#include "IntelN100Gen12TransferBase.h"
#include "IntelN100Gen12TransferYf.h"
#include "IntelN100PpgttPageTableBudget.h"
#include "IntelN100PinnedVmBudget.h"
#include "IntelN100RenderQueue.h"
#include "IntelN100SubmissionArena.h"
#include "IntelN100Gen12OwnerSnapshot.h"
#include "IntelN100Gen12DepthAttachment.h"
#include "IntelN100ShaderDigest.h"
#include "IntelN100Gen12CompletionOutputs.h"
#include "render/RcsQueueImage.h"
#include "render/RcsOwnerTransaction.h"
#include "render/RcsPrivateQueueBootstrap.h"
#include "render/RenderQueueAuxiliaryLayout.h"
#include "render/RenderQueueFailureInfoRecord.h"

#include "native_page_bridge.h"

static const uint32 kRenderBufferMaxSessions = 128;
static const uint32 kRenderBufferMaxObjectsPerSession = 4096;
static const uint64 kRenderBufferMaxBytesPerSession = UINT64_C(4294967296);
static const size_t kRenderQueueIndexScratchBytes =
	IntelN100Gen12Geometry::kMaxIndexSnapshotBytes;

struct RenderBufferObject {
	RenderBufferObject* next;
	uint64 handle;
	size_t logicalSize;
	size_t allocationSize;
	area_id backingArea;
	void* backingAddress;
	area_id mappingArea;
	void* mappingAddress;
	char mappingName[B_OS_NAME_LENGTH];
};

struct RenderQueueInstance {
	IntelN100RenderQueue queue;
};

struct RenderQueueShaderEvidence {
	IntelN100Gen12ShaderEffectPolicy::Stage stage;
	uint64 gpuAddress;
	size_t programBytes;
	IntelN100Gen12ShaderEffectPolicy::Analysis analysis;
};

using RenderQueueTransferCompletion = IntelN100Gen12TransferCompletion<
	IntelN100Gen12RenderStreamAnalyzer::kMaxTransfers,
	IntelN100Gen12RenderStreamAnalyzer::kMaxTransfers>;

struct RenderQueueStorage {
	RenderQueueStorage()
		: handles(), instances(), instanceCount(0), closing(false), arena(NULL),
	  commandArea(-1), commandAddress(NULL), commandHandle(0),
	  commandGpuAddress(0), indexScratchArea(-1), indexScratchAddress(NULL),
	  indexScratchCapacity(0), indexScratchHandle(0), indexScratchGpuAddress(0),
	  arenaInitialized(false), shaderEvidenceCount(0),
	  rm006ShaderEvidenceLogged(false),
	  renderTargetMetadataCount(0),
	  renderTargetMetadataLease(0), drawArea(-1), drawAddress(NULL),
	  drawGpu(0), drawBytes(0), drawMappingBytes(0), drawSegmentCount(0),
	  drawBound(false), auxiliaryArea(-1), auxiliaryAddress(NULL),
	  auxiliaryGpu(0), auxiliaryBound(false), ownerFaulted(false), rcsFaulted(false),
	  retireContextActive(false)
	{
	}

	IntelN100RenderQueueHandleTable handles;
	RenderQueueInstance* instances[IntelN100RenderQueueHandleTable::kMaxQueues];
	uint32 instanceCount;
	bool closing;
	IntelN100SubmissionArena* arena;
	area_id commandArea;
	void* commandAddress;
	uint64 commandHandle;
	uint64 commandGpuAddress;
	area_id indexScratchArea;
	void* indexScratchAddress;
	size_t indexScratchCapacity;
	uint64 indexScratchHandle;
	uint64 indexScratchGpuAddress;
	bool arenaInitialized;
	RenderQueueShaderEvidence shaderEvidence[4];
	uint32 shaderEvidenceCount;
	// At most one accepted RM006 shader map per owner session is emitted.
	bool rm006ShaderEvidenceLogged;
	uint64 observedFrameQueue = 0;
	// Preflight-only records retained for inspection. The lease expires when
	// RenderPrivateQueueSubmit returns; these records cannot authorize later use.
	IntelN100Gen12RenderTargetValidator::Metadata renderTargetMetadata[3];
	uint32 renderTargetMetadataCount;
	uint64 renderTargetMetadataLease;
	area_id drawArea;
	uint64 frameCharge = 0;
	bool loggedMeshLayout = false;
	bool loggedLargeMesh = false;
	void* drawAddress;
	uint64 drawGpu;
	size_t drawBytes;
	size_t drawMappingBytes;
	IntelN100Gen12OwnerSnapshot::OwnerImage drawImage;
	ObjectDeleter<RenderQueueTransferCompletion> transfer;
	IntelN100ClientVm::OwnerImageSegment drawSegments[
		IntelN100ClientVm::kMaximumOwnerImageSegments];
	uint32 drawSegmentCount;
	bool drawBound;
	area_id auxiliaryArea;
	void* auxiliaryAddress;
	uint64 auxiliaryGpu;
	IntelN100ClientVm::OwnerImageSegment auxiliarySegments[2];
	bool auxiliaryBound;
	bool ownerFaulted;
	// Set only for failures that retain state because RCS publication or
	// retirement is ambiguous. Reset recovery must not clear unrelated mapping
	// rollback faults.
	bool rcsFaulted;
	// After a successful pair the owner retire context is active. Keep its PPGTT
	// mappings and session VM alive until a later trusted switch-away/reset proof.
	bool retireContextActive;
	uint8 shaderSnapshot[
		IntelN100Gen12ShaderEffectPolicy::kMaxProgramBytes];
};


static void
RenderQueueClearPreflightEvidence(RenderQueueStorage* storage)
{
	if (storage == NULL)
		return;
	for (size_t i = 0; i < sizeof(storage->shaderEvidence)
			/ sizeof(storage->shaderEvidence[0]); ++i) {
		storage->shaderEvidence[i] = {};
	}
	storage->shaderEvidenceCount = 0;
	for (size_t i = 0; i < sizeof(storage->renderTargetMetadata)
			/ sizeof(storage->renderTargetMetadata[0]); ++i) {
		storage->renderTargetMetadata[i] =
			IntelN100Gen12RenderTargetValidator::Metadata();
	}
	storage->renderTargetMetadataCount = 0;
	storage->renderTargetMetadataLease = 0;
}

struct RenderBufferSession {
	RenderBufferSession* next;
	uint64 id;
	team_id owner;
	uint64 allocatedBytes;
	uint32 objectCount;
	uint64 vmPinnedBytes;
	uint64 vmTablePages;
	// Diagnostic identity for the latest submission admitted to this session.
	// These fields are evidence only; they do not authorize queue operations.
	uint64 lastQueueHandle;
	uint64 lastQueueSequence;
	struct LifecycleReceipt {
		uint64 queue;
		uint64 transaction;
		uint64 rootLease;
		uint64 ticket;
		uint64 submitTimeUs;
		uint64 completeTimeUs;
		uint64 rootReleaseTimeUs;
		uint64 retireTimeUs;
		uint64 ticketReleaseTimeUs;
		uint32 submissionSequence;
		uint32 cookie;
		uint32 cookieComplement;
		uint32 cookieSequence;
		bool valid;
	} lifecycleReceipt;
	bool closing;
	bool vmUsedByDevice;
	bool vmUsedBeforeReset;
	RenderBufferObject* objects;
	IntelN100ClientVm* vm;
	RenderQueueStorage* queues;
};


struct RenderQueueTargetValidationContext {
	RenderBufferSession* session;
	uint64 lease;
};

struct RenderQueueRawReadContext {
	RenderBufferSession* session;
	RenderQueueStorage* storage;
	uint64 lease;
	uint64 ticket;
	IntelN100ClientVm::ClientRange selection;
	const void* frozenCommand;
	size_t frozenCommandBytes;
};

using RenderQueueDepthAttachment = IntelN100Gen12DepthAttachment;

static bool
RenderQueueIsLightingScene(const IntelN100Gen12RenderStreamAnalyzer::StagedDrawAnalysis& staged)
{
	return staged.twoPass && staged.sceneDepthClear && staged.additionalSceneDraws == 2
		&& staged.count == 7 && staged.ExpectedCount() == 7 && !staged.twoPassReadback
		&& !staged.dualColorTargets && !staged.pairedReadback;
}


static bool
RenderQueueSameClientRange(const IntelN100ClientVm::ClientRange& left,
	const IntelN100ClientVm::ClientRange& right)
{
	return left.handle == right.handle
		&& left.allocationBase == right.allocationBase
		&& left.allocationBytes == right.allocationBytes
		&& left.requestedAddress == right.requestedAddress
		&& left.requestedBytes == right.requestedBytes
		&& left.offset == right.offset;
}

static bool
RenderQueueResolveDepthRange(void* context, uint64 gpuAddress, size_t byteCount,
	IntelN100Gen12RenderTargetValidator::OwnerRange& ownerRange)
{
	ownerRange = {};
	const auto* raw = (const RenderQueueRawReadContext*)context;
	if (raw == NULL || raw->session == NULL || raw->session->vm == NULL
		|| raw->storage == NULL || raw->storage->arena == NULL
		|| raw->lease == 0 || raw->ticket == 0 || byteCount == 0
		|| raw->storage->arena->StateFor(raw->ticket)
			!= IntelN100SubmissionArena::Staged
		|| !raw->session->vm->RootLeaseAllowsAccess(raw->lease))
		return false;
	const void* frozen = NULL;
	size_t frozenBytes = 0;
	if (!raw->storage->arena->GetSnapshot(*raw->session->vm, raw->lease,
			raw->ticket, raw->selection, &frozen, &frozenBytes)
		|| frozen != raw->frozenCommand || frozenBytes != raw->frozenCommandBytes)
		return false;
	IntelN100ClientVm::ClientRange range = {};
	if (!raw->session->vm->ResolveClientRangeForSnapshot(raw->lease,
			gpuAddress, byteCount, true, range)
		|| !raw->session->vm->RootLeaseAllowsAccess(raw->lease)
		|| raw->storage->arena->StateFor(raw->ticket)
			!= IntelN100SubmissionArena::Staged)
		return false;
	IntelN100ClientVm::ClientRange independentlyResolved = {};
	if (!raw->session->vm->ResolveClientRangeForSnapshot(raw->lease,
			gpuAddress, byteCount, true, independentlyResolved)
		|| !RenderQueueSameClientRange(range, independentlyResolved))
		return false;
	const void* verified = NULL;
	size_t verifiedBytes = 0;
	if (!raw->storage->arena->GetSnapshot(*raw->session->vm, raw->lease,
			raw->ticket, raw->selection, &verified, &verifiedBytes)
		|| verified != frozen || verifiedBytes != frozenBytes)
		return false;
	ownerRange.handle = range.handle;
	ownerRange.clientOwned = true;
	ownerRange.allocationBase = range.allocationBase;
	ownerRange.allocationBytes = range.allocationBytes;
	ownerRange.requestedAddress = range.requestedAddress;
	ownerRange.requestedBytes = range.requestedBytes;
	ownerRange.offset = range.offset;
	return true;
}

static bool RenderQueueStageDepthPixels(void* context,
	const RenderQueueDepthAttachment::Attachment& attachment,
	const IntelN100Gen12OwnerSnapshot::ResourceRange& resource);

static bool
RenderQueueCopyRawReadRange(void* context, uint64 gpuAddress, size_t byteCount,
	void* destination,
	IntelN100Gen12RawBufferReadResolver::OwnerRange& ownerRange)
{
	ownerRange = {};
	const auto* raw = (const RenderQueueRawReadContext*)context;
	if (raw == NULL || raw->session == NULL || raw->session->vm == NULL
		|| raw->storage == NULL || raw->storage->arena == NULL
		|| raw->lease == 0 || raw->ticket == 0 || destination == NULL
		|| byteCount == 0
		|| raw->storage->arena->StateFor(raw->ticket)
			!= IntelN100SubmissionArena::Staged
		|| !raw->session->vm->RootLeaseAllowsAccess(raw->lease))
		return false;
	const void* frozen = NULL;
	size_t frozenBytes = 0;
	if (!raw->storage->arena->GetSnapshot(*raw->session->vm, raw->lease,
			raw->ticket, raw->selection, &frozen, &frozenBytes)
		|| frozen != raw->frozenCommand || frozenBytes != raw->frozenCommandBytes)
		return false;
	IntelN100ClientVm::ClientRange range = {};
	if (!raw->session->vm->CopyClientRangeForSnapshot(raw->lease, gpuAddress,
			byteCount, destination, range)
		|| !raw->session->vm->RootLeaseAllowsAccess(raw->lease)
		|| raw->storage->arena->StateFor(raw->ticket)
			!= IntelN100SubmissionArena::Staged)
		return false;
	IntelN100ClientVm::ClientRange independentlyResolved = {};
	if (!raw->session->vm->ResolveClientRangeForSnapshot(raw->lease,
			gpuAddress, byteCount, false, independentlyResolved)
		|| !RenderQueueSameClientRange(range, independentlyResolved))
		return false;
	const void* verified = NULL;
	size_t verifiedBytes = 0;
	if (!raw->storage->arena->GetSnapshot(*raw->session->vm, raw->lease,
			raw->ticket, raw->selection, &verified, &verifiedBytes)
		|| verified != frozen || verifiedBytes != frozenBytes)
		return false;
	ownerRange.handle = range.handle;
	ownerRange.clientOwned = true;
	ownerRange.allocationBase = range.allocationBase;
	ownerRange.allocationBytes = range.allocationBytes;
	ownerRange.requestedAddress = range.requestedAddress;
	ownerRange.requestedBytes = range.requestedBytes;
	ownerRange.offset = range.offset;
	return true;
}

struct RenderQueueDrawPreflightTrace {
	uint32 operation;
	status_t status;
	int32 reason;
	uint32 kind;
	uint64 operand;
	uint32 diagnostic;
};

struct RenderQueueStagedSample {
	size_t operationIndex;
	uint64 lease;
	uint64 ticket;
	IntelN100Gen12SampledResourceResolver::StageInput input;
	IntelN100Gen12SampledResourceResolver::Output output;
	IntelN100Gen12SampledResourceResolver::SampledPair pair;
	IntelN100Gen12SampledResourceResolver::RangeRecord records[5];
	uint8 bytes[100];
};

struct RenderQueueStagedRawRead {
	IntelN100Gen12RawBufferReadResolver::StageInput input;
	IntelN100Gen12RawBufferReadResolver::Output output;
	uint8 bytes[IntelN100Gen12RawBufferReadResolver::kStagingBytes];
	IntelN100Gen12OwnerSnapshot::RawBufferReadView view;
	bool valid;
};

static const size_t kRenderQueueMaxStagedOperations =
	IntelN100Gen12RenderStreamAnalyzer::StagedDrawAnalysis::kMaxOperationCount;

// A submission owns this private storage between shader validation and the
// synchronous image build. None of its bytes are mapped in the client VM.
struct RenderQueueTwoPassSources {
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
	using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;
	static const size_t kMaxEntries = Snapshot::kMaxResources + 1
		+ kRenderQueueMaxStagedOperations
			* (Snapshot::DrawDynamicPolicy::kCount + 2 * Analyzer::PushConstantPolicy::kSlotCount);
	struct Entry {
		uint64 address;
		size_t bytes;
		size_t offset;
	};
	struct ShaderBytes {
		uint8 vertex[ShaderPolicy::kMaxProgramBytes];
		uint8 fragment[ShaderPolicy::kMaxProgramBytes];
	};
	ShaderBytes shaders[kRenderQueueMaxStagedOperations];
	Entry entries[kMaxEntries];
	IntelN100SubmissionArena* arena = NULL;
	IntelN100ClientVm* vm = NULL;
	IntelN100ClientVm::ClientRange selection = {};
	uint64 lease = 0;
	uint64 ticket = 0;
	uint64 pairedSourceGpu[2] = {};
	size_t pairedSourceBytes[2] = {};
	size_t pairedOperationIndex[2] = {SIZE_MAX, SIZE_MAX};
	uint64 pairedLease[2] = {};
	uint64 pairedTicket[2] = {};
	bool pairedReadback = false;
	uint8* bytes = NULL;
	size_t capacity = 0;
	size_t used = 0;
	size_t count = 0;
	bool sealed = false;

	RenderQueueTwoPassSources() = default;
	RenderQueueTwoPassSources(const RenderQueueTwoPassSources&) = delete;
	RenderQueueTwoPassSources& operator=(const RenderQueueTwoPassSources&) = delete;

	static void Scrub(void* data, size_t length)
	{
		memset(data, 0, length);
		// Preserve the erase before the kernel allocator reclaims the memory.
		asm volatile("" : : "r"(data) : "memory");
	}

	~RenderQueueTwoPassSources()
	{
		if (bytes != NULL) {
			Scrub(bytes, used);
			free(bytes);
		}
		Scrub(shaders, sizeof(shaders));
	}

	const Entry* Find(uint64 address, size_t length) const
	{
		for (size_t i = 0; i < count; ++i) {
			if (entries[i].address == address && entries[i].bytes == length)
				return &entries[i];
		}
		return NULL;
	}

	bool Add(uint64 address, size_t length)
	{
		if (sealed || bytes != NULL || length == 0 || address >= Snapshot::kGpuAddressLimitExclusive
			|| length > Snapshot::kGpuAddressLimitExclusive - address)
			return false;
		if (Find(address, length) != NULL)
			return true;
		for (size_t i = 0; i < count; ++i) {
			const Entry& other = entries[i];
			if (address < other.address + other.bytes && other.address < address + length)
				return false;
		}
		if (count == kMaxEntries || used > capacity || length > capacity - used)
			return false;
		entries[count++] = {address, length, used};
		used += length;
		return true;
	}

	bool Matches(const Snapshot::ShaderSpan& shader, const uint8* preflightBytes) const
	{
		const Entry* span = Find(shader.gpuAddress, shader.byteSize);
		return span != NULL && span->bytes <= ShaderPolicy::kMaxProgramBytes
			&& memcmp(bytes + span->offset, preflightBytes, span->bytes) == 0;
	}
};

struct RenderQueuePreflight {
	RenderQueueDrawPreflightTrace drawTrace;
	IntelN100Gen12RenderStreamAnalyzer::Workspace workspace;
	IntelN100Gen12RenderStreamAnalyzer::Analysis analysis;
	IntelN100Gen12RenderStreamAnalyzer::Analysis revalidated;
	IntelN100Gen12RenderStreamAnalyzer::StagedDrawAnalysis staged;
	IntelN100Gen12RenderStreamAnalyzer::StagedDrawAnalysis stagedRevalidated;
	IntelN100Gen12OwnerSnapshot::DrawPlan drawPlan;
	IntelN100Gen12OwnerSnapshot::StagedDrawPlan stagedPlan;
	IntelN100Gen12OwnerSnapshot::StagedDrawPlan stagedPlanRecheck;
	IntelN100Gen12OwnerSnapshot::PairedReadbackPlan pairedReadbackPlan;
	IntelN100Gen12OwnerSnapshot::PairedReadbackPlan pairedReadbackPlanRecheck;
	IntelN100Gen12DepthAttachment::Sequence depth;
	IntelN100Gen12RenderTargetValidator::Metadata stagedTargets[kRenderQueueMaxStagedOperations];
	IntelN100Gen12RenderTargetValidator::Metadata secondarySceneTarget;
	RenderQueueShaderEvidence stagedFragments[kRenderQueueMaxStagedOperations];
	RenderQueueShaderEvidence stagedVertices[kRenderQueueMaxStagedOperations];
	RenderQueueStagedSample firstSample;
	RenderQueueStagedSample textureSample;
	RenderQueueStagedRawRead rawReads[kRenderQueueMaxStagedOperations];
	IntelN100Gen12OwnerSnapshot::RawBufferReadView stagedRawViews[
		kRenderQueueMaxStagedOperations];
	bool depthSequenceValid;
	IntelN100Gen12OwnerSnapshot::SampledSnapshot sampledRecheck;
	IntelN100Gen12OwnerSnapshot::OwnerImage image;
	IntelN100Gen12SampledResourceResolver::StageInput sampledInput;
	bool sampledInputValid;
	IntelN100Gen12SampledResourceResolver::Output sampledOutput;
	IntelN100Gen12SampledResourceResolver::SampledPair sampledPairs[
		IntelN100Gen12SampledResourceResolver::kMaxSampledPairs];
	IntelN100Gen12SampledResourceResolver::RangeRecord sampledRecords[
		IntelN100Gen12SampledResourceResolver::kMaxRangeRecords];
	uint8 sampledStaging[
		IntelN100Gen12SampledResourceResolver::kMaxSampledPairs *
			(sizeof(uint32) +
				IntelN100Gen12SampledResourceResolver::SurfacePolicy::
					kRenderSurfaceStateBytes +
				IntelN100Gen12SampledResourceResolver::SamplerPolicy::
					kSamplerStateBytes +
				IntelN100Gen12SampledResourceResolver::SamplerPolicy::
					kBorderColorStateBytes)];

	bool UsesPushConstants() const
	{
		if (stagedRevalidated.count == 0) {
			return revalidated.drawState.pushConstants[0].valid
				|| revalidated.drawState.pushConstants[1].valid;
		}
		for (size_t i = 0; i < stagedRevalidated.count; ++i) {
			const auto& draw = stagedRevalidated.operations[i];
			if (draw.pushConstants[0].valid || draw.pushConstants[1].valid)
				return true;
		}
		return false;
	}
};


static bool
RenderQueueCopyTargetState(void* context, uint64 gpuAddress, size_t byteCount,
	void* destination,
	IntelN100Gen12RenderTargetValidator::OwnerRange& ownerRange)
{
	ownerRange = {};
	RenderQueueTargetValidationContext* validation =
		(RenderQueueTargetValidationContext*)context;
	if (validation == NULL || validation->session == NULL
		|| validation->session->vm == NULL || validation->lease == 0
		|| destination == NULL)
		return false;

	IntelN100ClientVm::ClientRange range = {};
	if (!validation->session->vm->CopyClientRangeForSnapshot(validation->lease,
			gpuAddress, byteCount, destination, range))
		return false;
	ownerRange.handle = range.handle;
	ownerRange.clientOwned = true;
	ownerRange.allocationBase = range.allocationBase;
	ownerRange.allocationBytes = range.allocationBytes;
	ownerRange.requestedAddress = range.requestedAddress;
	ownerRange.requestedBytes = range.requestedBytes;
	ownerRange.offset = range.offset;
	return true;
}


static bool
RenderQueueResolveWritableTarget(void* context, uint64 gpuAddress,
	size_t byteCount,
	IntelN100Gen12RenderTargetValidator::OwnerRange& ownerRange)
{
	ownerRange = {};
	RenderQueueTargetValidationContext* validation =
		(RenderQueueTargetValidationContext*)context;
	if (validation == NULL || validation->session == NULL
		|| validation->session->vm == NULL || validation->lease == 0)
		return false;

	IntelN100ClientVm::ClientRange range = {};
	if (!validation->session->vm->ResolveClientRangeForSnapshot(
			validation->lease, gpuAddress, byteCount, true, range))
		return false;
	ownerRange.handle = range.handle;
	ownerRange.clientOwned = true;
	ownerRange.allocationBase = range.allocationBase;
	ownerRange.allocationBytes = range.allocationBytes;
	ownerRange.requestedAddress = range.requestedAddress;
	ownerRange.requestedBytes = range.requestedBytes;
	ownerRange.offset = range.offset;
	return true;
}


static void
RenderQueueConvertOwnerRange(
	const IntelN100ClientVm::ClientRange& source,
	IntelN100Gen12SampledResourceResolver::OwnerRange& destination)
{
	destination.handle = source.handle;
	destination.clientOwned = true;
	destination.allocationBase = source.allocationBase;
	destination.allocationBytes = source.allocationBytes;
	destination.requestedAddress = source.requestedAddress;
	destination.requestedBytes = source.requestedBytes;
	destination.offset = source.offset;
}


static bool
RenderQueueCopySampledState(void* context, uint64 gpuAddress,
	size_t byteCount, void* destination,
	IntelN100Gen12SampledResourceResolver::OwnerRange& ownerRange)
{
	ownerRange = {};
	RenderQueueTargetValidationContext* validation =
		(RenderQueueTargetValidationContext*)context;
	if (validation == NULL || validation->session == NULL
		|| validation->session->vm == NULL || validation->lease == 0
		|| destination == NULL)
		return false;

	IntelN100ClientVm::ClientRange range = {};
	if (!validation->session->vm->CopyClientRangeForSnapshot(validation->lease,
			gpuAddress, byteCount, destination, range))
		return false;
	RenderQueueConvertOwnerRange(range, ownerRange);
	return true;
}


static bool
RenderQueueResolveSampledRead(void* context, uint64 gpuAddress,
	size_t byteCount,
	IntelN100Gen12SampledResourceResolver::OwnerRange& ownerRange)
{
	ownerRange = {};
	RenderQueueTargetValidationContext* validation =
		(RenderQueueTargetValidationContext*)context;
	if (validation == NULL || validation->session == NULL
		|| validation->session->vm == NULL || validation->lease == 0)
		return false;

	IntelN100ClientVm::ClientRange range = {};
	if (!validation->session->vm->ResolveClientRangeForSnapshot(
			validation->lease, gpuAddress, byteCount, false, range))
		return false;
	RenderQueueConvertOwnerRange(range, ownerRange);
	return true;
}

static RenderBufferSession* sRenderBufferSessions;
static uint32 sRenderBufferSessionCount;
static uint64 sRenderBufferNextSession = 1;
static uint64 sRenderBufferNextHandle = 1;
static uint64 sRenderQueueNextHandle = 1;
static uint32 sRenderQueueSubmissionSequence = 1;
static uint64 sRenderVmPinnedBytes;

static uint64
RenderBufferPhysicalBytes()
{
	system_info info = {};
	if (get_system_info(&info) != B_OK
		|| info.max_pages > UINT64_MAX / B_PAGE_SIZE)
		return 0;
	return info.max_pages * B_PAGE_SIZE;
}

// Updated by table-page allocation/free callbacks while sBufferLock is held.
static uint64 sRenderVmTablePages;
static NativeGpu::RcsOwnerTransaction sRenderQueueTransaction;
static bool sRenderQueueTransactionConstructed;
static bool sRenderQueueSafeAbortReady;
static uint32 sRenderQueuePriorActiveTag;
static RenderBufferSession* sRenderQueuePriorSession;
static RenderQueueStorage* sRenderQueuePriorStorage;

static status_t RenderBufferEnsureVmLocked(RenderBufferSession* session);
static status_t RenderQueueEnsureArenaLocked(RenderBufferSession* session,
	RenderQueueStorage* storage, size_t commandBytes);
static bool RenderQueueReleaseCommandArenaLocked(RenderBufferSession* session,
	RenderQueueStorage* storage, uint64 lease = 0);

#include "render/RenderQueueDrawRelease.inc"


static status_t
RenderQueueEnsureAuxiliaryLocked(RenderQueueStorage* storage)
{
	if (storage == NULL || storage->ownerFaulted)
		return B_BAD_VALUE;
	if (storage->auxiliaryAddress != NULL)
		return storage->auxiliaryArea >= B_OK ? B_OK : B_BAD_DATA;
	void* address = NULL;
	status_t status = renku_vm_page_store_create(
		IntelN100RenderQueueAuxiliaryLayout::MappingBytes(), &address);
	if (status < B_OK)
		return status;
	if (address == NULL) {
		delete_area(status);
		return B_BAD_DATA;
	}
	storage->auxiliaryArea = status;
	storage->auxiliaryAddress = address;
	return B_OK;
}


static bool
RenderQueueBindAuxiliaryForLease(RenderBufferSession* session,
	RenderQueueStorage* storage, uint64 lease,
	IntelN100ClientVm::OwnerImageBindResult* _bindResult = NULL)
{
	if (_bindResult != NULL)
		*_bindResult = IntelN100ClientVm::OwnerImageBindInvalid;
	if (session == NULL || session->vm == NULL || storage == NULL
		|| lease == 0 || storage->auxiliaryAddress == NULL
		|| sRenderBufferNextHandle == 0
		|| sRenderBufferNextHandle > UINT64_MAX - 2)
		return false;
	if (storage->auxiliaryBound) {
		const bool matches =
			IntelN100RenderQueueAuxiliaryLayout::ImageMatchesForLease(
				*session->vm, storage->auxiliaryAddress,
				storage->auxiliaryGpu, storage->auxiliarySegments, 2);
		if (matches && _bindResult != NULL)
			*_bindResult = IntelN100ClientVm::OwnerImageBindSuccess;
		return matches;
	}
	storage->auxiliarySegments[0] = {sRenderBufferNextHandle++, 0,
		NativeGpu::RcsRetireBatch::kByteCount,
		IntelN100RenderQueueAuxiliaryLayout::kPageBytes,
		false, true, storage->auxiliaryAddress, 0, false};
	storage->auxiliarySegments[1] = {sRenderBufferNextHandle++,
		IntelN100RenderQueueAuxiliaryLayout::kCookieOffset,
		NativeGpu::RcsRetireBatch::kStoreCount * sizeof(uint32),
		IntelN100RenderQueueAuxiliaryLayout::kPageBytes,
		true, false, (uint8*)storage->auxiliaryAddress
			+ IntelN100RenderQueueAuxiliaryLayout::kCookieOffset, 0, false};
	const IntelN100ClientVm::OwnerImageBindResult result =
		IntelN100RenderQueueAuxiliaryLayout::BindForLease(*session->vm,
			lease, storage->auxiliaryAddress, storage->auxiliarySegments, 2, 3,
			storage->auxiliaryGpu);
	if (result == IntelN100ClientVm::OwnerImageBindSuccess) {
		storage->auxiliaryBound = true;
		if (_bindResult != NULL)
			*_bindResult = result;
		return true;
	}
	if (_bindResult != NULL)
		*_bindResult = result;
	if (result == IntelN100ClientVm::OwnerImageBindFailedRolledBack) {
		storage->auxiliarySegments[0] = {};
		storage->auxiliarySegments[1] = {};
		storage->auxiliaryGpu = 0;
	} else if (result == IntelN100ClientVm::OwnerImageBindRollbackFailedRetained) {
		storage->ownerFaulted = true;
	}
	return false;
}


template<typename Plan>
static bool
RenderQueueBindOwnerImageForLease(RenderBufferSession* session,
	RenderQueueStorage* storage, uint64 lease, const Plan& plan,
	bool tiledSources, IntelN100Gen12OwnerSnapshot::ResourceKind targetKind)
{
	if (session == NULL || session->vm == NULL || storage == NULL
		|| lease == 0 || storage->drawArea >= B_OK || plan.spanCount == 0
		|| plan.spanCount > IntelN100ClientVm::kMaximumOwnerImageSegments
		|| plan.imageMappingBytes == 0 || plan.imageBytes == 0
		|| plan.targetGpuAlignment == 0
		|| (plan.targetGpuAlignment & (plan.targetGpuAlignment - 1)) != 0
		|| sRenderBufferNextHandle == 0
		|| plan.spanCount > UINT64_MAX - sRenderBufferNextHandle)
		return false;
	size_t targetOffset = plan.imageMappingBytes;
	size_t tiledSourceOffset = plan.imageMappingBytes;
	bool targetFound = false;
	for (size_t i = 0; i < plan.spanCount; ++i) {
		const IntelN100Gen12OwnerSnapshot::PlannedSpan& span = plan.spans[i];
		if (tiledSources && span.kind == IntelN100Gen12OwnerSnapshot::kSampledImage) {
			if (span.gpuWrites)
				return false;
			if (tiledSourceOffset == plan.imageMappingBytes)
				tiledSourceOffset = span.imageOffset;
		}
		if (span.kind != targetKind)
			continue;
		// The VM aligns base + targetOffset. Other targets must have
		// the same residue so that one base can satisfy all of them.
		if (!targetFound) {
			targetOffset = span.imageOffset;
			targetFound = true;
		} else if (span.imageOffset % plan.targetGpuAlignment
				!= targetOffset % plan.targetGpuAlignment)
			return false;
	}
	if (targetOffset >= plan.imageMappingBytes || !targetFound)
	{
		return false;
	}
	if (tiledSources && (tiledSourceOffset >= plan.imageMappingBytes
			|| plan.targetGpuAlignment > 4096)) {
		return false;
	}
	const size_t alignedOffset = tiledSources ? tiledSourceOffset : targetOffset;
	const size_t gpuAlignment = tiledSources
		? IntelN100Gen12Y64KRgba8RenderTarget::kBaseAlignment
		: (plan.targetGpuAlignment > 4096 ? plan.targetGpuAlignment : 4096);
	void* address = NULL;
	status_t area = renku_vm_page_store_create(
		plan.imageMappingBytes, &address);
	if (area < B_OK)
		return false;
	storage->drawArea = area;
	storage->drawAddress = address;
	if (address == NULL) {
		if (delete_area(area) != B_OK)
			storage->ownerFaulted = true;
		else
			storage->drawArea = -1;
		return false;
	}
	storage->drawBytes = plan.imageBytes;
	storage->drawMappingBytes = plan.imageMappingBytes;
	storage->drawSegmentCount = plan.spanCount;
	for (uint32 i = 0; i < storage->drawSegmentCount; ++i) {
		const IntelN100Gen12OwnerSnapshot::PlannedSpan& span = plan.spans[i];
		storage->drawSegments[i] = {sRenderBufferNextHandle++, span.imageOffset,
			span.logicalBytes, span.mappingBytes, span.gpuWrites, i == 0,
			(uint8*)address + span.imageOffset, 0, false};
	}
	const IntelN100ClientVm::OwnerImageBindResult result =
		session->vm->BindKernelOwnedImageForLease(lease, address,
			plan.imageBytes, plan.imageMappingBytes, storage->drawSegments,
			storage->drawSegmentCount, 3, storage->drawGpu, gpuAlignment, alignedOffset);
	if (result == IntelN100ClientVm::OwnerImageBindSuccess) {
		storage->drawBound = true;
		return true;
	}
	if (result == IntelN100ClientVm::OwnerImageBindRollbackFailedRetained) {
		storage->ownerFaulted = true;
		return false;
	}
	for (uint32 i = 0; i < storage->drawSegmentCount; ++i)
		storage->drawSegments[i] = {};
	storage->drawSegmentCount = 0;
	storage->drawGpu = 0;
	if (delete_area(storage->drawArea) != B_OK) {
		storage->ownerFaulted = true;
		return false;
	}
	storage->drawArea = -1;
	storage->drawAddress = NULL;
	storage->drawBytes = 0;
	storage->drawMappingBytes = 0;
	return false;
}

template<typename Plan>
static bool
RenderQueueBindDrawImageForLease(RenderBufferSession* session,
	RenderQueueStorage* storage, uint64 lease, const Plan& plan)
{
	return RenderQueueBindOwnerImageForLease(session, storage, lease, plan,
		plan.sampled.tiledReadback, IntelN100Gen12OwnerSnapshot::kRenderTarget);
}

static bool
RenderQueueBindPairedReadbackImageForLease(RenderBufferSession* session,
	RenderQueueStorage* storage, uint64 lease,
	const IntelN100Gen12OwnerSnapshot::PairedReadbackPlan& plan)
{
	return RenderQueueBindOwnerImageForLease(session, storage, lease, plan, true,
		IntelN100Gen12OwnerSnapshot::kReadbackBuffer);
}


static bool
RenderQueueBindSetupImageForLease(RenderBufferSession* session,
	RenderQueueStorage* storage, uint64 lease,
	const IntelN100Gen12OwnerSnapshot::SetupPlan& plan,
	status_t* _operationStatus, int32* _operationResult,
	uint32* _resultKind, status_t* _cleanupStatus)
{
	if (_operationStatus != NULL)
		*_operationStatus = B_OK;
	if (_operationResult != NULL)
		*_operationResult = 0;
	if (_resultKind != NULL)
		*_resultKind = INTEL_RENDER_QUEUE_FAILURE_RESULT_NONE;
	if (_cleanupStatus != NULL)
		*_cleanupStatus = B_OK;
	if (session == NULL || session->vm == NULL || storage == NULL || lease == 0
		|| storage->drawArea >= B_OK || !plan.valid
		|| plan.commandMappingBytes == 0 || plan.commandBytes == 0
		|| sRenderBufferNextHandle == 0) {
		if (_operationStatus != NULL)
			*_operationStatus = B_BAD_VALUE;
		if (_resultKind != NULL)
			*_resultKind = INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS;
		return false;
	}
	void* address = NULL;
	status_t area = renku_vm_page_store_create(
		plan.imageMappingBytes, &address);
	if (area < B_OK || address == NULL) {
		if (area >= B_OK) {
			const status_t cleanupStatus = delete_area(area);
			if (cleanupStatus != B_OK) {
				if (_cleanupStatus != NULL)
					*_cleanupStatus = cleanupStatus;
				// Keep the area identity and fault this storage so a failed
				// cleanup cannot become an untracked allocation.
				storage->drawArea = area;
				storage->ownerFaulted = true;
			}
		}
		if (_operationStatus != NULL)
			*_operationStatus = area < B_OK ? area : B_BAD_DATA;
		if (_resultKind != NULL)
			*_resultKind = INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS;
		return false;
	}
	storage->drawArea = area;
	storage->drawAddress = address;
	storage->drawBytes = plan.commandBytes;
	storage->drawMappingBytes = plan.imageMappingBytes;
	storage->drawSegmentCount = 1;
	storage->drawSegments[0] = {sRenderBufferNextHandle++, 0,
		plan.commandBytes, plan.commandMappingBytes, false, true,
		(uint8*)address, 0, false};
	const IntelN100ClientVm::OwnerImageBindResult result =
		session->vm->BindKernelOwnedImageForLease(lease, address,
			plan.commandBytes, plan.imageMappingBytes, storage->drawSegments,
			1, 3, storage->drawGpu);
	if (result == IntelN100ClientVm::OwnerImageBindSuccess) {
		storage->drawBound = true;
		return true;
	}
	if (_operationStatus != NULL)
		*_operationStatus = B_BAD_DATA;
	if (_operationResult != NULL)
		*_operationResult = result;
	if (_resultKind != NULL)
		*_resultKind = INTEL_RENDER_QUEUE_FAILURE_RESULT_ENUM;
	if (result == IntelN100ClientVm::OwnerImageBindRollbackFailedRetained) {
		storage->ownerFaulted = true;
		return false;
	}
	if (result != IntelN100ClientVm::OwnerImageBindFailedRolledBack) {
		storage->ownerFaulted = true;
		return false;
	}
	storage->drawSegments[0] = {};
	storage->drawSegmentCount = 0;
	storage->drawGpu = 0;
	const status_t cleanupStatus = delete_area(storage->drawArea);
	if (cleanupStatus != B_OK) {
		if (_cleanupStatus != NULL)
			*_cleanupStatus = cleanupStatus;
		storage->ownerFaulted = true;
		return false;
	}
	storage->drawArea = -1;
	storage->drawAddress = NULL;
	storage->drawBytes = 0;
	storage->drawMappingBytes = 0;
	return false;
}


static bool
RenderQueueReleaseCommandArenaLocked(RenderBufferSession* session,
	RenderQueueStorage* storage, uint64 lease)
{
	if (session == NULL || storage == NULL)
		return false;
	if (storage->ownerFaulted || storage->retireContextActive)
		return false;
	if (storage->arenaInitialized) {
		if (storage->arena == NULL || !storage->arena->Uninitialize())
			return false;
		storage->arenaInitialized = false;
	}
	delete storage->arena;
	storage->arena = NULL;
	if (storage->commandHandle != 0) {
		if (session->vm == NULL
			|| !(lease != 0
				? session->vm->UnbindKernelOwnedForLease(lease,
					storage->commandHandle, false)
				: session->vm->Unbind(storage->commandHandle, false)))
			return false;
		storage->commandHandle = 0;
		storage->commandGpuAddress = 0;
	}
	if (storage->commandArea >= B_OK) {
		status_t status = delete_area(storage->commandArea);
		if (status != B_OK)
			return false;
		storage->commandArea = -1;
		storage->commandAddress = NULL;
	}
	if (storage->indexScratchHandle != 0) {
		if (session->vm == NULL
			|| !(lease != 0
				? session->vm->UnbindKernelOwnedForLease(lease,
					storage->indexScratchHandle, false)
				: session->vm->Unbind(storage->indexScratchHandle, false)))
			return false;
		storage->indexScratchHandle = 0;
		storage->indexScratchGpuAddress = 0;
	}
	if (storage->indexScratchArea >= B_OK) {
		status_t status = delete_area(storage->indexScratchArea);
		if (status != B_OK)
			return false;
		storage->indexScratchArea = -1;
		storage->indexScratchAddress = NULL;
		storage->indexScratchCapacity = 0;
	}
	return true;
}


static bool
RenderQueueReleaseArenaLocked(RenderBufferSession* session,
	RenderQueueStorage* storage, uint64 lease = 0)
{
	if (!RenderQueueReleaseCommandArenaLocked(session, storage, lease))
		return false;
	if (storage->drawBound) {
		if (session->vm == NULL || (lease != 0
			? !session->vm->UnbindKernelOwnedImageForLease(lease,
				storage->drawSegments, storage->drawSegmentCount, true)
			: !RenderQueueUnbindOwnerSegments(session->vm,
				storage->drawSegments, storage->drawSegmentCount, true)))
			return false;
		storage->drawBound = false;
	}
	if ((storage->drawArea >= B_OK || storage->frameCharge)
		&& !RenderQueueDeleteDrawAreaLocked(session, storage))
		return false;
	if (storage->auxiliaryBound) {
		if (session->vm == NULL || (lease != 0
			? !session->vm->UnbindKernelOwnedImageForLease(lease,
				storage->auxiliarySegments, 2, true)
			: !RenderQueueUnbindOwnerSegments(session->vm,
				storage->auxiliarySegments, 2, true)))
			return false;
		storage->auxiliaryBound = false;
	}
	if (storage->auxiliaryArea >= B_OK) {
		if (delete_area(storage->auxiliaryArea) != B_OK)
			return false;
		storage->auxiliaryArea = -1;
		storage->auxiliaryAddress = NULL;
		storage->auxiliaryGpu = 0;
		storage->auxiliaryBound = false;
	}
	return true;
}


static bool
RenderBufferReapQueueStorageLocked(RenderBufferSession* session)
{
	if (session == NULL || session->queues == NULL)
		return true;
	RenderQueueStorage* storage = session->queues;
	// Persist the owner-level close request in queue storage as well. A failed
	// deferred teardown must remain visibly closed to queue callers and reapers.
	if (session->closing)
		storage->closing = true;
	const bool closing = session->closing || storage->closing;
	if (closing)
		storage->handles.CloseAdmission();

	IntelN100RenderQueue* queue = NULL;
	while (storage->handles.TakeDestroyable(queue)) {
		bool found = false;
		for (uint32 i = 0; i < IntelN100RenderQueueHandleTable::kMaxQueues;
			i++) {
			RenderQueueInstance* instance = storage->instances[i];
			if (instance == NULL || &instance->queue != queue)
				continue;
			if (storage->instanceCount == 0) {
				dprintf("intel_memory_owner: queue count underflow\n");
				return false;
			}
			delete instance;
			storage->instances[i] = NULL;
			--storage->instanceCount;
			found = true;
			break;
		}
		if (!found) {
			dprintf("intel_memory_owner: queue handle lost its storage\n");
			return false;
		}
	}

	if (storage->closing && storage->handles.IsEmpty()
		&& storage->instanceCount == 0) {
		if (storage->arena != NULL
			&& storage->arena->OutstandingCount() != 0)
			return false;
		if (!RenderQueueReleaseArenaLocked(session, storage))
			return false;
		// Successful arena teardown requires zero active tickets. Preserve the
		// queue cardinality proof before destroying the storage.
		delete storage;
		session->queues = NULL;
		return true;
	}
	return storage->handles.IsEmpty() && storage->instanceCount == 0;
}


static void
RenderBufferReleaseVmPinChargeLocked(RenderBufferSession* session,
	const RenderBufferObject& object)
{
	if (!IntelN100PinnedVmBudget::Release(session->vmPinnedBytes,
		sRenderVmPinnedBytes, object.allocationSize)) {
		dprintf("intel_memory_owner: VM pin budget accounting mismatch\n");
	}
}


static status_t
RenderBufferCurrentTeam(team_id& team)
{
	thread_info info;
	status_t status = get_thread_info(find_thread(NULL), &info);
	if (status != B_OK)
		return status;
	team = info.team;
	return B_OK;
}


static RenderBufferSession*
FindRenderBufferSessionLocked(uint64 id)
{
	for (RenderBufferSession* session = sRenderBufferSessions; session != NULL;
		session = session->next) {
		if (session->id == id)
			return session;
	}
	return NULL;
}


static RenderBufferObject*
FindRenderBufferObjectLocked(RenderBufferSession* session, uint64 handle)
{
	for (RenderBufferObject* object = session->objects; object != NULL;
		object = object->next) {
		if (object->handle == handle)
			return object;
	}
	return NULL;
}


// A mapped user clone owns a VM reference to the shared cache. Deleting the
// system-team source drops the handle's reference while an existing user map
// remains valid until that team deletes its area.
// Closed sessions can be retried after transient VM failures. User mappings
// keep their own VM-cache references, so the source can be retired safely.
static void
ReapClosedRenderBufferSessionsLocked()
{
	RenderBufferSession** sessionLink = &sRenderBufferSessions;
	while (*sessionLink != NULL) {
		RenderBufferSession* session = *sessionLink;
		if (!session->closing) {
			sessionLink = &session->next;
			continue;
		}
		if (!RenderBufferReapQueueStorageLocked(session)) {
			sessionLink = &session->next;
			continue;
		}

		while (session->objects != NULL) {
			RenderBufferObject* object = session->objects;
			if (session->vm != NULL && session->vm->HasBinding(object->handle)) {
				if (!session->vm->Unbind(object->handle,
						session->vmUsedByDevice))
					break;
				RenderBufferReleaseVmPinChargeLocked(session, *object);
			}
			status_t status = delete_area(object->backingArea);
			if (status != B_OK)
				break;
			session->objects = object->next;
			free(object);
		}
		if (session->objects != NULL || session->vmPinnedBytes != 0) {
			sessionLink = &session->next;
			continue;
		}
		if (session->vm != NULL) {
			// Release() independently enforces these lifetime constraints. Check
			// them here as well so the final receipt reports observed zero counts.
			if (session->vm->RootLeaseCount() != 0
				|| session->vm->BindingCount() != 0) {
				sessionLink = &session->next;
				continue;
			}
			if (!session->vm->Release()) {
				sessionLink = &session->next;
				continue;
			}
			delete session->vm;
			session->vm = NULL;
		}
		if (session->vmTablePages != 0) {
			dprintf("intel_memory_owner: closed VM retains table-page charges\n");
			sessionLink = &session->next;
			continue;
		}
		// A session is reclaimable only after every queue/ticket arena, object,
		// VM pin, table page, root lease, and binding has been released. Keep the
		// record after unlink but before free so the receipt cannot be confused
		// with an earlier close request or transaction-retirement message.
		if (session->queues != NULL || session->objects != NULL
			|| session->vm != NULL || session->vmPinnedBytes != 0
			|| session->vmTablePages != 0) {
			sessionLink = &session->next;
			continue;
		}
		*sessionLink = session->next;
		--sRenderBufferSessionCount;
		dprintf("intel_memory_owner: buffer session reclaimed "
			"id=%" B_PRIu64 " team=%" B_PRId32 " device_used=%u "
			"last_admitted_queue=%" B_PRIu64
			" last_admitted_sequence=%" B_PRIu64
			" queue_handles=0 queue_instances=0 outstanding_tickets=0 "
			"root_leases=0 bindings=0 vm_pins=0 table_pages=0 objects=0 "
			"time_us=%" B_PRIu64 "\n",
			session->id, (int32)session->owner,
			(session->vmUsedByDevice || session->vmUsedBeforeReset) ? 1 : 0, session->lastQueueHandle,
			session->lastQueueSequence, (uint64)system_time());
		free(session);
	}
}


static status_t
ValidateRenderBufferSessionLocked(uint64 id, team_id owner,
	RenderBufferSession*& session)
{
	ReapClosedRenderBufferSessionsLocked();
	session = FindRenderBufferSessionLocked(id);
	if (session == NULL || session->closing)
		return B_BAD_VALUE;
	if (session->owner != owner)
		return B_NOT_ALLOWED;
	return B_OK;
}


static bool
RenderBufferMappingMatches(const RenderBufferObject& object,
	const area_info& info, team_id owner)
{
	return info.team == owner
		&& info.address == object.mappingAddress
		&& info.size == object.allocationSize
		&& strncmp(info.name, object.mappingName, sizeof(info.name)) == 0;
}


static status_t
RenderBufferOpen(team_id owner, uint64* _session)
{
	if (_session == NULL || owner < 0)
		return B_BAD_VALUE;
	team_id currentTeam;
	status_t status = RenderBufferCurrentTeam(currentTeam);
	if (status != B_OK)
		return status;
	if (currentTeam != owner)
		return B_NOT_ALLOWED;

	RenderBufferSession* session = (RenderBufferSession*)malloc(sizeof(*session));
	if (session == NULL)
		return B_NO_MEMORY;
	memset(session, 0, sizeof(*session));

	mutex_lock(&sBufferLock);
	ReapClosedRenderBufferSessionsLocked();
	if (sRenderBufferSessionCount >= kRenderBufferMaxSessions
		|| sRenderBufferNextSession == 0 || sRenderBufferNextSession == UINT64_MAX) {
		mutex_unlock(&sBufferLock);
		free(session);
		return B_NO_MEMORY;
	}
	session->id = sRenderBufferNextSession++;
	session->owner = owner;
	session->next = sRenderBufferSessions;
	sRenderBufferSessions = session;
	++sRenderBufferSessionCount;
	*_session = session->id;
	dprintf("intel_memory_owner: lifecycle event=session_open time_us=%" B_PRIu64
		" session=%" B_PRIu64 " team=%" B_PRId32 "\n",
		(uint64)system_time(), session->id, (int32)session->owner);
	mutex_unlock(&sBufferLock);
	return B_OK;
}


static status_t
RenderBufferClose(uint64 id)
{
	mutex_lock(&sBufferLock);
	RenderBufferSession* session = FindRenderBufferSessionLocked(id);
	if (session == NULL) {
		mutex_unlock(&sBufferLock);
		return B_BAD_VALUE;
	}
	if (!session->closing
		&& (session->vmUsedByDevice || session->vmUsedBeforeReset)) {
		const RenderBufferSession::LifecycleReceipt& receipt =
			session->lifecycleReceipt;
		if (receipt.valid && receipt.queue == session->lastQueueHandle
			&& receipt.transaction == session->lastQueueSequence) {
			dprintf("intel_memory_owner: lifecycle event=transaction_submit "
				"time_us=%" B_PRIu64 " session=%" B_PRIu64 " team=%" B_PRId32
				" queue=%" B_PRIu64 " transaction=%" B_PRIu64
				" root_lease=%" B_PRIu64 " sequence=%" B_PRIu32
				" ticket=%" B_PRIu64 "\n", receipt.submitTimeUs, session->id,
				(int32)session->owner, receipt.queue, receipt.transaction,
				receipt.rootLease, receipt.submissionSequence, receipt.ticket);
			dprintf("intel_memory_owner: lifecycle event=gpu_complete time_us=%"
				B_PRIu64 " session=%" B_PRIu64 " team=%" B_PRId32
				" queue=%" B_PRIu64 " transaction=%" B_PRIu64
				" root_lease=%" B_PRIu64 " cookie=%" B_PRIu32
				" cookie_complement=%" B_PRIu32 " cookie_sequence=%" B_PRIu32
				" cookie_match=1 idle_clear=1 tlb_invalidated=1\n",
				receipt.completeTimeUs, session->id, (int32)session->owner,
				receipt.queue, receipt.transaction, receipt.rootLease,
				receipt.cookie, receipt.cookieComplement, receipt.cookieSequence);
			dprintf("intel_memory_owner: lifecycle event=root_release time_us=%"
				B_PRIu64 " session=%" B_PRIu64 " team=%" B_PRId32
				" queue=%" B_PRIu64 " transaction=%" B_PRIu64
				" root_lease=%" B_PRIu64 "\n", receipt.rootReleaseTimeUs,
				session->id, (int32)session->owner, receipt.queue,
				receipt.transaction, receipt.rootLease);
			dprintf("intel_memory_owner: lifecycle event=transaction_retire "
				"time_us=%" B_PRIu64 " session=%" B_PRIu64 " team=%" B_PRId32
				" queue=%" B_PRIu64 " transaction=%" B_PRIu64
				" cookie=%" B_PRIu32 " ticket=%" B_PRIu64 "\n",
				receipt.retireTimeUs, session->id, (int32)session->owner,
				receipt.queue, receipt.transaction, receipt.cookie, receipt.ticket);
			dprintf("intel_memory_owner: lifecycle event=ticket_release "
				"time_us=%" B_PRIu64 " session=%" B_PRIu64 " team=%" B_PRId32
				" queue=%" B_PRIu64 " transaction=%" B_PRIu64
				" ticket=%" B_PRIu64 "\n", receipt.ticketReleaseTimeUs,
				session->id, (int32)session->owner, receipt.queue,
				receipt.transaction, receipt.ticket);
		}
		dprintf("intel_memory_owner: device-used buffer session close requested id=%"
			B_PRIu64 " team=%" B_PRId32 " status=0 time_us=%" B_PRIu64 "\n",
			session->id, session->owner, (uint64)system_time());
	}
	session->closing = true;
	ReapClosedRenderBufferSessionsLocked();
	mutex_unlock(&sBufferLock);
	return B_OK;
}


static status_t
RenderPrivateQueueCreate(uint64 id, uint64* _queueHandle)
{
	if (_queueHandle == NULL)
		return B_BAD_VALUE;
	*_queueHandle = 0;
	team_id owner;
	status_t status = RenderBufferCurrentTeam(owner);
	if (status != B_OK)
		return status;

	mutex_lock(&sBufferLock);
	RenderBufferSession* session;
	status = ValidateRenderBufferSessionLocked(id, owner, session);
	if (status != B_OK) {
		mutex_unlock(&sBufferLock);
		return status;
	}
	if (session->queues != NULL && session->queues->closing) {
		mutex_unlock(&sBufferLock);
		return B_BUSY;
	}
	if (session->queues == NULL) {
		session->queues = new(std::nothrow) RenderQueueStorage;
		if (session->queues == NULL) {
			mutex_unlock(&sBufferLock);
			return B_NO_MEMORY;
		}
	}
	RenderQueueStorage* storage = session->queues;
	const uint32 index = storage->handles.FreeIndex();
	if (index >= IntelN100RenderQueueHandleTable::kMaxQueues
		|| storage->instanceCount >= IntelN100RenderQueueHandleTable::kMaxQueues
		|| sRenderQueueNextHandle == 0
		|| sRenderQueueNextHandle == UINT64_MAX) {
		mutex_unlock(&sBufferLock);
		return B_NO_MEMORY;
	}
	RenderQueueInstance* instance = new(std::nothrow) RenderQueueInstance;
	if (instance == NULL) {
		mutex_unlock(&sBufferLock);
		return B_NO_MEMORY;
	}
	if (!instance->queue.Initialize()) {
		delete instance;
		mutex_unlock(&sBufferLock);
		return B_ERROR;
	}
	const uint64 handle = sRenderQueueNextHandle++;
	uint32 insertedIndex = UINT32_MAX;
	if (!storage->handles.Insert(handle, &instance->queue, &insertedIndex)) {
		instance->queue.CloseAdmission();
		delete instance;
		mutex_unlock(&sBufferLock);
		return B_ERROR;
	}
	storage->instances[insertedIndex] = instance;
	++storage->instanceCount;
	*_queueHandle = handle;
	dprintf("intel_memory_owner: lifecycle event=queue_create time_us=%" B_PRIu64
		" session=%" B_PRIu64 " team=%" B_PRId32 " queue=%" B_PRIu64 "\n",
		(uint64)system_time(), session->id, (int32)session->owner, handle);
	mutex_unlock(&sBufferLock);
	return B_OK;
}


static status_t
RenderPrivateQueueDestroy(uint64 id, uint64 queueHandle)
{
	if (queueHandle == 0)
		return B_BAD_VALUE;
	team_id owner = -1;
	status_t status = RenderBufferCurrentTeam(owner);
	if (status != B_OK)
		return status;

	mutex_lock(&sBufferLock);
	RenderBufferSession* session;
	status = ValidateRenderBufferSessionLocked(id, owner, session);
	if (status != B_OK) {
		mutex_unlock(&sBufferLock);
		return status;
	}
	RenderQueueStorage* storage = session->queues;
	if (storage == NULL) {
		mutex_unlock(&sBufferLock);
		return B_BAD_VALUE;
	}
	IntelN100RenderQueue* queue = storage->handles.Find(queueHandle);
	if (queue == NULL) {
		mutex_unlock(&sBufferLock);
		return B_BAD_VALUE;
	}
	uint32 index = IntelN100RenderQueueHandleTable::kMaxQueues;
	for (uint32 i = 0; i < IntelN100RenderQueueHandleTable::kMaxQueues; i++) {
		if (storage->instances[i] != NULL
			&& &storage->instances[i]->queue == queue) {
			index = i;
			break;
		}
	}
	if (index >= IntelN100RenderQueueHandleTable::kMaxQueues
		|| storage->instanceCount == 0) {
		mutex_unlock(&sBufferLock);
		return B_BAD_DATA;
	}
	IntelN100RenderQueue* removed = NULL;
	if (!storage->handles.RemoveIfDestroyable(queueHandle, removed)) {
		mutex_unlock(&sBufferLock);
		return B_BUSY;
	}
	if (removed != queue) {
		dprintf("intel_memory_owner: queue handle changed during destroy\n");
		mutex_unlock(&sBufferLock);
		return B_BAD_DATA;
	}
	delete storage->instances[index];
	storage->instances[index] = NULL;
	--storage->instanceCount;
	if (storage->closing)
		RenderBufferReapQueueStorageLocked(session);
	mutex_unlock(&sBufferLock);
	return B_OK;
}


static_assert(IntelN100Gen12OwnerSnapshot::kMaxCommandBytes
	== INTEL_RENDER_MAX_LINEAR_PRIMARY_SIZE, "linear primary capacity mismatch");

// The queue ABI is private and does not expose kernel-owned addresses. A single
// arena is shared by this session's serialized queues, so each command is
// copied into an immutable owner mapping before semantic analysis.
static status_t
RenderQueueEnsureArenaLocked(RenderBufferSession* session,
	RenderQueueStorage* storage, size_t commandBytes)
{
	if (session == NULL || storage == NULL || commandBytes == 0
		|| commandBytes > INTEL_RENDER_MAX_LINEAR_PRIMARY_SIZE)
		return B_BAD_VALUE;
	if (storage->arenaInitialized) {
		if (storage->arena == NULL || session->vm == NULL)
			return B_BAD_DATA;
		if (storage->arena->CommandCapacity(0) >= commandBytes)
			return B_OK;
	}
	// Draw and transfer backing can still be referenced by the retained frame,
	// so growth is admitted only when it is fully released. The auxiliary image
	// has an independent lifetime and stays bound across command-arena growth.
	if (storage->ownerFaulted || storage->rcsFaulted
		|| storage->retireContextActive || storage->drawBound
		|| storage->drawArea >= B_OK || storage->frameCharge
		|| storage->drawSegmentCount != 0 || storage->drawAddress != NULL
		|| storage->drawGpu != 0 || storage->drawBytes != 0
		|| storage->drawMappingBytes != 0 || storage->transfer.IsSet())
		return B_BUSY;
	if (session->vm != NULL && session->vm->RootLeaseActive())
		return B_BUSY;
	// One immutable command slot per session. Keep the original allocation
	// for small workloads and grow by powers of two to limit rebinds.
	size_t commandCapacity = IntelN100Gen12RenderStreamAnalyzer::kSmallPrimaryDwords
		* sizeof(uint32);
	while (commandCapacity < commandBytes)
		commandCapacity *= 2;
	if (storage->arena != NULL || storage->commandArea >= B_OK
		|| storage->commandHandle != 0 || storage->indexScratchArea >= B_OK
		|| storage->indexScratchHandle != 0) {
		if (!RenderQueueReleaseCommandArenaLocked(session, storage))
			return B_BUSY;
	}
	status_t status = RenderBufferEnsureVmLocked(session);
	if (status != B_OK)
		return status;

	void* commandAddress = NULL;
	status = renku_vm_page_store_create(
		commandCapacity, &commandAddress);
	if (status < B_OK)
		return status;
	storage->commandArea = status;
	storage->commandAddress = commandAddress;
	if (commandAddress == NULL
		|| sRenderBufferNextHandle == 0
		|| sRenderBufferNextHandle == UINT64_MAX) {
		if (!RenderQueueReleaseCommandArenaLocked(session, storage))
			return B_BUSY;
		return commandAddress == NULL ? B_BAD_DATA : B_NO_MEMORY;
	}
	storage->commandHandle = sRenderBufferNextHandle++;
	uint64 gpuAddress = 0;
	if (!session->vm->BindKernelOwnedAtFreeRange(storage->commandHandle,
			storage->commandAddress, commandCapacity,
			3, false, gpuAddress)) {
		if (session->vm->HasBinding(storage->commandHandle)) {
			if (!RenderQueueReleaseCommandArenaLocked(session, storage))
				return B_BUSY;
		} else {
			storage->commandHandle = 0;
			storage->commandGpuAddress = 0;
			if (!RenderQueueReleaseCommandArenaLocked(session, storage))
				return B_BUSY;
		}
		return B_NO_MEMORY;
	}
	storage->commandGpuAddress = gpuAddress;

	void* indexScratchAddress = NULL;
	status = renku_vm_page_store_create(
		kRenderQueueIndexScratchBytes, &indexScratchAddress);
	if (status < B_OK) {
		if (!RenderQueueReleaseCommandArenaLocked(session, storage))
			return B_BUSY;
		return status;
	}
	storage->indexScratchArea = status;
	storage->indexScratchAddress = indexScratchAddress;
	storage->indexScratchCapacity = kRenderQueueIndexScratchBytes;
	if (indexScratchAddress == NULL
		|| sRenderBufferNextHandle == 0
		|| sRenderBufferNextHandle == UINT64_MAX) {
		if (!RenderQueueReleaseCommandArenaLocked(session, storage))
			return B_BUSY;
		return indexScratchAddress == NULL ? B_BAD_DATA : B_NO_MEMORY;
	}
	storage->indexScratchHandle = sRenderBufferNextHandle++;
	uint64 indexScratchGpuAddress = 0;
	if (!session->vm->BindKernelOwnedAtFreeRange(
			storage->indexScratchHandle, storage->indexScratchAddress,
			storage->indexScratchCapacity, 3, false, indexScratchGpuAddress)) {
		if (!session->vm->HasBinding(storage->indexScratchHandle))
			storage->indexScratchHandle = 0;
		if (!RenderQueueReleaseCommandArenaLocked(session, storage))
			return B_BUSY;
		return B_NO_MEMORY;
	}
	storage->indexScratchGpuAddress = indexScratchGpuAddress;

	storage->arena = new(std::nothrow) IntelN100SubmissionArena;
	if (storage->arena == NULL) {
		if (!RenderQueueReleaseCommandArenaLocked(session, storage))
			return B_BUSY;
		return B_NO_MEMORY;
	}
	IntelN100SubmissionArena::SlotConfig slot = {
		storage->commandHandle, storage->commandGpuAddress,
		storage->commandAddress, commandCapacity
	};
	IntelN100SubmissionArena::IndexScratchConfig indexScratchSlot = {
		storage->indexScratchHandle, storage->indexScratchGpuAddress,
		storage->indexScratchAddress, storage->indexScratchCapacity
	};
	if (!storage->arena->Initialize(*session->vm, &slot, 1,
			&indexScratchSlot, 1)) {
		if (!RenderQueueReleaseCommandArenaLocked(session, storage))
			return B_BUSY;
		return B_BAD_DATA;
	}
	storage->arenaInitialized = true;
	return B_OK;
}


static bool
RenderQueueValidateShaderSpan(RenderBufferSession* session,
	RenderQueueStorage* storage, uint64 lease,
	const IntelN100Gen12RenderStreamAnalyzer::Analysis& semantic,
	uint64 shaderOffset, IntelN100Gen12ShaderEffectPolicy::Stage stage,
	RenderQueueShaderEvidence& evidence, RenderQueueDrawPreflightTrace& trace,
	uint8* validatedProgram = NULL, bool inspectTransfer = false)
{
	using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;
	evidence = {};
	if (session == NULL || session->vm == NULL || storage == NULL || lease == 0)
		return false;

	const IntelN100Gen12RenderStreamAnalyzer::StateBaseAddressState& sba =
		semantic.drawState.stateBaseAddress;
	if ((sba.knownBaseMask
			& IntelN100Gen12RenderStreamAnalyzer::StateBaseAddressState::
				kInstructionBase) == 0
		|| (sba.knownSizeMask
			& IntelN100Gen12RenderStreamAnalyzer::StateBaseAddressState::
				kInstructionSize) == 0)
		return false;

	const uint64 limit = UINT64_C(1) << 48;
	const uint64 base = sba.values.instruction.address;
	const uint64 size = uint64(sba.values.instructionSizeUnits) << 12;
	if (size == 0 || base >= limit || size > limit - base
		|| shaderOffset >= size)
		return false;
	const uint64 shaderAddress = base + shaderOffset;
	const uint64 heapEnd = base + size;
	IntelN100ClientVm::ClientRange allocation = {};
	if (!session->vm->ResolveClientRangeForSnapshot(lease, shaderAddress, 1,
			false, allocation)
		|| allocation.allocationBase >= limit
		|| allocation.allocationBytes > limit - allocation.allocationBase)
		return false;
	const uint64 allocationEnd = allocation.allocationBase
		+ allocation.allocationBytes;
	if (shaderAddress < allocation.allocationBase
		|| shaderAddress >= allocationEnd)
		return false;
	uint64 available = heapEnd - shaderAddress;
	if (available > allocationEnd - shaderAddress)
		available = allocationEnd - shaderAddress;
	if (available > ShaderPolicy::kMaxProgramBytes)
		available = ShaderPolicy::kMaxProgramBytes;
	available &= ~UINT64_C(15);
	if (available == 0)
		return false;

	uint8* program = validatedProgram != NULL ? validatedProgram : storage->shaderSnapshot;
	IntelN100ClientVm::ClientRange copiedRange = {};
	if (!session->vm->CopyClientRangeForSnapshot(lease, shaderAddress,
			size_t(available), program, copiedRange))
		return false;
	ShaderPolicy::Analysis analysis = {};
	ShaderPolicy::FailureTrace failureTrace = {};
	size_t exactBytes = 0;
	// Transfer inspection can describe a filtered read. Ordinary shader
	// authorization and the execution planner still reject that effect.
	const ShaderPolicy::Result decoded = inspectTransfer
		&& stage == ShaderPolicy::kFragmentStage && validatedProgram == NULL
		? ShaderPolicy::FindTransferFragmentSpan(program, size_t(available),
			analysis, exactBytes, &failureTrace)
		: ShaderPolicy::FindProgramSpan(program, size_t(available), stage,
			analysis, exactBytes, &failureTrace);
	if (decoded != ShaderPolicy::Success) {
		trace.reason = decoded;
		trace.kind = INTEL_RENDER_QUEUE_FAILURE_RESULT_ENUM;
		if (failureTrace.valid) {
			trace.operand = shaderOffset + failureTrace.instructionOffset;
			const uint8* instruction = failureTrace.instruction;
			dprintf("intel_memory_owner: private RCS shader preflight failure"
				" stage=%" B_PRIu32 " address=0x%" B_PRIx64
				" available=%" B_PRIu64 " result=%" B_PRIu32
				" instruction_offset=%" B_PRIuSIZE " opcode=%" B_PRIu32
				" bytes=%02x%02x%02x%02x%02x%02x%02x%02x"
				"%02x%02x%02x%02x%02x%02x%02x%02x\n",
				uint32(stage), shaderAddress, available,
				uint32(failureTrace.result), failureTrace.instructionOffset,
				failureTrace.opcode, unsigned(instruction[0]),
				unsigned(instruction[1]), unsigned(instruction[2]),
				unsigned(instruction[3]), unsigned(instruction[4]),
				unsigned(instruction[5]), unsigned(instruction[6]),
				unsigned(instruction[7]), unsigned(instruction[8]),
				unsigned(instruction[9]), unsigned(instruction[10]),
				unsigned(instruction[11]), unsigned(instruction[12]),
				unsigned(instruction[13]), unsigned(instruction[14]),
				unsigned(instruction[15]));
		}
		return false;
	}
	evidence.stage = stage;
	evidence.gpuAddress = shaderAddress;
	evidence.programBytes = exactBytes;
	evidence.analysis = analysis;
	return true;
}


static bool
RenderQueueSameTarget(
	const IntelN100Gen12RenderTargetValidator::Metadata& left,
	const IntelN100Gen12RenderTargetValidator::Metadata& right)
{
	const IntelN100Gen12RenderTargetValidator::OwnerRange& leftOwner =
		left.Target();
	const IntelN100Gen12RenderTargetValidator::OwnerRange& rightOwner =
		right.Target();
	return left.BindingTableIndex() == right.BindingTableIndex()
		&& left.BindingTableEntry() == right.BindingTableEntry()
		&& left.BindingTableAddress() == right.BindingTableAddress()
		&& left.SurfaceStateAddress() == right.SurfaceStateAddress()
		&& leftOwner.handle == rightOwner.handle
		&& leftOwner.allocationBase == rightOwner.allocationBase
		&& leftOwner.allocationBytes == rightOwner.allocationBytes
		&& leftOwner.requestedAddress == rightOwner.requestedAddress
		&& leftOwner.requestedBytes == rightOwner.requestedBytes;
}


// RM006 uses one image through distinct per-operation table entries and
// surface descriptors. Compare image identity and decoded layout here; the
// staged planner independently validates every entry/descriptor address.
static bool
RenderQueueSameTargetImage(
	const IntelN100Gen12RenderTargetValidator::Metadata& left,
	const IntelN100Gen12RenderTargetValidator::Metadata& right)
{
	using Validator = IntelN100Gen12RenderTargetValidator;
	using Surface = IntelN100Gen12SampledSurfaceState;
	const auto& a = left.Target();
	const auto& b = right.Target();
	const auto& af = left.RenderFootprint();
	const auto& bf = right.RenderFootprint();
	return left.BindingTableIndex() == right.BindingTableIndex()
		&& a.clientOwned && b.clientOwned && a.handle != 0
		&& a.handle == b.handle && a.allocationBase == b.allocationBase
		&& a.allocationBytes == b.allocationBytes
		&& a.requestedAddress == b.requestedAddress
		&& a.requestedBytes == b.requestedBytes && a.offset == b.offset
		&& af.layout == Validator::kYMajor64KTarget
		&& bf.layout == af.layout
		&& af.y64k.width == bf.y64k.width
		&& af.y64k.height == bf.y64k.height
		&& af.y64k.rowPitchBytes == bf.y64k.rowPitchBytes
		&& af.y64k.paddedHeightRows == bf.y64k.paddedHeightRows
		&& af.y64k.baseAddress == bf.y64k.baseAddress
		&& af.y64k.bytes == bf.y64k.bytes
		&& (memcmp(left.SurfaceStateBytes(), right.SurfaceStateBytes(),
			Surface::kRenderSurfaceStateBytes) == 0
			|| (left.SurfaceStateBytes()[0] == right.SurfaceStateBytes()[0]
				&& left.SurfaceStateBytes()[1] == right.SurfaceStateBytes()[1]
				&& left.SurfaceStateBytes()[2] == right.SurfaceStateBytes()[2]
				&& ((left.SurfaceStateBytes()[3]
					^ right.SurfaceStateBytes()[3]) & ~uint8(0x10)) == 0
				&& memcmp(left.SurfaceStateBytes() + 4,
					right.SurfaceStateBytes() + 4,
					Surface::kRenderSurfaceStateBytes - 4) == 0));
}


// The attachment-only owner layout emits one relocated descriptor shared by
// the clear and draw. Preserve the original descriptor byte for byte before
// allowing that representation; RM006 keeps its per-operation descriptors.
static bool
RenderQueueSameAttachmentOnlyTargetImage(
	const IntelN100Gen12RenderTargetValidator::Metadata& left,
	const IntelN100Gen12RenderTargetValidator::Metadata& right)
{
	return RenderQueueSameTargetImage(left, right)
		&& memcmp(left.SurfaceStateBytes(), right.SurfaceStateBytes(),
			IntelN100Gen12SampledSurfaceState::kRenderSurfaceStateBytes) == 0;
}


static bool
RenderQueueValidateDrawRenderTargets(RenderBufferSession* session,
	RenderQueueStorage* storage, uint64 lease,
	const IntelN100Gen12RenderStreamAnalyzer::Analysis& semantic,
	RenderQueueDrawPreflightTrace& trace,
	IntelN100Gen12RenderTargetValidator::Metadata* secondTarget,
	bool transferPreflight)
{
	using TargetValidator = IntelN100Gen12RenderTargetValidator;
	if (session == NULL || session->vm == NULL || storage == NULL || lease == 0)
		return false;

	RenderQueueTargetValidationContext context = {session, lease};
	storage->renderTargetMetadataCount = 0;
	for (uint32 i = 0; i < storage->shaderEvidenceCount; ++i) {
		const RenderQueueShaderEvidence& shader = storage->shaderEvidence[i];
		if (shader.stage != IntelN100Gen12ShaderEffectPolicy::kFragmentStage)
			continue;
		if (storage->renderTargetMetadataCount >=
			sizeof(storage->renderTargetMetadata)
				/ sizeof(storage->renderTargetMetadata[0]))
			return false;

		TargetValidator::ShaderEvidence evidence = {
			&shader.analysis, shader.gpuAddress, shader.programBytes, true
		};
		TargetValidator::Metadata& metadata =
			storage->renderTargetMetadata[storage->renderTargetMetadataCount];
		TargetValidator::RejectedSurface rejected;
		if (secondTarget != NULL && storage->renderTargetMetadataCount != 0)
			return false;
		const auto resolveSingle = transferPreflight
			? TargetValidator::ResolveTransfer : TargetValidator::Resolve;
		const TargetValidator::Result resolved = secondTarget != NULL
			? TargetValidator::ResolveDualColorTargets(semantic, evidence,
				RenderQueueCopyTargetState, RenderQueueResolveWritableTarget,
				&context, metadata, *secondTarget, &rejected)
			: resolveSingle(
				semantic, evidence, RenderQueueCopyTargetState,
				RenderQueueResolveWritableTarget, &context, metadata, &rejected);
		if (resolved != TargetValidator::kSuccess) {
			trace.reason = resolved;
			trace.kind = INTEL_RENDER_QUEUE_FAILURE_RESULT_ENUM;
			trace.operand = shader.gpuAddress;
			if (resolved == TargetValidator::kUnsupportedSurface) {
				trace.operand = rejected.gpuAddress;
				for (unsigned j = 0; j < 16; j += 4) {
					dprintf("intel_memory_owner: private RCS rejected RT surface "
						"gpu=0x%" B_PRIx64 " dword=%u %08" B_PRIx32 " %08"
						B_PRIx32 " %08" B_PRIx32 " %08" B_PRIx32 "\n",
						rejected.gpuAddress, j, rejected.dwords[j],
						rejected.dwords[j + 1], rejected.dwords[j + 2],
						rejected.dwords[j + 3]);
				}
			}
			return false;
		}
		if (storage->renderTargetMetadataCount != 0
			&& !RenderQueueSameTarget(storage->renderTargetMetadata[0], metadata))
			return false;
		++storage->renderTargetMetadataCount;
	}
	if (storage->renderTargetMetadataCount == 0)
		return false;
	storage->renderTargetMetadataLease = lease;
	return true;
}


static bool
RenderQueueResolveSampledStage(RenderBufferSession* session,
	RenderQueueStorage* storage, uint64 lease,
	const IntelN100Gen12RenderStreamAnalyzer::Analysis& semantic,
	const RenderQueueShaderEvidence& evidence,
	const IntelN100Gen12RenderTargetValidator::Metadata* target,
	RenderQueuePreflight* preflight,
	IntelN100Gen12SampledResourceResolver::Output& output)
{
	using Resolver = IntelN100Gen12SampledResourceResolver;
	using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;
	if (session == NULL || session->vm == NULL || storage == NULL
		|| preflight == NULL || lease == 0)
		return false;

	const IntelN100Gen12RenderStreamAnalyzer::StateBaseAddressState& sba =
		semantic.drawState.stateBaseAddress;
	const uint32_t surfaceBaseBit =
		IntelN100Gen12RenderStreamAnalyzer::StateBaseAddressState::
			kSurfaceStateBase;
	const uint32_t dynamicBaseBit =
		IntelN100Gen12RenderStreamAnalyzer::StateBaseAddressState::
			kDynamicStateBase;
	const uint32_t dynamicSizeBit =
		IntelN100Gen12RenderStreamAnalyzer::StateBaseAddressState::
			kDynamicStateSize;
	Resolver::StageInput input = {};
	input.stage = (Resolver::Stage)evidence.stage;
	input.stageActive = false;
	input.shader.analysis = &evidence.analysis;
	input.shader.stage = input.stage;
	input.shader.commandKernelStart = evidence.gpuAddress;
	input.shader.metadataKernelStart = evidence.gpuAddress;
	input.shader.programBytes = evidence.programBytes;
	input.shader.hasExactTrustedSpan = true;
	input.surfaceStateBaseKnown = (sba.knownBaseMask & surfaceBaseBit) != 0;
	input.surfaceStateBase = sba.values.surfaceState.address;
	input.dynamicStateBaseKnown = (sba.knownBaseMask & dynamicBaseBit) != 0;
	input.dynamicStateBase = sba.values.dynamicState.address;
	input.dynamicStateSizeKnown = (sba.knownSizeMask & dynamicSizeBit) != 0;
	input.dynamicStateBytes = uint64(sba.values.dynamicStateSizeUnits) << 12;
	input.btpAlignmentBytes = 32;

	if (evidence.stage == ShaderPolicy::kVertexStage) {
		const IntelN100Gen12RenderStageState::VertexState& stage =
			semantic.drawState.renderStages.vertex;
		input.stageActive = stage.stateKnown && stage.enabled
			&& stage.simd8DispatchEnabled;
		input.bindingTablePointerKnown = stage.bindingTablePointerKnown;
		input.bindingTablePointerOffset = stage.bindingTablePointerOffset;
		input.bindingTableEntryCountKnown = stage.stateKnown;
		input.bindingTableEntryCount = stage.bindingTableEntryCount;
		input.samplerPointerKnown = stage.samplerPointerKnown;
		input.samplerPointerOffset = stage.samplerStatePointerOffset;
		input.samplerCountBucketKnown = stage.stateKnown;
		input.samplerCountBucket = stage.samplerPrefetchCount;
	} else if (evidence.stage == ShaderPolicy::kFragmentStage) {
		const IntelN100Gen12RenderStageState::PixelState& stage =
			semantic.drawState.renderStages.pixel;
		unsigned variant = 0;
		bool matchedVariant = false;
		for (; variant < 3; ++variant) {
			if (stage.dispatchEnabled[variant]
				&& sba.values.instruction.address
					+ stage.kernelStartPointer[variant] == evidence.gpuAddress) {
				matchedVariant = true;
				break;
			}
		}
		if (!stage.stateKnown || !stage.active || !matchedVariant)
			return false;
		input.stageActive = true;
		input.bindingTablePointerKnown = stage.bindingTablePointerKnown;
		input.bindingTablePointerOffset = stage.bindingTablePointerOffset;
		input.bindingTableEntryCountKnown = stage.stateKnown;
		input.bindingTableEntryCount = stage.bindingTableEntryCount;
		input.samplerPointerKnown = stage.samplerPointerKnown;
		input.samplerPointerOffset = stage.samplerStatePointerOffset;
		input.samplerCountBucketKnown = stage.stateKnown;
		input.samplerCountBucket = stage.samplerPrefetchCount;

		const bool hasRenderTargetEffect =
			evidence.analysis.renderTargetWriteCount != 0
			|| evidence.analysis.renderTargetBindingMask != 0;
		if (hasRenderTargetEffect) {
			if (evidence.analysis.renderTargetBindingMask == 3) {
				const auto& second = preflight->secondarySceneTarget;
				if (!preflight->staged.dualColorTargets || second.BindingTableIndex() != 1)
					return false;
				const auto& r = second.Target();
				input.secondColorTargetOwner = {r.handle, r.clientOwned, r.allocationBase,
					r.allocationBytes, r.requestedAddress, r.requestedBytes, r.offset};
			}
			if (target == NULL
				|| storage->renderTargetMetadataLease != lease)
				return false;
			input.validatedRenderTargetKnown = true;
			input.validatedRenderTargetBindingTableIndex =
				target->BindingTableIndex();
			const IntelN100Gen12RenderTargetValidator::OwnerRange& owner =
				target->Target();
			input.validatedRenderTargetOwner.handle = owner.handle;
			input.validatedRenderTargetOwner.clientOwned = owner.clientOwned;
			input.validatedRenderTargetOwner.allocationBase =
				owner.allocationBase;
			input.validatedRenderTargetOwner.allocationBytes =
				owner.allocationBytes;
			input.validatedRenderTargetOwner.requestedAddress =
				owner.requestedAddress;
			input.validatedRenderTargetOwner.requestedBytes =
				owner.requestedBytes;
			input.validatedRenderTargetOwner.offset = owner.offset;
		}
	} else {
		return false;
	}

	RenderQueueTargetValidationContext context = {session, lease};
	if (preflight->staged.twoPass && evidence.analysis.uniquePairCount != 0
		&& (sba.knownBaseMask
			& IntelN100Gen12RenderStreamAnalyzer::StateBaseAddressState::kBindlessSurfaceBase) != 0
		&& sba.bindlessSurfaceSizeKnown) {
		// A same-allocation sample needs no bindless proof. An inaccessible
		// anchor leaves the separate-heap proof unavailable.
		RenderQueueResolveSampledRead(&context, sba.values.bindlessSurface.address,
			IntelN100Gen12SampledSurfaceState::kRenderSurfaceStateBytes, input.bindlessHeapOwner);
	}
	auto stageResources = Resolver::Resolve;
	if (semantic.textureUpload) {
		stageResources = Resolver::StageTextureUploadSource;
	} else if (semantic.uploadedTextureSample && evidence.stage == ShaderPolicy::kFragmentStage) {
		stageResources = Resolver::StageUploadedTextureSample;
	} else if (semantic.rectangleCopy.valid && target != NULL
		&& target->RenderFootprint().layout
			== IntelN100Gen12RenderTargetValidator::kShortLinearCopyUintTarget) {
		// Tiled readback and short linear copies both use two varyings.
		// Use the lease-validated destination to select the matching source.
		stageResources = Resolver::StageShortLinearCopySource;
	} else if (semantic.rectangleCopy.valid) {
		stageResources = semantic.drawState.renderStages.sbe.outputAttributeCount == 2
			? Resolver::StageTiledReadbackSource : Resolver::StageLinearCopySource;
	}
	const bool transferUpload = semantic.rectangleCopy.valid && target != NULL
		&& target->RenderFootprint().layout
			== IntelN100Gen12RenderTargetValidator::kYMajorUint4TransferTarget;
	const Resolver::Result resolved = transferUpload
		? Resolver::StageTransferUploadSource(input, target->Surface(),
			RenderQueueCopySampledState, RenderQueueResolveSampledRead, &context,
			preflight->sampledStaging, sizeof(preflight->sampledStaging), output)
		: stageResources(input, RenderQueueCopySampledState,
			RenderQueueResolveSampledRead, &context, preflight->sampledStaging,
			sizeof(preflight->sampledStaging), output);
	if (resolved != Resolver::kSuccess) {
		preflight->drawTrace.reason = resolved;
		preflight->drawTrace.kind = INTEL_RENDER_QUEUE_FAILURE_RESULT_ENUM;
		preflight->drawTrace.operand = evidence.gpuAddress;
		return false;
	}
	if (output.pairCount != 0) {
		if (preflight->sampledInputValid)
			return false;
		preflight->sampledInput = input;
		preflight->sampledInputValid = true;
	}
	return true;
}


static bool
RenderQueueResolveSampledResources(RenderBufferSession* session,
	RenderQueueStorage* storage, uint64 lease,
	const IntelN100Gen12RenderStreamAnalyzer::Analysis& semantic,
	RenderQueuePreflight* preflight)
{
	using Resolver = IntelN100Gen12SampledResourceResolver;
	using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;
	if (session == NULL || storage == NULL || preflight == NULL || lease == 0
		|| storage->renderTargetMetadataLease != lease
		|| storage->renderTargetMetadataCount == 0)
		return false;

	Resolver::Output& output = preflight->sampledOutput;
	preflight->sampledInput = {};
	preflight->sampledInputValid = false;
	output = {};
	output.pairs = preflight->sampledPairs;
	output.pairCapacity = Resolver::kMaxSampledPairs;
	output.records = preflight->sampledRecords;
	output.recordCapacity = Resolver::kMaxRangeRecords;
	uint32 pixelMetadataCount = 0;
	uint32 sampledStageIndex = UINT32_MAX;
	bool validatedVertex = false;
	for (uint32 i = 0; i < storage->shaderEvidenceCount; ++i) {
		const RenderQueueShaderEvidence& evidence = storage->shaderEvidence[i];
		if (evidence.stage == ShaderPolicy::kFragmentStage) {
			if (pixelMetadataCount >= storage->renderTargetMetadataCount)
				return false;
			++pixelMetadataCount;
		} else if (evidence.stage == ShaderPolicy::kVertexStage) {
			if (validatedVertex)
				return false;
			validatedVertex = true;
		} else {
			return false;
		}
		if (evidence.analysis.uniquePairCount != 0) {
			if (sampledStageIndex != UINT32_MAX)
				return false;
			sampledStageIndex = i;
		}
	}
	if (validatedVertex == semantic.IsFragmentOnlyDraw()
		|| pixelMetadataCount != storage->renderTargetMetadataCount
		|| (semantic.drawState.rectangleClear && sampledStageIndex != UINT32_MAX)
		|| (semantic.rectangleCopy.valid && sampledStageIndex == UINT32_MAX))
		return false;
	const bool rm006RawCandidate = RenderQueueIsLightingScene(preflight->staged);
	// HDC1 vertex RAW reads are admitted here only for the exact RM006 seven-op
	// form. RenderQueuePrepareStagedImage resolves ops 2-4 through the dedicated
	// lease/ticket-bound resolver before passing them to the staged planner.
	for (uint32 i = 0; i < storage->shaderEvidenceCount; ++i) {
		const auto& analysis = storage->shaderEvidence[i].analysis;
		if ((analysis.vertexRawReadSendCount != 0
				|| analysis.vertexRawReadBtiMask != 0)
			&& !rm006RawCandidate)
			return false;
	}

	// Resolve non-sampling stages first. If exactly one stage samples, run it
	// last so its resolved output remains available in heap-owned preflight
	// storage rather than being cleared by a later no-sampler stage.
	for (unsigned pass = 0; pass < 2; ++pass) {
		uint32 pixelMetadataIndex = 0;
		for (uint32 i = 0; i < storage->shaderEvidenceCount; ++i) {
			const RenderQueueShaderEvidence& evidence =
				storage->shaderEvidence[i];
			const IntelN100Gen12RenderTargetValidator::Metadata* target = NULL;
			if (evidence.stage == ShaderPolicy::kFragmentStage)
				target = &storage->renderTargetMetadata[pixelMetadataIndex++];
			const bool isSampledStage = i == sampledStageIndex;
			if ((pass == 1) != isSampledStage)
				continue;
			if (!RenderQueueResolveSampledStage(session, storage, lease,
					semantic, evidence, target, preflight, output))
				return false;
		}
	}
	return output.pairCount == 0
		? !preflight->sampledInputValid
		: preflight->sampledInputValid
			&& preflight->sampledInput.stage == output.stage;
}


static bool
RenderQueueResolveStagedRawRead(RenderBufferSession* session,
	RenderQueueStorage* storage, uint64 lease, uint64 ticket,
	const IntelN100ClientVm::ClientRange& selection,
	const void* frozenCommand, size_t frozenCommandBytes,
	size_t operationIndex, const IntelN100Gen12RenderStreamAnalyzer::Analysis& semantic,
	RenderQueuePreflight& preflight)
{
	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
	using Resolver = IntelN100Gen12RawBufferReadResolver;
	using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;
	if (operationIndex < 2 || operationIndex > 4
		|| operationIndex >= kRenderQueueMaxStagedOperations)
		return false;
	// A failed retry must invalidate both the bytes and the planner's view.
	auto& read = preflight.rawReads[operationIndex];
	read = {};
	preflight.stagedRawViews[operationIndex] = {};
	if (session == NULL || session->vm == NULL || storage == NULL
		|| storage->arena == NULL || lease == 0 || ticket == 0
		|| operationIndex >= preflight.staged.count)
		return false;
	const auto& evidence = preflight.stagedVertices[operationIndex];
	const auto& vertex = semantic.drawState.renderStages.vertex;
	const auto& sba = semantic.drawState.stateBaseAddress;
	if (evidence.programBytes == 0
		|| evidence.stage != ShaderPolicy::kVertexStage
		|| (evidence.analysis.vertexRawReadSendCount == 0
			&& evidence.analysis.vertexRawReadBtiMask == 0)
		|| !vertex.stateKnown || !vertex.enabled || !vertex.simd8DispatchEnabled)
		return false;
	read.input.shader = &evidence.analysis;
	read.input.operationIndex = (uint8_t)operationIndex;
	read.input.rootLease = lease;
	read.input.ticket = ticket;
	read.input.vertexStageActive = vertex.stateKnown && vertex.enabled
		&& vertex.simd8DispatchEnabled;
	read.input.surfaceStateBaseKnown =
		(sba.knownBaseMask & Analyzer::StateBaseAddressState::kSurfaceStateBase) != 0;
	read.input.surfaceStateBase = sba.values.surfaceState.address;
	read.input.bindingTablePointerKnown = vertex.bindingTablePointerKnown;
	read.input.bindingTablePointerOffset = vertex.bindingTablePointerOffset;
	read.input.bindingTableEntryCountKnown = vertex.stateKnown;
	read.input.bindingTableEntryCount = vertex.bindingTableEntryCount;
	// Resolver input is an alignment in bytes, not the analyzer's enum tag.
	read.input.btpAlignmentBytes = 32;
	RenderQueueRawReadContext context = {session, storage, lease, ticket,
		selection, frozenCommand, frozenCommandBytes};
	if (Resolver::Resolve(read.input, RenderQueueCopyRawReadRange, &context,
			read.bytes, sizeof(read.bytes), read.output) != Resolver::kSuccess
		|| read.output.operationIndex != operationIndex
		|| read.output.rootLease != lease || read.output.ticket != ticket)
		return false;
	read.view = {(uint8_t)operationIndex, &read.input, &read.output, read.bytes,
		sizeof(read.bytes)};
	read.valid = true;
	preflight.stagedRawViews[operationIndex] = read.view;
	return true;
}


// Retained only while walking one frozen transfer run under one lease.
// This describes a dependency, never an executable target or sampler.
using RenderQueueTransferRanges = IntelN100Gen12TransferRanges<
	IntelN100Gen12RenderStreamAnalyzer::kMaxTransfers>;

using RenderQueueTransferPayload = IntelN100Gen12TransferPayload<
	IntelN100Gen12RenderStreamAnalyzer::kMaxTransfers>;

using RenderQueueTransferState = IntelN100Gen12TransferState<
	IntelN100Gen12RenderStreamAnalyzer::kMaxTransfers>;

struct RenderQueueTransferPair : IntelN100Gen12TransferDescriptors::Frozen {
	uint32 table[2];

	// Packed UINT4 uses the ordinary target and sampler resolvers after
	// transfer inspection. Both reads must describe the same operation.
	bool Matches(const IntelN100Gen12RenderTargetValidator::Metadata& metadata,
		const RenderQueuePreflight& proof) const
	{
		const auto& output = proof.sampledOutput;
		if (output.pairCount != 1 || metadata.BindingTableEntry() != table[0]
			|| memcmp(metadata.SurfaceStateBytes(), target, sizeof(target)) != 0)
			return false;
		auto equal = [&](size_t index, const void* data, size_t bytes) {
			if (index >= output.recordCount)
				return false;
			const auto& record = output.records[index];
			return record.byteCount == bytes && bytes <= output.stagedByteCount
				&& output.stagedByteCount <= sizeof(proof.sampledStaging)
				&& record.stagingOffset <= output.stagedByteCount - bytes
				&& memcmp(proof.sampledStaging + record.stagingOffset, data, bytes) == 0;
		};
		const auto& pair = output.pairs[0];
		return equal(pair.bindingTableEntryRecord, table + 1, sizeof(table[1]))
			&& equal(pair.surfaceStateRecord, sampled, sizeof(sampled))
			&& equal(pair.samplerStateRecord, sampler, sizeof(sampler))
			&& equal(pair.borderStateRecord, border, sizeof(border));
	}
};


struct RenderQueueMipChain {
	bool hostCopy;
	bool packedUint4;
	bool StateDisjoint(uint64 handle, uint64 address, size_t bytes) const
	{
		if (handle == base.handle)
			return false;
		if (handle != source.handle)
			return true;
		// Update data and vertex/indirect records may be disjoint
		// subranges of one dynamic state allocation.
		return packedUint4 && (address < source.requestedAddress
			? bytes <= source.requestedAddress - address
			: address - source.requestedAddress >= source.requestedBytes);
	}

	RenderQueueTransferPair pair;
	IntelN100Gen12SampledResourceResolver::OwnerRange source;
	IntelN100Gen12RenderTargetValidator::OwnerRange base;
	uint32 width;
	uint32 height;
	uint32 pitch;
	uint32 level;
	uint32 qPitch;
	uint32 tilingMode;
	bool rgba;
	bool yf;
	bool inspected;
};


// Only the private transfer walk uses this destination. Keep the staging
// read distinct from the tiled image and require the full padded source
// pages, even for a suballocation starting partway through a page.
static bool
RenderQueueInspectBase(RenderQueueTargetValidationContext& context,
	const uint32 (&src)[16], const uint32 (&dst)[16], uint32 attributes,
	RenderQueueMipChain& chain)
{
	using Base = IntelN100Gen12TransferBase;
	using Typed = IntelN100Gen12TypedReadPolicy;
	const bool rgba = ((dst[0] >> 18) & 1023) == 199;
	uint64_t source, length, target, extent;
	if (attributes != (rgba ? 2u : 3u)
		|| !Base::DecodeSource(src, rgba, source, length)
		|| (src[2] != dst[2] && !IntelN100Gen12TransferYf::FitsRegion(src, dst)))
		return false;
	if (dst[0] == 0x231db000) {
		IntelN100Gen12TransferMip::Image image;
		if (!IntelN100Gen12TransferMip::DecodeBase(dst, image))
			return false;
		target = image.address;
		extent = image.bytes;
	} else if (rgba) {
		if (!IntelN100Gen12TransferYf::Decode(dst, true, 0, target, extent))
			return false;
	} else if (!Base::DecodeUint16Target(dst, target, extent))
		return false;

	const uint32 width = (src[2] & 0x3fff) + 1;
	const uint32 height = (src[2] >> 16) + 1;
	const uint32 pitch = (src[3] & 0x3ffff) + 1;
	if (length != uint64(pitch) * height || pitch != width * (rgba ? 4u : 8u))
		return false;
	Typed::SurfaceRead payload = {source, size_t(length), width, height, pitch};
	IntelN100Gen12SampledResourceResolver::OwnerRange read = {};
	IntelN100Gen12RenderTargetValidator::OwnerRange write = {};
	if (!RenderQueueResolveSampledRead(&context, source, length, read)
		|| !Typed::CoversTransferUploadPages(payload, read.allocationBase,
			read.allocationBytes)
		|| !RenderQueueResolveWritableTarget(&context, target, extent, write)
		|| write.handle == read.handle)
		return false;

	// The caller already reset the chain before freezing this pair.
	chain.source = read;
	chain.base = write;
	chain.width = rgba ? width : width * 2;
	chain.height = height;
	chain.pitch = (dst[3] & 0x3ffff) + 1;
	chain.rgba = rgba;
	chain.yf = dst[0] == 0x231d7000;
	chain.qPitch = dst[1];
	chain.tilingMode = dst[5] & ~255u;
	chain.inspected = true;
	return true;
}



static bool
RenderQueueInspectTransfer(RenderBufferSession* session, uint64 lease,
	const IntelN100Gen12RenderStreamAnalyzer::Analysis& draw,
	const RenderQueueShaderEvidence& shader, RenderQueueMipChain& chain,
	RenderQueueDrawPreflightTrace& trace)
{
	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
	using Target = IntelN100Gen12RenderTargetValidator;
	using Mip = IntelN100Gen12TransferMip;
	using State = Analyzer::StateBaseAddressState;
	const auto& effect = shader.analysis;
	const auto& pixel = draw.drawState.renderStages.pixel;
	const auto& sbe = draw.drawState.renderStages.sbe;
	const auto& sba = draw.drawState.stateBaseAddress;
	trace = {INTEL_RENDER_DRAW_SAMPLED_RESOURCES, B_BAD_DATA,
		IntelN100Gen12SampledResourceResolver::kInvalidDescriptor,
		INTEL_RENDER_QUEUE_FAILURE_RESULT_ENUM, shader.gpuAddress};
	if (!draw.IsFragmentOnlyDraw() || !draw.rectangleCopy.valid
		|| !sbe.stateKnown || effect.usesFilteredSampleLz == effect.usesSamplerLoadLz
		|| effect.renderTargetBindingMask != 1 || effect.renderTargetWriteCount != 1
		|| effect.samplerSendCount != 1 || effect.uniquePairCount != 1
		|| effect.samplerIndexMaskByBindingTable[1] != 1
		|| !pixel.bindingTablePointerKnown || pixel.bindingTableEntryCount != 2
		|| (pixel.bindingTablePointerOffset & 31) != 0
		|| !pixel.samplerPointerKnown || pixel.samplerPrefetchCount != 1
		|| (pixel.samplerStatePointerOffset & 31) != 0
		|| (sba.knownBaseMask & State::kSurfaceStateBase) == 0
		|| (sba.knownBaseMask & State::kDynamicStateBase) == 0
		|| (sba.knownSizeMask & State::kDynamicStateSize) == 0)
		return false;

	RenderQueueTargetValidationContext context = {session, lease};
	const uint64 limit = UINT64_C(1) << 48;
	auto copy = [&](uint64 base, uint64 offset, void* data, size_t bytes) {
		Target::OwnerRange range = {};
		return base < limit && offset < limit - base
			&& bytes <= limit - base - offset
			&& RenderQueueCopyTargetState(&context, base + offset, bytes, data, range);
	};
	const uint64 surfaceBase = sba.values.surfaceState.address;
	uint32 table[2], src[16], dst[16];
	if (!copy(surfaceBase, pixel.bindingTablePointerOffset, table, sizeof(table))
		|| ((table[0] | table[1]) & 63) != 0 || table[0] == table[1]
		|| !copy(surfaceBase, table[0], dst, sizeof(dst))
		|| !copy(surfaceBase, table[1], src, sizeof(src)))
		return false;

	const uint64 dynamicBase = sba.values.dynamicState.address;
	const uint64 dynamicBytes = uint64(sba.values.dynamicStateSizeUnits) << 12;
	uint8 sampler[16], border[16];
	uint32 borderOffset;
	if (dynamicBase >= limit || dynamicBytes > limit - dynamicBase
		|| dynamicBytes < sizeof(sampler)
		|| pixel.samplerStatePointerOffset > dynamicBytes - sizeof(sampler)
		|| !copy(dynamicBase, pixel.samplerStatePointerOffset, sampler, sizeof(sampler))
		|| !IntelN100Gen12TypedReadPolicy::ValidateLoadLzSampler(sampler,
			sizeof(sampler), dynamicBytes, borderOffset)
		|| !copy(dynamicBase, borderOffset, border, sizeof(border)))
		return false;

	if (effect.usesSamplerLoadLz) {
		const bool hostCopy = chain.hostCopy;
		chain = {};
		chain.hostCopy = hostCopy;
	}
	memcpy(chain.pair.table, table, sizeof(table));
	memcpy(chain.pair.target, dst, sizeof(dst));
	memcpy(chain.pair.sampled, src, sizeof(src));
	memcpy(chain.pair.sampler, sampler, sizeof(sampler));
	memcpy(chain.pair.border, border, sizeof(border));
	if (effect.usesSamplerLoadLz) {
		const uint32 format = (dst[0] >> 18) & 1023;
		if (format == 2 && chain.hostCopy) {
			using Descriptors = IntelN100Gen12TransferDescriptors;
			uint64_t source, length, target, extent;
			const bool linearCopy = src[0] == 0x20094000 && dst[0] == 0x20094000;
			if (sbe.outputAttributeCount != (linearCopy ? 2 : 3) || src[2] != dst[2]
				|| !Descriptors::Uint4View(src, source, length)
				|| !Descriptors::Uint4View(dst, target, extent)
				|| !RenderQueueResolveSampledRead(&context, source, length, chain.source)
				|| !RenderQueueResolveWritableTarget(&context, target, extent, chain.base)
				|| chain.base.handle == chain.source.handle)
				return false;
			chain.width = ((src[2] & 0x3fff) + 1) * (linearCopy ? 1 : 4);
			chain.height = (src[2] >> 16) + 1;
			chain.pitch = (dst[3] & 0x3ffff) + 1;
			chain.packedUint4 = chain.inspected = true;
			return true;
		}
		if (format != 199 && format != 131)
			return true; // Continue through the standard copy resolver.
		return RenderQueueInspectBase(context, src, dst,
			sbe.outputAttributeCount, chain);
	}

	if (sbe.outputAttributeCount != 2)
		return false;
	Mip::Pair pair = {};
	if (chain.yf) {
		using Yf = IntelN100Gen12TransferYf;
		pair.level = chain.level + 1;
		if (dst[1] != chain.qPitch || (dst[5] & ~255u) != chain.tilingMode
			|| !Yf::DecodePair(src, dst, pair.level, pair.image.address, pair.image.bytes))
			return false;
		pair.image.width = (dst[2] & 0x3fff) + 1;
		pair.image.height = (dst[2] >> 16) + 1;
		pair.image.pitch = (dst[3] & 0x3ffff) + 1;
	} else if (!Mip::Decode(src, dst, pair))
		return false;

	if (pair.level != chain.level + 1
		|| pair.image.address != chain.base.requestedAddress
		|| pair.image.width != chain.width || pair.image.height != chain.height
		|| pair.image.pitch != chain.pitch || pair.image.bytes < chain.base.requestedBytes)
		return false;

	// Resolve both access modes over the entire tiled footprint. An equal
	// handle alone would also match unrelated images in the same buffer.
	Target::OwnerRange write = {};
	IntelN100Gen12SampledResourceResolver::OwnerRange read = {};
	if (!RenderQueueResolveWritableTarget(&context, pair.image.address,
			pair.image.bytes, write)
		|| !RenderQueueResolveSampledRead(&context, pair.image.address,
			pair.image.bytes, read)
		|| write.handle != chain.base.handle || read.handle != write.handle
		|| write.allocationBase != chain.base.allocationBase
		|| write.allocationBytes != chain.base.allocationBytes
		|| read.allocationBase != write.allocationBase
		|| read.allocationBytes != write.allocationBytes) {
		trace.reason = IntelN100Gen12SampledResourceResolver::kInvalidOwnerRange;
		return false;
	}
	chain.base = write;
	chain.level = pair.level;
	chain.inspected = true;
	return true;
}



static bool
RenderQueueValidateDrawShaders(RenderBufferSession* session,
	RenderQueueStorage* storage, uint64 lease,
	const IntelN100Gen12RenderStreamAnalyzer::Analysis& semantic,
	RenderQueuePreflight* preflight,
	RenderQueueTwoPassSources::ShaderBytes* validated = NULL,
	IntelN100Gen12RenderTargetValidator::Metadata* secondTarget = NULL,
	RenderQueueMipChain* transfer = NULL)
{
	using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;
	if (preflight == NULL)
		return false;
	RenderQueueDrawPreflightTrace& trace = preflight->drawTrace;
	trace = {INTEL_RENDER_DRAW_STAGE_STATE, B_BAD_DATA, 0,
		INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, 0};
	if (session == NULL || storage == NULL || lease == 0)
		return false;
	RenderQueueClearPreflightEvidence(storage);
	const IntelN100Gen12RenderStageState::State& stages =
		semantic.drawState.renderStages;
	const bool fragmentOnly = semantic.IsFragmentOnlyDraw();
	if (!stages.vertex.stateKnown || stages.vertex.enabled == fragmentOnly
		|| (!fragmentOnly && !stages.vertex.simd8DispatchEnabled)
		|| !stages.pixel.stateKnown || !stages.pixel.active
		|| stages.pixel.dualSimd8Enabled)
		return false;

	storage->shaderEvidenceCount = 0;
	if (!fragmentOnly) {
		trace.operation = INTEL_RENDER_DRAW_VERTEX_PROGRAM;
		trace.operand = stages.vertex.kernelStartPointer;
		if (!RenderQueueValidateShaderSpan(session, storage, lease, semantic,
				stages.vertex.kernelStartPointer, ShaderPolicy::kVertexStage,
				storage->shaderEvidence[storage->shaderEvidenceCount], trace,
				validated != NULL ? validated->vertex : NULL))
			return false;
		++storage->shaderEvidenceCount;
	}

	bool scannedPixelVariant = false;
	for (unsigned variant = 0; variant < 3; ++variant) {
		if (!stages.pixel.dispatchEnabled[variant])
			continue;
		if (storage->shaderEvidenceCount
			>= sizeof(storage->shaderEvidence) / sizeof(storage->shaderEvidence[0]))
			return false;
		trace.operation = INTEL_RENDER_DRAW_PIXEL_PROGRAM;
		trace.operand = stages.pixel.kernelStartPointer[variant];
		if (!RenderQueueValidateShaderSpan(session, storage, lease, semantic,
				stages.pixel.kernelStartPointer[variant],
				ShaderPolicy::kFragmentStage,
				storage->shaderEvidence[storage->shaderEvidenceCount], trace,
				validated != NULL ? validated->fragment : NULL, transfer != NULL))
			return false;
		++storage->shaderEvidenceCount;
		scannedPixelVariant = true;
	}
	if (!scannedPixelVariant)
		return false;
	if (transfer != NULL) {
		transfer->inspected = false;
		if (storage->shaderEvidenceCount != 1
			|| !RenderQueueInspectTransfer(session, lease, semantic,
				storage->shaderEvidence[0], *transfer, trace))
			return false;
		if (transfer->inspected)
			return true;
	}
	trace.operation = INTEL_RENDER_DRAW_COLOR_TARGET;
	trace.operand = stages.pixel.bindingTablePointerOffset;
	if (!RenderQueueValidateDrawRenderTargets(session, storage, lease, semantic,
			trace, secondTarget, transfer != NULL))
		return false;
	trace.operation = INTEL_RENDER_DRAW_SAMPLED_RESOURCES;
	trace.operand = 0;
	return RenderQueueResolveSampledResources(session, storage, lease,
		semantic, preflight);
}


// CPU-only validation metadata. None of these objects is mapped to the GPU;
// arena slots, VM leases and backing remain subject to queue retirement.
struct RenderQueueOwnerSnapshotContext {
	RenderBufferSession* session;
	uint64 lease;
	const IntelN100Gen12RenderTargetValidator::Metadata* target;
	RenderQueuePreflight* preflight;
	IntelN100SubmissionArena* arena;
	uint64 ticket;
	RenderQueueTwoPassSources* frozenSources = NULL;
	RenderQueueStorage* storage = NULL;
	RenderQueueRawReadContext rawRead = {};
};

static bool
RenderQueueStageDepthPixels(void* context,
	const RenderQueueDepthAttachment::Attachment& attachment,
	const IntelN100Gen12OwnerSnapshot::ResourceRange& resource)
{
	const auto* snapshot = (const RenderQueueOwnerSnapshotContext*)context;
	if (snapshot == NULL)
		return false;
	const auto* raw = &snapshot->rawRead;
	if (raw->session == NULL || raw->session->vm == NULL || raw->storage == NULL
		|| raw->storage->arena == NULL || raw->lease == 0 || raw->ticket == 0
		|| snapshot->preflight == NULL
		|| snapshot->preflight->depth.rootLease != raw->lease
		|| snapshot->preflight->depth.ticket != raw->ticket
		|| raw->storage->arena->StateFor(raw->ticket)
			!= IntelN100SubmissionArena::Staged
		|| !raw->session->vm->RootLeaseAllowsAccess(raw->lease))
		return false;
	const void* frozen = NULL;
	size_t frozenBytes = 0;
	if (!raw->storage->arena->GetSnapshot(*raw->session->vm, raw->lease,
			raw->ticket, raw->selection, &frozen, &frozenBytes)
		|| frozen != raw->frozenCommand || frozenBytes != raw->frozenCommandBytes)
		return false;
	for (uint32 i = 0; i < raw->storage->drawSegmentCount; ++i) {
		const auto& segment = raw->storage->drawSegments[i];
		if (segment.cpuAddress != resource.ownerCpu
			|| segment.gpuAddress != resource.ownerGpu
			|| segment.logicalBytes != resource.byteSize
			|| segment.mappingBytes != resource.mappingBytes
			|| segment.gpuWrites != resource.gpuWrites || !segment.bound
			|| segment.command)
			continue;
		const auto* frozenSources = snapshot->frozenSources;
		const auto* frozenDepth = frozenSources != NULL
			? frozenSources->Find(attachment.base, attachment.bytes) : NULL;
		if (snapshot->preflight->stagedPlan.depth == 0
			|| snapshot->preflight->stagedPlan.depth
				>= snapshot->preflight->stagedPlan.spanCount)
			return false;
		const auto& planned = snapshot->preflight->stagedPlan.spans[
			snapshot->preflight->stagedPlan.depth];
		if (frozenDepth == NULL || frozenDepth->bytes != attachment.bytes
			|| frozenSources == NULL || !frozenSources->sealed
			|| frozenSources->bytes == NULL || frozenDepth->offset > frozenSources->used
			|| frozenDepth->bytes > frozenSources->used - frozenDepth->offset
			|| frozenSources->arena != raw->storage->arena
			|| frozenSources->vm != raw->session->vm
			|| frozenSources->lease != raw->lease
			|| frozenSources->ticket != raw->ticket
			|| resource.kind != IntelN100Gen12OwnerSnapshot::kDepthAttachment
			|| planned.kind != resource.kind || planned.sourceGpu != resource.sourceGpu
			|| planned.sourceBytes != resource.sourceBytes
			|| planned.logicalBytes != resource.byteSize
			|| planned.mappingBytes != resource.mappingBytes
			|| planned.imageOffset > raw->storage->drawMappingBytes
			|| planned.mappingBytes > raw->storage->drawMappingBytes - planned.imageOffset
			|| planned.imageOffset > UINT64_MAX - raw->storage->drawGpu
			|| resource.ownerCpu != (uint8*)raw->storage->drawAddress + planned.imageOffset
			|| resource.ownerGpu != raw->storage->drawGpu + planned.imageOffset
			|| resource.sourceGpu != attachment.base
			|| resource.sourceBytes != attachment.bytes
			|| resource.ownerCpu != segment.cpuAddress
			|| resource.ownerGpu != segment.gpuAddress
			|| resource.byteSize != segment.logicalBytes
			|| resource.mappingBytes != segment.mappingBytes
			|| resource.gpuWrites != segment.gpuWrites)
			return false;
		memcpy(resource.ownerCpu, frozenSources->bytes + frozenDepth->offset,
			attachment.bytes);
		return raw->session->vm->RootLeaseAllowsAccess(raw->lease)
			&& raw->storage->arena->StateFor(raw->ticket)
				== IntelN100SubmissionArena::Staged;
	}
	return false;
}

static bool
RenderQueueCopyOwnerRange(void* context, uint64 gpuAddress, size_t byteCount,
	void* destination)
{
	RenderQueueOwnerSnapshotContext* snapshot =
		(RenderQueueOwnerSnapshotContext*)context;
	if (snapshot == NULL || snapshot->session == NULL
		|| snapshot->session->vm == NULL || snapshot->lease == 0
		|| snapshot->preflight == NULL || snapshot->arena == NULL)
		return false;
	const auto& staged = snapshot->preflight->staged;
	bool selectedIndices = false;
	const size_t count = staged.count != 0 ? staged.count : 1;
	if (count > sizeof(staged.operations) / sizeof(staged.operations[0]))
		return false;
	for (size_t i = 0; i < count; ++i) {
		const auto& draw = staged.count != 0 ? staged.operations[i]
			: snapshot->preflight->analysis.drawState;
		const auto& range = draw.indexRange;
		if (draw.indexed && range.byteSize != 0 && byteCount != 0
			&& (gpuAddress >= range.gpuAddress
				? gpuAddress - range.gpuAddress < range.byteSize
				: range.gpuAddress - gpuAddress < byteCount)) {
			// Any intersection must match the complete frozen selection.
			selectedIndices = true;
			break;
		}
	}
	return snapshot->arena->CopyRenderResource(*snapshot->session->vm, snapshot->lease,
		snapshot->ticket, gpuAddress, byteCount, destination, selectedIndices);
}

static bool
RenderQueueCaptureTwoPassSources(RenderQueueOwnerSnapshotContext& snapshot,
	const IntelN100ClientVm::ClientRange& selection,
	const IntelN100Gen12OwnerSnapshot::ShaderSpan (&vertices)[kRenderQueueMaxStagedOperations],
	const IntelN100Gen12OwnerSnapshot::ShaderSpan (&fragments)[kRenderQueueMaxStagedOperations])
{
	using Sources = RenderQueueTwoPassSources;
	using Policy = Sources::Snapshot::DrawDynamicPolicy;
	if (snapshot.frozenSources == NULL || snapshot.session == NULL
		|| snapshot.session->vm == NULL || snapshot.preflight == NULL
		|| snapshot.arena == NULL || snapshot.lease == 0 || snapshot.ticket == 0)
		return false;
	Sources& frozen = *snapshot.frozenSources;
	const auto& staged = snapshot.preflight->staged;
	const bool paired = staged.pairedReadback;
	const auto& plan = snapshot.preflight->stagedPlan;
	const auto& pairedPlan = snapshot.preflight->pairedReadbackPlan;
	const size_t spanCount = paired ? pairedPlan.spanCount : plan.spanCount;
	const size_t imageMappingBytes = paired ? pairedPlan.imageMappingBytes : plan.imageMappingBytes;
	const uint64 sourceCommandGpu = paired ? pairedPlan.sourceCommandGpu : plan.sourceCommandGpu;
	const size_t plannedCommandBytes = paired ? pairedPlan.commandBytes : plan.commandBytes;
	if ((!paired && (!(plan.twoPass && staged.twoPass)
			&& !(staged.attachmentOnly && !plan.twoPass)))
		|| (paired && (pairedPlan.lease != snapshot.lease
			|| pairedPlan.ticket != snapshot.ticket || pairedPlan.spanCount == 0))
		|| staged.count != staged.ExpectedCount() || spanCount == 0
		|| spanCount > Sources::Snapshot::kMaxResources || frozen.bytes != NULL
		|| frozen.count != 0 || imageMappingBytes == 0)
		return false;
	const void* command = NULL;
	size_t commandBytes = 0;
	if (selection.requestedAddress != sourceCommandGpu
		|| !snapshot.arena->GetSnapshot(*snapshot.session->vm, snapshot.lease,
			snapshot.ticket, selection, &command, &commandBytes)
		|| commandBytes != plannedCommandBytes)
		return false;
	frozen.capacity = imageMappingBytes;
	frozen.vm = snapshot.session->vm;
	frozen.arena = snapshot.arena;
	frozen.lease = snapshot.lease;
	frozen.ticket = snapshot.ticket;
	frozen.selection = selection;
	frozen.pairedReadback = paired;
	if (paired) {
		for (size_t i = 0; i < 2; ++i) {
			const auto& saved = i == 0 ? snapshot.preflight->firstSample
				: snapshot.preflight->textureSample;
			const auto& payload = pairedPlan.sampled[i].payloads[0];
			if (saved.operationIndex != i || saved.lease != snapshot.lease
				|| saved.ticket != snapshot.ticket || pairedPlan.lease != saved.lease
				|| pairedPlan.ticket != saved.ticket || pairedPlan.operations[i].sampledSourceSpan == 0
				|| pairedPlan.operations[i].sampledSourceSpan >= pairedPlan.spanCount
				|| pairedPlan.spans[pairedPlan.operations[i].sampledSourceSpan].sourceGpu
					!= payload.sourceGpu
				|| pairedPlan.spans[pairedPlan.operations[i].sampledSourceSpan].sourceBytes
					!= payload.byteSize)
				return false;
			frozen.pairedSourceGpu[i] = payload.sourceGpu;
			frozen.pairedSourceBytes[i] = payload.byteSize;
			frozen.pairedOperationIndex[i] = saved.operationIndex;
			frozen.pairedLease[i] = saved.lease;
			frozen.pairedTicket[i] = saved.ticket;
		}
	}
	// The command is frozen by the arena and RAW transforms by the resolver.
	// Capture the remaining sources under that same ticket.
	for (size_t i = 1; i < spanCount; ++i) {
		const auto& span = paired ? pairedPlan.spans[i] : plan.spans[i];
		if (span.kind != Sources::Snapshot::kRawBufferRead && span.sourceBytes != 0
			&& !frozen.Add(span.sourceGpu, span.sourceBytes))
			return false;
	}
	if (staged.cpsPointer.valid && !frozen.Add(staged.cpsAddress, IntelN100Gen12CpsGroup::kGroupBytes))
		return false;
	for (size_t i = 0; i < staged.count; ++i) {
		const auto& draw = staged.operations[i];
		for (size_t kind = 0; kind < Policy::kCount; ++kind) {
			const auto& ref = draw.dynamicState.references[kind];
			if (ref.location.valid && !frozen.Add(ref.address, Policy::Describe((Policy::Kind)kind).bytes))
				return false;
		}
		for (const auto& push : draw.pushConstants) {
			if (!push.valid)
				continue;
			for (size_t slot = 0; slot < Sources::Analyzer::PushConstantPolicy::kSlotCount; ++slot) {
				const auto& range = push.packet.ranges[slot];
				if (push.packet.externalHandles[slot] != 0) {
					IntelN100ClientVm::ClientRange binding = {};
					if (!frozen.vm->ResolveClientRangeForSnapshot(frozen.lease,
							range.address, range.bytes, false, binding)
						|| binding.handle != push.packet.externalHandles[slot])
						return false;
					auto overlaps = [&](uint64 address, size_t bytes) {
						return bytes != 0 && (range.address <= address
							? address - range.address < range.bytes
							: range.address - address < bytes);
					};
					if (overlaps(selection.requestedAddress, selection.requestedBytes))
						return false;
					for (size_t j = 0; j < spanCount; ++j) {
						const auto& span = paired ? pairedPlan.spans[j] : plan.spans[j];
						if (span.gpuWrites && overlaps(span.sourceGpu, span.logicalBytes))
							return false;
					}
				}
				if (range.bytes != 0 && !frozen.Add(range.address, range.bytes))
					return false;
			}
		}
	}
	// The submit lock serializes transient reservations. The owner image
	// is allocated while the frozen source object and packed bytes are live.
	if (frozen.count == 0 || frozen.used == 0
		|| frozen.used > SIZE_MAX - sizeof(Sources)
		|| imageMappingBytes > SIZE_MAX - sizeof(Sources) - frozen.used
		|| !IntelN100PinnedVmBudget::CanReserve(snapshot.session->vmPinnedBytes,
			sRenderVmPinnedBytes, sizeof(Sources) + frozen.used + imageMappingBytes,
			RenderBufferPhysicalBytes()))
		return false;
	frozen.bytes = (uint8*)malloc(frozen.used);
	if (frozen.bytes == NULL)
		return false;
	for (size_t i = 0; i < frozen.count; ++i) {
		const auto& range = frozen.entries[i];
		if (!RenderQueueCopyOwnerRange(&snapshot, range.address, range.bytes,
				frozen.bytes + range.offset))
			return false;
	}
	for (size_t i = 0; i < staged.count; ++i) {
		if (staged.sceneDepthClear && i == 0)
			continue;
		if (fragments[i].effects == NULL
			|| !frozen.Matches(fragments[i], frozen.shaders[i].fragment)
			|| (vertices[i].effects != NULL && !frozen.Matches(vertices[i], frozen.shaders[i].vertex)))
			return false;
	}
	frozen.sealed = true;
	return true;
}


static bool
RenderQueueHasFrozenTwoPassSources(const RenderQueueOwnerSnapshotContext* snapshot)
{
	if (snapshot == NULL || snapshot->session == NULL || snapshot->session->vm == NULL
		|| snapshot->preflight == NULL || snapshot->arena == NULL
		|| snapshot->frozenSources == NULL || snapshot->lease == 0 || snapshot->ticket == 0)
		return false;
	const auto& frozen = *snapshot->frozenSources;
	const void* command = NULL;
	size_t commandBytes = 0;
	if (!frozen.sealed || frozen.bytes == NULL || frozen.count == 0 || frozen.used == 0
		|| frozen.used > frozen.capacity || frozen.arena != snapshot->arena || frozen.vm != snapshot->session->vm
		|| frozen.lease != snapshot->lease || frozen.ticket != snapshot->ticket
		|| !frozen.arena->GetSnapshot(*frozen.vm, frozen.lease, frozen.ticket, frozen.selection,
			&command, &commandBytes) || command == NULL
		|| commandBytes != frozen.selection.requestedBytes)
		return false;
	if (!frozen.pairedReadback && (frozen.selection.requestedAddress
			!= snapshot->preflight->stagedPlan.sourceCommandGpu
		|| commandBytes != snapshot->preflight->stagedPlan.commandBytes))
		return false;
	if (frozen.pairedReadback) {
		if (snapshot->preflight == NULL || !snapshot->preflight->staged.pairedReadback)
			return false;
		const auto& plan = snapshot->preflight->pairedReadbackPlan;
		if (plan.lease != frozen.lease || plan.ticket != frozen.ticket)
			return false;
		for (size_t i = 0; i < 2; ++i) {
			const auto& saved = i == 0 ? snapshot->preflight->firstSample
				: snapshot->preflight->textureSample;
			if (frozen.pairedOperationIndex[i] != i || saved.operationIndex != i
				|| frozen.pairedLease[i] != snapshot->lease || frozen.pairedTicket[i] != snapshot->ticket
				|| saved.lease != snapshot->lease || saved.ticket != snapshot->ticket
				|| plan.operations[i].sampledSourceSpan == 0
				|| plan.operations[i].sampledSourceSpan >= plan.spanCount
				|| frozen.pairedSourceGpu[i] != plan.sampled[i].payloads[0].sourceGpu
				|| frozen.pairedSourceBytes[i] != plan.sampled[i].payloads[0].byteSize
				|| frozen.Find(frozen.pairedSourceGpu[i], frozen.pairedSourceBytes[i]) == NULL)
				return false;
		}
	}
	return frozen.sealed && frozen.arena == snapshot->arena && frozen.vm == snapshot->session->vm
		&& frozen.lease == snapshot->lease && frozen.ticket == snapshot->ticket;
}

static bool
RenderQueueCopyFrozenTwoPassRange(void* context, uint64 address, size_t length, void* output)
{
	const auto* snapshot = (const RenderQueueOwnerSnapshotContext*)context;
	if (output == NULL || !RenderQueueHasFrozenTwoPassSources(snapshot))
		return false;
	const auto& frozen = *snapshot->frozenSources;
	if (address == frozen.selection.requestedAddress
		&& length == frozen.selection.requestedBytes) {
		const void* command = NULL;
		size_t commandBytes = 0;
		if (!frozen.arena->GetSnapshot(*frozen.vm, frozen.lease,
				frozen.ticket, frozen.selection, &command, &commandBytes)
			|| command == NULL || commandBytes != length)
			return false;
		memcpy(output, command, length);
		return true;
	}
	const auto* span = frozen.Find(address, length);
	if (span == NULL)
		return false;
	memcpy(output, frozen.bytes + span->offset, length);
	return true;
}


static bool
RenderQueueOwnerRangeCheck(void* context, uint64 gpuAddress, size_t byteCount)
{
	const IntelN100Gen12OwnerSnapshot::OwnerImage* image =
		(const IntelN100Gen12OwnerSnapshot::OwnerImage*)context;
	if (image == NULL || byteCount == 0)
		return false;
	for (size_t i = 0; i < image->resourceCount; ++i) {
		const IntelN100Gen12OwnerSnapshot::ResourceRange& range =
			image->resources[i];
		if (range.kind != IntelN100Gen12OwnerSnapshot::kPostSyncScratch
			&& gpuAddress >= range.ownerGpu
			&& gpuAddress - range.ownerGpu <= range.byteSize
			&& byteCount <= range.byteSize - (size_t)(gpuAddress - range.ownerGpu))
			return true;
	}
	return false;
}

static bool
RenderQueueReadOwnerIndexSnapshot(void* context, uint64 gpuAddress,
	size_t byteCount, const uint8*& bytes, size_t& copiedBytes)
{
	const IntelN100Gen12OwnerSnapshot::OwnerImage* image =
		(const IntelN100Gen12OwnerSnapshot::OwnerImage*)context;
	bytes = NULL;
	copiedBytes = 0;
	if (image == NULL || byteCount == 0)
		return false;
	for (size_t i = 0; i < image->resourceCount; ++i) {
		const IntelN100Gen12OwnerSnapshot::ResourceRange& range =
			image->resources[i];
		if (range.kind != IntelN100Gen12OwnerSnapshot::kIndexBuffer
			|| range.ownerCpu == NULL
			|| gpuAddress < range.ownerGpu
			|| gpuAddress - range.ownerGpu > range.byteSize
			|| byteCount > range.byteSize
				- (size_t)(gpuAddress - range.ownerGpu))
			continue;
		bytes = (const uint8*)range.ownerCpu
			+ (size_t)(gpuAddress - range.ownerGpu);
		copiedBytes = byteCount;
		return true;
	}
	return false;
}

static bool
RenderQueueRevalidateOwnerImage(void* context,
	const IntelN100Gen12OwnerSnapshot::OwnerImage& image,
	const uint32* command, size_t commandBytes)
{
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
	RenderQueueOwnerSnapshotContext* snapshot =
		(RenderQueueOwnerSnapshotContext*)context;
	if (snapshot == NULL || snapshot->preflight == NULL
		|| snapshot->target == NULL || command == NULL
		|| commandBytes == 0 || commandBytes != image.commandBytes
		|| (commandBytes & 3) != 0
		|| image.resourceCount < 5 || image.resourceCount > Snapshot::kMaxResources)
		return false;
	const Analyzer::ScratchWrites& expected =
		snapshot->preflight->analysis.scratchWrites;
	uint64 scratchAddress = 0;
	for (size_t i = 0; i < image.resourceCount; ++i) {
		const Snapshot::ResourceRange& range = image.resources[i];
		if (range.kind != Snapshot::kPostSyncScratch)
			continue;
		if (scratchAddress != 0 || expected.count == 0 || !range.gpuWrites
			|| range.ownerGpu == 0 || (range.ownerGpu & 4095) != 0
			|| range.ownerCpu == NULL || range.byteSize != sizeof(uint64)
			|| range.mappingBytes != 4096 || range.sourceGpu != expected.address
			|| range.sourceBytes != sizeof(uint64))
			return false;
		scratchAddress = range.ownerGpu;
	}
	if ((scratchAddress != 0) != (expected.count != 0))
		return false;

	Analyzer::BatchView view = {image.gpuBase, command, commandBytes};
	Analyzer::Analysis& analysis = snapshot->preflight->revalidated;
	if (Analyzer::Analyze(&view, 1, RenderQueueOwnerRangeCheck,
			(void*)&image, snapshot->preflight->workspace, analysis, NULL,
			Analyzer::RenderStageState::kBtpAlignment32Byte,
			RenderQueueReadOwnerIndexSnapshot, (void*)&image, scratchAddress)
			!= Analyzer::Success
		|| !analysis.IsSingleTypedDraw()
		|| analysis.drawState.rectangleClear
			!= snapshot->preflight->analysis.drawState.rectangleClear
		|| analysis.rectangleCopy.valid != snapshot->preflight->analysis.rectangleCopy.valid
		|| (analysis.rectangleCopy.valid && analysis.rectangleCopy.dwordOffset
			!= snapshot->preflight->analysis.rectangleCopy.dwordOffset)
		|| analysis.drawState.fetchRangeCount == 0
		|| analysis.scratchWrites.count != expected.count
		|| analysis.drawState.vertexUrbEntryBytes
			!= snapshot->preflight->analysis.drawState.vertexUrbEntryBytes)
		return false;
	for (size_t i = 0; i < expected.count; ++i) {
		const Analyzer::SourceLocation& actual =
			analysis.scratchWrites.destinations[i];
		if (!expected.destinations[i].valid || !actual.valid
			|| actual.segmentIndex != expected.destinations[i].segmentIndex
			|| actual.dwordOffset != expected.destinations[i].dwordOffset)
			return false;
	}
	if (!Snapshot::ValidateDrawInstructionBounds(image, analysis)
		|| !Snapshot::ValidateDrawDynamicRelocations(image, snapshot->preflight->drawPlan,
			snapshot->preflight->analysis, analysis))
		return false;
	if (snapshot->preflight->drawPlan.sampled.enabled)
		return Snapshot::ValidateSampledRelocations(image,
			snapshot->preflight->drawPlan, *snapshot->target, analysis);
	const Snapshot::ResourceRange* targetRange = NULL;
	const Snapshot::ResourceRange* surfaceRange = NULL;
	const Snapshot::ResourceRange* tableRange = NULL;
	for (size_t i = 0; i < image.resourceCount; ++i) {
		const Snapshot::ResourceRange& range = image.resources[i];
		if (range.kind == Snapshot::kRenderTarget) {
			if (targetRange != NULL || !range.gpuWrites)
				return false;
			targetRange = &range;
		} else if (range.gpuWrites && range.kind != Snapshot::kPostSyncScratch) {
			return false;
		}
		if (range.kind == Snapshot::kSurfaceState) {
			if (surfaceRange != NULL)
				return false;
			surfaceRange = &range;
		}
		if (range.kind == Snapshot::kBindingTable) {
			if (tableRange != NULL)
				return false;
			tableRange = &range;
		}
	}
	if (targetRange == NULL || surfaceRange == NULL || tableRange == NULL)
		return false;
	using TargetValidator = IntelN100Gen12RenderTargetValidator;
	if (!TargetValidator::ValidateRelocatedTargetDescriptor(*snapshot->target,
			(const uint8*)surfaceRange->ownerCpu, surfaceRange->byteSize,
			targetRange->ownerGpu, targetRange->byteSize))
		return false;
	if (surfaceRange->ownerGpu < tableRange->ownerGpu)
		return false;
	const uint64 ownerSurfaceOffset = surfaceRange->ownerGpu
		- tableRange->ownerGpu;
	if (ownerSurfaceOffset > UINT32_C(0xffffffc0)
		|| (ownerSurfaceOffset & 63) != 0
		|| snapshot->target->BindingTableIndex() >= tableRange->byteSize
			/ sizeof(uint32))
		return false;
	const uint32 entry = *(const uint32*)((const uint8*)tableRange->ownerCpu
		+ snapshot->target->BindingTableIndex() * sizeof(uint32));
	if (entry != (uint32)ownerSurfaceOffset)
		return false;
	const Analyzer::StateBaseAddressState& sba = analysis.drawState.stateBaseAddress;
	const Analyzer::RenderStageState::State& stages = analysis.drawState.renderStages;
	const bool rectangleClear = analysis.drawState.rectangleClear;
	if (sba.values.instruction.address != image.gpuBase
		|| !stages.vertex.stateKnown || stages.vertex.enabled == rectangleClear
		|| !stages.pixel.stateKnown || !stages.pixel.active)
		return false;
	unsigned pixelVariant = 0;
	unsigned pixelVariantCount = 0;
	for (unsigned i = 0; i < 3; ++i) {
		if (stages.pixel.dispatchEnabled[i]) {
			pixelVariant = i;
			++pixelVariantCount;
		}
	}
	if (pixelVariantCount != 1)
		return false;
	bool vertex = false;
	bool fragment = false;
	for (size_t i = 0; i < image.resourceCount; ++i) {
		const Snapshot::ResourceRange& range = image.resources[i];
		IntelN100Gen12ShaderEffectPolicy::Analysis effects = {};
		if (range.kind == Snapshot::kVertexShader) {
			if (rectangleClear || vertex || !sba.MatchesInstructionAddress(
					stages.vertex.kernelStartPointer, range.ownerGpu)
				|| IntelN100Gen12ShaderEffectPolicy::AnalyzeVertex(
					range.ownerCpu, range.byteSize, effects)
				!= IntelN100Gen12ShaderEffectPolicy::Success
				|| effects.samplerSendCount != 0 || effects.samplerIndexMask != 0
				|| !IntelN100Gen12ShaderEffectPolicy::FitsVertexUrbEntry(
					effects, analysis.drawState.vertexUrbEntryBytes))
				return false;
			vertex = true;
		} else if (range.kind == Snapshot::kFragmentShader) {
			if (fragment || !sba.MatchesInstructionAddress(
					stages.pixel.kernelStartPointer[pixelVariant], range.ownerGpu)
				|| IntelN100Gen12ShaderEffectPolicy::Analyze(
					range.ownerCpu, range.byteSize,
					IntelN100Gen12ShaderEffectPolicy::kFragmentStage, effects)
				!= IntelN100Gen12ShaderEffectPolicy::Success
				|| effects.samplerSendCount != 0 || effects.samplerIndexMask != 0
				|| effects.renderTargetBindingMask
					!= (UINT32_C(1) << snapshot->target->BindingTableIndex()))
				return false;
			fragment = true;
		}
	}
	return vertex != rectangleClear && fragment;
}


static bool
RenderQueueRevalidateStagedImage(void* context,
	const IntelN100Gen12OwnerSnapshot::OwnerImage& image,
	const uint32* command, size_t commandBytes)
{
	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	const auto* snapshot = (const RenderQueueOwnerSnapshotContext*)context;
	if (snapshot == NULL || snapshot->preflight == NULL)
		return false;
	RenderQueuePreflight& preflight = *snapshot->preflight;
	if (preflight.staged.pairedReadback) {
		const auto& pair = preflight.pairedReadbackPlan;
		if (pair.lease != snapshot->lease || pair.ticket != snapshot->ticket
			|| pair.scratch == 0 || pair.scratch > image.resourceCount
			|| image.lifetimeToken != snapshot->lease || !RenderQueueHasFrozenTwoPassSources(snapshot)) {
			return false;
		}
		const Analyzer::BatchView pairView = {image.gpuBase, command, commandBytes};
		if (Analyzer::AnalyzePairedReadbacks(pairView, RenderQueueOwnerRangeCheck,
				(void*)&image, preflight.workspace, preflight.stagedRevalidated, NULL,
				Analyzer::RenderStageState::kBtpAlignment32Byte,
				image.resources[pair.scratch - 1].ownerGpu) != Analyzer::Success
			|| !preflight.stagedRevalidated.HasCompletePairedReadbacks()
			|| preflight.stagedRevalidated.count != preflight.staged.count) {
			return false;
		}
		for (size_t i = 0; i < 2; ++i) {
			const size_t sourceIndex = pair.operations[i].sampledSourceSpan;
			if (sourceIndex == 0 || sourceIndex > image.resourceCount)
				return false;
			const auto& source = image.resources[sourceIndex - 1];
			const auto* frozen = snapshot->frozenSources->Find(source.sourceGpu, source.sourceBytes);
			if (source.kind != Snapshot::kSampledImage || source.gpuWrites
				|| source.ownerCpu == NULL || frozen == NULL
				|| frozen->address != pair.sampled[i].payloads[0].sourceGpu
				|| frozen->bytes != pair.sampled[i].payloads[0].byteSize
				|| memcmp(source.ownerCpu,
					snapshot->frozenSources->bytes + frozen->offset, frozen->bytes) != 0) {
				return false;
			}
			auto sameLocation = [](const Analyzer::SourceLocation& left,
					const Analyzer::SourceLocation& right) {
				return left.valid == right.valid && (!left.valid
					|| (left.segmentIndex == right.segmentIndex
						&& left.dwordOffset == right.dwordOffset));
			};
			if (!sameLocation(preflight.staged.copySync[i].renderFlush,
					preflight.stagedRevalidated.copySync[i].renderFlush)
				|| !sameLocation(preflight.staged.copySync[i].textureInvalidate,
					preflight.stagedRevalidated.copySync[i].textureInvalidate)
				|| !sameLocation(preflight.staged.copySync[i].fetchSync,
					preflight.stagedRevalidated.copySync[i].fetchSync)) {
				return false;
			}
		}
		const bool valid = Snapshot::ValidateStagedPairedReadbackRelocations(image, pair,
			preflight.staged, preflight.stagedRevalidated, preflight.stagedTargets);
		return valid;
	}
	const auto& plan = preflight.stagedPlan;
	if (preflight.staged.sceneDepthClear
		&& (!preflight.depthSequenceValid
			|| preflight.depth.rootLease != snapshot->lease
			|| preflight.depth.ticket != snapshot->ticket))
		return false;
	if (plan.scratch == 0 || plan.scratch > image.resourceCount)
		return false;
	const auto& scratch = image.resources[plan.scratch - 1];
	if (scratch.kind != Snapshot::kPostSyncScratch || !scratch.gpuWrites
		|| scratch.byteSize != sizeof(uint64) || scratch.mappingBytes != 4096)
		return false;
	for (size_t i = 0; i < preflight.staged.count; ++i) {
		const auto& draw = preflight.staged.operations[i];
		for (size_t stage = 0; stage < 2; ++stage) {
			const auto& push = draw.pushConstants[stage];
			if (!push.valid)
				continue;
			for (size_t slot = 0; slot < Analyzer::PushConstantPolicy::kSlotCount; ++slot) {
				if (push.packet.externalHandles[slot] == 0)
					continue;
				if ((!plan.twoPass && !preflight.staged.attachmentOnly)
					|| plan.dynamicHeap == 0
					|| plan.dynamicHeap > image.resourceCount
					|| image.lifetimeToken != snapshot->lease
					|| !RenderQueueHasFrozenTwoPassSources(snapshot))
					return false;
				const auto& range = push.packet.ranges[slot];
				const auto& frozen = *snapshot->frozenSources;
				const auto* source = frozen.Find(range.address, range.bytes);
				const auto& dynamic = image.resources[plan.dynamicHeap - 1];
				const size_t offset = plan.operations[i].pushOffsets[stage][slot];
				if (source == NULL || dynamic.kind != Snapshot::kDynamicState
					|| dynamic.gpuWrites || dynamic.ownerCpu == NULL
					|| offset > dynamic.byteSize || range.bytes > dynamic.byteSize - offset
					|| memcmp((const uint8*)dynamic.ownerCpu + offset,
						frozen.bytes + source->offset, range.bytes) != 0)
					return false;
			}
		}
	}
	if (plan.sceneInputTexture != 0) {
		if (plan.sceneInputTexture > image.resourceCount || image.lifetimeToken != snapshot->lease
			|| !RenderQueueHasFrozenTwoPassSources(snapshot))
			return false;
		const auto& sources = *snapshot->frozenSources;
		const auto& texture = image.resources[plan.sceneInputTexture - 1];
		const auto* frozen = sources.Find(texture.sourceGpu, texture.sourceBytes);
		if (texture.kind != Snapshot::kSampledImage || texture.gpuWrites || frozen == NULL
			|| texture.sourceBytes != texture.byteSize || texture.ownerCpu == NULL
			|| memcmp(texture.ownerCpu, sources.bytes + frozen->offset, frozen->bytes) != 0)
			return false;
	}
	const Analyzer::BatchView view = {image.gpuBase, command, commandBytes};
	const bool parsed = (preflight.staged.twoPass
		? Analyzer::AnalyzeStagedTwoPassDraw(view, RenderQueueOwnerRangeCheck,
			(void*)&image, preflight.workspace, preflight.stagedRevalidated, NULL,
			Analyzer::RenderStageState::kBtpAlignment32Byte,
			RenderQueueReadOwnerIndexSnapshot, (void*)&image, scratch.ownerGpu,
			preflight.staged.additionalSceneDraws, preflight.staged.sceneDepthClear,
			NULL, preflight.staged.dualColorTargets)
		: Analyzer::AnalyzeStagedDraw(view, RenderQueueOwnerRangeCheck, (void*)&image,
			preflight.workspace, preflight.stagedRevalidated, NULL,
			Analyzer::RenderStageState::kBtpAlignment32Byte, RenderQueueReadOwnerIndexSnapshot,
			(void*)&image, scratch.ownerGpu, preflight.staged.textured)) == Analyzer::Success
		&& preflight.stagedRevalidated.twoPassReadback == preflight.staged.twoPassReadback
		&& preflight.stagedRevalidated.attachmentOnly == preflight.staged.attachmentOnly
		&& preflight.stagedRevalidated.count == preflight.staged.count;
	if (!parsed)
		return false;
	if (preflight.staged.sceneDepthClear) {
		if (plan.depth == 0 || plan.depth > image.resourceCount)
			return false;
		const auto& range = image.resources[plan.depth - 1];
		if (range.kind != Snapshot::kDepthAttachment || !range.gpuWrites
			|| range.sourceGpu != preflight.depth.attachment.base
			|| !Snapshot::Depth::MatchesRelocatedSequence(preflight.depth, preflight.staged,
				preflight.stagedRevalidated, commandBytes / sizeof(uint32_t),
				range.ownerGpu, range.byteSize))
			return false;
	}
	if (preflight.stagedRevalidated.twoPass != preflight.staged.twoPass
		|| preflight.stagedRevalidated.sceneDepthClear != preflight.staged.sceneDepthClear
		|| preflight.stagedRevalidated.additionalSceneDraws != preflight.staged.additionalSceneDraws
		|| preflight.stagedRevalidated.dualColorTargets != preflight.staged.dualColorTargets)
		return false;
	if (!preflight.staged.twoPass)
		return Snapshot::ValidateStagedRelocations(image, plan, preflight.staged,
			preflight.stagedRevalidated, preflight.stagedTargets);
	if (!Snapshot::ValidateStagedTwoPassRelocations(image, plan, preflight.staged,
			preflight.stagedRevalidated, preflight.stagedTargets,
			preflight.staged.dualColorTargets ? &preflight.secondarySceneTarget : NULL))
		return false;
	if (!RenderQueueIsLightingScene(preflight.staged))
		return true;
	for (size_t i = 0; i < preflight.staged.count; ++i) {
		const auto& before = preflight.staged.operations[i];
		const auto& after = preflight.stagedRevalidated.operations[i];
		if (!before.captured || !after.captured
			|| before.rectangleClear != after.rectangleClear
			|| before.singleDirectDraw != after.singleDirectDraw
			|| before.indexed != after.indexed
			|| before.directDraw.indexCount != after.directDraw.indexCount
			|| before.fetchRangeCount != after.fetchRangeCount)
			return false;
		for (size_t fetch = 0; fetch < before.fetchRangeCount; ++fetch) {
			const uint8 spanIndex = plan.operations[i].vertexFetch[fetch];
			if (spanIndex == 0 || spanIndex >= plan.spanCount
				|| spanIndex > image.resourceCount
				|| plan.spans[spanIndex].kind != Snapshot::kVertexFetch
				|| before.fetchRanges[fetch].gpuAddress
					< plan.spans[spanIndex].sourceGpu)
				return false;
			const uint64 prefix = before.fetchRanges[fetch].gpuAddress
				- plan.spans[spanIndex].sourceGpu;
			const auto& ownerRange = image.resources[spanIndex - 1];
			if (prefix > plan.spans[spanIndex].logicalBytes
				|| before.fetchRanges[fetch].byteSize
					> plan.spans[spanIndex].logicalBytes - prefix
				|| after.fetchRanges[fetch].gpuAddress
					!= ownerRange.ownerGpu + prefix
				|| after.fetchRanges[fetch].byteSize
					!= before.fetchRanges[fetch].byteSize)
				return false;
		}
	}
	if (!preflight.depthSequenceValid
		|| !RenderQueueDepthAttachment::ValidateSequenceForOwner(
			preflight.depth, preflight.staged, commandBytes / sizeof(uint32),
			snapshot->lease, snapshot->ticket)
		|| plan.depth == 0 || plan.depth > image.resourceCount
		|| plan.depth != plan.operations[0].targetSpan
		|| plan.depth >= plan.spanCount)
		return false;
	if (!Snapshot::ValidateRm006RawCommandBtp(image, preflight.staged,
			preflight.stagedRevalidated, plan, snapshot->lease,
			snapshot->ticket))
		return false;
	// Build has already regenerated this plan from frozen inputs. Reuse its
	// request-local storage here. A plan alone exceeds the kernel stack.
	auto& mapRecheck = preflight.stagedPlanRecheck;
	if (memcmp(&mapRecheck, &plan, sizeof(plan)) != 0
		|| !Snapshot::PlanRm006SceneOperationMap(preflight.staged,
			preflight.depth, preflight.stagedTargets, mapRecheck,
			plan.depth, plan.attachment, plan.readback,
			plan.sceneDrawDescriptorOffset, plan.readbackDescriptorOffset,
			snapshot->lease, snapshot->ticket, commandBytes)
		|| memcmp(&mapRecheck, &plan, sizeof(plan)) != 0)
		return false;
	if (plan.attachment == 0 || plan.readback == 0 || plan.surfaceHeap == 0
		|| plan.attachment > image.resourceCount || plan.readback > image.resourceCount
		|| plan.surfaceHeap > image.resourceCount)
		return false;
	const auto& scene = image.resources[plan.attachment - 1];
	const auto& present = image.resources[plan.readback - 1];
	const auto& surface = image.resources[plan.surfaceHeap - 1];
	if (scene.kind != Snapshot::kRenderTarget || !scene.gpuWrites
		|| present.kind != Snapshot::kRenderTarget || !present.gpuWrites
		|| surface.kind != Snapshot::kSurfaceState || surface.gpuWrites
		|| surface.ownerCpu == NULL || scene.ownerCpu == NULL || present.ownerCpu == NULL
		|| image.gpuBase == 0 || image.cpuBase == NULL
		|| image.imageBytes != plan.imageBytes
		|| image.imageMappingBytes != plan.imageMappingBytes
		|| scene.sourceGpu != plan.spans[plan.attachment].sourceGpu
		|| scene.sourceBytes != plan.spans[plan.attachment].sourceBytes
		|| present.sourceGpu != plan.spans[plan.readback].sourceGpu
		|| present.sourceBytes != plan.spans[plan.readback].sourceBytes
		|| surface.sourceGpu != plan.spans[plan.surfaceHeap].sourceGpu
		|| surface.sourceBytes != plan.spans[plan.surfaceHeap].sourceBytes)
		return false;
	const auto* heap = (const uint8*)surface.ownerCpu;
	for (size_t operationIndex = 1; operationIndex <= 6; ++operationIndex) {
		const auto& operation = plan.operations[operationIndex];
		const size_t spanIndex = operationIndex <= 4 ? plan.attachment : plan.readback;
		const uint32_t descriptorOffset = operationIndex == 1 ? plan.attachmentDescriptorOffset
			: operationIndex <= 4 ? plan.sceneDrawDescriptorOffset
			: operationIndex == 5 ? plan.presentClearDescriptorOffset : plan.readbackDescriptorOffset;
		const auto& target = preflight.stagedTargets[operationIndex];
		if (descriptorOffset > surface.byteSize || 64 > surface.byteSize - descriptorOffset
			|| operation.targetSpan != spanIndex
			|| operation.targetDescriptorOffset != descriptorOffset
			|| operation.bindingTableOffset > surface.byteSize
			|| target.BindingTableIndex() >= (surface.byteSize
				- operation.bindingTableOffset) / sizeof(uint32)
			|| Snapshot::RawReadDword(heap + operation.bindingTableOffset
				+ target.BindingTableIndex() * sizeof(uint32)) != descriptorOffset
			|| !Snapshot::Validator::ValidateRelocatedTargetDescriptor(target,
				heap + descriptorOffset, 64,
				image.resources[spanIndex - 1].ownerGpu,
				image.resources[spanIndex - 1].byteSize))
			return false;
	}
	const auto& sampled = plan.sampled.payloads[0];
	if (plan.operations[6].sampledSourceSpan != plan.attachment
		|| plan.operations[6].sampledDescriptorOffset != sampled.surfaceBlockOffset
		|| sampled.surfaceBlockOffset > surface.byteSize
		|| 64 > surface.byteSize - sampled.surfaceBlockOffset
		|| plan.sampled.pixelTableOffset > surface.byteSize
		|| sampled.bindingTableIndex >= (surface.byteSize
			- plan.sampled.pixelTableOffset) / sizeof(uint32))
		return false;
	Snapshot::SampledSurfacePolicy::SurfaceState sampledSurface = {};
	Snapshot::SampledSurfacePolicy::SurfaceFootprint sampledFootprint = {};
	if (!Snapshot::SampledSurfacePolicy::Decode(heap + sampled.surfaceBlockOffset,
			64, sampledSurface)
		|| !Snapshot::SampledSurfacePolicy::ComputeFootprint(sampledSurface,
			sampledFootprint)
		|| sampledSurface.baseAddress != scene.ownerGpu
		|| sampledFootprint.mainImageBytes > scene.byteSize
		|| Snapshot::RawReadDword(heap + plan.sampled.pixelTableOffset
			+ sampled.bindingTableIndex * sizeof(uint32)) != sampled.surfaceBlockOffset)
		return false;
	Snapshot::ShaderSpan vertices[kRenderQueueMaxStagedOperations] = {};
	for (size_t i = 2; i <= 4; ++i) {
		const auto& shader = preflight.stagedVertices[i];
		if (shader.programBytes == 0)
			return false;
		vertices[i] = {&shader.analysis, shader.gpuAddress, shader.programBytes, true};
	}
	return Snapshot::ValidateRm006RawRelocations(image,
		preflight.staged, vertices, plan, snapshot->lease,
		snapshot->ticket);
}

static bool
RenderQueuePreserveStagedSample(const RenderQueuePreflight& preflight,
	RenderQueueStagedSample& saved, size_t operationIndex = SIZE_MAX,
	uint64 lease = 0, uint64 ticket = 0)
{
	const auto& staged = preflight.sampledOutput;
	if (!preflight.sampledInputValid || !staged.stageKnown
		|| staged.pairCount != 1 || staged.pairCapacity < 1 || staged.pairs == NULL
		|| staged.recordCount != 5 || staged.recordCapacity < 5 || staged.records == NULL
		|| staged.stagedByteCount != sizeof(saved.bytes))
		return false;
	saved.input = preflight.sampledInput;
	saved.operationIndex = operationIndex;
	saved.lease = lease;
	saved.ticket = ticket;
	saved.output = staged;
	saved.pair = staged.pairs[0];
	memcpy(saved.records, staged.records, sizeof(saved.records));
	memcpy(saved.bytes, preflight.sampledStaging, sizeof(saved.bytes));
	saved.output.pairs = &saved.pair;
	saved.output.pairCapacity = 1;
	saved.output.records = saved.records;
	saved.output.recordCapacity = 5;
	return true;
}


static bool
RenderQueueBindStagedReadbackEvidence(RenderQueuePreflight& preflight)
{
	if (preflight.sampledOutput.pairCount == 0)
		return true;
	const size_t sampledOperation = preflight.staged.twoPassReadback
		? preflight.staged.ReadbackIndex()
		: (preflight.staged.dualColorTargets ? preflight.staged.LastPresentationIndex()
			: IntelN100Gen12OwnerSnapshot::StagedReadbackOperation(preflight.staged));
	const auto& evidence = preflight.sampledOutput.stage
		== IntelN100Gen12SampledResourceResolver::kVertexStage
		? preflight.stagedVertices[sampledOperation] : preflight.stagedFragments[sampledOperation];
	if (evidence.programBytes == 0)
		return false;
	// The resolver used temporary shader evidence. Keep the matching
	// operation's retained analysis alive through planning and image checks.
	preflight.sampledInput.shader.analysis = &evidence.analysis;
	return true;
}


static bool
RenderQueueLightingShaderMatches(
	const IntelN100Gen12RenderStreamAnalyzer::DrawStateSnapshot& draw,
	const RenderQueueShaderEvidence& evidence)
{
	using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;
	if (evidence.stage == ShaderPolicy::kVertexStage)
		return draw.stateBaseAddress.MatchesInstructionAddress(
			draw.renderStages.vertex.kernelStartPointer, evidence.gpuAddress);
	if (evidence.stage != ShaderPolicy::kFragmentStage)
		return false;
	const auto& pixel = draw.renderStages.pixel;
	for (unsigned variant = 0; variant < 3; ++variant) {
		if (pixel.dispatchEnabled[variant]
			&& draw.stateBaseAddress.MatchesInstructionAddress(
				pixel.kernelStartPointer[variant], evidence.gpuAddress))
			return true;
	}
	return false;
}


// Keep the diagnostic record array off the nested preparation, builder and
// revalidation call stacks. It is needed only after those checks return.
static void __attribute__((noinline))
RenderQueueLogAcceptedRm006Shaders(RenderQueueStorage* storage,
	const RenderQueuePreflight& preflight, uint64 lease, uint64 ticket)
{
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;
	if (storage == NULL || storage->rm006ShaderEvidenceLogged
		|| !RenderQueueIsLightingScene(preflight.staged)
		|| lease == 0 || ticket == 0)
		return;
	storage->rm006ShaderEvidenceLogged = true;
#define RM006_SHADER_EVIDENCE_INCOMPLETE() do { \
		dprintf("intel_memory_owner: rm006_shader_copy_v1 ticket=%" B_PRIu64 \
			" root_lease=%" B_PRIu64 " status=incomplete\n", ticket, lease); \
		return; \
	} while (0)
	struct Record {
		uint32 operation;
		uint32 stage;
		uint32 span;
		uint64 sourceGpu;
		uint64 ownerImageGpu;
		uint64 ownerSpanGpu;
		size_t byteSize;
		uint8 digest[32];
	};
	Record records[kRenderQueueMaxStagedOperations * 2] = {};
	size_t count = 0;
	for (size_t i = 0; i < preflight.staged.count; ++i) {
		const auto& operation = preflight.stagedPlan.operations[i];
		const uint8 spans[2] = {operation.vertexProgram, operation.fragmentProgram};
		const RenderQueueShaderEvidence* evidence[2] = {
			&preflight.stagedVertices[i], &preflight.stagedFragments[i]};
		const uint32 stages[2] = {ShaderPolicy::kVertexStage,
			ShaderPolicy::kFragmentStage};
		const Snapshot::ResourceKind kinds[2] = {Snapshot::kVertexShader,
			Snapshot::kFragmentShader};
		for (unsigned j = 0; j < 2; ++j) {
			if (spans[j] == 0) {
				if (evidence[j]->programBytes != 0)
					RM006_SHADER_EVIDENCE_INCOMPLETE();
				continue;
			}
			if (count >= sizeof(records) / sizeof(records[0])
				|| evidence[j]->stage != stages[j]
				|| evidence[j]->programBytes == 0
				|| evidence[j]->programBytes > IntelN100ShaderDigest::kMaximumInputBytes
				|| spans[j] > preflight.image.resourceCount)
				RM006_SHADER_EVIDENCE_INCOMPLETE();
			const Snapshot::ResourceRange& resource =
				preflight.image.resources[spans[j] - 1];
			if (resource.ownerCpu == NULL || resource.kind != kinds[j]
				|| resource.byteSize != evidence[j]->programBytes
				|| resource.sourceBytes != evidence[j]->programBytes
				|| resource.sourceGpu != evidence[j]->gpuAddress
				|| resource.ownerGpu == 0
				|| !IntelN100ShaderDigest::Sha256(resource.ownerCpu,
					resource.byteSize, records[count].digest))
				RM006_SHADER_EVIDENCE_INCOMPLETE();
			Record& record = records[count++];
			record.operation = uint32(i);
			record.stage = stages[j];
			record.span = spans[j];
			record.sourceGpu = resource.sourceGpu;
			record.ownerImageGpu = preflight.image.gpuBase;
			record.ownerSpanGpu = resource.ownerGpu;
			record.byteSize = resource.byteSize;
		}
	}
	if (count == 0)
		RM006_SHADER_EVIDENCE_INCOMPLETE();
	for (size_t i = 0; i < count; ++i) {
		const Record& record = records[i];
		const uint8* h = record.digest;
		dprintf("intel_memory_owner: rm006_shader_copy_v1 ticket=%" B_PRIu64
			" root_lease=%" B_PRIu64 " op=%u stage=%s source_ksp=%016" B_PRIx64
			" bytes=%" B_PRIuSIZE " owner_image_gpu=%016" B_PRIx64
			" owner_shader_gpu=%016" B_PRIx64
			" owner_span=%u owner_copy_sha256="
			"%02x%02x%02x%02x%02x%02x%02x%02x"
			"%02x%02x%02x%02x%02x%02x%02x%02x"
			"%02x%02x%02x%02x%02x%02x%02x%02x"
			"%02x%02x%02x%02x%02x%02x%02x%02x\n",
			ticket, lease, record.operation,
			record.stage == ShaderPolicy::kVertexStage ? "VS" : "FS",
			record.sourceGpu,
			record.byteSize, record.ownerImageGpu, record.ownerSpanGpu,
			record.span,
			unsigned(h[0]), unsigned(h[1]), unsigned(h[2]), unsigned(h[3]),
			unsigned(h[4]), unsigned(h[5]), unsigned(h[6]), unsigned(h[7]),
			unsigned(h[8]), unsigned(h[9]), unsigned(h[10]), unsigned(h[11]),
			unsigned(h[12]), unsigned(h[13]), unsigned(h[14]), unsigned(h[15]),
			unsigned(h[16]), unsigned(h[17]), unsigned(h[18]), unsigned(h[19]),
			unsigned(h[20]), unsigned(h[21]), unsigned(h[22]), unsigned(h[23]),
			unsigned(h[24]), unsigned(h[25]), unsigned(h[26]), unsigned(h[27]),
			unsigned(h[28]), unsigned(h[29]), unsigned(h[30]), unsigned(h[31]));
	}
	dprintf("intel_memory_owner: rm006_shader_copy_v1 ticket=%" B_PRIu64
		" root_lease=%" B_PRIu64 " status=complete record_count=%" B_PRIuSIZE
		" owner_image_gpu=%016" B_PRIx64 "\n", ticket, lease, count,
		preflight.image.gpuBase);
#undef RM006_SHADER_EVIDENCE_INCOMPLETE
}


static bool
RenderQueuePrepareStagedImage(RenderBufferSession* session, RenderQueueStorage* storage,
	uint64 lease, uint64 ticket, const IntelN100ClientVm::ClientRange& commandRange,
	RenderQueuePreflight& preflight, bool& imageBound)
{
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;
	const uint64 commandGpu = commandRange.requestedAddress;
	const size_t commandBytes = commandRange.requestedBytes;
	const void* frozen = NULL;
	size_t frozenBytes = 0;
	preflight.drawTrace = {INTEL_RENDER_DRAW_COMMAND_SNAPSHOT, B_BAD_DATA, 0,
		INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, ticket};
	if (!storage->arena->GetSnapshot(*session->vm, lease, ticket, commandRange,
			&frozen, &frozenBytes) || frozenBytes != commandBytes)
		return false;
	if (preflight.staged.count != preflight.staged.ExpectedCount()
		|| preflight.staged.count > kRenderQueueMaxStagedOperations
		|| (preflight.staged.twoPass && preflight.staged.textured)
		|| (preflight.staged.twoPassReadback && !preflight.staged.twoPass))
		return false;
	const bool rm006Scene = RenderQueueIsLightingScene(preflight.staged);
	const Snapshot::Depth::Sequence* depth = NULL;
	preflight.depth = {};
	preflight.depthSequenceValid = false;
	if (preflight.staged.sceneDepthClear) {
		RenderQueueRawReadContext depthContext = {session, storage, lease, ticket,
			commandRange, frozen, frozenBytes};
		if (!RenderQueueDepthAttachment::CaptureSequence(
				(const uint32*)frozen, frozenBytes / sizeof(uint32), preflight.staged,
				RenderQueueResolveDepthRange, &depthContext,
				lease, ticket,
				preflight.depth))
			return false;
		preflight.depthSequenceValid = true;
		depth = &preflight.depth;
	}
	const bool needsFrozenSources = preflight.staged.twoPass
		|| preflight.staged.pairedReadback || preflight.staged.attachmentOnly;
	if (needsFrozenSources && !IntelN100PinnedVmBudget::CanReserve(
			session->vmPinnedBytes, sRenderVmPinnedBytes,
			sizeof(RenderQueueTwoPassSources), RenderBufferPhysicalBytes()))
		return false;
	ObjectDeleter<RenderQueueTwoPassSources> frozenSources(needsFrozenSources
		? new(std::nothrow) RenderQueueTwoPassSources() : NULL);
	if (needsFrozenSources && !frozenSources.IsSet())
		return false;
	Snapshot::ShaderSpan vertex = {};
	Snapshot::ShaderSpan vertices[kRenderQueueMaxStagedOperations] = {};
	Snapshot::ShaderSpan fragments[kRenderQueueMaxStagedOperations] = {};
	Snapshot::SampledResourceView upstream[kRenderQueueMaxStagedOperations] = {};
	const size_t triangle = preflight.staged.TriangleIndex();
	for (size_t i = 0; i < preflight.staged.count; ++i) {
		if (depth != NULL && i == 0)
			continue;
		if (!preflight.staged.GetOperation(i, preflight.analysis)
			|| !RenderQueueValidateDrawShaders(session, storage, lease,
				preflight.analysis, &preflight,
					frozenSources.Get() != NULL ? &frozenSources.Get()->shaders[i] : NULL,
				preflight.staged.dualColorTargets && i == triangle
					? &preflight.secondarySceneTarget : NULL)
			|| storage->renderTargetMetadataCount != 1)
			return false;
		const auto& operationTarget = storage->renderTargetMetadata[0];
		if (rm006Scene) {
			const auto& owner = operationTarget.Target();
			if (storage->renderTargetMetadataLease != lease || i == 0)
				return false;
			if (i >= 1 && i <= 4) {
				if (i == 1) {
					preflight.stagedTargets[1] = operationTarget;
				} else if (!RenderQueueSameTargetImage(preflight.stagedTargets[1],
						operationTarget))
					return false;
				preflight.stagedTargets[i] = operationTarget;
			} else if (i == 5) {
				const auto& scene = preflight.stagedTargets[1].Target();
				if (owner.handle == 0 || owner.handle == scene.handle
					|| owner.allocationBytes == 0 || scene.allocationBytes == 0
					|| owner.allocationBase > UINT64_MAX - owner.allocationBytes
					|| scene.allocationBase > UINT64_MAX - scene.allocationBytes
					|| (owner.allocationBase < scene.allocationBase + scene.allocationBytes
						&& scene.allocationBase < owner.allocationBase + owner.allocationBytes))
					return false;
				preflight.stagedTargets[5] = operationTarget;
			} else if (i == 6) {
				if (!RenderQueueSameTargetImage(preflight.stagedTargets[5],
						operationTarget))
					return false;
				preflight.stagedTargets[6] = operationTarget;
			} else {
				return false;
			}
		} else {
			if (preflight.staged.attachmentOnly) {
				if (i == preflight.staged.ClearIndex()) {
					preflight.stagedTargets[i] = operationTarget;
				} else if (i == preflight.staged.TriangleIndex()
					&& !RenderQueueSameAttachmentOnlyTargetImage(
						preflight.stagedTargets[preflight.staged.ClearIndex()],
						operationTarget)) {
					return false;
				} else if (i != preflight.staged.TriangleIndex()) {
					return false;
				}
			}
			preflight.stagedTargets[i] = operationTarget;
		}
		for (uint32 j = 0; j < storage->shaderEvidenceCount; ++j) {
			const auto& evidence = storage->shaderEvidence[j];
			if (rm006Scene && !RenderQueueLightingShaderMatches(
					preflight.analysis.drawState, evidence))
				return false;
			if (evidence.stage == ShaderPolicy::kVertexStage) {
				const bool vertexOperation = (i >= triangle && i <= preflight.staged.LastSceneDrawIndex())
					|| (preflight.staged.twoPass
						&& i >= preflight.staged.SecondTriangleIndex()
						&& i <= preflight.staged.LastPresentationIndex());
				if (!vertexOperation || evidence.programBytes == 0
					|| preflight.stagedVertices[i].programBytes != 0)
					return false;
				preflight.stagedVertices[i] = evidence;
				vertices[i] = {&preflight.stagedVertices[i].analysis, evidence.gpuAddress,
					evidence.programBytes, true};
				if (i == triangle)
					vertex = vertices[i];
			} else if (evidence.stage == ShaderPolicy::kFragmentStage) {
				if (evidence.programBytes == 0 || fragments[i].effects != NULL)
					return false;
				preflight.stagedFragments[i] = evidence;
				fragments[i] = {&preflight.stagedFragments[i].analysis, evidence.gpuAddress,
					evidence.programBytes, true};
			}
		}
		const auto& vertexEffects = preflight.stagedVertices[i].analysis;
		if (vertexEffects.vertexRawReadSendCount != 0
			|| vertexEffects.vertexRawReadBtiMask != 0) {
			if (!preflight.staged.twoPass || !preflight.staged.sceneDepthClear
				|| preflight.staged.additionalSceneDraws != 2
				|| preflight.staged.count != 7 || i < 2 || i > 4
				|| !RenderQueueResolveStagedRawRead(session, storage, lease, ticket,
					commandRange, frozen, frozenBytes, i, preflight.analysis, preflight))
				return false;
		}
		const bool externalScene = preflight.staged.twoPass && i == triangle
			&& preflight.sampledOutput.pairCount != 0;
		if (externalScene || (preflight.staged.pairedReadback && i < 2)
			|| (preflight.staged.textured && (i == 0 || i == triangle))
			|| ((preflight.staged.twoPassReadback || preflight.staged.dualColorTargets)
				&& i == preflight.staged.SecondTriangleIndex())) {
			auto& saved = i == 0 || externalScene ? preflight.firstSample : preflight.textureSample;
			if (!RenderQueuePreserveStagedSample(preflight, saved,
				preflight.staged.pairedReadback ? i : SIZE_MAX,
				preflight.staged.pairedReadback ? lease : 0,
				preflight.staged.pairedReadback ? ticket : 0))
				return false;
			const auto& evidence = saved.input.stage
				== IntelN100Gen12SampledResourceResolver::kVertexStage
				? preflight.stagedVertices[i] : preflight.stagedFragments[i];
			if (evidence.programBytes == 0)
				return false;
			saved.input.shader.analysis = &evidence.analysis;
			upstream[i] = {&saved.input, &saved.output, saved.bytes, sizeof(saved.bytes)};
		}
	}
	if (!preflight.staged.pairedReadback && !preflight.staged.attachmentOnly
		&& !RenderQueueBindStagedReadbackEvidence(preflight))
		return false;
	auto& trace = preflight.drawTrace;
	trace = {INTEL_RENDER_DRAW_SAMPLED_VIEW, B_BAD_DATA, 0,
		INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, preflight.sampledOutput.pairCount};
	if (!preflight.staged.attachmentOnly
		&& (!preflight.sampledInputValid || preflight.sampledOutput.pairCount != 1
			|| !preflight.sampledOutput.stageKnown))
		return false;
	Snapshot::SampledResourceView pairedViews[2] = {};
	size_t pairedOperationIndices[2] = {};
	uint64 pairedLeases[2] = {};
	uint64 pairedTickets[2] = {};
	if (preflight.staged.pairedReadback) {
		const RenderQueueStagedSample* saved[2] = {
			&preflight.firstSample, &preflight.textureSample};
		for (size_t i = 0; i < 2; ++i) {
			if (saved[i]->operationIndex != i || saved[i]->lease != lease
				|| saved[i]->ticket != ticket || saved[i]->input.shader.analysis
					!= &preflight.stagedFragments[i].analysis
				|| saved[i]->output.pairCount != 1 || saved[i]->output.records == NULL
				|| saved[i]->output.pairs == NULL)
				return false;
			pairedViews[i] = {&saved[i]->input, &saved[i]->output,
				saved[i]->bytes, sizeof(saved[i]->bytes)};
			pairedOperationIndices[i] = saved[i]->operationIndex;
			pairedLeases[i] = saved[i]->lease;
			pairedTickets[i] = saved[i]->ticket;
		}
	}
	const Snapshot::SampledResourceView sampled = {&preflight.sampledInput,
		&preflight.sampledOutput, preflight.sampledStaging, sizeof(preflight.sampledStaging)};
	const auto& presentSample = preflight.staged.twoPassReadback || preflight.staged.dualColorTargets
		? upstream[preflight.staged.SecondTriangleIndex()] : sampled;
	const auto* readbackSample = preflight.staged.twoPassReadback ? &sampled : NULL;
	const auto* sceneInputSample = preflight.staged.twoPass && upstream[triangle].output != NULL
		? &upstream[triangle] : NULL;
	const Snapshot::DualColorTargetProof dualProof = {&preflight.secondarySceneTarget, &sampled};
	const auto* dualColor = preflight.staged.dualColorTargets ? &dualProof : NULL;
	if (preflight.staged.twoPass
		&& (presentSample.output == NULL
			|| !Snapshot::ValidateTwoPassColorTargets(preflight.staged, preflight.stagedTargets,
			*presentSample.output,
			presentSample.staging, presentSample.stagingBytes, dualColor)))
		return false;
	Snapshot::StagedPlanDiagnostic planDiagnostic = Snapshot::kStagedPlanDiagnosticNone;
	Snapshot::Result planned = Snapshot::kInvalidProof;
	if (preflight.staged.pairedReadback) {
		planned = Snapshot::PlanStagedPairedReadbacks(commandGpu, commandBytes,
			preflight.staged, fragments, preflight.stagedTargets, pairedViews,
			pairedOperationIndices, pairedLeases, pairedTickets, lease, ticket,
			preflight.pairedReadbackPlan);
	} else if (preflight.staged.twoPass) {
		planned = Snapshot::PlanStagedTwoPassDraw(commandGpu, commandBytes, preflight.staged,
			vertices,
			fragments, preflight.stagedTargets, presentSample, preflight.stagedPlan,
			readbackSample, &planDiagnostic, depth, sceneInputSample, dualColor,
			rm006Scene ? preflight.stagedRawViews : NULL,
			rm006Scene ? lease : 0, rm006Scene ? ticket : 0);
	} else {
		planned = Snapshot::PlanStagedDraw(commandGpu, commandBytes, preflight.staged, vertex,
			fragments, preflight.stagedTargets, preflight.stagedPlan,
			preflight.staged.textured ? &upstream[0] : NULL);
	}
	trace = {INTEL_RENDER_DRAW_PLAN, B_BAD_DATA, planned,
		INTEL_RENDER_QUEUE_FAILURE_RESULT_ENUM, commandBytes, (uint32)planDiagnostic};
	if (planned != Snapshot::kSuccess)
		return false;

	RenderQueueOwnerSnapshotContext snapshot = {
		session, lease, &preflight.stagedTargets[preflight.staged.ClearIndex()],
		&preflight, storage->arena, ticket,
		frozenSources.Get(), storage,
		{session, storage, lease, ticket, commandRange, frozen, frozenBytes}};
	if (needsFrozenSources
		&& !RenderQueueCaptureTwoPassSources(snapshot, commandRange, vertices, fragments)) {
		trace = {INTEL_RENDER_DRAW_BUILD_IMAGE, B_BAD_DATA, Snapshot::kInvalidProof,
			INTEL_RENDER_QUEUE_FAILURE_RESULT_ENUM, commandBytes};
		return false;
	}
	trace.operation = INTEL_RENDER_DRAW_IMAGE_BIND;
	trace.operand = preflight.staged.pairedReadback
		? preflight.pairedReadbackPlan.imageMappingBytes
		: preflight.stagedPlan.imageMappingBytes;
	if (needsFrozenSources && (storage->drawArea >= B_OK || storage->frameCharge != 0))
		return false;
	imageBound = preflight.staged.pairedReadback
		? RenderQueueBindPairedReadbackImageForLease(session, storage, lease,
			preflight.pairedReadbackPlan)
		: RenderQueueBindDrawImageForLease(session, storage, lease, preflight.stagedPlan);
	// Keep the charge if binder rollback leaves the backing allocated.
	if (needsFrozenSources && storage->drawArea >= B_OK) {
		storage->frameCharge = trace.operand;
		session->vmPinnedBytes += storage->frameCharge;
		sRenderVmPinnedBytes += storage->frameCharge;
	}
	if (!imageBound)
		return false;
	if (!preflight.staged.pairedReadback
		&& !preflight.staged.GetOperation(triangle, preflight.analysis))
		return false;
	Snapshot::Result built = Snapshot::kInvalidProof;
	if (preflight.staged.pairedReadback) {
		built = Snapshot::BuildStagedPairedReadbackDraw((const uint32*)frozen,
			preflight.staged, fragments, preflight.stagedTargets, pairedViews,
			pairedOperationIndices, pairedLeases, pairedTickets,
			preflight.pairedReadbackPlan, preflight.pairedReadbackPlanRecheck,
			lease, ticket, storage->drawGpu, storage->drawAddress,
			storage->drawMappingBytes, RenderQueueCopyFrozenTwoPassRange,
			RenderQueueRevalidateStagedImage, &snapshot, preflight.image);
	} else if (preflight.staged.twoPass) {
		built = Snapshot::BuildStagedTwoPassDraw((const uint32*)frozen, preflight.staged,
			vertices,
			fragments, preflight.stagedTargets, presentSample, preflight.stagedPlan,
			preflight.stagedPlanRecheck, lease, storage->drawGpu, storage->drawAddress,
			storage->drawMappingBytes, RenderQueueCopyFrozenTwoPassRange, RenderQueueRevalidateStagedImage,
			&snapshot, preflight.image, readbackSample, depth,
			depth != NULL ? RenderQueueStageDepthPixels : NULL, sceneInputSample, dualColor,
			rm006Scene ? preflight.stagedRawViews : NULL, rm006Scene ? ticket : 0);
	} else {
		built = Snapshot::BuildStagedDraw((const uint32*)frozen, preflight.staged,
			vertex, fragments, preflight.stagedTargets, sampled, preflight.stagedPlan,
			preflight.stagedPlanRecheck, lease, storage->drawGpu, storage->drawAddress,
			storage->drawMappingBytes, preflight.staged.attachmentOnly
				? RenderQueueCopyFrozenTwoPassRange : RenderQueueCopyOwnerRange,
			RenderQueueRevalidateStagedImage,
			&snapshot, preflight.image, preflight.staged.textured ? upstream : NULL);
	}
	trace = {INTEL_RENDER_DRAW_BUILD_IMAGE, B_BAD_DATA, built,
		INTEL_RENDER_QUEUE_FAILURE_RESULT_ENUM, storage->drawMappingBytes};
	if (built != Snapshot::kSuccess)
		return false;
	trace = {INTEL_RENDER_DRAW_VERIFY_MAPPING, B_BAD_DATA, 0,
		INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, storage->drawMappingBytes};
	if (!session->vm->KernelOwnedImageMatches(storage->drawAddress, storage->drawGpu,
			storage->drawBytes, storage->drawMappingBytes, storage->drawSegments,
			storage->drawSegmentCount))
		return false;
	// Emit only after BuildStagedTwoPassDraw has copied and reanalyzed every
	// shader span and the owner VM confirms the complete immutable mapping.
	RenderQueueLogAcceptedRm006Shaders(storage, preflight, lease, ticket);
	if (preflight.staged.pairedReadback) {
		storage->renderTargetMetadata[0] = preflight.stagedTargets[0];
		storage->renderTargetMetadata[1] = preflight.stagedTargets[1];
		storage->renderTargetMetadataLease = lease;
		storage->renderTargetMetadataCount = 2;
	} else {
		const size_t completionTarget = rm006Scene ? 6 : preflight.staged.twoPassReadback
			? preflight.staged.ReadbackIndex() : preflight.staged.ClearIndex();
		storage->renderTargetMetadata[0] = preflight.stagedTargets[completionTarget];
		storage->renderTargetMetadataLease = lease;
		storage->renderTargetMetadataCount = 1;
	}
	storage->drawImage = preflight.image;
	return true;
}


struct RenderQueueSetupSnapshotContext {
	RenderBufferSession* session;
	uint64 lease;
	RenderQueueStorage* storage;
	RenderQueuePreflight* preflight;
};


static bool
RenderQueueClientRangeCheck(void* context, uint64 gpuAddress, size_t byteCount)
{
	RenderQueueSetupSnapshotContext* snapshot =
		(RenderQueueSetupSnapshotContext*)context;
	return snapshot != NULL && snapshot->session != NULL
		&& snapshot->session->vm != NULL
		&& snapshot->session->vm->RootLeaseAllowsAccess(snapshot->lease)
		&& snapshot->session->vm->ClientBufferRangeAllowed(gpuAddress,
			byteCount, false);
}


static bool
RenderQueueCopySetupRange(void* context, uint64 gpuAddress, size_t byteCount,
	void* destination)
{
	RenderQueueSetupSnapshotContext* snapshot =
		(RenderQueueSetupSnapshotContext*)context;
	IntelN100ClientVm::ClientRange range = {};
	return snapshot != NULL && snapshot->session != NULL
		&& snapshot->session->vm != NULL && snapshot->lease != 0
		&& snapshot->session->vm->CopyClientRangeForSnapshot(snapshot->lease,
			gpuAddress, byteCount, destination, range);
}


static bool
RenderQueueRevalidateSetupImage(void* context,
	const IntelN100Gen12OwnerSnapshot::OwnerImage& image,
	const uint32* command, size_t commandBytes)
{
	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
	RenderQueueSetupSnapshotContext* snapshot =
		(RenderQueueSetupSnapshotContext*)context;
	if (snapshot == NULL || snapshot->preflight == NULL || command == NULL
		|| commandBytes == 0
		|| commandBytes != image.commandBytes
		|| image.resourceCount != 1
		|| image.resources[0].kind != IntelN100Gen12OwnerSnapshot::kCommand
		|| image.resources[0].gpuWrites
		|| snapshot->storage == NULL
		|| !snapshot->session->vm->KernelOwnedImageMatches(image.cpuBase,
			image.gpuBase, image.commandBytes, image.imageMappingBytes,
		snapshot->storage->drawSegments, 1))
		return false;
	Analyzer::BatchView view = {image.gpuBase, command, commandBytes};
	Analyzer::Analysis& analysis = snapshot->preflight->revalidated;
	return Analyzer::Analyze(&view, 1, RenderQueueClientRangeCheck,
		snapshot, snapshot->preflight->workspace, analysis) == Analyzer::Success
		&& analysis.setupOnly
		&& analysis.drawCount == 0 && !analysis.drawState.captured;
}


// Sparse diagnostics for the synchronous private queue. Keep these data on
// the submitting stack, separate from the ownership and lifecycle records.
// CPU indices are observations immediately after each host timestamp. A
// thread may migrate between observations, including during a clock read.
struct RenderQueueServiceTiming {
	uint64 prepareTimeUs;
	uint64 imageTimeUs;
	int32 prepareCpu;
	int32 imageCpu;
	int32 submitCpu;
	int32 completeCpu;
	uint64 cacheUsBefore;
	uint64 cacheUsAfter;
	uint32 cacheCallsBefore;
	uint32 cacheCallsAfter;

	static bool ShouldSample(uint64 transaction)
	{
		// First frames, four consecutive submissions every 32, then
		// terminal submissions of the 180-frame single- and dual-output
		// schedules. Stop even on a sustained run to bound syslog traffic.
		return (transaction >= 3 && transaction <= 6)
			|| (transaction >= 32 && transaction <= 355 && transaction % 32 < 4)
			|| (transaction >= 362 && transaction <= 364);
	}

	// Only observe NativeVisible counters inside the admitted client work.
	// Another admission may reset them outside this interval. Publication
	// needs a visibility call, and a decreased counter indicates a wrap or
	// reset. Discard inconsistent deltas without changing the receipt.
	bool CacheValid(const RenderBufferSession::LifecycleReceipt& receipt) const
	{
		return cacheCallsAfter > cacheCallsBefore && cacheUsAfter >= cacheUsBefore
			&& receipt.completeTimeUs >= receipt.submitTimeUs
			&& cacheUsAfter - cacheUsBefore
				<= receipt.completeTimeUs - receipt.submitTimeUs;
	}

	// Keep logging arguments off the nested preparation and execution stacks.
	void __attribute__((noinline)) Log(const RenderBufferSession& session,
		int32 releaseCpu) const
	{
		const auto& receipt = session.lifecycleReceipt;
		const bool cacheValid = CacheValid(receipt);
		dprintf("private RCS service team=%" B_PRId32 " session=%" B_PRIu64
			" queue=%" B_PRIu64 " transaction=%" B_PRIu64 " sequence=%" B_PRIu32
			" prepare_us=%" B_PRIu64 " image_us=%" B_PRIu64 " submit_us=%" B_PRIu64
			" complete_us=%" B_PRIu64 " release_us=%" B_PRIu64
			" cpu=%" B_PRId32 ",%" B_PRId32 ",%" B_PRId32 ",%" B_PRId32
			",%" B_PRId32 " cache_valid=%u cache_us=%" B_PRIu64
			" cache_calls=%" B_PRIu32 "\n", (int32)session.owner, session.id, receipt.queue,
			receipt.transaction, receipt.submissionSequence, prepareTimeUs,
			imageTimeUs, receipt.submitTimeUs, receipt.completeTimeUs,
			receipt.ticketReleaseTimeUs, prepareCpu, imageCpu, submitCpu,
			completeCpu, releaseCpu, uint32(cacheValid),
			cacheValid ? cacheUsAfter - cacheUsBefore : 0,
			cacheValid ? cacheCallsAfter - cacheCallsBefore : 0);
	}
};


struct RenderQueueTransactionContext {
	RenderQueueServiceTiming* service;
	void* hardware;
	RenderBufferSession* session;
	RenderQueueStorage* storage;
	IntelN100RenderQueue* queue;
	uint64 queueHandle;
	uint64 lease;
	uint64 ticket;
	uint64 queueSequence;
	uint32 sequence;
	uint32 clientTag;
	uint32 retireTag;
	uint32 nonce;
	bool safeAbort;
	bool releasedBeforeStore;
	bool submissionAccounted;
	bool independentRetirement;
	bool coldBootstrap;
	bool bootstrapComplete;
	uint32 bootstrapSequence;
	uint32 bootstrapTag;
	uint32 expectedBootstrapAwayTag;
	uint64 deadline;
	NativeRenderQueueBacking backing;
	NativeGpu::RcsQueueImage::Input imageInput;
	NativeGpu::RcsQueueImage::Output image;
	uint64 clientTargetGpu;
	size_t clientTargetBytes;
	void* ownerTargetCpu;
	IntelN100Gen12CompletionOutputs completionOutputs;
	status_t clientPreparationStatus;
	NativeRenderTransactionTrace trace;
	uint32 clientPreparationOperation;
	uint64 clientPreparationDetail;
	bool setupOnly;
	bool transferSubmission;
	bool followsFrame;
};


#include "render/RenderQueueTransferCallbacks.inc"


static void RenderQueueCaptureProgressSample(void* context,
	IntelN100CsbReader::ProgressSample& sample);

static IntelN100CsbReader::Io
RenderQueueCsbIo(RenderQueueTransactionContext& request)
{
	return {request.hardware, HandshakeTime, NativeRenderSafe,
		NativeRenderStatus32, NativeRenderStatus64, NativeAcquire, HandshakePause,
		&request, RenderQueueCaptureProgressSample};
}


static void
RenderQueueFaultAndRetain(void* context, uint32 sequence,
	bool publicationAccepted)
{
	RenderQueueTransactionContext& request =
		*(RenderQueueTransactionContext*)context;
	if (sequence != request.sequence)
		request.queue->MarkDeviceLost();
	if (publicationAccepted) {
		request.queue->ConfirmPublished(request.queueSequence);
		request.queue->MarkDeviceLost();
	} else {
		request.queue->MarkPublicationAmbiguous(request.queueSequence);
	}
	request.storage->ownerFaulted = true;
	request.storage->rcsFaulted = true;
	request.storage->retireContextActive = true;
	request.session->vmUsedByDevice = true;
}

// Only the inactive bank may be built. The same immutable store and
// addresses must still be visible when the completion cookie is acquired.
static bool
RenderQueueRetirementView(const RenderQueueTransactionContext& request,
	NativeGpu::RcsRetirementStore::View& view)
{
	const auto& input = request.imageInput;
	return NativeGpu::RcsQueueBank::CanPromote(sQueueRcsActiveBank, request.backing.bank)
		&& sQueueRetirement.Lookup(request.backing.bank, view)
		&& input.pml4Dma != view.root && input.retirePml4Dma == view.root
		&& input.retireBatchGpu == view.batchGpu && input.retireBatchMappingBytes == 4096
		&& input.cookieGpu == view.cookieGpu && input.cookieMappingBase == view.cookieGpu
		&& input.cookieMappingBytes == 4096;
}


static bool
RenderQueueAcquireCookie(void* context)
{
	RenderQueueTransactionContext& request =
		*(RenderQueueTransactionContext*)context;
	NativeGpu::RcsRetirementStore::View view;
	return request.session->vm->RootStateFor(request.lease)
			== IntelN100ClientVm::RootPublished
		&& RenderQueueRetirementView(request, view)
		&& request.image.cookieGpu == view.cookieGpu && NativeAcquire(NULL);
}

static bool
RenderQueueReadCookie(void* context, uint64 address, uint32& nonce,
	uint32& complement, uint32& sequence)
{
	RenderQueueTransactionContext& request =
		*(RenderQueueTransactionContext*)context;
	if (address != request.image.cookieGpu || !RenderQueueAcquireCookie(context))
		return false;
	NativeGpu::RcsRetirementStore::View view;
	if (!RenderQueueRetirementView(request, view))
		return false;
	const volatile uint32* cookie = view.cookie;
	memory_read_barrier();
	nonce = cookie[0];
	complement = cookie[1];
	sequence = cookie[2];
	memory_read_barrier();
	return true;
}


static void
RenderQueueLifecycleGpuComplete(void* context)
{
	RenderQueueTransactionContext& request =
		*(RenderQueueTransactionContext*)context;
	if (request.setupOnly)
		return;
	RenderBufferSession::LifecycleReceipt& receipt = request.session->lifecycleReceipt;
	receipt.queue = request.queueHandle;
	receipt.transaction = request.queueSequence;
	receipt.rootLease = request.lease;
	receipt.ticket = request.ticket;
	receipt.submissionSequence = request.sequence;
	receipt.cookie = request.nonce;
	receipt.cookieComplement = ~request.nonce;
	receipt.cookieSequence = request.sequence;
	receipt.completeTimeUs = (uint64)system_time();
	if (request.service != NULL) {
		request.service->completeCpu = smp_get_current_cpu();
		request.service->cacheUsAfter = sNativeMetrics.cache_us;
		request.service->cacheCallsAfter = sNativeMetrics.cache_calls;
	}
}


static void
RenderQueueLifecycleRootReleased(void* context)
{
	RenderQueueTransactionContext& request =
		*(RenderQueueTransactionContext*)context;
	if (request.setupOnly)
		return;
	request.session->lifecycleReceipt.rootReleaseTimeUs =
		(uint64)system_time();
}

static bool
RenderQueueEngineIdleAndClear(void* hardware)
{
	if (hardware == NULL)
		return false;
	RenderQueueTransactionContext& request =
		*(RenderQueueTransactionContext*)hardware;
	hardware = request.hardware;
	if (hardware == NULL)
		return false;
	uint32 idle = 0;
	uint32 eir = 0;
	uint32 esr = 0;
	uint32 fault = 0;
	// Keep the root and backing held while checking for ring idle.
	const char* reason = "idle_timeout";
	unsigned poll = 0;
	for (; poll < 16; ++poll) {
		if (!NativeRenderSafe(hardware)) {
			reason = "unsafe";
			break;
		}
		if (!NativeRenderRawRead(hardware, 0x209c, idle)
			|| !NativeRenderRawRead(hardware, 0x20b0, eir)
			|| !NativeRenderRawRead(hardware, 0x20b8, esr)
			|| !NativeRenderRawRead(hardware, 0xcec4, fault)) {
			reason = "register_read";
			break;
		}
		if (eir != 0 || esr != 0 || fault != 0) {
			reason = "engine_error";
			break;
		}
		if ((idle & 0x200) != 0)
			return true;
		if (HandshakeTime(NULL) >= request.deadline)
			break;
		HandshakePause(NULL);
	}
	const GroupContext& group = *(GroupContext*)hardware;
	dprintf("private RCS idle reason=%s polls=%u mode=%08x EIR=%08x"
		" ESR=%08x fault=%08x safety=%u last_EIR=%08x last_ESR=%08x\n",
		reason, poll, idle, eir, esr, fault, group.safety.reason,
		sRenderReport.eir, sRenderReport.esr);
	return false;
}

static bool
RenderQueueCaptureCompletionOutputs(RenderBufferSession* session,
	RenderQueueStorage* storage, uint64 lease,
	const RenderQueuePreflight& preflight,
	IntelN100Gen12CompletionOutputs& outputs, uint64& finalTargetGpu,
	size_t& finalTargetBytes, void*& finalTargetCpu)
{
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	using Completion = IntelN100Gen12CompletionOutputs;
	outputs = {};
	finalTargetGpu = 0;
	finalTargetBytes = 0;
	finalTargetCpu = NULL;
	if (session == NULL || session->vm == NULL || storage == NULL || lease == 0
		|| storage->drawImage.cpuBase == NULL || storage->drawImage.lifetimeToken != lease)
		return false;
	Completion::Expected expected[Completion::Vm::kMaxCompletionOutputs] = {};
	size_t expectedCount = 0;
	if (preflight.staged.twoPassReadback && (!preflight.staged.twoPass
		|| preflight.staged.count != preflight.staged.ExpectedCount()))
		return false;
	if (preflight.staged.pairedReadback) {
		if (preflight.staged.count != 2 || !preflight.staged.HasCompletePairedReadbacks())
			return false;
		for (size_t i = 0; i < 2; ++i) {
			const auto& metadata = preflight.stagedTargets[i];
			const auto& target = metadata.Target();
			const uint64 bytes = metadata.RenderFootprint().MainImageBytes();
			if (target.handle == 0 || target.requestedBytes == 0
				|| target.requestedBytes > SIZE_MAX || bytes == 0
				|| target.requestedBytes != bytes
				|| expectedCount >= Completion::Vm::kMaxCompletionOutputs)
				return false;
			expected[expectedCount++] = {Snapshot::kReadbackBuffer, target.handle,
				target.requestedAddress, (size_t)target.requestedBytes};
		}
		finalTargetGpu = preflight.stagedTargets[0].Target().requestedAddress;
	} else if (preflight.staged.count != 0) {
		const size_t clear = preflight.staged.ClearIndex();
		const auto& clearMetadata = preflight.stagedTargets[clear];
		const auto& attachment = clearMetadata.Target();
		if (preflight.staged.attachmentOnly) {
			const size_t triangle = preflight.staged.TriangleIndex();
			const uint64 bytes = clearMetadata.RenderFootprint().MainImageBytes();
			if (preflight.staged.twoPass || preflight.staged.textured
				|| preflight.staged.count != 2 || preflight.staged.ExpectedCount() != 2
				|| !RenderQueueSameAttachmentOnlyTargetImage(clearMetadata,
					preflight.stagedTargets[triangle])
				|| clearMetadata.RenderFootprint().layout
					!= IntelN100Gen12RenderTargetValidator::kYMajor64KTarget
				|| attachment.handle == 0 || !attachment.clientOwned
				|| bytes == 0 || bytes > SIZE_MAX
				|| attachment.requestedBytes != bytes
				|| expectedCount >= Completion::Vm::kMaxCompletionOutputs)
				return false;
			expected[expectedCount++] = {Snapshot::kRenderTarget, attachment.handle,
				attachment.requestedAddress, (size_t)bytes};
			finalTargetGpu = attachment.requestedAddress;
		} else {
			if (attachment.handle == 0 || attachment.requestedBytes == 0
				|| expectedCount >= Completion::Vm::kMaxCompletionOutputs)
				return false;
			expected[expectedCount++] = {Snapshot::kRenderTarget, attachment.handle,
				attachment.requestedAddress, attachment.requestedBytes};
		}
		if (!preflight.staged.attachmentOnly && preflight.staged.dualColorTargets) {
			const auto& second = preflight.secondarySceneTarget.Target();
			if (!preflight.staged.HasCompleteTwoPassSequence() || second.handle == 0
				|| second.requestedBytes == 0 || expectedCount >= Completion::Vm::kMaxCompletionOutputs)
				return false;
			expected[expectedCount++] = {Snapshot::kRenderTarget, second.handle,
				second.requestedAddress, second.requestedBytes};
		}
		if (!preflight.staged.attachmentOnly && preflight.staged.twoPass) {
			const auto& present = preflight.stagedTargets[
				preflight.staged.SecondClearIndex()].Target();
			if (present.handle == 0 || present.requestedBytes == 0
				|| present.requestedAddress == attachment.requestedAddress
				|| expectedCount >= Completion::Vm::kMaxCompletionOutputs)
				return false;
			expected[expectedCount++] = {Snapshot::kRenderTarget, present.handle,
				present.requestedAddress, present.requestedBytes};
			finalTargetGpu = present.requestedAddress;
		}
		if (!preflight.staged.attachmentOnly
			&& (!preflight.staged.twoPass || preflight.staged.twoPassReadback)) {
			const auto& readback = preflight.stagedTargets[
				preflight.staged.ReadbackIndex()].Target();
			if (readback.handle == 0 || readback.requestedBytes == 0
				|| expectedCount >= Completion::Vm::kMaxCompletionOutputs)
				return false;
			expected[expectedCount++] = {Snapshot::kReadbackBuffer, readback.handle,
				readback.requestedAddress, readback.requestedBytes};
			finalTargetGpu = readback.requestedAddress;
			if (preflight.staged.textured) {
				const auto& uploaded = preflight.stagedTargets[0].Target();
				if (uploaded.handle == 0 || uploaded.requestedBytes == 0
					|| expectedCount >= Completion::Vm::kMaxCompletionOutputs)
					return false;
				expected[expectedCount++] = {Snapshot::kUploadedTexture,
					uploaded.handle, uploaded.requestedAddress, uploaded.requestedBytes};
			}
		}
	} else {
		if (storage->renderTargetMetadataCount != 1)
			return false;
		const auto& target = storage->renderTargetMetadata[0];
		const auto& owner = target.Target();
		const uint64 bytes = target.RenderFootprint().MainImageBytes();
		// Publish only the resolved client interval, including sub-page copies.
		if (owner.handle == 0 || bytes == 0 || bytes > SIZE_MAX
			|| owner.requestedBytes != bytes)
			return false;
		expected[expectedCount++] = {Snapshot::kRenderTarget, owner.handle,
			owner.requestedAddress, (size_t)bytes};
		finalTargetGpu = owner.requestedAddress;
	}
	size_t depthIndex = Completion::Vm::kMaxCompletionOutputs;
	if (preflight.staged.sceneDepthClear) {
		const auto& depth = preflight.depth.attachment.owner;
		if (expectedCount >= Completion::Vm::kMaxCompletionOutputs || depth.handle == 0
			|| depth.requestedBytes == 0)
			return false;
		depthIndex = expectedCount;
		expected[expectedCount++] = {Snapshot::kDepthAttachment, depth.handle,
			depth.requestedAddress, depth.requestedBytes};
	}
	if (expectedCount == 0
		|| !outputs.Capture(*session->vm, lease, storage->drawImage,
			expected, expectedCount))
		return false;
	size_t terminalIndex = Completion::Vm::kMaxCompletionOutputs;
	for (size_t i = 0; i < outputs.count; ++i) {
		if (outputs.outputs[i].gpuAddress == finalTargetGpu) {
			if (finalTargetCpu != NULL)
				return false;
			finalTargetCpu = (void*)outputs.outputs[i].ownerBytes;
			finalTargetBytes = outputs.outputs[i].length;
			terminalIndex = i;
		}
	}
	if (preflight.staged.twoPassReadback) {
		// Keep the terminal linear copy and the independently proved depth output.
		if (terminalIndex >= outputs.count
			|| expected[terminalIndex].kind != Snapshot::kReadbackBuffer)
			return false;
		const auto readback = outputs.outputs[terminalIndex];
		const auto depth = depthIndex < outputs.count
			? outputs.outputs[depthIndex] : Completion::Vm::CompletionOutput{};
		outputs = {};
		outputs.outputs[0] = readback;
		outputs.count = 1;
		if (depth.handle != 0)
			outputs.outputs[outputs.count++] = depth;
	}
	return finalTargetCpu != NULL && finalTargetBytes != 0;
}


static bool
RenderQueueWritebackOutput(void* context)
{
	RenderQueueTransactionContext& request =
		*(RenderQueueTransactionContext*)context;
	if (request.transferSubmission) {
		if (!RenderQueueWriteTransfer(request, sRenderQueueTransaction.LastReport()))
			return false;
		const auto& complete = *request.storage->transfer.Get();
		const auto& probe = complete.pixels;
		if (complete.OutputCount() == 1 && probe.image.bytes) {
			const auto& out = complete.Outputs()[0];
			for (uint32 i = 0; i < probe.image.levels; ++i) {
				uint64_t hash;
				if (!probe.Level(out.ownerBytes, out.length, i, hash))
					break;
				dprintf("private RCS Y0 sequence=%u level=%u fnv64=%08x%08x\n",
					request.sequence, i, uint32(hash >> 32), uint32(hash));
			}
		}
		if (complete.IsFrameUpload())
			request.storage->observedFrameQueue = request.queueHandle;
		return true;
	}
	if (request.setupOnly || request.completionOutputs.count == 0)
		return false;

	// Sample the already-validated linear target while both mappings remain
	// live. The callback runs after context switch-away, cookie and idle proof.
	using Target = IntelN100Gen12RenderTargetValidator;
	const Target::TargetFootprint& footprint =
		request.storage->renderTargetMetadata[0].RenderFootprint();
	const auto& linear = footprint.linearRgba8;
	uint64 offset = 0;
	bool sample = false;
	// The probe and its log lines run inside the owner window: sampled
	// frames only. A failed write still faults the transaction and is
	// reported by the transaction result line.
	if (request.service != NULL
		&& request.clientTargetGpu != 0 && request.ownerTargetCpu != NULL
		&& footprint.layout == Target::kLinearRgba8Target
		&& linear.width != 0 && linear.height != 0
		&& linear.baseAddress == request.clientTargetGpu
		&& linear.bytes == request.clientTargetBytes) {
		offset = uint64((linear.height - 1) / 2) * linear.rowPitchBytes
			+ uint64((linear.width - 1) / 2) * sizeof(uint32);
		sample = request.clientTargetBytes >= sizeof(uint32)
			&& offset <= request.clientTargetBytes - sizeof(uint32);
	}
	IntelN100ClientVm& vm = *request.session->vm;
	IntelN100ClientVm::ClientRange probeRange = {};
	uint32 before = 0, owner = 0, after = 0;
	bool beforeValid = false, afterValid = false;
	if (sample) {
		NativeAcquire(NULL);
		const volatile uint32* word = (const volatile uint32*)
			((const uint8*)request.ownerTargetCpu + offset);
		owner = *word;
		beforeValid = vm.CopyClientRangeForSnapshot(request.lease,
			request.clientTargetGpu + offset, sizeof(before), &before, probeRange);
	}
	const bool written = vm.WriteClientOutputsForCompletion(request.lease,
		request.completionOutputs.outputs, request.completionOutputs.count);
	if (sample) {
		if (written) {
			NativeAcquire(NULL);
			afterValid = vm.CopyClientRangeForSnapshot(request.lease,
				request.clientTargetGpu + offset, sizeof(after), &after, probeRange);
		}
		if (written && request.followsFrame
			&& linear.rowPitchBytes == uint64(linear.width) * 4
			&& uint64(linear.height) * linear.rowPitchBytes <= request.clientTargetBytes
			&& request.clientTargetBytes <= 1024 * 1024) {
			const auto hash = IntelN100TransferPixels::Linear(
				static_cast<const uint8_t*>(request.ownerTargetCpu),
				size_t(linear.height) * linear.rowPitchBytes);
			dprintf("private RCS linear output sequence=%u width=%u height=%u fnv64=%08x%08x\n",
				request.sequence, unsigned(linear.width), unsigned(linear.height),
				uint32(hash >> 32), uint32(hash));
		}
		dprintf("private RCS draw writeback sequence=%u offset=%" B_PRIu64
			" client_before_valid=%u client_before=%08x owner=%08x"
			" client_after_valid=%u client_after=%08x written=%u\n",
			request.sequence, offset, unsigned(beforeValid), before, owner,
			unsigned(afterValid), after, unsigned(written));
	}
	return written;
}

static bool
RenderQueueRunClientTransaction(void* opaque, void* hardware,
	uint64 deadline)
{
	RenderQueueTransactionContext& request =
		*(RenderQueueTransactionContext*)opaque;
	if (hardware == NULL)
		return false;
	request.hardware = hardware;
	if (!sRenderQueueTransactionConstructed) {
		new (&sRenderQueueTransaction) NativeGpu::RcsOwnerTransaction;
		sRenderQueueTransactionConstructed = true;
	}
	NativeGpu::RcsEngine::IO engineIo = {hardware, HandshakeTime,
		NativeRenderSafe, NativeRenderRawRead, NativeRenderRawWrite, NativeVisible};
	if (sRenderQueueTransaction.LastReport().stage
		== NativeGpu::RcsOwnerTransaction::Complete) {
		if (!sRenderQueueTransaction.RearmEngineForNext(sRenderEngine,
				engineIo, deadline)
			|| !sRenderQueueTransaction.ResetAfterRearm(sRenderEngine))
			return false;
	} else if (sRenderQueueTransaction.LastReport().stage
			== NativeGpu::RcsOwnerTransaction::Idle) {
		if (sRenderQueueSafeAbortReady) {
			// Safe pre-store recovery already revalidated owner/DMA and idle
			// state and left the engine initialized for this retry.
			if (sRenderEngine.LastReport().stage
					!= NativeGpu::RcsEngine::Initialized
				|| !NativeRenderSafe(hardware)
				|| !RenderQueueEngineIdleAndClear(&request))
				return false;
		} else {
			// The first private request may reuse only the published engine state
			// left by the verified, completed diagnostic bootstrap.
			if (!sRenderDefaultValid || !sRenderRetired
				|| sRenderEngine.LastReport().stage
					!= NativeGpu::RcsEngine::Published
				|| !sRenderEngine.Rearm(engineIo, deadline))
				return false;
		}
	} else {
		return false;
	}
	IntelN100CsbReader::Io csbIo = RenderQueueCsbIo(request);
	IntelN100Gen12TlbInvalidate::Io tlbIo = {hardware, NativeRenderSafe,
		NativeRenderRawRead, NativeRenderRawWrite, HandshakePause};
	NativeGpu::RcsOwnerTransaction::EvidenceIO evidenceIo = {&request,
		RenderQueueFaultAndRetain, RenderQueueAcquireCookie,
		RenderQueueReadCookie, RenderQueueEngineIdleAndClear,
		request.setupOnly ? NULL : RenderQueueWritebackOutput,
		RenderQueueLifecycleGpuComplete, RenderQueueLifecycleRootReleased};
	uint32 bootstrapAwayTag = 0;
	if (sRenderQueuePriorActiveTag == 0) {
		const IntelN100CsbReader::Report& bootstrap = sRenderCsb.LastReport();
		if (bootstrap.events.state != IntelN100ContextStatus::SwitchedAway
			|| bootstrap.events.accepted == 0
			|| bootstrap.events.accepted > 2)
			return false;
		const uint64 raw = bootstrap.events.raw[bootstrap.events.accepted - 1];
		bootstrapAwayTag = intel_n100_csb_decode(raw).toTag;
		if (bootstrapAwayTag > 0x7ff
			|| bootstrapAwayTag != request.expectedBootstrapAwayTag)
			return false;
	}
	uint32 initialAwayTag = 0;
	if (!NativeGpu::RcsQueueBank::InitialAwayTag(sRenderQueuePriorActiveTag,
			bootstrapAwayTag, initialAwayTag))
		return false;
	using Transaction = NativeGpu::RcsOwnerTransaction;
	const bool upload = request.transferSubmission
		&& request.storage != NULL
		&& request.storage->transfer.Get() != NULL
		&& !request.storage->transfer.Get()->IsFrameUpload();
	const bool outputDraw = !request.transferSubmission
		&& request.completionOutputs.count != 0;
	const bool extendedWait = Transaction::ExtendedCsbWait(request.coldBootstrap,
		request.setupOnly, outputDraw, upload);
	uint64_t cutoff;
	const uint64_t budget = Transaction::ClientCsbBudget(extendedWait,
		extendedWait ? HandshakeTime(NULL) : 0, deadline, cutoff);
	NativeGpu::RcsOwnerTransaction::Request transactionRequest = {
		request.queueSequence, request.clientTag, request.retireTag, sRenderCursor,
		initialAwayTag, budget, 16384,
		request.image.clientDescriptor, request.image.retireDescriptor,
		request.image.cookieGpu, request.nonce, request.sequence, 128, true};
	if (!request.queue->BeginPublicationAttempt(request.queueSequence))
		return false;
	sRenderQueueSafeAbortReady = false;
	if (!sRenderQueueTransaction.Run(*request.session->vm, request.lease,
			sRenderEngine, engineIo, csbIo, evidenceIo, tlbIo,
			transactionRequest, request.transferSubmission ? RenderQueueRetireTransfer : NULL,
			cutoff)) {
		const NativeGpu::RcsOwnerTransaction::Report& report =
			sRenderQueueTransaction.LastReport();
		if (!report.publicationAttempted || report.error
			== NativeGpu::RcsOwnerTransaction::PublishFailedBeforeStore) {
			const bool reservationCancelled =
				request.queue->CancelPublicationAttemptBeforeStore(
					request.queueSequence)
				&& request.queue->CancelBeforePublication(request.queueSequence);
			if (!reservationCancelled) {
				request.queue->MarkDeviceLost();
				request.storage->ownerFaulted = true;
				request.storage->rcsFaulted = true;
				request.storage->retireContextActive = true;
				request.session->vmUsedByDevice = true;
				return false;
			}
			request.releasedBeforeStore = !report.published && report.rootReleased
				&& !report.resourcesRetained;
			if (report.error
					== NativeGpu::RcsOwnerTransaction::PublishFailedBeforeStore
				&& report.rootReleased && !report.resourcesRetained
				&& RenderQueueEngineIdleAndClear(&request)
				&& sRenderQueueTransaction.RecoverSafePreStoreAbort(
					sRenderEngine, engineIo, deadline, true)) {
				sRenderQueueSafeAbortReady = true;
				request.safeAbort = true;
				return true;
			}
		} else if (!request.storage->ownerFaulted) {
			if (report.published) {
				request.queue->ConfirmPublished(request.queueSequence);
				request.queue->MarkDeviceLost();
			} else {
				request.queue->MarkPublicationAmbiguous(request.queueSequence);
			}
			request.storage->ownerFaulted = true;
			request.storage->rcsFaulted = true;
			request.storage->retireContextActive = report.published;
			request.session->vmUsedByDevice = report.publicationAttempted;
		}
		return false;
	}
	if (upload && request.storage->transfer.Get()->OutputCount()
			> IntelN100ClientVm::kMaxCompletionOutputs) {
		const uint64 now = HandshakeTime(NULL);
		dprintf("private RCS upload completed sequence=%u budget=%" B_PRIu64
			" elapsed=%" B_PRIu64 " remaining=%" B_PRIu64 "\n",
			request.sequence, uint64(budget),
			uint64(sRenderQueueTransaction.LastReport().csb.elapsed),
			deadline > now ? deadline - now : 0);
	}
	// The retire context completed and switched to idle. Keep the alternating
	// bank policy, including pinning this bank on a bookkeeping failure.
	if (!NativeGpu::RcsQueueBank::CanPromote(sQueueRcsActiveBank,
			request.backing.bank)) {
		request.queue->MarkDeviceLost();
		request.storage->ownerFaulted = true;
		request.storage->rcsFaulted = true;
		request.storage->retireContextActive = true;
		request.session->vmUsedByDevice = true;
		return false;
	}
	sQueueRcsActiveBank = request.backing.bank;
	if (!request.queue->ConfirmPublished(request.queueSequence)
		|| !request.queue->ObserveCompletion(request.queueSequence)
		|| !request.queue->ConfirmRetirement(request.queueSequence, true,
			true)) {
		request.queue->MarkDeviceLost();
		request.storage->ownerFaulted = true;
		request.storage->rcsFaulted = true;
		request.storage->retireContextActive = true;
		request.session->vmUsedByDevice = true;
		return false;
	}
	if (!RenderQueueReclaimSubmission(request)) {
		request.queue->MarkDeviceLost();
		request.storage->ownerFaulted = true;
		request.storage->rcsFaulted = true;
		request.storage->retireContextActive = true;
		request.session->vmUsedByDevice = true;
		return false;
	}
	request.submissionAccounted = true;
	if (!request.setupOnly)
		request.session->lifecycleReceipt.retireTimeUs =
			(uint64)system_time();
	sRenderQueuePriorActiveTag = 0x7ff; // Proven idle; zero denotes bootstrap.
	sRenderCursor = sRenderQueueTransaction.LastReport().csb.tail;
	// The current queue has already retired and consumed its reservation.
	// Commit the handoff before reaping the previous backing. A transient
	// release failure belongs to the old storage, which keeps its handles
	// for the next close sweep or arena initialization.
	auto* priorStorage = sRenderQueuePriorStorage;
	auto* priorSession = sRenderQueuePriorSession;
	// Only after proof of completion, TLB invalidation, root release and
	// ledger retirement is the session no longer referenced by hardware.
	request.storage->retireContextActive = !request.independentRetirement;
	request.session->vmUsedByDevice = true;
	sRenderQueuePriorSession = request.independentRetirement ? NULL : request.session;
	sRenderQueuePriorStorage = request.independentRetirement ? NULL : request.storage;
	if (priorStorage != NULL && priorStorage != request.storage) {
		priorStorage->retireContextActive = false;
		if (!RenderQueueReleaseArenaLocked(priorSession, priorStorage))
			dprintf("intel_memory_owner: previous queue arena release deferred\n");
	}
	return true;
}


static bool
RenderQueuePrivateReadyWhileAdmitted()
{
	mutex_lock(&sLock);
	const bool ready = sNativeLifecycle.Current()
			== NativeGpu::RequestLifecycle::Running
		&& sNativeRenderInitialized && sRenderDefaultValid && sRenderRetired
		&& (sRenderEngine.LastReport().stage == NativeGpu::RcsEngine::Published
			|| (sRenderQueueSafeAbortReady
				&& sRenderEngine.LastReport().stage
					== NativeGpu::RcsEngine::Initialized))
		&& !sObservationBlocked
		&& sObservationPhase == ObservationHandshaking
		&& NativeRenderOwnerLocked(true) && NativeDmaStillDirect();
	mutex_unlock(&sLock);
	return ready;
}


static bool
RenderQueueBootstrapLedgerReady()
{
	if (!sRenderQueueTransactionConstructed)
		return true;
	const auto& report = sRenderQueueTransaction.LastReport();
	return report.stage == NativeGpu::RcsOwnerTransaction::Idle
		&& report.outcome == NativeGpu::RcsOwnerTransaction::ResetRecovered
		&& !report.resourcesRetained;
}


static NativeGpu::RcsPrivateQueueBootstrap::State
RenderQueueBootstrapState(void* context)
{
	RenderQueueTransactionContext& request =
		*(RenderQueueTransactionContext*)context;
	request.trace.phase = INTEL_RENDER_TX_STATE;
	request.trace.operand = 0;
	if (!request.coldBootstrap)
		return RenderQueuePrivateReadyWhileAdmitted()
			? NativeGpu::RcsPrivateQueueBootstrap::Ready
			: NativeGpu::RcsPrivateQueueBootstrap::Reject;
	if (request.bootstrapComplete)
		return RenderQueuePrivateReadyWhileAdmitted()
			? NativeGpu::RcsPrivateQueueBootstrap::Ready
			: NativeGpu::RcsPrivateQueueBootstrap::Reject;

	mutex_lock(&sLock);
	const bool cold = sNativeLifecycle.Current()
			== NativeGpu::RequestLifecycle::Running
		&& !sNativeRenderInitialized && !sRenderDefaultValid && !sRenderRetired
		&& !sRenderPublished && sRenderEngine.LastReport().stage
			== NativeGpu::RcsEngine::Empty
		&& NativeRenderNextBootstrapLocked() == request.bootstrapSequence
		&& !sObservationBlocked
		&& sObservationPhase == ObservationHandshaking
		&& sRenderCursor == 0
		&& sQueueRcsActiveBank == NativeGpu::RcsQueueBank::kNone
		&& RenderQueueBootstrapLedgerReady()
		&& sRenderQueuePriorActiveTag == 0
		&& sRenderQueuePriorStorage == NULL
		&& !sRenderQueueSafeAbortReady
		&& NativeRenderOwnerLocked(true) && NativeDmaStillDirect();
	mutex_unlock(&sLock);
	return cold ? NativeGpu::RcsPrivateQueueBootstrap::Cold
		: NativeGpu::RcsPrivateQueueBootstrap::Reject;
}


static bool
RenderQueueBootstrapOwner(void* context)
{
	RenderQueueTransactionContext& request =
		*(RenderQueueTransactionContext*)context;
	request.trace.phase = INTEL_RENDER_TX_BOOTSTRAP_INPUT;
	request.trace.operand = 0;
	if (!request.coldBootstrap || request.hardware == NULL
		|| request.bootstrapSequence == 0 || request.bootstrapTag == 0
		|| request.bootstrapTag != NativeGpu::RcsPrivateQueueBootstrap::ContextTag(
			request.bootstrapSequence))
		return false;
	const uint64 now = HandshakeTime(NULL);
	request.trace.phase = INTEL_RENDER_TX_BOOTSTRAP_BUDGET;
	request.trace.operand = request.deadline > now ? request.deadline - now : 0;
	uint64_t bootstrapDeadline = 0;
	if (!NativeGpu::RcsPrivateQueueBootstrap::ColdDeadline(now,
			request.deadline, bootstrapDeadline))
		return false;

	mutex_lock(&sLock);
	const bool cold = sNativeLifecycle.Current()
			== NativeGpu::RequestLifecycle::Running
		&& !sNativeRenderInitialized && !sRenderDefaultValid && !sRenderRetired
		&& !sRenderPublished && sRenderEngine.LastReport().stage
			== NativeGpu::RcsEngine::Empty
		&& NativeRenderNextBootstrapLocked() == request.bootstrapSequence
		&& !sObservationBlocked
		&& sObservationPhase == ObservationHandshaking
		&& sRenderCursor == 0
		&& sQueueRcsActiveBank == NativeGpu::RcsQueueBank::kNone
		&& RenderQueueBootstrapLedgerReady()
		&& sRenderQueuePriorActiveTag == 0
		&& sRenderQueuePriorStorage == NULL
		&& !sRenderQueueSafeAbortReady
		&& NativeRenderOwnerLocked(true) && NativeDmaStillDirect();
	request.trace.phase = INTEL_RENDER_TX_BOOTSTRAP_STATE;
	request.trace.operand = 0;
	if (!cold) {
		mutex_unlock(&sLock);
		return false;
	}
	sRenderReport = {};
	sRenderReport.version = 1;
	sRenderReport.mode = NATIVE_GPU_RENDER_BOOTSTRAP;
	const IntelN100PciSnapshot& pci =
		((GroupContext*)request.hardware)->handshake->original;
	sRenderReport.identity = pci.identity;
	sRenderReport.revision = uint8(pci.classRevision);
	sRenderReport.sequence = request.bootstrapSequence;
	sRenderReport.nonce = (uint32(system_time())
		^ request.bootstrapSequence) | 1;
	if (sRenderReport.nonce == NativeGpu::kPoison
		|| ~sRenderReport.nonce == NativeGpu::kPoison)
		sRenderReport.nonce ^= 0x915;
	sNativeRenderActive = true;
	mutex_unlock(&sLock);

	request.trace.phase = INTEL_RENDER_TX_BOOTSTRAP_REQUEST;
	if (!NativeRenderRequestWithTrace(request.hardware, bootstrapDeadline,
			&request.trace)) {
		if (request.trace.phase != INTEL_RENDER_TX_BOOTSTRAP_REQUEST)
			return false;
		request.trace.operand = (uint64(sRenderReport.stage) << 32)
			| (uint64(sRenderReport.reset_stage) << 16) | sRenderReport.reset_error;
		return false;
	}
	request.trace.phase = INTEL_RENDER_TX_BOOTSTRAP_EVIDENCE;
	const IntelN100CsbReader::Report& report = sRenderCsb.LastReport();
	if (sRenderReport.stage != 11
		|| request.expectedBootstrapAwayTag
			!= NativeGpu::RcsPrivateQueueBootstrap::kIdleContextTag
		|| !NativeGpu::RcsPrivateQueueBootstrap::Completed(report.events,
			request.bootstrapTag)
		|| !NativeRenderSafe(request.hardware)
		|| !NativeOwnerPower(*(GroupContext*)request.hardware)
		|| !NativeDmaStillDirect())
		return false;

	mutex_lock(&sLock);
	request.trace.phase = INTEL_RENDER_TX_BOOTSTRAP_COMMIT;
	request.trace.operand = 0;
	const bool verified = sNativeLifecycle.Current()
			== NativeGpu::RequestLifecycle::Running
		&& NativeRenderNextBootstrapLocked() == request.bootstrapSequence
		&& sNativeRenderInitialized
		&& sRenderEngine.LastReport().stage == NativeGpu::RcsEngine::Published
		&& NativeRenderOwnerLocked(true) && NativeDmaStillDirect();
	if (verified) {
		sNativeSequence = request.bootstrapSequence;
		sRenderDefaultValid = true;
		sRenderRetired = true;
		request.bootstrapComplete = true;
		sRenderReport.mode = NATIVE_GPU_RENDER_DRAW;
	}
	mutex_unlock(&sLock);
	return verified;
}


// Printed for sampled frames before publication, and after any failed
// transaction (from RenderQueueSubmitClient), outside the CSB wait.
static void __attribute__((noinline))
RenderQueueLogOwnerImage(const RenderQueueTransactionContext& request)
{
	const auto& drawImage = request.storage->drawImage;
	dprintf("private RCS owner image prepared queue=%" B_PRIu64
		" sequence=%u root_lease=%" B_PRIu64
		" client_desc=%016" B_PRIx64 " retire_desc=%016" B_PRIx64
		" cookie_gpu=%016" B_PRIx64 " hwsp=%016" B_PRIx64
		" client_ctx=%016" B_PRIx64 " retire_ctx=%016" B_PRIx64
		" client_ring=%016" B_PRIx64 " retire_ring=%016" B_PRIx64
		" batch=%016" B_PRIx64 " command_bytes=%" B_PRIuSIZE
		" image_bytes=%" B_PRIuSIZE " mapping_bytes=%" B_PRIuSIZE
		" draw_bindings=%u auxiliary_bound=%u bank=%u\n",
		request.queueSequence, request.sequence, request.lease,
		request.image.clientDescriptor, request.image.retireDescriptor,
		request.image.cookieGpu, request.image.hwspGgtt,
		request.backing.clientContextGgtt, request.backing.retireContextGgtt,
		request.backing.clientRingGgtt, request.backing.retireRingGgtt,
		drawImage.gpuBase, drawImage.commandBytes, drawImage.imageBytes,
		drawImage.imageMappingBytes, request.storage->drawSegmentCount,
		uint32(request.storage->auxiliaryBound), request.backing.bank);
}


static bool
RenderQueuePrepareClient(void* context)
{
	using QueueImage = NativeGpu::RcsQueueImage;
	RenderQueueTransactionContext& request =
		*(RenderQueueTransactionContext*)context;
	GroupContext& hardware = *(GroupContext*)request.hardware;
	if (!sRenderAnvQueueProfileValid) {
		request.clientPreparationStatus = B_NOT_SUPPORTED;
		request.clientPreparationOperation =
			INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_ANV_PROFILE;
		request.clientPreparationDetail = 0;
		return false;
	}
	// The verified bootstrap supplies the restore profile. Establish the client
	// phase's deadline for both fresh and already-initialized engines.
	request.trace.phase = INTEL_RENDER_TX_CLIENT_CLOCK;
	request.trace.operand = 0;
	hardware.resetDeadline = request.deadline;
	if (!ResetClock(hardware))
		return false;
	const IntelN100PciSnapshot& pci = hardware.handshake->original;
	request.imageInput.identity = pci.identity;
	request.imageInput.revision = uint8(pci.classRevision);
	request.imageInput.rpcs = sRenderAnvQueueProfile.rpcs;
	request.imageInput.contextRestoreProfile = &sRenderAnvQueueProfile;
	request.imageInput.btpAlignment =
		NativeGpu::RcsContextRestoreBatch::kBtpAlignment32Byte;
	const NativeRenderQueueBacking& backing = request.backing;
	request.trace.phase = INTEL_RENDER_TX_CLIENT_IMAGE;
	request.trace.operand = 0;
	NativeGpu::RcsRetirementStore::View retire;
	if (!RenderQueueRetirementView(request, retire))
		return false;
	memset(retire.cookie, 0, 4096);
	memset(retire.batch, 0, 4096);
	const bool built = QueueImage::Build(request.imageInput, backing.clientContext,
		QueueImage::kContextBytes, backing.retireContext, QueueImage::kContextBytes,
		backing.clientRing, QueueImage::kRingBytes, backing.retireRing,
		QueueImage::kRingBytes, retire.batch,
		QueueImage::kRingBytes, request.image);
	if (built)
		request.independentRetirement = true;
	if (built && request.service != NULL)
		RenderQueueLogOwnerImage(request);
	return built;
}


static void
RenderQueueCaptureProgressSample(void* context,
	IntelN100CsbReader::ProgressSample& sample)
{
	RenderQueueTransactionContext& request =
		*(RenderQueueTransactionContext*)context;
	sample.timestamp = HandshakeTime(NULL);
	if (sample.timestamp != UINT64_MAX)
		sample.validMask |= IntelN100CsbReader::ProgressSample::kTimestampValid;

	if (request.hardware != NULL) {
		const uint32 offsets[] = {0x2034, 0x2030, 0x2074, 0x205c, 0x2140,
			0x2168, 0x2068, 0x206c, 0x209c, 0xcec4, 0x20b0, 0x20b8};
		uint32 values[sizeof(offsets) / sizeof(offsets[0])] = {};
		uint32 valid = 0;
		for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
			if (NativeRenderRawRead(request.hardware, offsets[i], values[i]))
				valid |= uint32(1) << i;
		}
		if (valid & (1u << 0)) {
			sample.engineHead = values[0];
			sample.validMask |= IntelN100CsbReader::ProgressSample::kEngineHeadValid;
		}
		if (valid & (1u << 1)) {
			sample.engineTail = values[1];
			sample.validMask |= IntelN100CsbReader::ProgressSample::kEngineTailValid;
		}
		if ((valid & ((1u << 2) | (1u << 3)))
				== ((1u << 2) | (1u << 3))) {
			sample.acthd = (uint64(values[3]) << 32) | values[2];
			sample.validMask |= IntelN100CsbReader::ProgressSample::kActhdValid;
		}
		if ((valid & ((1u << 4) | (1u << 5)))
				== ((1u << 4) | (1u << 5))) {
			sample.bbaddr = (uint64(values[5]) << 32) | values[4];
			sample.validMask
				|= IntelN100CsbReader::ProgressSample::kBatchAddressValid;
		}
		if (valid & (1u << 6)) {
			sample.ipehr = values[6];
			sample.validMask |= IntelN100CsbReader::ProgressSample::kIpehrValid;
		}
		if (valid & (1u << 7)) {
			sample.renderDone = values[7];
			sample.validMask |= IntelN100CsbReader::ProgressSample::kRenderDoneValid;
		}
		if (valid & (1u << 8)) {
			sample.mode = values[8];
			sample.validMask |= IntelN100CsbReader::ProgressSample::kModeValid;
		}
		if (valid & (1u << 9)) {
			sample.fault = values[9];
			sample.validMask |= IntelN100CsbReader::ProgressSample::kFaultValid;
		}
		if (valid & (1u << 10)) {
			sample.eir = values[10];
			sample.validMask |= IntelN100CsbReader::ProgressSample::kEirValid;
		}
		if (valid & (1u << 11)) {
			sample.esr = values[11];
			sample.validMask |= IntelN100CsbReader::ProgressSample::kEsrValid;
		}
	}

	if (request.setupOnly || request.storage == NULL
		|| request.storage->drawImage.lifetimeToken != request.lease
		|| request.session == NULL || request.session->vm == NULL
		|| request.session->vm->RootStateFor(request.lease)
			!= IntelN100ClientVm::RootPublished)
		return;

	const auto& image = request.storage->drawImage;
	for (size_t i = 0; i < image.resourceCount; ++i) {
		const auto& range = image.resources[i];
		if (range.kind != IntelN100Gen12OwnerSnapshot::kPostSyncScratch
			|| !range.gpuWrites || range.ownerCpu == NULL
			|| range.byteSize != sizeof(uint64))
			continue;
		if (request.session->vm->KernelOwnedImageMatches(image.cpuBase,
				image.gpuBase, image.imageBytes, image.imageMappingBytes,
				request.storage->drawSegments,
				request.storage->drawSegmentCount)
			&& NativeAcquire(NULL)) {
			const volatile uint32* words =
				(const volatile uint32*)range.ownerCpu;
			sample.scratch = (uint64(words[1]) << 32) | words[0];
			sample.validMask
				|= IntelN100CsbReader::ProgressSample::kScratchValid;
		}
		break;
	}

	uint32 nonce = 0, complement = 0, sequence = 0;
	if (RenderQueueReadCookie(&request, request.image.cookieGpu, nonce,
			complement, sequence)) {
		sample.cookieNonce = nonce;
		sample.cookieComplement = complement;
		sample.cookieSequence = sequence;
		sample.validMask |= IntelN100CsbReader::ProgressSample::kCookieValid;
	}
}


static void
RenderQueueLogStalledDraw(RenderQueueTransactionContext& request)
{
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	const Snapshot::OwnerImage& image = request.storage->drawImage;
	if (request.setupOnly || image.lifetimeToken != request.lease
		|| request.session->vm->RootStateFor(request.lease)
			!= IntelN100ClientVm::RootPublished)
		return;

	// RCS register offsets from the render engine base (0x2000).
	const uint32 offsets[] = {0x2034, 0x2030, 0x2074, 0x205c, 0x2140,
		0x2168, 0x2068, 0x206c, 0x209c, 0xcec4};
	uint32 values[sizeof(offsets) / sizeof(offsets[0])] = {};
	uint32 valid = 0;
	for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
		if (NativeRenderRawRead(request.hardware, offsets[i], values[i]))
			valid |= uint32(1) << i;
	}
	dprintf("private RCS stalled draw sequence=%u valid=%03x head=%08x tail=%08x"
		" acthd=%08x:%08x bbaddr=%08x:%08x ipehr=%08x done=%08x mode=%08x"
		" fault=%08x batch=%" B_PRIx64 " bytes=%" B_PRIuSIZE
		" client_ring=%" B_PRIx64 " retire_ring=%" B_PRIx64 "\n",
		request.sequence, valid, values[0], values[1], values[3], values[2],
		values[5], values[4], values[6], values[7], values[8], values[9],
		image.gpuBase, image.commandBytes, request.backing.clientRingGgtt,
		request.backing.retireRingGgtt);

	uint32 nonce = 0, complement = 0, sequence = 0;
	const bool cookieReadable = RenderQueueReadCookie(&request,
		request.image.cookieGpu, nonce, complement, sequence);
	dprintf("private RCS stalled draw cookie valid=%u value=%08x:%08x:%08x\n",
		unsigned(cookieReadable), nonce, complement, sequence);
	for (size_t i = 0; i < image.resourceCount; ++i) {
		const Snapshot::ResourceRange& range = image.resources[i];
		if (range.kind != Snapshot::kPostSyncScratch || !range.gpuWrites
			|| range.ownerCpu == NULL || range.byteSize != sizeof(uint64))
			continue;
		if (request.session->vm->KernelOwnedImageMatches(image.cpuBase,
				image.gpuBase, image.imageBytes, image.imageMappingBytes,
				request.storage->drawSegments, request.storage->drawSegmentCount)
			&& NativeAcquire(NULL)) {
			const volatile uint32* words = (const volatile uint32*)range.ownerCpu;
			const uint32 low = words[0];
			const uint32 high = words[1];
			dprintf("private RCS stalled draw scratch gpu=%" B_PRIx64
				" value=%08x:%08x\n", range.ownerGpu, high, low);
		}
		break;
	}
}


// Capture only the bounded, GPU-read-only state from the actual published
// image. The FNV-1a values correlate diagnostics; they grant no authority.
static void
RenderQueueLogRetainedImageMap(const RenderQueueTransactionContext& request)
{
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	const RenderQueueStorage& storage = *request.storage;
	const auto& image = storage.drawImage;
	if (request.setupOnly || image.lifetimeToken != request.lease
		|| image.resourceCount > Snapshot::kMaxResources
		|| storage.drawSegmentCount != image.resourceCount + 1
		|| request.session->vm->RootStateFor(request.lease) != IntelN100ClientVm::RootPublished
		|| !request.session->vm->KernelOwnedImageMatches(image.cpuBase, image.gpuBase,
			image.imageBytes, image.imageMappingBytes, storage.drawSegments, storage.drawSegmentCount))
		return;

	for (uint32 i = 0; i < storage.drawSegmentCount; ++i) {
		const auto& segment = storage.drawSegments[i];
		const auto kind = i == 0 ? Snapshot::kCommand : image.resources[i - 1].kind;
		const bool readState = !segment.gpuWrites && segment.logicalBytes <= Snapshot::kMaxCommandBytes
			&& (kind == Snapshot::kCommand || kind == Snapshot::kVertexFetch
				|| kind == Snapshot::kVertexShader || kind == Snapshot::kFragmentShader
				|| kind == Snapshot::kSurfaceState || kind == Snapshot::kDynamicState
				|| kind == Snapshot::kBindingTable || kind == Snapshot::kIndexBuffer);
		uint64 signature = 0;
		if (readState) {
			signature = UINT64_C(14695981039346656037);
			const uint8* bytes = (const uint8*)segment.cpuAddress;
			for (size_t j = 0; j < segment.logicalBytes; ++j)
				signature = (signature ^ bytes[j]) * UINT64_C(1099511628211);
		}
		dprintf("private RCS retained image sequence=%u index=%u kind=%u"
			" gpu=%" B_PRIx64 " bytes=%" B_PRIuSIZE " mapping=%" B_PRIuSIZE
			" writable=%u checksum_bytes=%" B_PRIuSIZE " fnv1a=%016" B_PRIx64 "\n",
			request.sequence, i, unsigned(kind), segment.gpuAddress, segment.logicalBytes,
			segment.mappingBytes, unsigned(segment.gpuWrites), readState ? segment.logicalBytes : 0,
			signature);
	}
}


static void
RenderQueueLogProgressSamples(const RenderQueueTransactionContext& request,
	const IntelN100CsbReader::Report& report, const char* phase = "")
{
	for (uint32 i = 0; i < report.progressSampleCount; ++i) {
		const auto& sample = report.progressSamples[i];
		dprintf("private RCS %sprogress queue=%" B_PRIu64
			" sequence=%u poll=%u time=%" B_PRIu64 " csb_tail=%u accepted=%u"
			" valid=%08x head=%08x tail=%08x acthd=%016" B_PRIx64
			" bbaddr=%016" B_PRIx64 " ipehr=%08x done=%08x mode=%08x"
			" fault=%08x EIR=%08x ESR=%08x scratch=%016" B_PRIx64
			" cookie=%08x:%08x:%08x\n",
			phase, request.queueSequence, request.sequence, sample.poll,
			sample.timestamp, sample.csbTail, sample.acceptedEvents,
			sample.validMask, sample.engineHead, sample.engineTail,
			sample.acthd, sample.bbaddr, sample.ipehr, sample.renderDone,
			sample.mode, sample.fault, sample.eir, sample.esr, sample.scratch,
			sample.cookieNonce, sample.cookieComplement,
			sample.cookieSequence);
	}
	if (report.progressSampleTruncated) {
		dprintf("private RCS %sprogress trace truncated queue=%" B_PRIu64
			" sequence=%u retained=%u capacity=%u\n", phase, request.queueSequence,
			request.sequence, report.progressSampleCount,
			IntelN100CsbReader::kProgressSampleCapacity);
	}
}


static void
RenderQueueObserveAfterDeadline(RenderQueueTransactionContext& request)
{
	using Sample = IntelN100CsbReader::ProgressSample;
	NativeGpu::RcsOwnerTransaction::DeadlineObservation late = {};
	sRenderQueueTransaction.ObserveAfterDeadline(RenderQueueCsbIo(request),
		request.deadline, late);
	if (late.csb == NULL) {
		dprintf("private RCS post-deadline queue=%" B_PRIu64
			" sequence=%u attempted=0\n", request.queueSequence, request.sequence);
		return;
	}
	const auto& csb = *late.csb;
	const auto& sample = late.completion;
	const uint32 idleMask = Sample::kModeValid | Sample::kEirValid
		| Sample::kEsrValid | Sample::kFaultValid;
	const bool cookieMatches = (sample.validMask & Sample::kCookieValid)
		&& sample.cookieNonce == request.nonce && sample.cookieComplement == ~request.nonce
		&& sample.cookieSequence == request.sequence;
	const bool idleClear = (sample.validMask & idleMask) == idleMask
		&& (sample.mode & 0x200) != 0 && sample.eir == 0 && sample.esr == 0
		&& sample.fault == 0;
	dprintf("private RCS post-deadline queue=%" B_PRIu64
		" sequence=%u attempted=1 start=%" B_PRIu64 " end=%" B_PRIu64
		" cutoff=%" B_PRIu64 " csb_error=%u polls=%u events=%u tail=%u prefix_match=%u"
		" raw=%016" B_PRIx64 "/%016" B_PRIx64 "/%016" B_PRIx64
		" completion_valid=%08x cookie_match=%u idle_clear=%u\n",
		request.queueSequence, request.sequence, csb.start, csb.previous, csb.deadline,
		unsigned(csb.error), csb.polls, csb.events.accepted, csb.tail,
		unsigned(late.prefixMatched), csb.events.raw[0], csb.events.raw[1],
		csb.events.raw[2], sample.validMask, unsigned(cookieMatches), unsigned(idleClear));
	RenderQueueLogProgressSamples(request, csb, "post-deadline ");
}


static bool
RenderQueueSubmitClient(void* context)
{
	RenderQueueTransactionContext& request =
		*(RenderQueueTransactionContext*)context;
	request.trace.phase = INTEL_RENDER_TX_CLIENT_TRANSACTION;
	if (!request.setupOnly) {
		RenderBufferSession::LifecycleReceipt& receipt =
			request.session->lifecycleReceipt;
		receipt.queue = request.queueHandle;
		receipt.transaction = request.queueSequence;
		receipt.rootLease = request.lease;
		receipt.ticket = request.ticket;
		receipt.submissionSequence = request.sequence;
		receipt.submitTimeUs = (uint64)system_time();
		if (request.service != NULL) {
			request.service->submitCpu = smp_get_current_cpu();
			request.service->cacheUsBefore = sNativeMetrics.cache_us;
			request.service->cacheCallsBefore = sNativeMetrics.cache_calls;
		}
	}
	const IntelN100Gen12OwnerSnapshot::OwnerImage* drawImage =
		request.storage != NULL ? &request.storage->drawImage : NULL;
	const uint32 imageBuilt = drawImage != NULL
		&& drawImage->lifetimeToken == request.lease;
	const uint32 imageBound = request.storage != NULL
		&& request.storage->drawBound;
	const uint64 batchGpu = drawImage != NULL ? drawImage->gpuBase : 0;
	const size_t batchBytes = drawImage != NULL ? drawImage->commandBytes : 0;
	const bool ok = RenderQueueRunClientTransaction(context, request.hardware,
		request.deadline);
	// Both receipt lines are printed after the GPU work has completed or
	// failed, so serial logging can't eat into the CSB wait.
	dprintf("private RCS client submit begin queue=%" B_PRIu64
		" sequence=%u batch=%" B_PRIx64 " bytes=%" B_PRIuSIZE
		" image_built=%u image_bound=%u root_lease=%" B_PRIu64 "\n",
		request.queueSequence, request.sequence, batchGpu, batchBytes,
		imageBuilt, imageBound, request.lease);
	if (sRenderQueueTransactionConstructed) {
		const auto& report = sRenderQueueTransaction.LastReport();
		request.trace.operand = (uint64(report.stage) << 32) | report.error;
		dprintf("private RCS transaction result queue=%" B_PRIu64
			" sequence=%u ok=%u stage=%u error=%u outcome=%u published=%u"
			" activated=%u switched_away=%u cookie=%u idle_error_clear=%u"
			" output_written=%u tlb_invalidated=%u root_retired=%u"
			" root_released=%u resources_retained=%u\n",
			request.queueSequence, request.sequence, uint32(ok),
			unsigned(report.stage), unsigned(report.error),
			unsigned(report.outcome), uint32(report.published),
			uint32(report.clientActivated),
			uint32(report.clientSwitchedAway),
			uint32(report.cookieMatched),
			uint32(report.engineIdleAndErrorClear),
			uint32(report.outputWritten), uint32(report.tlbInvalidated),
			uint32(report.rootRetired), uint32(report.rootReleased),
			uint32(report.resourcesRetained));
		if (!ok && report.error == NativeGpu::RcsOwnerTransaction::CsbFailed) {
			const auto& csb = report.csb;
			const auto& safety = ((GroupContext*)request.hardware)->safety;
			request.trace.phase = INTEL_RENDER_TX_CLIENT_CSB;
			// Four-bit FIFO cursors (12 entries), 0xf denotes invalid.
			const uint32 tail = csb.tail < kN100CsbEntries ? csb.tail : 15;
			request.trace.csbFields = uint32(csb.error) | (csb.events.accepted << 4)
				| (csb.initialTail << 8) | (tail << 12) | (csb.slot << 16)
				| (uint32(csb.events.error) << 20) | (safety.reason << 24);
			request.trace.operand = csb.error == IntelN100CsbReader::EventRejected
				? csb.events.attemptedRaw : (uint64(csb.polls) << 32) | uint32(csb.elapsed);
			dprintf("private RCS client CSB error=%u events=%u poll=%u tail=%u/%u "
				"slot=%u raw=%016" B_PRIx64 " elapsed=%" B_PRIu64
				" safety=%u EIR=%x ESR=%x diagnostic_available=%u"
				" diagnostic_count=%u diagnostic_truncated=%u diagnostic_error=%u"
				" diagnostic_tail=%u generation=%" B_PRIu64
				" initial_away_tag=%u client_tag=%u retire_tag=%u\n",
				unsigned(csb.error),
				csb.events.accepted, csb.polls, csb.initialTail, csb.tail,
				csb.slot, uint64(csb.entry), uint64(csb.elapsed), safety.reason,
				sRenderReport.eir, sRenderReport.esr, csb.diagnosticAvailable,
				csb.diagnosticCount, uint32(csb.diagnosticTruncated),
				unsigned(csb.diagnosticError), csb.diagnosticTail,
				csb.events.generation, csb.events.initialAwayTag,
				request.clientTag, request.retireTag);
			for (uint32 i = 0; i < csb.diagnosticCount; ++i) {
				const uint32 slot = (csb.initialTail + 1 + i)
					% kN100CsbEntries;
				const uint64 raw = csb.diagnosticEntries[i];
				const IntelN100CsbEvent event = intel_n100_csb_decode(raw);
				dprintf("private RCS client CSB entry index=%u slot=%u raw=%016"
					B_PRIx64 " to=%u away=%u class=%u instance=%u new_queue=%u"
					" semaphore=%u to_counter=%u away_counter=%u detail=%u"
					" wait_detail=%u\n", i, slot, raw, event.toTag,
					event.awayTag, event.engineClass, event.instance,
					uint32(event.newQueue), uint32(event.semaphoreMode),
					event.toCounter, event.awayCounter, event.detail,
					event.waitDetail);
			}
		}
		if (!ok && request.service == NULL
			&& request.independentRetirement)
			RenderQueueLogOwnerImage(request);
		if (!ok && report.published && report.resourcesRetained)
			RenderQueueLogStalledDraw(request);
		// Up to eight more lines: failures and sampled frames only.
		if (!ok || request.service != NULL)
			RenderQueueLogProgressSamples(request, report.csb);
		if (!ok && !request.setupOnly && report.published && report.resourcesRetained) {
			if (report.csb.error == IntelN100CsbReader::Deadline)
				RenderQueueObserveAfterDeadline(request);
			RenderQueueLogRetainedImageMap(request);
		}
	}
	if (ok)
		request.trace.phase = INTEL_RENDER_TX_CALLBACK_COMPLETE;
	return ok;
}


static bool
RenderQueueRunTransaction(void* context, void* hardware, uint64 deadline)
{
	RenderQueueTransactionContext& request =
		*(RenderQueueTransactionContext*)context;
	if (hardware == NULL || deadline == 0)
		return false;
	request.hardware = hardware;
	request.deadline = deadline;
	// NativeRenderRequest is the trusted bootstrap worker. Calling it directly
	// here keeps bootstrap and client work inside the same owner/group scope;
	// RunNativeRenderOwned would start a second admission and ownership token.
	NativeGpu::RcsPrivateQueueBootstrap::IO bootstrapIo = {&request,
		RenderQueueBootstrapState, RenderQueueBootstrapOwner,
		RenderQueuePrepareClient, RenderQueueSubmitClient};
	return NativeGpu::RcsPrivateQueueBootstrap::Run(bootstrapIo);
}


static bool
RenderQueueDrainAfterConfirmedResetLocked(RenderQueueStorage& storage)
{
	// Destroying an earlier queue leaves a hole in the instance table.
	for (RenderQueueInstance* instance : storage.instances) {
		if (instance == NULL || !instance->queue.IsFaulted())
			continue;
		if (!instance->queue.ConfirmReset(true, true))
			return false;
		IntelN100RenderQueue::RetiredSubmission retired = {};
		while (instance->queue.PeekReclaimable(retired)) {
			if (storage.arena == NULL || retired.ticketCount != 1)
				return false;
			const uint64 ticket = retired.tickets[0];
			const auto state = storage.arena->StateFor(ticket);
			if (state != IntelN100SubmissionArena::Free) {
				if (state != IntelN100SubmissionArena::Acquired
					&& state != IntelN100SubmissionArena::Staged
					&& state != IntelN100SubmissionArena::Validated)
					return false;
				if (!storage.arena->Cancel(ticket))
					return false;
			}
			if (!instance->queue.TakeReclaimable(retired))
				return false;
		}
	}
	return true;
}

// Called only after NativeRenderResumeWork completed the trusted reset and
// the wrapper rechecked owner, PCI/DMA, and forcewake state. Drain queue-ledger
// tickets before releasing the transaction root; any unfamiliar arena state
// stays pinned and keeps reset admission closed.
static bool
NativeBufferObjectsRcsResetRecovery()
{
	mutex_lock(&sBufferLock);
	for (RenderBufferSession* session = sRenderBufferSessions; session != NULL;
		session = session->next) {
		RenderQueueStorage* storage = session->queues;
		if (storage != NULL && !RenderQueueDrainAfterConfirmedResetLocked(*storage)) {
			mutex_unlock(&sBufferLock);
			return false;
		}
	}
	if (sRenderQueueTransactionConstructed
		&& !sRenderQueueTransaction.RecoverAfterReset(true)) {
		mutex_unlock(&sBufferLock);
		return false;
	}
	for (RenderBufferSession* session = sRenderBufferSessions; session != NULL;
		session = session->next) {
		if (session->vm != NULL && session->vm->RootLeaseCount() != 0) {
			mutex_unlock(&sBufferLock);
			return false;
		}
	}
	for (RenderBufferSession* session = sRenderBufferSessions; session != NULL;
		session = session->next) {
		session->vmUsedBeforeReset |= session->vmUsedByDevice;
		session->vmUsedByDevice = false;
		RenderQueueStorage* storage = session->queues;
		if (storage == NULL)
			continue;
		storage->retireContextActive = false;
		if (storage->rcsFaulted && storage->arena != NULL
			&& storage->arena->OutstandingCount() == 0) {
			storage->rcsFaulted = false;
			storage->ownerFaulted = false;
		}
	}
	if (!NativeGpu::RcsQueueBank::ResetAfterQuiescence(true,
			sQueueRcsActiveBank, sRenderQueuePriorActiveTag)) {
		mutex_unlock(&sBufferLock);
		return false;
	}
	sRenderQueueSafeAbortReady = false;
	sRenderQueuePriorSession = NULL;
	sRenderQueuePriorStorage = NULL;
	// Confirmed RCS reset and TLB invalidation retired the final hardware
	// context. Drop every active-context reference before freeing its storage.
	for (RenderBufferSession* session = sRenderBufferSessions; session != NULL;
		session = session->next) {
		if (session->closing && !RenderBufferReapQueueStorageLocked(session)) {
			mutex_unlock(&sBufferLock);
			return false;
		}
	}
	dprintf("intel_memory_owner: private RCS reset and TLB invalidation confirmed\n");
	ReapClosedRenderBufferSessionsLocked();
	mutex_unlock(&sBufferLock);
	return true;
}

static void
RenderQueueSetFailureInfo(intel_render_queue_failure_info* failureInfo,
	uint64 queueHandle, uint32 failureStage, status_t operationStatus,
	int32 operationResult, uint32 resultKind, uint32 detailKind,
	uint64 detail0, uint64 detail1)
{
	IntelN100RenderQueueFailureInfoRecord::Set(failureInfo, queueHandle,
		failureStage, operationStatus, operationResult, resultKind, detailKind,
		detail0, detail1);
}


static void
RenderQueueLogDrawPreflightFailure(uint64 queueHandle, uint64 commandBytes,
	const IntelN100Gen12RenderStreamAnalyzer::Analysis& analysis,
	const RenderQueueDrawPreflightTrace& trace)
{
		dprintf("intel_memory_owner: private RCS draw preflight trace"
		" queue=%" B_PRIu64 " bytes=%" B_PRIu64
		" draws=%" B_PRIuSIZE " packets=%" B_PRIuSIZE
		" operation=%" B_PRIu32 " status=%" B_PRId32
		" reason=%" B_PRId32 " kind=%" B_PRIu32
		" operand=0x%" B_PRIx64 " diagnostic=%" B_PRIu32 "\n",
		queueHandle, commandBytes, analysis.drawCount, analysis.packetCount,
		trace.operation, trace.status, trace.reason, trace.kind, trace.operand,
		trace.diagnostic);
}


static void
RenderQueueRecordOwnerImageFailure(
	intel_render_queue_failure_info* failureInfo, uint64 queueHandle,
	uint32 operation, status_t operationStatus, int32 operationResult,
	uint32 resultKind, uint64 detail)
{
	RenderQueueSetFailureInfo(failureInfo, queueHandle,
		INTEL_RENDER_QUEUE_FAILURE_OWNER_IMAGE, operationStatus,
		operationResult, resultKind,
		INTEL_RENDER_QUEUE_FAILURE_DETAIL_OWNER_IMAGE_GATE,
		operation, detail);
}


static void
RenderQueueRecordCleanupFailure(intel_render_queue_failure_info* failureInfo,
	uint64 queueHandle, uint32 cleanupStage, status_t cleanupStatus)
{
	IntelN100RenderQueueFailureInfoRecord::RecordCleanup(failureInfo,
		queueHandle, cleanupStage, cleanupStatus);
}


#include "render/RenderQueueStreamAnalysis.inc"

// Shared by the private submitter and host preparation tests. The caller
// owns the ticket, lease and any bindings created before a failed build.
static bool
RenderQueuePrepareSingleDraw(RenderBufferSession* session, RenderQueueStorage* storage,
	uint64 lease, uint64 ticket, const IntelN100ClientVm::ClientRange& commandRange,
	uint64 commandSize, RenderQueuePreflight* preflight, bool& drawImageBound)
{
	auto& analysis = preflight->analysis;
	auto& trace = preflight->drawTrace;
	if (!RenderQueueValidateDrawShaders(session, storage, lease, analysis, preflight))
		return false;
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;
	const RenderQueueShaderEvidence* vertex = NULL;
	const RenderQueueShaderEvidence* fragment = NULL;
	for (uint32 i = 0; i < storage->shaderEvidenceCount; ++i) {
		const auto& shader = storage->shaderEvidence[i];
		if (shader.stage == ShaderPolicy::kVertexStage)
			vertex = &shader;
		else if (shader.stage == ShaderPolicy::kFragmentStage)
			fragment = &shader;
	}
	if ((vertex == NULL) != analysis.IsFragmentOnlyDraw()
		|| fragment == NULL || storage->renderTargetMetadataCount != 1)
		return false;

	Snapshot::ShaderSpan vertexSpan = {};
	if (vertex != NULL) {
		vertexSpan = {&vertex->analysis, vertex->gpuAddress,
			vertex->programBytes, true};
	}
	const Snapshot::ShaderSpan fragmentSpan = {&fragment->analysis,
		fragment->gpuAddress, fragment->programBytes, true};
	Snapshot::DrawPlan& plan = preflight->drawPlan;
	Snapshot::SampledResourceView sampledView = {};
	bool sampledViewReady = false;
	if (preflight->sampledOutput.pairCount == 0) {
		sampledViewReady = !preflight->sampledInputValid;
	} else if (preflight->sampledInputValid && preflight->sampledOutput.stageKnown
		&& preflight->sampledInput.stage == preflight->sampledOutput.stage) {
		sampledView = {&preflight->sampledInput, &preflight->sampledOutput,
			preflight->sampledStaging, sizeof(preflight->sampledStaging)};
		sampledViewReady = true;
	}
	if (!sampledViewReady) {
		trace = {INTEL_RENDER_DRAW_SAMPLED_VIEW, B_BAD_DATA, 0,
			INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN,
			preflight->sampledOutput.pairCount};
		return false;
	}
	const Snapshot::Result planned = Snapshot::PlanDraw(
		commandRange.requestedAddress, (size_t)commandSize, 1,
		analysis, vertexSpan, fragmentSpan,
		storage->renderTargetMetadata[0], sampledView, plan);
	trace = {INTEL_RENDER_DRAW_PLAN, B_BAD_DATA, planned,
		INTEL_RENDER_QUEUE_FAILURE_RESULT_ENUM, commandSize};
	if (planned != Snapshot::kSuccess)
		return false;

	const status_t auxiliary = RenderQueueEnsureAuxiliaryLocked(storage);
	trace = {INTEL_RENDER_DRAW_AUXILIARY_ALLOCATE, auxiliary, auxiliary,
		INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS, 0};
	if (auxiliary != B_OK)
		return false;

	trace = {INTEL_RENDER_DRAW_AUXILIARY_BIND, B_BAD_DATA, 0,
		INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, 0};
	if (!RenderQueueBindAuxiliaryForLease(session, storage, lease))
		return false;

	trace.operation = INTEL_RENDER_DRAW_IMAGE_BIND;
	trace.operand = plan.imageMappingBytes;
	drawImageBound = RenderQueueBindDrawImageForLease(
		session, storage, lease, plan);
	if (!drawImageBound)
		return false;

	const void* staged = NULL;
	size_t stagedBytes = 0;
	Snapshot::OwnerImage& ownerImage = preflight->image;
	RenderQueueOwnerSnapshotContext snapshotContext = {
		session, lease, &storage->renderTargetMetadata[0],
		preflight, storage->arena, ticket};
	trace.operation = INTEL_RENDER_DRAW_COMMAND_SNAPSHOT;
	trace.operand = ticket;
	if (!storage->arena->GetSnapshot(*session->vm, lease, ticket,
			commandRange, &staged, &stagedBytes)
		|| stagedBytes != commandSize)
		return false;

	const Snapshot::Result built = Snapshot::BuildDraw(
		(const uint32*)staged, (size_t)commandSize,
		commandRange.requestedAddress, 1, plan, analysis, vertexSpan,
		fragmentSpan, storage->renderTargetMetadata[0], sampledView, lease,
		storage->drawGpu, storage->drawAddress, storage->drawMappingBytes,
		RenderQueueCopyOwnerRange, RenderQueueRevalidateOwnerImage,
		&snapshotContext, ownerImage, preflight->sampledRecheck);
	trace = {INTEL_RENDER_DRAW_BUILD_IMAGE, B_BAD_DATA, built,
		INTEL_RENDER_QUEUE_FAILURE_RESULT_ENUM, storage->drawMappingBytes};
	if (built != Snapshot::kSuccess)
		return false;

	trace = {INTEL_RENDER_DRAW_VERIFY_MAPPING, B_BAD_DATA, 0,
		INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, storage->drawMappingBytes};
	if (!session->vm->KernelOwnedImageMatches(storage->drawAddress,
			storage->drawGpu, storage->drawBytes, storage->drawMappingBytes,
			storage->drawSegments, storage->drawSegmentCount))
		return false;
	storage->drawImage = ownerImage;
	return true;
}


// Only the disabled-VS, unblended, full rectangle state is supported.
// Dynamic pointers name client data independent of the sampler and vertices.
struct RenderQueueTransferDynamic {
	uint8 viewport[8];
	uint8 color[24];
	uint8 blend[68];

	bool Read(RenderBufferSession* session, uint64 lease,
		const IntelN100Gen12RenderStreamAnalyzer::DrawStateSnapshot& draw,
		const RenderQueueMipChain& chain)
	{
		using Policy = IntelN100Gen12DrawDynamicState;
		RenderQueueTargetValidationContext context = {session, lease};
		auto read = [&](Policy::Kind kind, uint8* data, size_t bytes) {
			const auto& ref = draw.dynamicState.references[kind];
			IntelN100Gen12RenderTargetValidator::OwnerRange owner = {};
			return ref.location.valid && bytes == Policy::Describe(kind).bytes
				&& RenderQueueCopyTargetState(&context, ref.address, bytes, data, owner)
				&& chain.StateDisjoint(owner.handle, ref.address, bytes)
				&& Policy::ValidateForDraw(kind, data, bytes, draw.psBlendKnown, draw.psBlend);
		};
		return draw.dynamicState.count == 3
			&& !Policy::BlendEnabled(draw.psBlendKnown, draw.psBlend)
			&& read(Policy::kCcViewport, viewport, sizeof(viewport))
			&& read(Policy::kColorCalc, color, sizeof(color))
			&& read(Policy::kBlend, blend, sizeof(blend));
	}
};


static bool
RenderQueueReadTransferVertices(RenderBufferSession* session, uint64 lease,
	const IntelN100Gen12RenderStreamAnalyzer::DrawStateSnapshot& draw,
	const RenderQueueMipChain& chain, IntelN100Gen12TransferVertices& vertices,
	RenderQueueTransferRanges::Region& region)
{
	if (draw.vertexBufferCount != 2 || draw.fetchRangeCount != 2)
		return false;
	const bool linear = chain.packedUint4 && chain.pair.sampled[0] == 0x20094000
		&& chain.pair.target[0] == 0x20094000;
	const uint32 pack = chain.level != 0 || chain.rgba || linear ? 1
		: chain.inspected && !chain.packedUint4 ? 2 : 4;
	RenderQueueTargetValidationContext context = {session, lease};
	for (size_t i = 0; i < 2; i++) {
		const auto& buffer = draw.vertexBuffers[i];
		const auto& fetch = draw.fetchRanges[draw.fetchRanges[0].binding == i ? 0 : 1];
		const size_t bytes = i == 0 ? sizeof(vertices.position) : pack == 1 ? 48 : 64;
		IntelN100Gen12RenderTargetValidator::OwnerRange owner = {};
		if (buffer.binding != i || buffer.byteSize != bytes
			|| fetch.binding != i || fetch.gpuAddress != buffer.gpuAddress
			|| fetch.byteSize != bytes
			|| !RenderQueueCopyTargetState(&context, buffer.gpuAddress, bytes,
				i == 0 ? vertices.position : vertices.attributes, owner)
			|| !chain.StateDisjoint(owner.handle, buffer.gpuAddress, bytes))
			return false;
	}
	const auto& dst = chain.pair.target;
	if (chain.level == 0 && chain.rgba && chain.pair.sampled[2] != dst[2]) {
		region = {0, 0, chain.width, chain.height, (dst[2] & 0x3fff) + 1,
			(dst[2] >> 16) + 1};
		return vertices.MatchesRegion(region.w, region.h, region.width, region.height,
			region.x, region.y);
	}
	return vertices.Matches(chain.width, chain.height, chain.level, pack);
}


// A transfer run must never fall through to the single-draw builder with
// the last transfer's evidence. Validate each operation on the frozen lease
// and surface the first unsupported resource before any publication.
static status_t
RenderQueueCheckTransferResources(RenderBufferSession* session,
	RenderQueueStorage* storage, uint64 lease, RenderQueuePreflight& proof,
	const IntelN100Gen12RenderStreamAnalyzer::TransferRun& run,
	size_t& checked, RenderQueueTransferRanges& ranges,
	RenderQueueTransferPayload& payload, RenderQueueTransferState& state,
	RenderQueueTransferPair (&pairs)[IntelN100Gen12RenderStreamAnalyzer::kMaxTransfers],
	size_t commandBytes, IntelN100Gen12TransferImage& image)
{
	state.Reset();
	ranges.Reset();
	checked = 0;
	RenderQueueMipChain chain = {};
	chain.hostCopy = run.count && run.transfers[run.count - 1].hostFlush;
	auto& analysis = proof.analysis;
	for (; checked < run.count; ++checked) {
		const auto& op = run.transfers[checked];
		analysis = {};
		analysis.drawCount = 1;
		analysis.drawState = op.draw;
		analysis.fetchRangeCount = op.draw.fetchRangeCount;
		analysis.stateBaseAddress = op.draw.stateBaseAddress;
		analysis.rectangleCopy = op.draw.sourceLocations.primitivePacket;
		if (!RenderQueueValidateDrawShaders(session, storage, lease, analysis,
				&proof, NULL, NULL, &chain))
			return proof.drawTrace.status != B_OK ? proof.drawTrace.status : B_BAD_DATA;
		if (!chain.inspected) {
			if (storage->renderTargetMetadataCount != 1
				|| storage->renderTargetMetadataLease != lease) {
				proof.drawTrace = {INTEL_RENDER_DRAW_COLOR_TARGET, B_BAD_DATA, 0,
					INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, checked};
				return B_BAD_DATA;
			}
			const auto& target = storage->renderTargetMetadata[0];
			const auto& output = proof.sampledOutput;
			if (target.RenderFootprint().layout
					!= IntelN100Gen12RenderTargetValidator::kYMajorUint4TransferTarget
				|| output.pairCount != 1
				|| output.pairs[0].imagePayloadRecord >= output.recordCount) {
				proof.drawTrace = {INTEL_RENDER_DRAW_PLAN, B_NOT_SUPPORTED, 0,
					INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, checked};
				return B_NOT_SUPPORTED;
			}
			if (!chain.pair.Matches(target, proof)) {
				proof.drawTrace = {INTEL_RENDER_DRAW_PLAN, B_BAD_DATA, 0,
					INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, checked};
				return B_BAD_DATA;
			}
			chain.source = output.records[output.pairs[0].imagePayloadRecord].owner;
			chain.base = target.Target();
			chain.width = target.Surface().width * 4;
			chain.height = target.Surface().height;
			chain.pitch = target.Surface().rowPitchBytes;
		}
		IntelN100Gen12TransferVertices vertices = {};
		RenderQueueTransferDynamic dynamic;
		RenderQueueTransferRanges::Region region = {};
		if (!RenderQueueReadTransferVertices(session, lease, op.draw, chain, vertices, region)
			|| !dynamic.Read(session, lease, op.draw, chain)
			|| !state.Append(checked, vertices, dynamic, storage->shaderSnapshot,
				storage->shaderEvidence[0].programBytes, chain.level != 0)) {
			proof.drawTrace = {INTEL_RENDER_DRAW_PLAN, B_BAD_DATA, 0,
				INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, checked};
			return B_BAD_DATA;
		}
		const bool ys = chain.yf && (chain.tilingMode >> 18) == 2;
		bool planned;
		if (chain.packedUint4 && checked != 0) {
			// Only reuse a preceding full write. Tiled views cannot be
			// reinterpreted. Tight linear buffers can change row shape.
			const auto& previous = pairs[checked - 1];
			const auto* producer = ranges.At(checked - 1);
			const bool linear = previous.target[0] == 0x20094000
				&& chain.pair.sampled[0] == 0x20094000;
			planned = producer && (linear || !memcmp(previous.target, chain.pair.sampled,
					sizeof(previous.target)))
				&& chain.source.requestedAddress == producer->target.base + producer->target.offset
				&& ranges.AppendDependentCopy(checked, chain.source, chain.base);
		} else {
			planned = (!chain.hostCopy || (chain.packedUint4
					&& chain.pair.sampled[0] == 0x20094000))
				&& ranges.Append(checked, chain.level, chain.source, chain.base, ys, region);
		}
		if (!planned) {
			proof.drawTrace = {INTEL_RENDER_DRAW_PLAN, B_BAD_DATA, 0,
				INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, checked};
			return B_BAD_DATA;
		}
		pairs[checked] = chain.pair;
	}
	if (!payload.Plan(*session->vm, lease, ranges)
		|| !image.Plan(commandBytes, state, payload, INTEL_RENDER_MAX_BUFFER_SIZE)) {
		proof.drawTrace = {INTEL_RENDER_DRAW_PLAN, B_BAD_DATA, 0,
			INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, run.count};
		return B_BAD_DATA;
	}
	proof.drawTrace = {};
	return B_OK;
}


static status_t
RenderQueueBuildTransferData(RenderBufferSession* session, RenderQueueStorage* storage,
	uint64 lease, const RenderQueueTransferRanges& ranges,
	RenderQueueTransferPayload& payload, const RenderQueueTransferState& state,
	const RenderQueueTransferPair* pairs, const IntelN100Gen12TransferImage& image,
	bool& bound, RenderQueueDrawPreflightTrace& trace)
{
	const status_t auxiliary = RenderQueueEnsureAuxiliaryLocked(storage);
	trace = {INTEL_RENDER_DRAW_AUXILIARY_ALLOCATE, auxiliary, auxiliary,
		INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS, 0};
	if (auxiliary != B_OK)
		return auxiliary;
	trace = {INTEL_RENDER_DRAW_AUXILIARY_BIND, B_BAD_DATA, 0,
		INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, 0};
	if (!RenderQueueBindAuxiliaryForLease(session, storage, lease))
		return B_BAD_DATA;

	trace = {INTEL_RENDER_DRAW_IMAGE_BIND, B_BAD_DATA, 0,
		INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, image.imageMappingBytes};
	if (storage->drawArea >= B_OK || storage->frameCharge || storage->transfer.IsSet())
		return B_BAD_DATA;
	const bool mapped = RenderQueueBindOwnerImageForLease(session, storage, lease,
		image, false, IntelN100Gen12OwnerSnapshot::kRenderTarget);
	// A failed unbind or deletion can retain the backing on rollback.
	if (storage->drawArea >= B_OK) {
		storage->frameCharge = image.imageMappingBytes;
		session->vmPinnedBytes += image.imageMappingBytes;
		sRenderVmPinnedBytes += image.imageMappingBytes;
	}
	if (!mapped)
		return B_BAD_DATA;
	bound = true;
	trace.operation = INTEL_RENDER_DRAW_BUILD_IMAGE;
	if (!image.BuildData(*session->vm, lease, ranges, payload, state, pairs,
			storage->drawGpu, static_cast<uint8*>(storage->drawAddress),
			storage->drawMappingBytes))
		return B_BAD_DATA;

	trace.operation = INTEL_RENDER_DRAW_VERIFY_MAPPING;
	if (!session->vm->KernelOwnedImageMatches(storage->drawAddress,
			storage->drawGpu, storage->drawBytes, storage->drawMappingBytes,
			storage->drawSegments, storage->drawSegmentCount))
		return B_BAD_DATA;
	return B_OK;
}


template<class Image>
static void
RenderQueueRetainImage(RenderBufferSession* session, RenderQueueStorage* storage,
	uint64 lease, const Image& image, ObjectDeleter<RenderQueueTransferCompletion>& retained)
{
	auto* base = static_cast<uint8*>(storage->drawAddress);
	const uint64 gpu = storage->drawGpu;
	const size_t bytes = image.spans[Image::Command].logicalBytes;
	// Only owner-owned mappings outlive the temporary planning records.
	auto& output = storage->drawImage;
	output = {};
	output.cpuBase = base;
	output.gpuBase = gpu;
	output.commandBytes = bytes;
	output.commandMappingBytes = image.spans[Image::Command].mappingBytes;
	output.imageBytes = image.imageBytes;
	output.imageMappingBytes = image.imageMappingBytes;
	output.lifetimeToken = lease;
	static_assert(Image::Count - 1 <= IntelN100Gen12OwnerSnapshot::kMaxResources,
		"transfer resources must fit the owner image");
	for (size_t i = 1; i < Image::Count; ++i) {
		const auto& span = image.spans[i];
		auto& r = output.resources[output.resourceCount++];
		r.ownerCpu = base + span.imageOffset;
		r.ownerGpu = gpu + span.imageOffset;
		r.byteSize = span.logicalBytes;
		r.mappingBytes = span.mappingBytes;
		r.gpuWrites = span.gpuWrites;
		r.kind = span.kind;
	}
	storage->frameCharge += sizeof(RenderQueueTransferCompletion);
	session->vmPinnedBytes += sizeof(RenderQueueTransferCompletion);
	sRenderVmPinnedBytes += sizeof(RenderQueueTransferCompletion);
	storage->transfer.SetTo(retained.Detach());
}


static status_t
RenderQueuePrepareCompute(RenderBufferSession* session, RenderQueueStorage* storage,
	uint64 lease, uint64 ticket, const IntelN100ClientVm::ClientRange& command,
	uint64 scratchHandle, uint64 scratch, bool& bound, uint32& operation)
{
	using Plan = IntelN100Gen12ComputePlan;
	const void* frozen = NULL;
	size_t bytes = 0;
	operation = INTEL_RENDER_DRAW_COMMAND_SNAPSHOT;
	if (!storage->arena->GetSnapshot(*session->vm, lease, ticket, command, &frozen, &bytes)
		|| bytes != command.requestedBytes || storage->drawArea >= B_OK
		|| storage->frameCharge || storage->transfer.IsSet())
		return B_BAD_DATA;
	const auto* words = static_cast<const uint32_t*>(frozen);
	operation = INTEL_RENDER_DRAW_PLAN;
	ObjectDeleter<Plan> plan(new(std::nothrow) Plan);
	if (!plan.IsSet())
		return B_NO_MEMORY;
	auto& image = *plan.Get();
	if (!image.Prepare(*session->vm, lease, words, bytes, scratch, command.handle, scratchHandle))
		return B_BAD_DATA;
	const size_t budget = sizeof(Plan) + sizeof(RenderQueueTransferCompletion)
		+ sizeof(RenderQueuePreflight) + IntelN100RenderQueueAuxiliaryLayout::MappingBytes();
	if (!IntelN100PinnedVmBudget::CanReserve(session->vmPinnedBytes,
			sRenderVmPinnedBytes, budget + image.imageMappingBytes, RenderBufferPhysicalBytes()))
		return B_NO_MEMORY;
	operation = INTEL_RENDER_DRAW_AUXILIARY_ALLOCATE;
	const status_t status = RenderQueueEnsureAuxiliaryLocked(storage);
	if (status != B_OK)
		return status;
	operation = INTEL_RENDER_DRAW_AUXILIARY_BIND;
	if (!RenderQueueBindAuxiliaryForLease(session, storage, lease))
		return B_BAD_DATA;
	operation = INTEL_RENDER_DRAW_IMAGE_BIND;
	bound = RenderQueueBindOwnerImageForLease(session, storage, lease, image,
		false, IntelN100Gen12OwnerSnapshot::kRenderTarget);
	if (storage->drawArea >= B_OK) {
		storage->frameCharge = image.imageMappingBytes;
		session->vmPinnedBytes += image.imageMappingBytes;
		sRenderVmPinnedBytes += image.imageMappingBytes;
	}
	if (!bound)
		return B_BAD_DATA;
	operation = INTEL_RENDER_DRAW_BUILD_IMAGE;
	if (!image.Build(words, static_cast<uint8*>(storage->drawAddress), storage->drawGpu,
			storage->drawMappingBytes))
		return B_BAD_DATA;
	operation = INTEL_RENDER_DRAW_VERIFY_MAPPING;
	if (!session->vm->KernelOwnedImageMatches(storage->drawAddress, storage->drawGpu,
			image.imageBytes, image.imageMappingBytes, storage->drawSegments, storage->drawSegmentCount))
		return B_BAD_DATA;
	ObjectDeleter<RenderQueueTransferCompletion> retained(
		new(std::nothrow) RenderQueueTransferCompletion);
	if (!retained.IsSet())
		return B_NO_MEMORY;
	if (!retained->PrepareCompute(*session->vm, lease, image.payload))
		return B_BAD_DATA;
	RenderQueueRetainImage(session, storage, lease, image, retained);
	return B_OK;
}


static status_t
RenderQueueFinishTransferImage(RenderBufferSession* session, RenderQueueStorage* storage,
	uint64 lease, uint64 ticket, const IntelN100ClientVm::ClientRange& selection,
	RenderQueuePreflight& proof, IntelN100Gen12RenderStreamAnalyzer::TransferRun& run,
	const RenderQueueTransferPayload& payload, const RenderQueueTransferState& state,
	const RenderQueueTransferPair* pairs, const IntelN100Gen12TransferImage& image)
{
	using Image = IntelN100Gen12TransferImage;
	auto& trace = proof.drawTrace;
	trace = {INTEL_RENDER_DRAW_COMMAND_SNAPSHOT, B_BAD_DATA, 0,
		INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, ticket};
	const void* frozen = NULL;
	size_t bytes = 0;
	if (!storage->drawBound || storage->transfer.IsSet()
		|| image.spanCount != Image::Count || image.imageMappingBytes != storage->drawMappingBytes
		|| !storage->arena->GetSnapshot(*session->vm, lease, ticket, selection, &frozen, &bytes)
		|| bytes != selection.requestedBytes || bytes != image.spans[Image::Command].logicalBytes)
		return B_BAD_DATA;

	trace.operation = INTEL_RENDER_DRAW_BUILD_IMAGE;
	trace.operand = bytes;
	auto* base = static_cast<uint8*>(storage->drawAddress);
	const uint64 gpu = storage->drawGpu;
	const auto& source = image.spans[Image::Source];
	const size_t payloadBytes = source.mappingBytes + image.spans[Image::Target].mappingBytes;
	if (!base || source.imageOffset >= storage->drawMappingBytes
		|| payloadBytes != storage->drawMappingBytes - source.imageOffset
		|| !payload.MatchesCapture(*session->vm, lease, base + source.imageOffset, payloadBytes))
		return B_BAD_DATA;

	ObjectDeleter<IntelN100Gen12TransferBatch> batch(new(std::nothrow) IntelN100Gen12TransferBatch);
	if (!batch.IsSet())
		return trace.status = B_NO_MEMORY;
	if (!batch->Build(image, state, frozen, bytes, base, gpu, run, proof.workspace))
		return B_BAD_DATA;

	trace.operation = INTEL_RENDER_DRAW_VERIFY_MAPPING;
	const auto* layout = payload.Captured();
	auto reject = [&](const char* phase) -> status_t {
		dprintf("intel_memory_owner: transfer verification failed phase=%s"
			" draws=%" B_PRIuSIZE " images=%" B_PRIuSIZE " targets=%" B_PRIuSIZE
			" mapping=%" B_PRIuSIZE " payload=%" B_PRIuSIZE "\n",
			phase, run.count, layout ? layout->ImageCount() : 0,
			layout ? layout->TargetCount() : 0, image.imageMappingBytes, payloadBytes);
		return B_BAD_DATA;
	};
	Image::VerifyFailure dataFailure;
	if (!image.VerifyData(payload, state, pairs, gpu, base, storage->drawMappingBytes,
			&dataFailure)) {
		dprintf("intel_memory_owner: transfer data rejected reason=%s draw_ordinal=%" B_PRIuSIZE "\n",
			dataFailure.reason, dataFailure.drawOrdinal);
		return reject("data");
	}
	if (!session->vm->KernelOwnedImageMatches(base, gpu, image.imageBytes,
			image.imageMappingBytes, storage->drawSegments, storage->drawSegmentCount))
		return reject("mapping");
	ObjectDeleter<RenderQueueTransferCompletion> retained(
		new(std::nothrow) RenderQueueTransferCompletion);
	if (!retained.IsSet())
		return trace.status = B_NO_MEMORY;
	RenderQueueTransferCompletion::PrepareFailure failure;
	if (!retained->PrepareCaptured(*session->vm, lease, payload,
			base + source.imageOffset, payloadBytes, &failure)) {
		dprintf("intel_memory_owner: transfer completion rejected reason=%s"
			" image_ordinal=%" B_PRIuSIZE " outputs_built=%" B_PRIuSIZE
			" output_limit=%" B_PRIuSIZE "\n",
			failure.reason ? failure.reason : "unspecified", failure.imageOrdinal,
			failure.outputsBuilt, RenderQueueTransferCompletion::kMaxOutputsValue);
		return reject("completion");
	}
	if (layout && layout->TargetCount() > IntelN100ClientVm::kMaxCompletionOutputs) {
		dprintf("intel_memory_owner: retained transfer draws=%" B_PRIuSIZE
			" targets=%" B_PRIuSIZE " outputs=%" B_PRIuSIZE "\n",
			run.count, layout->TargetCount(), retained->OutputCount());
	}

	// Record a single bounded linear RGBA upload from the frozen owner
	// payload. Neither this measurement nor its absence changes admission.
	if (layout && layout->ImageCount() == 1 && run.count > 0) {
		const auto* row = layout->ImageAt(0);
		const auto* read = row ? layout->SourceAt(row->sourceIndex) : NULL;
		const auto* write = row ? layout->TargetAt(row->targetIndex) : NULL;
		IntelN100Gen12TransferMip::Image shape;
		if (read && write && row->firstDraw == 0
			&& IntelN100Gen12TransferMip::DecodeBase(pairs[0].target, shape)
			&& row->lastLevel + 1 == shape.levels && row->targetBytes == shape.bytes
			&& row->sourceBytes == uint64(shape.width) * shape.height * 4
			&& row->sourceBytes <= 65536 && row->sourceStorageOffset <= payloadBytes
			&& row->sourceBytes <= payloadBytes - row->sourceStorageOffset
			&& row->sourceStorageOffset >= read->storageOffset) {
			auto& probe = retained->pixels;
			probe.image = shape;
			probe.sourceAllocation = read->size;
			probe.targetAllocation = write->owner.size;
			probe.sourceOffset = read->ownerPageOffset + (row->sourceStorageOffset - read->storageOffset);
			probe.targetOffset = write->owner.offset;
			probe.input = IntelN100TransferPixels::Linear(
				base + source.imageOffset + row->sourceStorageOffset, row->sourceBytes);
			dprintf("private RCS upload width=%u height=%u pitch=%u levels=%u"
				" src=%llu+%llu/%llu dst=%llu+%llu/%llu fnv64=%08x%08x\n",
				shape.width, shape.height, shape.pitch, shape.levels,
				(unsigned long long)probe.sourceOffset, (unsigned long long)row->sourceBytes,
				(unsigned long long)probe.sourceAllocation, (unsigned long long)probe.targetOffset,
				(unsigned long long)shape.bytes, (unsigned long long)probe.targetAllocation,
				uint32(probe.input >> 32), uint32(probe.input));
		}
	}

	RenderQueueRetainImage(session, storage, lease, image, retained);
	trace.status = B_OK;
	return B_OK;
}


#include "render/RenderQueueFramePreparation.inc"


// A single rectangle can also be a presentation copy. Only probe the
// transfer path for a linear source and a matching tiled destination.
// Transfer preflight independently validates both complete descriptors.
static bool
RenderQueueSingleUpload(RenderBufferSession* session, uint64 lease,
	const IntelN100Gen12RenderStreamAnalyzer::Analysis& draw)
{
	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
	using State = Analyzer::StateBaseAddressState;
	const auto& pixel = draw.drawState.renderStages.pixel;
	const auto& sba = draw.drawState.stateBaseAddress;
	if (!draw.IsFragmentOnlyDraw() || !draw.rectangleCopy.valid
		|| !pixel.bindingTablePointerKnown || pixel.bindingTableEntryCount != 2
		|| (pixel.bindingTablePointerOffset & 31) != 0
		|| (sba.knownBaseMask & State::kSurfaceStateBase) == 0)
		return false;

	RenderQueueTargetValidationContext context = {session, lease};
	const uint64 base = sba.values.surfaceState.address;
	const uint64 limit = UINT64_C(1) << 48;
	auto read = [&](uint32 offset, void* value, size_t bytes) {
		IntelN100Gen12RenderTargetValidator::OwnerRange range = {};
		return base < limit && offset < limit - base && bytes <= limit - base - offset
			&& RenderQueueCopyTargetState(&context, base + offset, bytes, value, range);
	};
	uint32 table[2], src, dst;
	if (!read(pixel.bindingTablePointerOffset, table, sizeof(table))
		|| ((table[0] | table[1]) & 63) != 0 || table[0] == table[1]
		|| !read(table[0], &dst, sizeof(dst)) || !read(table[1], &src, sizeof(src)))
		return false;
	return (src == 0x231d4000 && (dst == 0x231db000 || dst == 0x231d7000))
		|| (src == 0x220d4000 && dst == 0x220d7000);
}


// Preserve the original draw analysis if the transfer parse fails.
// A recognized transfer owns its preflight result, including failure.
static IntelN100Gen12RenderStreamAnalyzer::Result
RenderQueueClassifySnapshot(RenderBufferSession* session, RenderQueueStorage* storage,
	uint64 queueHandle, uint64 lease, uint64 ticket, const IntelN100ClientVm::ClientRange& commandRange,
	uint64 scratchAddress, RenderQueuePreflight* preflight, intel_render_queue_failure_info* _failureInfo,
	status_t& result, uint32& failureCode, bool& transferPrepared, bool& drawImageBound,
	bool& drawImageBuilt, bool& framePrepared, uint64 scratchHandle = 0,
	bool* _transferRecognized = NULL)
{
	const uint64 commandSize = commandRange.requestedBytes;
	IntelN100SubmissionArena::ChainEntry entry = {
		ticket, commandRange.requestedAddress, (size_t)commandSize
	};
	IntelN100Gen12RenderStreamAnalyzer::Analysis& analysis =
		preflight->analysis;
	IntelN100Gen12RenderStreamAnalyzer::Report analysisReport = {};
	failureCode = INTEL_RENDER_QUEUE_FAILURE_STREAM_ANALYSIS;
	const auto analyzed = RenderQueueAnalyzeDrawStream(*storage->arena, lease, entry,
		preflight->workspace, analysis, analysisReport, scratchAddress,
		preflight->staged);
	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
	bool transferRecognized = false;
	// A compute pipeline switch is a classification hint only. Reparse
	// the entire frozen submission, including the setup and completion tail.
	if (analyzed == Analyzer::UnsupportedPacket && analysisReport.packet == 0x69041312
		&& !analysisReport.depthRebind && !commandRange.offset && scratchAddress
		&& scratchHandle && scratchHandle != commandRange.handle) {
		if (_transferRecognized)
			*_transferRecognized = true;
		failureCode = INTEL_RENDER_QUEUE_FAILURE_DRAW_PREFLIGHT;
		uint32 operation = 0;
		result = RenderQueuePrepareCompute(session, storage, lease, ticket, commandRange,
			scratchHandle, scratchAddress, drawImageBound, operation);
		transferPrepared = drawImageBuilt = result == B_OK;
		if (!transferPrepared)
			RenderQueueSetFailureInfo(_failureInfo, queueHandle, failureCode, result,
				result, INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
				INTEL_RENDER_QUEUE_FAILURE_DETAIL_DRAW_PREFLIGHT, operation, 0);
		RenderQueueClearPreflightEvidence(storage);
		return analyzed;
	}
	// A depth rebind selects a full parse of the immutable frame. The
	// ordinary draw result is preserved so no draw branch can run twice.
	if (analyzed == Analyzer::UnsupportedPacket && analysisReport.depthRebind
		&& scratchAddress != 0) {
		using Frame = RenderQueueFramePreparation;
		failureCode = INTEL_RENDER_QUEUE_FAILURE_DRAW_PREFLIGHT;
		uint32 operation = INTEL_RENDER_DRAW_AUXILIARY_ALLOCATE;
		result = RenderQueueEnsureAuxiliaryLocked(storage);
		if (result == B_OK) {
			operation = INTEL_RENDER_DRAW_AUXILIARY_BIND;
			if (!RenderQueueBindAuxiliaryForLease(session, storage, lease))
				result = B_BAD_DATA;
		}
		if (result != B_OK) {
			RenderQueueSetFailureInfo(_failureInfo, queueHandle, failureCode, result,
				result, INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
				INTEL_RENDER_QUEUE_FAILURE_DETAIL_DRAW_PREFLIGHT, operation, 0);
		} else {
			const auto prepared = Frame::Prepare(*session, *storage, lease, ticket,
				commandRange, scratchAddress);
			framePrepared = prepared == Frame::Prepared;
			transferPrepared = framePrepared;
			drawImageBuilt = framePrepared;
			drawImageBound = framePrepared || prepared == Frame::ReleasePending;
			if (!framePrepared) {
				result = prepared == Frame::AllocationFailed || prepared == Frame::BudgetExceeded
					? B_NO_MEMORY : B_BAD_DATA;
				RenderQueueSetFailureInfo(_failureInfo, queueHandle, failureCode, result,
					prepared, INTEL_RENDER_QUEUE_FAILURE_RESULT_ENUM,
					INTEL_RENDER_QUEUE_FAILURE_DETAIL_DRAW_PREFLIGHT,
					INTEL_RENDER_DRAW_BUILD_IMAGE, analysisReport.dwordOffset);
			}
		}
		RenderQueueClearPreflightEvidence(storage);
		return analyzed;
	}
	const bool singleUpload = analyzed == Analyzer::Success && preflight->staged.count == 0
		&& commandRange.offset == 0 && scratchHandle != 0 && scratchHandle != commandRange.handle
		&& scratchAddress != 0 && RenderQueueSingleUpload(session, lease, analysis);
	if (singleUpload || (analyzed != Analyzer::Success && !analysisReport.depthRebind
		&& scratchAddress != 0 && (commandSize > INTEL_RENDER_MAX_COMMAND_SIZE
			|| RenderQueueShortTransferCandidate(analysisReport, commandRange,
				scratchHandle, scratchAddress)))) {
		struct Transfers {
			Analyzer::Analysis parsedDraw;
			Analyzer::Transfer* entries = NULL;
			~Transfers() { delete[] entries; }
			RenderQueueTransferRanges ranges;
			RenderQueueTransferPayload payload;
			RenderQueueTransferState state;
			RenderQueueTransferPair pairs[Analyzer::kMaxTransfers];
			IntelN100Gen12TransferImage image = {};
		};
		static_assert(Analyzer::kMaxTransfers == IntelN100Gen12TransferDescriptors::kMaxDraws,
			"one table slot per transfer required");
		// A linear transfer consumes fetch sync, primitive, flush and
		// invalidate (6 + 7 + 6 + 6 dwords). Round up so the parser can
		// still diagnose a truncated final operation.
		const size_t possible = 1 + (commandSize - 1) / (25 * sizeof(uint32));
		const size_t capacity = possible < Analyzer::kMaxTransfers
			? possible : Analyzer::kMaxTransfers;
		const size_t peak = sizeof(Transfers) + capacity * sizeof(Analyzer::Transfer)
			+ sizeof(*preflight) + RenderQueueTransferState::kCodeLimit
			+ sizeof(IntelN100Gen12TransferBatch) + sizeof(RenderQueueTransferCompletion)
			+ IntelN100RenderQueueAuxiliaryLayout::MappingBytes();
		auto fits = [&](size_t imageBytes) {
			return imageBytes <= SIZE_MAX - peak
				&& IntelN100PinnedVmBudget::CanReserve(session->vmPinnedBytes,
					sRenderVmPinnedBytes, peak + imageBytes, RenderBufferPhysicalBytes());
		};
		ObjectDeleter<Transfers> records(capacity && fits(0)
			? new(std::nothrow) Transfers : NULL);
		if (records.IsSet())
			records.Get()->entries = new(std::nothrow) Analyzer::Transfer[capacity];
		if (!records.IsSet() || !records.Get()->entries) {
			if (_transferRecognized)
				*_transferRecognized = true;
			failureCode = INTEL_RENDER_QUEUE_FAILURE_DRAW_PREFLIGHT;
			result = B_NO_MEMORY;
			RenderQueueSetFailureInfo(_failureInfo, queueHandle, failureCode, result,
				result, INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
				INTEL_RENDER_QUEUE_FAILURE_DETAIL_DRAW_PREFLIGHT,
				INTEL_RENDER_DRAW_PLAN, peak);
			RenderQueueClearPreflightEvidence(storage);
			return analyzed;
		}
		{
			Analyzer::TransferRun run = {records.Get()->entries, capacity, 0, {}};
			Analyzer::Report report = {};
			const auto parsed = storage->arena->AnalyzeRenderStream(lease,
				&entry, 1, preflight->workspace, records.Get()->parsedDraw, &report,
				Analyzer::RenderStageState::kBtpAlignment32Byte,
				scratchAddress, NULL, false, false, 0,
				false, false, false, &run);
			if (parsed == Analyzer::Success) {
				transferRecognized = true;
				if (_transferRecognized != NULL)
					*_transferRecognized = true;
				failureCode = INTEL_RENDER_QUEUE_FAILURE_DRAW_PREFLIGHT;
				size_t checked = 0;
				result = RenderQueueCheckTransferResources(session, storage,
					lease, *preflight, run, checked, records.Get()->ranges,
					records.Get()->payload, records.Get()->state,
					records.Get()->pairs, commandSize, records.Get()->image);
				const size_t bytes = records.Get()->image.imageMappingBytes;
				if (result == B_OK && !fits(bytes)) {
					result = B_NO_MEMORY;
					preflight->drawTrace = {INTEL_RENDER_DRAW_PLAN, result, result,
						INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS, bytes};
				}
				if (result == B_OK) {
					auto& data = *records.Get();
					result = RenderQueueBuildTransferData(session, storage,
						lease, data.ranges, data.payload, data.state, data.pairs,
						data.image, drawImageBound, preflight->drawTrace);
				}
				if (result == B_OK) {
					auto& data = *records.Get();
					result = RenderQueueFinishTransferImage(session, storage,
						lease, ticket, commandRange, *preflight, run,
						data.payload, data.state, data.pairs, data.image);
					transferPrepared = result == B_OK;
					drawImageBuilt = transferPrepared;
				}
				const auto& trace = preflight->drawTrace;
				dprintf("intel_memory_owner: transfer preflight queue=%" B_PRIu64
					" count=%" B_PRIuSIZE " checked=%" B_PRIuSIZE "\n",
					queueHandle, run.count, checked);
				analysis = {};
				analysis.drawCount = run.count;
				analysis.packetCount = report.packetCount;
				if (!transferPrepared) {
					RenderQueueLogDrawPreflightFailure(queueHandle, commandSize,
						analysis, trace);
					RenderQueueSetFailureInfo(_failureInfo, queueHandle, failureCode,
						result, trace.reason, trace.kind,
						INTEL_RENDER_QUEUE_FAILURE_DETAIL_DRAW_PREFLIGHT,
						trace.operation, trace.operand);
				}
				RenderQueueClearPreflightEvidence(storage);
			}
		}
	}
	if (!transferRecognized && analyzed != Analyzer::Success) {
		const uint64 reportDetails =
			(uint64(analysisReport.packet) << 32)
			| uint32(analysisReport.dwordOffset);
		RenderQueueSetFailureInfo(_failureInfo, queueHandle, failureCode,
			result, analyzed, INTEL_RENDER_QUEUE_FAILURE_RESULT_ENUM,
			INTEL_RENDER_QUEUE_FAILURE_DETAIL_ANALYZER_REPORT,
			reportDetails, analysisReport.gpuAddress);
	}
	return analyzed;
}


static status_t
RenderPrivateQueueSubmit(uint64 id, uint64 queueHandle,
	uint64 commandBufferHandle, uint64 commandOffset, uint64 commandSize,
	uint64 scratchBufferHandle, uint64 scratchOffset, uint64* _sequence, uint32* _failureStage,
	intel_render_queue_failure_info* _failureInfo)
{
	if (_failureStage != NULL)
		*_failureStage = INTEL_RENDER_QUEUE_FAILURE_NONE;
	if (_failureInfo != NULL) {
		*_failureInfo = {};
		_failureInfo->struct_size = sizeof(*_failureInfo);
		_failureInfo->abi_version = INTEL_RENDER_ABI_VERSION_1;
		_failureInfo->queue_handle = queueHandle;
	}
	if (_sequence == NULL || queueHandle == 0 || commandBufferHandle == 0
		|| commandSize == 0 || commandSize > INTEL_RENDER_MAX_LINEAR_PRIMARY_SIZE
		|| (commandSize > INTEL_RENDER_MAX_COMMAND_SIZE
			&& (scratchBufferHandle == 0 || scratchBufferHandle == commandBufferHandle
				|| commandOffset != 0))
		|| commandOffset > UINT64_MAX - commandSize
		|| (commandOffset & 7) != 0 || (commandSize & 3) != 0
		|| (scratchOffset & 7) != 0
		|| (scratchBufferHandle == 0 && scratchOffset != 0)
		|| _failureStage == NULL || _failureInfo == NULL) {
		if (_failureStage != NULL)
			*_failureStage = INTEL_RENDER_QUEUE_FAILURE_ARGUMENTS;
		RenderQueueSetFailureInfo(_failureInfo, queueHandle,
			INTEL_RENDER_QUEUE_FAILURE_ARGUMENTS, B_BAD_VALUE, B_BAD_VALUE,
			INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
			INTEL_RENDER_QUEUE_FAILURE_DETAIL_COMMAND_RANGE,
			commandOffset, commandSize);
		return B_BAD_VALUE;
	}
	*_sequence = 0;
	*_failureStage = INTEL_RENDER_QUEUE_FAILURE_PREFLIGHT;
	team_id owner = -1;
	status_t status = RenderBufferCurrentTeam(owner);
	if (status != B_OK) {
		*_failureStage = INTEL_RENDER_QUEUE_FAILURE_CURRENT_TEAM;
		RenderQueueSetFailureInfo(_failureInfo, queueHandle,
			INTEL_RENDER_QUEUE_FAILURE_CURRENT_TEAM, status, status,
			INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
			INTEL_RENDER_QUEUE_FAILURE_DETAIL_QUEUE_TRANSACTION, id, owner);
		return status;
	}
	status = NativeDmaAdmit();
	if (status != B_OK) {
		*_failureStage = INTEL_RENDER_QUEUE_FAILURE_DMA_ADMISSION;
		RenderQueueSetFailureInfo(_failureInfo, queueHandle,
			INTEL_RENDER_QUEUE_FAILURE_DMA_ADMISSION, status, status,
			INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
			INTEL_RENDER_QUEUE_FAILURE_DETAIL_QUEUE_TRANSACTION, id, owner);
		return status;
	}
	if (!NativeDmaStillDirect()) {
		*_failureStage = INTEL_RENDER_QUEUE_FAILURE_NON_DIRECT_DMA;
		RenderQueueSetFailureInfo(_failureInfo, queueHandle,
			INTEL_RENDER_QUEUE_FAILURE_NON_DIRECT_DMA, B_NOT_ALLOWED,
			B_NOT_ALLOWED, INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
			INTEL_RENDER_QUEUE_FAILURE_DETAIL_QUEUE_TRANSACTION, id, owner);
		return B_NOT_ALLOWED;
	}

	mutex_lock(&sBufferLock);
	RenderBufferSession* session;
	status = ValidateRenderBufferSessionLocked(id, owner, session);
	if (status != B_OK) {
		*_failureStage = INTEL_RENDER_QUEUE_FAILURE_SESSION_VALIDATION;
		RenderQueueSetFailureInfo(_failureInfo, queueHandle,
			INTEL_RENDER_QUEUE_FAILURE_SESSION_VALIDATION, status, status,
			INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
			INTEL_RENDER_QUEUE_FAILURE_DETAIL_QUEUE_TRANSACTION, id, owner);
		mutex_unlock(&sBufferLock);
		return status;
	}
	RenderQueueStorage* storage = session->queues;
	RenderQueueClearPreflightEvidence(storage);
	IntelN100RenderQueue* queue = storage != NULL && !storage->closing
		? storage->handles.Find(queueHandle) : NULL;
	if (queue == NULL) {
		*_failureStage = INTEL_RENDER_QUEUE_FAILURE_QUEUE_LOOKUP;
		RenderQueueSetFailureInfo(_failureInfo, queueHandle,
			INTEL_RENDER_QUEUE_FAILURE_QUEUE_LOOKUP, B_BAD_VALUE, B_BAD_VALUE,
			INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
			INTEL_RENDER_QUEUE_FAILURE_DETAIL_QUEUE_TRANSACTION, id,
			queueHandle);
		mutex_unlock(&sBufferLock);
		return B_BAD_VALUE;
	}
	if (!queue->CanBeginSubmission()) {
		*_failureStage = INTEL_RENDER_QUEUE_FAILURE_QUEUE_BUSY;
		RenderQueueSetFailureInfo(_failureInfo, queueHandle,
			INTEL_RENDER_QUEUE_FAILURE_QUEUE_BUSY, B_BUSY, B_BUSY,
			INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
			INTEL_RENDER_QUEUE_FAILURE_DETAIL_QUEUE_TRANSACTION, id,
			queueHandle);
		mutex_unlock(&sBufferLock);
		return B_BUSY;
	}
	// Consume the association exactly once, even on a failed preflight.
	const bool followsFrame = storage->observedFrameQueue == queueHandle;
	storage->observedFrameQueue = 0;
	RenderBufferObject* object = FindRenderBufferObjectLocked(session,
		commandBufferHandle);
	if (object == NULL || commandOffset > object->logicalSize
		|| commandSize > object->logicalSize - commandOffset) {
		*_failureStage = INTEL_RENDER_QUEUE_FAILURE_COMMAND_BUFFER;
		RenderQueueSetFailureInfo(_failureInfo, queueHandle,
			INTEL_RENDER_QUEUE_FAILURE_COMMAND_BUFFER, B_BAD_VALUE, B_BAD_VALUE,
			INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
			INTEL_RENDER_QUEUE_FAILURE_DETAIL_COMMAND_RANGE, commandOffset,
			commandSize);
		mutex_unlock(&sBufferLock);
		return B_BAD_VALUE;
	}
	if (session->vm == NULL || !session->vm->HasBinding(commandBufferHandle)) {
		*_failureStage = INTEL_RENDER_QUEUE_FAILURE_COMMAND_BINDING;
		RenderQueueSetFailureInfo(_failureInfo, queueHandle,
			INTEL_RENDER_QUEUE_FAILURE_COMMAND_BINDING, B_DEV_NOT_READY,
			B_DEV_NOT_READY, INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
			INTEL_RENDER_QUEUE_FAILURE_DETAIL_COMMAND_RANGE,
			commandBufferHandle, commandSize);
		mutex_unlock(&sBufferLock);
		return B_DEV_NOT_READY;
	}
	// The buffer lock serializes this queue through Begin and release.
	RenderQueueServiceTiming timing = {};
	const bool sampleService = RenderQueueServiceTiming::ShouldSample(
		queue->LastSubmitted() + 1);
	if (sampleService) {
		timing.prepareTimeUs = (uint64)system_time();
		timing.prepareCpu = smp_get_current_cpu();
	}
	if (!NativeRenderPreparePrivateQueueBacking()) {
		*_failureStage = INTEL_RENDER_QUEUE_FAILURE_BACKING_PREPARATION;
		RenderQueueSetFailureInfo(_failureInfo, queueHandle,
			INTEL_RENDER_QUEUE_FAILURE_BACKING_PREPARATION, B_DEV_NOT_READY,
			B_DEV_NOT_READY, INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
			INTEL_RENDER_QUEUE_FAILURE_DETAIL_QUEUE_TRANSACTION, id,
			queueHandle);
		mutex_unlock(&sBufferLock);
		return B_DEV_NOT_READY;
	}
	status = RenderQueueEnsureArenaLocked(session, storage, (size_t)commandSize);
	if (status != B_OK) {
		*_failureStage = INTEL_RENDER_QUEUE_FAILURE_ARENA_PREPARATION;
		RenderQueueSetFailureInfo(_failureInfo, queueHandle,
			INTEL_RENDER_QUEUE_FAILURE_ARENA_PREPARATION, status, status,
			INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
			INTEL_RENDER_QUEUE_FAILURE_DETAIL_QUEUE_TRANSACTION, id,
			commandSize);
		mutex_unlock(&sBufferLock);
		return status;
	}

	ObjectDeleter<RenderQueuePreflight> preflight(
		new(std::nothrow) RenderQueuePreflight());
	if (!preflight.IsSet()) {
		*_failureStage = INTEL_RENDER_QUEUE_FAILURE_PREFLIGHT_ALLOCATION;
		RenderQueueSetFailureInfo(_failureInfo, queueHandle,
			INTEL_RENDER_QUEUE_FAILURE_PREFLIGHT_ALLOCATION, B_NO_MEMORY,
			B_NO_MEMORY, INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
			INTEL_RENDER_QUEUE_FAILURE_DETAIL_QUEUE_TRANSACTION,
			sizeof(RenderQueuePreflight), commandSize);
		mutex_unlock(&sBufferLock);
		return B_NO_MEMORY;
	}
	uint64 root = 0;
	uint64 lease = 0;
	if (!session->vm->AcquireRoot(root, lease)) {
		*_failureStage = INTEL_RENDER_QUEUE_FAILURE_ROOT_LEASE;
		RenderQueueSetFailureInfo(_failureInfo, queueHandle,
			INTEL_RENDER_QUEUE_FAILURE_ROOT_LEASE, B_BUSY, B_BUSY,
			INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
			INTEL_RENDER_QUEUE_FAILURE_DETAIL_QUEUE_TRANSACTION, id,
			commandBufferHandle);
		mutex_unlock(&sBufferLock);
		return B_BUSY;
	}
	IntelN100ClientVm::ClientRange scratchRange = {};
	bool scratchResolved = scratchBufferHandle == 0;
	if (!scratchResolved) {
		const RenderBufferObject* scratch =
			FindRenderBufferObjectLocked(session, scratchBufferHandle);
		scratchResolved = scratch != NULL && scratchOffset <= scratch->logicalSize
			&& sizeof(uint64) <= scratch->logicalSize - scratchOffset
			&& session->vm->ResolveClientBufferRangeForSnapshot(lease,
				scratchBufferHandle, scratchOffset, sizeof(uint64), true,
				scratchRange)
			&& scratchRange.requestedAddress != 0;
	}
	IntelN100ClientVm::ClientRange commandRange = {};
	const bool resolved = session->vm->ResolveClientBufferRangeForSnapshot(
		lease, commandBufferHandle, commandOffset, (size_t)commandSize, false,
		commandRange);
	status_t result = B_BAD_DATA;
	const char* failureStage = "preflight";
	uint32 failureCode = INTEL_RENDER_QUEUE_FAILURE_RANGE_RESOLUTION;
	uint64 ticket = 0;
	bool drawImageBuilt = false;
	bool transferPrepared = false;
	bool framePrepared = false;
	bool releasedBeforeStore = false;
	bool drawImageBound = false;
	bool setupOnlySubmission = false;
	bool ticketAcquired = false;
	IntelN100Gen12CompletionOutputs completionOutputs = {};
	uint64 completionTargetGpu = 0;
	size_t completionTargetBytes = 0;
	void* completionTargetCpu = NULL;
	bool completionPrepared = false;
	if (!resolved) {
		RenderQueueSetFailureInfo(_failureInfo, queueHandle, failureCode,
			result, 0, INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN,
			INTEL_RENDER_QUEUE_FAILURE_DETAIL_COMMAND_RANGE,
			commandRange.requestedAddress, commandSize);
	}
	if (resolved && !scratchResolved) {
		RenderQueueSetFailureInfo(_failureInfo, queueHandle, failureCode,
			result, 0, INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN,
			INTEL_RENDER_QUEUE_FAILURE_DETAIL_COMMAND_RANGE,
			scratchBufferHandle, scratchOffset);
	}
	if (resolved && scratchResolved) {
		failureCode = INTEL_RENDER_QUEUE_FAILURE_ARENA_TICKET;
		ticketAcquired = storage->arena->Acquire(ticket);
		if (!ticketAcquired) {
			RenderQueueSetFailureInfo(_failureInfo, queueHandle, failureCode,
				result, 0, INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN,
				INTEL_RENDER_QUEUE_FAILURE_DETAIL_ARENA_TICKET,
				commandRange.requestedAddress, commandSize);
		}
	}
	if (resolved && ticketAcquired) {
		failureCode = INTEL_RENDER_QUEUE_FAILURE_COMMAND_SNAPSHOT;
		const bool commandSnapshotted = storage->arena->Snapshot(ticket, lease,
			commandRange.requestedAddress, (size_t)commandSize);
		if (!commandSnapshotted) {
			RenderQueueSetFailureInfo(_failureInfo, queueHandle, failureCode,
				result, 0, INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN,
				INTEL_RENDER_QUEUE_FAILURE_DETAIL_COMMAND_RANGE,
				commandRange.requestedAddress, commandSize);
		}
		if (commandSnapshotted) {
			auto& analysis = preflight->analysis;
			bool transferRecognized = false;
			const auto analyzed = RenderQueueClassifySnapshot(session, storage, queueHandle,
				lease, ticket, commandRange, scratchRange.requestedAddress, preflight.Get(),
				_failureInfo, result, failureCode, transferPrepared, drawImageBound, drawImageBuilt,
				framePrepared, scratchRange.handle, &transferRecognized);
			const bool ordinaryDraw = !transferRecognized
				&& analyzed == IntelN100Gen12RenderStreamAnalyzer::Success;
			if (ordinaryDraw)
				failureCode = INTEL_RENDER_QUEUE_FAILURE_STREAM_CLASSIFICATION;
			if (ordinaryDraw
				&& preflight->staged.count != 0) {
				failureCode = INTEL_RENDER_QUEUE_FAILURE_DRAW_PREFLIGHT;
				drawImageBuilt = RenderQueuePrepareStagedImage(session, storage,
					lease, ticket, commandRange, *preflight.Get(), drawImageBound);
				if (drawImageBuilt) {
					result = B_NOT_SUPPORTED;
				} else {
					const auto& trace = preflight->drawTrace;
					result = trace.status;
					RenderQueueSetFailureInfo(_failureInfo, queueHandle, failureCode,
						trace.status, trace.reason, trace.kind,
						INTEL_RENDER_QUEUE_FAILURE_DETAIL_DRAW_PREFLIGHT,
						trace.operation, trace.operand);
					RenderQueueLogDrawPreflightFailure(queueHandle, commandSize,
						analysis, trace);
				}
			} else if (ordinaryDraw
				&& analysis.setupOnly) {
				using Snapshot = IntelN100Gen12OwnerSnapshot;
				Snapshot::SetupPlan plan = {};
				failureCode = INTEL_RENDER_QUEUE_FAILURE_SETUP_PLAN;
				const Snapshot::Result planned = Snapshot::PlanSetup(
					commandRange.requestedAddress, (size_t)commandSize, 1,
					analysis, plan);
				if (planned != Snapshot::kSuccess) {
					RenderQueueSetFailureInfo(_failureInfo, queueHandle,
						failureCode, result, planned,
						INTEL_RENDER_QUEUE_FAILURE_RESULT_ENUM,
						INTEL_RENDER_QUEUE_FAILURE_DETAIL_SETUP_PLAN,
						commandRange.requestedAddress, commandSize);
				}
				if (planned == Snapshot::kSuccess) {
					failureCode = INTEL_RENDER_QUEUE_FAILURE_SETUP_AUXILIARY;
					const status_t auxiliaryStatus =
						RenderQueueEnsureAuxiliaryLocked(storage);
					if (auxiliaryStatus != B_OK) {
						RenderQueueSetFailureInfo(_failureInfo, queueHandle,
							failureCode, auxiliaryStatus, auxiliaryStatus,
							INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
							INTEL_RENDER_QUEUE_FAILURE_DETAIL_AUXILIARY_LAYOUT,
							IntelN100RenderQueueAuxiliaryLayout::MappingBytes(),
							uint32(storage->auxiliaryArea));
					}
					if (auxiliaryStatus == B_OK) {
						failureCode =
							INTEL_RENDER_QUEUE_FAILURE_SETUP_AUXILIARY_BIND;
						IntelN100ClientVm::OwnerImageBindResult auxiliaryBindResult
							= IntelN100ClientVm::OwnerImageBindInvalid;
						const bool auxiliaryBound =
							RenderQueueBindAuxiliaryForLease(session, storage,
								lease, &auxiliaryBindResult);
						if (!auxiliaryBound) {
							RenderQueueSetFailureInfo(_failureInfo, queueHandle,
								failureCode, result, auxiliaryBindResult,
								INTEL_RENDER_QUEUE_FAILURE_RESULT_ENUM,
								INTEL_RENDER_QUEUE_FAILURE_DETAIL_AUXILIARY_LAYOUT,
								IntelN100RenderQueueAuxiliaryLayout::LogicalBytes(),
								IntelN100RenderQueueAuxiliaryLayout::MappingBytes());
						}
						if (auxiliaryBound) {
							failureCode =
								INTEL_RENDER_QUEUE_FAILURE_SETUP_IMAGE_BIND;
							status_t imageBindStatus = B_OK;
							int32 imageBindResult = 0;
							uint32 imageBindResultKind =
								INTEL_RENDER_QUEUE_FAILURE_RESULT_NONE;
							status_t imageBindCleanupStatus = B_OK;
							drawImageBound = RenderQueueBindSetupImageForLease(
								session, storage, lease, plan, &imageBindStatus,
								&imageBindResult, &imageBindResultKind,
								&imageBindCleanupStatus);
							if (!drawImageBound) {
								RenderQueueSetFailureInfo(_failureInfo, queueHandle,
									failureCode, imageBindStatus,
									imageBindResult, imageBindResultKind,
									INTEL_RENDER_QUEUE_FAILURE_DETAIL_OWNER_IMAGE,
									plan.commandBytes, plan.imageMappingBytes);
								if (imageBindCleanupStatus != B_OK) {
									RenderQueueRecordCleanupFailure(_failureInfo,
										queueHandle, failureCode,
										imageBindCleanupStatus);
								}
							}
							if (drawImageBound) {
								const void* staged = NULL;
								size_t stagedBytes = 0;
								Snapshot::OwnerImage& ownerImage = preflight->image;
								RenderQueueSetupSnapshotContext snapshotContext = {
									session, lease, storage, preflight.Get()};
								failureCode =
									INTEL_RENDER_QUEUE_FAILURE_SETUP_SNAPSHOT;
								const bool snapshotAvailable =
									storage->arena->GetSnapshot(*session->vm, lease, ticket,
										commandRange, &staged, &stagedBytes);
								if (!snapshotAvailable) {
									RenderQueueSetFailureInfo(_failureInfo,
										queueHandle, failureCode, result, 0,
										INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN,
										INTEL_RENDER_QUEUE_FAILURE_DETAIL_ARENA_TICKET,
										ticket, commandSize);
								}
								if (snapshotAvailable) {
									failureCode =
										INTEL_RENDER_QUEUE_FAILURE_SETUP_SNAPSHOT_SIZE;
									if (stagedBytes != commandSize) {
										RenderQueueSetFailureInfo(_failureInfo,
											queueHandle, failureCode, result, 0,
											INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN,
											INTEL_RENDER_QUEUE_FAILURE_DETAIL_SNAPSHOT_SIZE,
											stagedBytes, commandSize);
									}
									if (stagedBytes == commandSize) {
										failureCode =
											INTEL_RENDER_QUEUE_FAILURE_SETUP_IMAGE_BUILD;
										const Snapshot::Result buildResult =
											Snapshot::BuildSetup((const uint32*)staged,
											(size_t)commandSize,
											commandRange.requestedAddress, 1, plan,
											analysis, lease, storage->drawGpu,
											storage->drawAddress,
											storage->drawMappingBytes,
											RenderQueueCopySetupRange,
											RenderQueueRevalidateSetupImage,
											&snapshotContext, ownerImage);
										if (buildResult != Snapshot::kSuccess) {
											RenderQueueSetFailureInfo(_failureInfo,
												queueHandle, failureCode, result,
												buildResult,
												INTEL_RENDER_QUEUE_FAILURE_RESULT_ENUM,
												INTEL_RENDER_QUEUE_FAILURE_DETAIL_OWNER_IMAGE,
												commandRange.requestedAddress,
												commandSize);
										}
										if (buildResult == Snapshot::kSuccess) {
											failureCode =
												INTEL_RENDER_QUEUE_FAILURE_SETUP_IMAGE_VALIDATE;
											const bool imageMatches =
												session->vm->KernelOwnedImageMatches(
												storage->drawAddress, storage->drawGpu,
												storage->drawBytes,
												storage->drawMappingBytes,
												storage->drawSegments,
												storage->drawSegmentCount);
											if (!imageMatches) {
												RenderQueueSetFailureInfo(_failureInfo,
													queueHandle, failureCode, result,
													0,
													INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN,
													INTEL_RENDER_QUEUE_FAILURE_DETAIL_OWNER_IMAGE,
													storage->drawGpu,
													storage->drawMappingBytes);
											}
											if (imageMatches) {
												storage->drawImage = ownerImage;
												drawImageBuilt = true;
												setupOnlySubmission = true;
												result = B_NOT_SUPPORTED;
											}
										}
									}
								}
							}
						}
					}
				}
			} else if (ordinaryDraw
				&& analysis.IsSingleTypedDraw()) {
				failureCode = INTEL_RENDER_QUEUE_FAILURE_DRAW_PREFLIGHT;
				RenderQueueDrawPreflightTrace& trace = preflight->drawTrace;
				drawImageBuilt = RenderQueuePrepareSingleDraw(session, storage,
					lease, ticket, commandRange, commandSize, preflight.Get(), drawImageBound);
				if (drawImageBuilt)
					result = B_NOT_SUPPORTED;
				if (!drawImageBuilt) {
					result = trace.status;
					RenderQueueSetFailureInfo(_failureInfo, queueHandle, failureCode,
						trace.status, trace.reason, trace.kind,
						INTEL_RENDER_QUEUE_FAILURE_DETAIL_DRAW_PREFLIGHT,
						trace.operation, trace.operand);
					RenderQueueLogDrawPreflightFailure(queueHandle, commandSize,
						analysis, trace);
				}
			}
			if (ordinaryDraw
				&& preflight->staged.count == 0
				&& !analysis.setupOnly
				&& !analysis.IsSingleTypedDraw()) {
				RenderQueueSetFailureInfo(_failureInfo, queueHandle,
					INTEL_RENDER_QUEUE_FAILURE_STREAM_CLASSIFICATION, result, 0,
					INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN,
					INTEL_RENDER_QUEUE_FAILURE_DETAIL_STREAM_CLASSIFICATION,
					analysis.drawCount, analysis.packetCount);
			}
		}
	}
	completionPrepared = drawImageBuilt && (setupOnlySubmission || transferPrepared);
	if (drawImageBuilt && !setupOnlySubmission && !transferPrepared) {
		completionPrepared = RenderQueueCaptureCompletionOutputs(session, storage,
			lease, *preflight.Get(), completionOutputs, completionTargetGpu,
			completionTargetBytes, completionTargetCpu);
		if (!completionPrepared) {
			result = B_BAD_DATA;
			RenderQueueRecordOwnerImageFailure(_failureInfo, queueHandle,
				INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_COMPLETION_OUTPUTS, result, 0,
				INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN,
				storage->drawImage.resourceCount);
		}
	}
	// Queue construction outlives the temporary planner. Preserve this
	// property only for a completed and verified owner image.
	RenderQueueStartup startup = {};
	if (completionPrepared && !setupOnlySubmission) {
		if (!transferPrepared)
			startup = {preflight->stagedPlan.depth != 0, preflight->UsesPushConstants()};
		else if (!storage->transfer.IsSet()
			|| !RenderQueueStartup::SelectRetained(*storage->transfer.Get(), framePrepared, startup)) {
			completionPrepared = false;
			result = B_BAD_DATA;
			RenderQueueRecordOwnerImageFailure(_failureInfo, queueHandle,
				INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_COMPLETION_OUTPUTS, result, 0,
				INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, storage->drawImage.resourceCount);
		}
	}
	preflight.Unset();
	if (drawImageBuilt) {
		failureStage = "owner_image_built";
		failureCode = INTEL_RENDER_QUEUE_FAILURE_OWNER_IMAGE;
	}
	if (drawImageBuilt && completionPrepared && !storage->ownerFaulted) {
		NativeRenderQueueBacking backing = {};
		NativeRenderQueueBackingFailure backingFailure = {};
		result = NativeRenderEnsureQueueBacking(backing, backingFailure);
		if (result != B_OK) {
			RenderQueueRecordOwnerImageFailure(_failureInfo, queueHandle,
				backingFailure.operation, backingFailure.status,
				backingFailure.result, backingFailure.resultKind,
				backingFailure.detail);
		} else if (sRenderBufferNextHandle == 0) {
			result = B_NOT_SUPPORTED;
			RenderQueueRecordOwnerImageFailure(_failureInfo, queueHandle,
				INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_RENDER_BUFFER_HANDLE, result,
				0, INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN,
				sRenderBufferNextHandle);
		} else if (!queue->CanBeginSubmission()) {
			result = B_BUSY;
			RenderQueueRecordOwnerImageFailure(_failureInfo, queueHandle,
				INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_QUEUE_NOT_READY, result, 0,
				INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, queueHandle);
		} else if (sRenderQueueNextHandle == 0) {
			result = B_NOT_SUPPORTED;
			RenderQueueRecordOwnerImageFailure(_failureInfo, queueHandle,
				INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_QUEUE_HANDLE, result, 0,
				INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN,
				sRenderQueueNextHandle);
		} else if (sRenderQueueSubmissionSequence == UINT32_MAX) {
			result = B_NOT_SUPPORTED;
			RenderQueueRecordOwnerImageFailure(_failureInfo, queueHandle,
				INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_SUBMISSION_SEQUENCE, result, 0,
				INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN,
				sRenderQueueSubmissionSequence);
		} else {
			uint64 queueSequence = 0;
			uint32 imageSequence = 0;
			uint32 clientTag = 0;
			uint32 retireTag = 0;
			uint32 nonce = 0;
			uint32 expectedBootstrapAwayTag = 0;
			uint32 bootstrapSequence = 0;
			bool coldBootstrap = false;
			imageSequence = sRenderQueueSubmissionSequence++;
			if (imageSequence == 0)
				imageSequence = 1;
			clientTag = 1 + (imageSequence - 1) % 0x7fe;
			uint32 priorTag = sRenderQueuePriorActiveTag;
			if (priorTag == 0) {
				NativeRenderQueueBootstrapFailure bootstrapFailure = {};
				if (!NativeRenderPrivateQueueBootstrapState(coldBootstrap,
						expectedBootstrapAwayTag, bootstrapSequence, bootstrapFailure)) {
					imageSequence = 0;
					result = bootstrapFailure.status;
					RenderQueueRecordOwnerImageFailure(_failureInfo,
						queueHandle, bootstrapFailure.operation,
						bootstrapFailure.status, bootstrapFailure.result,
						bootstrapFailure.resultKind, bootstrapFailure.detail);
				}
			}
			if (imageSequence != 0) {
				const uint32 priorTagInput = priorTag;
				const uint32 expectedAwayTagInput = expectedBootstrapAwayTag;
				uint32 initialAwayTag = priorTag;
				if (!NativeGpu::RcsQueueBank::InitialAwayTag(priorTag,
						expectedBootstrapAwayTag, initialAwayTag)) {
					imageSequence = 0;
					result = B_NOT_SUPPORTED;
					RenderQueueRecordOwnerImageFailure(_failureInfo,
						queueHandle,
						INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_INITIAL_AWAY_TAG,
						result, 0, INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN,
						(uint64(priorTagInput) << 32) | expectedAwayTagInput);
				} else {
					priorTag = initialAwayTag;
				}
			}
			if (priorTag != 0)
				expectedBootstrapAwayTag = priorTag;
			if (clientTag == priorTag)
				clientTag = clientTag == 0x7fe ? 1 : clientTag + 1;
			retireTag = clientTag == 0x7fe ? 1 : clientTag + 1;
			if (retireTag == priorTag || retireTag == clientTag)
				retireTag = retireTag == 0x7fe ? 1 : retireTag + 1;
			const uint64 imageTimeUs = (uint64)system_time();
			if (sampleService) {
				timing.imageTimeUs = imageTimeUs;
				timing.imageCpu = smp_get_current_cpu();
			}
			nonce = (uint32(imageTimeUs) ^ imageSequence) | 1;
			NativeGpu::RcsQueueImage::Input queueImage = {};
			queueImage.clientContextGgtt = backing.clientContextGgtt;
			queueImage.retireContextGgtt = backing.retireContextGgtt;
			queueImage.clientRingGgtt = backing.clientRingGgtt;
			queueImage.retireRingGgtt = backing.retireRingGgtt;
			queueImage.hwspGgtt = backing.hwspGgtt;
			queueImage.pml4Dma = root;
			startup.Apply(queueImage);
			queueImage.clientBatchGpu = storage->drawImage.gpuBase;
			queueImage.clientBatchMappingBytes =
				storage->drawImage.commandMappingBytes;
			NativeGpu::RcsRetirementStore::View retire = {};
			const bool haveRetirement = sQueueRetirement.Lookup(backing.bank, retire)
				&& retire.root != root && NativeGpu::RcsQueueBank::CanPromote(sQueueRcsActiveBank, backing.bank);
			queueImage.retirePml4Dma = retire.root;
			queueImage.retireBatchGpu = retire.batchGpu;
			queueImage.retireBatchMappingBytes = 4096;
			queueImage.cookieMappingBase = retire.cookieGpu;
			queueImage.cookieMappingBytes = 4096;
			queueImage.cookieGpu = queueImage.cookieMappingBase;
			queueImage.clientTag = clientTag;
			queueImage.retireTag = retireTag;
			queueImage.nonce = nonce;
			queueImage.sequence = imageSequence;
			queueImage.contextRestoreProfile = sRenderAnvQueueProfileValid
				? &sRenderAnvQueueProfile : NULL;
			queueImage.btpAlignment =
				NativeGpu::RcsContextRestoreBatch::kBtpAlignment32Byte;
			if (imageSequence == 0) {
				// The first failed bootstrap/tag check already owns the record.
			} else if (!sRenderAnvQueueProfileValid && !coldBootstrap) {
				result = B_NOT_SUPPORTED;
				RenderQueueRecordOwnerImageFailure(_failureInfo, queueHandle,
					INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_ANV_PROFILE, result, 0,
					INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN,
					sRenderAnvQueueProfileValid);
			} else if (!haveRetirement) {
				result = B_NOT_SUPPORTED;
				RenderQueueRecordOwnerImageFailure(_failureInfo, queueHandle,
					INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_COOKIE_MAPPING, result, 0,
					INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN,
					4096);
			} else {
				if (!queue->Begin(lease, &ticket, 1, queueSequence)) {
					result = B_BUSY;
					RenderQueueRecordOwnerImageFailure(_failureInfo,
						queueHandle,
						INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_QUEUE_BEGIN, result, 0,
						INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, queueSequence);
				} else if (queueSequence > UINT32_MAX) {
					queue->CancelBeforePublication(queueSequence);
					result = B_BUSY;
					RenderQueueRecordOwnerImageFailure(_failureInfo,
						queueHandle,
						INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_QUEUE_SEQUENCE_WIDTH,
						result, 0,
						INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, queueSequence);
				} else {
					session->lastQueueHandle = queueHandle;
					session->lastQueueSequence = queueSequence;
					session->lifecycleReceipt = {};
					RenderQueueTransactionContext transaction = {};
					transaction.session = session;
					transaction.storage = storage;
					transaction.queue = queue;
					transaction.queueHandle = queueHandle;
					transaction.lease = lease;
					transaction.ticket = ticket;
					transaction.queueSequence = queueSequence;
					transaction.sequence = imageSequence;
					transaction.clientTag = clientTag;
					transaction.retireTag = retireTag;
					transaction.nonce = nonce;
					transaction.coldBootstrap = coldBootstrap;
					transaction.bootstrapSequence = bootstrapSequence;
					transaction.bootstrapTag = NativeGpu::RcsPrivateQueueBootstrap::ContextTag(
						bootstrapSequence);
					transaction.expectedBootstrapAwayTag = expectedBootstrapAwayTag;
					transaction.backing = backing;
					transaction.imageInput = queueImage;
					transaction.setupOnly = setupOnlySubmission;
					transaction.transferSubmission = transferPrepared;
					transaction.followsFrame = followsFrame;
					if (sampleService && !setupOnlySubmission)
						transaction.service = &timing;
					bool transactionReady = completionPrepared;
					if (transferPrepared) {
						transactionReady = RenderQueueArmTransfer(transaction);
						if (!transactionReady) {
							result = B_BAD_DATA;
							RenderQueueRecordOwnerImageFailure(_failureInfo, queueHandle,
								INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_COMPLETION_OUTPUTS, result,
								0, INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN, queueSequence);
						}
					} else if (!setupOnlySubmission) {
						if (!completionPrepared || completionOutputs.count == 0
							|| completionTargetCpu == NULL || completionTargetGpu == 0
							|| completionTargetBytes == 0) {
							result = B_BAD_DATA;
							RenderQueueRecordOwnerImageFailure(_failureInfo, queueHandle,
								INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_COMPLETION_OUTPUTS, result,
								0, INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN,
								completionOutputs.count);
							transactionReady = false;
						} else {
							transaction.completionOutputs = completionOutputs;
							transaction.clientTargetGpu = completionTargetGpu;
							transaction.clientTargetBytes = completionTargetBytes;
							transaction.ownerTargetCpu = completionTargetCpu;
						}
					}
					if (transactionReady) {
					NativeRenderQueueWork work = {
						transaction.trace, &transaction, RenderQueueRunTransaction,
						coldBootstrap, bootstrapSequence, transaction.bootstrapTag};
					failureStage = "owner_transaction";
					failureCode = INTEL_RENDER_QUEUE_FAILURE_OWNER_TRANSACTION;
					const RenderBufferSession* priorSession = sRenderQueuePriorSession;
					const status_t executed = NativeRenderExecutePrivateQueue(work,
						system_time() + kNativeRenderQueueBudget);
					releasedBeforeStore = transaction.releasedBeforeStore
						&& !(executed == B_OK && transaction.safeAbort);
					// A successful context change can release a closed session's
					// arena. Reap after leaving the hardware transaction, while
					// sBufferLock still protects both sessions.
					if (executed == B_OK && priorSession != NULL && priorSession != session
						&& sRenderQueuePriorSession == session)
						ReapClosedRenderBufferSessionsLocked();
					if (transaction.clientPreparationOperation
							!= INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_NONE) {
						result = transaction.clientPreparationStatus;
						RenderQueueRecordOwnerImageFailure(_failureInfo, queueHandle,
							transaction.clientPreparationOperation, result, 0,
							INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN,
							transaction.clientPreparationDetail);
					} else {
						result = executed;
						const NativeRenderTransactionTrace& trace = transaction.trace;
						if (executed != B_OK && trace.phase != 0) {
							uint64 details = trace.phase | (uint64(trace.groupStage) << 8)
								| (uint64(trace.domain) << 16) | (uint64(trace.workCalled) << 24)
								| (uint64(trace.csbFields) << 32);
							RenderQueueSetFailureInfo(_failureInfo, queueHandle, failureCode,
								executed, trace.groupError, INTEL_RENDER_QUEUE_FAILURE_RESULT_ENUM,
								INTEL_RENDER_QUEUE_FAILURE_DETAIL_TRANSACTION_TRACE, details,
								trace.operand);
						}
					}
					if (executed == B_OK && transaction.safeAbort) {
						// The owner wrapper completed safely, but the request itself
						// did not publish and must remain an error to the caller.
						result = B_IO_ERROR;
						RenderQueueSetFailureInfo(_failureInfo, queueHandle,
							failureCode, result, 1,
							INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN,
							INTEL_RENDER_QUEUE_FAILURE_DETAIL_QUEUE_TRANSACTION,
							queueSequence, imageSequence);
						if (!RenderQueueReleaseDrawImageLocked(session, storage, 0,
								false)) {
							result = B_ERROR;
							failureStage = "safe_abort_image_release";
							failureCode = INTEL_RENDER_QUEUE_FAILURE_SAFE_ABORT_RELEASE;
							RenderQueueRecordCleanupFailure(_failureInfo,
								queueHandle, failureCode, result);
						}
					} else if (transaction.submissionAccounted) {
						// The wrapper can fail after retirement. Keep its error and
						// release the image without cancelling a consumed reservation.
						if (result == B_OK)
							*_sequence = queueSequence;
						if (!storage->arena->Cancel(ticket)) {
							result = B_ERROR;
							failureStage = "arena_cancel_after_success";
							failureCode = INTEL_RENDER_QUEUE_FAILURE_SUCCESS_CLEANUP;
							RenderQueueRecordCleanupFailure(_failureInfo,
								queueHandle, failureCode, result);
						} else if (!RenderQueueReleaseDrawImageLocked(session, storage,
								0, true)) {
							result = B_ERROR;
							ticket = 0; // Already canceled before the failed release.
							failureStage = "success_draw_image_release";
							failureCode = INTEL_RENDER_QUEUE_FAILURE_SUCCESS_CLEANUP;
							RenderQueueRecordCleanupFailure(_failureInfo,
								queueHandle, failureCode, result);
						} else {
							if (!setupOnlySubmission && result == B_OK) {
								RenderBufferSession::LifecycleReceipt& receipt =
									session->lifecycleReceipt;
								if (receipt.queue == queueHandle
									&& receipt.transaction == queueSequence
									&& receipt.ticket == ticket) {
									receipt.ticketReleaseTimeUs = (uint64)system_time();
									receipt.valid = true;
									if (transaction.service != NULL)
										timing.Log(*session, smp_get_current_cpu());
								}
							}
							ticket = 0;
						}
					} else if (!storage->ownerFaulted) {
						queue->CancelBeforePublication(queueSequence);
					}
					} else if (!storage->ownerFaulted) {
						queue->CancelBeforePublication(queueSequence);
					}
				}
			}
		}
	}
	// Preserve the primary operation before cancellation or resource cleanup can
	// fail. Cleanup errors are recorded in their separate diagnostic fields.
	if (result != B_OK && (_failureInfo->flags
			& INTEL_RENDER_QUEUE_FAILURE_INFO_STATUS_VALID) == 0) {
		RenderQueueSetFailureInfo(_failureInfo, queueHandle, failureCode, result,
			result, INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
			INTEL_RENDER_QUEUE_FAILURE_DETAIL_QUEUE_TRANSACTION, queueHandle,
			commandSize);
	}
	if (ticket != 0 && !storage->ownerFaulted
		&& !storage->arena->Cancel(ticket)) {
		if (!storage->ownerFaulted && result != B_OK) {
			result = B_ERROR;
			failureStage = "ticket_cancel";
			failureCode = INTEL_RENDER_QUEUE_FAILURE_TICKET_CANCEL;
			RenderQueueRecordCleanupFailure(_failureInfo, queueHandle,
				failureCode, result);
		}
	}
	RenderQueueClearPreflightEvidence(storage);
	if (result != B_OK && (_failureInfo->flags
			& INTEL_RENDER_QUEUE_FAILURE_INFO_STATUS_VALID) == 0) {
		RenderQueueSetFailureInfo(_failureInfo, queueHandle, failureCode, result,
			result, INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS,
			INTEL_RENDER_QUEUE_FAILURE_DETAIL_QUEUE_TRANSACTION, queueHandle,
			commandSize);
	}
	if (drawImageBound && !storage->ownerFaulted && result != B_OK
		&& (session->vm->RootStateFor(lease) == IntelN100ClientVm::RootLeaseAcquired
			|| (releasedBeforeStore && !session->vm->RootLeaseActive()))) {
		// The draw image belongs to this request. Drop it on a prepublication
		// failure even when the storage must keep an older retire context alive.
		if (!RenderQueueReleaseDrawImageLocked(session, storage,
				releasedBeforeStore ? 0 : lease, false)) {
			result = B_ERROR;
			failureStage = "failure_draw_image_release";
			failureCode = INTEL_RENDER_QUEUE_FAILURE_DRAW_IMAGE_RELEASE;
			RenderQueueRecordCleanupFailure(_failureInfo, queueHandle,
				failureCode, result);
		}
	}
	if (result != B_OK && !storage->ownerFaulted && !storage->retireContextActive) {
		const IntelN100ClientVm::RootState rootState =
			session->vm->RootStateFor(lease);
		const uint64 cleanupLease = rootState
			== IntelN100ClientVm::RootLeaseAcquired ? lease : 0;
		if (!RenderQueueReleaseArenaLocked(session, storage, cleanupLease)) {
			result = B_ERROR;
			failureStage = "arena_release";
			failureCode = INTEL_RENDER_QUEUE_FAILURE_ARENA_RELEASE;
			RenderQueueRecordCleanupFailure(_failureInfo, queueHandle,
				failureCode, result);
		}
	}
	if (session->vm->RootStateFor(lease)
			== IntelN100ClientVm::RootLeaseAcquired
		&& !session->vm->ReleaseRoot(lease, true)) {
		result = B_ERROR;
		failureStage = "root_release";
		failureCode = INTEL_RENDER_QUEUE_FAILURE_ROOT_RELEASE;
		RenderQueueRecordCleanupFailure(_failureInfo, queueHandle,
			failureCode, result);
	}
	*_failureStage = result == B_OK ? INTEL_RENDER_QUEUE_FAILURE_NONE
		: _failureInfo->failure_stage;
	if (result != B_OK)
		dprintf("intel_memory_owner: private RCS submit failed status=%" B_PRId32
			" stage=%s diagnostic=%" B_PRIu32 " setup=%" B_PRIu32
			" image_built=%" B_PRIu32
			" image_bound=%" B_PRIu32 " owner_faulted=%" B_PRIu32
			" retire_active=%" B_PRIu32 "\n", result, failureStage,
			failureCode, uint32(setupOnlySubmission), uint32(drawImageBuilt),
			uint32(drawImageBound), uint32(storage->ownerFaulted),
			uint32(storage->retireContextActive));
	(void)drawImageBuilt;
	(void)root;
	mutex_unlock(&sBufferLock);
	return result;
}


static status_t
RenderPrivateQueueCloseSession(uint64 id)
{
	team_id owner;
	status_t status = RenderBufferCurrentTeam(owner);
	if (status != B_OK)
		return status;

	mutex_lock(&sBufferLock);
	RenderBufferSession* session = FindRenderBufferSessionLocked(id);
	if (session == NULL) {
		mutex_unlock(&sBufferLock);
		return B_BAD_VALUE;
	}
	if (session->owner != owner && owner != B_SYSTEM_TEAM) {
		mutex_unlock(&sBufferLock);
		return B_NOT_ALLOWED;
	}
	if (session->queues == NULL) {
		mutex_unlock(&sBufferLock);
		return B_OK;
	}
	session->queues->closing = true;
	session->queues->handles.CloseAdmission();
	const bool empty = RenderBufferReapQueueStorageLocked(session);
	mutex_unlock(&sBufferLock);
	return empty ? B_OK : B_BUSY;
}


static status_t
RenderBufferCreate(uint64 id, size_t size, uint64* _handle,
	size_t* _allocationSize)
{
	if (size == 0 || size > INTEL_RENDER_MAX_BUFFER_SIZE
		|| size > SIZE_MAX - (B_PAGE_SIZE - 1) || _handle == NULL
		|| _allocationSize == NULL)
		return B_BAD_VALUE;
	size_t allocationSize = (size + B_PAGE_SIZE - 1)
		& ~(size_t)(B_PAGE_SIZE - 1);
	if (allocationSize > INTEL_RENDER_MAX_BUFFER_SIZE)
		return B_BAD_VALUE;
	team_id owner;
	status_t status = RenderBufferCurrentTeam(owner);
	if (status != B_OK)
		return status;

	mutex_lock(&sBufferLock);
	RenderBufferSession* session;
	status = ValidateRenderBufferSessionLocked(id, owner, session);
	if (status != B_OK) {
		mutex_unlock(&sBufferLock);
		return status;
	}
	if (session->objectCount >= kRenderBufferMaxObjectsPerSession
		|| session->allocatedBytes > kRenderBufferMaxBytesPerSession
			- allocationSize
		|| sRenderBufferNextHandle == 0
		|| sRenderBufferNextHandle == UINT64_MAX) {
		mutex_unlock(&sBufferLock);
		return B_NO_MEMORY;
	}
	RenderBufferObject* object = (RenderBufferObject*)malloc(sizeof(*object));
	if (object == NULL) {
		mutex_unlock(&sBufferLock);
		return B_NO_MEMORY;
	}
	memset(object, 0, sizeof(*object));
	object->backingArea = -1;
	object->mappingArea = -1;
	status = renku_vm_page_store_create_shareable(allocationSize,
		&object->backingAddress);
	if (status < B_OK) {
		free(object);
		mutex_unlock(&sBufferLock);
		return status;
	}
	object->backingArea = status;
	object->logicalSize = size;
	object->allocationSize = allocationSize;
	object->handle = sRenderBufferNextHandle++;
	object->next = session->objects;
	session->objects = object;
	++session->objectCount;
	session->allocatedBytes += allocationSize;
	*_handle = object->handle;
	*_allocationSize = allocationSize;
	mutex_unlock(&sBufferLock);
	return B_OK;
}


static status_t
RenderBufferMap(uint64 id, uint64 handle, area_id* _area, addr_t* _address,
	size_t* _size)
{
	if (handle == 0 || _area == NULL || _address == NULL || _size == NULL)
		return B_BAD_VALUE;
	team_id owner;
	status_t status = RenderBufferCurrentTeam(owner);
	if (status != B_OK)
		return status;

	mutex_lock(&sBufferLock);
	RenderBufferSession* session;
	status = ValidateRenderBufferSessionLocked(id, owner, session);
	if (status != B_OK) {
		mutex_unlock(&sBufferLock);
		return status;
	}
	RenderBufferObject* object = FindRenderBufferObjectLocked(session, handle);
	if (object == NULL) {
		mutex_unlock(&sBufferLock);
		return B_BAD_VALUE;
	}
	if (object->mappingArea >= B_OK) {
		area_info info;
		status = get_area_info(object->mappingArea, &info);
		if (status == B_OK && RenderBufferMappingMatches(*object, info, owner)) {
			mutex_unlock(&sBufferLock);
			return B_BUSY;
		}
		// A client may delete its area directly. Do not delete an area whose
		// identity no longer matches the clone recorded here.
		object->mappingArea = -1;
		object->mappingAddress = NULL;
		object->mappingName[0] = '\0';
	}

	snprintf(object->mappingName, sizeof(object->mappingName),
		"iBO-%016llx", (unsigned long long)object->handle);
	void* address = NULL;
	area_id area = renku_vm_page_store_clone_to_team(object->backingArea,
		owner, object->mappingName, &address);
	if (area < B_OK) {
		mutex_unlock(&sBufferLock);
		return area;
	}
	area_info info;
	status = get_area_info(area, &info);
	if (status != B_OK || address == NULL || info.area != area
		|| info.team != owner || info.address != address
		|| info.size != object->allocationSize
		|| (info.protection & (B_READ_AREA | B_WRITE_AREA))
			!= (B_READ_AREA | B_WRITE_AREA)
		|| strncmp(info.name, object->mappingName, sizeof(info.name)) != 0) {
		status_t cleanupStatus = renku_vm_page_store_delete_team_clone(owner,
			area);
		if (cleanupStatus != B_OK) {
			// Keep the clone identity so a later unmap or close can account for
			// it. Losing a failed cleanup here would orphan it from the BO.
			object->mappingArea = area;
			object->mappingAddress = address;
			mutex_unlock(&sBufferLock);
			return cleanupStatus;
		}
		object->mappingName[0] = '\0';
		mutex_unlock(&sBufferLock);
		return status != B_OK ? status : B_BAD_DATA;
	}
	object->mappingArea = area;
	object->mappingAddress = address;
	*_area = area;
	*_address = (addr_t)address;
	*_size = object->allocationSize;
	mutex_unlock(&sBufferLock);
	return B_OK;
}


static status_t
RenderBufferUnmap(uint64 id, uint64 handle)
{
	if (handle == 0)
		return B_BAD_VALUE;
	team_id owner;
	status_t status = RenderBufferCurrentTeam(owner);
	if (status != B_OK)
		return status;

	mutex_lock(&sBufferLock);
	RenderBufferSession* session;
	status = ValidateRenderBufferSessionLocked(id, owner, session);
	if (status != B_OK) {
		mutex_unlock(&sBufferLock);
		return status;
	}
	RenderBufferObject* object = FindRenderBufferObjectLocked(session, handle);
	if (object == NULL) {
		mutex_unlock(&sBufferLock);
		return B_BAD_VALUE;
	}
	if (object->mappingArea < B_OK) {
		mutex_unlock(&sBufferLock);
		return B_OK;
	}
	area_info info;
	status = get_area_info(object->mappingArea, &info);
	if (status != B_OK) {
		object->mappingArea = -1;
		object->mappingAddress = NULL;
		object->mappingName[0] = '\0';
		mutex_unlock(&sBufferLock);
		return B_OK;
	}
	if (!RenderBufferMappingMatches(*object, info, owner)) {
		mutex_unlock(&sBufferLock);
		return B_BAD_VALUE;
	}
	status = renku_vm_page_store_delete_team_clone(owner,
		object->mappingArea);
	if (status == B_OK) {
		object->mappingArea = -1;
		object->mappingAddress = NULL;
		object->mappingName[0] = '\0';
	}
	mutex_unlock(&sBufferLock);
	return status;
}


static status_t
RenderBufferDestroy(uint64 id, uint64 handle)
{
	if (handle == 0)
		return B_BAD_VALUE;
	team_id owner;
	status_t status = RenderBufferCurrentTeam(owner);
	if (status != B_OK)
		return status;

	mutex_lock(&sBufferLock);
	RenderBufferSession* session;
	status = ValidateRenderBufferSessionLocked(id, owner, session);
	if (status != B_OK) {
		mutex_unlock(&sBufferLock);
		return status;
	}
	RenderBufferObject* object = FindRenderBufferObjectLocked(session, handle);
	if (object == NULL) {
		mutex_unlock(&sBufferLock);
		return B_BAD_VALUE;
	}
	if (session->vm != NULL && session->vm->HasBinding(handle)) {
		mutex_unlock(&sBufferLock);
		return B_BUSY;
	}
	if (session->vm != NULL && session->vm->RootLeaseActive()) {
		mutex_unlock(&sBufferLock);
		return B_BUSY;
	}
	if (object->mappingArea >= B_OK) {
		area_info info;
		status = get_area_info(object->mappingArea, &info);
		if (status == B_OK && RenderBufferMappingMatches(*object, info, owner)) {
			mutex_unlock(&sBufferLock);
			return B_BUSY;
		}
		object->mappingArea = -1;
		object->mappingAddress = NULL;
		object->mappingName[0] = '\0';
	}
	status = delete_area(object->backingArea);
	if (status == B_OK) {
		RenderBufferObject** link = &session->objects;
		while (*link != object)
			link = &(*link)->next;
		*link = object->next;
		session->allocatedBytes -= object->allocationSize;
		--session->objectCount;
		free(object);
	}
	mutex_unlock(&sBufferLock);
	return status;
}


static bool
RenderBufferVmRetain(void* context)
{
	return context != NULL;
}


static void
RenderBufferVmRelease(void*)
{
}


// PPGTT allocation and free callbacks run under sBufferLock through VM_BIND
// and closed-session reaping, which serializes both budget counters.
static bool
RenderBufferVmAllocateTable(void* context, IntelN100PpgttVm::Page& page)
{
	RenderBufferSession* session = (RenderBufferSession*)context;
	if (session == NULL || !IntelN100PpgttPageTableBudget::Reserve(
			session->vmTablePages, sRenderVmTablePages, 1,
			IntelN100PpgttPageTableBudget::PerSessionLimit(),
			IntelN100PpgttPageTableBudget::TotalLimit()))
		return false;

	void* cpu = NULL;
	uint64_t physical = 0;
	int32 area = renku_vm_page_run_create(B_PAGE_SIZE, &cpu, &physical);
	if (area < B_OK) {
		if (!IntelN100PpgttPageTableBudget::Release(session->vmTablePages,
				sRenderVmTablePages, 1))
			dprintf("intel_memory_owner: VM table-page budget underflow\n");
		return false;
	}
	page = {uint64(uint32(area)) + 1, (uint64_t*)cpu, physical};
	// Preserve ownership in the mapper if the VM API ever returns a descriptor
	// that violates the Gen12 table-page contract.
	if (cpu == NULL || ((addr_t)cpu & (B_PAGE_SIZE - 1)) != 0
		|| !intel_n100_ppgtt_page(physical)
		|| !intel_dmar_page_allowed(sNativeReserved, physical))
		page.dma = UINT64_MAX;
	return true;
}


static bool
RenderBufferVmFreeTable(void* context, uint64 token)
{
	RenderBufferSession* session = (RenderBufferSession*)context;
	if (session == NULL || token == 0 || token - 1 > uint64(INT32_MAX))
		return false;
	if (session->vmTablePages == 0 || sRenderVmTablePages == 0) {
		dprintf("intel_memory_owner: VM table-page budget underflow\n");
		return false;
	}
	if (renku_vm_page_run_delete((int32)(token - 1)) != B_OK)
		return false;
	if (!IntelN100PpgttPageTableBudget::Release(session->vmTablePages,
			sRenderVmTablePages, 1)) {
		dprintf("intel_memory_owner: VM table-page budget underflow\n");
		return false;
	}
	return true;
}


static bool
RenderBufferVmPinPage(void*, void* address, uint64_t& physical)
{
	return renku_vm_page_store_pin(address, &physical) == B_OK;
}


static bool
RenderBufferVmPageAllowed(void* context, uint64_t physical)
{
	if (context == NULL)
		return false;
	const IntelDmarReserved& reserved =
		*(const IntelDmarReserved*)context;
	return intel_dmar_page_allowed(reserved, physical);
}


static bool
RenderBufferVmUnpinPage(void*, void* address, uint64_t physical,
	bool deviceWrote);


// Caller holds sBufferLock. The VM may be needed by ANV's null-VA bind before
// it has created or bound any buffer object.
static status_t
RenderBufferEnsureVmLocked(RenderBufferSession* session)
{
	if (session == NULL)
		return B_BAD_VALUE;
	if (session->vm != NULL)
		return B_OK;

	IntelN100ClientVm* vm = new(std::nothrow) IntelN100ClientVm;
	if (vm == NULL)
		return B_NO_MEMORY;
	IntelN100ClientVm::Backend backend = {
		session, RenderBufferVmRetain, RenderBufferVmRelease,
		RenderBufferVmAllocateTable, RenderBufferVmFreeTable,
		RenderBufferVmPinPage, RenderBufferVmUnpinPage,
		&sNativeReserved, RenderBufferVmPageAllowed
	};
	if (!vm->Initialize(backend, IntelN100DirectoryUncached)) {
		if (vm->CurrentState() == IntelN100ClientVm::Empty) {
			delete vm;
			return B_NO_MEMORY;
		}
		session->vm = vm;
		return B_ERROR;
	}
	session->vm = vm;
	return B_OK;
}


static bool
RenderBufferVmUnpinPage(void*, void* address, uint64_t physical,
	bool deviceWrote)
{
	return renku_vm_page_store_unpin_device(address, physical, deviceWrote)
		== B_OK;
}


static status_t
RenderBufferVmBind(uint64 id, uint64 handle, uint64 gpuAddress, uint32 flags)
{
	if (handle == 0 || (flags & ~INTEL_RENDER_VM_BIND_WRITABLE) != 0)
		return B_BAD_VALUE;
	team_id owner;
	status_t status = RenderBufferCurrentTeam(owner);
	if (status != B_OK)
		return status;

	mutex_lock(&sBufferLock);
	RenderBufferSession* session;
	status = ValidateRenderBufferSessionLocked(id, owner, session);
	if (status != B_OK) {
		mutex_unlock(&sBufferLock);
		return status;
	}
	RenderBufferObject* object = FindRenderBufferObjectLocked(session, handle);
	if (object == NULL) {
		mutex_unlock(&sBufferLock);
		return B_BAD_VALUE;
	}
	if (session->vm != NULL && session->vm->HasBinding(handle)) {
		mutex_unlock(&sBufferLock);
		return B_BUSY;
	}
	if (session->vm != NULL && session->vm->RootLeaseActive()) {
		mutex_unlock(&sBufferLock);
		return B_BUSY;
	}
	if (!IntelN100PinnedVmBudget::CanReserve(session->vmPinnedBytes,
		sRenderVmPinnedBytes, object->allocationSize,
		RenderBufferPhysicalBytes())) {
		mutex_unlock(&sBufferLock);
		return B_NO_MEMORY;
	}
	status = RenderBufferEnsureVmLocked(session);
	if (status != B_OK) {
		mutex_unlock(&sBufferLock);
		return status;
	}
	bool bound = session->vm->Bind(handle, object->backingAddress, gpuAddress,
		object->allocationSize, 3,
		(flags & INTEL_RENDER_VM_BIND_WRITABLE) != 0);
	bool retained = session->vm->HasBinding(handle);
	if (retained) {
		session->vmPinnedBytes += object->allocationSize;
		sRenderVmPinnedBytes += object->allocationSize;
	}
	status = bound ? B_OK : (retained ? B_NO_MEMORY : B_BAD_VALUE);
	mutex_unlock(&sBufferLock);
	return status;
}


static status_t
RenderBufferVmBindNullRange(uint64 id, uint64 gpuAddress, uint64 size)
{
	if (size != INTEL_RENDER_VM_NULL_RANGE_SIZE
		|| !intel_n100_ppgtt_null_range(gpuAddress, size))
		return B_BAD_VALUE;
	team_id owner;
	status_t status = RenderBufferCurrentTeam(owner);
	if (status != B_OK)
		return status;

	mutex_lock(&sBufferLock);
	RenderBufferSession* session;
	status = ValidateRenderBufferSessionLocked(id, owner, session);
	if (status != B_OK) {
		mutex_unlock(&sBufferLock);
		return status;
	}
	status = RenderBufferEnsureVmLocked(session);
	if (status == B_OK) {
		if (session->vm->BindNullRange(gpuAddress, size))
			status = B_OK;
		else if (session->vm->RootLeaseActive()
			|| session->vm->CurrentState() == IntelN100ClientVm::Ready)
			status = session->vm->RootLeaseActive() ? B_BUSY : B_BAD_VALUE;
		else
			status = B_ERROR;
	}
	mutex_unlock(&sBufferLock);
	return status;
}


static status_t
RenderBufferVmUnbindNullRange(uint64 id, uint64 gpuAddress, uint64 size)
{
	if (size != INTEL_RENDER_VM_NULL_RANGE_SIZE
		|| !intel_n100_ppgtt_null_range(gpuAddress, size))
		return B_BAD_VALUE;
	team_id owner;
	status_t status = RenderBufferCurrentTeam(owner);
	if (status != B_OK)
		return status;

	mutex_lock(&sBufferLock);
	RenderBufferSession* session;
	status = ValidateRenderBufferSessionLocked(id, owner, session);
	if (status != B_OK) {
		mutex_unlock(&sBufferLock);
		return status;
	}
	if (session->vm == NULL) {
		mutex_unlock(&sBufferLock);
		return B_BAD_VALUE;
	}
	if (!session->vm->UnbindNullRange(gpuAddress, size))
		status = session->vm->RootLeaseActive() ? B_BUSY
			: (session->vm->CurrentState() == IntelN100ClientVm::Ready
				? B_BAD_VALUE : B_ERROR);
	else
		status = B_OK;
	mutex_unlock(&sBufferLock);
	return status;
}


static status_t
RenderBufferVmUnbind(uint64 id, uint64 handle, bool deviceWrote)
{
	if (handle == 0)
		return B_BAD_VALUE;
	team_id owner;
	status_t status = RenderBufferCurrentTeam(owner);
	if (status != B_OK)
		return status;

	mutex_lock(&sBufferLock);
	RenderBufferSession* session;
	status = ValidateRenderBufferSessionLocked(id, owner, session);
	if (status != B_OK) {
		mutex_unlock(&sBufferLock);
		return status;
	}
	if (session->vm == NULL || !session->vm->HasBinding(handle)) {
		mutex_unlock(&sBufferLock);
		return B_BAD_VALUE;
	}
	RenderBufferObject* object = FindRenderBufferObjectLocked(session, handle);
	if (object == NULL) {
		mutex_unlock(&sBufferLock);
		return B_BAD_VALUE;
	}
	if (session->vm->Unbind(handle, deviceWrote)) {
		RenderBufferReleaseVmPinChargeLocked(session, *object);
		status = B_OK;
	} else {
		status = B_BUSY;
	}
	mutex_unlock(&sBufferLock);
	return status;
}


// This stays on the kernel module boundary. There is no user ioctl that can
// read back a physical page-table address. The lease prevents software binds,
// unbinds, and teardown from changing the root or backing until retirement.
static status_t
RenderBufferVmAcquireRoot(uint64 id, uint64* physicalAddress, uint64* lease)
{
	if (physicalAddress == NULL || lease == NULL)
		return B_BAD_VALUE;
	*physicalAddress = 0;
	*lease = 0;
	team_id owner;
	status_t status = RenderBufferCurrentTeam(owner);
	if (status != B_OK)
		return status;
	status = NativeDmaAdmit();
	if (status != B_OK)
		return status;
	// Admission is cached, but translation state is hardware state. Re-sample
	// all units immediately before granting even an internal root-use lease.
	if (!NativeDmaStillDirect())
		return B_NOT_ALLOWED;

	mutex_lock(&sBufferLock);
	RenderBufferSession* session;
	status = ValidateRenderBufferSessionLocked(id, owner, session);
	if (status == B_OK) {
		if (session->vm == NULL)
			status = B_DEV_NOT_READY;
		else if (!session->vm->MappedPagesAllowed(&sNativeReserved,
				RenderBufferVmPageAllowed))
			status = B_NOT_ALLOWED;
		else if (!session->vm->AcquireRoot(*physicalAddress, *lease))
			status = B_BUSY;
		else
			session->vmUsedByDevice = true;
	}
	mutex_unlock(&sBufferLock);
	if (status != B_OK) {
		*physicalAddress = 0;
		*lease = 0;
	}
	return status;
}


enum RenderBufferRootTransition {
	RootBeginPublication,
	RootConfirmPublished,
	RootCancelPublication,
	RootConfirmRetired
};


static status_t
RenderBufferVmTransitionRoot(uint64 id, uint64 lease,
	RenderBufferRootTransition transition)
{
	if (lease == 0)
		return B_BAD_VALUE;
	team_id owner;
	status_t status = RenderBufferCurrentTeam(owner);
	if (status != B_OK)
		return status;

	mutex_lock(&sBufferLock);
	RenderBufferSession* session = FindRenderBufferSessionLocked(id);
	if (session == NULL)
		status = B_BAD_VALUE;
	else if (session->owner != owner && owner != B_SYSTEM_TEAM)
		status = B_NOT_ALLOWED;
	else if (session->closing && transition == RootBeginPublication)
		status = B_BUSY;
	else {
		if (session->vm == NULL)
			status = B_DEV_NOT_READY;
		else if (!session->vm->HasRootLease(lease))
			status = B_BAD_VALUE;
		else {
			bool transitioned = false;
			switch (transition) {
				case RootBeginPublication:
					transitioned = session->vm->BeginRootPublication(lease);
					break;
				case RootConfirmPublished:
					transitioned = session->vm->ConfirmRootPublished(lease);
					break;
				case RootCancelPublication:
					transitioned = session->vm->CancelRootPublication(lease);
					break;
				case RootConfirmRetired:
					transitioned = session->vm->ConfirmRootRetired(lease);
					break;
			}
			status = transitioned ? B_OK : B_BUSY;
		}
	}
	mutex_unlock(&sBufferLock);
	return status;
}


static status_t
RenderBufferVmBeginRootPublication(uint64 id, uint64 lease)
{
	return RenderBufferVmTransitionRoot(id, lease, RootBeginPublication);
}


static status_t
RenderBufferVmConfirmRootPublished(uint64 id, uint64 lease)
{
	return RenderBufferVmTransitionRoot(id, lease, RootConfirmPublished);
}


static status_t
RenderBufferVmCancelRootPublication(uint64 id, uint64 lease)
{
	return RenderBufferVmTransitionRoot(id, lease, RootCancelPublication);
}


static status_t
RenderBufferVmConfirmRootRetired(uint64 id, uint64 lease)
{
	return RenderBufferVmTransitionRoot(id, lease, RootConfirmRetired);
}


static status_t
RenderBufferVmReleaseRoot(uint64 id, uint64 lease, bool retirementComplete)
{
	if (lease == 0)
		return B_BAD_VALUE;
	team_id owner;
	status_t status = RenderBufferCurrentTeam(owner);
	if (status != B_OK)
		return status;

	mutex_lock(&sBufferLock);
	RenderBufferSession* session = FindRenderBufferSessionLocked(id);
	if (session == NULL)
		status = B_BAD_VALUE;
	else if (session->owner != owner && owner != B_SYSTEM_TEAM)
		status = B_NOT_ALLOWED;
	else if (session->vm == NULL)
		status = B_BAD_VALUE;
	else if (!session->vm->ReleaseRoot(lease, retirementComplete))
		status = B_BUSY;
	else {
		ReapClosedRenderBufferSessionsLocked();
		status = B_OK;
	}
	mutex_unlock(&sBufferLock);
	return status;
}


static status_t
RenderBufferVmCheckDmaDomain(uint64 id, uint64 lease)
{
	if (lease == 0)
		return B_BAD_VALUE;
	team_id owner;
	status_t status = RenderBufferCurrentTeam(owner);
	if (status != B_OK)
		return status;
	status = NativeDmaAdmit();
	if (status != B_OK)
		return status;

	mutex_lock(&sBufferLock);
	RenderBufferSession* session;
	status = ValidateRenderBufferSessionLocked(id, owner, session);
	if (status == B_OK) {
		if (session->vm == NULL)
			status = B_DEV_NOT_READY;
		else if (!session->vm->RootLeaseAllowsAccess(lease))
			status = B_BUSY;
		else if (!NativeDmaStillDirect())
			status = B_NOT_ALLOWED;
	}
	mutex_unlock(&sBufferLock);
	return status;
}


static status_t
RenderBufferVmValidateGpuRange(uint64 id, uint64 lease, uint64 gpuAddress,
	size_t length, bool deviceWrites)
{
	if (lease == 0 || length == 0)
		return B_BAD_VALUE;
	team_id owner;
	status_t status = RenderBufferCurrentTeam(owner);
	if (status != B_OK)
		return status;

	mutex_lock(&sBufferLock);
	RenderBufferSession* session;
	status = ValidateRenderBufferSessionLocked(id, owner, session);
	if (status == B_OK) {
		if (session->vm == NULL)
			status = B_DEV_NOT_READY;
		else if (!session->vm->RootLeaseAllowsAccess(lease))
			status = B_BUSY;
		else if (!session->vm->MappedGpuRangeAllowed(gpuAddress, length,
				deviceWrites))
			status = B_NOT_ALLOWED;
	}
	mutex_unlock(&sBufferLock);
	return status;
}


static status_t
RenderBufferVmCopyMappedRange(uint64 id, uint64 lease, uint64 gpuAddress,
	void* destination, size_t length)
{
	if (lease == 0 || destination == NULL || length == 0)
		return B_BAD_VALUE;
	team_id owner;
	status_t status = RenderBufferCurrentTeam(owner);
	if (status != B_OK)
		return status;

	mutex_lock(&sBufferLock);
	RenderBufferSession* session;
	status = ValidateRenderBufferSessionLocked(id, owner, session);
	if (status == B_OK) {
		if (session->vm == NULL)
			status = B_DEV_NOT_READY;
		else if (!session->vm->RootLeaseAllowsAccess(lease))
			status = B_BUSY;
		else if (!session->vm->CopyMappedRange(gpuAddress, destination, length))
			status = B_NOT_ALLOWED;
	}
	mutex_unlock(&sBufferLock);
	return status;
}


static intel_render_buffer_objects_module_info sRenderBufferObjectsModule = {
	{ INTEL_RENDER_BUFFER_OBJECTS_MODULE_NAME, B_KEEP_LOADED,
		ObservationOperations },
	RenderBufferOpen, RenderBufferClose, RenderBufferCreate,
	RenderBufferDestroy, RenderBufferMap, RenderBufferUnmap
};

static intel_render_private_queue_module_info sRenderPrivateQueueModule = {
	{ INTEL_RENDER_PRIVATE_QUEUE_MODULE_NAME, B_KEEP_LOADED,
		ObservationOperations },
	RenderPrivateQueueCreate, RenderPrivateQueueDestroy,
	RenderPrivateQueueSubmit, RenderPrivateQueueCloseSession
};

static intel_render_vm_bind_module_info sRenderBufferVmBindModule = {
	{ INTEL_RENDER_VM_BIND_MODULE_NAME, B_KEEP_LOADED, ObservationOperations },
	RenderBufferVmBind, RenderBufferVmUnbind, RenderBufferVmAcquireRoot,
	RenderBufferVmReleaseRoot, RenderBufferVmBeginRootPublication,
	RenderBufferVmConfirmRootPublished, RenderBufferVmCancelRootPublication,
	RenderBufferVmConfirmRootRetired, RenderBufferVmCheckDmaDomain,
	RenderBufferVmValidateGpuRange, RenderBufferVmCopyMappedRange,
	RenderBufferVmBindNullRange, RenderBufferVmUnbindNullRange
};
