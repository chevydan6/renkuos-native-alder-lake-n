// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_OWNER_SNAPSHOT_H
#define INTEL_N100_GEN12_OWNER_SNAPSHOT_H

#include <new>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef _KERNEL_MODE
#include <KernelExport.h>
#endif

#include "IntelN100Gen12RenderStreamAnalyzer.h"
#include "IntelN100Gen12RenderTargetValidator.h"
#include "IntelN100Gen12LinearCopyLayout.h"
#include "IntelN100Gen12StagedTargetChain.h"
#include "IntelN100Gen12DepthAttachment.h"
#include "IntelN100Gen12SampledResourceResolver.h"
#include "IntelN100Gen12RawBufferReadResolver.h"
#include "IntelN100Gen12DepthAttachment.h"

// Builds a bounded immutable command/resource image from analyzer-proven
// pointer sites. The destination must already be an owner-only writable
// mapping. The caller supplies callbacks backed by the same serialized VM
// lease, then re-analyzes the rewritten command before it can be considered.
class IntelN100Gen12OwnerSnapshot {
public:
	typedef IntelN100Gen12RenderStreamAnalyzer Analyzer;
	typedef IntelN100Gen12RenderTargetValidator Validator;
	typedef IntelN100Gen12DepthAttachment Depth;
	typedef Analyzer::Geometry Geometry;
	typedef IntelN100Gen12RenderTargetValidator::SurfacePolicy SurfacePolicy;
	typedef Analyzer::DrawDynamicPolicy DrawDynamicPolicy;
	typedef IntelN100Gen12TypedReadPolicy CopyLayoutPolicy;
	typedef IntelN100Gen12SampledResourceResolver SampledResolver;
	typedef IntelN100Gen12StagedTargetChain StagedTargetChain;
	typedef SampledResolver::SurfacePolicy SampledSurfacePolicy;
	typedef SampledResolver::SamplerPolicy SamplerPolicy;
	typedef IntelN100Gen12RawBufferReadResolver RawBufferResolver;
	static const size_t kMaxResources = 40;
	static const size_t kMaxSampledPayloads = 16;
	static const size_t kMaxSampledPairs = SampledResolver::kMaxSampledPairs;
	static const size_t kMaxCommandBytes = Analyzer::kMaxDwords * sizeof(uint32_t);
	static const uint64_t kGpuAddressLimitExclusive = UINT64_C(1) << 48;
	static const uint32_t kDynamicStateSizePageShift = 12;
	static const uint32_t kDynamicStateSizeUnitsMask = UINT32_C(0xfffff);

	enum PointerEncoding { kAbsolute64, kRelative32 };
	enum Result {
		kSuccess,
		kInvalidArgument,
		kInvalidCommand,
		kInvalidProof,
		kUnsupportedLocation,
		kInvalidRange,
		kOverflow,
		kCapacityExceeded,
		kCopyFailed,
		kRevalidationFailed
	};

	// Bounded rejection causes for the two-pass planner. These values describe
	// proof groups only; they do not change admission or Result values.
	enum StagedPlanDiagnostic {
		kStagedPlanDiagnosticNone = 0,
		kStagedPlanDiagnosticInputShape = 1,
		kStagedPlanDiagnosticSampledSnapshot = 2,
		kStagedPlanDiagnosticReadbackSnapshot = 3,
		kStagedPlanDiagnosticOperationState = 4,
		kStagedPlanDiagnosticShaderOperation = 5,
		kStagedPlanDiagnosticDynamicState = 6,
		kStagedPlanDiagnosticDynamicOverlap = 7,
		kStagedPlanDiagnosticCpsSnapshot = 8,
		kStagedPlanDiagnosticFinalization = 9,
		kStagedPlanDiagnosticSampledShaderStage = 10,
		kStagedPlanDiagnosticSampledTableSurface = 11,
		kStagedPlanDiagnosticSampledPayloadRange = 12,
		kStagedPlanDiagnosticSampledSamplerBorder = 13,
		kStagedPlanDiagnosticRm006Input = 14,
		kStagedPlanDiagnosticRm006DepthSequence = 15,
		kStagedPlanDiagnosticRm006TargetMetadata = 16,
		kStagedPlanDiagnosticRm006CommandShape = 17,
		kStagedPlanDiagnosticRm006SampledSnapshot = 18,
		kStagedPlanDiagnosticRm006RawReads = 19,
		kStagedPlanDiagnosticRm006ClearState = 20,
		kStagedPlanDiagnosticRm006OperationState = 21,
		kStagedPlanDiagnosticRm006OperationResources = 22,
		kStagedPlanDiagnosticRm006ImageLayout = 23,
		kStagedPlanDiagnosticRm006SceneOperationMap = 24
	};

	struct Resource {
		uint64_t sourceAddress;
		size_t byteSize;
		size_t alignment;
		PointerEncoding encoding;
		Analyzer::SourceLocation pointerLocation;
		uint64_t sourcePointerBase;
	};

	typedef bool (*CopyRange)(void*, uint64_t, size_t, void*);
	typedef bool (*Revalidate)(void*, const uint32_t*, size_t);

	struct Output {
		size_t commandBytes;
		size_t imageBytes;
		size_t resourceCount;
	};

	enum ResourceKind {
		kCommand,
		kVertexShader,
		kFragmentShader,
		kIndexBuffer,
		kVertexFetch,
		kBindingTable,
		kSurfaceState,
		kDynamicState,
		kSampledImage,
		kRenderTarget,
		kPostSyncScratch,
		kReadbackBuffer,
		kUploadedTexture,
		kRawBufferRead,
		kOwnerPadding,
		kDepthAttachment,
		kInstructionHeap,
		kFrameInputs,
		kStencilAttachment
	};

	struct ResourceRange {
		void* ownerCpu;
		uint64_t ownerGpu;
		size_t byteSize;
		size_t mappingBytes;
		bool gpuWrites;
		ResourceKind kind;
		uint64_t sourceGpu;
		size_t sourceBytes;
		Analyzer::SourceLocation pointerLocation;
		Analyzer::SourceLocation sizeLocation;
		uint32_t sourceSizeValue;
	};

	typedef bool (*StageDepthPixels)(void*, const Depth::Attachment&,
		const ResourceRange&);

	// RCS-facing view of one immutable image. The batch begins at the image base
	// and occupies a GPU-read-only page range. Auxiliary resources are disjoint
	// page ranges in the same owner-only mapping. The render target and the
	// optional post-sync scratch slot are the only GPU-writable resources.
	// Keep the area, mappings, and root lease alive through retirement.
	struct OwnerImage {
		void* cpuBase;
		uint64_t gpuBase;
		size_t commandBytes;
		size_t commandMappingBytes;
		size_t imageBytes;
		size_t imageMappingBytes;
		uint64_t lifetimeToken;
		ResourceRange resources[kMaxResources];
		size_t resourceCount;
	};

	struct ShaderSpan {
		const IntelN100Gen12ShaderEffectPolicy::Analysis* effects;
		uint64_t gpuAddress;
		size_t byteSize;
		bool hasExactTrustedSpan;
	};

	typedef StagedTargetChain::SampledResourceView SampledResourceView;

	struct DualColorTargetProof {
		const Validator::Metadata* sceneTarget1;
		const SampledResourceView* rightPresentation;
	};

	struct SampledPayloadPlan {
		uint8_t bindingTableIndex;
		uint16_t surfaceRecord;
		uint16_t imageRecord;
		uint64_t sourceGpu;
		size_t byteSize;
		SampledResolver::OwnerRange owner;
		SampledSurfacePolicy::SurfaceState surface;
		SampledSurfacePolicy::SurfaceFootprint footprint;
		uint32_t surfaceBlockOffset;
		uint8_t surfaceBytes[SampledSurfacePolicy::kRenderSurfaceStateBytes];
	};

	struct SampledSamplerPlan {
		bool valid;
		uint8_t samplerIndex;
		uint16_t samplerRecord;
		uint16_t borderRecord;
		uint64_t samplerSourceGpu;
		uint64_t borderSourceGpu;
		uint32_t sourceBorderOffset;
		SampledResolver::OwnerRange samplerOwner;
		SampledResolver::OwnerRange borderOwner;
		SamplerPolicy::SamplerState sampler;
		uint8_t samplerBytes[SamplerPolicy::kSamplerStateBytes];
		uint8_t borderBytes[SamplerPolicy::kBorderColorStateBytes];
	};

	struct SampledPairPlan {
		uint8_t bindingTableIndex;
		uint8_t samplerIndex;
		uint8_t payloadIndex;
		uint8_t samplerPlanIndex;
	};

	struct SampledSnapshot {
		bool enabled;
		bool rectangleCopy;
		bool tiledReadback;
		bool shortLinearCopy;
		SampledResolver::Stage stage;
		size_t pairCount;
		size_t payloadCount;
		size_t samplerCount;
		size_t surfaceBlockBytes;
		size_t dynamicBlockBytes;
		uint32_t targetSurfaceBlockOffset;
		uint32_t vertexTableOffset;
		uint32_t pixelTableOffset;
		uint32_t sourceVertexBtp;
		uint32_t sourcePixelBtp;
		uint32_t sourceSamplerPointer;
		uint32_t dynamicSizeUnits;
		uint64_t dynamicSourceBase;
		SampledPairPlan pairs[kMaxSampledPairs];
		SampledPayloadPlan payloads[kMaxSampledPayloads];
		SampledSamplerPlan samplers[16];
	};

	struct PlannedSpan {
		size_t imageOffset;
		size_t logicalBytes;
		size_t mappingBytes;
		bool gpuWrites;
		ResourceKind kind;
		uint64_t sourceGpu;
		size_t sourceBytes;
		Analyzer::SourceLocation pointerLocation;
		Analyzer::SourceLocation sizeLocation;
		uint32_t sourceSizeValue;
		uint32_t vertexBinding;
	};

	struct DrawDynamicLayout {
		size_t bytes;
		uint32_t offsets[DrawDynamicPolicy::kCount];
		uint32_t pushOffsets[2][Analyzer::PushConstantPolicy::kSlotCount];
	};

	struct DrawPlan {
		uint64_t sourceCommandGpu;
		size_t commandBytes;
		size_t segmentCount;
		size_t commandMappingBytes;
		size_t imageBytes;
		size_t imageMappingBytes;
		size_t targetGpuAlignment;
		size_t spanCount;
		uint64_t instructionBase;
		uint64_t surfaceBase;
		uint64_t vertexKernel;
		uint64_t fragmentKernel;
		uint64_t tableAddress;
		uint64_t surfaceAddress;
		uint64_t targetAddress;
		size_t targetBytes;
		uint8_t bindingTableIndex;
		bool fragmentOnly;
		uint8_t entryBytes[sizeof(uint32_t)];
		uint8_t surfaceBytes[SurfacePolicy::kRenderSurfaceStateBytes];
		Analyzer::SourceLocations sourceLocations;
		bool indexed;
		Analyzer::IndexBufferSource indexBuffer;
		Geometry::Draw directDraw;
		Geometry::IndexSnapshotRange indexRange;
		Analyzer::SourceLocation firstIndexLocation;
		SampledSnapshot sampled;
		DrawDynamicLayout dynamic;
		PlannedSpan spans[kMaxResources];
	};

	// An inherited field must agree with the frozen source and every prior
	// relocation of the same command word.
	struct StagedCommandPatches {
		const uint32_t* source;
		uint32_t* destination;
		size_t bytes;
		// Larger streams use a separate bitmap to keep the kernel stack bounded.
		uint32_t local[(Analyzer::kLegacyDwords + 31) / 32];
		uint32_t* applied;

		StagedCommandPatches(const uint32_t* from, uint32_t* to, size_t size)
			: source(from), destination(to), bytes(size), local(), applied(local)
		{
			if (size > kMaxCommandBytes)
				applied = NULL;
			else if (size > Analyzer::kLegacyDwords * sizeof(uint32_t))
				applied = new(std::nothrow) uint32_t[(Analyzer::kMaxDwords + 31) / 32]();
		}

		~StagedCommandPatches()
		{
			if (applied != local)
				delete[] applied;
		}

		StagedCommandPatches(const StagedCommandPatches&) = delete;
		StagedCommandPatches& operator=(const StagedCommandPatches&) = delete;

		bool Matches(size_t i, uint32_t replacement) const
		{
			const bool used = (applied[i / 32] & (UINT32_C(1) << (i % 32))) != 0;
			return destination[i] == (used ? replacement : source[i]);
		}

		void Write(size_t i, uint32_t replacement)
		{
			applied[i / 32] |= UINT32_C(1) << (i % 32);
			destination[i] = replacement;
		}

		bool Word(const Analyzer::SourceLocation& site, uint32_t expected, uint32_t replacement)
		{
			if (applied == NULL || bytes > kMaxCommandBytes || !ValidLocation(site, bytes, 1)
				|| source[site.dwordOffset] != expected || !Matches(site.dwordOffset, replacement))
				return false;
			Write(site.dwordOffset, replacement);
			return true;
		}

		bool Address(const Analyzer::SourceLocation& site, uint64_t expected, uint64_t replacement)
		{
			uint64_t normalized = 0;
			const size_t i = site.dwordOffset;
			if (applied == NULL || bytes > kMaxCommandBytes || !ValidLocation(site, bytes, 2)
				|| !Analyzer::NormalizeBufferAddress(Read64(source, i), normalized)
				|| normalized != expected || !ValidGpuRange(replacement, 1)
				|| !Matches(i, (uint32_t)replacement) || !Matches(i + 1, (uint32_t)(replacement >> 32)))
				return false;
			Write(i, (uint32_t)replacement);
			Write(i + 1, (uint32_t)(replacement >> 32));
			return true;
		}

		bool Relative(const Analyzer::SourceLocation& site, uint64_t replacement, uint64_t expected)
		{
			return replacement <= UINT32_MAX && expected <= UINT32_MAX && (replacement & 63) == 0
				&& Word(site, (uint32_t)expected, (uint32_t)replacement);
		}

		bool Table(const Analyzer::SourceLocation& site, uint32_t expected, uint32_t replacement)
		{
			return (replacement & 31) == 0 && Word(site, expected, replacement);
		}
	};

	struct StagedOperationPlan {
		uint8_t vertexProgram;
		uint8_t fragmentProgram;
		uint8_t indexBuffer;
		uint8_t vertexFetch[Geometry::kMaxVertexBindings];
		// Two-pass plans bind each operation to an owner-image target span and,
		// for the final draw, the owner span produced by the first draw.
		uint8_t targetSpan;
		uint8_t secondaryTargetSpan;
		uint8_t sampledSourceSpan;
		uint8_t rawPayloadSpan;
		uint8_t dependencyMask;
		uint32_t bindingTableOffset;
		uint32_t vertexBindingTableOffset;
		uint32_t targetDescriptorOffset;
		uint32_t sampledDescriptorOffset;
		uint32_t rawDescriptorOffset;
		uint32_t samplerOffset;
		uint32_t borderOffset;
		uint32_t dynamicOffsets[DrawDynamicPolicy::kCount];
		uint32_t pushOffsets[2][Analyzer::PushConstantPolicy::kSlotCount];
	};

	// A resolved RAW view is operation-local. Its pointers refer to request-owned
	// preflight storage which must remain alive until the planner has copied the
	// proof and bytes into StagedRawBufferReadPlan.
	struct RawBufferReadView {
		uint8_t operationIndex;
		const RawBufferResolver::StageInput* input;
		const RawBufferResolver::Output* output;
		const uint8_t* staging;
		size_t stagingBytes;
	};

	struct StagedRawBufferReadPlan {
		uint64_t rootLease;
		uint64_t ticket;
		uint64_t shaderAddress;
		size_t shaderBytes;
		uint8_t shaderStage;
		uint8_t rawReadSendCount;
		uint16_t rawReadBtiMask;
		uint64_t entryAddress;
		uint64_t descriptorAddress;
		uint64_t payloadAddress;
		uint8_t operationIndex;
		uint32_t bindingTablePointerOffset;
		Geometry::IndexSnapshotRange indexRange;
		RawBufferResolver::OwnerRange entryOwner;
		RawBufferResolver::OwnerRange descriptorOwner;
		RawBufferResolver::OwnerRange payloadOwner;
		uint8_t staging[RawBufferResolver::kStagingBytes];
	};

	struct StagedDependencyPlan {
		uint8_t producerOperation;
		uint8_t consumerOperation;
		uint8_t resourceSpan;
		Analyzer::SourceLocation flush;
		Analyzer::SourceLocation invalidate;
	};

	struct StagedDrawPlan {
		// Three scene geometries can each depend on the preceding color and
		// depth writes, followed by presentation and an optional readback.
		static const size_t kTwoPassDependencyCount = 9;
		static const uint8_t kNoStagedSpan = UINT8_MAX;

		uint64_t sourceCommandGpu;
		size_t commandBytes;
		size_t commandMappingBytes;
		size_t imageBytes;
		size_t imageMappingBytes;
		size_t targetGpuAlignment;
		size_t spanCount;
		uint8_t surfaceHeap;
		uint8_t dynamicHeap;
		uint8_t attachment;
		uint8_t readback;
		uint8_t linearReadback;
		uint8_t secondaryAttachment;
		uint8_t depth;
		uint8_t scratch;
		uint8_t uploadSource;
		uint8_t uploadedTexture;
		uint8_t sceneInputTexture;
		bool twoPass;
		uint64_t rawTicket;
		uint8_t sampledBindingTableIndex;
		uint8_t sampledSamplerIndex;
		uint32_t attachmentDescriptorOffset;
		uint32_t sceneDrawDescriptorOffset;
		uint32_t secondaryClearDescriptorOffset;
		uint32_t secondaryDrawDescriptorOffset;
		uint32_t rightPresentDescriptorOffset;
		uint32_t presentClearDescriptorOffset;
		uint32_t readbackDescriptorOffset;
		uint32_t linearReadbackDescriptorOffset;
		uint32_t sampledPresentDescriptorOffset;
		uint32_t uploadSourceDescriptorOffset;
		uint32_t uploadTargetDescriptorOffset;
		uint32_t sampledTextureDescriptorOffset;
		uint32_t sceneInputTextureDescriptorOffset;
		uint32_t cpsOffset;
		size_t dependencyCount;
		StagedDependencyPlan dependencies[kTwoPassDependencyCount];
		Analyzer::SourceLocation completionFlush;
		Analyzer::SourceLocation terminalDisable;
		SampledSnapshot sampled;
		StagedRawBufferReadPlan rawReads[Analyzer::StagedDrawAnalysis::kMaxOperationCount];
		SampledSnapshot sceneInputSampled;
		SampledSnapshot secondarySampled;
		SampledSamplerPlan readbackSampler;
		uint8_t sampledPresentBytes[SurfacePolicy::kRenderSurfaceStateBytes];
		StagedOperationPlan operations[Analyzer::StagedDrawAnalysis::kMaxOperationCount];
		PlannedSpan spans[kMaxResources];
	};

	static bool RawBufferReadViewPresent(const RawBufferReadView& view)
	{
		return view.input != NULL || view.output != NULL || view.staging != NULL
			|| view.stagingBytes != 0 || view.operationIndex != 0;
	}

	static bool RawOwnerRangeMatches(const RawBufferResolver::OwnerRange& owner,
		uint64_t address, size_t bytes)
	{
		return owner.handle != 0 && owner.clientOwned
			&& owner.allocationBase < kGpuAddressLimitExclusive
			&& owner.allocationBytes != 0
			&& owner.allocationBytes <= kGpuAddressLimitExclusive - owner.allocationBase
			&& address >= owner.allocationBase
			&& address < kGpuAddressLimitExclusive
			&& owner.requestedAddress == address && owner.requestedBytes == bytes
			&& owner.offset == address - owner.allocationBase
			&& owner.offset <= owner.allocationBytes
			&& bytes <= owner.allocationBytes - owner.offset;
	}

	static uint32_t RawReadDword(const uint8_t* bytes)
	{
		return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8)
			| ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
	}

	static bool ValidateRm006RawSourceProof(const StagedRawBufferReadPlan& raw,
		size_t operationIndex, size_t surfaceHeapBytes)
	{
		if (raw.operationIndex != operationIndex || operationIndex < 2
			|| operationIndex > 4 || raw.rootLease == 0 || raw.ticket == 0
			|| raw.payloadAddress == 0 || (raw.bindingTablePointerOffset & 31) != 0
			|| raw.bindingTablePointerOffset > surfaceHeapBytes
			|| 4 * sizeof(uint32_t) > surfaceHeapBytes
				- raw.bindingTablePointerOffset)
			return false;
		const uint64_t entryRelativeBytes = uint64_t(raw.bindingTablePointerOffset)
			+ 3 * sizeof(uint32_t);
		if (raw.entryAddress < entryRelativeBytes)
			return false;
		const uint64_t surfaceBase = raw.entryAddress - entryRelativeBytes;
		const uint32_t relativeDescriptor = RawReadDword(raw.staging)
			& UINT32_C(0xffffffc0);
		if (surfaceBase >= CopyLayoutPolicy::kGpuAddressLimit
			|| relativeDescriptor > CopyLayoutPolicy::kGpuAddressLimit - surfaceBase
			|| surfaceBase + relativeDescriptor != raw.descriptorAddress
			|| !ValidGpuRange(raw.entryAddress, 4)
			|| !ValidGpuRange(raw.descriptorAddress, 64)
			|| !ValidGpuRange(raw.payloadAddress, 48)
			|| !RawOwnerRangeMatches(raw.entryOwner, raw.entryAddress, 4)
			|| !RawOwnerRangeMatches(raw.descriptorOwner, raw.descriptorAddress, 64)
			|| !RawOwnerRangeMatches(raw.payloadOwner, raw.payloadAddress, 48)
			|| RangesOverlap(raw.entryAddress, 4, raw.descriptorAddress, 64)
			|| RangesOverlap(raw.entryAddress, 4, raw.payloadAddress, 48)
			|| RangesOverlap(raw.descriptorAddress, 64, raw.payloadAddress, 48))
			return false;
		CopyLayoutPolicy::SurfaceRead sourceRead = {};
		return CopyLayoutPolicy::DecodeRm006RawTransformView(
				raw.staging + 4, 64, sourceRead)
			&& sourceRead.baseAddress == raw.payloadAddress
			&& sourceRead.requiredBytes == 48
			&& CopyLayoutPolicy::ValidateAllocation(sourceRead,
				raw.payloadOwner.allocationBase,
				raw.payloadOwner.allocationBytes);
	}

	static bool RawOwnerRangeIsClear(const RawBufferResolver::OwnerRange& owner)
	{
		return owner.handle == 0 && !owner.clientOwned && owner.allocationBase == 0
			&& owner.allocationBytes == 0 && owner.requestedAddress == 0
			&& owner.requestedBytes == 0 && owner.offset == 0;
	}

	static bool StagedRawBufferReadPlanIsClear(const StagedRawBufferReadPlan& plan)
	{
		if (plan.rootLease != 0 || plan.ticket != 0 || plan.shaderAddress != 0
			|| plan.shaderBytes != 0 || plan.shaderStage != 0
			|| plan.rawReadSendCount != 0 || plan.rawReadBtiMask != 0
			|| plan.entryAddress != 0 || plan.descriptorAddress != 0
			|| plan.payloadAddress != 0 || plan.operationIndex != 0
			|| plan.bindingTablePointerOffset != 0
			|| plan.indexRange.gpuAddress != 0 || plan.indexRange.byteSize != 0
			|| !RawOwnerRangeIsClear(plan.entryOwner)
			|| !RawOwnerRangeIsClear(plan.descriptorOwner)
			|| !RawOwnerRangeIsClear(plan.payloadOwner))
			return false;
		for (size_t i = 0; i < sizeof(plan.staging); ++i) {
			if (plan.staging[i] != 0)
				return false;
		}
		return true;
	}

	static bool ValidateRawBufferReadView(const RawBufferReadView* view,
		const ShaderSpan& shader, const Analyzer::DrawStateSnapshot& draw,
		size_t operationIndex, uint64_t expectedLease, uint64_t expectedTicket,
		StagedRawBufferReadPlan& result)
	{
		using Resolver = RawBufferResolver;
		static const uint32_t kExpectedBtpOffsets[] = {UINT32_C(0x40),
			UINT32_C(0x80), UINT32_C(0xa0)};
		if (operationIndex < 2 || operationIndex > 4 || view == NULL
			|| view->input == NULL || view->output == NULL || view->staging == NULL
			|| view->stagingBytes < Resolver::kStagingBytes
			|| view->operationIndex != operationIndex || !shader.hasExactTrustedSpan
			|| shader.effects == NULL || shader.gpuAddress == 0 || shader.byteSize == 0)
			return false;
		const auto& input = *view->input;
		const auto& output = *view->output;
		const auto& vertex = draw.renderStages.vertex;
		Geometry::IndexSnapshotRange checkedIndexRange = {};
		if (shader.effects->stage != IntelN100Gen12ShaderEffectPolicy::kVertexStage
			|| shader.effects->vertexRawReadSendCount != 3
			|| shader.effects->vertexRawReadBtiMask != (UINT16_C(1) << 3)
			|| input.shader != shader.effects || !vertex.stateKnown || !vertex.enabled
			|| !vertex.simd8DispatchEnabled || !input.vertexStageActive
			|| input.operationIndex != operationIndex
			|| output.operationIndex != operationIndex
			|| expectedLease == 0 || expectedTicket == 0
			|| input.rootLease != expectedLease || input.ticket != expectedTicket
			|| output.rootLease != input.rootLease || output.ticket != input.ticket
			|| !input.surfaceStateBaseKnown || !input.bindingTablePointerKnown
			|| !input.bindingTableEntryCountKnown || input.bindingTableEntryCount <= 3
			|| (draw.stateBaseAddress.knownBaseMask
				& Analyzer::StateBaseAddressState::kSurfaceStateBase) == 0
			|| input.surfaceStateBase != draw.stateBaseAddress.values.surfaceState.address
			|| input.bindingTablePointerOffset != vertex.bindingTablePointerOffset
			|| input.bindingTablePointerOffset != kExpectedBtpOffsets[operationIndex - 2]
			|| input.bindingTableEntryCount != vertex.bindingTableEntryCount
			|| input.btpAlignmentBytes != 32
			|| !vertex.bindingTablePointerKnown
			|| !draw.stateBaseAddress.MatchesInstructionAddress(
				vertex.kernelStartPointer, shader.gpuAddress)
			|| !draw.indexBuffer.valid
			|| draw.indexBuffer.buffer.indexSize != sizeof(uint16_t)
			|| Geometry::GetIndexSnapshotRange(draw.directDraw,
				&draw.indexBuffer.buffer, checkedIndexRange) != Geometry::Success
			|| checkedIndexRange.gpuAddress != draw.indexRange.gpuAddress
			|| checkedIndexRange.byteSize != draw.indexRange.byteSize
			|| checkedIndexRange.byteSize != 6762 * sizeof(uint16_t))
			return false;

		uint64_t expectedEntry;
		const uint64_t entryOffset = (uint64_t)input.bindingTablePointerOffset + 12;
		if (input.surfaceStateBase > UINT64_MAX - entryOffset)
			return false;
		expectedEntry = input.surfaceStateBase + entryOffset;
		const uint32_t entry = RawReadDword(view->staging);
		uint64_t expectedDescriptor;
		if (output.bindingEntryAddress != expectedEntry || entry == 0
			|| (entry & UINT32_C(0x3f)) != 0
			|| input.surfaceStateBase > UINT64_MAX - (entry & UINT32_C(0xffffffc0)))
			return false;
		expectedDescriptor = input.surfaceStateBase + (entry & UINT32_C(0xffffffc0));
		if (output.descriptorAddress != expectedDescriptor
			|| output.bindingEntryOffset != 0 || output.descriptorOffset != 4
			|| output.payloadOffset != 68
			|| output.stagedBytes != Resolver::kStagingBytes
			|| !RawOwnerRangeMatches(output.bindingEntryOwner, expectedEntry, 4)
			|| !RawOwnerRangeMatches(output.descriptorOwner, expectedDescriptor, 64)
			|| !RawOwnerRangeMatches(output.payloadOwner, output.payloadAddress, 48))
			return false;
		const uint8_t* descriptor = view->staging + 4;
		CopyLayoutPolicy::SurfaceRead read = {};
		if (!CopyLayoutPolicy::DecodeRm006RawTransformView(descriptor, 64, read)
			|| read.baseAddress != output.payloadAddress || read.requiredBytes != 48
			|| !CopyLayoutPolicy::ValidateAllocation(read,
				output.payloadOwner.allocationBase,
				output.payloadOwner.allocationBytes)
			|| !ValidGpuRange(expectedEntry, 4)
			|| !ValidGpuRange(expectedDescriptor, 64)
			|| !ValidGpuRange(output.payloadAddress, 48)
			|| RangesOverlap(expectedEntry, 4, expectedDescriptor, 64)
			|| RangesOverlap(expectedEntry, 4, output.payloadAddress, 48)
			|| RangesOverlap(expectedDescriptor, 64, output.payloadAddress, 48))
			return false;

		result = {};
		result.rootLease = input.rootLease;
		result.ticket = input.ticket;
		result.shaderAddress = shader.gpuAddress;
		result.shaderBytes = shader.byteSize;
		result.shaderStage = (uint8_t)shader.effects->stage;
		result.rawReadSendCount = (uint8_t)shader.effects->vertexRawReadSendCount;
		result.rawReadBtiMask = shader.effects->vertexRawReadBtiMask;
		result.entryAddress = expectedEntry;
		result.descriptorAddress = expectedDescriptor;
		result.payloadAddress = output.payloadAddress;
		result.operationIndex = (uint8_t)operationIndex;
		result.bindingTablePointerOffset = input.bindingTablePointerOffset;
		result.indexRange = checkedIndexRange;
		result.entryOwner = output.bindingEntryOwner;
		result.descriptorOwner = output.descriptorOwner;
		result.payloadOwner = output.payloadOwner;
		memcpy(result.staging, view->staging, sizeof(result.staging));
		return true;
	}

	// RM006's bounded owner-planning slice accepts exactly three indexed sphere
	// operation-local RAW reads. It records proofs only; this helper does not add
	// spans, relocate descriptors, or make the execution-image builder admit the
	// scene until those steps have their own complete validation.
	static bool PlanRm006RawBufferReads(
		const Analyzer::StagedDrawAnalysis& staged,
		const ShaderSpan (&vertexShaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const RawBufferReadView* views,
		uint64_t rootLease, uint64_t ticket, StagedDrawPlan& plan)
	{
		if (!staged.twoPass || !staged.sceneDepthClear
			|| staged.additionalSceneDraws != 2 || staged.count != 7
			|| staged.ExpectedCount() != 7 || rootLease == 0 || ticket == 0
			|| views == NULL
			|| plan.rawTicket != 0)
			return false;
		for (size_t i = 0; i < Analyzer::StagedDrawAnalysis::kMaxOperationCount; ++i) {
			const auto& old = plan.rawReads[i];
			if (!StagedRawBufferReadPlanIsClear(old))
				return false;
			if ((i < 2 || i > 4) && RawBufferReadViewPresent(views[i]))
				return false;
		}
		for (size_t i = 0; i < staged.count; ++i) {
			const bool sceneSphere = i >= 2 && i <= 4;
			if (!sceneSphere) {
				continue;
			}
			const auto& draw = staged.operations[i];
			if (!draw.captured || !draw.singleDirectDraw || !draw.indexed
				|| draw.directDraw.indexCount != 6762
				|| !ValidateRawBufferReadView(&views[i], vertexShaders[i], draw,
					i, rootLease, ticket, plan.rawReads[i]))
				goto fail;
			if (plan.rawTicket != 0 && plan.rawTicket != plan.rawReads[i].ticket)
				goto fail;
			plan.rawTicket = plan.rawReads[i].ticket;
			for (size_t prior = 2; prior < i; ++prior) {
				const auto& old = plan.rawReads[prior];
				const auto& current = plan.rawReads[i];
				if (RangesOverlap(old.entryAddress, 4, current.entryAddress, 4)
					|| RangesOverlap(old.entryAddress, 4,
						current.descriptorAddress, 64)
					|| RangesOverlap(old.entryAddress, 4,
						current.payloadAddress, 48)
					|| RangesOverlap(old.descriptorAddress, 64,
						current.entryAddress, 4)
					|| RangesOverlap(old.descriptorAddress, 64,
						current.descriptorAddress, 64)
					|| RangesOverlap(old.descriptorAddress, 64,
						current.payloadAddress, 48)
					|| RangesOverlap(old.payloadAddress, 48,
						current.entryAddress, 4)
					|| RangesOverlap(old.payloadAddress, 48,
						current.descriptorAddress, 64)
					|| RangesOverlap(old.payloadAddress, 48,
						current.payloadAddress, 48)
					|| RangesOverlap(old.indexRange.gpuAddress, old.indexRange.byteSize,
						current.indexRange.gpuAddress, current.indexRange.byteSize))
					goto fail;
			}
		}
		if (plan.rawTicket != ticket)
			goto fail;
		return true;

	fail:
		for (size_t i = 0; i < Analyzer::StagedDrawAnalysis::kMaxOperationCount; ++i)
			plan.rawReads[i] = {};
		plan.rawTicket = 0;
		return false;
	}

	// Append the three immutable 48-byte transform payloads after the caller's
	// already planned image ranges. The vertex tables remain operation-local at
	// the captured BTP offsets; descriptors are placed in a disjoint aligned tail
	// of the owner surface heap. This only plans ranges and never opens Build.
	static bool Rm006AccumulateDescriptorUse(uint32_t offset, size_t bytes,
		size_t surfaceHeapBytes, size_t& end)
	{
		if (offset == 0)
			return true;
		if ((offset & 63) != 0 || offset > surfaceHeapBytes
			|| bytes > surfaceHeapBytes - offset)
			return false;
		if (size_t(offset) + bytes > end)
			end = size_t(offset) + bytes;
		return true;
	}

	static bool Rm006RawDescriptorBase(
		const Analyzer::StagedDrawAnalysis& staged, const StagedDrawPlan& plan,
		size_t surfaceHeapBytes, uint32_t& firstRawDescriptorOffset)
	{
		if (plan.sampled.payloadCount > kMaxSampledPayloads
			|| staged.count != 7 || plan.spanCount == 0
			|| plan.spanCount > kMaxResources
			|| plan.surfaceHeap == 0 || plan.surfaceHeap >= plan.spanCount
			|| plan.spans[plan.surfaceHeap].kind != kSurfaceState)
			return false;
		size_t tableEnd = 0;
		size_t descriptorEnd = 0;
		const auto addTable = [&](uint32_t offset, size_t entries) {
			if (entries == 0)
				return true;
			if (entries > SIZE_MAX / sizeof(uint32_t))
				return false;
			const size_t bytes = entries * sizeof(uint32_t);
			if (offset > surfaceHeapBytes || bytes > surfaceHeapBytes - offset)
				return false;
			if (size_t(offset) + bytes > tableEnd)
				tableEnd = size_t(offset) + bytes;
			return true;
		};
		for (size_t i = 0; i < staged.count; ++i) {
			const auto& draw = staged.operations[i];
			const auto& operation = plan.operations[i];
			if (!addTable(operation.bindingTableOffset,
					draw.renderStages.pixel.bindingTableEntryCount)
				|| (draw.renderStages.vertex.enabled
					&& !addTable(draw.renderStages.vertex.bindingTablePointerOffset,
						draw.renderStages.vertex.bindingTableEntryCount)))
				return false;
			const uint32_t descriptors[] = {operation.targetDescriptorOffset,
				operation.sampledDescriptorOffset,
				operation.rawDescriptorOffset};
			for (uint32_t offset : descriptors) {
				if (!Rm006AccumulateDescriptorUse(offset,
						CopyLayoutPolicy::kSurfaceStateBytes, surfaceHeapBytes,
						descriptorEnd))
					return false;
			}
		}
		const uint32_t fixedDescriptors[] = {plan.attachmentDescriptorOffset,
			plan.sceneDrawDescriptorOffset, plan.presentClearDescriptorOffset,
			plan.readbackDescriptorOffset, plan.linearReadbackDescriptorOffset,
			plan.sampledPresentDescriptorOffset, plan.uploadSourceDescriptorOffset,
			plan.uploadTargetDescriptorOffset, plan.sampledTextureDescriptorOffset};
		for (uint32_t offset : fixedDescriptors) {
			if (!Rm006AccumulateDescriptorUse(offset,
					CopyLayoutPolicy::kSurfaceStateBytes, surfaceHeapBytes,
					descriptorEnd))
				return false;
		}
		if (plan.sampled.surfaceBlockBytes > surfaceHeapBytes)
			return false;
		if (plan.sampled.surfaceBlockBytes > descriptorEnd)
			descriptorEnd = plan.sampled.surfaceBlockBytes;
		for (size_t i = 0; i < plan.sampled.payloadCount; ++i) {
			if (!Rm006AccumulateDescriptorUse(plan.sampled.payloads[i].surfaceBlockOffset,
					CopyLayoutPolicy::kSurfaceStateBytes, surfaceHeapBytes,
					descriptorEnd))
				return false;
		}
		if (!Rm006AccumulateDescriptorUse(plan.sampled.targetSurfaceBlockOffset,
				CopyLayoutPolicy::kSurfaceStateBytes, surfaceHeapBytes, descriptorEnd))
			return false;
		size_t base = tableEnd > descriptorEnd ? tableEnd : descriptorEnd;
		if (!Align(base, 64, base) || base > UINT32_MAX
			|| base > surfaceHeapBytes
			|| 3 * CopyLayoutPolicy::kSurfaceStateBytes > surfaceHeapBytes - base)
			return false;
		firstRawDescriptorOffset = (uint32_t)base;
		return true;
	}

	static bool PlanRm006RawRelocations(
		const Analyzer::StagedDrawAnalysis& staged,
		const ShaderSpan (&vertexShaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		size_t surfaceHeapBytes, uint64_t expectedLease, uint64_t expectedTicket,
		StagedDrawPlan& plan)
	{
		static const size_t kSphereCount = 3;
		static const uint8_t kSphereOperations[kSphereCount] = {2, 3, 4};
		const size_t savedSpanCount = plan.spanCount;
		const size_t savedImageBytes = plan.imageBytes;
		const size_t savedImageMappingBytes = plan.imageMappingBytes;
		size_t cursor = savedImageBytes;
		uint8_t payloadSpans[kSphereCount] = {};
		uint32_t descriptorOffsets[kSphereCount] = {};
		uint32_t firstRawDescriptorOffset = 0;
		size_t surfaceUsedBytes = 0;
		if (!staged.twoPass || !staged.sceneDepthClear
			|| staged.additionalSceneDraws != 2 || staged.count != 7
			|| expectedLease == 0 || expectedTicket == 0
			|| plan.spanCount > kMaxResources
			|| plan.rawTicket != expectedTicket || plan.surfaceHeap >= plan.spanCount
			|| plan.spans[plan.surfaceHeap].kind != kSurfaceState
			|| plan.spans[plan.surfaceHeap].gpuWrites
			|| surfaceHeapBytes > plan.spans[plan.surfaceHeap].logicalBytes
			|| savedImageBytes != savedImageMappingBytes
			|| (savedImageBytes & 4095) != 0
			|| !Rm006RawDescriptorBase(staged, plan, surfaceHeapBytes,
				firstRawDescriptorOffset))
			return false;
		for (size_t n = 0; n < kSphereCount; ++n) {
			const size_t operationIndex = kSphereOperations[n];
			const auto& raw = plan.rawReads[operationIndex];
			const auto& draw = staged.operations[operationIndex];
			const auto& shader = vertexShaders[operationIndex];
			const auto& operation = plan.operations[operationIndex];
			const size_t tableOffset = raw.bindingTablePointerOffset;
			if (raw.operationIndex != operationIndex || raw.rootLease == 0
				|| raw.rootLease != expectedLease || raw.ticket != expectedTicket
				|| raw.payloadAddress == 0 || !shader.hasExactTrustedSpan
				|| shader.effects == NULL || shader.gpuAddress != raw.shaderAddress
				|| shader.byteSize != raw.shaderBytes
				|| shader.effects->stage != raw.shaderStage
				|| shader.effects->vertexRawReadSendCount != raw.rawReadSendCount
				|| shader.effects->vertexRawReadBtiMask != raw.rawReadBtiMask
				|| raw.shaderStage != IntelN100Gen12ShaderEffectPolicy::kVertexStage
				|| raw.rawReadSendCount != 3
				|| raw.rawReadBtiMask != (UINT16_C(1) << 3)
				|| raw.indexRange.gpuAddress != draw.indexRange.gpuAddress
				|| raw.indexRange.byteSize != draw.indexRange.byteSize
				|| operation.rawPayloadSpan != 0 || operation.rawDescriptorOffset != 0
				|| operation.vertexBindingTableOffset != 0
				|| !draw.sourceLocations.vertexBindingTablePointer.valid
				|| !draw.renderStages.vertex.bindingTablePointerKnown
				|| draw.renderStages.vertex.bindingTablePointerOffset != tableOffset
				|| (tableOffset & 31) != 0 || tableOffset > firstRawDescriptorOffset
				|| 4 * sizeof(uint32_t) > firstRawDescriptorOffset - tableOffset
				|| tableOffset > surfaceHeapBytes
				|| 4 * sizeof(uint32_t) > surfaceHeapBytes - tableOffset)
				goto fail;
			for (size_t prior = 0; prior < n; ++prior) {
				const size_t priorTable = plan.rawReads[kSphereOperations[prior]]
					.bindingTablePointerOffset;
				if (RangesOverlap(tableOffset, 4 * sizeof(uint32_t), priorTable,
						4 * sizeof(uint32_t)))
					goto fail;
			}
			const size_t descriptorOffset = (size_t)firstRawDescriptorOffset
				+ n * CopyLayoutPolicy::kSurfaceStateBytes;
			if (descriptorOffset > UINT32_MAX)
				goto fail;
			descriptorOffsets[n] = (uint32_t)descriptorOffset;
		}
		for (size_t n = 0; n < kSphereCount; ++n) {
			const size_t operationIndex = kSphereOperations[n];
			const auto& raw = plan.rawReads[operationIndex];
			const size_t spanIndex = plan.spanCount;
			if (spanIndex > UINT8_MAX
				|| !AddPlannedSpan(plan, raw.payloadAddress, 48, 48, false,
					kRawBufferRead, 4096, cursor))
				goto fail;
			payloadSpans[n] = (uint8_t)spanIndex;
		}
		if (!PlanSourcesDisjoint(plan))
			goto fail;
		surfaceUsedBytes = descriptorOffsets[kSphereCount - 1]
			+ CopyLayoutPolicy::kSurfaceStateBytes;
		if (surfaceUsedBytes > plan.spans[plan.surfaceHeap].mappingBytes)
			goto fail;
		for (size_t n = 0; n < kSphereCount; ++n) {
			const size_t operationIndex = kSphereOperations[n];
			StagedOperationPlan& operation = plan.operations[operationIndex];
			operation.rawPayloadSpan = payloadSpans[n];
			operation.rawDescriptorOffset = descriptorOffsets[n];
			operation.vertexBindingTableOffset =
				plan.rawReads[operationIndex].bindingTablePointerOffset;
		}
		plan.sampled.surfaceBlockBytes = surfaceUsedBytes;
		plan.spans[plan.surfaceHeap].logicalBytes = surfaceUsedBytes;
		// The VM requires the logical extent to end at the final payload,
		// while the mapping includes the remainder of its backing page.
		plan.imageBytes = plan.spans[plan.spanCount - 1].imageOffset
			+ plan.spans[plan.spanCount - 1].logicalBytes;
		plan.imageMappingBytes = cursor;
		return true;

	fail:
		while (plan.spanCount > savedSpanCount)
			plan.spans[--plan.spanCount] = {};
		plan.imageBytes = savedImageBytes;
		plan.imageMappingBytes = savedImageMappingBytes;
		return false;
	}

	// Copy only from the operation's frozen resolver staging, never from the
	// mutable client mapping. The destination is derived from and validated
	// against the OwnerImage and PlannedSpan, so callers cannot redirect a write.
	static bool CopyRm006FrozenRawPayload(OwnerImage& image,
		const StagedDrawPlan& plan, size_t operationIndex, uint64_t rootLease,
		uint64_t ticket)
	{
		if (operationIndex < 2 || operationIndex > 4 || rootLease == 0
			|| ticket == 0 || plan.rawTicket != ticket
			|| plan.spanCount > kMaxResources)
			return false;
		const auto& raw = plan.rawReads[operationIndex];
		const auto& operation = plan.operations[operationIndex];
		if (raw.operationIndex != operationIndex || raw.rootLease != rootLease
			|| raw.ticket != ticket || operation.rawPayloadSpan == 0
			|| operation.rawPayloadSpan >= plan.spanCount
			|| operation.rawPayloadSpan >= kMaxResources)
			return false;
		const PlannedSpan& span = plan.spans[operation.rawPayloadSpan];
		// OwnerRange is the immutable proof copied from the lease-bound resolver;
		// callback-level handle authenticity must be checked against the session VM
		// when that proof is created. Here validate its interval and the plan links.
		if (operation.indexBuffer == 0 || operation.indexBuffer >= plan.spanCount
			|| plan.spans[operation.indexBuffer].kind != kIndexBuffer
			|| plan.spans[operation.indexBuffer].gpuWrites
			|| plan.spans[operation.indexBuffer].sourceGpu != raw.indexRange.gpuAddress
			|| plan.spans[operation.indexBuffer].sourceBytes != raw.indexRange.byteSize
			|| plan.spans[operation.indexBuffer].logicalBytes != raw.indexRange.byteSize
			|| plan.surfaceHeap == 0 || plan.surfaceHeap >= plan.spanCount
			|| plan.spans[plan.surfaceHeap].kind != kSurfaceState
			|| operation.rawDescriptorOffset == 0
			|| (operation.rawDescriptorOffset & 63) != 0
			|| operation.vertexBindingTableOffset != raw.bindingTablePointerOffset
			|| (operation.vertexBindingTableOffset & 31) != 0
			|| operation.rawDescriptorOffset > plan.spans[plan.surfaceHeap].logicalBytes
			|| 64 > plan.spans[plan.surfaceHeap].logicalBytes
				- operation.rawDescriptorOffset
			|| operation.vertexBindingTableOffset
				> plan.spans[plan.surfaceHeap].logicalBytes
			|| 16 > plan.spans[plan.surfaceHeap].logicalBytes
				- operation.vertexBindingTableOffset)
			return false;
		if (!ValidateRm006OwnerSpan(image, plan, operation.rawPayloadSpan,
				kRawBufferRead, rootLease)
			|| span.kind != kRawBufferRead || span.gpuWrites
			|| span.sourceGpu != raw.payloadAddress || span.sourceBytes != 48
			|| span.logicalBytes != 48 || span.mappingBytes != 4096
			|| !RawOwnerRangeMatches(raw.payloadOwner, raw.payloadAddress, 48)
			|| operation.vertexBindingTableOffset != raw.bindingTablePointerOffset
			|| (raw.bindingTablePointerOffset & 31) != 0
			|| raw.shaderAddress == 0 || raw.shaderBytes == 0
			|| raw.shaderStage != IntelN100Gen12ShaderEffectPolicy::kVertexStage
			|| raw.rawReadSendCount != 3
			|| raw.rawReadBtiMask != (UINT16_C(1) << 3)
			|| raw.indexRange.byteSize != 6762 * sizeof(uint16_t)
			|| !ValidGpuRange(raw.indexRange.gpuAddress, raw.indexRange.byteSize))
			return false;
		for (size_t other = 2; other <= 4; ++other) {
			if (other != operationIndex
				&& plan.operations[other].rawPayloadSpan == operation.rawPayloadSpan)
				return false;
		}
		const uint64_t btpRelativeBytes = uint64_t(raw.bindingTablePointerOffset)
			+ 3 * sizeof(uint32_t);
		if (raw.entryAddress < btpRelativeBytes)
			return false;
		const uint64_t surfaceBase = raw.entryAddress - btpRelativeBytes;
		const uint32_t relativeDescriptor = RawReadDword(raw.staging)
			& UINT32_C(0xffffffc0);
		if (surfaceBase >= CopyLayoutPolicy::kGpuAddressLimit
			|| relativeDescriptor > CopyLayoutPolicy::kGpuAddressLimit - surfaceBase
			|| surfaceBase + relativeDescriptor != raw.descriptorAddress
			|| raw.descriptorOwner.requestedAddress != raw.descriptorAddress
			|| !RawOwnerRangeMatches(raw.entryOwner, raw.entryAddress, 4)
			|| !RawOwnerRangeMatches(raw.descriptorOwner, raw.descriptorAddress, 64))
			return false;
		CopyLayoutPolicy::SurfaceRead read = {};
		if (!CopyLayoutPolicy::DecodeRm006RawTransformView(raw.staging + 4, 64, read)
			|| read.baseAddress != raw.payloadAddress || read.requiredBytes != 48
			|| !CopyLayoutPolicy::ValidateAllocation(read,
				raw.payloadOwner.allocationBase,
				raw.payloadOwner.allocationBytes))
			return false;
		ResourceRange& destination = image.resources[operation.rawPayloadSpan - 1];
		if (RangesOverlap((uintptr_t)destination.ownerCpu, span.mappingBytes,
				(uintptr_t)raw.staging, sizeof(raw.staging)))
			return false;
		// Every rejection above precedes mutation. Zero the complete planned
		// mapping so its padding is deterministic, then install the frozen bytes.
		memset(destination.ownerCpu, 0, span.mappingBytes);
		memcpy(destination.ownerCpu, raw.staging + 68, 48);
		return true;
	}

	// Validate an image resource's complete identity against the plan before
	// dereferencing ownerCpu. The owner mapping is the only backing authority;
	// aliases, mismatched access, or altered range metadata fail closed.
	static bool ValidateRm006OwnerSpan(const OwnerImage& image,
		const StagedDrawPlan& plan, uint8_t spanIndex, ResourceKind expectedKind,
		uint64_t expectedLease)
	{
		if (expectedLease == 0 || image.lifetimeToken != expectedLease
			|| image.cpuBase == NULL || image.gpuBase == 0
			|| plan.spanCount < 2 || plan.spanCount > kMaxResources
			|| image.resourceCount != plan.spanCount - 1
			|| image.resourceCount >= kMaxResources
			|| spanIndex == 0 || spanIndex >= plan.spanCount
			|| spanIndex > image.resourceCount
			|| image.imageBytes != plan.imageBytes
			|| image.imageMappingBytes != plan.imageMappingBytes
			|| image.imageBytes == 0 || image.imageBytes > image.imageMappingBytes
			|| !ValidGpuRange(image.gpuBase, image.imageMappingBytes))
			return false;
		const uintptr_t cpuBase = (uintptr_t)image.cpuBase;
		if (cpuBase == 0 || image.imageMappingBytes > UINTPTR_MAX - cpuBase)
			return false;
		const PlannedSpan& span = plan.spans[spanIndex];
		if (span.kind != expectedKind || span.imageOffset > image.imageMappingBytes
			|| span.mappingBytes == 0
			|| span.mappingBytes > image.imageMappingBytes - span.imageOffset
			|| span.logicalBytes == 0 || span.logicalBytes > span.mappingBytes
			|| span.imageOffset > UINTPTR_MAX - cpuBase
			|| span.imageOffset > kGpuAddressLimitExclusive - image.gpuBase)
			return false;
		const ResourceRange& resource = image.resources[spanIndex - 1];
		const uint64_t expectedGpu = image.gpuBase + span.imageOffset;
		const uintptr_t expectedCpu = cpuBase + span.imageOffset;
		return resource.ownerCpu == (void*)expectedCpu
			&& resource.ownerGpu == expectedGpu
			&& resource.byteSize == span.logicalBytes
			&& resource.mappingBytes == span.mappingBytes
			&& resource.gpuWrites == span.gpuWrites
			&& resource.kind == span.kind
			&& resource.sourceGpu == span.sourceGpu
			&& resource.sourceBytes == span.sourceBytes;
	}

	static bool ValidateRm006RawRelocations(const OwnerImage& image,
		const Analyzer::StagedDrawAnalysis& staged,
		const ShaderSpan (&vertexShaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const StagedDrawPlan& plan, uint64_t rootLease, uint64_t ticket)
	{
		if (plan.rawTicket != ticket || rootLease == 0 || ticket == 0
			|| !staged.twoPass || !staged.sceneDepthClear
			|| staged.additionalSceneDraws != 2 || staged.count != 7
			|| staged.ExpectedCount() != 7 || plan.spanCount < 5
			|| plan.spanCount > kMaxResources || plan.surfaceHeap == 0
			|| plan.surfaceHeap >= plan.spanCount
			|| image.resourceCount != plan.spanCount - 1
			|| plan.surfaceHeap > image.resourceCount
			|| image.resourceCount >= kMaxResources
			|| plan.spans[plan.surfaceHeap].kind != kSurfaceState)
			return false;
		if (!ValidateRm006OwnerSpan(image, plan, plan.surfaceHeap,
				kSurfaceState, rootLease))
			return false;
		const ResourceRange& surface = StagedRange(image, plan.surfaceHeap);
		if (surface.kind != kSurfaceState || surface.gpuWrites
			|| surface.ownerCpu == NULL)
			return false;
		const uint8_t* heap = (const uint8_t*)surface.ownerCpu;
		uint32_t tableOffsets[3] = {};
		uint32_t descriptorOffsets[3] = {};
		uint8_t payloadSpans[3] = {};
		for (size_t operationIndex = 2; operationIndex <= 4; ++operationIndex) {
			const auto& raw = plan.rawReads[operationIndex];
			const auto& operation = plan.operations[operationIndex];
			const auto& draw = staged.operations[operationIndex];
			const auto& shader = vertexShaders[operationIndex];
			if (raw.operationIndex != operationIndex || raw.rootLease != rootLease
				|| raw.ticket != ticket || operation.rawPayloadSpan == 0
				|| !draw.captured || !draw.singleDirectDraw || !draw.indexed
				|| draw.sourceLocations.vertexBindingTablePointer.valid == false
				|| !draw.renderStages.vertex.bindingTablePointerKnown
				|| !shader.hasExactTrustedSpan || shader.effects == NULL
				|| shader.gpuAddress != raw.shaderAddress
				|| shader.byteSize != raw.shaderBytes
				|| shader.effects->stage != raw.shaderStage
				|| shader.effects->vertexRawReadSendCount != raw.rawReadSendCount
				|| shader.effects->vertexRawReadBtiMask != raw.rawReadBtiMask
				|| raw.shaderStage != IntelN100Gen12ShaderEffectPolicy::kVertexStage
				|| raw.rawReadSendCount != 3
				|| raw.rawReadBtiMask != (UINT16_C(1) << 3)
				|| raw.bindingTablePointerOffset
					!= draw.renderStages.vertex.bindingTablePointerOffset
				|| (raw.bindingTablePointerOffset & 31) != 0
				|| raw.indexRange.gpuAddress != draw.indexRange.gpuAddress
				|| raw.indexRange.byteSize != draw.indexRange.byteSize
				|| operation.indexBuffer == 0
				|| operation.indexBuffer >= plan.spanCount
				|| plan.spans[operation.indexBuffer].kind != kIndexBuffer
				|| plan.spans[operation.indexBuffer].gpuWrites
				|| plan.spans[operation.indexBuffer].sourceGpu
					!= raw.indexRange.gpuAddress
				|| plan.spans[operation.indexBuffer].sourceBytes
					!= raw.indexRange.byteSize
				|| plan.spans[operation.indexBuffer].logicalBytes
					!= raw.indexRange.byteSize
				|| operation.rawPayloadSpan >= plan.spanCount
				|| operation.rawPayloadSpan > image.resourceCount
				|| operation.vertexBindingTableOffset
					!= raw.bindingTablePointerOffset
				|| (operation.vertexBindingTableOffset & 31) != 0
				|| operation.rawDescriptorOffset == 0
				|| (operation.rawDescriptorOffset & 63) != 0
				|| operation.rawDescriptorOffset > surface.byteSize
				|| 64 > surface.byteSize - operation.rawDescriptorOffset
				|| operation.vertexBindingTableOffset > surface.byteSize
				|| 16 > surface.byteSize - operation.vertexBindingTableOffset)
				return false;
			if (!ValidateRm006OwnerSpan(image, plan, operation.indexBuffer,
					kIndexBuffer, rootLease)
				|| !ValidateRm006RawSourceProof(raw, operationIndex,
					surface.byteSize))
				return false;
			const PlannedSpan& span = plan.spans[operation.rawPayloadSpan];
			if (!ValidateRm006OwnerSpan(image, plan,
					operation.rawPayloadSpan, kRawBufferRead, rootLease))
				return false;
			const ResourceRange& payload = StagedRange(image,
				operation.rawPayloadSpan);
			const uint8_t* descriptor = heap + operation.rawDescriptorOffset;
			CopyLayoutPolicy::SurfaceRead read = {};
			if (span.kind != kRawBufferRead || span.gpuWrites
				|| span.sourceGpu != raw.payloadAddress || span.sourceBytes != 48
				|| span.logicalBytes != 48 || payload.kind != kRawBufferRead
				|| span.mappingBytes != 4096 || payload.gpuWrites
				|| payload.byteSize != 48 || payload.mappingBytes != 4096
				|| payload.ownerCpu == NULL
				|| memcmp(payload.ownerCpu, raw.staging + 68, 48) != 0
				|| ReadByteDword(heap + operation.vertexBindingTableOffset + 12)
					!= operation.rawDescriptorOffset
				|| !CopyLayoutPolicy::DecodeRm006RawTransformView(descriptor, 64, read)
				|| read.baseAddress != payload.ownerGpu || read.requiredBytes != 48
				|| !CopyLayoutPolicy::ValidateAllocation(read, payload.ownerGpu,
					payload.byteSize)
				|| memcmp(descriptor, raw.staging + 4, 32) != 0
				|| memcmp(descriptor + 40, raw.staging + 44, 24) != 0)
				return false;
			tableOffsets[operationIndex - 2] = operation.vertexBindingTableOffset;
			descriptorOffsets[operationIndex - 2] = operation.rawDescriptorOffset;
			payloadSpans[operationIndex - 2] = operation.rawPayloadSpan;
		}
		for (size_t n = 0; n < 3; ++n) {
			for (size_t prior = 0; prior < n; ++prior) {
				if (payloadSpans[n] == payloadSpans[prior]
					|| RangesOverlap(tableOffsets[n], 16, tableOffsets[prior], 16)
					|| RangesOverlap(descriptorOffsets[n], 64,
						descriptorOffsets[prior], 64)
					|| RangesOverlap(tableOffsets[n], 16, descriptorOffsets[prior], 64)
					|| RangesOverlap(tableOffsets[prior], 16,
						descriptorOffsets[n], 64))
					return false;
			}
			if (RangesOverlap(tableOffsets[n], 16, descriptorOffsets[n], 64))
				return false;
		}
		return true;
	}

	// Prepare and validate all three descriptors and entries before mutating the
	// private owner heap. After prevalidation, only fixed-size copies and bounded
	// dword writes remain; there is no fallible branch after the first write.
	// The caller must still run ValidateRm006RawRelocations on the completed
	// image before it can be published.
	static bool BuildRm006RawSurfaceRelocations(OwnerImage& image,
		const Analyzer::StagedDrawAnalysis& staged,
		const ShaderSpan (&vertexShaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const StagedDrawPlan& plan, uint64_t rootLease, uint64_t ticket)
	{
		if (!staged.twoPass || !staged.sceneDepthClear
			|| staged.additionalSceneDraws != 2 || staged.count != 7
			|| staged.ExpectedCount() != 7 || rootLease == 0 || ticket == 0
			|| plan.rawTicket != ticket
			|| plan.spanCount < 5 || plan.spanCount > kMaxResources
			|| plan.surfaceHeap >= plan.spanCount
			|| plan.surfaceHeap == 0 || plan.surfaceHeap > image.resourceCount
			|| plan.spans[plan.surfaceHeap].kind != kSurfaceState
			|| image.resourceCount != plan.spanCount - 1
			|| image.resourceCount >= kMaxResources
			|| plan.surfaceHeap > image.resourceCount
			|| image.imageMappingBytes != plan.imageMappingBytes)
			return false;
		if (!ValidateRm006OwnerSpan(image, plan, plan.surfaceHeap,
				kSurfaceState, rootLease))
			return false;
		const ResourceRange& surface = StagedRange(image, plan.surfaceHeap);
		if (surface.kind != kSurfaceState || surface.gpuWrites
			|| surface.ownerCpu == NULL || surface.byteSize == 0)
			return false;
		uint8_t descriptors[3][CopyLayoutPolicy::kSurfaceStateBytes] = {};
		uint32_t tableOffsets[3] = {};
		uint32_t descriptorOffsets[3] = {};
		uint8_t payloadSpans[3] = {};
		uint8_t* heap = (uint8_t*)surface.ownerCpu;
		for (size_t n = 0; n < 3; ++n) {
			const size_t operationIndex = n + 2;
			const auto& raw = plan.rawReads[operationIndex];
			const auto& operation = plan.operations[operationIndex];
			const auto& draw = staged.operations[operationIndex];
			if (raw.operationIndex != operationIndex || raw.rootLease != rootLease
				|| raw.ticket != ticket || plan.rawTicket != ticket
				|| !draw.captured || !draw.singleDirectDraw || !draw.indexed
				|| !draw.sourceLocations.vertexBindingTablePointer.valid
				|| !draw.renderStages.vertex.bindingTablePointerKnown
				|| !vertexShaders[operationIndex].hasExactTrustedSpan
				|| vertexShaders[operationIndex].effects == NULL
				|| vertexShaders[operationIndex].gpuAddress != raw.shaderAddress
				|| vertexShaders[operationIndex].byteSize != raw.shaderBytes
				|| vertexShaders[operationIndex].effects->stage != raw.shaderStage
				|| vertexShaders[operationIndex].effects->vertexRawReadSendCount
					!= raw.rawReadSendCount
				|| vertexShaders[operationIndex].effects->vertexRawReadBtiMask
					!= raw.rawReadBtiMask
				|| operation.rawPayloadSpan == 0
				|| operation.rawPayloadSpan >= plan.spanCount
				|| operation.rawPayloadSpan > image.resourceCount
				|| operation.vertexBindingTableOffset != raw.bindingTablePointerOffset
				|| raw.bindingTablePointerOffset
					!= draw.renderStages.vertex.bindingTablePointerOffset
				|| (operation.vertexBindingTableOffset & 31) != 0
				|| raw.indexRange.gpuAddress != draw.indexRange.gpuAddress
				|| raw.indexRange.byteSize != draw.indexRange.byteSize
				|| operation.indexBuffer == 0
				|| operation.indexBuffer >= plan.spanCount
				|| plan.spans[operation.indexBuffer].kind != kIndexBuffer
				|| plan.spans[operation.indexBuffer].gpuWrites
				|| plan.spans[operation.indexBuffer].sourceGpu
					!= raw.indexRange.gpuAddress
				|| plan.spans[operation.indexBuffer].sourceBytes
					!= raw.indexRange.byteSize
				|| plan.spans[operation.indexBuffer].logicalBytes
					!= raw.indexRange.byteSize
				|| operation.rawDescriptorOffset == 0
				|| (operation.rawDescriptorOffset & 63) != 0
				|| operation.rawDescriptorOffset > surface.byteSize
				|| 64 > surface.byteSize - operation.rawDescriptorOffset
				|| operation.vertexBindingTableOffset > surface.byteSize
				|| 16 > surface.byteSize - operation.vertexBindingTableOffset)
				return false;
			if (!ValidateRm006OwnerSpan(image, plan, operation.indexBuffer,
					kIndexBuffer, rootLease)
				|| !ValidateRm006RawSourceProof(raw, operationIndex,
					surface.byteSize))
				return false;
			const PlannedSpan& span = plan.spans[operation.rawPayloadSpan];
			if (!ValidateRm006OwnerSpan(image, plan,
					operation.rawPayloadSpan, kRawBufferRead, rootLease))
				return false;
			const ResourceRange& payload = StagedRange(image, operation.rawPayloadSpan);
			if (span.kind != kRawBufferRead || span.gpuWrites
				|| span.sourceGpu != raw.payloadAddress || span.sourceBytes != 48
				|| span.logicalBytes != 48 || span.mappingBytes != 4096
				|| payload.kind != kRawBufferRead || payload.gpuWrites
				|| payload.byteSize != 48 || payload.mappingBytes != 4096
				|| payload.ownerCpu == NULL
				|| memcmp(payload.ownerCpu, raw.staging + 68, 48) != 0)
				return false;
			memcpy(descriptors[n], raw.staging + 4, 64);
			WriteDword(descriptors[n] + 8 * sizeof(uint32_t),
				(uint32_t)payload.ownerGpu);
			WriteDword(descriptors[n] + 9 * sizeof(uint32_t),
				(uint32_t)(payload.ownerGpu >> 32));
			CopyLayoutPolicy::SurfaceRead read = {};
			if (!CopyLayoutPolicy::DecodeRm006RawTransformView(descriptors[n], 64, read)
				|| read.baseAddress != payload.ownerGpu || read.requiredBytes != 48
				|| !CopyLayoutPolicy::ValidateAllocation(read, payload.ownerGpu,
					payload.byteSize))
				return false;
			tableOffsets[n] = operation.vertexBindingTableOffset;
			descriptorOffsets[n] = operation.rawDescriptorOffset;
			payloadSpans[n] = operation.rawPayloadSpan;
		}
		// Entries are BTI 3; prove every bounded write before committing any.
		for (size_t n = 0; n < 3; ++n) {
			if ((descriptorOffsets[n] & 63) != 0
				|| descriptorOffsets[n] > UINT32_C(0xffffffc0)
				|| tableOffsets[n] > surface.byteSize
				|| 4 * sizeof(uint32_t) > surface.byteSize - tableOffsets[n])
				return false;
			for (size_t prior = 0; prior < n; ++prior) {
				if (payloadSpans[n] == payloadSpans[prior]
					|| RangesOverlap(tableOffsets[n], 16, tableOffsets[prior], 16)
					|| RangesOverlap(descriptorOffsets[n], 64,
						descriptorOffsets[prior], 64)
					|| RangesOverlap(tableOffsets[n], 16,
						descriptorOffsets[prior], 64)
					|| RangesOverlap(tableOffsets[prior], 16,
						descriptorOffsets[n], 64))
					return false;
			}
			if (RangesOverlap(tableOffsets[n], 16, descriptorOffsets[n], 64))
				return false;
		}
		for (size_t n = 0; n < 3; ++n) {
			memcpy(heap + descriptorOffsets[n], descriptors[n], 64);
			WriteDword(heap + tableOffsets[n] + 12, descriptorOffsets[n]);
		}
		return true;
	}

	// Relocate only the three VS BTP fields after the common command relocation
	// has zeroed them. All sites/expected values are checked before any write.
	static bool RelocateRm006RawVertexBtp(uint32_t* command, size_t commandBytes,
		const Analyzer::StagedDrawAnalysis& staged, StagedDrawPlan& plan)
	{
		if (command == NULL || !staged.twoPass || !staged.sceneDepthClear
			|| staged.additionalSceneDraws != 2 || staged.count != 7
			|| staged.ExpectedCount() != 7
			|| plan.rawTicket == 0)
			return false;
		for (size_t operationIndex = 2; operationIndex <= 4; ++operationIndex) {
			const auto& draw = staged.operations[operationIndex];
			const auto& operation = plan.operations[operationIndex];
			const auto& raw = plan.rawReads[operationIndex];
			const auto& site = draw.sourceLocations.vertexBindingTablePointer;
			if (raw.operationIndex != operationIndex
				|| raw.rootLease == 0 || raw.ticket != plan.rawTicket
				|| raw.bindingTablePointerOffset
					!= draw.renderStages.vertex.bindingTablePointerOffset
				|| operation.vertexBindingTableOffset != raw.bindingTablePointerOffset
				|| !ValidLocation(site, commandBytes, 1)
				|| command[site.dwordOffset] != 0
				|| (operation.vertexBindingTableOffset & 31) != 0)
				return false;
			for (size_t prior = 2; prior < operationIndex; ++prior) {
				if (SameLocation(site,
						staged.operations[prior].sourceLocations.vertexBindingTablePointer))
					return false;
			}
		}
		for (size_t operationIndex = 2; operationIndex <= 4; ++operationIndex) {
			const auto& site = staged.operations[operationIndex]
				.sourceLocations.vertexBindingTablePointer;
			command[site.dwordOffset] =
				plan.operations[operationIndex].vertexBindingTableOffset;
		}
		return true;
	}

	// Re-analysis of the copied command must preserve the three sphere draws and
	// resolve each patched BTP to its own planned operation-local table. This
	// deliberately does not accept a table merely because another sphere uses it.
	static bool ValidateRm006RawCommandBtp(
		const OwnerImage& image,
		const Analyzer::StagedDrawAnalysis& source,
		const Analyzer::StagedDrawAnalysis& copied,
		const StagedDrawPlan& plan, uint64_t expectedLease,
		uint64_t expectedTicket)
	{
		if (!source.twoPass || !source.sceneDepthClear
			|| source.additionalSceneDraws != 2 || source.count != 7
			|| source.ExpectedCount() != 7 || !copied.twoPass
			|| !copied.sceneDepthClear || copied.additionalSceneDraws != 2
			|| copied.count != 7 || copied.ExpectedCount() != 7
			|| expectedLease == 0 || expectedTicket == 0
			|| plan.rawTicket != expectedTicket
			|| image.lifetimeToken != expectedLease || image.cpuBase == NULL
			|| image.gpuBase == 0)
			return false;
		for (size_t operationIndex = 2; operationIndex <= 4; ++operationIndex) {
			const auto& before = source.operations[operationIndex];
			const auto& after = copied.operations[operationIndex];
			const auto& raw = plan.rawReads[operationIndex];
			const auto& operation = plan.operations[operationIndex];
			if (operation.indexBuffer == 0 || operation.indexBuffer >= plan.spanCount
				|| operation.indexBuffer > image.resourceCount
				|| plan.spans[operation.indexBuffer].kind != kIndexBuffer
				|| plan.spans[operation.indexBuffer].sourceGpu
					!= raw.indexRange.gpuAddress
				|| plan.spans[operation.indexBuffer].sourceBytes
					!= raw.indexRange.byteSize
				|| plan.spans[operation.indexBuffer].logicalBytes
					!= raw.indexRange.byteSize
				|| !ValidateRm006OwnerSpan(image, plan, operation.indexBuffer,
					kIndexBuffer, expectedLease))
				return false;
			const ResourceRange& index = image.resources[operation.indexBuffer - 1];
			const auto& beforeSite = before.sourceLocations.vertexBindingTablePointer;
			const auto& afterSite = after.sourceLocations.vertexBindingTablePointer;
			if (!before.captured || !after.captured || !before.indexed || !after.indexed
				|| !beforeSite.valid || !afterSite.valid
				|| beforeSite.segmentIndex != afterSite.segmentIndex
				|| beforeSite.dwordOffset != afterSite.dwordOffset
				|| raw.operationIndex != operationIndex
				|| raw.rootLease != expectedLease
				|| raw.ticket != expectedTicket
				|| raw.bindingTablePointerOffset
					!= before.renderStages.vertex.bindingTablePointerOffset
				|| operation.vertexBindingTableOffset
					!= after.renderStages.vertex.bindingTablePointerOffset
				|| operation.vertexBindingTableOffset
					!= raw.bindingTablePointerOffset
				|| before.indexRange.gpuAddress != raw.indexRange.gpuAddress
				|| before.indexRange.byteSize != raw.indexRange.byteSize
				|| after.indexRange.gpuAddress != index.ownerGpu
				|| after.indexRange.byteSize != index.byteSize
				|| after.indexBuffer.buffer.gpuAddress != index.ownerGpu
				|| after.indexBuffer.buffer.byteSize != index.byteSize)
				return false;
		}
		return true;
	}

	// A paired readback is two independent sampled copies in one frozen
	// command transaction. Keep each input view, source span, destination span,
	// and descriptor association explicit; do not reinterpret the singular
	// attachment/readback fields in StagedDrawPlan for this operation shape.
	struct PairedReadbackPlan {
		uint64_t sourceCommandGpu;
		size_t commandBytes;
		size_t commandMappingBytes;
		size_t imageBytes;
		size_t imageMappingBytes;
		size_t targetGpuAlignment;
		size_t spanCount;
		uint64_t lease;
		uint64_t ticket;
		uint8_t surfaceHeap;
		uint8_t dynamicHeap;
		uint8_t scratch;
		uint32_t cpsOffset;
		uint32_t destinationDescriptorOffset[2];
		uint32_t sourceDescriptorOffset[2];
		SampledSnapshot sampled[2];
		StagedOperationPlan operations[2];
		PlannedSpan spans[kMaxResources];
	};

	// GetOperation fills a 6 KiB Analysis. Keep it in a leaf frame of its own
	// so it is not live on the kernel stack under BuildSampledSnapshot.
	__attribute__((noinline))
	static bool StagedOperationIsRectangleCopy(
		const Analyzer::StagedDrawAnalysis& staged, size_t index)
	{
		Analyzer::Analysis operation = {};
		return staged.GetOperation(index, operation)
			&& operation.rectangleCopy.valid;
	}

	static Result PlanStagedPairedReadbacks(uint64_t commandGpu,
		size_t commandBytes, const Analyzer::StagedDrawAnalysis& staged,
		const ShaderSpan (&fragmentShaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const SampledResourceView (&views)[2], const size_t (&operationIndices)[2],
		const uint64_t (&viewLeases)[2], const uint64_t (&viewTickets)[2],
		uint64_t lease, uint64_t ticket,
		PairedReadbackPlan& plan)
	{
		memset(&plan, 0, sizeof(plan));
		if (!staged.pairedReadback || !staged.HasCompletePairedReadbacks()
			|| commandBytes == 0 || commandBytes > kMaxCommandBytes
			|| (commandBytes & 3) != 0 || !ValidGpuRange(commandGpu, commandBytes)
			|| lease == 0 || ticket == 0 || staged.scratchWrites.count == 0
			|| staged.scratchWrites.count > Analyzer::kMaxScratchWrites)
			return kInvalidProof;
		plan.sourceCommandGpu = commandGpu;
		plan.commandBytes = commandBytes;
		plan.lease = lease;
		plan.ticket = ticket;
		plan.targetGpuAlignment = 4096;
		size_t cursor = 0;
		if (!AddPlannedSpan(plan, commandGpu, commandBytes, commandBytes,
				false, kCommand, 4096, cursor))
			return ClearPairedReadbackPlanAndFail(plan, kCapacityExceeded);
		plan.commandMappingBytes = plan.spans[0].mappingBytes;

		size_t dynamicBytes = 32;
		for (size_t i = 0; i < 2; ++i) {
			if (operationIndices[i] != i || viewLeases[i] != lease
				|| viewTickets[i] != ticket
				|| !StagedOperationIsRectangleCopy(staged, i)
				|| targets[i].RenderFootprint().layout != Validator::kLinearRgba8Target
				|| !targets[i].Target().clientOwned || targets[i].Target().handle == 0
				|| targets[i].Target().requestedBytes == 0
				|| targets[i].Target().requestedBytes
					!= targets[i].RenderFootprint().MainImageBytes()
				|| !BuildSampledSnapshot(staged.operations[i], true, {}, fragmentShaders[i],
					targets[i], views[i], plan.sampled[i]))
				return ClearPairedReadbackPlanAndFail(plan, kInvalidProof);
			const SampledSnapshot& sampled = plan.sampled[i];
			if (!sampled.tiledReadback || sampled.payloadCount != 1
				|| sampled.pairCount != 1 || sampled.samplerCount != 1
				|| sampled.pairs[0].bindingTableIndex != 1
				|| sampled.pairs[0].samplerIndex != 0
				|| sampled.pairs[0].samplerPlanIndex >= sampled.samplerCount
				|| sampled.payloads[0].byteSize == 0
				|| !sampled.payloads[0].owner.clientOwned
				|| sampled.payloads[0].owner.handle == 0
				|| SampleOwnerOverlapsTarget(sampled.payloads[0].owner,
					targets[1 - i].Target()))
				return ClearPairedReadbackPlanAndFail(plan, kInvalidProof);
			if (i == 1 && (targets[0].Target().handle == targets[1].Target().handle
				? RangesOverlap(targets[0].Target().requestedAddress,
					targets[0].Target().requestedBytes,
					targets[1].Target().requestedAddress,
					targets[1].Target().requestedBytes)
				: false))
				return ClearPairedReadbackPlanAndFail(plan, kInvalidRange);

			StagedOperationPlan& planned = plan.operations[i];
			const auto& draw = staged.operations[i];
			const auto& fragment = fragmentShaders[i];
			if (fragment.effects == NULL || !fragment.hasExactTrustedSpan
				|| fragment.effects->stage != IntelN100Gen12ShaderEffectPolicy::kFragmentStage
				|| !fragment.effects->usesSamplerLoadLz
				|| fragment.effects->samplerSendCount != 1
				|| fragment.effects->renderTargetWriteCount != 1
				|| fragment.effects->renderTargetBindingMask != 1
				|| !draw.captured || draw.singleDirectDraw || draw.indexed
				|| draw.fetchRangeCount != 2 || !draw.renderStages.pixel.active
				|| draw.renderStages.vertex.enabled
				|| !SameLocation(draw.sourceLocations.sbaInstruction,
					staged.operations[0].sourceLocations.sbaInstruction)
				|| !SameLocation(draw.sourceLocations.sbaSurface,
					staged.operations[0].sourceLocations.sbaSurface)
				|| !SameLocation(draw.sourceLocations.sbaDynamicState,
					staged.operations[0].sourceLocations.sbaDynamicState))
				return ClearPairedReadbackPlanAndFail(plan, kInvalidProof);
			planned.fragmentProgram = (uint8_t)plan.spanCount;
			if (!AddOrReusePlannedSpan(plan, fragment.gpuAddress, fragment.byteSize,
					fragment.byteSize, false, kFragmentShader, 4096, cursor,
					planned.fragmentProgram)
				|| !PlanStagedFetches(plan, planned, draw, cursor, true))
				return ClearPairedReadbackPlanAndFail(plan, kInvalidRange);
			const auto& payload = sampled.payloads[0];
			if (!AddAlignedPlannedSpan(plan, payload.sourceGpu, payload.byteSize,
					payload.byteSize, false, kSampledImage,
					IntelN100Gen12Y64KRgba8RenderTarget::kBaseAlignment, cursor))
				return ClearPairedReadbackPlanAndFail(plan, kCapacityExceeded);
			planned.sampledSourceSpan = (uint8_t)(plan.spanCount - 1);
			planned.targetSpan = (uint8_t)plan.spanCount;
			const auto& target = targets[i].Target();
			if (!AddPlannedSpan(plan, target.requestedAddress,
					(size_t)target.requestedBytes, (size_t)target.requestedBytes,
					true, kReadbackBuffer, 4096, cursor))
				return ClearPairedReadbackPlanAndFail(plan, kCapacityExceeded);
			planned.bindingTableOffset = (uint32_t)((i + 1) * 32);
			plan.destinationDescriptorOffset[i] = (uint32_t)(128 + i * 128);
			plan.sourceDescriptorOffset[i] = plan.destinationDescriptorOffset[i] + 64;
			for (size_t j = 0; j < DrawDynamicPolicy::kCount; ++j) {
				const auto& ref = draw.dynamicState.references[j];
				if (!ref.location.valid)
					continue;
				const auto spec = DrawDynamicPolicy::Describe((DrawDynamicPolicy::Kind)j);
				bool reused = false;
				for (size_t priorOp = 0; priorOp <= i && !reused; ++priorOp) {
					const size_t kindLimit = priorOp == i ? j : (size_t)DrawDynamicPolicy::kCount;
					for (size_t priorKind = 0; priorKind < kindLimit; ++priorKind) {
						const auto& previous = staged.operations[priorOp].dynamicState.references[priorKind];
						if (previous.location.valid && previous.address == ref.address
							&& DrawDynamicPolicy::Describe((DrawDynamicPolicy::Kind)priorKind).bytes == spec.bytes) {
							planned.dynamicOffsets[j] = plan.operations[priorOp].dynamicOffsets[priorKind];
							reused = true;
							break;
						}
					}
				}
				if (reused)
					continue;
				if (!Align(dynamicBytes, spec.alignment, dynamicBytes)
					|| dynamicBytes > 4096 - spec.bytes)
					return ClearPairedReadbackPlanAndFail(plan, kCapacityExceeded);
				planned.dynamicOffsets[j] = (uint32_t)dynamicBytes;
				dynamicBytes += spec.bytes;
			}
			if (!Align(dynamicBytes, 32, dynamicBytes) || dynamicBytes > 4096 - 16)
				return ClearPairedReadbackPlanAndFail(plan, kCapacityExceeded);
			planned.samplerOffset = (uint32_t)dynamicBytes;
			if (!Align(dynamicBytes + SamplerPolicy::kSamplerStateBytes,
					64, dynamicBytes)
				|| dynamicBytes > 4096 - SamplerPolicy::kBorderColorAlignment)
				return ClearPairedReadbackPlanAndFail(plan, kCapacityExceeded);
			planned.borderOffset = (uint32_t)dynamicBytes;
			dynamicBytes += SamplerPolicy::kBorderColorAlignment;
		}
		if (staged.cpsPointer.valid) {
			const size_t groupBytes = IntelN100Gen12CpsGroup::kGroupBytes;
			const auto& sba = staged.operations[0].stateBaseAddress;
			const uint64_t heapBytes = uint64_t(sba.values.dynamicStateSizeUnits) << 12;
			if (!ValidLocation(staged.cpsSync, commandBytes, 6)
				|| !ValidLocation(staged.cpsPointer, commandBytes, 1)
				|| staged.cpsOffset == 0 || (staged.cpsOffset & 31) != 0
				|| staged.cpsAddress < sba.values.dynamicState.address
				|| staged.cpsAddress - sba.values.dynamicState.address != staged.cpsOffset
				|| staged.cpsOffset > heapBytes || groupBytes > heapBytes - staged.cpsOffset
				|| !Align(dynamicBytes, IntelN100Gen12CpsGroup::kAlignment, dynamicBytes)
				|| dynamicBytes > 4096 - groupBytes)
				return ClearPairedReadbackPlanAndFail(plan, kInvalidProof);
			plan.cpsOffset = (uint32_t)dynamicBytes;
			dynamicBytes += groupBytes;
		} else if (staged.cpsSync.valid) {
			return ClearPairedReadbackPlanAndFail(plan, kInvalidProof);
		}
		size_t surfaceBytes = 384;
		if (!AddPlannedSpan(plan, 0, 0, surfaceBytes, false,
				kSurfaceState, 4096, cursor))
			return ClearPairedReadbackPlanAndFail(plan, kCapacityExceeded);
		plan.surfaceHeap = (uint8_t)(plan.spanCount - 1);
		if (!AddPlannedSpan(plan, 0, 0, dynamicBytes, false,
				kDynamicState, 4096, cursor))
			return ClearPairedReadbackPlanAndFail(plan, kCapacityExceeded);
		plan.dynamicHeap = (uint8_t)(plan.spanCount - 1);
		plan.scratch = (uint8_t)plan.spanCount;
		if (!AddPlannedSpan(plan, staged.scratchWrites.address, sizeof(uint64_t),
				sizeof(uint64_t), true, kPostSyncScratch, 4096, cursor)
			|| !PlanSourcesDisjoint(plan))
			return ClearPairedReadbackPlanAndFail(plan, kInvalidRange);
		plan.imageBytes = plan.spans[plan.scratch].imageOffset + sizeof(uint64_t);
		plan.imageMappingBytes = cursor;
		return kSuccess;
	}

	// One PS pointer command may remain in effect for consecutive geometry draws.
	// Such draws must use one relocated table and one descriptor in that table.
	static size_t TwoPassTableOperation(const Analyzer::StagedDrawAnalysis& staged, size_t i)
	{
		if (i > staged.TriangleIndex() && i <= staged.LastSceneDrawIndex()) {
			const auto& site = staged.operations[i].sourceLocations.pixelBindingTablePointer;
			for (size_t prior = staged.TriangleIndex(); site.valid && prior < i; ++prior) {
				if (SameLocation(site, staged.operations[prior].sourceLocations.pixelBindingTablePointer))
					return prior;
			}
		}
		return i;
	}

	static uint32_t TwoPassTargetDescriptorOffset(const StagedDrawPlan& plan,
		const Analyzer::StagedDrawAnalysis& staged, size_t i)
	{
		if (i == staged.ClearIndex())
			return plan.attachmentDescriptorOffset;
		if (i >= staged.TriangleIndex() && i <= staged.LastSceneDrawIndex()) {
			const size_t site = TwoPassTableOperation(staged, i);
			if (site == staged.TriangleIndex())
				return plan.sceneDrawDescriptorOffset;
			uint32_t last = plan.sampledTextureDescriptorOffset;
			if (plan.sceneInputSampled.enabled)
				last = plan.sceneInputTextureDescriptorOffset;
			if (staged.twoPassReadback)
				last = plan.sampledPresentDescriptorOffset;
			return last + uint32_t(site - staged.TriangleIndex()) * 64;
		}
		if (staged.dualColorTargets && i == staged.SecondSceneClearIndex())
			return plan.secondaryClearDescriptorOffset;
		if (staged.dualColorTargets && i == staged.LastPresentationIndex())
			return plan.rightPresentDescriptorOffset;
		if (i == staged.SecondClearIndex())
			return plan.presentClearDescriptorOffset;
		if (i == staged.SecondTriangleIndex())
			return plan.readbackDescriptorOffset;
		if (staged.twoPassReadback && i == staged.ReadbackIndex())
			return plan.linearReadbackDescriptorOffset;
		return 0;
	}

	// R8's final presentation triangle is generated from vertex ID and has no
	// vertex-fetch ranges. The two clears and scene triangle still require
	// their captured fetch ranges.
	static bool ValidateTwoPassFetchRangeShape(
		const Analyzer::StagedDrawAnalysis& staged)
	{
		if (!staged.HasCompleteTwoPassSequence())
			return false;
		for (size_t i = 0; i < staged.count; ++i) {
			const size_t fetchCount = staged.operations[i].fetchRangeCount;
			if (!staged.operations[i].captured
				|| staged.operations[i].vertexBufferCount > Geometry::kMaxVertexBindings
				|| fetchCount > Geometry::kMaxVertexBindings
				|| ((i >= staged.SecondTriangleIndex() && i <= staged.LastPresentationIndex())
					? fetchCount != 0 : fetchCount == 0))
				return false;
		}
		return true;
	}

	static bool ValidateTwoPassSbaShape(const Analyzer::StagedDrawAnalysis& staged)
	{
		if (!staged.HasCompleteTwoPassSequence())
			return false;
		return ValidateSharedSbaShape(staged);
	}

	static bool ValidateRm006SbaShape(const Analyzer::StagedDrawAnalysis& staged)
	{
		return staged.twoPass && staged.sceneDepthClear
			&& staged.additionalSceneDraws == 2 && staged.count == 7
			&& staged.ExpectedCount() == 7 && ValidateSharedSbaShape(staged);
	}

	static bool ValidateSharedSbaShape(const Analyzer::StagedDrawAnalysis& staged)
	{
		if (staged.count == 0
			|| staged.count > Analyzer::StagedDrawAnalysis::kMaxOperationCount)
			return false;
		const auto& root = staged.operations[0];
		const auto& rootSba = root.stateBaseAddress;
		for (size_t i = 1; i < staged.count; ++i) {
			const auto& operation = staged.operations[i];
			const auto& sba = operation.stateBaseAddress;
			const auto& a = root.sourceLocations;
			const auto& b = operation.sourceLocations;
			if (!SameLocation(a.sbaInstruction, b.sbaInstruction)
				|| !SameLocation(a.sbaInstructionSize, b.sbaInstructionSize)
				|| !SameLocation(a.sbaSurface, b.sbaSurface)
				|| !SameLocation(a.sbaDynamicState, b.sbaDynamicState)
				|| !SameLocation(a.sbaDynamicStateSize, b.sbaDynamicStateSize)
				|| rootSba.knownBaseMask != sba.knownBaseMask
				|| rootSba.knownSizeMask != sba.knownSizeMask
				|| rootSba.values.instruction.address != sba.values.instruction.address
				|| rootSba.values.instruction.mocs != sba.values.instruction.mocs
				|| rootSba.values.instruction.modifyEnable != sba.values.instruction.modifyEnable
				|| rootSba.values.surfaceState.address != sba.values.surfaceState.address
				|| rootSba.values.surfaceState.mocs != sba.values.surfaceState.mocs
				|| rootSba.values.surfaceState.modifyEnable != sba.values.surfaceState.modifyEnable
				|| rootSba.values.dynamicState.address != sba.values.dynamicState.address
				|| rootSba.values.dynamicState.mocs != sba.values.dynamicState.mocs
				|| rootSba.values.dynamicState.modifyEnable != sba.values.dynamicState.modifyEnable
				|| rootSba.values.dynamicStateSizeUnits != sba.values.dynamicStateSizeUnits
				|| rootSba.values.instructionSizeUnits != sba.values.instructionSizeUnits)
				return false;
		}
		return true;
	}

	static bool ValidateRm006FetchRangeShape(
		const Analyzer::StagedDrawAnalysis& staged)
	{
		if (!staged.twoPass || !staged.sceneDepthClear
			|| staged.additionalSceneDraws != 2 || staged.count != 7
			|| staged.ExpectedCount() != 7)
			return false;
		for (size_t i = 0; i < staged.count; ++i) {
			const auto& operation = staged.operations[i];
			if (!operation.captured
				|| operation.vertexBufferCount > Geometry::kMaxVertexBindings
				|| operation.fetchRangeCount > Geometry::kMaxVertexBindings
				|| (i == 6 && operation.fetchRangeCount != 0)
				|| (i == 6 && (operation.indexed || !operation.singleDirectDraw))
				|| ((i >= 2 && i <= 4) != operation.indexed))
				return false;
			if (i >= 2 && i <= 4) {
				if (!operation.singleDirectDraw || operation.directDraw.indexCount != 6762
					|| operation.indexRange.byteSize != 13524
					|| !operation.indexBuffer.valid
					|| operation.indexBuffer.buffer.gpuAddress != operation.indexRange.gpuAddress
					|| operation.indexBuffer.buffer.byteSize < operation.indexRange.byteSize)
					return false;
			}
		}
		return staged.operations[0].depth.clear
			&& !staged.operations[0].singleDirectDraw
			&& staged.operations[1].rectangleClear
			&& !staged.operations[1].singleDirectDraw
			&& staged.operations[5].rectangleClear
			&& !staged.operations[5].singleDirectDraw;
	}

	static bool ValidateRm006SceneTargetMetadata(
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount])
	{
		const auto sameOwner = [](const Validator::Metadata& first,
			const Validator::Metadata& second) {
			const auto& a = first.Target();
			const auto& b = second.Target();
			return a.clientOwned && b.clientOwned && a.handle != 0
				&& a.allocationBytes != 0
				&& ValidGpuRange(a.allocationBase, a.allocationBytes)
				&& a.allocationBase <= a.requestedAddress
				&& a.offset == a.requestedAddress - a.allocationBase
				&& a.offset <= a.allocationBytes
				&& a.requestedBytes <= a.allocationBytes - a.offset
				&& ValidGpuRange(a.requestedAddress, a.requestedBytes)
				&& a.handle == b.handle && a.allocationBase == b.allocationBase
				&& a.allocationBytes == b.allocationBytes
				&& a.requestedAddress == b.requestedAddress
				&& a.requestedBytes == b.requestedBytes && a.offset == b.offset;
		};
		const auto sameFootprint = [](const Validator::Metadata& first,
			const Validator::Metadata& second) {
			const auto& a = first.RenderFootprint();
			const auto& b = second.RenderFootprint();
			return a.layout == Validator::kYMajor64KTarget
				&& b.layout == Validator::kYMajor64KTarget
				&& a.layout == b.layout
				&& a.y64k.width == b.y64k.width
				&& a.y64k.height == b.y64k.height
				&& a.y64k.rowPitchBytes == b.y64k.rowPitchBytes
				&& a.y64k.paddedHeightRows == b.y64k.paddedHeightRows
				&& a.y64k.baseAddress == b.y64k.baseAddress
				&& a.y64k.bytes == b.y64k.bytes
				&& (memcmp(first.SurfaceStateBytes(), second.SurfaceStateBytes(),
					SurfacePolicy::kRenderSurfaceStateBytes) == 0
					|| (first.SurfaceStateBytes()[0] == second.SurfaceStateBytes()[0]
						&& first.SurfaceStateBytes()[1] == second.SurfaceStateBytes()[1]
						&& first.SurfaceStateBytes()[2] == second.SurfaceStateBytes()[2]
						&& ((first.SurfaceStateBytes()[3]
							^ second.SurfaceStateBytes()[3]) & ~uint8_t(0x10)) == 0
						&& memcmp(first.SurfaceStateBytes() + 4,
							second.SurfaceStateBytes() + 4,
							SurfacePolicy::kRenderSurfaceStateBytes - 4) == 0));
		};
		for (size_t i = 2; i <= 4; ++i) {
			if (!sameOwner(targets[1], targets[i])
				|| !sameFootprint(targets[1], targets[i]))
				return false;
		}
		if (!sameOwner(targets[5], targets[6])
			|| !sameFootprint(targets[5], targets[6]))
			return false;
		const auto& scene = targets[1].Target();
		const auto& present = targets[5].Target();
		return scene.clientOwned && present.clientOwned
			&& ValidGpuRange(scene.allocationBase, scene.allocationBytes)
			&& ValidGpuRange(present.allocationBase, present.allocationBytes)
			&& scene.handle != present.handle
			&& !RangesOverlap(scene.allocationBase, scene.allocationBytes,
				present.allocationBase, present.allocationBytes);
	}

	static bool ValidateTwoPassIndirectSourceDisjoint(
		const Analyzer::StagedDrawAnalysis& staged, const StagedDrawPlan& plan)
	{
		const auto overlapsCps = [&](uint64_t address, size_t bytes) {
			return staged.cpsPointer.valid && RangesOverlap(staged.cpsAddress,
				IntelN100Gen12CpsGroup::kGroupBytes, address, bytes);
		};
		for (size_t i = 0; i < plan.spanCount; ++i) {
			const auto& span = plan.spans[i];
			if (span.sourceBytes != 0 && overlapsCps(span.sourceGpu, span.sourceBytes))
				return false;
		}
		for (size_t operation = 0; operation < staged.count; ++operation) {
			const auto& draw = staged.operations[operation];
			for (size_t kind = 0; kind < DrawDynamicPolicy::kCount; ++kind) {
				const auto& dynamic = draw.dynamicState.references[kind];
				if (!dynamic.location.valid)
					continue;
				const auto spec = DrawDynamicPolicy::Describe(
					(DrawDynamicPolicy::Kind)kind);
				if (overlapsCps(dynamic.address, spec.bytes))
					return false;
				for (size_t otherOperation = 0; otherOperation < staged.count; ++otherOperation) {
					const auto& other = staged.operations[otherOperation];
					for (size_t stage = 0; stage < 2; ++stage) {
						const auto& push = other.pushConstants[stage];
						if (!push.valid)
							continue;
						for (size_t slot = 0; slot < Analyzer::PushConstantPolicy::kSlotCount; ++slot) {
							const auto& range = push.packet.ranges[slot];
							if (range.bytes != 0 && RangesOverlap(dynamic.address, spec.bytes,
									range.address, range.bytes))
								return false;
						}
					}
				}
				for (size_t spanIndex = 0; spanIndex < plan.spanCount; ++spanIndex) {
					const auto& span = plan.spans[spanIndex];
					if (span.sourceBytes != 0 && RangesOverlap(dynamic.address, spec.bytes,
							span.sourceGpu, span.sourceBytes))
						return false;
				}
			}
			for (size_t stage = 0; stage < 2; ++stage) {
				const auto& push = draw.pushConstants[stage];
				if (!push.valid)
					continue;
				for (size_t slot = 0; slot < Analyzer::PushConstantPolicy::kSlotCount; ++slot) {
					const auto& range = push.packet.ranges[slot];
					if (range.bytes == 0)
						continue;
					if (overlapsCps(range.address, range.bytes))
						return false;
					for (size_t spanIndex = 0; spanIndex < plan.spanCount; ++spanIndex) {
						const auto& span = plan.spans[spanIndex];
						if (span.sourceBytes != 0 && RangesOverlap(range.address, range.bytes,
								span.sourceGpu, span.sourceBytes))
							return false;
					}
				}
			}
		}
		return true;
	}

	// Bind every dependency edge to packet locations in producer/consumer
	// order. This prevents a structurally valid set of PIPE_CONTROL sites from
	// being attached to the wrong operation when planning an owner image.
	static bool ValidateTwoPassSynchronizationOrder(
		const Analyzer::StagedDrawAnalysis& staged, size_t commandBytes)
	{
		if (!staged.HasCompleteTwoPassSequence())
			return false;
		const auto before = [](const Analyzer::SourceLocation& left,
			const Analyzer::SourceLocation& right) {
			return left.valid && right.valid
				&& (left.segmentIndex < right.segmentIndex
					|| (left.segmentIndex == right.segmentIndex
						&& left.dwordOffset < right.dwordOffset));
		};
		for (size_t i = 0; i < staged.count; ++i) {
			if (!staged.operations[i].captured
				|| !ValidLocation(staged.operations[i].sourceLocations.primitivePacket,
					commandBytes, 1))
				return false;
		}
		const size_t pipeControlDwords =
			IntelN100Gen12BatchValidator::kPipeControlDwordCount;
		if (!ValidLocation(staged.clearFlush, commandBytes, pipeControlDwords)
			|| !ValidLocation(staged.renderFlush, commandBytes, pipeControlDwords)
			|| !ValidLocation(staged.samplerInvalidate, commandBytes, pipeControlDwords)
			|| !ValidLocation(staged.secondClearFlush, commandBytes, pipeControlDwords)
			|| !ValidLocation(staged.secondRenderFlush, commandBytes, pipeControlDwords)
			|| !ValidLocation(staged.terminalDisable, commandBytes, pipeControlDwords)
			|| (staged.twoPassReadback
				&& (!ValidLocation(staged.readbackInvalidate, commandBytes, pipeControlDwords)
					|| !ValidLocation(staged.readbackFlush, commandBytes, pipeControlDwords))))
			return false;

		const auto primitive = [&](size_t index) -> const Analyzer::SourceLocation& {
			return staged.operations[index].sourceLocations.primitivePacket;
		};
		if (staged.sceneDepthClear
			&& (!ValidLocation(staged.depthClearFlush, commandBytes, pipeControlDwords)
				|| !before(primitive(0), staged.depthClearFlush)
				|| !before(staged.depthClearFlush, primitive(staged.ClearIndex()))))
			return false;
		for (size_t i = staged.TriangleIndex(); i < staged.LastSceneDrawIndex(); ++i) {
			if (!before(primitive(i), primitive(i + 1)))
				return false;
		}
		if (staged.dualColorTargets
			&& (!ValidLocation(staged.firstSceneClearFlush, commandBytes, pipeControlDwords)
				|| !before(primitive(staged.ClearIndex()), staged.firstSceneClearFlush)
				|| !before(staged.firstSceneClearFlush, primitive(staged.SecondSceneClearIndex()))
				|| !before(primitive(staged.SecondSceneClearIndex()), staged.clearFlush)
				|| !before(primitive(staged.SecondTriangleIndex()), primitive(staged.LastPresentationIndex()))))
			return false;
		return before(primitive(staged.ClearIndex()), staged.clearFlush)
			&& before(staged.clearFlush, primitive(staged.TriangleIndex()))
			&& before(primitive(staged.LastSceneDrawIndex()), staged.renderFlush)
			&& before(staged.renderFlush, staged.samplerInvalidate)
			&& before(staged.samplerInvalidate, primitive(staged.SecondClearIndex()))
			&& before(primitive(staged.SecondClearIndex()), staged.secondClearFlush)
			&& before(staged.secondClearFlush, primitive(staged.SecondTriangleIndex()))
			&& before(primitive(staged.LastPresentationIndex()), staged.secondRenderFlush)
			&& (!staged.twoPassReadback
				? before(staged.secondRenderFlush, staged.terminalDisable)
				: before(staged.secondRenderFlush, staged.readbackInvalidate)
					&& before(staged.readbackInvalidate, primitive(staged.ReadbackIndex()))
					&& before(primitive(staged.ReadbackIndex()), staged.readbackFlush)
					&& before(staged.readbackFlush, staged.terminalDisable));
	}

	// Map the captured seven-operation RM006 scene onto one owner image. The
	// dependency mask records explicit PIPE_CONTROL visibility edges; the three
	// sphere draws' order is separately enforced by validated primitive locations
	// and does not imply extra cache-flush edges. This performs only
	// operation/target/dependency association; the caller must
	// already have planned and validated each span and must still run copied-image
	// re-analysis before publication.
	static bool PlanRm006SceneOperationMap(
		const Analyzer::StagedDrawAnalysis& staged, const Depth::Sequence& depth,
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		StagedDrawPlan& plan,
		uint8_t depthSpan, uint8_t sceneSpan, uint8_t presentSpan,
		uint32_t sceneDescriptorOffset, uint32_t presentDescriptorOffset,
		uint64_t expectedLease, uint64_t expectedTicket, size_t commandBytes)
	{
		if (!staged.twoPass || staged.textured || !staged.sceneDepthClear
			|| staged.additionalSceneDraws != 2 || staged.twoPassReadback
			|| staged.count != 7 || staged.ExpectedCount() != 7
			|| !plan.twoPass || expectedLease == 0 || expectedTicket == 0
			|| plan.rawTicket != expectedTicket
			|| depth.rootLease != expectedLease || depth.ticket != expectedTicket
			|| !Depth::ValidateSequenceForOwner(depth, staged,
				commandBytes / sizeof(uint32_t), expectedLease, expectedTicket)
			|| plan.spanCount < 4 || plan.spanCount > kMaxResources
			|| depthSpan == 0 || sceneSpan == 0 || presentSpan == 0
			|| depthSpan >= plan.spanCount || sceneSpan >= plan.spanCount
			|| presentSpan >= plan.spanCount
			|| depthSpan == sceneSpan || depthSpan == presentSpan
			|| sceneSpan == presentSpan
			|| plan.spans[depthSpan].kind != kDepthAttachment
			|| !plan.spans[depthSpan].gpuWrites
			|| depth.attachment.owner.handle == 0
			|| !depth.attachment.owner.clientOwned
			|| depth.attachment.bytes == 0
			|| depth.attachment.base != depth.attachment.owner.requestedAddress
			|| depth.attachment.bytes != depth.attachment.owner.requestedBytes
			|| depth.attachment.owner.allocationBytes == 0
			|| !ValidGpuRange(depth.attachment.owner.allocationBase,
				depth.attachment.owner.allocationBytes)
			|| depth.attachment.owner.allocationBase
				> depth.attachment.owner.requestedAddress
			|| depth.attachment.owner.offset
				!= depth.attachment.owner.requestedAddress
					- depth.attachment.owner.allocationBase
			|| depth.attachment.owner.offset > depth.attachment.owner.allocationBytes
			|| depth.attachment.bytes > depth.attachment.owner.allocationBytes
				- depth.attachment.owner.offset
			|| !ValidGpuRange(depth.attachment.base, depth.attachment.bytes)
			|| (depth.attachment.base & (Depth::kBaseAlignment - 1)) != 0
			|| Depth::Overlaps(depth.attachment.owner, targets[1].Target())
			|| Depth::Overlaps(depth.attachment.owner, targets[5].Target())
			|| plan.spans[depthSpan].sourceGpu != depth.attachment.base
			|| plan.spans[depthSpan].sourceBytes != depth.attachment.bytes
			|| plan.spans[depthSpan].logicalBytes != depth.attachment.bytes
			|| !SameLocation(depth.clearSetup, staged.operations[0].depth.setup)
			|| !SameLocation(depth.drawSetup,
				staged.operations[staged.TriangleIndex()].depth.setup)
			|| plan.spans[sceneSpan].kind != kRenderTarget
			|| !plan.spans[sceneSpan].gpuWrites
			|| plan.spans[presentSpan].kind != kRenderTarget
			|| !plan.spans[presentSpan].gpuWrites
			|| !ValidateRm006SceneTargetMetadata(targets)
			|| plan.spans[sceneSpan].sourceGpu != targets[1].Target().requestedAddress
			|| plan.spans[sceneSpan].sourceBytes != targets[1].Target().requestedBytes
			|| plan.spans[sceneSpan].logicalBytes != targets[1].Target().requestedBytes
			|| plan.spans[presentSpan].sourceGpu != targets[5].Target().requestedAddress
			|| plan.spans[presentSpan].sourceBytes != targets[5].Target().requestedBytes
			|| plan.spans[presentSpan].logicalBytes != targets[5].Target().requestedBytes
			// Only the scene uses depth. ValidateSequenceForOwner requires
			// depth disabled on both presentation operations, whose shared
			// footprint is validated by ValidateRm006SceneTargetMetadata.
			|| depth.attachment.width != targets[1].RenderFootprint().y64k.width
			|| depth.attachment.height != targets[1].RenderFootprint().y64k.height
			|| plan.sampled.payloadCount != 1
			|| plan.sampled.payloads[0].surfaceBlockOffset == 0
			|| (plan.sampled.payloads[0].surfaceBlockOffset & 63) != 0
			|| plan.surfaceHeap == 0 || plan.surfaceHeap >= plan.spanCount
			|| plan.spans[plan.surfaceHeap].kind != kSurfaceState
			|| (sceneDescriptorOffset & 63) != 0
			|| (presentDescriptorOffset & 63) != 0
			|| sceneDescriptorOffset > plan.spans[plan.surfaceHeap].logicalBytes
			|| SurfacePolicy::kRenderSurfaceStateBytes
				> plan.spans[plan.surfaceHeap].logicalBytes - sceneDescriptorOffset
			|| presentDescriptorOffset > plan.spans[plan.surfaceHeap].logicalBytes
			|| SurfacePolicy::kRenderSurfaceStateBytes
				> plan.spans[plan.surfaceHeap].logicalBytes - presentDescriptorOffset
			|| sceneDescriptorOffset == presentDescriptorOffset
			|| RangesOverlap(sceneDescriptorOffset,
				SurfacePolicy::kRenderSurfaceStateBytes,
				presentDescriptorOffset, SurfacePolicy::kRenderSurfaceStateBytes)
			|| plan.sampled.payloads[0].surfaceBlockOffset
				> plan.spans[plan.surfaceHeap].logicalBytes
			|| SurfacePolicy::kRenderSurfaceStateBytes
				> plan.spans[plan.surfaceHeap].logicalBytes
					- plan.sampled.payloads[0].surfaceBlockOffset
			|| !ValidateRm006FetchRangeShape(staged)
			|| !ValidateRm006SbaShape(staged)
			|| !ValidateTwoPassSynchronizationOrder(staged, commandBytes))
			return false;

		const auto& depthClear = staged.operations[0];
		const auto& sceneClear = staged.operations[1];
		const auto& presentClear = staged.operations[5];
		const auto& presentDraw = staged.operations[6];
		if (!depthClear.captured || !depthClear.depth.clear
			|| !depthClear.depth.access.write || depthClear.depth.access.test
			|| depthClear.depth.access.compare != Depth::kAlways
			|| !SameLocation(depthClear.depth.setup, depth.clearSetup)
			|| depthClear.rectangleClear || depthClear.singleDirectDraw
			|| !sceneClear.captured || !sceneClear.rectangleClear
			|| sceneClear.singleDirectDraw || sceneClear.indexed
			|| !presentClear.captured || !presentClear.rectangleClear
			|| presentClear.singleDirectDraw || presentClear.indexed
			|| !presentDraw.captured || !presentDraw.singleDirectDraw
			|| presentDraw.indexed || presentDraw.fetchRangeCount != 0
			|| !ValidLocation(staged.depthClearFlush, commandBytes,
				IntelN100Gen12BatchValidator::kPipeControlDwordCount)
			|| !ValidLocation(staged.clearFlush, commandBytes,
				IntelN100Gen12BatchValidator::kPipeControlDwordCount)
			|| !ValidLocation(staged.renderFlush, commandBytes,
				IntelN100Gen12BatchValidator::kPipeControlDwordCount)
			|| !ValidLocation(staged.samplerInvalidate, commandBytes,
				IntelN100Gen12BatchValidator::kPipeControlDwordCount)
			|| !ValidLocation(staged.secondClearFlush, commandBytes,
				IntelN100Gen12BatchValidator::kPipeControlDwordCount)
			|| !ValidLocation(staged.secondRenderFlush, commandBytes,
				IntelN100Gen12BatchValidator::kPipeControlDwordCount)
			|| !ValidLocation(staged.terminalDisable, commandBytes,
				IntelN100Gen12BatchValidator::kPipeControlDwordCount))
			return false;

		for (size_t operationIndex = 2; operationIndex <= 4; ++operationIndex) {
			const auto& draw = staged.operations[operationIndex];
			const auto& operation = plan.operations[operationIndex];
			const auto& raw = plan.rawReads[operationIndex];
			if (!draw.captured || !draw.singleDirectDraw || !draw.indexed
				|| draw.directDraw.indexCount != 6762
				|| draw.indexRange.byteSize != 13524
				|| draw.fetchRangeCount == 0
				|| draw.fetchRangeCount > Geometry::kMaxVertexBindings
				|| !draw.sourceLocations.vertexBindingTablePointer.valid
				|| !ValidLocation(draw.sourceLocations.vertexBindingTablePointer,
					commandBytes, 1)
				|| !draw.indexBuffer.valid || operation.indexBuffer == 0
				|| operation.indexBuffer >= plan.spanCount
				|| plan.spans[operation.indexBuffer].kind != kIndexBuffer
				|| operation.vertexProgram == 0
				|| operation.vertexProgram >= plan.spanCount
				|| plan.spans[operation.vertexProgram].kind != kVertexShader
				|| operation.fragmentProgram == 0
				|| operation.fragmentProgram >= plan.spanCount
				|| plan.spans[operation.fragmentProgram].kind != kFragmentShader
				|| plan.spans[operation.indexBuffer].sourceGpu
					!= draw.indexRange.gpuAddress
				|| plan.spans[operation.indexBuffer].sourceBytes
					!= draw.indexRange.byteSize
				|| raw.operationIndex != operationIndex
				|| raw.rootLease != expectedLease
				|| raw.ticket != expectedTicket
				|| raw.indexRange.gpuAddress != draw.indexRange.gpuAddress
				|| raw.indexRange.byteSize != draw.indexRange.byteSize
				|| raw.bindingTablePointerOffset
					!= draw.renderStages.vertex.bindingTablePointerOffset
				|| operation.vertexBindingTableOffset
					!= raw.bindingTablePointerOffset
				|| operation.rawPayloadSpan == 0
				|| operation.rawPayloadSpan >= plan.spanCount
				|| plan.spans[operation.rawPayloadSpan].kind != kRawBufferRead
				|| operation.rawDescriptorOffset == 0
				|| (operation.rawDescriptorOffset & 63) != 0
				|| operation.rawDescriptorOffset
					> plan.spans[plan.surfaceHeap].logicalBytes
				|| SurfacePolicy::kRenderSurfaceStateBytes
					> plan.spans[plan.surfaceHeap].logicalBytes
						- operation.rawDescriptorOffset)
				return false;
			const auto& depthState = draw.depth;
			if (depthState.clear || !depthState.access.write || !depthState.access.test
				|| (depthState.access.compare != Depth::kLess
					&& depthState.access.compare != Depth::kGreaterOrEqual)
				|| depthState.access.compare != staged.operations[2].depth.access.compare
				|| !SameLocation(depthState.setup, depth.drawSetup)
				|| !ValidLocation(depthState.setupSync, commandBytes, 6)
				|| !ValidLocation(depthState.control, commandBytes, 4)
				|| depthState.footprint.base != depth.attachment.base
				|| depthState.footprint.bytes != depth.attachment.bytes
				|| depthState.footprint.width != depth.attachment.width
				|| depthState.footprint.height != depth.attachment.height
				|| depthState.footprint.rowPitch != depth.attachment.rowPitch)
				return false;
			const size_t vertexTableEntries = draw.renderStages.vertex.bindingTableEntryCount;
			if (vertexTableEntries == 0 || vertexTableEntries > SIZE_MAX / sizeof(uint32_t)
				|| operation.vertexBindingTableOffset
					> plan.spans[plan.surfaceHeap].logicalBytes
				|| vertexTableEntries * sizeof(uint32_t)
					> plan.spans[plan.surfaceHeap].logicalBytes
						- operation.vertexBindingTableOffset
				|| RangesOverlap(operation.vertexBindingTableOffset,
					vertexTableEntries * sizeof(uint32_t),
					operation.rawDescriptorOffset,
					SurfacePolicy::kRenderSurfaceStateBytes))
				return false;
			for (size_t fetch = 0; fetch < draw.fetchRangeCount; ++fetch) {
				const uint8_t spanIndex = operation.vertexFetch[fetch];
				if (fetch != 0 && operation.vertexFetch[fetch - 1] == spanIndex)
					return false;
				if (spanIndex == 0 || spanIndex >= plan.spanCount
					|| plan.spans[spanIndex].kind != kVertexFetch
					|| plan.spans[spanIndex].sourceGpu
						!= draw.fetchRanges[fetch].gpuAddress
					|| plan.spans[spanIndex].sourceBytes
						!= draw.fetchRanges[fetch].byteSize)
					return false;
			}
		}
		// Distinct clear and draw descriptors can refer to the same image.
		const uint32_t descriptorOffsets[] = {sceneDescriptorOffset,
			presentDescriptorOffset, plan.attachmentDescriptorOffset,
			plan.presentClearDescriptorOffset, plan.sampled.payloads[0].surfaceBlockOffset,
			plan.operations[2].rawDescriptorOffset,
			plan.operations[3].rawDescriptorOffset,
			plan.operations[4].rawDescriptorOffset};
		const size_t heapBytes = plan.spans[plan.surfaceHeap].logicalBytes;
		const size_t descriptorBytes = SurfacePolicy::kRenderSurfaceStateBytes;
		if (sceneDescriptorOffset != plan.sceneDrawDescriptorOffset
			|| presentDescriptorOffset != plan.readbackDescriptorOffset)
			return false;
		for (size_t i = 0; i < sizeof(descriptorOffsets) / sizeof(descriptorOffsets[0]); ++i) {
			const uint32_t offset = descriptorOffsets[i];
			if (offset == 0 || (offset & 63) != 0 || offset > heapBytes
				|| descriptorBytes > heapBytes - offset)
				return false;
			for (size_t op = 2; op <= 4; ++op) {
				if (RangesOverlap(offset, descriptorBytes,
						plan.operations[op].vertexBindingTableOffset,
						staged.operations[op].renderStages.vertex.bindingTableEntryCount
							* sizeof(uint32_t)))
					return false;
			}
			for (size_t j = 0; j < i; ++j) {
				if (RangesOverlap(descriptorOffsets[i],
						SurfacePolicy::kRenderSurfaceStateBytes,
						descriptorOffsets[j],
						SurfacePolicy::kRenderSurfaceStateBytes))
					return false;
			}
		}
		for (size_t operationIndex = 0; operationIndex < 7; ++operationIndex) {
			const auto& draw = staged.operations[operationIndex];
			const size_t pixelEntries = draw.renderStages.pixel.bindingTableEntryCount;
			if (pixelEntries != 0) {
				if (pixelEntries > SIZE_MAX / sizeof(uint32_t))
					return false;
				const size_t tableBytes = pixelEntries * sizeof(uint32_t);
				const uint32_t offset = plan.operations[operationIndex].bindingTableOffset;
				if (offset > plan.spans[plan.surfaceHeap].logicalBytes
					|| tableBytes > plan.spans[plan.surfaceHeap].logicalBytes - offset)
					return false;
				for (uint32_t descriptor : descriptorOffsets) {
					if (RangesOverlap(offset, tableBytes, descriptor,
							SurfacePolicy::kRenderSurfaceStateBytes))
						return false;
				}
			}
		}

		// All preconditions are checked above. The following writes are bounded
		// scalar assignments, so a rejected map never partially changes plan.
		plan.depth = depthSpan;
		plan.attachment = sceneSpan;
		plan.readback = presentSpan;
		plan.operations[0].targetSpan = depthSpan;
		plan.operations[0].targetDescriptorOffset = 0;
		for (size_t operationIndex = 1; operationIndex <= 4; ++operationIndex) {
			plan.operations[operationIndex].targetSpan = sceneSpan;
			plan.operations[operationIndex].targetDescriptorOffset = operationIndex == 1
				? plan.attachmentDescriptorOffset : sceneDescriptorOffset;
		}
		for (size_t operationIndex = 5; operationIndex <= 6; ++operationIndex) {
			plan.operations[operationIndex].targetSpan = presentSpan;
			plan.operations[operationIndex].targetDescriptorOffset = operationIndex == 5
				? plan.presentClearDescriptorOffset : presentDescriptorOffset;
		}
		for (size_t operationIndex = 0; operationIndex < 7; ++operationIndex) {
			plan.operations[operationIndex].sampledSourceSpan =
				StagedDrawPlan::kNoStagedSpan;
			plan.operations[operationIndex].sampledDescriptorOffset = 0;
			// The final draw samples the scene. Its dynamic heap locations
			// were planned separately and must also survive map revalidation.
			if (operationIndex != 6) {
				plan.operations[operationIndex].samplerOffset = 0;
				plan.operations[operationIndex].borderOffset = 0;
			}
			plan.operations[operationIndex].dependencyMask = 0;
		}
		for (size_t i = 0; i < StagedDrawPlan::kTwoPassDependencyCount; ++i)
			plan.dependencies[i] = {};
		plan.readbackSampler = {};
		plan.linearReadback = 0;
		plan.operations[6].sampledSourceSpan = sceneSpan;
		plan.operations[6].sampledDescriptorOffset =
			plan.sampled.payloads[0].surfaceBlockOffset;
		// dependencyMask/dependencies represent captured flush/invalidate
		// visibility edges, not every ordered resource use. The scene and depth
		// clears become visible before sphere draw 2; draws 2–4 are kept in packet
		// order by ValidateTwoPassSynchronizationOrder without synthetic flushes.
		plan.operations[2].dependencyMask = (UINT8_C(1) << 0)
			| (UINT8_C(1) << 1);
		plan.operations[5].dependencyMask = UINT8_C(1) << 4;
		plan.operations[6].dependencyMask = UINT8_C(1) << 5;
		plan.dependencyCount = 4;
		plan.dependencies[0] = {0, 2, depthSpan, staged.depthClearFlush, {}};
		plan.dependencies[1] = {1, 2, sceneSpan, staged.clearFlush, {}};
		plan.dependencies[2] = {4, 5, sceneSpan, staged.renderFlush,
			staged.samplerInvalidate};
		plan.dependencies[3] = {5, 6, presentSpan, staged.secondClearFlush, {}};
		plan.completionFlush = staged.secondRenderFlush;
		plan.terminalDisable = staged.terminalDisable;
		return true;
	}

	struct SetupPlan {
		bool valid;
		bool omitUnbackedInstructionBase;
		uint64_t sourceCommandGpu;
		size_t commandBytes;
		size_t segmentCount;
		size_t commandMappingBytes;
		size_t imageMappingBytes;
		Analyzer::SourceLocation instructionBaseLocation;
		Analyzer::SourceLocation instructionSizeLocation;
		uint64_t instructionBaseAddress;
		uint32_t instructionSizeUnits;
	};

	// SBA state heap size is a page count in dword bits 31:12 and has an
	// independent modify-enable bit at bit 0. This rewrites only a decoder-proven
	// packet dword and keeps the field enabled for the new owner mapping.
	static bool PatchStateHeapSize(uint32_t* command, size_t commandBytes,
		const Analyzer::SourceLocation& location, uint32_t expectedUnits,
		uint32_t replacementUnits)
	{
		if (command == NULL || expectedUnits == 0
			|| expectedUnits > kDynamicStateSizeUnitsMask
			|| replacementUnits == 0
			|| replacementUnits > kDynamicStateSizeUnitsMask
			|| !ValidLocation(location, commandBytes, 1))
			return false;
		const uint32_t expected = (expectedUnits
			<< kDynamicStateSizePageShift) | UINT32_C(1);
		if (command[location.dwordOffset] != expected)
			return false;
		command[location.dwordOffset] = (replacementUnits
			<< kDynamicStateSizePageShift) | UINT32_C(1);
		return true;
	}

	// Sampler-state pointers are 32-byte aligned dynamic-heap byte offsets
	// encoded directly in dword 1 bits 31:5.
	static bool PatchSamplerStatePointer(uint32_t* command, size_t commandBytes,
		const Analyzer::SourceLocation& location, uint32_t expectedOffset,
		uint32_t replacementOffset)
	{
		if (command == NULL || (expectedOffset & 31) != 0
			|| (replacementOffset & 31) != 0
			|| !ValidLocation(location, commandBytes, 1)
			|| command[location.dwordOffset] != expectedOffset)
			return false;
		command[location.dwordOffset] = replacementOffset;
		return true;
	}

	// This callback must re-run semantic, shader-effect, RT, and ownership
	// validation from the rewritten owner command/image under the caller's live
	// serialized VM lease.
	typedef bool (*RevalidateOwnerImage)(void* context, const OwnerImage& image,
		const uint32_t* command, size_t commandBytes);
	typedef bool (*CopyDrawRange)(void*, uint64_t, size_t, void*);

	// Setup-only requests own just a read-only command snapshot. Their referenced
	// client state remains read-only under the same VM root and is checked by the
	// stream analyzer's range callback before this image is submitted.
	static Result PlanSetup(uint64_t sourceCommandGpu, size_t commandBytes,
		size_t segmentCount, const Analyzer::Analysis& analysis, SetupPlan& plan)
	{
		plan = {};
		if (!analysis.setupOnly || analysis.drawCount != 0
			|| analysis.drawState.captured || segmentCount != 1
			|| commandBytes == 0 || commandBytes > kMaxCommandBytes
			|| !ValidGpuRange(sourceCommandGpu, commandBytes))
			return kInvalidProof;
		if (analysis.unbackedInstructionBase
			&& (!analysis.sourceLocations.sbaInstruction.valid
				|| !analysis.sourceLocations.sbaInstructionSize.valid
				|| analysis.sourceLocations.sbaInstruction.segmentIndex != 0
				|| analysis.sourceLocations.sbaInstructionSize.segmentIndex != 0
				|| analysis.sourceLocations.sbaInstruction.dwordOffset < 10
				|| analysis.sourceLocations.sbaInstructionSize.dwordOffset
					!= analysis.sourceLocations.sbaInstruction.dwordOffset + 5
				|| (analysis.stateBaseAddress.knownBaseMask
					& Analyzer::StateBaseAddressState::kInstructionBase) == 0
				|| (analysis.stateBaseAddress.knownSizeMask
					& Analyzer::StateBaseAddressState::kInstructionSize) == 0
				|| !analysis.stateBaseAddress.values.instruction.modifyEnable
				|| !analysis.stateBaseAddress.values.instructionSizeModifyEnable
				|| analysis.stateBaseAddress.values.instruction.address == 0
				|| analysis.stateBaseAddress.values.instructionSizeUnits == 0))
			return kInvalidProof;
		size_t mappingBytes = 0;
		if (!Align(commandBytes, 4096, mappingBytes))
			return kOverflow;
		plan.valid = true;
		plan.omitUnbackedInstructionBase = analysis.unbackedInstructionBase;
		plan.sourceCommandGpu = sourceCommandGpu;
		plan.commandBytes = commandBytes;
		plan.segmentCount = segmentCount;
		plan.commandMappingBytes = mappingBytes;
		plan.imageMappingBytes = mappingBytes;
		if (plan.omitUnbackedInstructionBase) {
			plan.instructionBaseLocation = analysis.sourceLocations.sbaInstruction;
			plan.instructionSizeLocation = analysis.sourceLocations.sbaInstructionSize;
			plan.instructionBaseAddress =
				analysis.stateBaseAddress.values.instruction.address;
			plan.instructionSizeUnits =
				analysis.stateBaseAddress.values.instructionSizeUnits;
		}
		return kSuccess;
	}

	static Result BuildSetup(const uint32_t* sourceCommand, size_t commandBytes,
		uint64_t sourceCommandGpu, size_t segmentCount, const SetupPlan& plan,
		const Analyzer::Analysis& analysis, uint64_t lifetimeToken,
		uint64_t ownerGpuAddress, void* destination, size_t destinationCapacity,
		CopyRange copyRange, RevalidateOwnerImage revalidate, void* context,
		OwnerImage& image)
	{
		image = {};
		if (sourceCommand == NULL || destination == NULL || copyRange == NULL
			|| revalidate == NULL || lifetimeToken == 0
			|| !plan.valid)
			return kInvalidArgument;
		if (!analysis.setupOnly || analysis.drawCount != 0
			|| analysis.drawState.captured || segmentCount != 1
			|| plan.omitUnbackedInstructionBase
				!= analysis.unbackedInstructionBase
			|| commandBytes == 0 || (commandBytes & 3) != 0
			|| !ValidGpuRange(sourceCommandGpu, commandBytes)
			|| plan.sourceCommandGpu != sourceCommandGpu
			|| plan.commandBytes != commandBytes
			|| plan.segmentCount != segmentCount
			|| !ValidGpuRange(ownerGpuAddress, plan.commandMappingBytes)
			|| (ownerGpuAddress & 4095) != 0
			|| plan.commandMappingBytes != plan.imageMappingBytes
			|| destinationCapacity < plan.imageMappingBytes
			|| RangesOverlap(ownerGpuAddress, plan.imageMappingBytes,
				sourceCommandGpu, commandBytes))
			return kInvalidProof;
		if (!copyRange(context, sourceCommandGpu, commandBytes, destination))
			return kCopyFailed;
		if (memcmp(sourceCommand, destination, commandBytes) != 0)
			return kCopyFailed;
		if (plan.omitUnbackedInstructionBase) {
			if (!analysis.unbackedInstructionBase
				|| !SameLocation(plan.instructionBaseLocation,
					analysis.sourceLocations.sbaInstruction)
				|| !SameLocation(plan.instructionSizeLocation,
					analysis.sourceLocations.sbaInstructionSize)
				|| plan.instructionBaseAddress
					!= analysis.stateBaseAddress.values.instruction.address
				|| plan.instructionSizeUnits
					!= analysis.stateBaseAddress.values.instructionSizeUnits
				|| !DisableSbaBaseModify((uint32_t*)destination, commandBytes,
					plan.instructionBaseLocation,
					plan.instructionBaseAddress)
				|| !DisableSbaSizeModify((uint32_t*)destination, commandBytes,
					plan.instructionSizeLocation,
					plan.instructionSizeUnits))
				return ClearAndFail(image, kInvalidProof);
		}

		image.cpuBase = destination;
		image.gpuBase = ownerGpuAddress;
		image.commandBytes = commandBytes;
		image.commandMappingBytes = plan.commandMappingBytes;
		image.imageBytes = commandBytes;
		image.imageMappingBytes = plan.imageMappingBytes;
		image.lifetimeToken = lifetimeToken;
		image.resourceCount = 1;
		image.resources[0] = {destination, ownerGpuAddress,
			commandBytes, plan.commandMappingBytes, false, kCommand,
			sourceCommandGpu, commandBytes, {}, {}, 0};
		if (!revalidate(context, image, (const uint32_t*)destination,
				commandBytes))
			return ClearAndFail(image, kRevalidationFailed);
		return kSuccess;
	}

	// Pure layout pass. The returned sorted page spans can be bound with
	// independent GPU permissions before the caller reacquires its root lease.
	static Result PlanDraw(uint64_t sourceCommandGpu, size_t commandBytes,
		size_t segmentCount, const Analyzer::Analysis& analysis,
		const ShaderSpan& vertexShader, const ShaderSpan& fragmentShader,
		const IntelN100Gen12RenderTargetValidator::Metadata& target,
		DrawPlan& plan)
	{
		const SampledResourceView empty = {};
		return PlanDraw(sourceCommandGpu, commandBytes, segmentCount, analysis,
			vertexShader, fragmentShader, target, empty, plan);
	}

	static Result PlanDraw(uint64_t sourceCommandGpu, size_t commandBytes,
		size_t segmentCount, const Analyzer::Analysis& analysis,
		const ShaderSpan& vertexShader, const ShaderSpan& fragmentShader,
		const IntelN100Gen12RenderTargetValidator::Metadata& target,
		const SampledResourceView& sampledView, DrawPlan& plan)
	{
		plan = {};
		if (!BuildSampledSnapshot(analysis.drawState, analysis.rectangleCopy.valid,
				vertexShader, fragmentShader, target,
			sampledView, plan.sampled))
			return ClearPlanAndFail(plan, kInvalidProof);
		if (!ValidDrawProof(analysis, vertexShader, fragmentShader, target,
				commandBytes, segmentCount, plan.sampled.enabled)
			|| !ValidGpuRange(sourceCommandGpu, commandBytes))
			return ClearPlanAndFail(plan, kInvalidProof);
		plan.sourceCommandGpu = sourceCommandGpu;
		plan.commandBytes = commandBytes;
		plan.segmentCount = segmentCount;
		plan.instructionBase = analysis.drawState.stateBaseAddress.values
			.instruction.address;
		plan.surfaceBase = analysis.drawState.stateBaseAddress.values
			.surfaceState.address;
		plan.vertexKernel = vertexShader.gpuAddress;
		plan.fragmentKernel = fragmentShader.gpuAddress;
		plan.fragmentOnly = analysis.drawState.rectangleClear || analysis.rectangleCopy.valid;
		plan.tableAddress = target.BindingTableAddress();
		plan.surfaceAddress = target.SurfaceStateAddress();
		plan.targetAddress = target.RenderFootprint().BaseAddress();
		plan.targetBytes = (size_t)target.RenderFootprint().MainImageBytes();
		const uint64_t targetBaseAlignment = target.RenderFootprint().BaseAlignment();
		if (targetBaseAlignment > SIZE_MAX)
			return ClearPlanAndFail(plan, kInvalidProof);
		plan.targetGpuAlignment = (size_t)targetBaseAlignment;
		plan.bindingTableIndex = target.BindingTableIndex();
		plan.sourceLocations = analysis.drawState.sourceLocations;
		plan.indexed = analysis.drawState.indexed;
		plan.indexBuffer = analysis.drawState.indexBuffer;
		plan.directDraw = analysis.drawState.directDraw;
		plan.indexRange = analysis.drawState.indexRange;
		plan.firstIndexLocation = analysis.drawState.firstIndexLocation;
		if (!LayoutDrawDynamicState(analysis.drawState, plan.fragmentOnly, plan.sampled.dynamicBlockBytes,
				plan.dynamic))
			return ClearPlanAndFail(plan, kInvalidProof);
		memcpy(plan.entryBytes, target.BindingTableEntryBytes(),
			sizeof(plan.entryBytes));
		memcpy(plan.surfaceBytes, target.SurfaceStateBytes(),
			sizeof(plan.surfaceBytes));

		size_t cursor = 0;
		if (!AddPlannedSpan(plan, sourceCommandGpu, commandBytes, commandBytes,
				false, kCommand, 4096, cursor))
			return ClearPlanAndFail(plan, kCapacityExceeded);
		PlannedSpan& commandSpan = plan.spans[0];
		plan.commandMappingBytes = commandSpan.mappingBytes;
		if ((!plan.fragmentOnly && !AddPlannedSpan(plan, vertexShader.gpuAddress,
				vertexShader.byteSize, vertexShader.byteSize, false, kVertexShader,
				4096, cursor))
			|| !AddPlannedSpan(plan, fragmentShader.gpuAddress,
				fragmentShader.byteSize, fragmentShader.byteSize, false,
				kFragmentShader, 4096, cursor))
			return ClearPlanAndFail(plan, kCapacityExceeded);

		if (analysis.drawState.indexed) {
			Geometry::IndexSnapshotRange checkedIndexRange = {};
			if (!analysis.drawState.indexBuffer.valid
				|| analysis.drawState.indexRange.byteSize == 0
				|| analysis.drawState.indexRange.byteSize > UINT32_MAX
				|| analysis.drawState.indexBuffer.buffer.byteSize > UINT32_MAX
				|| !analysis.drawState.indexBuffer.addressLocation.valid
				|| !analysis.drawState.indexBuffer.sizeLocation.valid
				|| !analysis.drawState.firstIndexLocation.valid
				|| Geometry::GetIndexSnapshotRange(
					analysis.drawState.directDraw,
					&analysis.drawState.indexBuffer.buffer, checkedIndexRange)
					!= Geometry::Success
				|| checkedIndexRange.gpuAddress
					!= analysis.drawState.indexRange.gpuAddress
				|| checkedIndexRange.byteSize
					!= analysis.drawState.indexRange.byteSize
				|| !AddPlannedSpan(plan,
					analysis.drawState.indexRange.gpuAddress,
					analysis.drawState.indexRange.byteSize,
					analysis.drawState.indexRange.byteSize, false,
					kIndexBuffer, analysis.drawState.indexBuffer.buffer.indexSize,
					cursor))
				return ClearPlanAndFail(plan, kInvalidProof);
			PlannedSpan& indexSpan = plan.spans[plan.spanCount - 1];
			indexSpan.pointerLocation =
				analysis.drawState.indexBuffer.addressLocation;
			indexSpan.sizeLocation = analysis.drawState.indexBuffer.sizeLocation;
			indexSpan.sourceSizeValue = (uint32_t)
				analysis.drawState.indexBuffer.buffer.byteSize;
		}

		const Analyzer::DrawStateSnapshot& draw = analysis.drawState;
		for (size_t i = 0; i < draw.fetchRangeCount; ++i) {
			const Analyzer::Geometry::FetchRange& fetch = draw.fetchRanges[i];
			const Analyzer::VertexBufferSource* source = FindVertexBuffer(draw,
				fetch.binding);
			if (source == NULL || fetch.byteSize == 0
				|| fetch.gpuAddress < source->gpuAddress)
				return ClearPlanAndFail(plan, kInvalidProof);
			uint64_t fetchEnd;
			uint64_t sourceEnd;
			if (!Add(fetch.gpuAddress, fetch.byteSize, fetchEnd)
				|| !Add(source->gpuAddress, source->byteSize, sourceEnd)
				|| fetchEnd > sourceEnd)
				return ClearPlanAndFail(plan, kInvalidRange);
			const size_t prefix = (size_t)(fetch.gpuAddress - source->gpuAddress);
			if (prefix > SIZE_MAX - fetch.byteSize)
				return ClearPlanAndFail(plan, kOverflow);
			const size_t copyBytes = prefix + fetch.byteSize;
			if (copyBytes > UINT32_MAX
				|| !AddPlannedSpan(plan, source->gpuAddress, copyBytes,
					copyBytes, false, kVertexFetch, 4096, cursor))
				return ClearPlanAndFail(plan, kCapacityExceeded);
			PlannedSpan& planned = plan.spans[plan.spanCount - 1];
			planned.pointerLocation = source->pointerLocation;
			planned.sizeLocation = source->sizeLocation;
			planned.sourceSizeValue = (uint32_t)source->byteSize;
			planned.vertexBinding = source->binding;
		}

		if (plan.sampled.enabled) {
			if (!AddPlannedSpan(plan, 0, 0, plan.sampled.surfaceBlockBytes,
				false, kSurfaceState, 4096, cursor)
				|| !AddPlannedSpan(plan, 0, 0, plan.dynamic.bytes,
					false, kDynamicState, 4096,
					cursor))
				return ClearPlanAndFail(plan, kCapacityExceeded);
			for (size_t i = 0; i < plan.sampled.payloadCount; ++i) {
				const SampledPayloadPlan& payload = plan.sampled.payloads[i];
				if (!AddPlannedSpan(plan, payload.sourceGpu, payload.byteSize,
					payload.byteSize, false, kSampledImage, 4096, cursor))
					return ClearPlanAndFail(plan, kCapacityExceeded);
			}
		} else {
			const size_t tableBytes =
				((size_t)target.BindingTableIndex() + 1) * sizeof(uint32_t);
			if (!AddPlannedSpan(plan, target.BindingTableAddress(),
				sizeof(uint32_t), tableBytes, false, kBindingTable, 4096,
				cursor)
				|| !AddPlannedSpan(plan, target.SurfaceStateAddress(),
					SurfacePolicy::kRenderSurfaceStateBytes,
					SurfacePolicy::kRenderSurfaceStateBytes, false,
					kSurfaceState, 4096, cursor))
				return ClearPlanAndFail(plan, kCapacityExceeded);
		}
		if (!plan.sampled.enabled && plan.dynamic.bytes != 0
			&& !AddPlannedSpan(plan, 0, 0, plan.dynamic.bytes, false,
				kDynamicState, 4096, cursor))
			return ClearPlanAndFail(plan, kCapacityExceeded);
		if (!AddPlannedSpan(plan, target.RenderFootprint().BaseAddress(),
			(size_t)target.RenderFootprint().MainImageBytes(),
			(size_t)target.RenderFootprint().MainImageBytes(), true,
			kRenderTarget, 4096, cursor))
			return ClearPlanAndFail(plan, kCapacityExceeded);
		if (analysis.scratchWrites.count != 0
			&& !AddPlannedSpan(plan, analysis.scratchWrites.address,
				sizeof(uint64_t), sizeof(uint64_t), true, kPostSyncScratch,
				4096, cursor))
			return ClearPlanAndFail(plan, kCapacityExceeded);
		if (!ScratchDisjointFromTargetState(analysis.scratchWrites, target)
			|| !PlanSourcesDisjoint(plan)
			|| !SampledSourcesDisjoint(sampledView, plan)
			|| !DynamicSourcesDisjoint(analysis.drawState, target, sampledView, plan))
			return ClearPlanAndFail(plan, kInvalidRange);
		const PlannedSpan& last = plan.spans[plan.spanCount - 1];
		if (last.logicalBytes > SIZE_MAX - last.imageOffset)
			return ClearPlanAndFail(plan, kOverflow);
		plan.imageBytes = last.imageOffset + last.logicalBytes;
		plan.imageMappingBytes = cursor;
		return kSuccess;
	}

	static bool ValidateTwoPassColorTargets(const Analyzer::StagedDrawAnalysis& staged,
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const SampledResolver::Output& sampled, const uint8_t* staging, size_t stagingBytes,
		const DualColorTargetProof* dualColor = NULL)
	{
		if (!staged.HasCompleteTwoPassSequence() || staged.dualColorTargets != (dualColor != NULL))
			return false;
		if (dualColor != NULL) {
			const auto& a = targets[staged.ClearIndex()];
			const auto& b = targets[staged.SecondSceneClearIndex()];
			const auto& scene = targets[staged.TriangleIndex()];
			const auto* rt1 = dualColor->sceneTarget1;
			const auto* right = dualColor->rightPresentation;
			uint64_t entry = 0;
			if (rt1 == NULL || right == NULL || right->input == NULL || right->output == NULL
				|| right->staging == NULL || a.BindingTableIndex() != 0 || scene.BindingTableIndex() != 0
				|| b.BindingTableIndex() != 0 || rt1->BindingTableIndex() != 1
				|| !Add(scene.EntryOwner().requestedAddress, sizeof(uint32_t), entry)
				|| rt1->EntryOwner().requestedAddress != entry
				|| rt1->EntryOwner().handle != scene.EntryOwner().handle
				|| rt1->EntryOwner().allocationBase != scene.EntryOwner().allocationBase
				|| rt1->EntryOwner().allocationBytes != scene.EntryOwner().allocationBytes
				|| a.RenderFootprint().y64k.width != b.RenderFootprint().y64k.width
				|| a.RenderFootprint().y64k.height != b.RenderFootprint().y64k.height
				|| Depth::Overlaps(a.Target(), b.Target())
				|| !StagedTargetChain::ValidateTwoPass(b, *rt1, targets[staged.SecondClearIndex()],
					targets[staged.LastPresentationIndex()], *right->output, right->staging,
					right->stagingBytes, true))
				return false;
		}
		for (size_t draw = staged.TriangleIndex(); draw <= staged.LastSceneDrawIndex(); ++draw) {
			const size_t table = TwoPassTableOperation(staged, draw);
			if ((table != draw && memcmp(targets[table].SurfaceStateBytes(),
					targets[draw].SurfaceStateBytes(), SurfacePolicy::kRenderSurfaceStateBytes) != 0)
				|| !StagedTargetChain::ValidateTwoPass(targets[staged.ClearIndex()], targets[draw],
					targets[staged.SecondClearIndex()], targets[staged.SecondTriangleIndex()],
					sampled, staging, stagingBytes))
				return false;
		}
		return true;
	}

	static Result AppendTwoPassTargetSpans(
		const Analyzer::StagedDrawAnalysis& staged,
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const SampledResolver::Output& sampled, const uint8_t* staging,
		size_t stagingBytes, StagedDrawPlan& plan, size_t& cursor,
		const DualColorTargetProof* dualColor = NULL)
	{
		if (!plan.twoPass || plan.spanCount == 0 || plan.spanCount > kMaxResources - 2
			|| !ValidateTwoPassColorTargets(staged, targets, sampled, staging, stagingBytes, dualColor)
			|| staged.twoPassReadback != (plan.linearReadbackDescriptorOffset != 0))
			return kInvalidProof;
		StagedTargetChain::TwoPassImageLayout layout = {};
		if (!StagedTargetChain::PlanTwoPassImageLayout(targets[staged.ClearIndex()], targets[staged.SecondClearIndex()],
			cursor, layout))
			return kInvalidProof;
		if (layout.sceneOffset < cursor)
			return kInvalidProof;
		if (layout.sceneOffset != cursor) {
			const size_t paddingBytes = layout.sceneOffset - cursor;
			if (!AddPlannedSpan(plan, 0, 0, paddingBytes, false, kOwnerPadding,
				4096, cursor) || cursor != layout.sceneOffset)
				return kCapacityExceeded;
		}
		const size_t sceneSpan = plan.spanCount;
		if (!AddPlannedSpan(plan, targets[staged.ClearIndex()].Target().requestedAddress,
			(size_t)targets[staged.ClearIndex()].Target().requestedBytes,
			(size_t)targets[staged.ClearIndex()].Target().requestedBytes, true, kRenderTarget,
			layout.targetAlignment, cursor)
			|| plan.spans[sceneSpan].imageOffset != layout.sceneOffset)
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.attachment = (uint8_t)sceneSpan;
		const size_t presentSpan = plan.spanCount;
		if (!AddPlannedSpan(plan, targets[staged.SecondClearIndex()].Target().requestedAddress,
			(size_t)targets[staged.SecondClearIndex()].Target().requestedBytes,
			(size_t)targets[staged.SecondClearIndex()].Target().requestedBytes, true, kRenderTarget,
			layout.targetAlignment, cursor)
			|| plan.spans[presentSpan].imageOffset != layout.presentOffset)
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.readback = (uint8_t)presentSpan;
		plan.targetGpuAlignment = layout.targetAlignment;
		if (dualColor != NULL) {
			const auto& secondary = targets[staged.SecondSceneClearIndex()];
			const auto& target = secondary.Target();
			size_t aligned = 0;
			if (secondary.RenderFootprint().BaseAlignment() != layout.targetAlignment
				|| target.requestedBytes > SIZE_MAX || !Align(cursor, layout.targetAlignment, aligned)
				|| (aligned != cursor && !AddPlannedSpan(plan, 0, 0, aligned - cursor,
					false, kOwnerPadding, 4096, cursor)))
				return ClearStagedPlanAndFail(plan, kInvalidRange);
			plan.secondaryAttachment = (uint8_t)plan.spanCount;
			if (!AddPlannedSpan(plan, target.requestedAddress, (size_t)target.requestedBytes,
				(size_t)target.requestedBytes, true, kRenderTarget, layout.targetAlignment, cursor))
				return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		}
		if (plan.linearReadbackDescriptorOffset != 0) {
			plan.linearReadback = (uint8_t)plan.spanCount;
			if (!AddPlannedSpan(plan, targets[staged.ReadbackIndex()].Target().requestedAddress,
				(size_t)targets[staged.ReadbackIndex()].Target().requestedBytes,
				(size_t)targets[staged.ReadbackIndex()].Target().requestedBytes, true, kReadbackBuffer,
				4096, cursor))
				return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		}
		plan.imageBytes = dualColor != NULL ? cursor : layout.imageBytes;
		plan.imageMappingBytes = dualColor != NULL ? cursor : layout.imageMappingBytes;
		return kSuccess;
	}

	// Keep the per-operation binding tables disjoint from the scene target,
	// presentation target, and sampled scene descriptor. The sampled descriptor
	// is a separate surface state whose payload points to the scene span.
	static bool LayoutTwoPassSurfaceDescriptors(StagedDrawPlan& plan,
		const Analyzer::StagedDrawAnalysis& staged, size_t operationTableBytes, size_t& surfaceBytes)
	{
		surfaceBytes = 0;
		const bool hasReadback = staged.twoPassReadback;
		if (!staged.HasCompleteTwoPassSequence() || !plan.twoPass || plan.sampled.pairCount != 1
			|| plan.sampled.payloadCount != 1 || operationTableBytes == 0
			|| (operationTableBytes & 63) != 0 || operationTableBytes < (staged.count + 1) * 32
			|| operationTableBytes > 4096)
			return false;

		const size_t sceneOffset = operationTableBytes;
		const size_t sceneDrawOffset = sceneOffset + 64;
		const size_t presentClearOffset = sceneDrawOffset + 64;
		const size_t presentOffset = presentClearOffset + 64;
		const size_t sampledSceneOffset = presentOffset + 64;
		surfaceBytes = sampledSceneOffset + 64;
		if (plan.sceneInputSampled.enabled) {
			plan.sceneInputTextureDescriptorOffset = (uint32_t)surfaceBytes;
			surfaceBytes += 64;
			plan.sceneInputSampled.payloads[0].surfaceBlockOffset =
				plan.sceneInputTextureDescriptorOffset;
			plan.sceneInputSampled.pixelTableOffset =
				(uint32_t)((TwoPassTableOperation(staged,
					staged.TriangleIndex()) + 1) * 32);
		}
		if (hasReadback) {
			plan.linearReadbackDescriptorOffset = (uint32_t)surfaceBytes;
			plan.sampledPresentDescriptorOffset = (uint32_t)(surfaceBytes + 64);
			surfaceBytes += 128;
		}
		if (staged.dualColorTargets) {
			plan.secondaryClearDescriptorOffset = (uint32_t)surfaceBytes;
			plan.secondaryDrawDescriptorOffset = (uint32_t)surfaceBytes + 64;
			plan.rightPresentDescriptorOffset = (uint32_t)surfaceBytes + 128;
			plan.secondarySampled.payloads[0].surfaceBlockOffset = (uint32_t)surfaceBytes + 192;
			plan.secondarySampled.targetSurfaceBlockOffset = plan.rightPresentDescriptorOffset;
			surfaceBytes += 256;
			plan.secondarySampled.surfaceBlockBytes = surfaceBytes;
		}
		surfaceBytes += staged.additionalSceneDraws * 64;
		if (surfaceBytes > 4096)
			return false;

		plan.attachmentDescriptorOffset = (uint32_t)sceneOffset;
		plan.sceneDrawDescriptorOffset = (uint32_t)sceneDrawOffset;
		plan.presentClearDescriptorOffset = (uint32_t)presentClearOffset;
		plan.readbackDescriptorOffset = (uint32_t)presentOffset;
		plan.sampledTextureDescriptorOffset = (uint32_t)sampledSceneOffset;
		plan.sampled.payloads[0].surfaceBlockOffset = (uint32_t)sampledSceneOffset;
		plan.sampled.targetSurfaceBlockOffset = (uint32_t)presentOffset;
		plan.sampled.surfaceBlockBytes = surfaceBytes;
		if (plan.sceneInputSampled.enabled)
			plan.sceneInputSampled.surfaceBlockBytes = surfaceBytes;
		for (size_t i = 0; i < staged.count; ++i) {
			plan.operations[i].targetDescriptorOffset =
				TwoPassTargetDescriptorOffset(plan, staged, i);
			plan.operations[i].sampledDescriptorOffset = i == staged.SecondTriangleIndex()
				? plan.sampledTextureDescriptorOffset : (hasReadback && i == staged.ReadbackIndex()
					? plan.sampledPresentDescriptorOffset : 0);
			if (staged.dualColorTargets && i == staged.LastPresentationIndex())
				plan.operations[i].sampledDescriptorOffset = plan.secondarySampled.payloads[0].surfaceBlockOffset;
			if (plan.sceneInputSampled.enabled
				&& i == staged.TriangleIndex())
				plan.operations[i].sampledDescriptorOffset =
					plan.sceneInputTextureDescriptorOffset;
		}
		return true;
	}

	static bool RecordTwoPassDependencies(const Analyzer::StagedDrawAnalysis& staged,
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		StagedDrawPlan& plan)
	{
		if (!plan.twoPass || !ValidateTwoPassFetchRangeShape(staged)
			|| !ValidateTwoPassSynchronizationOrder(staged, plan.commandBytes)
			|| plan.attachment >= plan.spanCount || plan.readback >= plan.spanCount
			|| plan.attachment == plan.readback
			|| (staged.twoPassReadback && (plan.linearReadback >= plan.spanCount
				|| plan.spans[plan.linearReadback].kind != kReadbackBuffer))
			|| plan.spans[plan.attachment].kind != kRenderTarget
			|| plan.spans[plan.readback].kind != kRenderTarget)
			return false;

		const size_t clear = staged.ClearIndex();
		const size_t first = staged.TriangleIndex();
		const size_t last = staged.LastSceneDrawIndex();
		const size_t presentClear = staged.SecondClearIndex();
		const size_t presentDraw = staged.SecondTriangleIndex();
		const size_t readback = staged.ReadbackIndex();
		if (staged.sceneDepthClear && (plan.depth == 0 || plan.depth >= plan.spanCount
				|| plan.spans[plan.depth].kind != kDepthAttachment || !plan.spans[plan.depth].gpuWrites))
			return false;
		const uint8_t sceneSpan = plan.attachment;
		const uint8_t presentSpan = plan.readback;
		const PlannedSpan& scene = plan.spans[sceneSpan];
		const PlannedSpan& present = plan.spans[presentSpan];
		if (scene.sourceGpu != targets[clear].Target().requestedAddress
			|| scene.sourceBytes != targets[clear].Target().requestedBytes
			|| scene.logicalBytes != targets[clear].Target().requestedBytes
			|| !scene.gpuWrites
			|| present.sourceGpu != targets[presentClear].Target().requestedAddress
			|| present.sourceBytes != targets[presentClear].Target().requestedBytes
			|| present.logicalBytes != targets[presentClear].Target().requestedBytes
			|| !present.gpuWrites)
			return false;
		if (staged.twoPassReadback) {
			const PlannedSpan& linear = plan.spans[plan.linearReadback];
			if (linear.sourceGpu != targets[readback].Target().requestedAddress
				|| linear.sourceBytes != targets[readback].Target().requestedBytes
				|| linear.logicalBytes != targets[readback].Target().requestedBytes
				|| !linear.gpuWrites || linear.kind != kReadbackBuffer)
				return false;
		}
		for (size_t i = 0; i < staged.count; ++i) {
			StagedOperationPlan& operation = plan.operations[i];
			const auto& draw = staged.operations[i];
			operation.targetSpan = i < clear ? plan.depth : (i <= last ? sceneSpan
				: (i == readback ? plan.linearReadback : presentSpan));
			if (staged.dualColorTargets && i == staged.SecondSceneClearIndex())
				operation.targetSpan = plan.secondaryAttachment;
			operation.sampledSourceSpan = StagedDrawPlan::kNoStagedSpan;
			operation.dependencyMask = 0;
			const uint32_t expectedDescriptor =
				TwoPassTargetDescriptorOffset(plan, staged, i);
			if ((i < clear ? operation.fragmentProgram != 0 : (operation.fragmentProgram >= plan.spanCount
				|| plan.spans[operation.fragmentProgram].kind != kFragmentShader))
				|| operation.targetDescriptorOffset != expectedDescriptor
				|| operation.bindingTableOffset != (i < clear ? 0 : (TwoPassTableOperation(staged, i) + 1) * 32))
				return false;
			if (((i >= first && i <= last) || (i >= presentDraw && i <= staged.LastPresentationIndex()))
				&& (operation.vertexProgram >= plan.spanCount
					|| plan.spans[operation.vertexProgram].kind != kVertexShader))
				return false;
			if (draw.indexed != (operation.indexBuffer != 0))
				return false;
			if (draw.indexed && (operation.indexBuffer >= plan.spanCount
				|| plan.spans[operation.indexBuffer].kind != kIndexBuffer))
				return false;
			for (size_t fetch = 0; fetch < draw.fetchRangeCount; ++fetch) {
				if (operation.vertexFetch[fetch] >= plan.spanCount
					|| plan.spans[operation.vertexFetch[fetch]].kind != kVertexFetch)
					return false;
			}
		}
		static_assert(Analyzer::StagedDrawAnalysis::kMaxOperationCount <= 8,
			"every operation must fit in the dependency mask");
		plan.dependencyCount = 0;
		const auto record = [&](size_t producer, size_t consumer, uint8_t span,
				Analyzer::SourceLocation flush, Analyzer::SourceLocation invalidate) {
			if (producer >= consumer || consumer >= staged.count
				|| plan.dependencyCount >= StagedDrawPlan::kTwoPassDependencyCount)
				return false;
			plan.dependencies[plan.dependencyCount++] = {(uint8_t)producer, (uint8_t)consumer,
				span, flush, invalidate};
			plan.operations[consumer].dependencyMask |= (uint8_t)(1u << producer);
			return true;
		};
		for (size_t draw = first; draw <= last; ++draw) {
			const Analyzer::SourceLocation ordered = {};
			if (!record(staged.dualColorTargets ? clear : draw - 1, draw, sceneSpan, draw == first ? staged.clearFlush : ordered, {})
				|| (staged.sceneDepthClear && !record(draw == first ? 0 : draw - 1,
					draw, plan.depth, draw == first ? staged.depthClearFlush : ordered, {})))
				return false;
		}
		plan.operations[presentDraw].sampledSourceSpan = sceneSpan;
		if (!record(last, presentDraw, sceneSpan, staged.renderFlush, staged.samplerInvalidate)
			|| !record(presentClear, presentDraw, presentSpan, staged.secondClearFlush, {}))
			return false;
		if (staged.dualColorTargets) {
			const size_t right = staged.LastPresentationIndex();
			const size_t second = staged.SecondSceneClearIndex();
			const uint8_t span = plan.secondaryAttachment;
			if (span == 0 || span >= plan.spanCount || span == sceneSpan || span == presentSpan
				|| plan.spans[span].kind != kRenderTarget || !plan.spans[span].gpuWrites
				|| plan.spans[span].sourceGpu != targets[second].Target().requestedAddress
				|| plan.spans[span].sourceBytes != targets[second].Target().requestedBytes
				|| !record(second, first, span, staged.clearFlush, {})
				|| !record(last, right, span, staged.renderFlush, staged.samplerInvalidate)
				|| !record(presentDraw, right, presentSpan, {}, {}))
				return false;
			plan.operations[first].secondaryTargetSpan = span;
			plan.operations[right].sampledSourceSpan = span;
		}
		if (staged.twoPassReadback) {
			plan.operations[readback].sampledSourceSpan = presentSpan;
			if (!record(presentDraw, readback, presentSpan, staged.secondRenderFlush,
					staged.readbackInvalidate))
				return false;
		}
		plan.completionFlush = staged.twoPassReadback ? staged.readbackFlush : staged.secondRenderFlush;
		plan.terminalDisable = staged.terminalDisable;
		return true;
	}

	static Result ReserveStagedCps(const Analyzer::StagedDrawAnalysis& staged,
		size_t commandBytes, size_t& dynamicBytes, StagedDrawPlan& plan)
	{
		if (!staged.cpsPointer.valid)
			return staged.cpsSync.valid ? kInvalidProof : kSuccess;
		const size_t groupBytes = IntelN100Gen12CpsGroup::kGroupBytes;
		const auto& sba = staged.operations[0].stateBaseAddress;
		const uint64_t heapBytes = uint64_t(sba.values.dynamicStateSizeUnits) * 4096;
		if (staged.textured || !ValidLocation(staged.cpsSync, commandBytes, 6)
			|| !ValidLocation(staged.cpsPointer, commandBytes, 1)
			|| staged.cpsSync.segmentIndex != staged.cpsPointer.segmentIndex
			|| staged.cpsSync.dwordOffset + 7 != staged.cpsPointer.dwordOffset
			|| staged.cpsOffset == 0 || (staged.cpsOffset & 31) != 0
			|| !ValidGpuRange(staged.cpsAddress, groupBytes)
			|| staged.cpsAddress < sba.values.dynamicState.address
			|| staged.cpsAddress - sba.values.dynamicState.address != staged.cpsOffset
			|| staged.cpsOffset > heapBytes || groupBytes > heapBytes - staged.cpsOffset)
			return kInvalidProof;
		if (dynamicBytes == 0
			|| !Align(dynamicBytes, IntelN100Gen12CpsGroup::kAlignment, dynamicBytes)
			|| dynamicBytes > 4096 - groupBytes)
			return kCapacityExceeded;
		plan.cpsOffset = (uint32_t)dynamicBytes;
		dynamicBytes += groupBytes;
		return kSuccess;
	}

	// Clears consume fetches too. Keep inherited dynamic references at
	// identical owner offsets across all operations that share them.
	static Result PlanTwoPassOperationResources(const Analyzer::StagedDrawAnalysis& staged,
		size_t i, StagedDrawPlan& plan, size_t& cursor, size_t& dynamicBytes,
		StagedPlanDiagnostic* diagnostic)
	{
		if (i >= staged.count || i >= Analyzer::StagedDrawAnalysis::kMaxOperationCount)
			return ClearStagedPlanAndFail(plan, kInvalidProof);
		const auto& draw = staged.operations[i];
		const auto& sba = draw.stateBaseAddress;
		auto& planned = plan.operations[i];
		const auto fail = [&](Result result, StagedPlanDiagnostic cause) {
			if (diagnostic != NULL)
				*diagnostic = cause;
			return ClearStagedPlanAndFail(plan, result);
		};
		if (!PlanStagedFetches(plan, planned, draw, cursor, true))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);

		for (size_t kind = 0; kind < DrawDynamicPolicy::kCount; ++kind) {
			const auto& ref = draw.dynamicState.references[kind];
			if (!ref.location.valid)
				continue;
			const auto descriptor = DrawDynamicPolicy::Describe(
				(DrawDynamicPolicy::Kind)kind);
			const uint64_t dynamicBase = sba.values.dynamicState.address;
			const uint64_t dynamicSize = uint64_t(sba.values.dynamicStateSizeUnits) * 4096;
			if ((sba.knownBaseMask & Analyzer::StateBaseAddressState::kDynamicStateBase) == 0
				|| (sba.knownSizeMask & Analyzer::StateBaseAddressState::kDynamicStateSize) == 0
				|| ref.address < dynamicBase || ref.address - dynamicBase > dynamicSize
				|| descriptor.bytes > dynamicSize - (ref.address - dynamicBase))
				return ClearStagedPlanAndFail(plan, kInvalidRange);
			bool shared = false;
			for (size_t previousOp = 0; previousOp <= i && !shared; ++previousOp) {
			const size_t kindLimit = previousOp == i ? kind
				: (size_t)DrawDynamicPolicy::kCount;
				for (size_t previousKind = 0; previousKind < kindLimit; ++previousKind) {
					const auto& previousRef = staged.operations[previousOp].dynamicState.references[previousKind];
					if (!previousRef.location.valid)
						continue;
					const auto previousDescriptor = DrawDynamicPolicy::Describe(
						(DrawDynamicPolicy::Kind)previousKind);
					if (ref.address == previousRef.address
						&& descriptor.bytes == previousDescriptor.bytes) {
						if (previousKind != kind)
							return fail(kInvalidProof, kStagedPlanDiagnosticDynamicOverlap);
						planned.dynamicOffsets[kind] = plan.operations[previousOp].dynamicOffsets[previousKind];
					shared = true;
					break;
					}
					if (RangesOverlap(ref.address, descriptor.bytes,
						previousRef.address, previousDescriptor.bytes))
						return fail(kInvalidRange, kStagedPlanDiagnosticDynamicOverlap);
				}
			}
			if (shared)
				continue;
			if (!Align(dynamicBytes, descriptor.alignment, dynamicBytes)
				|| dynamicBytes > 4096 - descriptor.bytes)
				return ClearStagedPlanAndFail(plan, kCapacityExceeded);
			planned.dynamicOffsets[kind] = (uint32_t)dynamicBytes;
			dynamicBytes += descriptor.bytes;
		}
		for (size_t stage = 0; stage < 2; ++stage) {
			const auto& push = draw.pushConstants[stage];
			if (!push.valid)
				continue;
			const auto& stateBase = draw.stateBaseAddress;
			if ((stateBase.knownBaseMask
					& Analyzer::StateBaseAddressState::kDynamicStateBase) == 0
				|| (stateBase.knownSizeMask
					& Analyzer::StateBaseAddressState::kDynamicStateSize) == 0
				|| stateBase.values.dynamicStateSizeUnits == 0)
					return fail(kInvalidProof, kStagedPlanDiagnosticDynamicState);
			const uint64_t sourceBase = stateBase.values.dynamicState.address;
			const uint64_t sourceBytes = uint64_t(stateBase.values.dynamicStateSizeUnits) * 4096;
			for (size_t slot = 0; slot < Analyzer::PushConstantPolicy::kSlotCount; ++slot) {
				const auto& source = push.packet.ranges[slot];
				if (source.bytes == 0)
					continue;
				const bool inside = Analyzer::PushConstantPolicy::IsInside(sourceBase,
					sourceBytes, source.address, source.bytes);
				if (inside != (push.packet.externalHandles[slot] == 0)
					|| (!inside && RangesOverlap(source.address, source.bytes, sourceBase, sourceBytes)))
					return ClearStagedPlanAndFail(plan, kInvalidRange);
				bool shared = false;
				for (size_t previousOp = 0; previousOp <= i && !shared; ++previousOp) {
					const size_t stageLimit = previousOp == i ? stage + 1 : 2;
					for (size_t previousStage = 0; previousStage < stageLimit && !shared; ++previousStage) {
						const auto& previousPush = staged.operations[previousOp].pushConstants[previousStage];
						if (!previousPush.valid)
							continue;
						const size_t slotLimit = previousOp == i && previousStage == stage
							? slot : Analyzer::PushConstantPolicy::kSlotCount;
						for (size_t previousSlot = 0; previousSlot < slotLimit; ++previousSlot) {
							const auto& previous = previousPush.packet.ranges[previousSlot];
							if (previous.bytes == 0)
								continue;
							if (source.address == previous.address && source.bytes == previous.bytes) {
								planned.pushOffsets[stage][slot] = plan.operations[previousOp].pushOffsets[previousStage][previousSlot];
								shared = true;
								break;
							}
							if (RangesOverlap(source.address, source.bytes, previous.address, previous.bytes))
								return fail(kInvalidRange, kStagedPlanDiagnosticDynamicOverlap);
						}
					}
				}
				if (shared)
					continue;
				if (!Align(dynamicBytes, 32, dynamicBytes)
					|| dynamicBytes > 4096 || source.bytes > 4096 - dynamicBytes)
					return ClearStagedPlanAndFail(plan, kCapacityExceeded);
				planned.pushOffsets[stage][slot] = (uint32_t)dynamicBytes;
				dynamicBytes += source.bytes;
			}
		}
		return kSuccess;
	}

	// RM006 has a distinct seven-operation scene grammar. Keep its plan builder
	// separate from the qualified four/five-operation planner below so the latter
	// retains its original operation and resource layout.
	static Result PlanRm006StagedTwoPassDraw(uint64_t commandGpu,
		size_t commandBytes, const Analyzer::StagedDrawAnalysis& staged,
		const ShaderSpan (&vertexShaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const ShaderSpan (&fragmentShaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const SampledResourceView& sampledView, const Depth::Sequence& depth,
		const RawBufferReadView* rawViews,
		uint64_t expectedLease, uint64_t expectedTicket,
		StagedDrawPlan& plan, StagedPlanDiagnostic* diagnostic)
	{
		memset(&plan, 0, sizeof(plan));
		plan.twoPass = true;
		if (diagnostic != NULL)
			*diagnostic = kStagedPlanDiagnosticNone;
		const auto rejectRm006 = [&](StagedPlanDiagnostic cause) {
			if (diagnostic != NULL && *diagnostic == kStagedPlanDiagnosticNone)
				*diagnostic = cause;
			return ClearStagedPlanAndFail(plan, kInvalidProof);
		};
		if (!staged.twoPass || staged.textured || !staged.sceneDepthClear
			|| staged.additionalSceneDraws != 2 || staged.count != 7
			|| staged.ExpectedCount() != 7 || staged.twoPassReadback
			|| expectedLease == 0 || expectedTicket == 0
			|| commandBytes == 0 || commandBytes > kMaxCommandBytes
			|| (commandBytes & 3) != 0 || !ValidGpuRange(commandGpu, commandBytes)
			|| staged.scratchWrites.count == 0
			|| staged.scratchWrites.count > Analyzer::kMaxScratchWrites
			|| sampledView.input == NULL || sampledView.output == NULL
			|| sampledView.staging == NULL || rawViews == NULL)
			return rejectRm006(kStagedPlanDiagnosticRm006Input);
		if (!Depth::ValidateSequenceForOwner(depth, staged,
				commandBytes / sizeof(uint32_t), expectedLease, expectedTicket))
			return rejectRm006(kStagedPlanDiagnosticRm006DepthSequence);
		if (!ValidateRm006SceneTargetMetadata(targets))
			return rejectRm006(kStagedPlanDiagnosticRm006TargetMetadata);
		if (!ValidateRm006FetchRangeShape(staged) || !ValidateRm006SbaShape(staged)
			|| !ValidateTwoPassSynchronizationOrder(staged, commandBytes))
			return rejectRm006(kStagedPlanDiagnosticRm006CommandShape);
		if (vertexShaders[0].effects != NULL || fragmentShaders[0].effects != NULL)
			return rejectRm006(kStagedPlanDiagnosticRm006ClearState);

		if (!BuildSampledSnapshot(staged.operations[staged.SecondTriangleIndex()],
				false, vertexShaders[staged.SecondTriangleIndex()],
				fragmentShaders[staged.SecondTriangleIndex()],
				targets[staged.SecondTriangleIndex()], sampledView,
				plan.sampled, true, diagnostic)
			|| plan.sampled.rectangleCopy || plan.sampled.pairCount != 1
			|| plan.sampled.payloadCount != 1 || plan.sampled.samplerCount != 1)
			return rejectRm006(kStagedPlanDiagnosticRm006SampledSnapshot);
		if (!PlanRm006RawBufferReads(staged, vertexShaders, rawViews,
			expectedLease, expectedTicket, plan))
			return rejectRm006(kStagedPlanDiagnosticRm006RawReads);
		plan.sampledBindingTableIndex = plan.sampled.pairs[0].bindingTableIndex;
		plan.sampledSamplerIndex = plan.sampled.samplers[
			plan.sampled.pairs[0].samplerPlanIndex].samplerIndex;
		plan.sampled.payloads[0].surfaceBlockOffset = 0x200;

		size_t cursor = 0;
		if (!AddPlannedSpan(plan, commandGpu, commandBytes, commandBytes,
				false, kCommand, 4096, cursor))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.sourceCommandGpu = commandGpu;
		plan.commandBytes = commandBytes;
		plan.commandMappingBytes = plan.spans[0].mappingBytes;
		size_t dynamicBytes = 0;
		const auto& clear = staged.operations[0];
		if (!clear.captured || !clear.depth.clear || clear.rectangleClear
			|| clear.singleDirectDraw || clear.indexed || clear.renderStages.vertex.enabled
			|| clear.renderStages.pixel.active || EnabledPixelVariants(clear.renderStages.pixel) != 0
			|| clear.renderStages.pixel.bindingTablePointerOffset != 0)
			return rejectRm006(kStagedPlanDiagnosticRm006ClearState);
		const Result depthResources = PlanTwoPassOperationResources(staged, 0, plan,
			cursor, dynamicBytes, diagnostic);
		if (depthResources != kSuccess) {
			if (diagnostic != NULL && *diagnostic == kStagedPlanDiagnosticNone)
				*diagnostic = kStagedPlanDiagnosticRm006OperationResources;
			return depthResources;
		}
		for (size_t i = 1; i < staged.count; ++i) {
			const auto& draw = staged.operations[i];
			const auto& stages = draw.renderStages;
			const auto& fragment = fragmentShaders[i];
			StagedOperationPlan& operation = plan.operations[i];
			const bool drawOperation = (i >= 2 && i <= 4) || i == 6;
			const bool samplesScene = i == 6;
			operation.rawPayloadSpan = 0;
			// Spheres use distinct vertex tables but may inherit a single
			// pixel table pointer. One patch site can name only one owner table.
			const size_t table = TwoPassTableOperation(staged, i);
			if (table != i) {
				const auto& prior = staged.operations[table].renderStages.pixel;
				if (prior.bindingTablePointerOffset != stages.pixel.bindingTablePointerOffset
					|| prior.bindingTableEntryCount != stages.pixel.bindingTableEntryCount
					|| targets[table].BindingTableIndex() != targets[i].BindingTableIndex()
					|| memcmp(targets[table].SurfaceStateBytes(), targets[i].SurfaceStateBytes(),
						SurfacePolicy::kRenderSurfaceStateBytes) != 0)
					return rejectRm006(kStagedPlanDiagnosticRm006OperationState);
			}
			operation.bindingTableOffset = (uint32_t)(0x300 + (table - 1) * 32);
			if (!draw.captured || draw.rectangleClear != (i == 1 || i == 5)
				|| draw.singleDirectDraw != drawOperation
				|| stages.vertex.enabled != drawOperation
				|| EnabledPixelVariants(stages.pixel) != 1
				|| fragment.effects == NULL || !fragment.hasExactTrustedSpan
				|| fragment.effects->stage != IntelN100Gen12ShaderEffectPolicy::kFragmentStage
				|| fragment.effects->renderTargetWriteCount != 1
				|| targets[i].BindingTableIndex() > Validator::kMaxRenderTargetBindingTableIndex
				|| targets[i].BindingTableIndex() >= stages.pixel.bindingTableEntryCount
				|| fragment.effects->renderTargetBindingMask
					!= (UINT32_C(1) << targets[i].BindingTableIndex())
				|| fragment.effects->samplerSendCount != (samplesScene ? 1u : 0u)
				|| fragment.effects->uniquePairCount != (samplesScene ? 1u : 0u)
				|| fragment.effects->usesSamplerLoadLz
				|| !draw.stateBaseAddress.MatchesInstructionAddress(
					ActivePixelKernelOffset(stages.pixel), fragment.gpuAddress))
				return rejectRm006(kStagedPlanDiagnosticRm006OperationState);
			if (i == 6) {
				if (!draw.singleDirectDraw || draw.indexed || draw.fetchRangeCount != 0
					|| vertexShaders[i].effects == NULL
					|| !vertexShaders[i].hasExactTrustedSpan
					|| !ExactNoSamplerShader(vertexShaders[i],
						IntelN100Gen12ShaderEffectPolicy::kVertexStage,
						stages.vertex.samplerPrefetchCount)
					|| !draw.stateBaseAddress.MatchesInstructionAddress(
						stages.vertex.kernelStartPointer,
						vertexShaders[i].gpuAddress)
					|| !AddOrReusePlannedSpan(plan, vertexShaders[i].gpuAddress,
						vertexShaders[i].byteSize, vertexShaders[i].byteSize,
						false, kVertexShader, 4096, cursor,
						operation.vertexProgram))
					return rejectRm006(kStagedPlanDiagnosticRm006OperationState);
				operation.sampledDescriptorOffset = 0xc0;
			} else if (i >= 2 && i <= 4) {
				const auto& vertex = vertexShaders[i];
				if (vertex.effects == NULL || !vertex.hasExactTrustedSpan
					|| !IntelN100Gen12ShaderEffectPolicy::FitsVertexUrbEntry(
						*vertex.effects, draw.vertexUrbEntryBytes)
					|| !draw.stateBaseAddress.MatchesInstructionAddress(
						stages.vertex.kernelStartPointer, vertex.gpuAddress)
					|| !AddOrReusePlannedSpan(plan, vertex.gpuAddress, vertex.byteSize,
						vertex.byteSize, false, kVertexShader, 4096, cursor,
						operation.vertexProgram))
					return rejectRm006(kStagedPlanDiagnosticRm006OperationState);
				operation.vertexBindingTableOffset = 0;
				operation.rawDescriptorOffset = 0;
			} else if (draw.singleDirectDraw || draw.indexed || stages.vertex.enabled)
				return rejectRm006(kStagedPlanDiagnosticRm006ClearState);
			if (!AddOrReusePlannedSpan(plan, fragment.gpuAddress, fragment.byteSize,
					fragment.byteSize, false, kFragmentShader, 4096, cursor,
					operation.fragmentProgram))
				return ClearStagedPlanAndFail(plan, kCapacityExceeded);
			const Result resources = PlanTwoPassOperationResources(staged, i, plan,
				cursor, dynamicBytes, diagnostic);
			if (resources != kSuccess) {
				if (diagnostic != NULL && *diagnostic == kStagedPlanDiagnosticNone)
					*diagnostic = kStagedPlanDiagnosticRm006OperationResources;
				return resources;
			}
		}

		// Reserve deterministic owner heaps and the three writable target spans.
		// Descriptor offsets stay disjoint from all operation binding tables; RAW
		// descriptor tail allocation is derived by PlanRm006RawRelocations.
		const size_t surfaceBytes = 4096;
		if (!AddPlannedSpan(plan, 0, 0, surfaceBytes, false, kSurfaceState,
				4096, cursor))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.surfaceHeap = (uint8_t)(plan.spanCount - 1);
		plan.attachmentDescriptorOffset = 0x100;
		plan.sceneDrawDescriptorOffset = 0x140;
		plan.presentClearDescriptorOffset = 0x180;
		plan.readbackDescriptorOffset = 0x1c0;
		plan.sampledTextureDescriptorOffset = plan.sampled.payloads[0].surfaceBlockOffset;
		plan.sampledPresentDescriptorOffset = 0;
		plan.sampled.surfaceBlockBytes = 0;
		plan.sampled.pixelTableOffset = plan.operations[6].bindingTableOffset;
		plan.sampled.targetSurfaceBlockOffset = plan.readbackDescriptorOffset;
		const Result cpsResult = ReserveStagedCps(staged, commandBytes,
			dynamicBytes, plan);
		if (cpsResult != kSuccess)
			return ClearStagedPlanAndFail(plan, cpsResult);
		if (!Align(dynamicBytes, 32, dynamicBytes)
			|| dynamicBytes > 4096 - SamplerPolicy::kSamplerStateBytes)
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.operations[6].samplerOffset = (uint32_t)dynamicBytes;
		dynamicBytes += SamplerPolicy::kSamplerStateBytes;
		if (!Align(dynamicBytes, SamplerPolicy::kBorderColorAlignment, dynamicBytes)
			|| dynamicBytes > 4096 - SamplerPolicy::kBorderColorAlignment)
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.operations[6].borderOffset = (uint32_t)dynamicBytes;
		dynamicBytes += SamplerPolicy::kBorderColorAlignment;
		if (!AddPlannedSpan(plan, 0, 0, dynamicBytes, false, kDynamicState,
				4096, cursor))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.dynamicHeap = (uint8_t)(plan.spanCount - 1);

		plan.targetGpuAlignment = (size_t)targets[1].RenderFootprint().BaseAlignment();
		// BindKernelOwnedImageForLease requires an explicit segment for
		// every mapped page, including the gap before the aligned depth image.
		if (!AppendDepthAttachment(depth.attachment, plan, cursor))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.attachment = (uint8_t)plan.spanCount;
		if (!AddPlannedSpan(plan, targets[1].Target().requestedAddress,
				(size_t)targets[1].Target().requestedBytes,
				(size_t)targets[1].Target().requestedBytes, true, kRenderTarget,
				(size_t)targets[1].RenderFootprint().BaseAlignment(), cursor))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.readback = (uint8_t)plan.spanCount;
		if (!AddPlannedSpan(plan, targets[5].Target().requestedAddress,
				(size_t)targets[5].Target().requestedBytes,
				(size_t)targets[5].Target().requestedBytes, true, kRenderTarget,
				(size_t)targets[5].RenderFootprint().BaseAlignment(), cursor))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.scratch = (uint8_t)plan.spanCount;
		if (!AddPlannedSpan(plan, staged.scratchWrites.address, sizeof(uint64_t),
				sizeof(uint64_t), true, kPostSyncScratch, 4096, cursor))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.imageBytes = cursor;
		plan.imageMappingBytes = cursor;
		if (!PlanRm006RawRelocations(staged, vertexShaders, surfaceBytes,
			expectedLease, expectedTicket, plan))
			return rejectRm006(kStagedPlanDiagnosticRm006ImageLayout);
		if (!PlanRm006SceneOperationMap(staged, depth, targets, plan,
				plan.depth, plan.attachment, plan.readback,
				plan.sceneDrawDescriptorOffset, plan.readbackDescriptorOffset,
				expectedLease, expectedTicket, commandBytes))
			return rejectRm006(kStagedPlanDiagnosticRm006SceneOperationMap);
		if (!ValidateTwoPassIndirectSourceDisjoint(staged, plan)
			|| !PlanSourcesDisjoint(plan))
			return rejectRm006(kStagedPlanDiagnosticRm006ImageLayout);
		return kSuccess;
	}

	static bool AppendDepthAttachment(const Depth::Attachment& depth, StagedDrawPlan& plan,
		size_t& cursor)
	{
		if (!plan.twoPass || plan.depth != 0
			|| plan.targetGpuAlignment != Depth::kBaseAlignment)
			return false;
		size_t aligned = 0;
		if (!Align(cursor, Depth::kBaseAlignment, aligned)
			|| (aligned != cursor && !AddPlannedSpan(plan, 0, 0,
				aligned - cursor, false, kOwnerPadding, 4096, cursor)))
			return false;
		plan.depth = (uint8_t)plan.spanCount;
		return AddPlannedSpan(plan, depth.base, depth.bytes, depth.bytes, true,
			kDepthAttachment, Depth::kBaseAlignment, cursor);
	}

	static Result PlanStagedTwoPassDraw(uint64_t commandGpu,
		size_t commandBytes, const Analyzer::StagedDrawAnalysis& staged,
		const ShaderSpan (&vertexShaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const ShaderSpan (&fragmentShaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const SampledResourceView& sampledView, StagedDrawPlan& plan,
		const SampledResourceView* readbackView = NULL,
		StagedPlanDiagnostic* diagnostic = NULL,
		const Depth::Sequence* depth = NULL,
		const SampledResourceView* sceneInputView = NULL,
		const DualColorTargetProof* dualColor = NULL,
		const RawBufferReadView* rawViews = NULL,
		uint64_t expectedLease = 0, uint64_t expectedTicket = 0)
	{
		memset(&plan, 0, sizeof(plan));
		plan.twoPass = true;
		if (diagnostic != NULL)
			*diagnostic = kStagedPlanDiagnosticNone;
		const auto fail = [&](Result result, StagedPlanDiagnostic cause) {
			if (diagnostic != NULL)
				*diagnostic = cause;
			return ClearStagedPlanAndFail(plan, result);
		};
		const auto reject = [&](Result result, StagedPlanDiagnostic cause) {
			if (diagnostic != NULL)
				*diagnostic = cause;
			return result;
		};
		const bool rm006Scene = staged.twoPass && staged.sceneDepthClear
			&& staged.additionalSceneDraws == 2 && staged.count == 7
			&& staged.ExpectedCount() == 7;
		if ((depth != NULL) != staged.sceneDepthClear
			|| (rawViews != NULL && !rm006Scene)
			|| ((expectedLease == 0) != (expectedTicket == 0))
			|| (rm006Scene && (depth == NULL || rawViews == NULL
				|| expectedLease == 0 || expectedTicket == 0)))
			return reject(kInvalidProof, kStagedPlanDiagnosticInputShape);
		if (rm006Scene) {
			if (readbackView != NULL || sceneInputView != NULL || dualColor != NULL
				|| staged.dualColorTargets)
				return reject(kInvalidProof, kStagedPlanDiagnosticInputShape);
			return PlanRm006StagedTwoPassDraw(commandGpu, commandBytes, staged,
				vertexShaders, fragmentShaders, targets, sampledView, *depth,
				rawViews, expectedLease, expectedTicket, plan, diagnostic);
		}
		const bool hasReadback = staged.twoPassReadback;
		if (staged.dualColorTargets != (dualColor != NULL)
			|| (dualColor != NULL && (sceneInputView != NULL || readbackView != NULL || depth != NULL))
			|| staged.sceneDepthClear != (depth != NULL)
			|| (!hasReadback && readbackView != NULL)
			|| !ValidateTwoPassFetchRangeShape(staged)
			|| !ValidateTwoPassSynchronizationOrder(staged, commandBytes)
			|| !ValidateTwoPassSbaShape(staged)
			|| commandBytes == 0
			|| commandBytes > kMaxCommandBytes || (commandBytes & 3) != 0
			|| !ValidGpuRange(commandGpu, commandBytes)
			|| staged.scratchWrites.count == 0
			|| staged.scratchWrites.count > Analyzer::kMaxScratchWrites
			|| sampledView.input == NULL || sampledView.output == NULL
			|| sampledView.staging == NULL
			|| (sceneInputView != NULL && (sceneInputView->input == NULL
				|| sceneInputView->output == NULL || sceneInputView->staging == NULL))
			|| (hasReadback && (readbackView == NULL || readbackView->input == NULL
				|| readbackView->output == NULL || readbackView->staging == NULL))
			|| !ValidateTwoPassColorTargets(staged, targets, *sampledView.output, sampledView.staging,
				sampledView.stagingBytes, dualColor))
			return reject(kInvalidProof, kStagedPlanDiagnosticInputShape);

		if (depth != NULL) {
			if (!Depth::MatchesPlanningSequence(*depth, staged, commandBytes / sizeof(uint32_t)))
				return fail(kInvalidProof, kStagedPlanDiagnosticInputShape);
			for (size_t i = 1; i < staged.count; ++i) {
				if (Depth::Overlaps(depth->attachment.owner, targets[i].Target())
					|| Depth::Overlaps(depth->attachment.owner, targets[i].EntryOwner())
					|| Depth::Overlaps(depth->attachment.owner, targets[i].SurfaceOwner()))
					return fail(kInvalidRange, kStagedPlanDiagnosticFinalization);
			}
		}

		if (staged.textured)
			return fail(kInvalidProof, kStagedPlanDiagnosticInputShape);
		const size_t firstSceneDraw = staged.TriangleIndex();
		const bool firstSceneSamples = fragmentShaders[firstSceneDraw].effects != NULL
			&& fragmentShaders[firstSceneDraw].effects->samplerSendCount != 0;
		if (firstSceneSamples != (sceneInputView != NULL))
			return fail(kInvalidProof, kStagedPlanDiagnosticSampledSnapshot);
		if (sceneInputView != NULL) {
			const bool inputBuilt = BuildSampledSnapshot(
				staged.operations[firstSceneDraw], false,
				vertexShaders[firstSceneDraw], fragmentShaders[firstSceneDraw],
				targets[firstSceneDraw],
				*sceneInputView, plan.sceneInputSampled, true, diagnostic);
			if (!inputBuilt) {
				if (diagnostic != NULL
					&& *diagnostic == kStagedPlanDiagnosticNone)
					*diagnostic = kStagedPlanDiagnosticSampledShaderStage;
				return ClearStagedPlanAndFail(plan, kInvalidProof);
			}
			if (plan.sceneInputSampled.rectangleCopy
				|| plan.sceneInputSampled.pairCount != 1
				|| plan.sceneInputSampled.payloadCount != 1
				|| plan.sceneInputSampled.samplerCount != 1
				|| SampleOwnerOverlapsTarget(plan.sceneInputSampled.payloads[0].owner,
					targets[staged.SecondClearIndex()].Target()))
				return fail(kInvalidProof, kStagedPlanDiagnosticSampledSnapshot);
		}
		if (!BuildSampledSnapshot(staged.operations[staged.SecondTriangleIndex()], false,
				vertexShaders[staged.SecondTriangleIndex()],
				fragmentShaders[staged.SecondTriangleIndex()],
				targets[staged.SecondTriangleIndex()], sampledView, plan.sampled, true,
				diagnostic)) {
			if (diagnostic != NULL
				&& *diagnostic == kStagedPlanDiagnosticNone)
				*diagnostic = kStagedPlanDiagnosticSampledShaderStage;
			return ClearStagedPlanAndFail(plan, kInvalidProof);
		}
		if (plan.sampled.rectangleCopy || plan.sampled.pairCount != 1
			|| plan.sampled.payloadCount != 1 || plan.sampled.samplerCount != 1
			|| plan.sampled.pairs[0].samplerPlanIndex >= plan.sampled.samplerCount)
			return fail(kInvalidProof, kStagedPlanDiagnosticSampledSnapshot);
		if (dualColor != NULL) {
			const size_t right = staged.LastPresentationIndex();
			auto& sampled = plan.secondarySampled;
			if (!BuildSampledSnapshot(staged.operations[right], false, vertexShaders[right],
					fragmentShaders[right], targets[right], *dualColor->rightPresentation, sampled, true, diagnostic)
				|| sampled.rectangleCopy || sampled.pairCount != 1 || sampled.payloadCount != 1
				|| sampled.samplerCount != 1 || sampled.pairs[0].samplerPlanIndex != 0
				|| sampled.pairs[0].bindingTableIndex != 2 || sampled.pairs[0].samplerIndex != 0
				|| plan.sampled.pairs[0].bindingTableIndex != 2 || plan.sampled.pairs[0].samplerIndex != 0)
				return fail(kInvalidProof, kStagedPlanDiagnosticSampledSnapshot);
		}
		if (hasReadback) {
			const auto& view = *readbackView;
			if (view.output->pairs == NULL || view.output->pairCount != 1
				|| view.output->pairCapacity < 1)
				return fail(kInvalidProof, kStagedPlanDiagnosticReadbackSnapshot);
			const auto& pair = view.output->pairs[0];
			const uint8_t* surfaceBytes = StagedTwoPassPresentSurfaceBytes(view, targets[staged.SecondClearIndex()]);
			const uint8_t* samplerBytes = NULL;
			const uint8_t* borderBytes = NULL;
			const auto* samplerRecord = SampleRecord(view, pair.samplerStateRecord,
				SampledResolver::kSamplerStateRange, 0,
				SamplerPolicy::kSamplerStateBytes, samplerBytes);
			const auto* borderRecord = SampleRecord(view, pair.borderStateRecord,
				SampledResolver::kBorderStateRange, 0,
				SamplerPolicy::kBorderColorStateBytes, borderBytes);
			uint32_t borderOffset = 0;
			uint64_t expectedSampler = 0;
			uint64_t expectedBorder = 0;
			if (surfaceBytes == NULL || samplerRecord == NULL || borderRecord == NULL
				|| memcmp(surfaceBytes, targets[staged.SecondClearIndex()].SurfaceStateBytes(),
					SurfacePolicy::kRenderSurfaceStateBytes) != 0
				|| readbackView->input->shader.analysis != fragmentShaders[staged.ReadbackIndex()].effects
				|| readbackView->input->shader.commandKernelStart
					!= fragmentShaders[staged.ReadbackIndex()].gpuAddress
				|| readbackView->input->shader.programBytes != fragmentShaders[staged.ReadbackIndex()].byteSize
				|| pair.bindingTableIndex != 1 || pair.samplerIndex != 0
				|| !SameSampleOwner(samplerRecord->owner, borderRecord->owner)
				|| !CopyLayoutPolicy::ValidateLoadLzSampler(samplerBytes,
					SamplerPolicy::kSamplerStateBytes,
					view.input->dynamicStateBytes, borderOffset)
				|| !Add(view.input->dynamicStateBase,
					view.input->samplerPointerOffset, expectedSampler)
				|| !Add(view.input->dynamicStateBase, borderOffset, expectedBorder)
				|| samplerRecord->address != expectedSampler
				|| borderRecord->address != expectedBorder)
				return fail(kInvalidProof, kStagedPlanDiagnosticReadbackSnapshot);
			plan.readbackSampler.valid = true;
			plan.readbackSampler.samplerIndex = 0;
			plan.readbackSampler.samplerRecord = pair.samplerStateRecord;
			plan.readbackSampler.borderRecord = pair.borderStateRecord;
			plan.readbackSampler.samplerSourceGpu = samplerRecord->address;
			plan.readbackSampler.borderSourceGpu = borderRecord->address;
			plan.readbackSampler.sourceBorderOffset = borderOffset;
			plan.readbackSampler.samplerOwner = samplerRecord->owner;
			plan.readbackSampler.borderOwner = borderRecord->owner;
			memcpy(plan.readbackSampler.samplerBytes, samplerBytes,
				SamplerPolicy::kSamplerStateBytes);
			memcpy(plan.readbackSampler.borderBytes, borderBytes,
				SamplerPolicy::kBorderColorStateBytes);
			memcpy(plan.sampledPresentBytes, surfaceBytes,
				SurfacePolicy::kRenderSurfaceStateBytes);
		}
		plan.sampledBindingTableIndex = plan.sampled.pairs[0].bindingTableIndex;
		plan.sampledSamplerIndex = plan.sampled.samplers[
			plan.sampled.pairs[0].samplerPlanIndex].samplerIndex;

		size_t cursor = 0;
		if (!AddPlannedSpan(plan, commandGpu, commandBytes, commandBytes,
				false, kCommand, 4096, cursor))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.sourceCommandGpu = commandGpu;
		plan.commandBytes = commandBytes;
		plan.commandMappingBytes = plan.spans[0].mappingBytes;
		size_t dynamicBytes = 0;
		for (size_t i = 0; i < staged.count; ++i) {
			const auto& draw = staged.operations[i];
			const auto& stages = draw.renderStages;
			const auto& sba = draw.stateBaseAddress;
			const bool depthClear = staged.sceneDepthClear && i == 0;
			const bool triangle = (i >= staged.TriangleIndex() && i <= staged.LastSceneDrawIndex())
				|| (i >= staged.SecondTriangleIndex() && i <= staged.LastPresentationIndex());
			const bool sceneInputSample = sceneInputView != NULL && i == staged.TriangleIndex();
			const bool dualSceneDraw = dualColor != NULL && i == staged.TriangleIndex();
			const bool rightPresentation = dualColor != NULL && i == staged.LastPresentationIndex();
			const bool sample = sceneInputSample || i == staged.SecondTriangleIndex() || rightPresentation
				|| i == staged.ReadbackIndex();
			StagedOperationPlan& planned = plan.operations[i];
			if (depthClear) {
				if (!draw.captured || !draw.depth.clear || draw.rectangleClear || draw.singleDirectDraw
					|| stages.vertex.enabled || stages.pixel.active || EnabledPixelVariants(stages.pixel) != 0
					|| stages.pixel.bindingTablePointerOffset != 0 || draw.indexed
					|| vertexShaders[i].effects != NULL || fragmentShaders[i].effects != NULL)
					return fail(kInvalidProof, kStagedPlanDiagnosticOperationState);
			} else {
				const auto& fragment = fragmentShaders[i];
				const uint8_t targetIndex = targets[i].BindingTableIndex();
				if (!draw.captured || draw.rectangleClear != staged.IsColorClear(i)
					|| draw.singleDirectDraw != triangle
					|| stages.vertex.enabled != triangle
					|| EnabledPixelVariants(stages.pixel) != 1
					|| targetIndex > Validator::kMaxRenderTargetBindingTableIndex
					|| targetIndex >= stages.pixel.bindingTableEntryCount
					|| (i == staged.ReadbackIndex() && (stages.pixel.bindingTableEntryCount != 2
						|| stages.pixel.samplerPrefetchCount != 1
						|| targetIndex != 0))
					|| draw.fetchRangeCount > Geometry::kMaxVertexBindings)
					return fail(kInvalidProof, kStagedPlanDiagnosticOperationState);
				if (fragment.effects == NULL || !fragment.hasExactTrustedSpan
					|| fragment.effects->stage != IntelN100Gen12ShaderEffectPolicy::kFragmentStage
					|| fragment.effects->renderTargetWriteCount != (dualSceneDraw ? 2u : 1u)
					|| fragment.effects->renderTargetBindingMask != (dualSceneDraw ? 3u : UINT32_C(1) << targetIndex)
					|| fragment.effects->usesSamplerLoadLz != (i == staged.ReadbackIndex())
					|| fragment.effects->samplerSendCount != (sample ? 1u : 0u)
					|| fragment.effects->uniquePairCount != (sample ? 1u : 0u)
					|| !sba.MatchesInstructionAddress(ActivePixelKernelOffset(stages.pixel),
						fragment.gpuAddress))
					return fail(kInvalidProof, kStagedPlanDiagnosticShaderOperation);
				for (size_t bti = 0; bti < SampledResolver::ShaderPolicy::kTypedSurfaceTableEntryCount;
					++bti) {
					const SampledSnapshot* operationSample = sceneInputSample
						? &plan.sceneInputSampled : (rightPresentation ? &plan.secondarySampled : &plan.sampled);
					const uint8_t operationBindingTable = sceneInputSample
						? plan.sceneInputSampled.pairs[0].bindingTableIndex
						: plan.sampledBindingTableIndex;
					const uint16_t expectedMask = i == staged.ReadbackIndex() ? (bti == 1 ? 1 : 0)
						: (sample && bti == operationBindingTable
							? uint16_t(1) << operationSample->pairs[0].samplerIndex : 0);
					if (fragment.effects->samplerIndexMaskByBindingTable[bti] != expectedMask)
						return fail(kInvalidProof, kStagedPlanDiagnosticShaderOperation);
				}
				planned.bindingTableOffset = (uint32_t)((TwoPassTableOperation(staged, i) + 1) * 32);
				if (triangle) {
					const auto& vertex = vertexShaders[i];
					if (vertex.effects == NULL || !vertex.hasExactTrustedSpan
						|| !ExactNoSamplerShader(vertex,
							IntelN100Gen12ShaderEffectPolicy::kVertexStage,
							stages.vertex.samplerPrefetchCount)
						|| !IntelN100Gen12ShaderEffectPolicy::FitsVertexUrbEntry(
							*vertex.effects, draw.vertexUrbEntryBytes)
						|| !sba.MatchesInstructionAddress(stages.vertex.kernelStartPointer,
							vertex.gpuAddress)
						|| !AddOrReusePlannedSpan(plan, vertex.gpuAddress, vertex.byteSize,
							vertex.byteSize, false, kVertexShader, 4096, cursor,
							planned.vertexProgram))
						return fail(kInvalidProof, kStagedPlanDiagnosticShaderOperation);
				}
				if (!AddOrReusePlannedSpan(plan, fragment.gpuAddress,
					fragment.byteSize, fragment.byteSize, false, kFragmentShader,
					4096, cursor, planned.fragmentProgram))
					return ClearStagedPlanAndFail(plan, kCapacityExceeded);
				planned.sampledDescriptorOffset = sceneInputSample
					? plan.sceneInputSampled.payloads[0].surfaceBlockOffset
					: (i == staged.SecondTriangleIndex()
						? plan.sampled.payloads[0].surfaceBlockOffset
						: (i == staged.ReadbackIndex()
							? plan.sampledPresentDescriptorOffset : 0));
			}
			const Result resources = PlanTwoPassOperationResources(staged, i, plan,
				cursor, dynamicBytes, diagnostic);
			if (resources != kSuccess)
				return resources;
		}
		bool sharedSceneInputSampler = false;
		// A sampler pointer state may be inherited by both scene and presentation
		// draws. Reuse its relocated copy only when the command site, source state,
		// owners, and bytes all prove it is the same sampler.
		if (sceneInputView != NULL) {
			if (plan.sceneInputSampled.samplers[0].valid == false
				|| plan.sceneInputSampled.samplerCount != 1)
				return fail(kInvalidProof, kStagedPlanDiagnosticSampledSamplerBorder);
			StagedOperationPlan& inputOperation = plan.operations[staged.TriangleIndex()];
			const auto& inputSampler = plan.sceneInputSampled.samplers[0];
			const auto& sceneSampler = plan.sampled.samplers[0];
			sharedSceneInputSampler = SameLocation(
				staged.operations[staged.TriangleIndex()].sourceLocations.pixelSamplerPointer,
				staged.operations[staged.SecondTriangleIndex()].sourceLocations.pixelSamplerPointer)
				&& staged.operations[staged.TriangleIndex()].renderStages.pixel.samplerStatePointerOffset
					== staged.operations[staged.SecondTriangleIndex()].renderStages.pixel.samplerStatePointerOffset
				&& inputSampler.samplerIndex == sceneSampler.samplerIndex
				&& inputSampler.samplerSourceGpu == sceneSampler.samplerSourceGpu
				&& inputSampler.borderSourceGpu == sceneSampler.borderSourceGpu
				&& SameSampleOwner(inputSampler.samplerOwner, sceneSampler.samplerOwner)
				&& SameSampleOwner(inputSampler.borderOwner, sceneSampler.borderOwner)
				&& memcmp(inputSampler.samplerBytes, sceneSampler.samplerBytes,
					SamplerPolicy::kSamplerStateBytes) == 0
				&& memcmp(inputSampler.borderBytes, sceneSampler.borderBytes,
					SamplerPolicy::kBorderColorStateBytes) == 0;
			if (!Align(dynamicBytes, 32, dynamicBytes)
				|| dynamicBytes > 4096 - SamplerPolicy::kSamplerStateBytes)
				return ClearStagedPlanAndFail(plan, kCapacityExceeded);
			inputOperation.samplerOffset = (uint32_t)dynamicBytes;
			dynamicBytes += SamplerPolicy::kSamplerStateBytes;
			if (!Align(dynamicBytes, SamplerPolicy::kBorderColorAlignment, dynamicBytes)
				|| dynamicBytes > 4096 - SamplerPolicy::kBorderColorAlignment)
				return ClearStagedPlanAndFail(plan, kCapacityExceeded);
			inputOperation.borderOffset = (uint32_t)dynamicBytes;
			dynamicBytes += SamplerPolicy::kBorderColorAlignment;
		}
		// The scene-image sampler and its border-color payload occupy disjoint
		// ranges in the same owner dynamic heap.
		if (plan.sampled.samplers[0].valid == false || plan.sampled.samplerCount != 1)
			return fail(kInvalidProof, kStagedPlanDiagnosticSampledSamplerBorder);
		StagedOperationPlan& sampleOperation = plan.operations[staged.SecondTriangleIndex()];
		if (sharedSceneInputSampler) {
			const StagedOperationPlan& inputOperation =
				plan.operations[staged.TriangleIndex()];
			sampleOperation.samplerOffset = inputOperation.samplerOffset;
			sampleOperation.borderOffset = inputOperation.borderOffset;
		} else {
			if (!Align(dynamicBytes, 32, dynamicBytes)
				|| dynamicBytes > 4096 - SamplerPolicy::kSamplerStateBytes)
				return ClearStagedPlanAndFail(plan, kCapacityExceeded);
			sampleOperation.samplerOffset = (uint32_t)dynamicBytes;
			dynamicBytes += SamplerPolicy::kSamplerStateBytes;
			if (!Align(dynamicBytes, SamplerPolicy::kBorderColorAlignment, dynamicBytes)
				|| dynamicBytes > 4096 - SamplerPolicy::kBorderColorAlignment)
				return ClearStagedPlanAndFail(plan, kCapacityExceeded);
			sampleOperation.borderOffset = (uint32_t)dynamicBytes;
			dynamicBytes += SamplerPolicy::kBorderColorAlignment;
		}
		if (hasReadback || dualColor != NULL) {
			StagedOperationPlan& copyOperation = plan.operations[hasReadback ? staged.ReadbackIndex()
				: staged.LastPresentationIndex()];
			if (!Align(dynamicBytes, 32, dynamicBytes)
				|| dynamicBytes > 4096 - SamplerPolicy::kSamplerStateBytes)
				return ClearStagedPlanAndFail(plan, kCapacityExceeded);
			copyOperation.samplerOffset = (uint32_t)dynamicBytes;
			dynamicBytes += SamplerPolicy::kSamplerStateBytes;
			if (!Align(dynamicBytes, SamplerPolicy::kBorderColorAlignment, dynamicBytes)
				|| dynamicBytes > 4096 - SamplerPolicy::kBorderColorAlignment)
				return ClearStagedPlanAndFail(plan, kCapacityExceeded);
			copyOperation.borderOffset = (uint32_t)dynamicBytes;
			dynamicBytes += SamplerPolicy::kBorderColorAlignment;
		}
		const Result cpsResult = ReserveStagedCps(staged, commandBytes, dynamicBytes, plan);
		if (cpsResult != kSuccess)
			return fail(cpsResult, cpsResult == kInvalidProof
				? kStagedPlanDiagnosticCpsSnapshot : kStagedPlanDiagnosticNone);

		const size_t tableBytes = (staged.count + 1) * 32;
		size_t alignedTableBytes = 0;
		if (!Align(tableBytes, 64, alignedTableBytes))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		size_t surfaceBytes = 0;
		if (!LayoutTwoPassSurfaceDescriptors(plan, staged, alignedTableBytes, surfaceBytes))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.sampledBindingTableIndex = plan.sampled.pairs[0].bindingTableIndex;
		plan.sampled.pixelTableOffset = plan.operations[staged.SecondTriangleIndex()].bindingTableOffset;
		if (dualColor != NULL)
			plan.secondarySampled.pixelTableOffset = plan.operations[staged.LastPresentationIndex()].bindingTableOffset;
		plan.surfaceHeap = (uint8_t)plan.spanCount;
		if (!AddPlannedSpan(plan, 0, 0, surfaceBytes, false, kSurfaceState,
			4096, cursor))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.dynamicHeap = (uint8_t)plan.spanCount;
		if (!AddPlannedSpan(plan, 0, 0, dynamicBytes, false, kDynamicState,
			4096, cursor))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		if (sceneInputView != NULL) {
			const SampledPayloadPlan& payload = plan.sceneInputSampled.payloads[0];
			if (payload.sourceGpu == 0 || payload.byteSize == 0
				|| payload.byteSize > SIZE_MAX)
				return fail(kInvalidRange, kStagedPlanDiagnosticSampledPayloadRange);
			plan.sceneInputTexture = (uint8_t)plan.spanCount;
			const uint32_t imageAlignment = payload.surface.y64k
				? IntelN100Gen12Y64KRgba8RenderTarget::kBaseAlignment : 4096;
			if (!AddPlannedSpan(plan, payload.sourceGpu, payload.byteSize,
				payload.byteSize, false, kSampledImage, imageAlignment, cursor))
				return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		}
		if (AppendTwoPassTargetSpans(staged, targets, *sampledView.output,
			sampledView.staging, sampledView.stagingBytes, plan, cursor, dualColor) != kSuccess)
			return fail(kInvalidProof, kStagedPlanDiagnosticFinalization);
		plan.scratch = (uint8_t)plan.spanCount;
		if (!AddPlannedSpan(plan, staged.scratchWrites.address, sizeof(uint64_t),
			sizeof(uint64_t), true, kPostSyncScratch, 4096, cursor)
			|| (depth != NULL && !AppendDepthAttachment(depth->attachment, plan, cursor))
			|| !RecordTwoPassDependencies(staged, targets, plan)
			|| !ValidateTwoPassIndirectSourceDisjoint(staged, plan)
			|| !PlanSourcesDisjoint(plan))
			return ClearStagedPlanAndFail(plan, kInvalidRange);
		const PlannedSpan& last = plan.spans[plan.spanCount - 1];
		plan.imageBytes = last.imageOffset + last.logicalBytes;
		plan.imageMappingBytes = cursor;
		return kSuccess;
	}

	// Layout for one ordered clear / draw / readback transaction. The
	// attachment occupies one GPU-writable span shared by all three operations.
	static Result PlanStagedDraw(uint64_t commandGpu, size_t commandBytes,
		const Analyzer::StagedDrawAnalysis& staged, const ShaderSpan& vertexShader,
		const ShaderSpan (&fragmentShaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		StagedDrawPlan& plan, const SampledResourceView* uploadView = NULL)
	{
		memset(&plan, 0, sizeof(plan));
		if (staged.attachmentOnly)
			return PlanStagedAttachmentOnlyDraw(commandGpu, commandBytes, staged,
				vertexShader, fragmentShaders, targets, plan);
		if (staged.twoPass)
			return kInvalidProof;
		const size_t clearIndex = staged.ClearIndex();
		const size_t triangleIndex = staged.TriangleIndex();
		const size_t readbackIndex = staged.ReadbackIndex();
		if (staged.count != staged.ExpectedCount() || commandBytes == 0
			|| (staged.textured && (!ValidLocation(staged.uploadFlush, commandBytes, 6)
				|| !ValidLocation(staged.uploadInvalidate, commandBytes, 6)
				|| uploadView == NULL))
			|| commandBytes > kMaxCommandBytes || (commandBytes & 3) != 0
			|| !ValidGpuRange(commandGpu, commandBytes)
			|| !ValidLocation(staged.clearFlush, commandBytes, 6)
			|| !ValidLocation(staged.renderFlush, commandBytes, 6)
			|| !ValidLocation(staged.samplerInvalidate, commandBytes, 6)
			|| !ValidLocation(staged.terminalDisable, commandBytes, 6)
			|| staged.scratchWrites.count == 0
			|| staged.scratchWrites.count > Analyzer::kMaxScratchWrites)
			return kInvalidProof;

		const auto& shared = targets[clearIndex].Target();
		const auto& final = targets[readbackIndex].Target();
		if (targets[clearIndex].RenderFootprint().layout != Validator::kYMajor64KTarget
			|| targets[triangleIndex].RenderFootprint().layout != Validator::kYMajor64KTarget
			|| targets[readbackIndex].RenderFootprint().layout != Validator::kLinearRgba8Target
			|| shared.handle == 0 || final.handle == 0 || shared.handle == final.handle
			|| shared.handle != targets[triangleIndex].Target().handle
			|| shared.requestedAddress != targets[triangleIndex].Target().requestedAddress
			|| shared.requestedBytes != targets[triangleIndex].Target().requestedBytes
			|| !shared.clientOwned || !final.clientOwned)
			return kInvalidProof;

		size_t cursor = 0;
		if (!AddPlannedSpan(plan, commandGpu, commandBytes, commandBytes,
				false, kCommand, 4096, cursor))
			return kCapacityExceeded;
		plan.sourceCommandGpu = commandGpu;
		plan.commandBytes = commandBytes;
		plan.commandMappingBytes = plan.spans[0].mappingBytes;

		size_t dynamicBytes = 0;
		const auto& root = staged.operations[0];
		for (size_t i = 0; i < staged.count; ++i) {
			StagedOperationPlan& operation = plan.operations[i];
			const auto& draw = staged.operations[i];
			const bool triangle = i == triangleIndex;
			const bool copy = i == readbackIndex || (staged.textured && i == 0);
			const bool samples = copy || (triangle && staged.textured);
			const auto& fragment = fragmentShaders[i];
			const auto& stages = draw.renderStages;
			const auto& sba = draw.stateBaseAddress;
			if (!draw.captured || draw.rectangleClear != (i == clearIndex)
				|| draw.singleDirectDraw != triangle || stages.vertex.enabled != triangle
				|| EnabledPixelVariants(stages.pixel) != 1
				|| fragment.effects == NULL || !fragment.hasExactTrustedSpan
				|| fragment.effects->stage != IntelN100Gen12ShaderEffectPolicy::kFragmentStage
				|| fragment.effects->renderTargetWriteCount != 1
				|| fragment.effects->renderTargetBindingMask != 1
				|| fragment.effects->usesSamplerLoadLz != copy
				|| fragment.effects->samplerSendCount != (samples ? 1u : 0u)
				|| fragment.effects->uniquePairCount != (samples ? 1u : 0u)
				|| (samples && fragment.effects->samplerIndexMaskByBindingTable[copy ? 1 : 2] != 1)
				|| !sba.MatchesInstructionAddress(ActivePixelKernelOffset(stages.pixel),
					fragment.gpuAddress)
				|| !SameLocation(draw.sourceLocations.sbaInstruction, root.sourceLocations.sbaInstruction)
				|| !SameLocation(draw.sourceLocations.sbaSurface, root.sourceLocations.sbaSurface)
				|| !SameLocation(draw.sourceLocations.sbaDynamicState, root.sourceLocations.sbaDynamicState)
				|| targets[i].BindingTableIndex() != 0
				|| (!triangle && draw.indexed)
				|| draw.fetchRangeCount == 0 || draw.fetchRangeCount > Geometry::kMaxVertexBindings)
				return ClearStagedPlanAndFail(plan, kInvalidProof);

			if (triangle) {
				if (!ExactNoSamplerShader(vertexShader, IntelN100Gen12ShaderEffectPolicy::kVertexStage,
						stages.vertex.samplerPrefetchCount)
					|| !IntelN100Gen12ShaderEffectPolicy::FitsVertexUrbEntry(*vertexShader.effects,
						draw.vertexUrbEntryBytes)
					|| !sba.MatchesInstructionAddress(stages.vertex.kernelStartPointer,
						vertexShader.gpuAddress))
					return ClearStagedPlanAndFail(plan, kInvalidProof);
				operation.vertexProgram = (uint8_t)plan.spanCount;
				if (!AddPlannedSpan(plan, vertexShader.gpuAddress, vertexShader.byteSize,
						vertexShader.byteSize, false, kVertexShader, 4096, cursor))
					return ClearStagedPlanAndFail(plan, kCapacityExceeded);
			}
			operation.fragmentProgram = (uint8_t)plan.spanCount;
			if (!AddPlannedSpan(plan, fragment.gpuAddress, fragment.byteSize,
					fragment.byteSize, false, kFragmentShader, 4096, cursor)
				|| !PlanStagedFetches(plan, operation, draw, cursor))
				return ClearStagedPlanAndFail(plan, kInvalidRange);

			operation.bindingTableOffset = (uint32_t)((i + 1) * 32);
			for (size_t j = 0; j < DrawDynamicPolicy::kCount; ++j) {
				const auto& ref = draw.dynamicState.references[j];
				if (!ref.location.valid)
					continue;
				const auto spec = DrawDynamicPolicy::Describe((DrawDynamicPolicy::Kind)j);
				if (!Align(dynamicBytes, spec.alignment, dynamicBytes)
					|| dynamicBytes > 4096 - spec.bytes)
					return ClearStagedPlanAndFail(plan, kCapacityExceeded);
				operation.dynamicOffsets[j] = (uint32_t)dynamicBytes;
				dynamicBytes += spec.bytes;
			}
			if (samples) {
				if (!Align(dynamicBytes, 32, dynamicBytes) || dynamicBytes > 4096 - 16)
					return ClearStagedPlanAndFail(plan, kCapacityExceeded);
				operation.samplerOffset = (uint32_t)dynamicBytes;
				if (!Align(dynamicBytes + SamplerPolicy::kSamplerStateBytes, 64, dynamicBytes)
					|| dynamicBytes > 4096 - SamplerPolicy::kBorderColorAlignment)
					return ClearStagedPlanAndFail(plan, kCapacityExceeded);
				operation.borderOffset = (uint32_t)dynamicBytes;
				dynamicBytes += SamplerPolicy::kBorderColorAlignment;
			}
		}
		const Result cpsResult = ReserveStagedCps(staged, commandBytes, dynamicBytes, plan);
		if (cpsResult != kSuccess)
			return ClearStagedPlanAndFail(plan, cpsResult);
		size_t surfaceBytes;
		if (!Align((staged.count + 1) * 32, 64, surfaceBytes))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.attachmentDescriptorOffset = (uint32_t)surfaceBytes;
		plan.readbackDescriptorOffset = (uint32_t)(surfaceBytes + 64);
		surfaceBytes += 128;
		if (staged.textured) {
			const auto* payload = StagedPayload(*uploadView, 1);
			const auto& uploaded = targets[0].Target();
			if (payload == NULL || targets[0].RenderFootprint().layout != Validator::kTextureUploadTarget
				|| !uploaded.clientOwned || uploaded.handle == 0
				|| uploaded.handle == shared.handle || uploaded.handle == final.handle
				|| payload->owner.handle == uploaded.handle
				|| payload->byteCount != IntelN100Gen12TextureUploadLayout::kY0TileBytes)
				return ClearStagedPlanAndFail(plan, kInvalidProof);
			plan.uploadSourceDescriptorOffset = (uint32_t)surfaceBytes;
			plan.uploadTargetDescriptorOffset = (uint32_t)(surfaceBytes + 64);
			plan.sampledTextureDescriptorOffset = (uint32_t)(surfaceBytes + 128);
			surfaceBytes += 192;
			plan.uploadSource = (uint8_t)plan.spanCount;
			if (!AddPlannedSpan(plan, payload->address, payload->byteCount, payload->byteCount,
					false, kSampledImage, 4096, cursor))
				return ClearStagedPlanAndFail(plan, kCapacityExceeded);
			plan.uploadedTexture = (uint8_t)plan.spanCount;
			if (!AddPlannedSpan(plan, uploaded.requestedAddress, uploaded.requestedBytes,
					uploaded.requestedBytes, true, kUploadedTexture, 4096, cursor))
				return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		}
		plan.surfaceHeap = (uint8_t)plan.spanCount;
		if (!AddPlannedSpan(plan, 0, 0, surfaceBytes, false, kSurfaceState, 4096, cursor))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.dynamicHeap = (uint8_t)plan.spanCount;
		if (!AddPlannedSpan(plan, 0, 0, dynamicBytes, false, kDynamicState, 4096, cursor))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.attachment = (uint8_t)plan.spanCount;
		plan.targetGpuAlignment = (size_t)targets[clearIndex].RenderFootprint().BaseAlignment();
		if (!AddPlannedSpan(plan, shared.requestedAddress, shared.requestedBytes,
				shared.requestedBytes, true, kRenderTarget, 4096, cursor))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.readback = (uint8_t)plan.spanCount;
		if (!AddPlannedSpan(plan, final.requestedAddress, final.requestedBytes,
				final.requestedBytes, true, kReadbackBuffer, 4096, cursor))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.scratch = (uint8_t)plan.spanCount;
		if (!AddPlannedSpan(plan, staged.scratchWrites.address, 8, 8, true,
				kPostSyncScratch, 4096, cursor)
			|| !PlanSourcesDisjoint(plan))
			return ClearStagedPlanAndFail(plan, kInvalidRange);
		plan.imageBytes = plan.spans[plan.scratch].imageOffset + 8;
		plan.imageMappingBytes = cursor;
		return kSuccess;
	}

	static bool SameStagedTargetImage(const Validator::Metadata& first,
		const Validator::Metadata& second)
	{
		const auto& a = first.Target();
		const auto& b = second.Target();
		const auto& af = first.RenderFootprint();
		const auto& bf = second.RenderFootprint();
		return a.clientOwned && b.clientOwned && a.handle != 0
			&& first.BindingTableIndex() == second.BindingTableIndex()
			&& a.handle == b.handle && a.allocationBase == b.allocationBase
			&& a.allocationBytes == b.allocationBytes
			&& a.requestedAddress == b.requestedAddress
			&& a.requestedBytes == b.requestedBytes && a.offset == b.offset
			&& af.layout == Validator::kYMajor64KTarget && bf.layout == af.layout
			&& af.y64k.width == bf.y64k.width
			&& af.y64k.height == bf.y64k.height
			&& af.y64k.rowPitchBytes == bf.y64k.rowPitchBytes
			&& af.y64k.paddedHeightRows == bf.y64k.paddedHeightRows
			&& af.y64k.baseAddress == bf.y64k.baseAddress
			&& af.y64k.bytes == bf.y64k.bytes
			&& memcmp(first.SurfaceStateBytes(), second.SurfaceStateBytes(),
				SurfacePolicy::kRenderSurfaceStateBytes) == 0;
	}

	// Private attachment output for a single clear and direct draw. The caller
	// must prove both operations resolve to one identical client target; no
	// sampled copy shader or client readback resource is admitted by this plan.
	static Result PlanStagedAttachmentOnlyDraw(uint64_t commandGpu,
		size_t commandBytes, const Analyzer::StagedDrawAnalysis& staged,
		const ShaderSpan& vertexShader,
		const ShaderSpan (&fragmentShaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		StagedDrawPlan& plan)
	{
		memset(&plan, 0, sizeof(plan));
		const size_t clear = staged.ClearIndex();
		const size_t triangle = staged.TriangleIndex();
		if (!staged.attachmentOnly || staged.twoPass || staged.textured
			|| staged.pairedReadback || staged.twoPassReadback || staged.sceneDepthClear
			|| staged.dualColorTargets || staged.count != 2
			|| staged.ExpectedCount() != 2 || clear != 0 || triangle != 1
			|| commandBytes == 0 || commandBytes > kMaxCommandBytes
			|| (commandBytes & 3) != 0 || !ValidGpuRange(commandGpu, commandBytes)
			|| !ValidLocation(staged.clearFlush, commandBytes, 6)
			|| !ValidLocation(staged.renderFlush, commandBytes, 6)
			|| !ValidLocation(staged.terminalDisable, commandBytes, 6)
			|| staged.clearFlush.dwordOffset
				<= staged.operations[clear].sourceLocations.primitivePacket.dwordOffset
			|| staged.clearFlush.dwordOffset
				>= staged.operations[triangle].sourceLocations.primitivePacket.dwordOffset
			|| staged.renderFlush.dwordOffset
				<= staged.operations[triangle].sourceLocations.primitivePacket.dwordOffset
			|| staged.terminalDisable.dwordOffset <= staged.renderFlush.dwordOffset
			|| !staged.scratchWrites.address
			|| staged.scratchWrites.count == 0
			|| staged.scratchWrites.count > Analyzer::kMaxScratchWrites
			|| !ValidGpuRange(staged.scratchWrites.address, sizeof(uint64_t))
			|| !SameStagedTargetImage(targets[clear], targets[triangle]))
			return kInvalidProof;

		const auto& owner = targets[clear].Target();
		const auto& footprint = targets[clear].RenderFootprint();
		const uint64_t bytes = footprint.MainImageBytes();
		if (targets[clear].BindingTableIndex() != 0 || targets[triangle].BindingTableIndex() != 0
			|| owner.handle == 0 || !owner.clientOwned || owner.requestedBytes == 0
			|| owner.requestedBytes > SIZE_MAX || bytes == 0 || owner.requestedBytes != bytes
			|| footprint.BaseAddress() != owner.requestedAddress
			|| footprint.BaseAlignment() > SIZE_MAX
			|| footprint.BaseAlignment() == 0
			|| (footprint.BaseAlignment() & (footprint.BaseAlignment() - 1)) != 0)
			return kInvalidProof;

		const auto& root = staged.operations[0];
		if (!root.captured || !root.rectangleClear || root.singleDirectDraw
			|| !staged.operations[1].captured
			|| !staged.operations[1].singleDirectDraw
			|| staged.operations[1].rectangleClear
			|| staged.operations[1].indexed
			|| staged.samplerInvalidate.valid)
			return kInvalidProof;

		const uint32_t bindingMasks[2] = {
			UINT32_C(1) << targets[clear].BindingTableIndex(),
			UINT32_C(1) << targets[triangle].BindingTableIndex()};
		for (size_t i = 0; i < 2; ++i) {
			const auto& draw = staged.operations[i];
			const auto& stages = draw.renderStages;
			const auto& sba = draw.stateBaseAddress;
			const auto& fragment = fragmentShaders[i];
			if (!draw.captured || draw.rectangleClear != (i == clear)
				|| draw.singleDirectDraw != (i == triangle)
				|| stages.vertex.enabled != (i == triangle)
				|| !stages.pixel.active || EnabledPixelVariants(stages.pixel) != 1
				|| !Analyzer::RenderStageState::ValidateColorAttachmentOnlyBindings(stages)
				|| !ExactNoSamplerShader(fragment,
					IntelN100Gen12ShaderEffectPolicy::kFragmentStage,
					stages.pixel.samplerPrefetchCount)
				|| fragment.effects->stage != IntelN100Gen12ShaderEffectPolicy::kFragmentStage
				|| fragment.effects->renderTargetWriteCount != 1
				|| fragment.effects->renderTargetBindingMask != bindingMasks[i]
				|| fragment.effects->samplerSendCount != 0
				|| fragment.effects->uniquePairCount != 0
				|| fragment.effects->samplerIndexMask != 0
				|| fragment.effects->usesSamplerLoadLz
				|| !sba.MatchesInstructionAddress(ActivePixelKernelOffset(stages.pixel),
					fragment.gpuAddress)
				|| !SameLocation(draw.sourceLocations.sbaInstruction,
					root.sourceLocations.sbaInstruction)
				|| !SameLocation(draw.sourceLocations.sbaSurface,
					root.sourceLocations.sbaSurface)
				|| !SameLocation(draw.sourceLocations.sbaDynamicState,
					root.sourceLocations.sbaDynamicState)
				|| draw.fetchRangeCount == 0
				|| draw.fetchRangeCount > Geometry::kMaxVertexBindings)
				return ClearStagedPlanAndFail(plan, kInvalidProof);
		}

		const auto& triangleDraw = staged.operations[triangle];
		const auto& vertexState = triangleDraw.renderStages.vertex;
		if (!vertexState.stateKnown || !vertexState.simd8DispatchEnabled
			|| !ExactNoSamplerShader(vertexShader,
				IntelN100Gen12ShaderEffectPolicy::kVertexStage,
				vertexState.samplerPrefetchCount)
			|| !IntelN100Gen12ShaderEffectPolicy::FitsVertexUrbEntry(
				*vertexShader.effects, triangleDraw.vertexUrbEntryBytes)
			|| !triangleDraw.stateBaseAddress.MatchesInstructionAddress(
				vertexState.kernelStartPointer, vertexShader.gpuAddress)) {
			return ClearStagedPlanAndFail(plan, kInvalidProof);
		}

		size_t cursor = 0;
		if (!AddPlannedSpan(plan, commandGpu, commandBytes, commandBytes,
				false, kCommand, 4096, cursor))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.sourceCommandGpu = commandGpu;
		plan.commandBytes = commandBytes;
		plan.commandMappingBytes = plan.spans[0].mappingBytes;
		plan.targetGpuAlignment = (size_t)footprint.BaseAlignment();
		plan.completionFlush = staged.renderFlush;
		plan.terminalDisable = staged.terminalDisable;
		size_t dynamicBytes = 0;

		for (size_t i = 0; i < staged.count; ++i) {
			auto& operation = plan.operations[i];
			if (i == triangle) {
				operation.vertexProgram = (uint8_t)plan.spanCount;
				if (!AddPlannedSpan(plan, vertexShader.gpuAddress,
						vertexShader.byteSize, vertexShader.byteSize, false,
						kVertexShader, 4096, cursor))
					return ClearStagedPlanAndFail(plan, kCapacityExceeded);
			}
			const auto& fragment = fragmentShaders[i];
			if (!AddOrReusePlannedSpan(plan, fragment.gpuAddress,
					fragment.byteSize, fragment.byteSize, false, kFragmentShader,
					4096, cursor, operation.fragmentProgram)
				|| PlanTwoPassOperationResources(staged, i, plan, cursor,
					dynamicBytes, NULL) != kSuccess)
				return ClearStagedPlanAndFail(plan, kInvalidRange);
			operation.bindingTableOffset = (uint32_t)((i + 1) * 32);
		}
		const Result cps = ReserveStagedCps(staged, commandBytes,
			dynamicBytes, plan);
		if (cps != kSuccess)
			return ClearStagedPlanAndFail(plan, cps);

		size_t surfaceBytes;
		if (!Align((staged.count + 1) * 32, 64, surfaceBytes))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.attachmentDescriptorOffset = (uint32_t)surfaceBytes;
		surfaceBytes += SurfacePolicy::kRenderSurfaceStateBytes;
		plan.surfaceHeap = (uint8_t)plan.spanCount;
		if (!AddPlannedSpan(plan, 0, 0, surfaceBytes, false,
				kSurfaceState, 4096, cursor))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.dynamicHeap = (uint8_t)plan.spanCount;
		if (!AddPlannedSpan(plan, 0, 0, dynamicBytes, false,
				kDynamicState, 4096, cursor))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		if (!AddAlignedPlannedSpan(plan, owner.requestedAddress,
				(size_t)owner.requestedBytes, (size_t)owner.requestedBytes, true,
				kRenderTarget, plan.targetGpuAlignment, cursor))
			return ClearStagedPlanAndFail(plan, kCapacityExceeded);
		plan.attachment = (uint8_t)(plan.spanCount - 1);
		plan.scratch = (uint8_t)plan.spanCount;
		if (!AddPlannedSpan(plan, staged.scratchWrites.address,
			sizeof(uint64_t), sizeof(uint64_t), true, kPostSyncScratch, 4096,
			cursor) || !PlanSourcesDisjoint(plan))
			return ClearStagedPlanAndFail(plan, kInvalidRange);
		for (size_t i = 0; i < staged.count; ++i) {
			plan.operations[i].targetSpan = plan.attachment;
			plan.operations[i].sampledSourceSpan = StagedDrawPlan::kNoStagedSpan;
			plan.operations[i].targetDescriptorOffset = plan.attachmentDescriptorOffset;
		}
		const auto& last = plan.spans[plan.spanCount - 1];
		plan.imageBytes = last.imageOffset + last.logicalBytes;
		plan.imageMappingBytes = cursor;
		return kSuccess;
	}

	static size_t StagedReadbackOperation(const Analyzer::StagedDrawAnalysis& staged)
	{
		// ReadbackIndex() is a sentinel (4) for the two-pass four-operation form.
		return staged.attachmentOnly ? staged.TriangleIndex()
			: (staged.twoPass ? staged.SecondTriangleIndex() : staged.ReadbackIndex());
	}

	static Result BuildStagedDraw(const uint32_t* frozenCommand,
		const Analyzer::StagedDrawAnalysis& staged, const ShaderSpan& vertexShader,
		const ShaderSpan (&fragmentShaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const SampledResourceView& readback, const StagedDrawPlan& plan, StagedDrawPlan& recheck,
		uint64_t lifetimeToken, uint64_t ownerGpu, void* destination, size_t capacity,
		CopyDrawRange copy, RevalidateOwnerImage revalidate, void* context, OwnerImage& image,
		const SampledResourceView* upstream = NULL)
	{
		image = {};
		const size_t bytes = plan.commandBytes;
		if (frozenCommand == NULL || destination == NULL || copy == NULL || revalidate == NULL
			|| lifetimeToken == 0 || &plan == &recheck
			|| ((uintptr_t)destination & 4095) != 0 || (ownerGpu & 4095) != 0
			|| capacity < plan.imageMappingBytes || (capacity & 4095) != 0
			|| !ValidGpuRange(ownerGpu, capacity))
			return kInvalidArgument;
		if (PlanStagedDraw(plan.sourceCommandGpu, bytes, staged, vertexShader,
				fragmentShaders, targets, recheck, upstream) != kSuccess
			|| memcmp(&plan, &recheck, sizeof(plan)) != 0
			|| (ownerGpu + plan.spans[plan.attachment].imageOffset) % plan.targetGpuAlignment != 0
			|| RangesOverlap((uintptr_t)frozenCommand, bytes, (uintptr_t)destination, capacity))
			return kInvalidProof;
		for (size_t i = 0; i < plan.spanCount; ++i) {
			const PlannedSpan& span = plan.spans[i];
			if (span.sourceBytes != 0 && RangesOverlap(span.sourceGpu, span.sourceBytes,
					ownerGpu, capacity))
				return kInvalidRange;
		}

		image.cpuBase = destination;
		image.gpuBase = ownerGpu;
		image.commandBytes = bytes;
		image.commandMappingBytes = plan.commandMappingBytes;
		image.imageBytes = plan.imageBytes;
		image.imageMappingBytes = plan.imageMappingBytes;
		image.lifetimeToken = lifetimeToken;
		for (size_t i = 0; i < plan.spanCount; ++i) {
			const PlannedSpan& span = plan.spans[i];
			uint8_t* output = (uint8_t*)destination + span.imageOffset;
			memset(output, 0, span.mappingBytes);
			if (span.sourceBytes != 0
				&& !copy(context, span.sourceGpu, span.sourceBytes, output))
				return ClearTwoPassAndFail(image, kCopyFailed);
			if (i != 0) {
				image.resources[image.resourceCount++] = {output, ownerGpu + span.imageOffset,
					span.logicalBytes, span.mappingBytes, span.gpuWrites, span.kind,
					span.sourceGpu, span.sourceBytes, {}, {}, 0};
			}
		}
		if (memcmp(destination, frozenCommand, bytes) != 0)
			return ClearTwoPassAndFail(image, kCopyFailed);
		if (!CopiedStagedShadersMatch(image, plan, staged, vertexShader, fragmentShaders)
			|| !BuildStagedStateHeaps(image, plan, staged, targets, readback, upstream, copy, context)
			|| !RelocateStagedCommand((uint32_t*)destination, frozenCommand, image, plan, staged))
			return ClearTwoPassAndFail(image, kInvalidProof);
		if (!revalidate(context, image, (const uint32_t*)destination, bytes))
			return ClearTwoPassAndFail(image, kRevalidationFailed);
		return kSuccess;
	}

	static Result BuildStagedTwoPassDraw(const uint32_t* frozenCommand,
		const Analyzer::StagedDrawAnalysis& staged,
		const ShaderSpan (&vertexShaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const ShaderSpan (&fragmentShaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const SampledResourceView& sampledView, const StagedDrawPlan& plan,
		StagedDrawPlan& recheck, uint64_t lifetimeToken, uint64_t ownerGpu,
		void* destination, size_t capacity, CopyDrawRange copy,
		RevalidateOwnerImage revalidate, void* context, OwnerImage& image,
		const SampledResourceView* readbackView = NULL,
		const Depth::Sequence* depth = NULL, StageDepthPixels stageDepth = NULL,
		const SampledResourceView* sceneInputView = NULL,
		const DualColorTargetProof* dualColor = NULL,
		const RawBufferReadView* rawViews = NULL, uint64_t sourceTicket = 0)
	{
		image = {};
		const bool rm006Scene = staged.twoPass && staged.sceneDepthClear
			&& staged.additionalSceneDraws == 2 && staged.count == 7
			&& staged.ExpectedCount() == 7;
		if ((depth != NULL) != staged.sceneDepthClear
			|| (stageDepth != NULL) != staged.sceneDepthClear
			|| (rawViews != NULL && !rm006Scene)
			|| (rm006Scene && (depth == NULL || stageDepth == NULL
				|| rawViews == NULL || sourceTicket == 0)))
			return kInvalidArgument;
		if (rm006Scene && (depth->rootLease != lifetimeToken
				|| depth->ticket != sourceTicket || plan.rawTicket != sourceTicket
				|| !Depth::ValidateSequenceForOwner(*depth, staged, plan.commandBytes / 4,
					lifetimeToken, sourceTicket)))
			return kInvalidProof;
		if (staged.dualColorTargets != (dualColor != NULL)
			|| staged.dualColorTargets != (plan.secondaryAttachment != 0))
			return kInvalidProof;
		if (!staged.twoPass || frozenCommand == NULL || destination == NULL
			|| staged.sceneDepthClear != (depth != NULL)
			|| staged.sceneDepthClear != (stageDepth != NULL)
			|| copy == NULL || revalidate == NULL || lifetimeToken == 0 || &plan == &recheck
			|| plan.twoPass == false || ((uintptr_t)destination & 4095) != 0
			|| (ownerGpu & 4095) != 0 || capacity < plan.imageMappingBytes
			|| (capacity & 4095) != 0 || !ValidGpuRange(ownerGpu, capacity))
			return kInvalidArgument;
		if (PlanStagedTwoPassDraw(plan.sourceCommandGpu, plan.commandBytes, staged,
				vertexShaders, fragmentShaders, targets, sampledView, recheck,
				readbackView, NULL, depth, sceneInputView, dualColor, rawViews,
				plan.rawTicket != 0 ? lifetimeToken : 0, sourceTicket) != kSuccess
			|| memcmp(&plan, &recheck, sizeof(plan)) != 0
			|| RangesOverlap((uintptr_t)frozenCommand, plan.commandBytes,
				(uintptr_t)destination, capacity))
			return kInvalidProof;
		for (size_t i = 0; i < plan.spanCount; ++i) {
			const PlannedSpan& span = plan.spans[i];
			if (span.sourceBytes != 0 && RangesOverlap(span.sourceGpu, span.sourceBytes,
					ownerGpu, capacity))
				return kInvalidRange;
		}
		image.cpuBase = destination;
		image.gpuBase = ownerGpu;
		image.commandBytes = plan.commandBytes;
		image.commandMappingBytes = plan.commandMappingBytes;
		image.imageBytes = plan.imageBytes;
		image.imageMappingBytes = plan.imageMappingBytes;
		image.lifetimeToken = lifetimeToken;
		for (size_t i = 0; i < plan.spanCount; ++i) {
			const PlannedSpan& span = plan.spans[i];
			uint8_t* output = (uint8_t*)destination + span.imageOffset;
			memset(output, 0, span.mappingBytes);
			if (i == 0) {
				if (span.kind != kCommand || span.sourceBytes != plan.commandBytes)
					return ClearTwoPassAndFail(image, kInvalidProof);
				memcpy(output, frozenCommand, plan.commandBytes);
			} else if (span.kind != kDepthAttachment
					&& !(rm006Scene && span.kind == kRawBufferRead)
					&& span.sourceBytes != 0
					&& !copy(context, span.sourceGpu, span.sourceBytes, output))
				return ClearTwoPassAndFail(image, kCopyFailed);
			if (i != 0)
				image.resources[image.resourceCount++] = {output, ownerGpu + span.imageOffset,
					span.logicalBytes, span.mappingBytes, span.gpuWrites, span.kind,
					span.sourceGpu, span.sourceBytes, {}, {}, 0};
		}
		if (depth != NULL) {
			if (plan.depth == 0 || plan.depth >= plan.spanCount)
				return ClearTwoPassAndFail(image, kInvalidProof);
			const auto& range = StagedRange(image, plan.depth);
			const auto* positions = StagedFetch(image, plan.operations[0], staged.operations[0], 0);
			if (range.kind != kDepthAttachment || positions == NULL
				|| !Geometry::ValidateDepthClearRectangle((const uint8_t*)positions->ownerCpu,
					positions->byteSize, depth->attachment.width, depth->attachment.height)
				|| !stageDepth(context, depth->attachment, range))
				return ClearTwoPassAndFail(image, kInvalidProof);
		}
		if (rm006Scene) {
			for (size_t operationIndex = 2; operationIndex <= 4; ++operationIndex) {
				if (!CopyRm006FrozenRawPayload(image, plan, operationIndex,
						lifetimeToken, sourceTicket))
					return ClearTwoPassAndFail(image, kCopyFailed);
			}
		}
		if (memcmp(destination, frozenCommand, plan.commandBytes) != 0
			|| !CopiedStagedShadersMatchTwoPass(image, plan, staged, vertexShaders, fragmentShaders)
			|| !BuildStagedTwoPassStateHeaps(image, plan, staged, targets, sampledView, copy,
				context, readbackView, sceneInputView, dualColor)
			|| (rm006Scene && !BuildRm006RawSurfaceRelocations(image, staged,
				vertexShaders, plan, lifetimeToken, sourceTicket))
			|| !RelocateStagedCommand((uint32_t*)destination, frozenCommand, image, plan, staged)
			|| (rm006Scene && !RelocateRm006RawVertexBtp((uint32_t*)destination,
				plan.commandBytes, staged, recheck)))
			return ClearTwoPassAndFail(image, kInvalidProof);
		if (depth != NULL) {
			const auto& range = StagedRange(image, plan.depth);
			if (!Depth::RelocateSequence((uint32_t*)destination,
					plan.commandBytes / sizeof(uint32_t), *depth, range.ownerGpu, range.byteSize))
				return ClearTwoPassAndFail(image, kInvalidProof);
		}
		if (!revalidate(context, image, (const uint32_t*)destination, plan.commandBytes))
			return ClearTwoPassAndFail(image, kRevalidationFailed);
		return kSuccess;
	}

	static Result BuildStagedPairedReadbackDraw(const uint32_t* frozenCommand,
		const Analyzer::StagedDrawAnalysis& staged,
		const ShaderSpan (&fragmentShaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const SampledResourceView (&views)[2], const size_t (&operationIndices)[2],
		const uint64_t (&viewLeases)[2], const uint64_t (&viewTickets)[2],
		const PairedReadbackPlan& plan, PairedReadbackPlan& recheck,
		uint64_t lease, uint64_t ticket, uint64_t ownerGpu, void* destination,
		size_t capacity, CopyDrawRange copy, RevalidateOwnerImage revalidate,
		void* context, OwnerImage& image)
	{
		image = {};
		if (frozenCommand == NULL || destination == NULL || copy == NULL
			|| revalidate == NULL || lease == 0 || ticket == 0
			|| plan.lease != lease || plan.ticket != ticket || &plan == &recheck
			|| ((uintptr_t)destination & 4095) != 0 || (ownerGpu & 4095) != 0
			|| capacity < plan.imageMappingBytes || (capacity & 4095) != 0
			|| !ValidGpuRange(ownerGpu, capacity))
			return kInvalidArgument;
		const bool replanMismatch = PlanStagedPairedReadbacks(plan.sourceCommandGpu, plan.commandBytes,
				staged, fragmentShaders, targets, views, operationIndices,
				viewLeases, viewTickets, lease, ticket, recheck) != kSuccess
			|| memcmp(&plan, &recheck, sizeof(plan)) != 0;
		if (replanMismatch
			|| RangesOverlap((uintptr_t)frozenCommand, plan.commandBytes,
				(uintptr_t)destination, capacity))
		{
			return kInvalidProof;
		}
		for (size_t i = 0; i < plan.spanCount; ++i) {
			const PlannedSpan& span = plan.spans[i];
			if (span.sourceBytes != 0 && RangesOverlap(span.sourceGpu,
					span.sourceBytes, ownerGpu, capacity))
				return kInvalidRange;
		}
		image.cpuBase = destination;
		image.gpuBase = ownerGpu;
		image.commandBytes = plan.commandBytes;
		image.commandMappingBytes = plan.commandMappingBytes;
		image.imageBytes = plan.imageBytes;
		image.imageMappingBytes = plan.imageMappingBytes;
		image.lifetimeToken = lease;
		for (size_t i = 0; i < plan.spanCount; ++i) {
			const PlannedSpan& span = plan.spans[i];
			uint8_t* output = (uint8_t*)destination + span.imageOffset;
			memset(output, 0, span.mappingBytes);
			if (i == 0) {
				if (span.kind != kCommand || span.sourceBytes != plan.commandBytes)
					return ClearAndFail(image, kInvalidProof);
				memcpy(output, frozenCommand, plan.commandBytes);
			} else if (span.sourceBytes != 0
				&& !copy(context, span.sourceGpu, span.sourceBytes, output))
				return ClearAndFail(image, kCopyFailed);
			if (i != 0)
				image.resources[image.resourceCount++] = {output,
					ownerGpu + span.imageOffset, span.logicalBytes, span.mappingBytes,
					span.gpuWrites, span.kind, span.sourceGpu, span.sourceBytes,
					{}, {}, 0};
		}
		const bool commandMatch = memcmp(destination, frozenCommand,
			plan.commandBytes) == 0;
		const bool shadersMatch = commandMatch
			&& CopiedStagedPairedReadbackShadersMatch(image, plan, staged, fragmentShaders);
		const bool stateBuilt = shadersMatch
			&& BuildStagedPairedReadbackState(image, plan, staged, targets,
				views, copy, context);
		const bool relocated = stateBuilt
			&& RelocatePairedReadbackCommand((uint32_t*)destination,
				frozenCommand, image, plan, staged);
		if (!commandMatch || !shadersMatch || !stateBuilt || !relocated) {
			return ClearAndFail(image, kInvalidProof);
		}
		if (!revalidate(context, image, (const uint32_t*)destination,
				plan.commandBytes)) {
			return ClearAndFail(image, kRevalidationFailed);
		}
		return kSuccess;
	}

	static bool ValidateStagedPairedReadbackRelocations(const OwnerImage& image,
		const PairedReadbackPlan& plan,
		const Analyzer::StagedDrawAnalysis& original,
		const Analyzer::StagedDrawAnalysis& relocated,
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount])
	{
		if (image.cpuBase == NULL || image.lifetimeToken != plan.lease
			|| plan.ticket == 0 || !original.HasCompletePairedReadbacks()
			|| !relocated.HasCompletePairedReadbacks()
			|| original.count != 2 || relocated.count != 2
			|| !SameLocation(original.readbackFlush, relocated.readbackFlush)
			|| !SameLocation(original.terminalDisable, relocated.terminalDisable)
			|| original.scratchWrites.count != relocated.scratchWrites.count
			|| plan.surfaceHeap == 0 || plan.dynamicHeap == 0 || plan.scratch == 0
			|| plan.surfaceHeap > image.resourceCount
			|| plan.dynamicHeap > image.resourceCount || plan.scratch > image.resourceCount)
			return false;
		const ResourceRange& surface = StagedRange(image, plan.surfaceHeap);
		const ResourceRange& dynamic = StagedRange(image, plan.dynamicHeap);
		const ResourceRange& scratch = StagedRange(image, plan.scratch);
		if (surface.kind != kSurfaceState || surface.gpuWrites
			|| dynamic.kind != kDynamicState || dynamic.gpuWrites
			|| scratch.kind != kPostSyncScratch || !scratch.gpuWrites
			|| scratch.ownerGpu != relocated.scratchWrites.address
			|| scratch.byteSize != sizeof(uint64_t) || scratch.mappingBytes != 4096)
			return false;
		for (size_t i = 0; i < original.scratchWrites.count; ++i) {
			if (!SameLocation(original.scratchWrites.destinations[i],
					relocated.scratchWrites.destinations[i]))
				return false;
		}
		const uint8_t* heap = (const uint8_t*)surface.ownerCpu;
		const uint8_t* dyn = (const uint8_t*)dynamic.ownerCpu;
		for (size_t i = 0; i < 2; ++i) {
			const auto& before = original.operations[i];
			const auto& after = relocated.operations[i];
			const auto& op = plan.operations[i];
			const unsigned beforeOperationKinds =
				unsigned(before.singleDirectDraw) + unsigned(before.depth.clear)
				+ unsigned(before.rectangleClear)
				+ unsigned(before.sourceLocations.primitivePacket.valid);
			const unsigned afterOperationKinds =
				unsigned(after.singleDirectDraw) + unsigned(after.depth.clear)
				+ unsigned(after.rectangleClear)
				+ unsigned(after.sourceLocations.primitivePacket.valid);
			if (!before.captured || !after.captured
				|| beforeOperationKinds != 1 || afterOperationKinds != 1
				|| !before.sourceLocations.primitivePacket.valid
				|| !after.sourceLocations.primitivePacket.valid
				|| !SameLocation(before.sourceLocations.primitivePacket,
					after.sourceLocations.primitivePacket)
				|| !SameLocations(before.sourceLocations, after.sourceLocations)
				|| before.fetchRangeCount != after.fetchRangeCount
				|| !SameSbeState(before.renderStages.sbe, after.renderStages.sbe)
				|| !SameSbeSwizState(before.renderStages.sbeSwiz,
					after.renderStages.sbeSwiz)
				|| op.targetSpan == 0 || op.targetSpan > image.resourceCount
				|| op.sampledSourceSpan == 0 || op.sampledSourceSpan > image.resourceCount
				|| op.fragmentProgram == 0 || op.fragmentProgram > image.resourceCount)
				return false;
			const ResourceRange& destination = StagedRange(image, op.targetSpan);
			const ResourceRange& source = StagedRange(image, op.sampledSourceSpan);
			const ResourceRange& fragment = StagedRange(image, op.fragmentProgram);
			if (destination.kind != kReadbackBuffer || !destination.gpuWrites
				|| destination.sourceGpu != targets[i].Target().requestedAddress
				|| destination.sourceBytes != targets[i].Target().requestedBytes
				|| fragment.kind != kFragmentShader || fragment.gpuWrites
				|| source.kind != kSampledImage || source.gpuWrites
				|| after.stateBaseAddress.values.instruction.address != image.gpuBase
				|| after.stateBaseAddress.values.surfaceState.address != surface.ownerGpu
				|| after.stateBaseAddress.values.dynamicState.address != dynamic.ownerGpu
				|| after.renderStages.pixel.bindingTablePointerOffset
					!= op.bindingTableOffset
				|| after.renderStages.pixel.samplerStatePointerOffset
					!= op.samplerOffset
				|| !after.stateBaseAddress.MatchesInstructionAddress(
					ActivePixelKernelOffset(after.renderStages.pixel), fragment.ownerGpu))
				return false;
			const size_t dstOffset = plan.destinationDescriptorOffset[i];
			const size_t srcOffset = plan.sourceDescriptorOffset[i];
			auto bindingEntryIs = [&](size_t tableOffset, uint8_t bti, uint32_t expected) {
				if (tableOffset > surface.byteSize
					|| (size_t)bti * sizeof(uint32_t) > surface.byteSize - tableOffset
					|| sizeof(uint32_t) > surface.byteSize - tableOffset
						- (size_t)bti * sizeof(uint32_t))
					return false;
				return ReadByteDword(heap + tableOffset + (size_t)bti * sizeof(uint32_t))
					== expected;
			};
			if (!Validator::ValidateRelocatedTargetDescriptor(targets[i],
					heap + dstOffset, SurfacePolicy::kRenderSurfaceStateBytes,
					destination.ownerGpu, destination.byteSize))
				return false;
			CopyLayoutPolicy::SurfaceRead decoded = {};
			if (!CopyLayoutPolicy::DecodeSurface(heap + srcOffset,
					SurfacePolicy::kRenderSurfaceStateBytes,
					CopyLayoutPolicy::kIclYsRgba8, decoded)
				|| decoded.baseAddress != source.ownerGpu
				|| decoded.requiredBytes != source.byteSize
				|| decoded.width != targets[i].RenderFootprint().linearRgba8.width
				|| decoded.height != targets[i].RenderFootprint().linearRgba8.height
				|| !bindingEntryIs(op.bindingTableOffset,
					targets[i].BindingTableIndex(), (uint32_t)dstOffset)
				|| !bindingEntryIs(op.bindingTableOffset, 1, (uint32_t)srcOffset))
				return false;
			for (size_t j = 0; j < before.fetchRangeCount; ++j) {
				const auto& oldFetch = before.fetchRanges[j];
				const auto& newFetch = after.fetchRanges[j];
				const auto* oldBuffer = FindVertexBuffer(before, oldFetch.binding);
				const auto* newBuffer = FindVertexBuffer(after, oldFetch.binding);
				const ResourceRange& range = StagedRange(image,
					op.vertexFetch[j]);
				if (oldBuffer == NULL || newBuffer == NULL
					|| range.kind != kVertexFetch
					|| oldFetch.binding != newFetch.binding
					|| oldFetch.byteSize != newFetch.byteSize
					|| oldFetch.gpuAddress < oldBuffer->gpuAddress
					|| oldFetch.gpuAddress - oldBuffer->gpuAddress > range.byteSize
					|| oldFetch.byteSize > range.byteSize
						- (oldFetch.gpuAddress - oldBuffer->gpuAddress)
					|| newFetch.gpuAddress != range.ownerGpu
						+ (oldFetch.gpuAddress - oldBuffer->gpuAddress))
					return false;
			}
			const SampledSamplerPlan& sampler = plan.sampled[i].samplers[
				plan.sampled[i].pairs[0].samplerPlanIndex];
			if (!sampler.valid || op.samplerOffset > dynamic.byteSize
				|| SamplerPolicy::kSamplerStateBytes
					> dynamic.byteSize - op.samplerOffset
				|| op.borderOffset > dynamic.byteSize
				|| SamplerPolicy::kBorderColorStateBytes
					> dynamic.byteSize - op.borderOffset
				|| memcmp(dyn + op.samplerOffset, sampler.samplerBytes, 8) != 0
				|| memcmp(dyn + op.samplerOffset + 12,
					sampler.samplerBytes + 12,
					SamplerPolicy::kSamplerStateBytes - 12) != 0
				|| ReadByteDword(dyn + op.samplerOffset + 8) != op.borderOffset
				|| memcmp(dyn + op.borderOffset, sampler.borderBytes,
					SamplerPolicy::kBorderColorStateBytes) != 0
				|| !ValidateCopiedRectangleCopy(image, before, targets[i],
					plan.sampled[i]))
				return false;
		}
		return true;
	}

	static bool ValidateStagedRelocations(const OwnerImage& image, const StagedDrawPlan& plan,
		const Analyzer::StagedDrawAnalysis& original,
		const Analyzer::StagedDrawAnalysis& relocated,
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const Validator::Metadata* secondSceneTarget = NULL)
	{
		if (original.attachmentOnly || relocated.attachmentOnly)
			return ValidateStagedAttachmentOnlyRelocations(image, plan,
				original, relocated, targets);
		if (original.twoPass || relocated.twoPass)
			return ValidateStagedTwoPassRelocations(image, plan, original, relocated, targets, secondSceneTarget);
		if (secondSceneTarget != NULL || original.dualColorTargets || relocated.dualColorTargets)
			return false;
		const size_t clear = relocated.ClearIndex();
		const size_t triangle = relocated.TriangleIndex();
		const size_t last = StagedReadbackOperation(relocated);
		if (original.count != original.ExpectedCount() || relocated.count != original.count
			|| original.textured != relocated.textured
			|| !SameLocation(original.uploadFlush, relocated.uploadFlush)
			|| !SameLocation(original.uploadInvalidate, relocated.uploadInvalidate)
			|| !MatchesPlannedOutput(plan, image, image.gpuBase, plan.imageMappingBytes)
			|| !SameLocation(original.clearFlush, relocated.clearFlush)
			|| !SameLocation(original.renderFlush, relocated.renderFlush)
			|| !SameLocation(original.samplerInvalidate, relocated.samplerInvalidate)
			|| !SameLocation(original.terminalDisable, relocated.terminalDisable)
			|| !SameLocation(original.cpsSync, relocated.cpsSync)
			|| !SameLocation(original.cpsPointer, relocated.cpsPointer)
			|| original.scratchWrites.count != relocated.scratchWrites.count)
			return false;
		const auto& attachment = StagedRange(image, plan.attachment);
		const auto& readback = StagedRange(image, plan.readback);
		const auto& surface = StagedRange(image, plan.surfaceHeap);
		const auto& dynamic = StagedRange(image, plan.dynamicHeap);
		const auto& scratch = StagedRange(image, plan.scratch);
		if (relocated.scratchWrites.address != scratch.ownerGpu)
			return false;
		for (size_t i = 0; i < original.scratchWrites.count; ++i) {
			if (!SameLocation(original.scratchWrites.destinations[i],
					relocated.scratchWrites.destinations[i]))
				return false;
		}
		const uint8_t* surfaceBytes = (const uint8_t*)surface.ownerCpu;
		const uint8_t* dynamicBytes = (const uint8_t*)dynamic.ownerCpu;
		if (relocated.cpsPointer.valid
			&& (relocated.cpsOffset != plan.cpsOffset
				|| relocated.cpsAddress != dynamic.ownerGpu + plan.cpsOffset
				|| !ValidateStagedCpsGroup(dynamic, plan.cpsOffset)))
			return false;
		if (!Validator::ValidateRelocatedTargetDescriptor(targets[clear],
				surfaceBytes + plan.attachmentDescriptorOffset, 64,
				attachment.ownerGpu, attachment.byteSize)
			|| !Validator::ValidateRelocatedTargetDescriptor(targets[last],
				surfaceBytes + plan.readbackDescriptorOffset, 64,
				readback.ownerGpu, readback.byteSize))
			return false;
		if (relocated.textured) {
			const auto& staging = StagedRange(image, plan.uploadSource);
			const auto& texture = StagedRange(image, plan.uploadedTexture);
			CopyLayoutPolicy::SurfaceRead source = {};
			CopyLayoutPolicy::SurfaceRead sampled = {};
			if (!CopyLayoutPolicy::DecodeSurface(surfaceBytes + plan.uploadSourceDescriptorOffset, 64,
					CopyLayoutPolicy::kLinearR16G16B16A16Uint, source)
				|| !Validator::ValidateRelocatedTargetDescriptor(targets[0],
					surfaceBytes + plan.uploadTargetDescriptorOffset, 64, texture.ownerGpu, texture.byteSize)
				|| !IntelN100Gen12TextureUploadLayout::DecodeSampledView(
					surfaceBytes + plan.sampledTextureDescriptorOffset, 64, sampled)
				|| source.baseAddress != staging.ownerGpu || source.requiredBytes != staging.byteSize
				|| source.width != 1 || source.height != 2 || source.rowPitchBytes != 8
				|| sampled.baseAddress != texture.ownerGpu || sampled.requiredBytes != texture.byteSize)
				return false;
		}

		const auto& lastProgram = StagedRange(image, plan.operations[last].fragmentProgram);
		const uint32_t instructionPages = (uint32_t)
			((lastProgram.ownerGpu - image.gpuBase + lastProgram.mappingBytes) >> 12);
		for (size_t i = 0; i < relocated.count; ++i) {
			const auto& op = relocated.operations[i];
			const auto& expected = original.operations[i];
			const auto& layout = plan.operations[i];
			const auto& sba = op.stateBaseAddress;
			const auto& stages = op.renderStages;
			const auto& fragment = StagedRange(image, layout.fragmentProgram);
			if (!SameLocations(expected.sourceLocations, op.sourceLocations)
				|| !SameSbeState(expected.renderStages.sbe, stages.sbe)
				|| !SameSbeSwizState(expected.renderStages.sbeSwiz, stages.sbeSwiz)
				|| op.rectangleClear != expected.rectangleClear
				|| op.singleDirectDraw != expected.singleDirectDraw
				|| op.vertexUrbEntryBytes != expected.vertexUrbEntryBytes
				|| sba.values.instruction.address != image.gpuBase
				|| sba.values.instructionSizeUnits != instructionPages
				|| sba.values.surfaceState.address != surface.ownerGpu
				|| sba.values.dynamicState.address != dynamic.ownerGpu
				|| sba.values.dynamicStateSizeUnits != dynamic.mappingBytes / 4096
				|| !sba.MatchesInstructionAddress(ActivePixelKernelOffset(stages.pixel), fragment.ownerGpu)
				|| stages.pixel.bindingTablePointerOffset != layout.bindingTableOffset
				|| stages.vertex.bindingTablePointerOffset != 0
				|| (layout.samplerOffset != 0
					&& stages.pixel.samplerStatePointerOffset != layout.samplerOffset))
				return false;
			const bool upload = relocated.textured && i == 0;
			const uint8_t* table = surfaceBytes + layout.bindingTableOffset;
			const uint32_t target = upload ? plan.uploadTargetDescriptorOffset
				: (i == last ? plan.readbackDescriptorOffset : plan.attachmentDescriptorOffset);
			const uint32_t source = upload ? plan.uploadSourceDescriptorOffset
				: (i == last ? plan.attachmentDescriptorOffset : 0);
			const uint32_t sample = relocated.textured && i == triangle
				? plan.sampledTextureDescriptorOffset : 0;
			if (ReadByteDword(table) != target || ReadByteDword(table + 4) != source
				|| ReadByteDword(table + 8) != sample)
				return false;
			if (layout.samplerOffset != 0) {
				SamplerPolicy::SamplerState sampler = {};
				const uint8_t* state = dynamicBytes + layout.samplerOffset;
				const bool loadLz = upload || i == last;
				const bool valid = loadLz ? CopyLayoutPolicy::ValidateLoadLzSampler(state,
						SamplerPolicy::kSamplerStateBytes, dynamic.mappingBytes, sampler.borderColorOffset)
					: SamplerPolicy::Decode(state, SamplerPolicy::kSamplerStateBytes,
						dynamic.mappingBytes, sampler);
				if (!valid || sampler.borderColorOffset != layout.borderOffset)
					return false;
			}
			if (layout.vertexProgram != 0
				&& !sba.MatchesInstructionAddress(stages.vertex.kernelStartPointer,
					StagedRange(image, layout.vertexProgram).ownerGpu))
				return false;
			if (!ValidateStagedGeometryRelocations(image, layout, expected, op)
				|| op.dynamicState.count != expected.dynamicState.count)
				return false;
			for (size_t j = 0; j < DrawDynamicPolicy::kCount; ++j) {
				const auto& ref = op.dynamicState.references[j];
				const auto kind = (DrawDynamicPolicy::Kind)j;
				const auto spec = DrawDynamicPolicy::Describe(kind);
				if (!SameLocation(expected.dynamicState.references[j].location, ref.location)
					|| (ref.location.valid && (ref.address != dynamic.ownerGpu + layout.dynamicOffsets[j]
						|| !DrawDynamicPolicy::ValidateForDraw(kind, dynamicBytes + layout.dynamicOffsets[j],
							spec.bytes, op.psBlendKnown, op.psBlend))))
					return false;
			}
		}
		return true;
	}

	static bool ValidateStagedAttachmentOnlyRelocations(const OwnerImage& image,
		const StagedDrawPlan& plan, const Analyzer::StagedDrawAnalysis& original,
		const Analyzer::StagedDrawAnalysis& relocated,
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount])
	{
		const uintptr_t cpu = (uintptr_t)image.cpuBase;
		size_t rounded = 0;
		if (cpu == 0 || (cpu & 4095) != 0 || (image.gpuBase & 4095) != 0
			|| image.lifetimeToken == 0 || image.imageMappingBytes > UINTPTR_MAX - cpu
			|| !ValidGpuRange(image.gpuBase, image.imageMappingBytes)
			|| plan.spanCount < 2 || plan.spanCount > kMaxResources
			|| image.resourceCount >= kMaxResources
			|| image.resourceCount != plan.spanCount - 1
			|| image.imageBytes > image.imageMappingBytes
			|| image.commandMappingBytes > image.imageBytes
			|| image.commandBytes == 0 || !Align(image.commandBytes, 4096, rounded)
			|| image.commandMappingBytes != rounded
			|| image.commandBytes != plan.commandBytes
			|| plan.spans[0].kind != kCommand || plan.spans[0].imageOffset != 0
			|| plan.spans[0].logicalBytes != image.commandBytes
			|| plan.spans[0].mappingBytes != image.commandMappingBytes
			|| plan.spans[0].gpuWrites
			|| !original.attachmentOnly || !relocated.attachmentOnly
			|| original.twoPass || relocated.twoPass || original.textured
			|| relocated.textured || original.count != 2 || relocated.count != 2
			|| original.ExpectedCount() != 2 || relocated.ExpectedCount() != 2
			|| plan.twoPass || plan.readback != 0 || plan.secondaryAttachment != 0
			|| plan.linearReadback != 0 || plan.attachment == 0
			|| plan.attachment >= plan.spanCount || plan.surfaceHeap == 0
			|| plan.surfaceHeap > image.resourceCount || plan.dynamicHeap == 0
			|| plan.dynamicHeap > image.resourceCount || plan.scratch == 0
			|| plan.scratch > image.resourceCount || plan.targetGpuAlignment == 0
			|| !SameStagedTargetImage(targets[0], targets[1])
			|| !SameLocation(original.clearFlush, relocated.clearFlush)
			|| !SameLocation(original.renderFlush, relocated.renderFlush)
			|| !SameLocation(original.terminalDisable, relocated.terminalDisable)
			|| !SameLocation(original.cpsSync, relocated.cpsSync)
			|| !SameLocation(original.cpsPointer, relocated.cpsPointer)
			|| original.scratchWrites.count == 0
			|| original.scratchWrites.count > Analyzer::kMaxScratchWrites
			|| original.scratchWrites.count != relocated.scratchWrites.count)
			return false;
		size_t end = image.commandMappingBytes;
		for (size_t i = 1; i < plan.spanCount; ++i) {
			const PlannedSpan& span = plan.spans[i];
			const ResourceRange& range = image.resources[i - 1];
			if (span.imageOffset != end || span.imageOffset > image.imageBytes
				|| span.mappingBytes > image.imageMappingBytes - span.imageOffset
				|| span.logicalBytes == 0 || !Align(span.logicalBytes, 4096, rounded)
				|| span.mappingBytes != rounded
				|| span.logicalBytes > image.imageBytes - span.imageOffset
				|| (uintptr_t)range.ownerCpu != cpu + span.imageOffset)
				return false;
			end = span.imageOffset + span.mappingBytes;
			if (span.kind == kOwnerPadding) {
				if (span.sourceBytes != 0 || span.sourceGpu != 0 || span.gpuWrites
					|| span.logicalBytes != span.mappingBytes
					|| i + 1 != plan.attachment)
					return false;
				const uint8_t* padding = (const uint8_t*)range.ownerCpu;
				for (size_t byte = 0; byte < span.logicalBytes; ++byte) {
					if (padding[byte] != 0)
						return false;
				}
			}
		}
		const PlannedSpan& last = plan.spans[plan.spanCount - 1];
		if (end != image.imageMappingBytes
			|| last.imageOffset + last.logicalBytes != image.imageBytes
			|| !MatchesPlannedOutput(plan, image, image.gpuBase, end))
			return false;
		const ResourceRange& surface = StagedRange(image, plan.surfaceHeap);
		const ResourceRange& dynamic = StagedRange(image, plan.dynamicHeap);
		const ResourceRange& attachment = StagedRange(image, plan.attachment);
		const ResourceRange& scratch = StagedRange(image, plan.scratch);
		if (surface.kind != kSurfaceState || surface.gpuWrites
			|| dynamic.kind != kDynamicState || dynamic.gpuWrites
			|| attachment.kind != kRenderTarget || !attachment.gpuWrites
			|| scratch.kind != kPostSyncScratch || !scratch.gpuWrites
			|| attachment.sourceGpu != targets[0].Target().requestedAddress
			|| attachment.sourceBytes != targets[0].Target().requestedBytes
			|| attachment.byteSize != targets[0].Target().requestedBytes
			|| attachment.ownerGpu % plan.targetGpuAlignment != 0
			|| relocated.scratchWrites.address != scratch.ownerGpu)
			return false;
		for (size_t i = 0; i < original.scratchWrites.count; ++i) {
			if (!SameLocation(original.scratchWrites.destinations[i],
				relocated.scratchWrites.destinations[i]))
				return false;
		}
		const uint8_t* heap = (const uint8_t*)surface.ownerCpu;
		const uint8_t* dyn = (const uint8_t*)dynamic.ownerCpu;
		for (size_t i = 0; i < 2; ++i) {
			const auto& before = original.operations[i];
			const auto& after = relocated.operations[i];
			const auto& operation = plan.operations[i];
			if (!before.captured || !after.captured
				|| before.rectangleClear != (i == 0)
				|| after.rectangleClear != before.rectangleClear
				|| !Analyzer::RenderStageState::ValidateColorAttachmentOnlyBindings(after.renderStages)
				|| before.singleDirectDraw != (i == 1)
				|| after.singleDirectDraw != before.singleDirectDraw
				|| before.indexed != after.indexed
				|| before.vertexBufferCount > Geometry::kMaxVertexBindings
				|| after.vertexBufferCount > Geometry::kMaxVertexBindings
				|| before.fetchRangeCount > Geometry::kMaxVertexBindings
				|| before.fetchRangeCount != after.fetchRangeCount
				|| before.directDraw.vertexCount != after.directDraw.vertexCount
				|| before.directDraw.firstVertex != after.directDraw.firstVertex
				|| before.directDraw.firstIndex != after.directDraw.firstIndex
				|| before.directDraw.indexCount != after.directDraw.indexCount
				|| before.directDraw.vertexOffset != after.directDraw.vertexOffset
				|| !SameLocation(before.sourceLocations.primitivePacket,
					after.sourceLocations.primitivePacket)
				|| !SameLocations(before.sourceLocations, after.sourceLocations)
				|| !SameSbeState(before.renderStages.sbe, after.renderStages.sbe)
				|| !SameSbeSwizState(before.renderStages.sbeSwiz,
					after.renderStages.sbeSwiz)
				|| operation.targetSpan != plan.attachment
				|| operation.targetDescriptorOffset != plan.attachmentDescriptorOffset
				|| operation.sampledSourceSpan != StagedDrawPlan::kNoStagedSpan
				|| operation.fragmentProgram == 0
				|| operation.fragmentProgram > image.resourceCount
				|| (i == 0 ? operation.vertexProgram != 0
					: operation.vertexProgram == 0 || operation.vertexProgram > image.resourceCount))
				return false;
			const ResourceRange& fragment = StagedRange(image,
				operation.fragmentProgram);
			if (fragment.kind != kFragmentShader || fragment.gpuWrites
				|| after.stateBaseAddress.values.instruction.address != image.gpuBase
				|| after.stateBaseAddress.values.surfaceState.address != surface.ownerGpu
				|| after.stateBaseAddress.values.dynamicState.address != dynamic.ownerGpu
				|| after.renderStages.pixel.bindingTablePointerOffset
					!= operation.bindingTableOffset
				|| !after.stateBaseAddress.MatchesInstructionAddress(
					ActivePixelKernelOffset(after.renderStages.pixel), fragment.ownerGpu))
				return false;
		if (operation.vertexProgram != 0) {
			const ResourceRange& vertex = StagedRange(image, operation.vertexProgram);
			if (vertex.kind != kVertexShader || vertex.gpuWrites
				|| !after.stateBaseAddress.MatchesInstructionAddress(
					after.renderStages.vertex.kernelStartPointer, vertex.ownerGpu))
				return false;
		}
		for (size_t j = 0; j < before.fetchRangeCount; ++j) {
			if (operation.vertexFetch[j] == 0 || operation.vertexFetch[j] > image.resourceCount)
				return false;
			const auto* source = FindVertexBuffer(before, before.fetchRanges[j].binding);
			const ResourceRange& fetch = StagedRange(image, operation.vertexFetch[j]);
			const auto& oldRange = before.fetchRanges[j];
			const auto& newRange = after.fetchRanges[j];
			if (source == NULL || fetch.kind != kVertexFetch || fetch.gpuWrites
				|| oldRange.gpuAddress < source->gpuAddress
				|| oldRange.gpuAddress - source->gpuAddress > fetch.byteSize
				|| oldRange.byteSize > fetch.byteSize
					- (oldRange.gpuAddress - source->gpuAddress)
				|| newRange.gpuAddress != fetch.ownerGpu
					+ (oldRange.gpuAddress - source->gpuAddress)
				|| newRange.byteSize != oldRange.byteSize)
				return false;
		}
		for (size_t j = 0; j < DrawDynamicPolicy::kCount; ++j) {
			const auto& ref = before.dynamicState.references[j];
			const auto& afterRef = after.dynamicState.references[j];
			if (ref.location.valid != afterRef.location.valid)
				return false;
			if (!ref.location.valid)
				continue;
			const auto kind = (DrawDynamicPolicy::Kind)j;
			const auto spec = DrawDynamicPolicy::Describe(kind);
			const size_t offset = operation.dynamicOffsets[j];
			if (!SameLocation(ref.location, afterRef.location)
				|| offset > dynamic.byteSize || spec.bytes > dynamic.byteSize - offset
				|| afterRef.address != dynamic.ownerGpu + offset
				|| afterRef.encodedPointer != (offset | spec.flags)
				|| !DrawDynamicPolicy::ValidateForDraw(kind, dyn + offset,
					spec.bytes, after.psBlendKnown, after.psBlend))
				return false;
		}
		for (size_t stage = 0; stage < 2; ++stage) {
			const auto& beforePush = before.pushConstants[stage];
			const auto& afterPush = after.pushConstants[stage];
			if (beforePush.valid != afterPush.valid)
				return false;
			if (!beforePush.valid)
				continue;
			for (size_t slot = 0; slot < Analyzer::PushConstantPolicy::kSlotCount; ++slot) {
				const auto& oldRange = beforePush.packet.ranges[slot];
				const auto& newRange = afterPush.packet.ranges[slot];
				const size_t offset = operation.pushOffsets[stage][slot];
				if (oldRange.bytes != newRange.bytes
					|| beforePush.packet.externalHandles[slot]
						!= afterPush.packet.externalHandles[slot])
					return false;
				if (oldRange.bytes == 0)
					continue;
				if (offset > dynamic.byteSize || oldRange.bytes > dynamic.byteSize - offset
					|| newRange.address != dynamic.ownerGpu + offset)
					return false;
			}
		}
	}
	if (plan.attachmentDescriptorOffset > surface.byteSize
		|| SurfacePolicy::kRenderSurfaceStateBytes
			> surface.byteSize - plan.attachmentDescriptorOffset)
		return false;
	for (size_t i = 0; i < 2; ++i) {
		const auto& target = targets[i];
		const auto& operation = plan.operations[i];
		if (operation.bindingTableOffset > surface.byteSize
			|| target.BindingTableIndex() >= (surface.byteSize
				- operation.bindingTableOffset) / sizeof(uint32_t)
			|| RawReadDword(heap + operation.bindingTableOffset
				+ target.BindingTableIndex() * sizeof(uint32_t))
				!= plan.attachmentDescriptorOffset
			|| !Validator::ValidateRelocatedTargetDescriptor(target,
				heap + plan.attachmentDescriptorOffset,
				SurfacePolicy::kRenderSurfaceStateBytes, attachment.ownerGpu,
				attachment.byteSize))
			return false;
	}
	return true;
}

	// Prove the CPU bytes used by post-copy validation are the same subranges
	// that the plan maps at the device addresses, including the whole command.
	static bool ValidateTwoPassImageLayout(const OwnerImage& image,
		const StagedDrawPlan& plan, const Analyzer::StagedDrawAnalysis& original)
	{
		if (!original.HasCompleteTwoPassSequence() || image.cpuBase == NULL || image.lifetimeToken == 0 || plan.spanCount < 2
			|| plan.spanCount > kMaxResources || plan.spans[0].kind != kCommand
			|| plan.spans[0].imageOffset != 0 || plan.spans[0].gpuWrites
			|| image.commandBytes != plan.commandBytes
			|| image.commandBytes != plan.spans[0].logicalBytes
			|| image.commandMappingBytes != plan.spans[0].mappingBytes
			|| image.commandBytes == 0 || image.commandBytes > image.commandMappingBytes
			|| plan.targetGpuAlignment == 0
			|| !ValidGpuRange(image.gpuBase, image.imageMappingBytes)
			|| !MatchesPlannedOutput(plan, image, image.gpuBase, plan.imageMappingBytes))
			return false;
		const auto kindAt = [&](size_t index, ResourceKind kind) {
			return index > 0 && index < plan.spanCount && plan.spans[index].kind == kind;
		};
		if (!kindAt(plan.surfaceHeap, kSurfaceState) || !kindAt(plan.dynamicHeap, kDynamicState)
			|| !kindAt(plan.scratch, kPostSyncScratch) || !kindAt(plan.attachment, kRenderTarget)
			|| (plan.sceneInputSampled.enabled
				? !kindAt(plan.sceneInputTexture, kSampledImage)
				: plan.sceneInputTexture != 0)
			|| (original.dualColorTargets
				? (!kindAt(plan.secondaryAttachment, kRenderTarget) || !plan.secondarySampled.enabled
					|| plan.secondaryAttachment == plan.attachment || plan.secondaryAttachment == plan.readback
					|| plan.sceneInputSampled.enabled || plan.depth != 0 || plan.linearReadback != 0)
				: (plan.secondaryAttachment != 0 || plan.secondarySampled.enabled))
			|| (original.sceneDepthClear ? !kindAt(plan.depth, kDepthAttachment) : plan.depth != 0)
			|| !kindAt(plan.readback, kRenderTarget) || plan.attachment == plan.readback
			|| (original.twoPassReadback && (!kindAt(plan.linearReadback, kReadbackBuffer)
				|| plan.linearReadback == plan.readback
				|| plan.linearReadback == plan.attachment)))
			return false;
		size_t end = image.commandMappingBytes;
		for (size_t i = 1; i < plan.spanCount; ++i) {
			const PlannedSpan& span = plan.spans[i];
			if (span.imageOffset < end || span.imageOffset > image.imageMappingBytes
				|| span.mappingBytes > image.imageMappingBytes - span.imageOffset
				|| span.logicalBytes == 0 || span.logicalBytes > span.mappingBytes
				|| ((span.imageOffset | span.mappingBytes) & 4095) != 0
				|| image.resources[i - 1].ownerCpu != (const uint8_t*)image.cpuBase + span.imageOffset
				|| (span.kind == kRenderTarget
					&& image.resources[i - 1].ownerGpu % plan.targetGpuAlignment != 0))
				return false;
			if (span.kind == kOwnerPadding) {
				if (span.sourceBytes != 0 || span.sourceGpu != 0 || span.gpuWrites
					|| span.logicalBytes != span.mappingBytes
					|| i + 1 >= plan.spanCount || (plan.attachment != i + 1 && plan.depth != i + 1
						&& plan.secondaryAttachment != i + 1)
					|| plan.spans[i + 1].imageOffset
						!= span.imageOffset + span.mappingBytes)
					return false;
				const uint8_t* padding = (const uint8_t*)image.resources[i - 1].ownerCpu;
				for (size_t byte = 0; byte < span.logicalBytes; ++byte) {
					if (padding[byte] != 0)
						return false;
				}
			}
			end = span.imageOffset + span.mappingBytes;
		}
		if (original.sceneDepthClear) {
			const auto& depth = StagedRange(image, plan.depth);
			if (!depth.gpuWrites || depth.ownerGpu % Depth::kBaseAlignment != 0
				|| depth.byteSize != depth.mappingBytes
				|| depth.sourceBytes != depth.byteSize)
				return false;
		}
		if (plan.sceneInputSampled.enabled) {
			const ResourceRange& input = StagedRange(image, plan.sceneInputTexture);
			const SampledPayloadPlan& payload = plan.sceneInputSampled.payloads[0];
			if (input.gpuWrites || input.sourceGpu != payload.sourceGpu
				|| input.sourceBytes != payload.byteSize
				|| input.byteSize != payload.byteSize || input.byteSize == 0)
				return false;
		}
		if (end != image.imageMappingBytes)
			return false;
		const size_t surfaceBytes = plan.spans[plan.surfaceHeap].logicalBytes;
		const size_t descriptorBytes = SurfacePolicy::kRenderSurfaceStateBytes;
		const bool rm006Scene = original.twoPass && original.sceneDepthClear
			&& original.additionalSceneDraws == 2 && original.count == 7;
		if (surfaceBytes < descriptorBytes
			|| plan.attachmentDescriptorOffset > surfaceBytes - descriptorBytes
			|| plan.sceneDrawDescriptorOffset > surfaceBytes - descriptorBytes
			|| plan.presentClearDescriptorOffset > surfaceBytes - descriptorBytes
			|| plan.readbackDescriptorOffset > surfaceBytes - descriptorBytes
			|| plan.sampledTextureDescriptorOffset > surfaceBytes - descriptorBytes
			|| (plan.sceneInputSampled.enabled
				&& (plan.sceneInputTextureDescriptorOffset > surfaceBytes - descriptorBytes
					|| uint64_t(plan.sceneInputTextureDescriptorOffset)
						!= uint64_t(plan.sampledTextureDescriptorOffset) + descriptorBytes))
			|| (rm006Scene && (plan.sampled.payloadCount != 1
				|| plan.sampled.payloads[0].surfaceBlockOffset != plan.sampledTextureDescriptorOffset))
			|| (uint64_t(plan.sceneDrawDescriptorOffset)
					!= uint64_t(plan.attachmentDescriptorOffset) + descriptorBytes
					|| uint64_t(plan.presentClearDescriptorOffset)
						!= uint64_t(plan.sceneDrawDescriptorOffset) + descriptorBytes
					|| uint64_t(plan.readbackDescriptorOffset)
						!= uint64_t(plan.presentClearDescriptorOffset) + descriptorBytes
					|| uint64_t(plan.sampledTextureDescriptorOffset)
						!= uint64_t(plan.readbackDescriptorOffset) + descriptorBytes)
			|| (original.dualColorTargets
				&& (plan.attachmentDescriptorOffset < (original.count + 1) * 32
					|| (plan.attachmentDescriptorOffset & 63) != 0
					|| uint64_t(plan.secondaryClearDescriptorOffset) != uint64_t(plan.sampledTextureDescriptorOffset) + descriptorBytes
					|| uint64_t(plan.secondaryDrawDescriptorOffset) != uint64_t(plan.secondaryClearDescriptorOffset) + descriptorBytes
					|| uint64_t(plan.rightPresentDescriptorOffset) != uint64_t(plan.secondaryDrawDescriptorOffset) + descriptorBytes
					|| uint64_t(plan.secondarySampled.payloads[0].surfaceBlockOffset) != uint64_t(plan.rightPresentDescriptorOffset) + descriptorBytes
					|| plan.secondarySampled.payloads[0].surfaceBlockOffset > surfaceBytes - descriptorBytes))
			|| (original.twoPassReadback
				&& (plan.linearReadbackDescriptorOffset > surfaceBytes - descriptorBytes
					|| plan.sampledPresentDescriptorOffset > surfaceBytes - descriptorBytes
					|| uint64_t(plan.linearReadbackDescriptorOffset)
						!= uint64_t(plan.sampledTextureDescriptorOffset) + descriptorBytes
							+ (plan.sceneInputSampled.enabled ? descriptorBytes : 0)
					|| uint64_t(plan.sampledPresentDescriptorOffset)
						!= uint64_t(plan.linearReadbackDescriptorOffset) + descriptorBytes)))
			return false;
		for (size_t i = 0; i < original.count; ++i) {
			const auto& op = plan.operations[i];
			const auto& draw = original.operations[i];
			const bool depthClear = original.sceneDepthClear && i == 0;
			const uint32_t target = rm006Scene && i >= 2 && i <= 4
				? plan.sceneDrawDescriptorOffset : TwoPassTargetDescriptorOffset(plan, original, i);
			if (op.targetDescriptorOffset != target || target > surfaceBytes - descriptorBytes
				|| (depthClear ? op.fragmentProgram != 0 : !kindAt(op.fragmentProgram, kFragmentShader))
				|| (((i >= original.TriangleIndex() && i <= original.LastSceneDrawIndex())
					|| (i >= original.SecondTriangleIndex() && i <= original.LastPresentationIndex()))
					? !kindAt(op.vertexProgram, kVertexShader) : op.vertexProgram != 0)
				|| (original.dualColorTargets && op.bindingTableOffset != (i + 1) * 32)
				|| (draw.indexed ? !kindAt(op.indexBuffer, kIndexBuffer) : op.indexBuffer != 0)
				|| op.bindingTableOffset > surfaceBytes - 32
				|| (rm006Scene && i >= 2 && i <= 4
					&& (op.vertexBindingTableOffset == 0
						|| (op.vertexBindingTableOffset & 31) != 0
						|| op.vertexBindingTableOffset > surfaceBytes
						|| 16 > surfaceBytes - op.vertexBindingTableOffset)))
				return false;
			for (size_t j = 0; j < draw.fetchRangeCount; ++j) {
				if (!kindAt(op.vertexFetch[j], kVertexFetch))
					return false;
			}
		}
		return true;
	}

	static bool ValidatePresentationSampler(const ResourceRange& dynamic,
		const StagedOperationPlan& sampledOperation, const SampledSnapshot& sampled)
	{
		if (!sampled.enabled || sampled.samplerCount != 1 || !sampled.samplers[0].valid)
			return false;
		if (sampledOperation.samplerOffset == 0
			|| sampledOperation.borderOffset > dynamic.byteSize
			|| SamplerPolicy::kBorderColorAlignment > dynamic.byteSize - sampledOperation.borderOffset
			|| sampledOperation.samplerOffset > dynamic.byteSize
			|| SamplerPolicy::kSamplerStateBytes > dynamic.byteSize - sampledOperation.samplerOffset)
			return false;
		SamplerPolicy::SamplerState sampler = {};
		if (!SamplerPolicy::Decode((const uint8_t*)dynamic.ownerCpu
				+ sampledOperation.samplerOffset, SamplerPolicy::kSamplerStateBytes,
				dynamic.byteSize, sampler)
			|| sampler.borderColorOffset != sampledOperation.borderOffset
			|| !SamplerPolicy::Validate(sampler, dynamic.byteSize))
			return false;
		uint8_t expectedSampler[SamplerPolicy::kSamplerStateBytes];
		memcpy(expectedSampler, sampled.samplers[0].samplerBytes,
			sizeof(expectedSampler));
		WriteDword(expectedSampler + 8, sampledOperation.borderOffset);
		if (memcmp(expectedSampler, (const uint8_t*)dynamic.ownerCpu
				+ sampledOperation.samplerOffset, sizeof(expectedSampler)) != 0
			|| memcmp(sampled.samplers[0].borderBytes,
				(const uint8_t*)dynamic.ownerCpu + sampledOperation.borderOffset,
				SamplerPolicy::kBorderColorStateBytes) != 0)
			return false;
		return true;
	}

	// Encode positive integer and half-integer pixel coordinates without
	// using floating-point registers in the kernel.
	static uint32_t HalfPixelFloatBits(uint32_t twiceValue)
	{
		if (twiceValue == 0)
			return 0;
		unsigned exponent = 0;
		for (uint32_t n = twiceValue; n > 1; n >>= 1)
			++exponent;
		return ((126u + exponent) << 23)
			| ((twiceValue << (23 - exponent)) & UINT32_C(0x7fffff));
	}

	static bool ValidateDualColorRegion(const ResourceRange& dynamic, const StagedOperationPlan& op,
		uint32_t x, uint32_t width, uint32_t height)
	{
		const size_t sf = op.dynamicOffsets[DrawDynamicPolicy::kSfViewport];
		const size_t sc = op.dynamicOffsets[DrawDynamicPolicy::kScissor];
		if (width == 0 || height == 0 || height > 65536 || x > 65535 || width > 65536 - x
			|| sf > dynamic.byteSize || 64 > dynamic.byteSize - sf
			|| sc > dynamic.byteSize || 8 > dynamic.byteSize - sc)
			return false;
		const uint8_t* bytes = (const uint8_t*)dynamic.ownerCpu;
		const uint32_t lastX = x + width - 1, lastY = height - 1;
		const auto word = [&](size_t dword) { return ReadByteDword(bytes + sf + dword * 4); };
		return ReadByteDword(bytes + sc) == x && ReadByteDword(bytes + sc + 4) == (lastX | (lastY << 16))
			&& word(0) == HalfPixelFloatBits(width) && word(1) == HalfPixelFloatBits(height)
			&& word(2) == UINT32_C(0x3f800000) && word(3) == HalfPixelFloatBits(2 * x + width)
			&& word(4) == HalfPixelFloatBits(height) && word(5) == 0
			&& word(12) == HalfPixelFloatBits(2 * x) && word(13) == HalfPixelFloatBits(2 * lastX)
			&& word(14) == 0 && word(15) == HalfPixelFloatBits(2 * lastY);
	}

	static bool ValidateDualColorImage(const OwnerImage& image, const StagedDrawPlan& plan,
		const Analyzer::StagedDrawAnalysis& staged,
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const Validator::Metadata& secondSceneTarget)
	{
		const auto& surface = StagedRange(image, plan.surfaceHeap);
		const auto& dynamic = StagedRange(image, plan.dynamicHeap);
		const size_t second = staged.SecondSceneClearIndex(), scene = staged.TriangleIndex();
		const size_t left = staged.SecondTriangleIndex(), right = staged.LastPresentationIndex();
		const auto& sceneA = StagedRange(image, plan.attachment);
		const auto& sceneB = StagedRange(image, plan.secondaryAttachment);
		const auto& window = StagedRange(image, plan.readback);
		const auto& sample = plan.secondarySampled;
		const auto& sampleA = plan.sampled;
		const auto& output = targets[staged.SecondClearIndex()].RenderFootprint();
		if (!sceneA.gpuWrites || !sceneB.gpuWrites || !window.gpuWrites
			|| !sample.enabled || sample.rectangleCopy || sample.pairCount != 1 || sample.payloadCount != 1
			|| sample.samplerCount != 1 || sample.pairs[0].bindingTableIndex != 2
			|| sample.pairs[0].samplerIndex != 0 || sample.pairs[0].samplerPlanIndex != 0
			|| sampleA.pairCount != 1 || sampleA.payloadCount != 1 || sampleA.samplerCount != 1
			|| sampleA.pairs[0].bindingTableIndex != 2 || sampleA.pairs[0].samplerIndex != 0
			|| sampleA.pairs[0].samplerPlanIndex != 0
			|| sample.pixelTableOffset != plan.operations[right].bindingTableOffset
			|| sampleA.pixelTableOffset != plan.operations[left].bindingTableOffset
			|| sample.targetSurfaceBlockOffset != plan.rightPresentDescriptorOffset
			|| secondSceneTarget.BindingTableIndex() != 1 || output.layout != Validator::kYMajor64KTarget
			|| Depth::Overlaps(targets[staged.ClearIndex()].Target(), targets[second].Target()))
			return false;
		const uint8_t* heap = (const uint8_t*)surface.ownerCpu;
		const auto matches = [&](const Validator::Metadata& metadata, const ResourceRange& span, size_t offset) {
			return span.sourceGpu == metadata.Target().requestedAddress && span.sourceBytes == metadata.Target().requestedBytes
				&& offset <= surface.byteSize && 64 <= surface.byteSize - offset
				&& Validator::ValidateRelocatedTargetDescriptor(metadata, heap + offset, 64, span.ownerGpu, span.byteSize);
		};
		const auto& payload = sample.payloads[0];
		const size_t sampledB = payload.surfaceBlockOffset;
		if (!matches(targets[second], sceneB, plan.secondaryClearDescriptorOffset)
			|| !matches(secondSceneTarget, sceneB, plan.secondaryDrawDescriptorOffset)
			|| !matches(secondSceneTarget, sceneB, sampledB)
			|| !matches(targets[right], window, plan.rightPresentDescriptorOffset)
			|| sceneA.sourceGpu != sampleA.payloads[0].sourceGpu || sceneA.byteSize != sampleA.payloads[0].byteSize
			|| sceneB.sourceGpu != payload.sourceGpu || sceneB.byteSize != payload.byteSize
			|| memcmp(heap + sampledB, payload.surfaceBytes, 32) != 0
			|| memcmp(heap + sampledB + 40, payload.surfaceBytes + 40, 24) != 0
			|| !ValidatePresentationSampler(dynamic, plan.operations[right], sample))
			return false;

		for (size_t i = 0; i < staged.count; ++i) {
			const auto& op = plan.operations[i];
			const uint8_t target = i == second ? plan.secondaryAttachment : (i <= scene ? plan.attachment : plan.readback);
			const uint8_t sampledSpan = i == left ? plan.attachment : (i == right ? plan.secondaryAttachment : StagedDrawPlan::kNoStagedSpan);
			const uint32_t sampledOffset = i == left ? plan.sampledTextureDescriptorOffset : (i == right ? payload.surfaceBlockOffset : 0);
			if (op.targetSpan != target || op.secondaryTargetSpan != (i == scene ? plan.secondaryAttachment : 0)
				|| op.sampledSourceSpan != sampledSpan || op.sampledDescriptorOffset != sampledOffset
				|| targets[i].BindingTableIndex() != 0
				|| !matches(targets[i], StagedRange(image, target), op.targetDescriptorOffset))
				return false;
			const uint8_t* table = heap + op.bindingTableOffset;
			for (unsigned entry = 0; entry < 8; ++entry) {
				uint32_t expected = 0;
				if (entry == 0)
					expected = op.targetDescriptorOffset;
				else if (entry == 1 && i == scene)
					expected = plan.secondaryDrawDescriptorOffset;
				else if (entry == 2)
					expected = sampledOffset;
				if (ReadByteDword(table + entry * 4) != expected)
					return false;
			}
		}
		const auto& source = targets[scene].RenderFootprint();
		const uint32_t width = output.y64k.width, height = output.y64k.height;
		const size_t leftScissor = plan.operations[left].dynamicOffsets[DrawDynamicPolicy::kScissor];
		if (source.layout != Validator::kYMajor64KTarget || leftScissor > dynamic.byteSize
			|| 8 > dynamic.byteSize - leftScissor || width < 2 || width > 65536 || height > 65536)
			return false;
		const uint32_t split = (ReadByteDword((const uint8_t*)dynamic.ownerCpu + leftScissor + 4) & 0xffff) + 1;
		return split < width && ValidateDualColorRegion(dynamic, plan.operations[scene], 0, source.y64k.width, source.y64k.height)
			&& ValidateDualColorRegion(dynamic, plan.operations[left], 0, split, height)
			&& ValidateDualColorRegion(dynamic, plan.operations[right], split, width - split, height);
	}

	// SourceLocation contains padding after the validity flag. Compare the
	// decoded locations, since independent analysis need not set padding.
	static bool SamePrimitiveLocations(const Analyzer::SourceLocations& left,
		const Analyzer::SourceLocations& right)
	{
		return SameLocation(left.vfTopology, right.vfTopology)
			&& SameLocation(left.primitivePacket, right.primitivePacket)
			&& SameLocation(left.primitiveControl, right.primitiveControl)
			&& SameLocation(left.primitiveVertexCount, right.primitiveVertexCount)
			&& SameLocation(left.primitiveFirstVertex, right.primitiveFirstVertex)
			&& SameLocation(left.primitiveInstanceCount, right.primitiveInstanceCount)
			&& SameLocation(left.primitiveFirstInstance, right.primitiveFirstInstance)
			&& SameLocation(left.primitiveBaseVertex, right.primitiveBaseVertex);
	}

	static bool ValidateStagedTwoPassRelocations(const OwnerImage& image,
		const StagedDrawPlan& plan, const Analyzer::StagedDrawAnalysis& original,
		const Analyzer::StagedDrawAnalysis& relocated,
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const Validator::Metadata* secondSceneTarget = NULL)
	{
		if (original.dualColorTargets != (secondSceneTarget != NULL)
			|| original.dualColorTargets != relocated.dualColorTargets
			|| !SameLocation(original.firstSceneClearFlush, relocated.firstSceneClearFlush)
			|| !original.twoPass || !relocated.twoPass || !plan.twoPass
			|| original.twoPassReadback != relocated.twoPassReadback
			|| original.count != relocated.count || original.sceneDepthClear != relocated.sceneDepthClear
			|| original.additionalSceneDraws != relocated.additionalSceneDraws
			|| !SameLocation(original.depthClearFlush, relocated.depthClearFlush)
			|| original.textured || relocated.textured
			|| !ValidateTwoPassFetchRangeShape(original) || !ValidateTwoPassFetchRangeShape(relocated)
			|| original.scratchWrites.count == 0 || original.scratchWrites.count > Analyzer::kMaxScratchWrites
			|| plan.sampledBindingTableIndex > 7
			|| !ValidateTwoPassSbaShape(original)
			|| !ValidateTwoPassSbaShape(relocated)
			|| !ValidateTwoPassSynchronizationOrder(original, plan.commandBytes)
			|| !ValidateTwoPassSynchronizationOrder(relocated, plan.commandBytes)
			|| !ValidateTwoPassImageLayout(image, plan, original)
			|| !SameLocation(original.cpsSync, relocated.cpsSync)
			|| !SameLocation(original.cpsPointer, relocated.cpsPointer)
			|| !SameLocation(original.clearFlush, relocated.clearFlush)
			|| !SameLocation(original.renderFlush, relocated.renderFlush)
			|| !SameLocation(original.samplerInvalidate, relocated.samplerInvalidate)
			|| !SameLocation(original.secondClearFlush, relocated.secondClearFlush)
			|| !SameLocation(original.secondRenderFlush, relocated.secondRenderFlush)
			|| !SameLocation(original.readbackFlush, relocated.readbackFlush)
			|| !SameLocation(original.readbackInvalidate, relocated.readbackInvalidate)
			|| !SameLocation(original.terminalDisable, relocated.terminalDisable)
			|| original.scratchWrites.count != relocated.scratchWrites.count)
			return false;
		const bool hasReadback = original.twoPassReadback;
		const bool rm006Scene = original.sceneDepthClear
			&& original.additionalSceneDraws == 2 && original.count == 7;
		const auto& surface = StagedRange(image, plan.surfaceHeap);
		const auto& dynamic = StagedRange(image, plan.dynamicHeap);
		const auto& scratch = StagedRange(image, plan.scratch);
		const auto& attachment = StagedRange(image, plan.attachment);
		const auto& readback = StagedRange(image, plan.readback);
		const ResourceRange* linear = hasReadback
			? &StagedRange(image, plan.linearReadback) : NULL;
		const uint32_t instructionPages = StagedInstructionHeapUnits(image, plan);
		SampledSurfacePolicy::SurfaceState sampledSurface = {};
		SampledSurfacePolicy::SurfaceFootprint sampledFootprint = {};
		const uint8_t* sampledDescriptor = (const uint8_t*)surface.ownerCpu
			+ plan.sampledTextureDescriptorOffset;
		const uint8_t* plannedSampledDescriptor = plan.sampled.payloads[0].surfaceBytes;
		const uint8_t* presentDescriptor = (const uint8_t*)surface.ownerCpu
			+ plan.readbackDescriptorOffset;
		const uint8_t* plannedPresentDescriptor = targets[original.SecondTriangleIndex()].SurfaceStateBytes();
		if (hasReadback) {
			SampledSurfacePolicy::SurfaceState presentSample = {};
			SampledSurfacePolicy::SurfaceFootprint presentFootprint = {};
			const uint8_t* sampledPresent = (const uint8_t*)surface.ownerCpu
				+ plan.sampledPresentDescriptorOffset;
			const uint8_t* plannedPresent = plan.sampledPresentBytes;
			const uint8_t* linearDescriptor = (const uint8_t*)surface.ownerCpu
				+ plan.linearReadbackDescriptorOffset;
			const uint8_t* plannedLinear = targets[original.ReadbackIndex()].SurfaceStateBytes();
			const auto* positions = StagedFetch(image, plan.operations[original.ReadbackIndex()], original.operations[original.ReadbackIndex()], 0);
			const auto* constants = StagedFetch(image, plan.operations[original.ReadbackIndex()], original.operations[original.ReadbackIndex()], 1);
			const auto& readbackOp = plan.operations[original.ReadbackIndex()];
			uint32_t borderOffset = 0;
			if (linear == NULL || positions == NULL || constants == NULL
				|| !plan.readbackSampler.valid || plan.readbackSampler.samplerIndex != 0
				|| readbackOp.targetSpan != plan.linearReadback
				|| readbackOp.sampledSourceSpan != plan.readback
				|| readbackOp.targetDescriptorOffset != plan.linearReadbackDescriptorOffset
				|| readbackOp.sampledDescriptorOffset != plan.sampledPresentDescriptorOffset
				|| !Geometry::ValidateFullScreenRectangle((const uint8_t*)positions->ownerCpu,
					positions->byteSize, targets[original.ReadbackIndex()].RenderFootprint().linearRgba8.width,
					targets[original.ReadbackIndex()].RenderFootprint().linearRgba8.height)
				|| !Geometry::ValidateIdentityCopyConstants((const uint8_t*)constants->ownerCpu,
					constants->byteSize, true)
				|| !Validator::ValidateRelocatedTargetDescriptor(targets[original.ReadbackIndex()],
					linearDescriptor, 64, linear->ownerGpu, linear->byteSize)
				|| !Validator::ValidateRelocatedTargetDescriptor(targets[original.SecondClearIndex()],
					sampledPresent, 64, readback.ownerGpu, readback.byteSize)
				|| !SampledSurfacePolicy::Decode(sampledPresent, 64, presentSample)
				|| !SampledSurfacePolicy::ComputeFootprint(presentSample, presentFootprint)
				|| !presentSample.y64k || presentSample.baseAddress != readback.ownerGpu
				|| presentFootprint.mainImageBytes > readback.byteSize
				|| memcmp(sampledPresent, plannedPresent, 32) != 0
				|| memcmp(sampledPresent + 40, plannedPresent + 40, 24) != 0
				|| memcmp(linearDescriptor, plannedLinear, 32) != 0
				|| memcmp(linearDescriptor + 40, plannedLinear + 40, 24) != 0
				|| readbackOp.samplerOffset == 0
				|| readbackOp.samplerOffset > dynamic.byteSize
				|| SamplerPolicy::kSamplerStateBytes > dynamic.byteSize
					- readbackOp.samplerOffset
				|| readbackOp.borderOffset > dynamic.byteSize
				|| SamplerPolicy::kBorderColorStateBytes > dynamic.byteSize
					- readbackOp.borderOffset
				|| !CopyLayoutPolicy::ValidateLoadLzSampler(
					(const uint8_t*)dynamic.ownerCpu + readbackOp.samplerOffset,
					SamplerPolicy::kSamplerStateBytes, dynamic.byteSize, borderOffset)
				|| borderOffset != readbackOp.borderOffset
				|| memcmp((const uint8_t*)dynamic.ownerCpu + readbackOp.samplerOffset,
					plan.readbackSampler.samplerBytes, 8) != 0
				|| memcmp((const uint8_t*)dynamic.ownerCpu + readbackOp.samplerOffset + 12,
					plan.readbackSampler.samplerBytes + 12, 4) != 0
				|| memcmp((const uint8_t*)dynamic.ownerCpu + readbackOp.borderOffset,
					plan.readbackSampler.borderBytes,
					SamplerPolicy::kBorderColorStateBytes) != 0)
				return false;
		}
		if (instructionPages == 0 || relocated.scratchWrites.address != scratch.ownerGpu
			|| (relocated.cpsPointer.valid && (relocated.cpsOffset != plan.cpsOffset
				|| relocated.cpsAddress != dynamic.ownerGpu + plan.cpsOffset
				|| !ValidateStagedCpsGroup(dynamic, plan.cpsOffset)))
			|| !Validator::ValidateRelocatedTargetDescriptor(targets[original.ClearIndex()],
				(uint8_t*)surface.ownerCpu + plan.attachmentDescriptorOffset, 64,
				attachment.ownerGpu, attachment.byteSize)
			|| !Validator::ValidateRelocatedTargetDescriptor(targets[original.TriangleIndex()],
				(uint8_t*)surface.ownerCpu + plan.sceneDrawDescriptorOffset, 64,
				attachment.ownerGpu, attachment.byteSize)
			|| !Validator::ValidateRelocatedTargetDescriptor(targets[original.SecondClearIndex()],
				(uint8_t*)surface.ownerCpu + plan.presentClearDescriptorOffset, 64,
				readback.ownerGpu, readback.byteSize)
			|| !Validator::ValidateRelocatedTargetDescriptor(targets[original.SecondTriangleIndex()],
				(uint8_t*)surface.ownerCpu + plan.readbackDescriptorOffset, 64,
				readback.ownerGpu, readback.byteSize)
			|| !SampledSurfacePolicy::Decode(
				(uint8_t*)surface.ownerCpu + plan.sampledTextureDescriptorOffset, 64,
				sampledSurface)
			|| !SampledSurfacePolicy::ComputeFootprint(sampledSurface, sampledFootprint)
			|| !sampledSurface.y64k
			|| sampledSurface.baseAddress != attachment.ownerGpu
			|| sampledFootprint.mainImageBytes > attachment.byteSize
			|| memcmp(sampledDescriptor, plannedSampledDescriptor, 32) != 0
			|| memcmp(sampledDescriptor + 40, plannedSampledDescriptor + 40, 24) != 0
			|| memcmp(presentDescriptor, plannedPresentDescriptor, 32) != 0
			|| memcmp(presentDescriptor + 40, plannedPresentDescriptor + 40, 24) != 0)
			return false;
		if (plan.sceneInputSampled.enabled) {
			const ResourceRange& sampledInput =
				StagedRange(image, plan.sceneInputTexture);
			const uint8_t* descriptor = (const uint8_t*)surface.ownerCpu
				+ plan.sceneInputTextureDescriptorOffset;
			const SampledPayloadPlan& payload =
				plan.sceneInputSampled.payloads[0];
			SampledSurfacePolicy::SurfaceState decoded = {};
			SampledSurfacePolicy::SurfaceFootprint footprint = {};
			if (!SampledSurfacePolicy::Decode(descriptor, 64, decoded)
				|| !SampledSurfacePolicy::ComputeFootprint(decoded, footprint)
				|| decoded.baseAddress != sampledInput.ownerGpu
				|| footprint.mainImageBytes != sampledInput.byteSize
				|| sampledInput.sourceGpu != payload.sourceGpu
				|| sampledInput.sourceBytes != payload.byteSize
				|| memcmp(descriptor, payload.surfaceBytes, 32) != 0
				|| memcmp(descriptor + 40, payload.surfaceBytes + 40, 24) != 0)
				return false;
			const auto& inputOperation = plan.operations[original.TriangleIndex()];
			if (inputOperation.samplerOffset == 0
				|| inputOperation.samplerOffset > dynamic.byteSize
				|| SamplerPolicy::kSamplerStateBytes
					> dynamic.byteSize - inputOperation.samplerOffset
				|| inputOperation.borderOffset > dynamic.byteSize
				|| SamplerPolicy::kBorderColorStateBytes
					> dynamic.byteSize - inputOperation.borderOffset)
				return false;
			uint8_t expectedInputSampler[SamplerPolicy::kSamplerStateBytes];
			memcpy(expectedInputSampler,
				plan.sceneInputSampled.samplers[0].samplerBytes,
				sizeof(expectedInputSampler));
			WriteDword(expectedInputSampler + 8, inputOperation.borderOffset);
			if (memcmp(expectedInputSampler, (const uint8_t*)dynamic.ownerCpu
					+ inputOperation.samplerOffset, sizeof(expectedInputSampler)) != 0
				|| memcmp(plan.sceneInputSampled.samplers[0].borderBytes,
					(const uint8_t*)dynamic.ownerCpu + inputOperation.borderOffset,
					SamplerPolicy::kBorderColorStateBytes) != 0)
				return false;
		}
		if (!ValidatePresentationSampler(dynamic, plan.operations[original.SecondTriangleIndex()], plan.sampled))
			return false;
		if (secondSceneTarget != NULL && !ValidateDualColorImage(image, plan, original, targets, *secondSceneTarget))
			return false;
		for (size_t i = 0; i < original.scratchWrites.count; ++i) {
			if (!SameLocation(original.scratchWrites.destinations[i],
				relocated.scratchWrites.destinations[i]))
				return false;
		}
		for (size_t i = 0; i < original.count; ++i) {
			const auto& expected = original.operations[i];
			const auto& op = relocated.operations[i];
			const auto& layout = plan.operations[i];
			const auto& sba = op.stateBaseAddress;
			const bool depthClear = original.sceneDepthClear && i == 0;
			const ResourceRange* fragment = depthClear ? NULL : &StagedRange(image, layout.fragmentProgram);
			const uint8_t* table = (const uint8_t*)surface.ownerCpu + layout.bindingTableOffset;
			const uint32_t targetOffset = layout.targetDescriptorOffset;
			if (i >= original.TriangleIndex() && i <= original.LastSceneDrawIndex()
				&& !Validator::ValidateRelocatedTargetDescriptor(targets[i],
					(const uint8_t*)surface.ownerCpu + targetOffset, 64, attachment.ownerGpu, attachment.byteSize))
				return false;
			if (targets[i].BindingTableIndex() > 7
				|| !SameLocations(expected.sourceLocations, op.sourceLocations)
				|| (rm006Scene && !SamePrimitiveLocations(expected.sourceLocations,
					op.sourceLocations))
				|| !SameSbeState(expected.renderStages.sbe, op.renderStages.sbe)
				|| !SameSbeSwizState(expected.renderStages.sbeSwiz,
					op.renderStages.sbeSwiz)
				|| op.vertexUrbEntryBytes != expected.vertexUrbEntryBytes
				|| op.indexed != expected.indexed
				|| op.renderStages.vertex.enabled != expected.renderStages.vertex.enabled
				|| op.renderStages.pixel.bindingTableEntryCount != expected.renderStages.pixel.bindingTableEntryCount
				|| op.renderStages.pixel.samplerPrefetchCount != expected.renderStages.pixel.samplerPrefetchCount
				|| memcmp(op.renderStages.pixel.dispatchEnabled, expected.renderStages.pixel.dispatchEnabled,
					sizeof(op.renderStages.pixel.dispatchEnabled)) != 0
				|| op.rectangleClear != expected.rectangleClear
				|| op.singleDirectDraw != expected.singleDirectDraw
				|| sba.values.instruction.address != image.gpuBase
				|| sba.values.instructionSizeUnits != instructionPages
				|| sba.values.surfaceState.address != surface.ownerGpu
				|| sba.values.dynamicState.address != dynamic.ownerGpu
				|| sba.values.dynamicStateSizeUnits != dynamic.mappingBytes / 4096
				|| (!depthClear && !sba.MatchesInstructionAddress(ActivePixelKernelOffset(op.renderStages.pixel),
					fragment->ownerGpu))
				|| op.renderStages.pixel.bindingTablePointerOffset != layout.bindingTableOffset
				|| (rm006Scene
					? op.renderStages.vertex.bindingTablePointerOffset
						!= layout.vertexBindingTableOffset
					: op.renderStages.vertex.bindingTablePointerOffset != 0)
				|| (layout.samplerOffset != 0
					&& op.renderStages.pixel.samplerStatePointerOffset != layout.samplerOffset)
				|| (depthClear && (!expected.depth.clear || !op.depth.clear || op.renderStages.pixel.active))
				|| (!depthClear && ReadByteDword(table + (size_t)targets[i].BindingTableIndex() * 4)
					!= targetOffset)
				|| (i == original.SecondTriangleIndex() && ReadByteDword(table
					+ (size_t)plan.sampledBindingTableIndex * 4)
					!= plan.sampledTextureDescriptorOffset)
				|| (i == original.ReadbackIndex() && ReadByteDword(table + 4)
					!= plan.sampledPresentDescriptorOffset)
				|| (plan.sceneInputSampled.enabled && i == original.TriangleIndex()
					&& ReadByteDword(table + (size_t)plan.sceneInputSampled
						.pairs[0].bindingTableIndex * 4)
					!= plan.sceneInputTextureDescriptorOffset)
				|| !ValidateStagedGeometryRelocations(image, layout, expected, op))
				return false;
			for (size_t j = 0; j < DrawDynamicPolicy::kCount; ++j) {
				const auto& expectedRef = expected.dynamicState.references[j];
				const auto& relocatedRef = op.dynamicState.references[j];
				const auto kind = (DrawDynamicPolicy::Kind)j;
				const auto spec = DrawDynamicPolicy::Describe(kind);
				if (!SameLocation(expectedRef.location, relocatedRef.location)
					|| (expectedRef.location.valid
						&& (relocatedRef.address != dynamic.ownerGpu + layout.dynamicOffsets[j]
							|| layout.dynamicOffsets[j] > dynamic.byteSize
							|| spec.bytes > dynamic.byteSize - layout.dynamicOffsets[j]
							|| !DrawDynamicPolicy::ValidateForDraw(kind,
								(const uint8_t*)dynamic.ownerCpu + layout.dynamicOffsets[j],
								spec.bytes, op.psBlendKnown, op.psBlend))))
					return false;
			}
			for (size_t stage = 0; stage < 2; ++stage) {
				const auto& expectedPush = expected.pushConstants[stage];
				const auto& relocatedPush = op.pushConstants[stage];
				if (expectedPush.valid != relocatedPush.valid
					|| !SameLocation(expectedPush.packetLocation, relocatedPush.packetLocation))
					return false;
				for (size_t slot = 0; slot < Analyzer::PushConstantPolicy::kSlotCount; ++slot) {
					const auto& source = expectedPush.packet.ranges[slot];
					const auto& destination = relocatedPush.packet.ranges[slot];
					const size_t offset = layout.pushOffsets[stage][slot];
					if (source.bytes != destination.bytes
						|| (source.bytes != 0 && (destination.address != dynamic.ownerGpu + offset
							|| offset > dynamic.byteSize
							|| source.bytes > dynamic.byteSize - offset)))
						return false;
				}
			}
			if (layout.vertexProgram != 0
				&& !sba.MatchesInstructionAddress(op.renderStages.vertex.kernelStartPointer,
					StagedRange(image, layout.vertexProgram).ownerGpu))
				return false;
		}
		return true;
	}

	static Result BuildDraw(const uint32_t* sourceCommand,
		size_t commandBytes, uint64_t sourceCommandGpu, size_t segmentCount,
		const DrawPlan& plan,
		const Analyzer::Analysis& analysis, const ShaderSpan& vertexShader,
		const ShaderSpan& fragmentShader,
		const IntelN100Gen12RenderTargetValidator::Metadata& target,
		uint64_t lifetimeToken, uint64_t ownerGpuAddress, void* destination,
		size_t destinationCapacity, CopyDrawRange copyRange,
		RevalidateOwnerImage revalidate, void* context, OwnerImage& image,
		SampledSnapshot& sampledRecheck)
	{
		const SampledResourceView empty = {};
		return BuildDraw(sourceCommand, commandBytes, sourceCommandGpu,
			segmentCount, plan, analysis, vertexShader, fragmentShader, target,
		empty, lifetimeToken, ownerGpuAddress, destination,
		destinationCapacity, copyRange, revalidate, context, image,
			sampledRecheck);
	}

	static Result BuildDraw(const uint32_t* sourceCommand,
		size_t commandBytes, uint64_t sourceCommandGpu, size_t segmentCount,
		const DrawPlan& plan,
		const Analyzer::Analysis& analysis, const ShaderSpan& vertexShader,
		const ShaderSpan& fragmentShader,
		const IntelN100Gen12RenderTargetValidator::Metadata& target,
		const SampledResourceView& sampledView,
		uint64_t lifetimeToken, uint64_t ownerGpuAddress, void* destination,
		size_t destinationCapacity, CopyDrawRange copyRange,
		RevalidateOwnerImage revalidate, void* context, OwnerImage& image,
		SampledSnapshot& sampledRecheck)
	{
		image = {};
		if (sourceCommand == NULL || destination == NULL || copyRange == NULL
			|| revalidate == NULL || lifetimeToken == 0
			|| &sampledRecheck == &plan.sampled)
			return kInvalidArgument;
		if (!PlanMatches(plan, sourceCommandGpu, commandBytes, segmentCount,
				analysis, vertexShader, fragmentShader, target, sampledView,
				sampledRecheck))
			return kInvalidProof;
		if (segmentCount != 1 || !analysis.drawState.captured
			|| analysis.drawState.singleDirectDraw == plan.fragmentOnly
			|| analysis.drawCount != 1
			|| analysis.fetchRangeCount != analysis.drawState.fetchRangeCount
			|| analysis.drawState.vertexBufferCount
				> Geometry::kMaxVertexBindings
			|| analysis.drawState.fetchRangeCount == 0
			|| analysis.drawState.fetchRangeCount > Geometry::kMaxVertexBindings
			|| analysis.drawState.indexed != plan.indexed)
			return kInvalidProof;
		const Analyzer::DrawStateSnapshot& draw = analysis.drawState;
		const Analyzer::StateBaseAddressState& sba = draw.stateBaseAddress;
		const Analyzer::RenderStageState::State& stages = draw.renderStages;
		if ((sba.knownBaseMask
				& (Analyzer::StateBaseAddressState::kInstructionBase
					| Analyzer::StateBaseAddressState::kSurfaceStateBase))
				!= (Analyzer::StateBaseAddressState::kInstructionBase
					| Analyzer::StateBaseAddressState::kSurfaceStateBase)
			|| !draw.sourceLocations.sbaInstruction.valid
			|| !draw.sourceLocations.sbaSurface.valid
			|| !draw.sourceLocations.pixelBindingTablePointer.valid
			|| !stages.vertex.stateKnown
			|| stages.vertex.enabled == plan.fragmentOnly
			|| !stages.pixel.stateKnown || !stages.pixel.active
			|| !stages.pixel.bindingTablePointerKnown
			|| (!plan.fragmentOnly
				&& !sba.MatchesInstructionAddress(stages.vertex.kernelStartPointer,
					vertexShader.gpuAddress))
			|| !sba.MatchesInstructionAddress(ActivePixelKernelOffset(stages.pixel),
				fragmentShader.gpuAddress))
			return kInvalidProof;
		if (!plan.sampled.enabled
			&& ((!plan.fragmentOnly && !ExactNoSamplerShader(vertexShader,
					IntelN100Gen12ShaderEffectPolicy::kVertexStage,
					stages.vertex.samplerPrefetchCount))
				|| !ExactNoSamplerShader(fragmentShader,
					IntelN100Gen12ShaderEffectPolicy::kFragmentStage,
					stages.pixel.samplerPrefetchCount)))
			return kInvalidProof;
		if (EnabledPixelVariants(stages.pixel) != 1
			|| target.BindingTableIndex() > 7
			|| target.BindingTableIndex() >= stages.pixel.bindingTableEntryCount
			|| fragmentShader.effects->renderTargetBindingMask
				!= (UINT32_C(1) << target.BindingTableIndex())
			|| target.EntryOwner().requestedAddress
				!= target.BindingTableAddress()
			|| target.EntryOwner().requestedBytes != sizeof(uint32_t)
			|| target.SurfaceOwner().requestedAddress
				!= target.SurfaceStateAddress()
			|| target.SurfaceOwner().requestedBytes
				!= IntelN100Gen12RenderTargetValidator::SurfacePolicy::kRenderSurfaceStateBytes
			|| target.Target().requestedAddress != target.RenderFootprint().BaseAddress()
			|| target.RenderFootprint().MainImageBytes() == 0
			|| target.RenderFootprint().MainImageBytes() > SIZE_MAX
			|| target.Target().requestedBytes
				!= (size_t)target.RenderFootprint().MainImageBytes()
			|| !target.EntryOwner().clientOwned
			|| !target.SurfaceOwner().clientOwned
			|| !target.Target().clientOwned)
			return kInvalidProof;
		if (commandBytes == 0 || commandBytes > kMaxCommandBytes
			|| (commandBytes & 3) != 0 || ((uintptr_t)sourceCommand & 3) != 0
			|| ((uintptr_t)destination & (uintptr_t)0xfff) != 0
			|| (destinationCapacity & 0xfff) != 0
			|| sourceCommandGpu >= kGpuAddressLimitExclusive
			|| commandBytes > kGpuAddressLimitExclusive - sourceCommandGpu)
			return kInvalidCommand;
		if (ownerGpuAddress >= kGpuAddressLimitExclusive
			|| (ownerGpuAddress & UINT64_C(0xfff)) != 0
			|| ownerGpuAddress == 0
			|| destinationCapacity > kGpuAddressLimitExclusive - ownerGpuAddress)
			return kOverflow;
		if (plan.targetGpuAlignment == 0
			|| (plan.targetGpuAlignment & (plan.targetGpuAlignment - 1)) != 0)
			return kInvalidProof;
		const PlannedSpan* targetSpan = NULL;
		for (size_t i = 0; i < plan.spanCount; ++i) {
			if (plan.spans[i].kind != kRenderTarget)
				continue;
			if (targetSpan != NULL)
				return kInvalidProof;
			targetSpan = &plan.spans[i];
		}
		uint64_t relocatedTargetGpu;
		if (targetSpan == NULL
			|| !Add(ownerGpuAddress, targetSpan->imageOffset,
				relocatedTargetGpu)
			|| (relocatedTargetGpu & (plan.targetGpuAlignment - 1)) != 0)
			return kInvalidProof;
		if (plan.imageMappingBytes == 0
			|| destinationCapacity < plan.imageMappingBytes)
			return kCapacityExceeded;
		size_t commandMappingBytes;
		if (!Align(commandBytes, 4096, commandMappingBytes)
			|| commandMappingBytes > destinationCapacity)
			return kCapacityExceeded;
		if (RangesOverlap(ownerGpuAddress, destinationCapacity,
				sourceCommandGpu, commandBytes)
			|| (uintptr_t)sourceCommand > UINTPTR_MAX - commandBytes
			|| (uintptr_t)destination > UINTPTR_MAX - destinationCapacity
			|| RangesOverlap((uintptr_t)sourceCommand, commandBytes,
				(uintptr_t)destination, destinationCapacity))
			return kInvalidRange;

		image.cpuBase = destination;
		image.gpuBase = ownerGpuAddress;
		image.commandBytes = commandBytes;
		image.commandMappingBytes = commandMappingBytes;
		image.imageBytes = plan.imageBytes;
		image.imageMappingBytes = plan.imageMappingBytes;
		image.lifetimeToken = lifetimeToken;
		size_t cursor = image.commandMappingBytes;
		if ((!plan.fragmentOnly && !PlanRange(image, vertexShader.gpuAddress,
				vertexShader.byteSize, vertexShader.byteSize, 64, false,
				kVertexShader, ownerGpuAddress, destination, destinationCapacity, cursor))
			|| !PlanRange(image, fragmentShader.gpuAddress,
				fragmentShader.byteSize, fragmentShader.byteSize, 64, false,
			kFragmentShader, ownerGpuAddress, destination,
			destinationCapacity, cursor))
			return ClearAndFail(image, kCapacityExceeded);

		if (draw.indexed) {
			if (!PlanRange(image, draw.indexRange.gpuAddress,
					draw.indexRange.byteSize, draw.indexRange.byteSize,
					draw.indexBuffer.buffer.indexSize, false, kIndexBuffer,
					ownerGpuAddress, destination, destinationCapacity, cursor))
				return ClearAndFail(image, kCapacityExceeded);
			ResourceRange& range = image.resources[image.resourceCount - 1];
			range.sourceBytes = draw.indexRange.byteSize;
			range.pointerLocation = draw.indexBuffer.addressLocation;
			range.sizeLocation = draw.indexBuffer.sizeLocation;
			range.sourceSizeValue = (uint32_t)draw.indexBuffer.buffer.byteSize;
		}

		for (size_t i = 0; i < draw.fetchRangeCount; ++i) {
			const Analyzer::Geometry::FetchRange& fetch = draw.fetchRanges[i];
			const Analyzer::VertexBufferSource* source = FindVertexBuffer(draw,
				fetch.binding);
			if (source == NULL || fetch.byteSize == 0
				|| fetch.gpuAddress < source->gpuAddress)
				return ClearAndFail(image, kInvalidProof);
			uint64_t fetchEnd;
			uint64_t sourceEnd;
			if (!Add(fetch.gpuAddress, fetch.byteSize, fetchEnd)
				|| !Add(source->gpuAddress, source->byteSize, sourceEnd)
				|| fetchEnd > sourceEnd)
				return ClearAndFail(image, kInvalidRange);
			const size_t prefix = (size_t)(fetch.gpuAddress - source->gpuAddress);
			if (prefix > SIZE_MAX - fetch.byteSize)
				return ClearAndFail(image, kOverflow);
			const size_t copyBytes = prefix + fetch.byteSize;
			if (copyBytes > UINT32_MAX
				|| !PlanRange(image, source->gpuAddress, copyBytes, copyBytes,
					4, false, kVertexFetch, ownerGpuAddress,
					destination, destinationCapacity, cursor))
				return ClearAndFail(image, kCapacityExceeded);
			ResourceRange& range = image.resources[image.resourceCount - 1];
			range.sourceBytes = copyBytes;
			range.pointerLocation = source->pointerLocation;
			range.sizeLocation = source->sizeLocation;
			range.sourceSizeValue = (uint32_t)source->byteSize;
		}

		if (plan.sampled.enabled) {
			if (!PlanSyntheticRange(image, plan.sampled.surfaceBlockBytes, 4096,
				false, kSurfaceState, ownerGpuAddress, destination,
				destinationCapacity, cursor)
				|| !PlanSyntheticRange(image, plan.dynamic.bytes, 4096,
				false, kDynamicState, ownerGpuAddress, destination,
				destinationCapacity, cursor))
				return ClearAndFail(image, kCapacityExceeded);
			for (size_t i = 0; i < plan.sampled.payloadCount; ++i) {
				const SampledPayloadPlan& payload = plan.sampled.payloads[i];
				if (!PlanRange(image, payload.sourceGpu, payload.byteSize,
					payload.byteSize, 4096, false, kSampledImage,
					ownerGpuAddress, destination, destinationCapacity, cursor))
					return ClearAndFail(image, kCapacityExceeded);
			}
		} else {
			uint64_t tableBytes64 =
				((uint64_t)target.BindingTableIndex() + 1) * sizeof(uint32_t);
			if (tableBytes64 > SIZE_MAX
				|| !PlanRange(image, target.BindingTableAddress(),
					sizeof(uint32_t), (size_t)tableBytes64, 4096, false,
					kBindingTable, ownerGpuAddress, destination,
					destinationCapacity, cursor)
				|| !PlanRange(image, target.SurfaceStateAddress(),
					SurfacePolicy::kRenderSurfaceStateBytes,
					SurfacePolicy::kRenderSurfaceStateBytes, 64, false,
					kSurfaceState, ownerGpuAddress, destination,
					destinationCapacity, cursor))
				return ClearAndFail(image, kCapacityExceeded);
		}
		if (!plan.sampled.enabled && plan.dynamic.bytes != 0
			&& !PlanSyntheticRange(image, plan.dynamic.bytes, 4096,
				false, kDynamicState, ownerGpuAddress, destination,
				destinationCapacity, cursor))
			return ClearAndFail(image, kCapacityExceeded);
		if (!PlanRange(image, target.RenderFootprint().BaseAddress(),
			(size_t)target.RenderFootprint().MainImageBytes(),
			(size_t)target.RenderFootprint().MainImageBytes(),
			4096, true,
			kRenderTarget, ownerGpuAddress, destination,
			destinationCapacity, cursor))
			return ClearAndFail(image, kCapacityExceeded);
		if (analysis.scratchWrites.count != 0
			&& !PlanRange(image, analysis.scratchWrites.address, sizeof(uint64_t),
				sizeof(uint64_t), 4096, true, kPostSyncScratch, ownerGpuAddress,
				destination, destinationCapacity, cursor))
			return ClearAndFail(image, kCapacityExceeded);
		if (image.resourceCount > kMaxResources
			|| commandBytes > destinationCapacity)
			return ClearAndFail(image, kCapacityExceeded);
		if (!RangesAreDisjoint(image, sourceCommandGpu, commandBytes,
				ownerGpuAddress, destinationCapacity))
			return ClearAndFail(image, kInvalidRange);
		image.imageBytes = plan.imageBytes;
		image.imageMappingBytes = cursor;
		if (!MatchesPlannedOutput(plan, image, ownerGpuAddress, cursor))
			return ClearAndFail(image, kInvalidProof);

		memset(destination, 0, cursor);
		memcpy(destination, sourceCommand, commandBytes);
		uint32_t* command = (uint32_t*)destination;
		const Analyzer::ScratchWrites& scratch = analysis.scratchWrites;
		if (scratch.count != 0) {
			const ResourceRange* sink = FindResource(image, kPostSyncScratch);
			if (sink == NULL || scratch.count > Analyzer::kMaxScratchWrites)
				return ClearAndFail(image, kInvalidProof);
			for (size_t i = 0; i < scratch.count; ++i) {
				const Analyzer::SourceLocation& location = scratch.destinations[i];
				if (location.dwordOffset < 2
					|| location.dwordOffset > commandBytes / sizeof(uint32_t)
					|| !IntelN100Gen12BatchValidator::IsPipeControlScratchWrite(
						command + location.dwordOffset - 2,
						commandBytes / sizeof(uint32_t) - location.dwordOffset + 2,
						scratch.address)
					|| !PatchAbsolute64(command, commandBytes, location,
						scratch.address, sink->ownerGpu))
					return ClearAndFail(image, kInvalidProof);
			}
		}
		for (size_t i = 0; i < image.resourceCount; ++i) {
			ResourceRange& range = image.resources[i];
			if (range.kind == kPostSyncScratch)
				continue;
			if (plan.sampled.enabled && range.kind == kSurfaceState) {
				if (!BuildSampledSurfaceHeap(range, image, target, plan.sampled))
					return ClearAndFail(image, kInvalidProof);
			} else if (range.kind == kDynamicState) {
				if ((plan.sampled.enabled && !BuildSampledDynamicHeap(range, plan.sampled))
					|| !CopyDrawDynamicState(range, plan.dynamic, draw, copyRange, context))
					return ClearAndFail(image, kInvalidProof);
			} else if (!plan.sampled.enabled && range.kind == kBindingTable) {
				memset(range.ownerCpu, 0, range.byteSize);
				memcpy((uint8_t*)range.ownerCpu
					+ target.BindingTableIndex() * sizeof(uint32_t),
					target.BindingTableEntryBytes(), sizeof(uint32_t));
			} else if (!plan.sampled.enabled && range.kind == kSurfaceState) {
				memcpy(range.ownerCpu, target.SurfaceStateBytes(), range.byteSize);
			} else if (!copyRange(context, range.sourceGpu, range.sourceBytes,
					range.ownerCpu)) {
				return ClearAndFail(image, kCopyFailed);
			}
		}
		if (draw.rectangleClear
			&& !ValidateCopiedClearRectangle(image, draw, target))
			return ClearAndFail(image, kInvalidProof);
		if (plan.sampled.rectangleCopy && !ValidateCopiedRectangleCopy(image, draw, target, plan.sampled))
			return ClearAndFail(image, kInvalidProof);
		using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;
		const ResourceRange& fragment = image.resources[plan.fragmentOnly ? 0 : 1];
		ShaderPolicy::Analysis copiedFragmentEffects = {};
		if (plan.sampled.shortLinearCopy
			&& !ValidateShortCopyState(image, draw, plan.dynamic, fragment))
			return ClearAndFail(image, kInvalidProof);
		if (ShaderPolicy::Analyze(fragment.ownerCpu, fragment.byteSize,
				ShaderPolicy::kFragmentStage, copiedFragmentEffects) != ShaderPolicy::Success
			|| (plan.sampled.enabled
				? !SameShaderEffects(copiedFragmentEffects, *fragmentShader.effects)
				: !ExactNoSamplerShader({&copiedFragmentEffects, fragmentShader.gpuAddress,
					fragmentShader.byteSize, true}, ShaderPolicy::kFragmentStage, 0))
			|| copiedFragmentEffects.renderTargetBindingMask
				!= fragmentShader.effects->renderTargetBindingMask
			|| copiedFragmentEffects.renderTargetWriteCount
				!= fragmentShader.effects->renderTargetWriteCount
			|| copiedFragmentEffects.renderTargetWriteCount == 0
			|| copiedFragmentEffects.urbWriteCount != 0
			|| copiedFragmentEffects.urbEotWriteCount != 0)
			return ClearAndFail(image, kInvalidProof);
		if (!plan.fragmentOnly) {
			const ResourceRange& vertex = image.resources[0];
			ShaderPolicy::Analysis copiedVertexEffects = {};
			if (ShaderPolicy::AnalyzeVertex(vertex.ownerCpu, vertex.byteSize,
					copiedVertexEffects) != ShaderPolicy::Success
				|| (plan.sampled.enabled
					? !SameShaderEffects(copiedVertexEffects, *vertexShader.effects)
					: !ExactNoSamplerShader({&copiedVertexEffects, vertexShader.gpuAddress,
						vertexShader.byteSize, true}, ShaderPolicy::kVertexStage, 0))
				|| !ShaderPolicy::FitsVertexUrbEntry(copiedVertexEffects,
					draw.vertexUrbEntryBytes))
				return ClearAndFail(image, kInvalidProof);
		}
		const ResourceRange* surfaceHeap = FindResource(image, kSurfaceState);
		const ResourceRange* table = plan.sampled.enabled
			? surfaceHeap : FindResource(image, kBindingTable);
		const ResourceRange* targetRange = FindResource(image, kRenderTarget);
		if (table == NULL || surfaceHeap == NULL || targetRange == NULL)
			return ClearAndFail(image, kInvalidProof);
		const ResourceRange* surface = surfaceHeap;
		const ResourceRange& renderTarget = *targetRange;
		if (!PatchSba(command, commandBytes, draw.sourceLocations.sbaInstruction,
			sba.values.instruction.address, ownerGpuAddress)
			|| !PatchSba(command, commandBytes, draw.sourceLocations.sbaSurface,
			sba.values.surfaceState.address, table->ownerGpu)
			|| (!plan.fragmentOnly && !PatchRelative32(command, commandBytes,
				draw.sourceLocations.vertexKernelPointer,
				image.resources[0].ownerGpu - ownerGpuAddress,
				vertexShader.gpuAddress - sba.values.instruction.address))
			|| !PatchRelative32(command, commandBytes,
				ActivePixelKernelLocation(draw), fragment.ownerGpu - ownerGpuAddress,
				fragmentShader.gpuAddress - sba.values.instruction.address))
			return ClearAndFail(image, kInvalidProof);
		if ((sba.knownSizeMask & Analyzer::StateBaseAddressState::kInstructionSize) != 0) {
			const uint32_t instructionUnits = InstructionHeapUnits(image);
			if (!PatchStateHeapSize(command, commandBytes,
					draw.sourceLocations.sbaInstructionSize,
					sba.values.instructionSizeUnits, instructionUnits))
				return ClearAndFail(image, kInvalidProof);
		}
		if (plan.dynamic.bytes != 0) {
			const ResourceRange* dynamic = FindResource(image, kDynamicState);
			const uint32_t dynamicUnits = (plan.dynamic.bytes + 4095) / 4096;
			if (dynamic == NULL
				|| !PatchSba(command, commandBytes, draw.sourceLocations.sbaDynamicState,
					sba.values.dynamicState.address, dynamic->ownerGpu)
				|| !PatchStateHeapSize(command, commandBytes,
					draw.sourceLocations.sbaDynamicStateSize,
					sba.values.dynamicStateSizeUnits, dynamicUnits))
				return ClearAndFail(image, kInvalidProof);
			for (size_t i = 0; draw.dynamicState.count != 0
					&& i < DrawDynamicPolicy::kCount; ++i) {
				const Analyzer::DrawDynamicReference& ref =
					draw.dynamicState.references[i];
				if (!ref.location.valid)
					continue;
				const DrawDynamicPolicy::Descriptor spec =
					DrawDynamicPolicy::Describe((DrawDynamicPolicy::Kind)i);
				if (!PatchDword(command, commandBytes, ref.location, ref.encodedPointer,
						plan.dynamic.offsets[i] | spec.flags))
					return ClearAndFail(image, kInvalidProof);
			}
			for (size_t stage = 0; stage < 2; ++stage) {
				const Analyzer::PushConstantReference& push = draw.pushConstants[stage];
				if (!push.valid)
					continue;
				for (size_t slot = 0; slot < Analyzer::PushConstantPolicy::kSlotCount; ++slot) {
					const auto& source = push.packet.ranges[slot];
					if (source.bytes == 0)
						continue;
					Analyzer::SourceLocation addressLocation = push.packetLocation;
					const size_t addressOffset = 3 + 2 * slot;
					if (addressLocation.segmentIndex != 0
						|| addressLocation.dwordOffset > SIZE_MAX - addressOffset)
						return ClearAndFail(image, kInvalidProof);
					addressLocation.dwordOffset += addressOffset;
					const uint64_t destination = dynamic->ownerGpu
						+ plan.dynamic.pushOffsets[stage][slot];
					if (!PatchAbsolute64(command, commandBytes, addressLocation,
							source.address, destination))
						return ClearAndFail(image, kInvalidProof);
				}
			}
		}
		if (plan.sampled.enabled) {
			const Analyzer::SourceLocation& samplerPointerLocation =
				plan.sampled.stage == SampledResolver::kVertexStage
				? draw.sourceLocations.vertexSamplerPointer
				: draw.sourceLocations.pixelSamplerPointer;
			if (!PatchBtpOffset(command, commandBytes,
				draw.sourceLocations.vertexBindingTablePointer,
				plan.sampled.sourceVertexBtp,
				plan.sampled.vertexTableOffset)
				|| !PatchBtpOffset(command, commandBytes,
				draw.sourceLocations.pixelBindingTablePointer,
				plan.sampled.sourcePixelBtp,
				plan.sampled.pixelTableOffset)
				|| !PatchSamplerStatePointer(command, commandBytes,
					samplerPointerLocation,
					plan.sampled.sourceSamplerPointer, 0))
				return ClearAndFail(image, kInvalidProof);
		} else if (!PatchBindingTableOffset(command, commandBytes,
			draw.sourceLocations.pixelBindingTablePointer)) {
			return ClearAndFail(image, kInvalidProof);
		}
		for (size_t i = 0; i < image.resourceCount; ++i) {
			const ResourceRange& range = image.resources[i];
			if (range.kind != kVertexFetch)
				continue;
			if (!PatchAbsolute64(command, commandBytes, range.pointerLocation,
					range.sourceGpu, range.ownerGpu)
				|| !PatchDword(command, commandBytes, range.sizeLocation,
					range.sourceSizeValue,
					(uint32_t)range.byteSize))
				return ClearAndFail(image, kInvalidProof);
		}
		if (draw.indexed) {
			const ResourceRange* index = FindResource(image, kIndexBuffer);
			if (index == NULL
				|| !PatchAbsolute64(command, commandBytes,
					draw.indexBuffer.addressLocation,
					draw.indexBuffer.buffer.gpuAddress, index->ownerGpu)
				|| !PatchDword(command, commandBytes,
					draw.indexBuffer.sizeLocation,
					(uint32_t)draw.indexBuffer.buffer.byteSize,
					(uint32_t)index->byteSize)
				|| !PatchDword(command, commandBytes,
					draw.firstIndexLocation, draw.directDraw.firstIndex, 0))
				return ClearAndFail(image, kInvalidProof);
		}
		if (!plan.sampled.enabled) {
			uint8_t* surfaceBytes = (uint8_t*)surface->ownerCpu;
			WriteDword(surfaceBytes + 8 * sizeof(uint32_t),
				(uint32_t)renderTarget.ownerGpu);
			WriteDword(surfaceBytes + 9 * sizeof(uint32_t),
				(uint32_t)(renderTarget.ownerGpu >> 32));
			const uint64_t surfaceOffset = surface->ownerGpu - table->ownerGpu;
			if (surfaceOffset > UINT32_C(0xffffffc0)
				|| (surfaceOffset & 63) != 0)
				return ClearAndFail(image, kInvalidRange);
			WriteDword((uint8_t*)table->ownerCpu
				+ target.BindingTableIndex() * sizeof(uint32_t),
				(uint32_t)surfaceOffset);
		}

		if (!revalidate(context, image, command, commandBytes))
			return ClearAndFail(image, kRevalidationFailed);
		return kSuccess;
	}

	// Independently checks the relocated sampled state and payload ranges after
	// the caller has re-analyzed the immutable owner command. This deliberately
	// consumes the owner image, not the resolver's client-side staging buffers.
	static bool ValidateDrawInstructionBounds(const OwnerImage& image,
		const Analyzer::Analysis& relocated)
	{
		const Analyzer::StateBaseAddressState& sba = relocated.drawState.stateBaseAddress;
		const uint32_t units = InstructionHeapUnits(image);
		return units != 0 && sba.values.instruction.address == image.gpuBase
			&& sba.values.instruction.modifyEnable
			&& sba.values.instructionSizeModifyEnable
			&& sba.values.instructionSizeUnits == units;
	}

	static bool ValidateDrawDynamicRelocations(const OwnerImage& image,
		const DrawPlan& plan, const Analyzer::Analysis& original,
		const Analyzer::Analysis& relocated)
	{
		if (original.drawState.psBlendKnown != relocated.drawState.psBlendKnown
			|| (original.drawState.psBlendKnown
				&& original.drawState.psBlend != relocated.drawState.psBlend))
			return false;
		const Analyzer::DrawDynamicState& dynamic = relocated.drawState.dynamicState;
		if (dynamic.count != original.drawState.dynamicState.count)
			return false;
		bool hasPushConstants = false;
		for (size_t stage = 0; stage < 2; ++stage) {
			const auto& before = original.drawState.pushConstants[stage];
			const auto& after = relocated.drawState.pushConstants[stage];
			if (before.valid != after.valid)
				return false;
			hasPushConstants = hasPushConstants || before.valid;
		}
		if (dynamic.count == 0 && !hasPushConstants)
			return true;
		const ResourceRange* heap = FindResource(image, kDynamicState);
		const Analyzer::StateBaseAddressState& sba = relocated.drawState.stateBaseAddress;
		if (heap == NULL || heap->ownerCpu == NULL || heap->gpuWrites
			|| heap->byteSize != plan.dynamic.bytes
			|| heap->mappingBytes != 4096 || heap->byteSize > heap->mappingBytes
			|| sba.values.dynamicState.address != heap->ownerGpu
			|| sba.values.dynamicStateSizeUnits != 1
			|| !sba.values.dynamicState.modifyEnable
			|| !sba.values.dynamicStateSizeModifyEnable)
			return false;
		for (size_t i = 0; i < DrawDynamicPolicy::kCount; ++i) {
			const DrawDynamicPolicy::Kind kind = (DrawDynamicPolicy::Kind)i;
			const DrawDynamicPolicy::Descriptor spec = DrawDynamicPolicy::Describe(kind);
			const size_t offset = plan.dynamic.offsets[i];
			const Analyzer::DrawDynamicReference& ref = dynamic.references[i];
			const Analyzer::SourceLocation& originalLocation =
				original.drawState.dynamicState.references[i].location;
			if (!originalLocation.valid) {
				if (ref.location.valid)
					return false;
				continue;
			}
			if (!SameLocation(ref.location, originalLocation)
				|| ref.address != heap->ownerGpu + offset
				|| ref.encodedPointer != (offset | spec.flags)
				|| offset > heap->byteSize || spec.bytes > heap->byteSize - offset
				|| !DrawDynamicPolicy::ValidateForDraw(kind,
					(const uint8_t*)heap->ownerCpu + offset, spec.bytes,
					relocated.drawState.psBlendKnown, relocated.drawState.psBlend))
				return false;
		}
		for (size_t stage = 0; stage < 2; ++stage) {
			const auto& before = original.drawState.pushConstants[stage];
			const auto& after = relocated.drawState.pushConstants[stage];
			if (!before.valid)
				continue;
			if (before.packet.stage != after.packet.stage
				|| !SameLocation(before.packetLocation, after.packetLocation))
				return false;
			for (size_t slot = 0; slot < Analyzer::PushConstantPolicy::kSlotCount; ++slot) {
				const auto& source = before.packet.ranges[slot];
				const auto& copied = after.packet.ranges[slot];
				if (source.bytes != copied.bytes)
					return false;
				if (source.bytes == 0) {
					if (source.address != 0 || copied.address != 0)
						return false;
					continue;
				}
				const size_t offset = plan.dynamic.pushOffsets[stage][slot];
				if (offset > heap->byteSize || source.bytes > heap->byteSize - offset
					|| heap->ownerGpu > UINT64_MAX - offset
					|| copied.address != heap->ownerGpu + offset)
					return false;
			}
		}
		return true;
	}

	static bool ValidateSampledRelocations(const OwnerImage& image,
		const DrawPlan& plan,
		const IntelN100Gen12RenderTargetValidator::Metadata& target,
		const Analyzer::Analysis& analysis)
	{
		const SampledSnapshot& sampled = plan.sampled;
		if (!sampled.enabled || image.cpuBase == NULL || image.gpuBase == 0
			|| image.commandBytes != plan.commandBytes
			|| image.imageBytes != plan.imageBytes
			|| image.imageMappingBytes != plan.imageMappingBytes
			|| image.resourceCount + 1 != plan.spanCount
			|| image.resourceCount > kMaxResources - 1
			|| sampled.pairCount == 0 || sampled.pairCount > kMaxSampledPairs
			|| sampled.payloadCount == 0
			|| sampled.payloadCount > kMaxSampledPayloads
			|| sampled.samplerCount == 0 || sampled.samplerCount > 16
			|| analysis.drawCount != 1
			|| !analysis.drawState.captured
			|| sampled.rectangleCopy != analysis.rectangleCopy.valid
			|| sampled.shortLinearCopy
				!= (target.RenderFootprint().layout == Validator::kShortLinearCopyUintTarget)
			|| (sampled.shortLinearCopy && (!sampled.rectangleCopy || sampled.tiledReadback
				|| analysis.textureUpload || sampled.stage != SampledResolver::kFragmentStage))
			|| (sampled.rectangleCopy
				&& (sampled.tiledReadback || sampled.shortLinearCopy)
					!= (analysis.drawState.renderStages.sbe.outputAttributeCount == 2))
			|| analysis.drawState.singleDirectDraw == sampled.rectangleCopy
			|| analysis.drawState.fetchRangeCount == 0)
			return false;

		const ResourceRange* surfaceHeap = FindResource(image, kSurfaceState);
		const ResourceRange* dynamicHeap = FindResource(image, kDynamicState);
		const ResourceRange* renderTarget = FindResource(image, kRenderTarget);
		const ResourceRange* vertex = FindResource(image, kVertexShader);
		const ResourceRange* fragment = FindResource(image, kFragmentShader);
		if (surfaceHeap == NULL || dynamicHeap == NULL || renderTarget == NULL
			|| fragment == NULL || surfaceHeap->ownerCpu == NULL
			|| (sampled.rectangleCopy ? vertex != NULL : vertex == NULL || vertex->ownerCpu == NULL)
			|| dynamicHeap->ownerCpu == NULL || renderTarget->ownerCpu == NULL
			|| fragment->ownerCpu == NULL
			|| surfaceHeap->gpuWrites || dynamicHeap->gpuWrites
			|| !renderTarget->gpuWrites
			|| surfaceHeap->byteSize != sampled.surfaceBlockBytes
			|| dynamicHeap->byteSize != plan.dynamic.bytes
			|| surfaceHeap->mappingBytes < surfaceHeap->byteSize
			|| dynamicHeap->mappingBytes < dynamicHeap->byteSize
			|| renderTarget->sourceGpu != target.RenderFootprint().BaseAddress()
			|| renderTarget->sourceBytes != target.Target().requestedBytes
			|| renderTarget->byteSize != target.RenderFootprint().MainImageBytes()
			|| renderTarget->byteSize == 0
			|| (!sampled.rectangleCopy && vertex->sourceGpu != plan.vertexKernel)
			|| fragment->sourceGpu != plan.fragmentKernel)
			return false;

		size_t surfaceCount = 0;
		size_t dynamicCount = 0;
		size_t targetCount = 0;
		size_t sampledImageCount = 0;
		for (size_t i = 0; i < image.resourceCount; ++i) {
			const ResourceRange& range = image.resources[i];
			if (range.byteSize == 0 || range.mappingBytes < range.byteSize
				|| range.ownerCpu == NULL
				|| (range.gpuWrites && range.kind != kRenderTarget
					&& range.kind != kPostSyncScratch))
				return false;
			// Only the isolated owner mapping may pad a trailing partial
			// page. The packed four-row mapping still fits exactly.
			size_t mappedBytes;
			if (sampled.shortLinearCopy
				&& (range.kind == kRenderTarget || range.kind == kSampledImage)
				&& (range.sourceBytes != target.RenderFootprint().MainImageBytes()
					|| range.byteSize != target.RenderFootprint().MainImageBytes()
					|| !Align(range.byteSize, CopyLayoutPolicy::kPageBytes, mappedBytes)
					|| range.mappingBytes != mappedBytes
					|| range.ownerGpu % CopyLayoutPolicy::kPageBytes != 0))
				return false;
			if (range.kind == kSurfaceState)
				++surfaceCount;
			else if (range.kind == kDynamicState)
				++dynamicCount;
			else if (range.kind == kRenderTarget)
				++targetCount;
			else if (range.kind == kSampledImage) {
				++sampledImageCount;
				if (range.gpuWrites)
					return false;
			}
			for (size_t j = 0; j < i; ++j) {
				const ResourceRange& previous = image.resources[j];
				if (RangesOverlap(range.ownerGpu, range.mappingBytes,
						previous.ownerGpu, previous.mappingBytes))
					return false;
			}
		}
		if (surfaceCount != 1 || dynamicCount != 1 || targetCount != 1
			|| sampledImageCount != sampled.payloadCount)
			return false;

		const Analyzer::DrawStateSnapshot& draw = analysis.drawState;
		const Analyzer::StateBaseAddressState& sba = draw.stateBaseAddress;
		const uint32_t requiredBases =
			Analyzer::StateBaseAddressState::kInstructionBase
			| Analyzer::StateBaseAddressState::kSurfaceStateBase
			| Analyzer::StateBaseAddressState::kDynamicStateBase;
		const uint32_t requiredSizes =
			Analyzer::StateBaseAddressState::kDynamicStateSize;
		const uint32_t expectedDynamicUnits = (uint32_t)
			((plan.dynamic.bytes + 4095) / 4096);
		const Analyzer::RenderStageState::State& stages = draw.renderStages;
		if ((sba.knownBaseMask & requiredBases) != requiredBases
			|| (sba.knownSizeMask & requiredSizes) != requiredSizes
			|| sba.values.instruction.address != image.gpuBase
			|| sba.values.surfaceState.address != surfaceHeap->ownerGpu
			|| sba.values.dynamicState.address != dynamicHeap->ownerGpu
			|| !sba.values.dynamicState.modifyEnable
			|| !sba.values.dynamicStateSizeModifyEnable
			|| sba.values.dynamicStateSizeUnits != expectedDynamicUnits
			|| !stages.vertex.stateKnown || stages.vertex.enabled == sampled.rectangleCopy
			|| !stages.vertex.bindingTablePointerKnown
			|| !stages.pixel.stateKnown || !stages.pixel.active
			|| !stages.pixel.bindingTablePointerKnown
			|| stages.vertex.bindingTablePointerOffset
				!= sampled.vertexTableOffset
			|| stages.pixel.bindingTablePointerOffset
				!= sampled.pixelTableOffset)
			return false;
		if (EnabledPixelVariants(stages.pixel) != 1
			|| (!sampled.rectangleCopy
				&& !sba.MatchesInstructionAddress(stages.vertex.kernelStartPointer,
					vertex->ownerGpu))
			|| !sba.MatchesInstructionAddress(ActivePixelKernelOffset(stages.pixel),
				fragment->ownerGpu))
			return false;
		if (sampled.stage == SampledResolver::kVertexStage) {
			if (!stages.vertex.samplerPointerKnown
				|| stages.vertex.samplerStatePointerOffset != 0)
				return false;
		} else if (sampled.stage == SampledResolver::kFragmentStage) {
			if (!stages.pixel.samplerPointerKnown
				|| stages.pixel.samplerStatePointerOffset != 0)
				return false;
		} else {
			return false;
		}

		using ShaderPolicy = SampledResolver::ShaderPolicy;
		ShaderPolicy::Analysis vertexEffects = {};
		ShaderPolicy::Analysis fragmentEffects = {};
		if (sampled.shortLinearCopy
			&& (!ValidateShortCopyState(image, draw, plan.dynamic, *fragment)
				|| !ValidateCopiedRectangleCopy(image, draw, target, sampled, true)))
			return false;
		if ((!sampled.rectangleCopy
				&& ShaderPolicy::AnalyzeVertex(vertex->ownerCpu, vertex->byteSize,
					vertexEffects) != ShaderPolicy::Success)
			|| ShaderPolicy::Analyze(fragment->ownerCpu, fragment->byteSize,
				ShaderPolicy::kFragmentStage, fragmentEffects)
			!= ShaderPolicy::Success
			|| (sampled.rectangleCopy && (!fragmentEffects.usesSamplerLoadLz
				|| fragmentEffects.samplerSendCount != 1))
			|| vertexEffects.renderTargetWriteCount != 0
			|| vertexEffects.renderTargetBindingMask != 0
			|| fragmentEffects.renderTargetWriteCount != 1
			|| fragmentEffects.renderTargetBindingMask
				!= (UINT32_C(1) << target.BindingTableIndex()))
			return false;
		const ShaderPolicy::Analysis& sampledEffects =
			sampled.stage == SampledResolver::kVertexStage
				? vertexEffects : fragmentEffects;
		const ShaderPolicy::Analysis& otherEffects =
			sampled.stage == SampledResolver::kVertexStage
				? fragmentEffects : vertexEffects;
		if (sampledEffects.uniquePairCount != sampled.pairCount
			|| otherEffects.samplerSendCount != 0
			|| otherEffects.uniquePairCount != 0
			|| otherEffects.samplerIndexMask != 0)
			return false;
		for (size_t bti = 0;
			bti < ShaderPolicy::kTypedSurfaceTableEntryCount; ++bti) {
			uint16_t expectedMask = 0;
			for (size_t i = 0; i < sampled.pairCount; ++i) {
				if (sampled.pairs[i].bindingTableIndex == bti)
					expectedMask |= uint16_t(1)
						<< sampled.pairs[i].samplerIndex;
			}
			if (sampledEffects.samplerIndexMaskByBindingTable[bti]
				!= expectedMask
				|| otherEffects.samplerIndexMaskByBindingTable[bti] != 0)
				return false;
		}

		const size_t tableOffset = sampled.stage == SampledResolver::kVertexStage
			? sampled.vertexTableOffset : sampled.pixelTableOffset;
		const uint8_t* heap = (const uint8_t*)surfaceHeap->ownerCpu;
		size_t descriptorOffset = sampled.targetSurfaceBlockOffset;
		for (size_t i = 0; i < sampled.payloadCount; ++i) {
			if (sampled.payloads[i].surfaceBlockOffset < descriptorOffset)
				descriptorOffset = sampled.payloads[i].surfaceBlockOffset;
		}
		for (size_t i = 0; i < sampled.payloadCount; ++i) {
			const SampledPayloadPlan& payload = sampled.payloads[i];
			const ResourceRange* imageRange = FindSampledImageRange(image,
				payload.sourceGpu);
			if (imageRange == NULL || imageRange->gpuWrites
				|| imageRange->byteSize != payload.byteSize
				|| (!sampled.rectangleCopy && payload.byteSize != payload.footprint.mainImageBytes)
				|| (payload.surfaceBlockOffset & 63) != 0
				|| payload.surfaceBlockOffset > surfaceHeap->byteSize
				|| SampledSurfacePolicy::kRenderSurfaceStateBytes
					> surfaceHeap->byteSize - payload.surfaceBlockOffset
				|| RangesOverlap(payload.surfaceBlockOffset,
					SampledSurfacePolicy::kRenderSurfaceStateBytes,
					sampled.targetSurfaceBlockOffset,
					SurfacePolicy::kRenderSurfaceStateBytes))
				return false;
			for (size_t j = 0; j < i; ++j) {
				if (RangesOverlap(payload.surfaceBlockOffset,
						SampledSurfacePolicy::kRenderSurfaceStateBytes,
						sampled.payloads[j].surfaceBlockOffset,
						SampledSurfacePolicy::kRenderSurfaceStateBytes))
					return false;
			}
			uint64_t bindingOffset = (uint64_t)tableOffset
				+ (uint64_t)payload.bindingTableIndex * sizeof(uint32_t);
			if (bindingOffset > descriptorOffset
				|| sizeof(uint32_t) > descriptorOffset - bindingOffset
				|| ReadByteDword(heap + bindingOffset)
				!= payload.surfaceBlockOffset)
				return false;
			uint8_t expected[SampledSurfacePolicy::kRenderSurfaceStateBytes];
			memcpy(expected, payload.surfaceBytes, sizeof(expected));
			WriteDword(expected + 8 * sizeof(uint32_t),
				(uint32_t)imageRange->ownerGpu);
			WriteDword(expected + 9 * sizeof(uint32_t),
				(uint32_t)(imageRange->ownerGpu >> 32));
			const uint8_t* actual = heap + payload.surfaceBlockOffset;
			if (memcmp(actual, expected, sizeof(expected)) != 0)
				return false;
			if (sampled.rectangleCopy) {
				CopyLayoutPolicy::SurfaceRead decoded = {};
				if (!DecodeRectangleCopySource(actual, sampled, decoded)
					|| decoded.baseAddress != imageRange->ownerGpu
					|| decoded.requiredBytes != imageRange->byteSize)
					return false;
			} else {
				SampledSurfacePolicy::SurfaceState surface = {};
				SampledSurfacePolicy::SurfaceFootprint footprint = {};
				if (!SampledSurfacePolicy::Decode(actual, sizeof(expected), surface)
					|| !SampledSurfacePolicy::ComputeFootprint(surface, footprint)
					|| surface.baseAddress != imageRange->ownerGpu
					|| footprint.mainImageBytes != imageRange->byteSize
					|| !SampledSurfacePolicy::FitsAllocation(surface,
						imageRange->ownerGpu, imageRange->byteSize))
					return false;
			}
		}

		uint8_t expectedTarget[SurfacePolicy::kRenderSurfaceStateBytes];
		if (sampled.targetSurfaceBlockOffset > surfaceHeap->byteSize
			|| sizeof(expectedTarget) > surfaceHeap->byteSize
				- sampled.targetSurfaceBlockOffset)
			return false;
		memcpy(expectedTarget, target.SurfaceStateBytes(),
			sizeof(expectedTarget));
		WriteDword(expectedTarget + 8 * sizeof(uint32_t),
			(uint32_t)renderTarget->ownerGpu);
		WriteDword(expectedTarget + 9 * sizeof(uint32_t),
			(uint32_t)(renderTarget->ownerGpu >> 32));
		const uint8_t* relocatedTarget = heap
			+ sampled.targetSurfaceBlockOffset;
		if (memcmp(relocatedTarget, expectedTarget, sizeof(expectedTarget)) != 0
			|| !IntelN100Gen12RenderTargetValidator::ValidateRelocatedTargetDescriptor(
				target, relocatedTarget, sizeof(expectedTarget),
				renderTarget->ownerGpu, renderTarget->byteSize))
			return false;
		const uint64_t targetEntryOffset = (uint64_t)sampled.pixelTableOffset
			+ (uint64_t)target.BindingTableIndex() * sizeof(uint32_t);
		if (targetEntryOffset > descriptorOffset
			|| sizeof(uint32_t) > descriptorOffset - targetEntryOffset
			|| ReadByteDword(heap + targetEntryOffset)
			!= sampled.targetSurfaceBlockOffset)
			return false;

		const uint8_t* dynamic = (const uint8_t*)dynamicHeap->ownerCpu;
		const size_t borderBase = 16 * SamplerPolicy::kSamplerStateBytes;
		size_t validSamplerCount = 0;
		for (size_t samplerIndex = 0; samplerIndex < 16; ++samplerIndex) {
			const SampledSamplerPlan& sampler = sampled.samplers[samplerIndex];
			const size_t samplerOffset = samplerIndex
				* SamplerPolicy::kSamplerStateBytes;
			const size_t borderOffset = borderBase + samplerIndex
				* SamplerPolicy::kBorderColorAlignment;
			if (!sampler.valid) {
				for (size_t j = 0; j < SamplerPolicy::kSamplerStateBytes; ++j) {
					if (dynamic[samplerOffset + j] != 0)
						return false;
				}
				for (size_t j = 0; j < SamplerPolicy::kBorderColorAlignment; ++j) {
					if (dynamic[borderOffset + j] != 0)
						return false;
				}
				continue;
			}
			++validSamplerCount;
			if (samplerOffset > dynamicHeap->byteSize
				|| SamplerPolicy::kSamplerStateBytes
					> dynamicHeap->byteSize - samplerOffset
				|| borderOffset > dynamicHeap->byteSize
				|| SamplerPolicy::kBorderColorAlignment
					> dynamicHeap->byteSize - borderOffset
				|| (borderOffset & (SamplerPolicy::kBorderColorAlignment - 1)) != 0)
				return false;
			uint8_t expectedSampler[SamplerPolicy::kSamplerStateBytes];
			memcpy(expectedSampler, sampler.samplerBytes,
				sizeof(expectedSampler));
			WriteDword(expectedSampler + 8,
				(ReadByteDword(expectedSampler + 8) & 63)
					| (uint32_t)borderOffset);
			SamplerPolicy::SamplerState decodedSampler = {};
			const bool samplerValid = sampled.rectangleCopy
				? CopyLayoutPolicy::ValidateLoadLzSampler(dynamic + samplerOffset,
					SamplerPolicy::kSamplerStateBytes, expectedDynamicUnits * 4096,
					decodedSampler.borderColorOffset)
				: SamplerPolicy::Decode(dynamic + samplerOffset, SamplerPolicy::kSamplerStateBytes,
					expectedDynamicUnits * 4096, decodedSampler);
			if (memcmp(dynamic + samplerOffset, expectedSampler, sizeof(expectedSampler)) != 0
				|| !samplerValid
				|| decodedSampler.borderColorOffset != borderOffset
				|| memcmp(dynamic + borderOffset, sampler.borderBytes,
					SamplerPolicy::kBorderColorStateBytes) != 0)
				return false;
			for (size_t j = SamplerPolicy::kBorderColorStateBytes;
				j < SamplerPolicy::kBorderColorAlignment; ++j) {
				if (dynamic[borderOffset + j] != 0)
					return false;
			}
		}
		return validSamplerCount == sampled.samplerCount;
	}

	static Result Build(const uint32_t* command, size_t commandBytes,
		uint64_t sourceCommandGpuAddress,
		const Resource* resources, size_t resourceCount,
		const Analyzer::SourceLocation& instructionBaseLocation,
		uint64_t ownerGpuAddress, void* destination, size_t destinationCapacity,
		CopyRange copyRange, Revalidate revalidate, void* context,
		Output& output)
	{
		output = {};
		if (command == NULL || destination == NULL || copyRange == NULL
			|| revalidate == NULL || resources == NULL || resourceCount == 0
			|| resourceCount > kMaxResources)
			return kInvalidArgument;
		if (commandBytes == 0 || commandBytes > kMaxCommandBytes
			|| (commandBytes & 3) != 0
			|| ((uintptr_t)command & 3) != 0
			|| ((uintptr_t)destination & 3) != 0
			|| (uintptr_t)command > UINTPTR_MAX - commandBytes)
			return kInvalidCommand;
		const uintptr_t commandBegin = (uintptr_t)command;
		const uintptr_t commandEnd = commandBegin + commandBytes;
		const uintptr_t destinationBegin = (uintptr_t)destination;
		if (destinationCapacity > UINTPTR_MAX - destinationBegin)
			return kInvalidCommand;
		const uintptr_t destinationEnd = destinationBegin + destinationCapacity;
		if (commandBegin < destinationEnd && destinationBegin < commandEnd)
			return kInvalidCommand;
		if (commandBytes > destinationCapacity)
			return kCapacityExceeded;
		if (!ValidLocation(instructionBaseLocation, commandBytes, 2))
			return kUnsupportedLocation;

		uint64_t ownerEnd;
		if (!Add(ownerGpuAddress, destinationCapacity, ownerEnd)
			|| ownerGpuAddress == 0 || ownerEnd > kGpuAddressLimitExclusive)
			return kOverflow;
		if (!ValidGpuRange(sourceCommandGpuAddress, commandBytes)
			|| RangesOverlap(ownerGpuAddress, destinationCapacity,
				sourceCommandGpuAddress, commandBytes))
			return kInvalidRange;
		for (size_t i = 0; i < resourceCount; ++i) {
			const Resource& resource = resources[i];
			if (resource.byteSize == 0
				|| !ValidGpuRange(resource.sourceAddress, resource.byteSize))
				return kInvalidRange;
			if (RangesOverlap(ownerGpuAddress, destinationCapacity,
					resource.sourceAddress, resource.byteSize))
				return kInvalidRange;
			for (size_t previous = 0; previous < i; ++previous) {
				if (RangesOverlap(resource.sourceAddress, resource.byteSize,
						resources[previous].sourceAddress,
						resources[previous].byteSize))
					return kInvalidRange;
			}
		}
		if (commandBytes > destinationCapacity)
			return kCapacityExceeded;
		memcpy(destination, command, commandBytes);
		uint8_t* bytes = (uint8_t*)destination;
		uint32_t* rewritten = (uint32_t*)destination;
		uint64_t instructionBase = ReadSbaAddress(rewritten,
			instructionBaseLocation.dwordOffset);
		if (instructionBase == 0 || instructionBase >= kGpuAddressLimitExclusive)
			return kInvalidProof;
		if ((ownerGpuAddress & UINT64_C(0xfff)) != 0)
			return kInvalidRange;

		// Relocate the instruction heap base to the beginning of this owner image.
		WriteSbaAddress(rewritten, instructionBaseLocation.dwordOffset,
			ownerGpuAddress);
		size_t cursor = commandBytes;
		for (size_t i = 0; i < resourceCount; ++i) {
			const Resource& resource = resources[i];
			const size_t pointerWords = resource.encoding == kAbsolute64 ? 2 : 1;
			if (!ValidLocation(resource.pointerLocation, commandBytes,
					pointerWords)
				|| (resource.encoding != kAbsolute64
					&& resource.encoding != kRelative32)
				|| resource.byteSize == 0 || resource.alignment == 0
				|| (resource.alignment & (resource.alignment - 1)) != 0
				|| resource.sourceAddress >= kGpuAddressLimitExclusive
				|| resource.byteSize > kGpuAddressLimitExclusive
					- resource.sourceAddress)
				return kInvalidRange;
			if (SameLocation(resource.pointerLocation,
					instructionBaseLocation))
				return kInvalidProof;
			for (size_t previous = 0; previous < i; ++previous) {
				if (SameLocation(resource.pointerLocation,
						resources[previous].pointerLocation))
					return kInvalidProof;
			}

			uint64_t sourcePointer = resource.encoding == kAbsolute64
				? Read64(rewritten, resource.pointerLocation.dwordOffset)
				: rewritten[resource.pointerLocation.dwordOffset];
			uint64_t expectedPointer = resource.sourceAddress;
			if (resource.encoding == kRelative32) {
				if (resource.sourcePointerBase != instructionBase
					|| resource.sourceAddress < instructionBase)
					return kInvalidProof;
				expectedPointer = resource.sourceAddress - instructionBase;
			}
			if (sourcePointer != expectedPointer)
				return kInvalidProof;

			if (!Align(cursor, resource.alignment, cursor)
				|| cursor > destinationCapacity
				|| resource.byteSize > destinationCapacity - cursor)
				return kCapacityExceeded;
			uint64_t destinationAddress;
			if (!Add(ownerGpuAddress, cursor, destinationAddress)
				|| destinationAddress >= kGpuAddressLimitExclusive
				|| resource.byteSize > kGpuAddressLimitExclusive
					- destinationAddress)
				return kOverflow;
			if (!copyRange(context, resource.sourceAddress, resource.byteSize,
					bytes + cursor))
				return kCopyFailed;

			if (resource.encoding == kAbsolute64) {
				Write64(rewritten, resource.pointerLocation.dwordOffset,
					destinationAddress);
			} else {
				if (destinationAddress < ownerGpuAddress
					|| destinationAddress - ownerGpuAddress > UINT32_MAX)
					return kOverflow;
				rewritten[resource.pointerLocation.dwordOffset] =
					(uint32_t)(destinationAddress - ownerGpuAddress);
			}
			cursor += resource.byteSize;
		}

		if (!revalidate(context, rewritten, commandBytes / sizeof(uint32_t)))
			return kRevalidationFailed;
		output.commandBytes = commandBytes;
		output.imageBytes = cursor;
		output.resourceCount = resourceCount;
		return kSuccess;
	}

private:
	static uint32_t ReadByteDword(const uint8_t* bytes)
	{
		return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8)
			| ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
	}

	static bool ValidSampleOwner(const SampledResolver::OwnerRange& owner,
		uint64_t address, size_t bytes)
	{
		return owner.handle != 0 && owner.clientOwned
			&& owner.requestedAddress == address && owner.requestedBytes == bytes
			&& owner.allocationBase < kGpuAddressLimitExclusive
			&& owner.allocationBytes != 0
			&& owner.allocationBytes
				<= kGpuAddressLimitExclusive - owner.allocationBase
			&& owner.allocationBase <= address
			&& owner.offset == address - owner.allocationBase
			&& owner.offset <= owner.allocationBytes
			&& bytes <= owner.allocationBytes - owner.offset
			&& address < kGpuAddressLimitExclusive
			&& (uint64_t)bytes <= kGpuAddressLimitExclusive - address;
	}

	template<typename OtherOwner>
	static bool SameSampleOwner(const SampledResolver::OwnerRange& left,
		const OtherOwner& right)
	{
		return left.handle == right.handle
			&& left.clientOwned == right.clientOwned
			&& left.allocationBase == right.allocationBase
			&& left.allocationBytes == right.allocationBytes;
	}

	static bool SampleOwnerContains(
		const SampledResolver::OwnerRange& owner, uint64_t address,
		size_t bytes)
	{
		return bytes != 0 && address >= owner.allocationBase
			&& address - owner.allocationBase <= owner.allocationBytes
			&& (uint64_t)bytes <= owner.allocationBytes
				- (address - owner.allocationBase);
	}

	// In the qualified GFX120 ANV layout, the bindless pool starts 2 GiB
	// above the table allocation. Each command buffer can select a block
	// inside that table allocation as its active surface-state base.
	static bool MatchesSeparateBindlessHeap(const SampledResolver::StageInput& input,
		const Analyzer::StateBaseAddressState& sba,
		const SampledResolver::OwnerRange& table, const SampledResolver::OwnerRange& surface)
	{
		const size_t slotBytes = SampledSurfacePolicy::kRenderSurfaceStateBytes;
		const uint64_t heapBase = sba.values.bindlessSurface.address;
		const SampledResolver::OwnerRange& heap = input.bindlessHeapOwner;
		uint64_t expectedBase;
		if ((sba.knownBaseMask & Analyzer::StateBaseAddressState::kBindlessSurfaceBase) == 0
			|| !sba.bindlessSurfaceSizeKnown
			|| !Add(table.allocationBase, UINT64_C(0x80000000), expectedBase)
			|| heapBase != expectedBase || heap.allocationBase != heapBase
			|| !ValidSampleOwner(heap, heapBase, slotBytes)
			|| !SameSampleOwner(heap, surface) || table.handle == heap.handle
			|| !SampleOwnerContains(table, input.surfaceStateBase, 1)
			|| RangesOverlap(table.allocationBase, table.allocationBytes,
				heap.allocationBase, heap.allocationBytes))
			return false;
		// GFX120 encodes the last 64-byte slot index. The complete sampled
		// record has independently passed the live allocation interval check.
		return surface.requestedBytes == slotBytes && surface.offset % slotBytes == 0
			&& surface.offset / slotBytes <= sba.values.bindlessSurfaceSizeRaw;
	}

	static bool LayoutDrawDynamicState(const Analyzer::DrawStateSnapshot& draw,
		bool fragmentOnly, size_t sampledBytes, DrawDynamicLayout& layout)
	{
		layout = {};
		const Analyzer::StateBaseAddressState& sba = draw.stateBaseAddress;
		size_t cursor = sampledBytes;
		if (draw.dynamicState.count != 0) {
			const size_t requiredCount = fragmentOnly ? 3 : DrawDynamicPolicy::kCount;
			if (draw.dynamicState.count != requiredCount
				|| (sba.knownBaseMask & Analyzer::StateBaseAddressState::kDynamicStateBase) == 0
				|| (sba.knownSizeMask & Analyzer::StateBaseAddressState::kDynamicStateSize) == 0
				|| !draw.sourceLocations.sbaDynamicState.valid
				|| !draw.sourceLocations.sbaDynamicStateSize.valid)
				return false;
			const uint64_t base = sba.values.dynamicState.address;
			const uint64_t capacity = uint64_t(sba.values.dynamicStateSizeUnits) * 4096;
			for (size_t i = 0; i < DrawDynamicPolicy::kCount; ++i) {
				const Analyzer::DrawDynamicReference& ref = draw.dynamicState.references[i];
				if (fragmentOnly && !ref.location.valid)
					continue;
				const DrawDynamicPolicy::Descriptor spec =
					DrawDynamicPolicy::Describe((DrawDynamicPolicy::Kind)i);
				const uint32_t mask = spec.alignment - 1;
				const uint64_t offset = ref.encodedPointer & ~mask;
				if (!ref.location.valid || ref.location.segmentIndex != 0
					|| (ref.encodedPointer & mask) != spec.flags
					|| offset > capacity || spec.bytes > capacity - offset
					|| base > UINT64_MAX - offset || ref.address != base + offset
					|| !ValidGpuRange(ref.address, spec.bytes)
					|| !Align(cursor, spec.alignment, cursor)
					|| cursor > 4096 || spec.bytes > 4096 - cursor)
					return false;
				layout.offsets[i] = (uint32_t)cursor;
				cursor += spec.bytes;
			}
		}
		const uint64_t base = sba.values.dynamicState.address;
		const uint64_t capacity = uint64_t(sba.values.dynamicStateSizeUnits) * 4096;
		for (size_t stage = 0; stage < 2; ++stage) {
			const Analyzer::PushConstantReference& push = draw.pushConstants[stage];
			if (!push.valid)
				continue;
			if ((sba.knownBaseMask & Analyzer::StateBaseAddressState::kDynamicStateBase) == 0
				|| (sba.knownSizeMask & Analyzer::StateBaseAddressState::kDynamicStateSize) == 0
				|| !draw.sourceLocations.sbaDynamicState.valid
				|| !draw.sourceLocations.sbaDynamicStateSize.valid
				|| push.packet.stage != (stage == 0 ? Analyzer::PushConstantPolicy::Vertex
					: Analyzer::PushConstantPolicy::Pixel)
				|| !push.packetLocation.valid || push.packetLocation.segmentIndex != 0)
				return false;
			size_t totalUnits = 0;
			for (size_t slot = 0; slot < Analyzer::PushConstantPolicy::kSlotCount; ++slot) {
				const auto& source = push.packet.ranges[slot];
				if (source.bytes == 0) {
					if (source.address != 0)
						return false;
					continue;
				}
				const bool insideDynamic = source.address >= base
					&& source.address - base <= capacity
					&& source.bytes <= capacity - (source.address - base);
				if ((source.bytes % Analyzer::PushConstantPolicy::kBytes) != 0
					|| source.bytes / Analyzer::PushConstantPolicy::kBytes
						> Analyzer::PushConstantPolicy::kStageLimitUnits - totalUnits
					|| (push.packet.externalHandles[slot] == 0 && !insideDynamic)
					|| (push.packet.externalHandles[slot] != 0 && insideDynamic))
					return false;
				totalUnits += source.bytes / Analyzer::PushConstantPolicy::kBytes;
				bool shared = false;
				for (size_t previousStage = 0; previousStage <= stage && !shared;
					++previousStage) {
					if (previousStage == stage && slot == 0)
						break;
					const auto& previousPush = draw.pushConstants[previousStage];
					if (!previousPush.valid)
						continue;
					const size_t previousLimit = previousStage == stage
						? slot : Analyzer::PushConstantPolicy::kSlotCount;
					for (size_t previousSlot = 0; previousSlot < previousLimit;
						++previousSlot) {
						const auto& previous = previousPush.packet.ranges[previousSlot];
						if (previous.bytes == 0)
							continue;
						if (source.address == previous.address
							&& source.bytes == previous.bytes) {
							layout.pushOffsets[stage][slot] =
								layout.pushOffsets[previousStage][previousSlot];
							shared = true;
							break;
						}
						if (RangesOverlap(source.address, source.bytes,
								previous.address, previous.bytes))
							return false;
					}
				}
				if (shared)
					continue;
				if (!Align(cursor, 32, cursor) || cursor > 4096
					|| source.bytes > 4096 - cursor)
					return false;
				layout.pushOffsets[stage][slot] = (uint32_t)cursor;
				cursor += source.bytes;
			}
			if (totalUnits == 0)
				return false;
		}
		layout.bytes = cursor;
		return true;
	}

	static bool DynamicSourcesDisjoint(const Analyzer::DrawStateSnapshot& draw,
		const IntelN100Gen12RenderTargetValidator::Metadata& target,
		const SampledResourceView& sampled, const DrawPlan& plan)
	{
		for (size_t i = 0; i < DrawDynamicPolicy::kCount; ++i) {
			if (!draw.dynamicState.references[i].location.valid)
				continue;
			const uint64_t source = draw.dynamicState.references[i].address;
			const size_t bytes = DrawDynamicPolicy::Describe((DrawDynamicPolicy::Kind)i).bytes;
			if (RangesOverlap(source, bytes, target.EntryOwner().requestedAddress,
					target.EntryOwner().requestedBytes)
				|| RangesOverlap(source, bytes, target.SurfaceOwner().requestedAddress,
					target.SurfaceOwner().requestedBytes))
				return false;
			for (size_t j = 0; j < i; ++j) {
				if (draw.dynamicState.references[j].location.valid
					&& RangesOverlap(source, bytes, draw.dynamicState.references[j].address,
						DrawDynamicPolicy::Describe((DrawDynamicPolicy::Kind)j).bytes))
					return false;
			}
			for (size_t j = 0; j < plan.spanCount; ++j) {
				const PlannedSpan& span = plan.spans[j];
				if (span.sourceBytes != 0
					&& RangesOverlap(source, bytes, span.sourceGpu, span.sourceBytes))
					return false;
			}
			if (sampled.output != NULL) {
				for (size_t j = 0; j < sampled.output->recordCount; ++j) {
					const SampledResolver::RangeRecord& record = sampled.output->records[j];
					if (RangesOverlap(source, bytes, record.address, record.byteCount))
						return false;
				}
			}
		}
		for (size_t stage = 0; stage < 2; ++stage) {
			const auto& push = draw.pushConstants[stage];
			if (!push.valid)
				continue;
			for (size_t slot = 0; slot < Analyzer::PushConstantPolicy::kSlotCount; ++slot) {
				const auto& source = push.packet.ranges[slot];
				if (source.bytes == 0)
					continue;
				if (RangesOverlap(source.address, source.bytes,
						target.EntryOwner().requestedAddress,
						target.EntryOwner().requestedBytes)
					|| RangesOverlap(source.address, source.bytes,
						target.SurfaceOwner().requestedAddress,
						target.SurfaceOwner().requestedBytes))
					return false;
				for (size_t i = 0; i < DrawDynamicPolicy::kCount; ++i) {
					if (draw.dynamicState.references[i].location.valid
						&& RangesOverlap(source.address, source.bytes,
							draw.dynamicState.references[i].address,
							DrawDynamicPolicy::Describe((DrawDynamicPolicy::Kind)i).bytes))
						return false;
				}
				for (size_t j = 0; j < plan.spanCount; ++j) {
					const PlannedSpan& span = plan.spans[j];
					if (span.sourceBytes != 0
						&& RangesOverlap(source.address, source.bytes,
							span.sourceGpu, span.sourceBytes))
						return false;
				}
				if (sampled.output != NULL) {
					for (size_t j = 0; j < sampled.output->recordCount; ++j) {
						const SampledResolver::RangeRecord& record = sampled.output->records[j];
						if (RangesOverlap(source.address, source.bytes,
							record.address, record.byteCount))
							return false;
					}
				}
			for (size_t otherStage = 0; otherStage <= stage; ++otherStage) {
				if (!draw.pushConstants[otherStage].valid)
					continue;
				const size_t limit = otherStage == stage ? slot : Analyzer::PushConstantPolicy::kSlotCount;
				for (size_t otherSlot = 0; otherSlot < limit; ++otherSlot) {
					const auto& previous = draw.pushConstants[otherStage].packet.ranges[otherSlot];
					if (previous.bytes != 0 && RangesOverlap(source.address,
						source.bytes, previous.address, previous.bytes)
						&& (source.address != previous.address || source.bytes != previous.bytes))
						return false;
				}
			}
			}
		}
		return true;
	}

	static bool CopyDrawDynamicState(const ResourceRange& range,
		const DrawDynamicLayout& layout, const Analyzer::DrawStateSnapshot& draw,
		CopyDrawRange copy, void* context)
	{
		bool hasPushConstants = false;
		for (size_t stage = 0; stage < 2; ++stage)
			hasPushConstants = hasPushConstants || draw.pushConstants[stage].valid;
		if (draw.dynamicState.count == 0 && !hasPushConstants)
			return true;
		if (range.ownerCpu == NULL || range.byteSize != layout.bytes || range.gpuWrites)
			return false;
		for (size_t i = 0; i < DrawDynamicPolicy::kCount; ++i) {
			if (!draw.dynamicState.references[i].location.valid)
				continue;
			const DrawDynamicPolicy::Kind kind = (DrawDynamicPolicy::Kind)i;
			const size_t bytes = DrawDynamicPolicy::Describe(kind).bytes;
			const size_t offset = layout.offsets[i];
			if (offset > range.byteSize || bytes > range.byteSize - offset)
				return false;
			uint8_t* destination = (uint8_t*)range.ownerCpu + offset;
			if (!copy(context, draw.dynamicState.references[i].address, bytes, destination)
				|| !DrawDynamicPolicy::ValidateForDraw(kind, destination, bytes,
					draw.psBlendKnown, draw.psBlend))
				return false;
		}
		for (size_t stage = 0; stage < 2; ++stage) {
			const auto& push = draw.pushConstants[stage];
			if (!push.valid)
				continue;
			for (size_t slot = 0; slot < Analyzer::PushConstantPolicy::kSlotCount; ++slot) {
				const auto& source = push.packet.ranges[slot];
				if (source.bytes == 0)
					continue;
				const size_t offset = layout.pushOffsets[stage][slot];
				if (offset > range.byteSize || source.bytes > range.byteSize - offset)
					return false;
				bool shared = false;
				for (size_t previousStage = 0; previousStage <= stage && !shared;
					++previousStage) {
					const size_t limit = previousStage == stage
						? slot : Analyzer::PushConstantPolicy::kSlotCount;
					if (!draw.pushConstants[previousStage].valid)
						continue;
					for (size_t previousSlot = 0; previousSlot < limit; ++previousSlot) {
						const auto& previous = draw.pushConstants[previousStage].packet.ranges[previousSlot];
						if (source.address == previous.address && source.bytes == previous.bytes) {
							if (offset != layout.pushOffsets[previousStage][previousSlot]
								|| memcmp((uint8_t*)range.ownerCpu + offset,
									(uint8_t*)range.ownerCpu
										+ layout.pushOffsets[previousStage][previousSlot],
									source.bytes) != 0)
								return false;
							shared = true;
							break;
						}
					}
				}
				if (!shared && !copy(context, source.address, source.bytes,
					(uint8_t*)range.ownerCpu + offset))
					return false;
			}
		}
		return true;
	}

	static bool ScratchDisjointFromTargetState(const Analyzer::ScratchWrites& scratch,
		const IntelN100Gen12RenderTargetValidator::Metadata& target)
	{
		return scratch.count == 0
			|| (!RangesOverlap(scratch.address, sizeof(uint64_t),
					target.EntryOwner().requestedAddress,
					target.EntryOwner().requestedBytes)
				&& !RangesOverlap(scratch.address, sizeof(uint64_t),
					target.SurfaceOwner().requestedAddress,
					target.SurfaceOwner().requestedBytes));
	}

	static bool SampledSourcesDisjoint(const SampledResourceView& view,
		const DrawPlan& plan)
	{
		if (view.output == NULL)
			return true;
		const SampledResolver::Output& output = *view.output;
		for (size_t i = 0; i < output.recordCount; ++i) {
			const SampledResolver::RangeRecord& record = output.records[i];
			for (size_t j = 0; j < i; ++j) {
				const SampledResolver::RangeRecord& previous = output.records[j];
				const bool gpuAlias = RangesOverlap(record.address,
					record.byteCount, previous.address, previous.byteCount);
				const bool ownerAlias = record.owner.handle != 0
					&& record.owner.handle == previous.owner.handle
					&& RangesOverlap(record.owner.offset, record.byteCount,
						previous.owner.offset, previous.byteCount);
				if (gpuAlias || ownerAlias)
					return false;
			}
			for (size_t spanIndex = 0; spanIndex < plan.spanCount; ++spanIndex) {
				const PlannedSpan& span = plan.spans[spanIndex];
				if (span.sourceBytes == 0
					|| !RangesOverlap(record.address, record.byteCount,
						span.sourceGpu, span.sourceBytes))
					continue;
				const bool payloadMatch = record.kind
					== SampledResolver::kImagePayloadRange
					&& span.kind == kSampledImage
					&& record.address == span.sourceGpu
					&& record.byteCount == span.sourceBytes;
				if (!payloadMatch)
					return false;
			}
		}
		return true;
	}

	static bool SampleOwnerOverlapsTarget(
		const SampledResolver::OwnerRange& owner,
		const Validator::OwnerRange& target)
	{
		if (RangesOverlap(owner.requestedAddress, owner.requestedBytes,
				target.requestedAddress, target.requestedBytes))
			return true;
		return owner.handle == target.handle
			&& owner.clientOwned && target.clientOwned
			&& RangesOverlap(owner.offset, owner.requestedBytes,
				target.offset, target.requestedBytes);
	}

	static const SampledResolver::RangeRecord* SampleRecord(
		const SampledResourceView& view, uint16_t index,
		SampledResolver::RangeKind kind, uint16_t identity, size_t bytes,
		const uint8_t*& staged)
	{
		staged = NULL;
		if (view.output == NULL || view.staging == NULL
			|| view.output->records == NULL
			|| index >= view.output->recordCount
			|| index >= view.output->recordCapacity)
			return NULL;
		const SampledResolver::RangeRecord& record = view.output->records[index];
		if (record.kind != kind || record.index != identity
			|| record.byteCount != bytes
			|| !ValidSampleOwner(record.owner, record.address, record.byteCount))
			return NULL;
		if (kind != SampledResolver::kImagePayloadRange) {
			if (record.stagingOffset == SampledResolver::kNoStagingOffset
				|| record.stagingOffset > view.stagingBytes
				|| bytes > view.stagingBytes - record.stagingOffset)
				return NULL;
			staged = view.staging + record.stagingOffset;
		} else if (record.stagingOffset != SampledResolver::kNoStagingOffset) {
			return NULL;
		}
		return &record;
	}

	static const ResourceRange* FindSampledImageRange(const OwnerImage& image,
		uint64_t sourceGpu)
	{
		for (size_t i = 0; i < image.resourceCount; ++i) {
			if (image.resources[i].kind == kSampledImage
				&& image.resources[i].sourceGpu == sourceGpu)
				return &image.resources[i];
		}
		return NULL;
	}

	static bool WriteBindingEntry(uint8_t* heap, size_t heapBytes,
		size_t tableOffset, uint8_t bti, uint32_t surfaceOffset)
	{
		if (heap == NULL || surfaceOffset > UINT32_C(0xffffffc0)
			|| (surfaceOffset & 63) != 0
			|| tableOffset > heapBytes
			|| (size_t)bti * sizeof(uint32_t) > heapBytes - tableOffset
			|| sizeof(uint32_t) > heapBytes - tableOffset
				- (size_t)bti * sizeof(uint32_t))
			return false;
		WriteDword(heap + tableOffset + (size_t)bti * sizeof(uint32_t),
			surfaceOffset);
		return true;
	}

	static bool BuildSampledSurfaceHeap(const ResourceRange& stateRange,
		const OwnerImage& image,
		const IntelN100Gen12RenderTargetValidator::Metadata& target,
		const SampledSnapshot& sampled)
	{
		if (stateRange.ownerCpu == NULL
			|| stateRange.byteSize != sampled.surfaceBlockBytes)
			return false;
		uint8_t* heap = (uint8_t*)stateRange.ownerCpu;
		memset(heap, 0, stateRange.byteSize);
		for (size_t i = 0; i < sampled.payloadCount; ++i) {
			const SampledPayloadPlan& payload = sampled.payloads[i];
			const ResourceRange* imageRange = FindSampledImageRange(image,
				payload.sourceGpu);
			if (imageRange == NULL || payload.surfaceBlockOffset > stateRange.byteSize
				|| SampledSurfacePolicy::kRenderSurfaceStateBytes
					> stateRange.byteSize - payload.surfaceBlockOffset)
				return false;
			uint8_t* descriptor = heap + payload.surfaceBlockOffset;
			memcpy(descriptor, payload.surfaceBytes,
				SampledSurfacePolicy::kRenderSurfaceStateBytes);
			WriteDword(descriptor + 8 * sizeof(uint32_t),
				(uint32_t)imageRange->ownerGpu);
			WriteDword(descriptor + 9 * sizeof(uint32_t),
				(uint32_t)(imageRange->ownerGpu >> 32));
			const size_t tableOffset = sampled.stage
				== SampledResolver::kVertexStage
				? sampled.vertexTableOffset : sampled.pixelTableOffset;
			const uint64_t offset = payload.surfaceBlockOffset;
			if (offset > UINT32_C(0xffffffc0)
				|| !WriteBindingEntry(heap, stateRange.byteSize, tableOffset,
					payload.bindingTableIndex, (uint32_t)offset))
				return false;
		}
		if (sampled.targetSurfaceBlockOffset > stateRange.byteSize
			|| SurfacePolicy::kRenderSurfaceStateBytes
				> stateRange.byteSize - sampled.targetSurfaceBlockOffset)
			return false;
		uint8_t* targetDescriptor = heap + sampled.targetSurfaceBlockOffset;
		memcpy(targetDescriptor, target.SurfaceStateBytes(),
			SurfacePolicy::kRenderSurfaceStateBytes);
		const ResourceRange* renderTarget = FindResource(image, kRenderTarget);
		if (renderTarget == NULL)
			return false;
		WriteDword(targetDescriptor + 8 * sizeof(uint32_t),
			(uint32_t)renderTarget->ownerGpu);
		WriteDword(targetDescriptor + 9 * sizeof(uint32_t),
			(uint32_t)(renderTarget->ownerGpu >> 32));
		return WriteBindingEntry(heap, stateRange.byteSize,
			sampled.pixelTableOffset, target.BindingTableIndex(),
			sampled.targetSurfaceBlockOffset);
	}

	static bool BuildStagedTwoPassSampledSurfaceHeap(
		const ResourceRange& stateRange, const PlannedSpan& sceneSpan,
		const ResourceRange& sceneImage,
		const Validator::Metadata& sceneTarget, const SampledSnapshot& sampled)
	{
		if (stateRange.ownerCpu == NULL
			|| stateRange.byteSize < sampled.surfaceBlockBytes
			|| sampled.payloadCount != 1 || sampled.pairCount != 1
			|| sceneSpan.kind != kRenderTarget || !sceneSpan.gpuWrites
			|| sceneSpan.sourceGpu != sceneTarget.Target().requestedAddress
			|| sceneSpan.sourceBytes != sceneTarget.Target().requestedBytes
			|| sceneSpan.logicalBytes != sceneTarget.Target().requestedBytes
			|| sceneImage.kind != kRenderTarget || !sceneImage.gpuWrites
			|| sceneImage.sourceGpu != sceneSpan.sourceGpu
			|| sceneImage.sourceBytes != sceneSpan.sourceBytes
			|| sceneImage.byteSize != sceneSpan.logicalBytes)
			return false;
		const SampledPayloadPlan& payload = sampled.payloads[0];
		const auto& owner = payload.owner;
		const auto& targetOwner = sceneTarget.Target();
		if (payload.sourceGpu != sceneSpan.sourceGpu
			|| payload.byteSize != sceneSpan.sourceBytes
			|| owner.handle != targetOwner.handle
			|| owner.clientOwned != targetOwner.clientOwned
			|| owner.allocationBase != targetOwner.allocationBase
			|| owner.allocationBytes != targetOwner.allocationBytes
			|| owner.requestedAddress != targetOwner.requestedAddress
			|| owner.requestedBytes != targetOwner.requestedBytes
			|| owner.offset != targetOwner.offset
			|| payload.surfaceBlockOffset > stateRange.byteSize
			|| SampledSurfacePolicy::kRenderSurfaceStateBytes
				> stateRange.byteSize - payload.surfaceBlockOffset)
			return false;
		uint8_t* heap = (uint8_t*)stateRange.ownerCpu;
		uint8_t* descriptor = heap + payload.surfaceBlockOffset;
		memcpy(descriptor, payload.surfaceBytes,
			SampledSurfacePolicy::kRenderSurfaceStateBytes);
		WriteDword(descriptor + 8 * sizeof(uint32_t), (uint32_t)sceneImage.ownerGpu);
		WriteDword(descriptor + 9 * sizeof(uint32_t),
			(uint32_t)(sceneImage.ownerGpu >> 32));
		return WriteBindingEntry(heap, stateRange.byteSize,
			sampled.pixelTableOffset, payload.bindingTableIndex,
			payload.surfaceBlockOffset);
	}

	static bool BuildStagedTwoPassExternalSampledSurfaceHeap(
		const ResourceRange& stateRange, const ResourceRange& sampledImage,
		const SampledSnapshot& sampled)
	{
		if (stateRange.ownerCpu == NULL || stateRange.gpuWrites
			|| stateRange.byteSize != sampled.surfaceBlockBytes
			|| sampledImage.kind != kSampledImage || sampledImage.gpuWrites
			|| sampledImage.ownerCpu == NULL || sampled.payloadCount != 1
			|| sampled.pairCount != 1)
			return false;
		const SampledPayloadPlan& payload = sampled.payloads[0];
		if (sampledImage.sourceGpu != payload.sourceGpu
			|| sampledImage.sourceBytes != payload.byteSize
			|| sampledImage.byteSize != payload.byteSize
			|| !payload.owner.clientOwned || payload.owner.handle == 0
			|| payload.byteSize == 0
			|| payload.surfaceBlockOffset > stateRange.byteSize
			|| SurfacePolicy::kRenderSurfaceStateBytes
				> stateRange.byteSize - payload.surfaceBlockOffset)
			return false;
		uint8_t* heap = (uint8_t*)stateRange.ownerCpu;
		uint8_t* descriptor = heap + payload.surfaceBlockOffset;
		memcpy(descriptor, payload.surfaceBytes,
			SurfacePolicy::kRenderSurfaceStateBytes);
		WriteDword(descriptor + 8 * sizeof(uint32_t),
			(uint32_t)sampledImage.ownerGpu);
		WriteDword(descriptor + 9 * sizeof(uint32_t),
			(uint32_t)(sampledImage.ownerGpu >> 32));
		SampledSurfacePolicy::SurfaceState decoded = {};
		SampledSurfacePolicy::SurfaceFootprint footprint = {};
		return SampledSurfacePolicy::Decode(descriptor,
			SurfacePolicy::kRenderSurfaceStateBytes, decoded)
			&& SampledSurfacePolicy::ComputeFootprint(decoded, footprint)
			&& decoded.baseAddress == sampledImage.ownerGpu
			&& footprint.mainImageBytes == payload.byteSize
			&& memcmp(descriptor, payload.surfaceBytes, 32) == 0
			&& memcmp(descriptor + 40, payload.surfaceBytes + 40, 24) == 0
			&& WriteBindingEntry(heap, stateRange.byteSize,
				sampled.pixelTableOffset, payload.bindingTableIndex,
				payload.surfaceBlockOffset);
	}

	static bool BuildSampledDynamicHeap(ResourceRange& range,
		const SampledSnapshot& sampled)
	{
		if (range.ownerCpu == NULL
			|| range.byteSize < sampled.dynamicBlockBytes
			|| sampled.dynamicBlockBytes > 4096)
			return false;
		uint8_t* heap = (uint8_t*)range.ownerCpu;
		memset(heap, 0, range.byteSize);
		const size_t borderBase = 16 * SamplerPolicy::kSamplerStateBytes;
		for (size_t i = 0; i < 16; ++i) {
			const SampledSamplerPlan& sampler = sampled.samplers[i];
			if (!sampler.valid)
				continue;
			const size_t samplerOffset =
				i * SamplerPolicy::kSamplerStateBytes;
			const size_t borderOffset = borderBase
				+ i * SamplerPolicy::kBorderColorAlignment;
			if (samplerOffset > range.byteSize
				|| SamplerPolicy::kSamplerStateBytes
					> range.byteSize - samplerOffset
				|| borderOffset > range.byteSize
				|| SamplerPolicy::kBorderColorStateBytes
					> range.byteSize - borderOffset
				|| (borderOffset & (SamplerPolicy::kBorderColorAlignment - 1)) != 0)
				return false;
			uint8_t* outputSampler = heap + samplerOffset;
			memcpy(outputSampler, sampler.samplerBytes,
				SamplerPolicy::kSamplerStateBytes);
			const uint32_t oldBorder = ReadByteDword(outputSampler + 8);
			WriteDword(outputSampler + 8,
				(oldBorder & 63) | (uint32_t)borderOffset);
			memcpy(heap + borderOffset, sampler.borderBytes,
				SamplerPolicy::kBorderColorStateBytes);
		}
		return true;
	}

	static bool BuildSampledSnapshot(const Analyzer::DrawStateSnapshot& draw, bool rectangleCopy,
		const ShaderSpan& vertexShader, const ShaderSpan& fragmentShader,
		const IntelN100Gen12RenderTargetValidator::Metadata& target,
		const SampledResourceView& view, SampledSnapshot& snapshot,
		bool scopedTwoPassState = false,
		StagedPlanDiagnostic* diagnostic = NULL)
	{
		memset(&snapshot, 0, sizeof(snapshot));
		if (diagnostic != NULL)
			*diagnostic = kStagedPlanDiagnosticNone;
		const auto fail = [&](StagedPlanDiagnostic cause,
			unsigned sourceLine = __builtin_LINE()) {
#ifdef _KERNEL_MODE
			if (diagnostic != NULL)
				dprintf("intel_memory_owner: sampled snapshot rejected"
					" diagnostic=%u source_line=%u\n", unsigned(cause), sourceLine);
#else
			(void)sourceLine;
#endif
			if (diagnostic != NULL)
				*diagnostic = cause;
			return false;
		};
		if (view.output == NULL) {
			return view.input == NULL && view.staging == NULL
				&& view.stagingBytes == 0;
		}
		const SampledResolver::Output& output = *view.output;
		if (output.pairCount == 0)
			return view.input == NULL && view.staging == NULL
				&& view.stagingBytes == 0;
		if (view.input == NULL || view.staging == NULL
			|| view.stagingBytes == 0 || output.pairs == NULL
			|| output.records == NULL || output.pairCapacity < output.pairCount
			|| output.recordCapacity < output.recordCount
			|| output.stagedByteCount > view.stagingBytes
			|| output.pairCount > kMaxSampledPairs
			|| output.recordCount > SampledResolver::kMaxRangeRecords
			|| !output.stageKnown || !view.input->stageActive
			|| (output.stage != SampledResolver::kVertexStage
				&& output.stage != SampledResolver::kFragmentStage))
			return fail(kStagedPlanDiagnosticSampledShaderStage);
		const SampledResolver::StageInput& input = *view.input;
		const Analyzer::StateBaseAddressState& sba = draw.stateBaseAddress;
		const Analyzer::RenderStageState::State& stages = draw.renderStages;
		const ShaderSpan& shader = output.stage == SampledResolver::kVertexStage
			? vertexShader : fragmentShader;
		const ShaderSpan& otherShader = output.stage == SampledResolver::kVertexStage
			? fragmentShader : vertexShader;
		const Analyzer::RenderStageState::VertexState& vertex = stages.vertex;
		const Analyzer::RenderStageState::PixelState& pixel = stages.pixel;
		if (shader.effects == NULL || (!rectangleCopy && otherShader.effects == NULL)
			|| !shader.hasExactTrustedSpan
			|| shader.effects != input.shader.analysis
			|| input.shader.stage != input.stage
			|| input.shader.commandKernelStart != shader.gpuAddress
			|| input.shader.metadataKernelStart != shader.gpuAddress
			|| input.shader.programBytes != shader.byteSize
			|| !input.shader.hasExactTrustedSpan
			|| output.shaderKernelStart != shader.gpuAddress
			|| output.shaderProgramBytes != shader.byteSize
			|| output.stage != input.stage
			|| output.pairCount > kMaxSampledPairs
			|| output.stage != (shader.effects->stage
				== IntelN100Gen12ShaderEffectPolicy::kVertexStage
				? SampledResolver::kVertexStage : SampledResolver::kFragmentStage)
			|| (!rectangleCopy && (otherShader.effects->samplerSendCount != 0
				|| otherShader.effects->samplerIndexMask != 0))
			|| (rectangleCopy && (output.stage != SampledResolver::kFragmentStage
				|| !shader.effects->usesSamplerLoadLz || shader.effects->samplerSendCount != 1
				|| output.pairCount != 1))
			|| (input.btpAlignmentBytes != 32
				&& input.btpAlignmentBytes != 256)
			|| !input.surfaceStateBaseKnown
			|| !input.dynamicStateBaseKnown || !input.dynamicStateSizeKnown
			|| !input.bindingTablePointerKnown
			|| !input.bindingTableEntryCountKnown
			|| !input.samplerPointerKnown || !input.samplerCountBucketKnown
			|| input.surfaceStateBase != sba.values.surfaceState.address
			|| input.dynamicStateBase != sba.values.dynamicState.address
			|| input.dynamicStateSizeKnown == false
			|| !sba.values.dynamicState.modifyEnable
			|| !sba.values.dynamicStateSizeModifyEnable
			|| sba.values.dynamicStateSizeUnits == 0
			|| (uint64_t)sba.values.dynamicStateSizeUnits * 4096
				!= input.dynamicStateBytes
			|| (sba.knownBaseMask
				& Analyzer::StateBaseAddressState::kDynamicStateBase) == 0
			|| (sba.knownSizeMask
				& Analyzer::StateBaseAddressState::kDynamicStateSize) == 0
			|| !draw.sourceLocations.sbaDynamicState.valid
			|| !draw.sourceLocations.sbaDynamicStateSize.valid
			|| !draw.sourceLocations.vertexBindingTablePointer.valid
			|| !draw.sourceLocations.pixelBindingTablePointer.valid
			|| !ValidLocation(output.stage == SampledResolver::kVertexStage
				? draw.sourceLocations.vertexSamplerPointer
				: draw.sourceLocations.pixelSamplerPointer,
				kMaxCommandBytes, 1))
			return fail(kStagedPlanDiagnosticSampledShaderStage);
		if ((output.stage == SampledResolver::kVertexStage
				&& (!vertex.stateKnown || !vertex.enabled
					|| !vertex.bindingTablePointerKnown || !vertex.samplerPointerKnown
					|| vertex.bindingTablePointerOffset
						!= input.bindingTablePointerOffset
					|| vertex.samplerStatePointerOffset
						!= input.samplerPointerOffset))
			|| (output.stage == SampledResolver::kFragmentStage
				&& (!pixel.stateKnown || !pixel.active
					|| EnabledPixelVariants(pixel) != 1
					|| !pixel.bindingTablePointerKnown || !pixel.samplerPointerKnown
					|| pixel.bindingTablePointerOffset
						!= input.bindingTablePointerOffset
					|| pixel.samplerStatePointerOffset
						!= input.samplerPointerOffset)))
			return fail(kStagedPlanDiagnosticSampledShaderStage);
		if (!vertex.bindingTablePointerKnown
			|| !pixel.bindingTablePointerKnown)
			return fail(kStagedPlanDiagnosticSampledTableSurface);
		if (!input.bindingTableEntryCountKnown
			|| input.bindingTableEntryCount == 0
			|| input.bindingTableEntryCount >
				SampledResolver::ShaderPolicy::kTypedSurfaceTableEntryCount
			|| (input.bindingTablePointerOffset
				& (input.btpAlignmentBytes - 1)) != 0
			|| (input.samplerPointerOffset & 31) != 0
			|| input.dynamicStateBytes == 0
			|| input.dynamicStateBytes > UINT32_MAX * UINT64_C(4096))
			return fail(kStagedPlanDiagnosticSampledShaderStage);
		size_t shaderPairCount = 0;
		size_t shaderBtiCount = 0;
		for (size_t bti = 0;
			bti < SampledResolver::ShaderPolicy::kTypedSurfaceTableEntryCount;
			++bti) {
			uint16_t mask = shader.effects->samplerIndexMaskByBindingTable[bti];
			if (mask != 0)
				++shaderBtiCount;
			while (mask != 0) {
				shaderPairCount += mask & 1U;
				mask = uint16_t(mask >> 1);
			}
		}
		if (shaderPairCount != output.pairCount || shaderBtiCount == 0
			|| shaderBtiCount > kMaxSampledPayloads
			|| shaderPairCount > kMaxSampledPairs)
			return fail(kStagedPlanDiagnosticSampledShaderStage);

		SampledSnapshot& candidate = snapshot;
		candidate.enabled = true;
		candidate.rectangleCopy = rectangleCopy;
		candidate.shortLinearCopy = target.RenderFootprint().layout
			== Validator::kShortLinearCopyUintTarget;
		candidate.tiledReadback = rectangleCopy && !candidate.shortLinearCopy
			&& stages.sbe.outputAttributeCount == 2;
		if (candidate.shortLinearCopy
			&& (!rectangleCopy || !stages.sbe.stateKnown || stages.sbe.outputAttributeCount != 2
				|| shader.byteSize != IntelN100Gen12LinearCopyLayout::kShortProgramBytes
				|| !SameSampleOwner(input.validatedRenderTargetOwner, target.Target())
				|| input.validatedRenderTargetOwner.offset != target.Target().offset))
			return fail(kStagedPlanDiagnosticSampledTableSurface);
		candidate.stage = output.stage;
		candidate.pairCount = output.pairCount;
		candidate.dynamicSourceBase = input.dynamicStateBase;
		candidate.dynamicSizeUnits = sba.values.dynamicStateSizeUnits;
		candidate.sourceSamplerPointer = input.samplerPointerOffset;
		candidate.sourceVertexBtp = vertex.bindingTablePointerOffset;
		candidate.sourcePixelBtp = pixel.bindingTablePointerOffset;
		bool bindingTableSeen[
			SampledResolver::ShaderPolicy::kTypedSurfaceTableEntryCount] = {};
		bool samplerSeen[16] = {};
		uint16_t pairSeen[
			SampledResolver::ShaderPolicy::kTypedSurfaceTableEntryCount] = {};
		bool recordSeen[SampledResolver::kMaxRangeRecords] = {};
		uint8_t payloadByBti[
			SampledResolver::ShaderPolicy::kTypedSurfaceTableEntryCount];
		uint8_t samplerByIndex[16];
		memset(payloadByBti, 0xff, sizeof(payloadByBti));
		memset(samplerByIndex, 0xff, sizeof(samplerByIndex));
		for (size_t i = 0; i < output.recordCount; ++i) {
			const SampledResolver::RangeRecord& record = output.records[i];
			if (!ValidSampleOwner(record.owner, record.address, record.byteCount))
				return fail(kStagedPlanDiagnosticSampledPayloadRange);
			if (record.kind == SampledResolver::kImagePayloadRange) {
				if (record.stagingOffset != SampledResolver::kNoStagingOffset)
					return fail(kStagedPlanDiagnosticSampledPayloadRange);
				continue;
			}
			if (record.stagingOffset == SampledResolver::kNoStagingOffset
				|| record.stagingOffset > output.stagedByteCount
				|| record.byteCount > output.stagedByteCount
					- record.stagingOffset)
				return fail(kStagedPlanDiagnosticSampledPayloadRange);
			for (size_t j = 0; j < i; ++j) {
				const SampledResolver::RangeRecord& previous = output.records[j];
				if (previous.kind == SampledResolver::kImagePayloadRange)
					continue;
				if (RangesOverlap(record.stagingOffset, record.byteCount,
						previous.stagingOffset, previous.byteCount))
					return fail(kStagedPlanDiagnosticSampledPayloadRange);
			}
		}
		for (size_t pairIndex = 0; pairIndex < output.pairCount; ++pairIndex) {
			const SampledResolver::SampledPair& pair = output.pairs[pairIndex];
			if (pair.bindingTableIndex >= input.bindingTableEntryCount
				|| pair.bindingTableIndex >=
					SampledResolver::ShaderPolicy::kTypedSurfaceTableEntryCount
				|| pair.samplerIndex >= 16
				|| (shader.effects->samplerIndexMaskByBindingTable[
					pair.bindingTableIndex] & (uint16_t(1) << pair.samplerIndex)) == 0)
				return fail(kStagedPlanDiagnosticSampledTableSurface);
			const uint16_t recordIndices[] = {
				pair.bindingTableEntryRecord, pair.surfaceStateRecord,
				pair.samplerStateRecord, pair.borderStateRecord,
				pair.imagePayloadRecord};
			for (size_t i = 0; i < sizeof(recordIndices)
					/ sizeof(recordIndices[0]); ++i) {
				if (recordIndices[i] >= output.recordCount
					|| recordIndices[i] >= SampledResolver::kMaxRangeRecords)
					return fail(kStagedPlanDiagnosticSampledTableSurface);
				recordSeen[recordIndices[i]] = true;
			}
			for (size_t prior = 0; prior < pairIndex; ++prior) {
				if (output.pairs[prior].bindingTableIndex == pair.bindingTableIndex
					&& output.pairs[prior].samplerIndex == pair.samplerIndex)
					return fail(kStagedPlanDiagnosticSampledShaderStage);
			}
			pairSeen[pair.bindingTableIndex] |=
				(uint16_t(1) << pair.samplerIndex);
			const uint16_t bti = pair.bindingTableIndex;
			const uint16_t sampler = pair.samplerIndex;
			uint64_t bindingAddress;
			if (!Add(input.surfaceStateBase,
				(uint64_t)input.bindingTablePointerOffset + (uint64_t)bti * 4,
				bindingAddress))
				return fail(kStagedPlanDiagnosticSampledTableSurface);
			const uint8_t* bindingBytes = NULL;
			const SampledResolver::RangeRecord* bindingRecord = SampleRecord(view,
				pair.bindingTableEntryRecord,
				SampledResolver::kBindingTableEntryRange, bti, 4, bindingBytes);
			if (bindingRecord == NULL || bindingRecord->address != bindingAddress)
				return fail(kStagedPlanDiagnosticSampledTableSurface);
			const uint32_t entry = ReadByteDword(bindingBytes);
			if ((entry & 63) != 0)
				return fail(kStagedPlanDiagnosticSampledTableSurface);
			uint64_t surfaceAddress;
			if (!Add(input.surfaceStateBase, entry & UINT32_C(0xffffffc0),
				surfaceAddress))
				return fail(kStagedPlanDiagnosticSampledTableSurface);
			const uint8_t* surfaceBytes = NULL;
			const SampledResolver::RangeRecord* surfaceRecord = SampleRecord(view,
				pair.surfaceStateRecord, SampledResolver::kSurfaceStateRange, bti,
				SampledSurfacePolicy::kRenderSurfaceStateBytes, surfaceBytes);
			const bool separateBindlessOwner = scopedTwoPassState && surfaceRecord != NULL
				&& MatchesSeparateBindlessHeap(input, sba, bindingRecord->owner, surfaceRecord->owner);
			if (surfaceRecord == NULL || surfaceRecord->address != surfaceAddress
				|| (!rectangleCopy && !SameSampleOwner(bindingRecord->owner, surfaceRecord->owner)
					&& !separateBindlessOwner)) {
#ifdef _KERNEL_MODE
				if (diagnostic != NULL) {
					const bool surfacePresent = surfaceRecord != NULL;
					dprintf("intel_memory_owner: sampled table/surface proof rejected"
						" surface_present=%u surface_address_equal=%u"
						" table_surface_owner_equal=%u\n", unsigned(surfacePresent),
						unsigned(surfacePresent && surfaceRecord->address == surfaceAddress),
						unsigned(surfacePresent
							&& SameSampleOwner(bindingRecord->owner, surfaceRecord->owner)));
				}
#endif
				return fail(kStagedPlanDiagnosticSampledTableSurface);
			}
			SampledSurfacePolicy::SurfaceState decodedSurface = {};
			SampledSurfacePolicy::SurfaceFootprint footprint = {};
			CopyLayoutPolicy::SurfaceRead copySurface = {};
			if (rectangleCopy) {
				if (bti != 1 || sampler != 0
					|| !DecodeRectangleCopySource(surfaceBytes, candidate, copySurface))
					return fail(kStagedPlanDiagnosticSampledTableSurface);
				const auto& footprint = target.RenderFootprint();
				if (candidate.tiledReadback) {
					const auto& destination = footprint.linearRgba8;
					if (footprint.layout != Validator::kLinearRgba8Target
						|| !SameSampleOwner(bindingRecord->owner, target.EntryOwner())
						|| !SameSampleOwner(surfaceRecord->owner, target.SurfaceOwner())
						|| copySurface.width != destination.width
						|| copySurface.height != destination.height
						|| destination.rowPitchBytes != uint64_t(destination.width) * 4
						|| footprint.MainImageBytes() != uint64_t(destination.rowPitchBytes)
							* destination.height)
						return fail(kStagedPlanDiagnosticSampledTableSurface);
				} else {
					const auto& destination = footprint.typedCopy;
					if (candidate.shortLinearCopy
						&& (!SameSampleOwner(bindingRecord->owner, target.EntryOwner())
							|| !SameSampleOwner(surfaceRecord->owner, target.SurfaceOwner())))
						return fail(kStagedPlanDiagnosticSampledTableSurface);
					if ((!candidate.shortLinearCopy && footprint.layout != Validator::kLinearCopyUintTarget)
						|| copySurface.width != destination.width
						|| copySurface.height != destination.height
						|| copySurface.rowPitchBytes != destination.rowPitchBytes
						|| copySurface.requiredBytes != destination.requiredBytes)
						return fail(kStagedPlanDiagnosticSampledTableSurface);
				}
			} else if (!SampledSurfacePolicy::Decode(surfaceBytes,
					SampledSurfacePolicy::kRenderSurfaceStateBytes, decodedSurface)
				|| !SampledSurfacePolicy::ComputeFootprint(decodedSurface, footprint)
				|| footprint.mainImageBytes > SIZE_MAX)
				return fail(kStagedPlanDiagnosticSampledTableSurface);
			const uint64_t payloadBase = rectangleCopy ? copySurface.baseAddress
				: decodedSurface.baseAddress;
			const size_t payloadBytes = rectangleCopy ? copySurface.requiredBytes
				: (size_t)footprint.mainImageBytes;
			const uint8_t* imageUnused = NULL;
			const SampledResolver::RangeRecord* imageRecord = SampleRecord(view,
				pair.imagePayloadRecord, SampledResolver::kImagePayloadRange, bti,
				payloadBytes, imageUnused);
			if (imageRecord == NULL || imageRecord->address != payloadBase
				|| SampleOwnerOverlapsTarget(imageRecord->owner, target.Target()))
				return fail(kStagedPlanDiagnosticSampledPayloadRange);
			if (rectangleCopy ? (imageRecord->owner.handle == target.Target().handle
					|| !CopyLayoutPolicy::ValidateAllocation(copySurface,
						imageRecord->owner.allocationBase, imageRecord->owner.allocationBytes))
				: !SampledSurfacePolicy::FitsAllocation(decodedSurface,
					imageRecord->owner.allocationBase, imageRecord->owner.allocationBytes))
				return fail(kStagedPlanDiagnosticSampledPayloadRange);
			if (!bindingTableSeen[bti]) {
				if (candidate.payloadCount >= kMaxSampledPayloads)
					return fail(kStagedPlanDiagnosticSampledPayloadRange);
				bindingTableSeen[bti] = true;
				SampledPayloadPlan& payload =
					candidate.payloads[candidate.payloadCount];
				payload.bindingTableIndex = (uint8_t)bti;
				payload.surfaceRecord = pair.surfaceStateRecord;
				payload.imageRecord = pair.imagePayloadRecord;
				payload.sourceGpu = imageRecord->address;
				payload.byteSize = imageRecord->byteCount;
				payload.owner = imageRecord->owner;
				payload.surface = decodedSurface;
				payload.footprint = footprint;
				memcpy(payload.surfaceBytes, surfaceBytes,
					SampledSurfacePolicy::kRenderSurfaceStateBytes);
				payloadByBti[bti] = (uint8_t)candidate.payloadCount++;
			} else {
				const SampledPayloadPlan& payload =
					candidate.payloads[payloadByBti[bti]];
				if (payload.surfaceRecord != pair.surfaceStateRecord
					|| payload.imageRecord != pair.imagePayloadRecord
					|| payload.sourceGpu != imageRecord->address
					|| payload.byteSize != imageRecord->byteCount)
					return fail(kStagedPlanDiagnosticSampledPayloadRange);
			}

			uint64_t samplerAddress;
			if (!Add(input.dynamicStateBase,
				(uint64_t)input.samplerPointerOffset
					+ (uint64_t)sampler * SamplerPolicy::kSamplerStateBytes,
				samplerAddress)
				|| (uint64_t)input.samplerPointerOffset
				+ (uint64_t)sampler * SamplerPolicy::kSamplerStateBytes
				+ SamplerPolicy::kSamplerStateBytes > input.dynamicStateBytes)
				return fail(kStagedPlanDiagnosticSampledSamplerBorder);
			const uint8_t* samplerBytes = NULL;
			const SampledResolver::RangeRecord* samplerRecord = SampleRecord(view,
				pair.samplerStateRecord, SampledResolver::kSamplerStateRange,
				sampler, SamplerPolicy::kSamplerStateBytes, samplerBytes);
			if (samplerRecord == NULL || samplerRecord->address != samplerAddress
				|| (!rectangleCopy && !scopedTwoPassState
					&& !SampleOwnerContains(samplerRecord->owner,
					input.dynamicStateBase, (size_t)input.dynamicStateBytes)))
				return fail(kStagedPlanDiagnosticSampledSamplerBorder);
			SamplerPolicy::SamplerState decodedSampler = {};
			const bool samplerValid = rectangleCopy
				? CopyLayoutPolicy::ValidateLoadLzSampler(samplerBytes,
					SamplerPolicy::kSamplerStateBytes, input.dynamicStateBytes,
					decodedSampler.borderColorOffset)
				: SamplerPolicy::Decode(samplerBytes, SamplerPolicy::kSamplerStateBytes,
					input.dynamicStateBytes, decodedSampler);
			if (!samplerValid)
				return fail(kStagedPlanDiagnosticSampledSamplerBorder);
			uint64_t borderAddress;
			if (!Add(input.dynamicStateBase, decodedSampler.borderColorOffset,
				borderAddress))
				return fail(kStagedPlanDiagnosticSampledSamplerBorder);
			const uint8_t* borderBytes = NULL;
			const SampledResolver::RangeRecord* borderRecord = SampleRecord(view,
				pair.borderStateRecord, SampledResolver::kBorderStateRange,
				sampler, SamplerPolicy::kBorderColorStateBytes, borderBytes);
			if (borderRecord == NULL || borderRecord->address != borderAddress
				|| !SameSampleOwner(borderRecord->owner, samplerRecord->owner)
				|| (!rectangleCopy && !scopedTwoPassState
					&& !SampleOwnerContains(borderRecord->owner,
					input.dynamicStateBase, (size_t)input.dynamicStateBytes)))
				return fail(kStagedPlanDiagnosticSampledSamplerBorder);
			if (!samplerSeen[sampler]) {
				samplerSeen[sampler] = true;
				SampledSamplerPlan& planned = candidate.samplers[sampler];
				planned.valid = true;
				planned.samplerIndex = (uint8_t)sampler;
				planned.samplerRecord = pair.samplerStateRecord;
				planned.borderRecord = pair.borderStateRecord;
				planned.samplerSourceGpu = samplerRecord->address;
				planned.borderSourceGpu = borderRecord->address;
				planned.sourceBorderOffset = decodedSampler.borderColorOffset;
				planned.samplerOwner = samplerRecord->owner;
				planned.borderOwner = borderRecord->owner;
				planned.sampler = decodedSampler;
				memcpy(planned.samplerBytes, samplerBytes,
					SamplerPolicy::kSamplerStateBytes);
				memcpy(planned.borderBytes, borderBytes,
					SamplerPolicy::kBorderColorStateBytes);
				++candidate.samplerCount;
			} else {
				const SampledSamplerPlan& planned = candidate.samplers[sampler];
				if (planned.samplerRecord != pair.samplerStateRecord
					|| planned.borderRecord != pair.borderStateRecord
					|| memcmp(planned.samplerBytes, samplerBytes,
						SamplerPolicy::kSamplerStateBytes) != 0
					|| memcmp(planned.borderBytes, borderBytes,
						SamplerPolicy::kBorderColorStateBytes) != 0)
					return fail(kStagedPlanDiagnosticSampledSamplerBorder);
			}
			candidate.pairs[pairIndex] = {(uint8_t)bti, (uint8_t)sampler,
				payloadByBti[bti], (uint8_t)sampler};
		}
		for (size_t bti = 0;
			bti < SampledResolver::ShaderPolicy::kTypedSurfaceTableEntryCount;
			++bti) {
			if (bindingTableSeen[bti]
				!= ((shader.effects->samplerIndexMaskByBindingTable[bti] != 0)))
				return fail(kStagedPlanDiagnosticSampledTableSurface);
			if (pairSeen[bti]
				!= shader.effects->samplerIndexMaskByBindingTable[bti])
				return fail(kStagedPlanDiagnosticSampledShaderStage);
		}
		for (size_t i = 0; i < output.recordCount; ++i) {
			if (!recordSeen[i])
				return fail(kStagedPlanDiagnosticSampledTableSurface);
		}
		if (candidate.payloadCount == 0 || candidate.payloadCount > 16)
			return fail(kStagedPlanDiagnosticSampledTableSurface);
		if (candidate.samplerCount == 0 || candidate.samplerCount > 16)
			return fail(kStagedPlanDiagnosticSampledSamplerBorder);

		const uint32_t vertexMaxBti = output.stage == SampledResolver::kVertexStage
			? MaxSampledBti(bindingTableSeen) : 0;
		const uint32_t pixelMaxBti = output.stage == SampledResolver::kFragmentStage
			? MaxSampledBti(bindingTableSeen) : target.BindingTableIndex();
		uint32_t vertexTableBytes = output.stage == SampledResolver::kVertexStage
			? (vertexMaxBti + 1) * 4 : 4;
		uint32_t pixelTableBytes = output.stage == SampledResolver::kFragmentStage
			? (pixelMaxBti + 1) * 4
			: (uint32_t)(target.BindingTableIndex() + 1) * 4;
		size_t alignedVertexTableBytes;
		if (!Align(vertexTableBytes, 32, alignedVertexTableBytes))
			return fail(kStagedPlanDiagnosticFinalization);
		vertexTableBytes = (uint32_t)alignedVertexTableBytes;
		if (output.stage == SampledResolver::kFragmentStage)
			vertexTableBytes = 0;
		uint32_t pixelTableOffset = vertexTableBytes;
		size_t alignedPixelOffset;
		size_t alignedPixelBytes;
		if (!Align(pixelTableOffset, 32, alignedPixelOffset)
			|| !Align(pixelTableBytes, 32, alignedPixelBytes)
			|| alignedPixelOffset > UINT32_MAX
			|| alignedPixelBytes > UINT32_MAX)
			return fail(kStagedPlanDiagnosticFinalization);
		pixelTableOffset = (uint32_t)alignedPixelOffset;
		pixelTableBytes = (uint32_t)alignedPixelBytes;
		uint64_t tableEnd = (uint64_t)pixelTableOffset + pixelTableBytes;
		if (tableEnd > UINT32_MAX)
			return fail(kStagedPlanDiagnosticFinalization);
		size_t descriptorOffsetSize;
		if (!Align((size_t)tableEnd, 64, descriptorOffsetSize)
			|| descriptorOffsetSize > UINT32_MAX)
			return fail(kStagedPlanDiagnosticFinalization);
		const uint32_t descriptorOffset = (uint32_t)descriptorOffsetSize;
		candidate.vertexTableOffset = 0;
		candidate.pixelTableOffset = pixelTableOffset;
		candidate.targetSurfaceBlockOffset = descriptorOffset
			+ (uint32_t)candidate.payloadCount *
				SampledSurfacePolicy::kRenderSurfaceStateBytes;
		for (size_t i = 0; i < candidate.payloadCount; ++i) {
			candidate.payloads[i].surfaceBlockOffset = descriptorOffset
				+ (uint32_t)i * SampledSurfacePolicy::kRenderSurfaceStateBytes;
		}
		candidate.surfaceBlockBytes = candidate.targetSurfaceBlockOffset
			+ SampledSurfacePolicy::kRenderSurfaceStateBytes;
		candidate.dynamicBlockBytes = 16 * SamplerPolicy::kSamplerStateBytes
			+ 16 * SamplerPolicy::kBorderColorAlignment;
		if (candidate.surfaceBlockBytes > 4096
			|| candidate.dynamicBlockBytes > 4096
			|| candidate.dynamicSizeUnits == 0
			|| candidate.dynamicSizeUnits > kDynamicStateSizeUnitsMask)
			return fail(kStagedPlanDiagnosticFinalization);
		if (!(candidate.surfaceBlockBytes <= 4096
			&& candidate.dynamicBlockBytes <= 4096
			&& candidate.dynamicSizeUnits != 0
			&& candidate.dynamicSizeUnits <= kDynamicStateSizeUnitsMask
			&& (output.stage == SampledResolver::kFragmentStage
				? input.validatedRenderTargetKnown
					&& input.validatedRenderTargetBindingTableIndex
						== target.BindingTableIndex()
				: !input.validatedRenderTargetKnown)
			&& (candidate.stage == SampledResolver::kFragmentStage
				? !bindingTableSeen[target.BindingTableIndex()]
				: true)
			&& (input.stage != SampledResolver::kFragmentStage
				|| (input.validatedRenderTargetOwner.handle
					== target.Target().handle
				&& input.validatedRenderTargetOwner.requestedAddress
					== target.Target().requestedAddress
				&& input.validatedRenderTargetOwner.requestedBytes
					== target.Target().requestedBytes))))
			return fail(kStagedPlanDiagnosticSampledTableSurface);
		return true;
	}

	static uint32_t MaxSampledBti(const bool* seen)
	{
		for (uint32_t i =
			SampledResolver::ShaderPolicy::kTypedSurfaceTableEntryCount;
			i > 0; --i) {
			if (seen[i - 1])
				return i - 1;
		}
		return 0;
	}

	static Result ClearPlanAndFail(DrawPlan& plan, Result result)
	{
		plan = {};
		return result;
	}

	static bool DecodeRectangleCopySource(const uint8_t* bytes, const SampledSnapshot& sampled,
		CopyLayoutPolicy::SurfaceRead& source)
	{
		const size_t size = SampledSurfacePolicy::kRenderSurfaceStateBytes;
		if (sampled.shortLinearCopy)
			return CopyLayoutPolicy::DecodeShortLinearUint(bytes, size, CopyLayoutPolicy::kCopySource, source);
		return sampled.tiledReadback
			? CopyLayoutPolicy::DecodeSurface(bytes, size, CopyLayoutPolicy::kIclYsRgba8, source)
			: CopyLayoutPolicy::DecodePackedLinearRgba32Uint(bytes, size, source);
	}

	// Verify the copied shader and active RT0 blend entry both before
	// relocation and after reanalysis. A write mask is legal for other draws
	// but would only copy part of the four-component UINT texel here.
	static bool ValidateShortCopyState(const OwnerImage& image,
		const Analyzer::DrawStateSnapshot& draw, const DrawDynamicLayout& layout,
		const ResourceRange& fragment)
	{
		if (!draw.psBlendKnown || draw.psBlend != UINT32_C(0x40000000)
			|| !draw.dynamicState.references[DrawDynamicPolicy::kBlend].location.valid
			|| !IntelN100Gen12LinearCopyLayout::IsShortCopyProgram(
				fragment.ownerCpu, fragment.byteSize))
			return false;
		const ResourceRange* heap = FindResource(image, kDynamicState);
		const size_t offset = layout.offsets[DrawDynamicPolicy::kBlend];
		if (heap == NULL || heap->ownerCpu == NULL || heap->gpuWrites
			|| offset > heap->byteSize
			|| DrawDynamicPolicy::Describe(DrawDynamicPolicy::kBlend).bytes
				> heap->byteSize - offset)
			return false;
		const uint8_t* blend = (const uint8_t*)heap->ownerCpu + offset;
		return ReadByteDword(blend) == 0 && ReadByteDword(blend + 4) == 0
			&& ReadByteDword(blend + 8) == 11; // Pre/post clamp to RT format.
	}

	static bool ValidateCopiedRectangleCopy(const OwnerImage& image,
		const Analyzer::DrawStateSnapshot& draw, const Validator::Metadata& target,
		const SampledSnapshot& sampled, bool relocated = false)
	{
		if (sampled.payloadCount != 1 || draw.fetchRangeCount != 2)
			return false;
		const ResourceRange* buffers[2] = {};
		for (size_t i = 0; i < draw.fetchRangeCount; ++i) {
			const Geometry::FetchRange& fetch = draw.fetchRanges[i];
			if (fetch.binding >= 2 || buffers[fetch.binding] != NULL)
				return false;
			for (size_t j = 0; j < image.resourceCount; ++j) {
				const ResourceRange& range = image.resources[j];
				if (range.kind == kVertexFetch && !range.gpuWrites
					&& (relocated ? range.ownerGpu : range.sourceGpu) == fetch.gpuAddress
					&& range.sourceBytes == fetch.byteSize
					&& range.byteSize == fetch.byteSize)
					buffers[fetch.binding] = &range;
			}
		}
		if (buffers[0] == NULL || buffers[1] == NULL)
			return false;
		if (sampled.tiledReadback) {
			const auto& destination = target.RenderFootprint().linearRgba8;
			return Geometry::ValidateFullScreenRectangle((const uint8_t*)buffers[0]->ownerCpu,
				buffers[0]->byteSize, destination.width, destination.height)
				&& Geometry::ValidateIdentityCopyConstants((const uint8_t*)buffers[1]->ownerCpu,
					buffers[1]->byteSize, true);
		}
		using Layout = IntelN100Gen12LinearCopyLayout;
		const auto& payload = sampled.payloads[0];
		const Layout::Surface source = {payload.surfaceBytes, sizeof(payload.surfaceBytes),
			payload.owner.handle, payload.owner.allocationBase, payload.owner.allocationBytes};
		const auto& owner = target.Target();
		const Layout::Surface destination = {target.SurfaceStateBytes(),
			SurfacePolicy::kRenderSurfaceStateBytes, owner.handle,
			owner.allocationBase, owner.allocationBytes};
		Layout::Footprints footprints = {};
		const auto validate = sampled.shortLinearCopy ? Layout::ValidateShort : Layout::Validate;
		return validate(source, destination,
			(const uint8_t*)buffers[0]->ownerCpu, buffers[0]->byteSize,
			(const uint8_t*)buffers[1]->ownerCpu, buffers[1]->byteSize, footprints)
			&& footprints.source.baseAddress == payload.sourceGpu
			&& footprints.destination.baseAddress == owner.requestedAddress
			&& footprints.source.requiredBytes == payload.byteSize
			&& footprints.destination.requiredBytes == owner.requestedBytes;
	}

	static bool CopiedStagedPairedReadbackShadersMatch(const OwnerImage& image,
		const PairedReadbackPlan& plan,
		const Analyzer::StagedDrawAnalysis& staged,
		const ShaderSpan (&fragmentShaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount])
	{
		using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;
		for (size_t i = 0; i < 2; ++i) {
			const uint8_t spanIndex = plan.operations[i].fragmentProgram;
			if (spanIndex == 0 || spanIndex > image.resourceCount
				|| !staged.operations[i].captured)
				return false;
			const ResourceRange& range = image.resources[spanIndex - 1];
			ShaderPolicy::Analysis effects = {};
			if (range.kind != kFragmentShader || range.gpuWrites
				|| range.sourceGpu != fragmentShaders[i].gpuAddress
				|| range.sourceBytes != fragmentShaders[i].byteSize
				|| range.byteSize != fragmentShaders[i].byteSize
				|| ShaderPolicy::Analyze(range.ownerCpu, range.byteSize, effects)
					!= ShaderPolicy::Success
				|| !SameShaderEffects(effects, *fragmentShaders[i].effects))
				return false;
		}
		return true;
	}

	static bool ValidateCopiedClearRectangle(const OwnerImage& image,
		const Analyzer::DrawStateSnapshot& draw,
		const IntelN100Gen12RenderTargetValidator::Metadata& target)
	{
		using TargetValidator = IntelN100Gen12RenderTargetValidator;
		const TargetValidator::TargetFootprint& footprint = target.RenderFootprint();
		uint32_t width = target.Surface().width;
		uint32_t height = target.Surface().height;
		if (footprint.layout == TargetValidator::kLinearUint4ClearTarget) {
			width = footprint.typedCopy.width;
			height = footprint.typedCopy.height;
		} else if (footprint.layout == TargetValidator::kLinearRgba8Target) {
			width = footprint.linearRgba8.width;
			height = footprint.linearRgba8.height;
		} else if (footprint.layout == TargetValidator::kYMajor64KTarget) {
			width = footprint.y64k.width;
			height = footprint.y64k.height;
		}
		// The clear analyzer requires position in VF binding zero. Use the
		// already copied range, since client coordinates may change later.
		const Geometry::FetchRange* position = NULL;
		for (size_t i = 0; i < draw.fetchRangeCount; ++i) {
			if (draw.fetchRanges[i].binding == 0) {
				position = &draw.fetchRanges[i];
				break;
			}
		}
		if (position == NULL)
			return false;
		for (size_t i = 0; i < image.resourceCount; ++i) {
			const ResourceRange& range = image.resources[i];
			if (range.kind == kVertexFetch && range.sourceGpu == position->gpuAddress
				&& range.sourceBytes == position->byteSize
				&& range.byteSize >= position->byteSize) {
				return Geometry::ValidateFullScreenRectangle((const uint8_t*)range.ownerCpu,
					position->byteSize, width, height);
			}
		}
		return false;
	}

	static bool ValidDrawProof(const Analyzer::Analysis& analysis,
		const ShaderSpan& vertexShader, const ShaderSpan& fragmentShader,
		const IntelN100Gen12RenderTargetValidator::Metadata& target,
		size_t commandBytes, size_t segmentCount, bool allowSampled = false)
	{
		if (target.RenderFootprint().layout == Validator::kLinearUint4ClearTarget
			&& (!analysis.drawState.rectangleClear || !analysis.rectangleClear.valid || allowSampled))
			return false;
		const bool rectangleCopy = analysis.rectangleCopy.valid;
		const bool fragmentOnly = analysis.drawState.rectangleClear || rectangleCopy;
		const bool twoAttributes = rectangleCopy
			&& analysis.drawState.renderStages.sbe.outputAttributeCount == 2;
		const bool shortCopy = target.RenderFootprint().layout == Validator::kShortLinearCopyUintTarget;
		if (shortCopy && (!twoAttributes || analysis.textureUpload
				|| fragmentShader.byteSize != IntelN100Gen12LinearCopyLayout::kShortProgramBytes))
			return false;
		const auto copyTarget = shortCopy ? Validator::kShortLinearCopyUintTarget
			: twoAttributes ? Validator::kLinearRgba8Target : Validator::kLinearCopyUintTarget;
		if (rectangleCopy && (analysis.drawState.rectangleClear || !allowSampled
				|| target.RenderFootprint().layout != copyTarget
				|| fragmentShader.effects == NULL))
			return false;
		if (segmentCount != 1 || commandBytes == 0
			|| commandBytes > kMaxCommandBytes || (commandBytes & 3) != 0
			|| !analysis.drawState.captured
			|| analysis.drawState.singleDirectDraw == fragmentOnly
			|| analysis.drawCount != 1
			|| analysis.fetchRangeCount != analysis.drawState.fetchRangeCount
			|| analysis.drawState.vertexBufferCount
				> Geometry::kMaxVertexBindings
			|| analysis.drawState.fetchRangeCount == 0
			|| analysis.drawState.fetchRangeCount > Geometry::kMaxVertexBindings)
			return false;
		const Analyzer::DrawStateSnapshot& draw = analysis.drawState;
		const Analyzer::StateBaseAddressState& sba = draw.stateBaseAddress;
		const Analyzer::RenderStageState::State& stages = draw.renderStages;
		if ((sba.knownBaseMask
				& (Analyzer::StateBaseAddressState::kInstructionBase
					| Analyzer::StateBaseAddressState::kSurfaceStateBase))
				!= (Analyzer::StateBaseAddressState::kInstructionBase
					| Analyzer::StateBaseAddressState::kSurfaceStateBase)
			|| !draw.sourceLocations.sbaInstruction.valid
			|| !draw.sourceLocations.sbaSurface.valid
			|| !draw.sourceLocations.pixelBindingTablePointer.valid
			|| !stages.vertex.stateKnown
			|| stages.vertex.enabled == fragmentOnly
			|| !stages.pixel.stateKnown || !stages.pixel.active
			|| !stages.pixel.bindingTablePointerKnown
			|| (!fragmentOnly
				&& !sba.MatchesInstructionAddress(stages.vertex.kernelStartPointer,
					vertexShader.gpuAddress))
			|| !sba.MatchesInstructionAddress(ActivePixelKernelOffset(stages.pixel),
				fragmentShader.gpuAddress))
			return false;
		if (fragmentOnly) {
			const Analyzer::DrawDynamicState& dynamic = draw.dynamicState;
			if ((allowSampled && !rectangleCopy) || draw.indexed || draw.directDraw.indexed
				|| draw.directDraw.firstVertex != 0 || draw.directDraw.vertexCount != 3
				|| vertexShader.effects != NULL || vertexShader.gpuAddress != 0
				|| vertexShader.byteSize != 0 || vertexShader.hasExactTrustedSpan
				|| dynamic.count != 3
				|| !dynamic.references[DrawDynamicPolicy::kCcViewport].location.valid
				|| !dynamic.references[DrawDynamicPolicy::kColorCalc].location.valid
				|| !dynamic.references[DrawDynamicPolicy::kBlend].location.valid
				|| dynamic.references[DrawDynamicPolicy::kSfViewport].location.valid
				|| dynamic.references[DrawDynamicPolicy::kScissor].location.valid)
				return false;
		} else if (vertexShader.effects == NULL
			|| !IntelN100Gen12ShaderEffectPolicy::FitsVertexUrbEntry(
				*vertexShader.effects, draw.vertexUrbEntryBytes)) {
			return false;
		}
		if (!allowSampled) {
			if ((!fragmentOnly && !ExactNoSamplerShader(vertexShader,
					IntelN100Gen12ShaderEffectPolicy::kVertexStage,
					stages.vertex.samplerPrefetchCount))
				|| !ExactNoSamplerShader(fragmentShader,
					IntelN100Gen12ShaderEffectPolicy::kFragmentStage,
					stages.pixel.samplerPrefetchCount))
				return false;
		} else if (!rectangleCopy) {
			const bool vertexSamples = vertexShader.effects->samplerSendCount != 0
				|| vertexShader.effects->samplerIndexMask != 0;
			const bool pixelSamples = fragmentShader.effects->samplerSendCount != 0
				|| fragmentShader.effects->samplerIndexMask != 0;
			if (vertexSamples == pixelSamples
				|| (vertexSamples
					&& !ExactNoSamplerShader(fragmentShader,
						IntelN100Gen12ShaderEffectPolicy::kFragmentStage,
						stages.pixel.samplerPrefetchCount))
				|| (pixelSamples
					&& !ExactNoSamplerShader(vertexShader,
						IntelN100Gen12ShaderEffectPolicy::kVertexStage,
						stages.vertex.samplerPrefetchCount)))
				return false;
		}
		if (DrawDynamicPolicy::BlendEnabled(draw.psBlendKnown, draw.psBlend)
			&& (fragmentOnly || rectangleCopy || target.BindingTableIndex() != 0
				|| ((ReadByteDword(target.SurfaceStateBytes()) >> 18) & 0x3ff)
					!= SurfacePolicy::kFormatR8G8B8A8Unorm
				|| !draw.dynamicState.references[DrawDynamicPolicy::kBlend].location.valid))
			return false;
		return EnabledPixelVariants(stages.pixel) == 1
			&& target.BindingTableIndex() <= 7
			&& target.BindingTableIndex() < stages.pixel.bindingTableEntryCount
			&& fragmentShader.effects->renderTargetBindingMask
				== (UINT32_C(1) << target.BindingTableIndex())
			&& target.EntryOwner().requestedAddress
				== target.BindingTableAddress()
			&& target.EntryOwner().requestedBytes == sizeof(uint32_t)
			&& target.SurfaceOwner().requestedAddress
				== target.SurfaceStateAddress()
			&& target.SurfaceOwner().requestedBytes
				== IntelN100Gen12RenderTargetValidator::SurfacePolicy::kRenderSurfaceStateBytes
			&& target.Target().requestedAddress == target.RenderFootprint().BaseAddress()
			&& target.RenderFootprint().MainImageBytes() != 0
			&& target.RenderFootprint().MainImageBytes() <= SIZE_MAX
			&& target.Target().requestedBytes
				== (size_t)target.RenderFootprint().MainImageBytes()
			&& target.EntryOwner().clientOwned
			&& target.SurfaceOwner().clientOwned
			&& target.Target().clientOwned;
	}

	static bool ValidateStagedGeometryRelocations(const OwnerImage& image,
		const StagedOperationPlan& plan, const Analyzer::DrawStateSnapshot& original,
		const Analyzer::DrawStateSnapshot& relocated)
	{
		if (original.psBlendKnown != relocated.psBlendKnown
			|| (original.psBlendKnown && original.psBlend != relocated.psBlend))
			return false;
		Geometry::Draw geometry = original.directDraw;
		if (original.vertexBufferCount > Geometry::kMaxVertexBindings
			|| relocated.vertexBufferCount > Geometry::kMaxVertexBindings
			|| original.fetchRangeCount > Geometry::kMaxVertexBindings)
			return false;
		if (original.indexed) {
			if (plan.indexBuffer == 0)
				return false;
			const auto& index = StagedRange(image, plan.indexBuffer);
			if (!relocated.indexBuffer.valid
				|| relocated.indexBuffer.buffer.gpuAddress != index.ownerGpu
				|| relocated.indexBuffer.buffer.byteSize != index.byteSize
				|| relocated.indexBuffer.buffer.indexSize != original.indexBuffer.buffer.indexSize
				|| relocated.indexRange.gpuAddress != index.ownerGpu
				|| relocated.indexRange.byteSize != original.indexRange.byteSize)
				return false;
			geometry.firstIndex = 0;
		}
		if (original.indexedCut16 != relocated.indexedCut16
			|| !SameDraw(geometry, relocated.directDraw)
			|| original.fetchRangeCount != relocated.fetchRangeCount)
			return false;
		for (size_t j = 0; j < original.fetchRangeCount; ++j) {
			const auto& oldFetch = original.fetchRanges[j];
			const auto& newFetch = relocated.fetchRanges[j];
			const auto& range = StagedRange(image, plan.vertexFetch[j]);
			const auto* oldBuffer = FindVertexBuffer(original, oldFetch.binding);
			const auto* newBuffer = FindVertexBuffer(relocated, oldFetch.binding);
			if (oldBuffer == NULL || newBuffer == NULL
				|| !SameLocation(oldBuffer->pointerLocation, newBuffer->pointerLocation)
				|| !SameLocation(oldBuffer->sizeLocation, newBuffer->sizeLocation)
				|| newBuffer->gpuAddress != range.ownerGpu || newBuffer->byteSize != range.byteSize
				|| oldFetch.binding != newFetch.binding || oldFetch.byteSize != newFetch.byteSize
				|| oldFetch.gpuAddress < range.sourceGpu
				|| oldFetch.gpuAddress - range.sourceGpu > range.byteSize
				|| oldFetch.byteSize > range.byteSize - (oldFetch.gpuAddress - range.sourceGpu)
				|| newFetch.gpuAddress != range.ownerGpu + (oldFetch.gpuAddress - range.sourceGpu))
				return false;
		}
		return true;
	}

	static const SampledResolver::RangeRecord* StagedPayload(
		const SampledResourceView& view, unsigned binding)
	{
		if (view.output == NULL || view.output->pairs == NULL || view.output->recordCount == 0
			|| view.output->records == NULL || view.output->pairCount != 1
			|| view.output->pairCapacity < 1 || view.output->pairs[0].bindingTableIndex != binding
			|| view.output->pairs[0].samplerIndex != 0)
			return NULL;
		const uint8_t* unused = NULL;
		return SampleRecord(view, view.output->pairs[0].imagePayloadRecord,
			SampledResolver::kImagePayloadRange, (uint16_t)binding,
			IntelN100Gen12TextureUploadLayout::kY0TileBytes, unused);
	}

	static const ResourceRange& StagedRange(const OwnerImage& image, uint8_t span)
	{
		return image.resources[span - 1];
	}

	static bool CopiedStagedShadersMatch(const OwnerImage& image, const StagedDrawPlan& plan,
		const Analyzer::StagedDrawAnalysis& staged, const ShaderSpan& vertexShader,
		const ShaderSpan (&fragmentShaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount])
	{
		using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;
		for (size_t i = 0; i < staged.count; ++i) {
			const auto& operation = plan.operations[i];
			const auto& fragment = StagedRange(image, operation.fragmentProgram);
			ShaderPolicy::Analysis effects = {};
			if (ShaderPolicy::Analyze(fragment.ownerCpu, fragment.byteSize, effects)
					!= ShaderPolicy::Success
				|| !SameShaderEffects(effects, *fragmentShaders[i].effects))
				return false;
			if (operation.vertexProgram != 0) {
				const auto& vertex = StagedRange(image, operation.vertexProgram);
				if (ShaderPolicy::AnalyzeVertex(vertex.ownerCpu, vertex.byteSize, effects)
						!= ShaderPolicy::Success
					|| !SameShaderEffects(effects, *vertexShader.effects)
					|| (staged.attachmentOnly && (effects.vertexRawReadSendCount != 0
						|| effects.vertexRawReadBtiMask != 0))
					|| !ShaderPolicy::FitsVertexUrbEntry(effects, staged.operations[i].vertexUrbEntryBytes))
					return false;
			}
		}
		return true;
	}

	static bool CopiedStagedShadersMatchTwoPass(const OwnerImage& image,
		const StagedDrawPlan& plan, const Analyzer::StagedDrawAnalysis& staged,
		const ShaderSpan (&vertexShaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const ShaderSpan (&fragmentShaders)[Analyzer::StagedDrawAnalysis::kMaxOperationCount])
	{
		using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;
		for (size_t i = 0; i < staged.count; ++i) {
			const auto& operation = plan.operations[i];
			if (staged.sceneDepthClear && i == 0) {
				if (!staged.operations[i].depth.clear || operation.fragmentProgram != 0
					|| operation.vertexProgram != 0)
					return false;
				continue;
			}
			const auto& fragment = StagedRange(image, operation.fragmentProgram);
			ShaderPolicy::Analysis effects = {};
			if (ShaderPolicy::Analyze(fragment.ownerCpu, fragment.byteSize, effects)
					!= ShaderPolicy::Success
				|| !SameShaderEffects(effects, *fragmentShaders[i].effects))
				return false;
			if (operation.vertexProgram != 0) {
				const auto& vertex = StagedRange(image, operation.vertexProgram);
				if (ShaderPolicy::AnalyzeVertex(vertex.ownerCpu, vertex.byteSize, effects)
						!= ShaderPolicy::Success
					|| !SameShaderEffects(effects, *vertexShaders[i].effects)
					|| !ShaderPolicy::FitsVertexUrbEntry(effects,
						staged.operations[i].vertexUrbEntryBytes))
					return false;
			}
		}
		return true;
	}

	static const ResourceRange* StagedFetch(const OwnerImage& image,
		const StagedOperationPlan& plan, const Analyzer::DrawStateSnapshot& draw, uint32_t binding)
	{
		for (size_t i = 0; i < draw.fetchRangeCount; ++i) {
			if (draw.fetchRanges[i].binding == binding)
				return &StagedRange(image, plan.vertexFetch[i]);
		}
		return NULL;
	}

	static bool BuildStagedSampler(const Analyzer::DrawStateSnapshot& draw,
		const SampledResourceView& view, const StagedOperationPlan& operation,
		uint8_t* dynamic, bool loadLz)
	{
		if (view.input == NULL || view.output == NULL || view.output->pairs == NULL
			|| view.output->pairCount != 1 || view.output->pairCapacity < 1)
			return false;
		const auto& layout = view.output->pairs[0];
		const uint8_t* sampler = NULL;
		const uint8_t* border = NULL;
		const auto* samplerRecord = SampleRecord(view, layout.samplerStateRecord,
			SampledResolver::kSamplerStateRange, 0, SamplerPolicy::kSamplerStateBytes, sampler);
		const auto* borderRecord = SampleRecord(view, layout.borderStateRecord,
			SampledResolver::kBorderStateRange, 0, SamplerPolicy::kBorderColorStateBytes, border);
		const uint64_t dynamicBase = draw.stateBaseAddress.values.dynamicState.address;
		const uint64_t dynamicSize = uint64_t(draw.stateBaseAddress.values.dynamicStateSizeUnits) << 12;
		SamplerPolicy::SamplerState decoded = {};
		uint64_t stateAddress;
		if (samplerRecord == NULL || borderRecord == NULL
			|| !SameSampleOwner(samplerRecord->owner, borderRecord->owner))
			return false;
		const bool valid = loadLz
			? CopyLayoutPolicy::ValidateLoadLzSampler(sampler, SamplerPolicy::kSamplerStateBytes,
				dynamicSize, decoded.borderColorOffset)
			: SamplerPolicy::Decode(sampler, SamplerPolicy::kSamplerStateBytes, dynamicSize, decoded);
		if (!valid || !Add(dynamicBase, decoded.borderColorOffset, stateAddress)
			|| borderRecord->address != stateAddress
			|| !Add(dynamicBase, draw.renderStages.pixel.samplerStatePointerOffset, stateAddress)
			|| samplerRecord->address != stateAddress)
			return false;
		memcpy(dynamic + operation.samplerOffset, sampler, SamplerPolicy::kSamplerStateBytes);
		memcpy(dynamic + operation.borderOffset, border, SamplerPolicy::kBorderColorStateBytes);
		WriteDword(dynamic + operation.samplerOffset + 8, operation.borderOffset);
		return true;
	}

	static void WriteStagedSurface(uint8_t* destination, const uint8_t* source, uint64_t address)
	{
		memcpy(destination, source, SurfacePolicy::kRenderSurfaceStateBytes);
		WriteDword(destination + 32, (uint32_t)address);
		WriteDword(destination + 36, (uint32_t)(address >> 32));
	}

	static const uint8_t* StagedTwoPassPresentSurfaceBytes(
		const SampledResourceView& view, const Validator::Metadata& target)
	{
		if (view.output == NULL || view.output->pairs == NULL
			|| view.output->pairCount != 1 || view.output->pairCapacity < 1
			|| target.RenderFootprint().MainImageBytes() > SIZE_MAX)
			return NULL;
		const auto& pair = view.output->pairs[0];
		const uint8_t* unused = NULL;
		const auto* payload = SampleRecord(view, pair.imagePayloadRecord,
			SampledResolver::kImagePayloadRange, 1,
			(size_t)target.RenderFootprint().MainImageBytes(), unused);
		const auto& owner = target.Target();
		if (payload == NULL || payload->address != target.RenderFootprint().BaseAddress()
			|| payload->owner.handle != owner.handle
			|| payload->owner.allocationBase != owner.allocationBase
			|| payload->owner.allocationBytes != owner.allocationBytes
			|| payload->owner.requestedAddress != owner.requestedAddress
			|| payload->owner.requestedBytes != owner.requestedBytes
			|| payload->owner.offset != owner.offset)
			return NULL;
		const uint8_t* surface = NULL;
		return SampleRecord(view, pair.surfaceStateRecord,
			SampledResolver::kSurfaceStateRange, 1,
			SurfacePolicy::kRenderSurfaceStateBytes, surface) != NULL
			? surface : NULL;
	}

	static const uint8_t* StagedSurfaceBytes(const SampledResourceView& view, unsigned binding)
	{
		if (StagedPayload(view, binding) == NULL)
			return NULL;
		const uint8_t* result = NULL;
		return SampleRecord(view, view.output->pairs[0].surfaceStateRecord,
			SampledResolver::kSurfaceStateRange, (uint16_t)binding, 64, result) != NULL
			? result : NULL;
	}

	static bool BuildStagedUpload(const OwnerImage& image, const StagedDrawPlan& plan,
		const Analyzer::StagedDrawAnalysis& staged, const Validator::Metadata& uploadTarget,
		const SampledResourceView* upstream, uint8_t* heap, uint8_t* dyn)
	{
		using Layout = IntelN100Gen12TextureUploadLayout;
		if (upstream == NULL)
			return false;
		const auto& uploadView = upstream[0];
		const auto& sampleView = upstream[staged.TriangleIndex()];
		const uint8_t* sourceState = StagedSurfaceBytes(uploadView, 1);
		const uint8_t* sampledState = StagedSurfaceBytes(sampleView, 2);
		if (sourceState == NULL || sampledState == NULL)
			return false;
		const auto* source = StagedPayload(uploadView, 1);
		const auto* sampled = StagedPayload(sampleView, 2);
		const auto& target = uploadTarget.Target();
		const auto* positions = StagedFetch(image, plan.operations[0], staged.operations[0], 0);
		const auto* constants = StagedFetch(image, plan.operations[0], staged.operations[0], 1);
		if (positions == NULL || constants == NULL
			|| !Layout::Validate({sourceState, 64, source->owner.handle, source->owner.allocationBase,
					source->owner.allocationBytes},
				{uploadTarget.SurfaceStateBytes(), 64, target.handle, target.allocationBase,
					target.allocationBytes},
				{sampledState, 64, sampled->owner.handle, sampled->owner.allocationBase,
					sampled->owner.allocationBytes},
				(const uint8_t*)positions->ownerCpu, positions->byteSize,
				(const uint8_t*)constants->ownerCpu, constants->byteSize)
			|| !BuildStagedSampler(staged.operations[0], uploadView, plan.operations[0], dyn, true)
			|| !BuildStagedSampler(staged.operations[staged.TriangleIndex()], sampleView,
				plan.operations[staged.TriangleIndex()], dyn, false))
			return false;
		const auto& sourceImage = StagedRange(image, plan.uploadSource);
		const auto& texture = StagedRange(image, plan.uploadedTexture);
		WriteStagedSurface(heap + plan.uploadSourceDescriptorOffset, sourceState, sourceImage.ownerGpu);
		WriteStagedSurface(heap + plan.uploadTargetDescriptorOffset,
			uploadTarget.SurfaceStateBytes(), texture.ownerGpu);
		WriteStagedSurface(heap + plan.sampledTextureDescriptorOffset, sampledState, texture.ownerGpu);
		return Validator::ValidateRelocatedTargetDescriptor(uploadTarget,
			heap + plan.uploadTargetDescriptorOffset, 64, texture.ownerGpu, texture.byteSize);
	}

	static bool ValidateStagedCpsBounds(const ResourceRange& dynamic, size_t offset)
	{
		return !dynamic.gpuWrites && dynamic.ownerCpu != NULL && offset != 0
			&& offset % IntelN100Gen12CpsGroup::kAlignment == 0
			&& offset <= dynamic.byteSize
			&& IntelN100Gen12CpsGroup::kGroupBytes <= dynamic.byteSize - offset;
	}

	static bool ValidateStagedCpsGroup(const ResourceRange& dynamic, size_t offset)
	{
		return ValidateStagedCpsBounds(dynamic, offset)
			&& IntelN100Gen12CpsGroup::Validate((const uint8_t*)dynamic.ownerCpu + offset,
				IntelN100Gen12CpsGroup::kGroupBytes);
	}

	static bool BuildStagedAttachmentOnlyStateHeaps(OwnerImage& image,
		const StagedDrawPlan& plan, const Analyzer::StagedDrawAnalysis& staged,
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		CopyDrawRange copy, void* context)
	{
		if (!staged.attachmentOnly || staged.count != 2 || plan.twoPass
			|| plan.surfaceHeap == 0 || plan.surfaceHeap > image.resourceCount
			|| plan.dynamicHeap == 0 || plan.dynamicHeap > image.resourceCount
			|| plan.attachment == 0 || plan.attachment > image.resourceCount
			|| plan.scratch == 0 || plan.scratch > image.resourceCount
			|| !SameStagedTargetImage(targets[0], targets[1]))
			return false;
		ResourceRange& surface = image.resources[plan.surfaceHeap - 1];
		ResourceRange& dynamic = image.resources[plan.dynamicHeap - 1];
		ResourceRange& attachment = image.resources[plan.attachment - 1];
		ResourceRange& scratch = image.resources[plan.scratch - 1];
		if (surface.kind != kSurfaceState || surface.gpuWrites
			|| dynamic.kind != kDynamicState || dynamic.gpuWrites
			|| attachment.kind != kRenderTarget || !attachment.gpuWrites
			|| scratch.kind != kPostSyncScratch || !scratch.gpuWrites
			|| attachment.sourceGpu != targets[0].Target().requestedAddress
			|| attachment.sourceBytes != targets[0].Target().requestedBytes
			|| attachment.byteSize != targets[0].Target().requestedBytes
			|| plan.targetGpuAlignment == 0
			|| attachment.ownerGpu % plan.targetGpuAlignment != 0)
			return false;
		const auto* clearFetch = StagedFetch(image, plan.operations[0],
			staged.operations[0], 0);
		if (clearFetch == NULL
			|| !Geometry::ValidateFullScreenRectangle((const uint8_t*)clearFetch->ownerCpu,
				clearFetch->byteSize, targets[0].RenderFootprint().y64k.width,
				targets[0].RenderFootprint().y64k.height))
			return false;

		memset(surface.ownerCpu, 0, surface.byteSize);
		memset(dynamic.ownerCpu, 0, dynamic.byteSize);
		uint8_t* heap = (uint8_t*)surface.ownerCpu;
		uint8_t* dyn = (uint8_t*)dynamic.ownerCpu;
		if (staged.cpsPointer.valid
			&& (!ValidateStagedCpsBounds(dynamic, plan.cpsOffset)
				|| !copy(context, staged.cpsAddress,
					IntelN100Gen12CpsGroup::kGroupBytes, dyn + plan.cpsOffset)
				|| !ValidateStagedCpsGroup(dynamic, plan.cpsOffset)))
			return false;
		uint8_t* descriptor = heap + plan.attachmentDescriptorOffset;
		WriteStagedSurface(descriptor, targets[0].SurfaceStateBytes(), attachment.ownerGpu);
		for (size_t i = 0; i < staged.count; ++i) {
			const auto& target = targets[i];
			const auto& draw = staged.operations[i];
			const auto& operation = plan.operations[i];
			if (operation.targetSpan != plan.attachment
				|| operation.targetDescriptorOffset != plan.attachmentDescriptorOffset
				|| operation.bindingTableOffset > surface.byteSize
				|| !Validator::ValidateRelocatedTargetDescriptor(target, descriptor,
					SurfacePolicy::kRenderSurfaceStateBytes, attachment.ownerGpu,
					attachment.byteSize)
				|| !WriteBindingEntry(heap, surface.byteSize,
					operation.bindingTableOffset, target.BindingTableIndex(),
					plan.attachmentDescriptorOffset))
				return false;
			for (size_t j = 0; j < DrawDynamicPolicy::kCount; ++j) {
				const auto& ref = draw.dynamicState.references[j];
				if (!ref.location.valid)
					continue;
				const auto kind = (DrawDynamicPolicy::Kind)j;
				const auto spec = DrawDynamicPolicy::Describe(kind);
				if (operation.dynamicOffsets[j] > dynamic.byteSize
					|| spec.bytes > dynamic.byteSize - operation.dynamicOffsets[j]
					|| !copy(context, ref.address, spec.bytes,
						dyn + operation.dynamicOffsets[j])
					|| !DrawDynamicPolicy::ValidateForDraw(kind,
						dyn + operation.dynamicOffsets[j], spec.bytes,
						draw.psBlendKnown, draw.psBlend))
					return false;
			}
			for (size_t stage = 0; stage < 2; ++stage) {
				const auto& push = draw.pushConstants[stage];
				if (!push.valid)
					continue;
				for (size_t slot = 0; slot < Analyzer::PushConstantPolicy::kSlotCount; ++slot) {
					const auto& range = push.packet.ranges[slot];
					const size_t offset = operation.pushOffsets[stage][slot];
					if (range.bytes == 0)
						continue;
					if (offset > dynamic.byteSize || range.bytes > dynamic.byteSize - offset
						|| !copy(context, range.address, range.bytes, dyn + offset))
						return false;
				}
			}
		}
		return true;
	}

	static bool BuildStagedStateHeaps(OwnerImage& image, const StagedDrawPlan& plan,
		const Analyzer::StagedDrawAnalysis& staged,
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const SampledResourceView& readback, const SampledResourceView* upstream,
		CopyDrawRange copy, void* context)
	{
		if (staged.attachmentOnly)
			return BuildStagedAttachmentOnlyStateHeaps(image, plan, staged,
				targets, copy, context);
		const size_t clear = staged.ClearIndex();
		const size_t triangle = staged.TriangleIndex();
		const size_t last = StagedReadbackOperation(staged);
		const auto* clearPositions = StagedFetch(image, plan.operations[clear], staged.operations[clear], 0);
		const auto* copyPositions = StagedFetch(image, plan.operations[last], staged.operations[last], 0);
		const auto* copyConstants = StagedFetch(image, plan.operations[last], staged.operations[last], 1);
		if (clearPositions == NULL || copyPositions == NULL || copyConstants == NULL
			|| readback.output == NULL
			|| !Geometry::ValidateFullScreenRectangle((const uint8_t*)clearPositions->ownerCpu,
				clearPositions->byteSize, targets[clear].RenderFootprint().y64k.width,
				targets[clear].RenderFootprint().y64k.height)
			|| !IntelN100Gen12StagedTargetChain::Validate(targets[clear], targets[triangle], targets[last],
				*readback.output, readback.staging, readback.stagingBytes,
				(const uint8_t*)copyPositions->ownerCpu, copyPositions->byteSize,
				(const uint8_t*)copyConstants->ownerCpu, copyConstants->byteSize))
			return false;

		const auto& surface = StagedRange(image, plan.surfaceHeap);
		const auto& dynamic = StagedRange(image, plan.dynamicHeap);
		uint8_t* heap = (uint8_t*)surface.ownerCpu;
		uint8_t* dyn = (uint8_t*)dynamic.ownerCpu;
		if (staged.cpsPointer.valid
			&& (!ValidateStagedCpsBounds(dynamic, plan.cpsOffset)
				|| !copy(context, staged.cpsAddress, IntelN100Gen12CpsGroup::kGroupBytes,
					dyn + plan.cpsOffset)
				|| !ValidateStagedCpsGroup(dynamic, plan.cpsOffset)))
			return false;
		const auto& attachment = StagedRange(image, plan.attachment);
		const auto& destination = StagedRange(image, plan.readback);
		uint8_t* attachmentDescriptor = heap + plan.attachmentDescriptorOffset;
		uint8_t* readbackDescriptor = heap + plan.readbackDescriptorOffset;
		WriteStagedSurface(attachmentDescriptor, targets[clear].SurfaceStateBytes(), attachment.ownerGpu);
		WriteStagedSurface(readbackDescriptor, targets[last].SurfaceStateBytes(), destination.ownerGpu);
		if (!Validator::ValidateRelocatedTargetDescriptor(targets[clear], attachmentDescriptor,
				64, attachment.ownerGpu, attachment.byteSize)
			|| !Validator::ValidateRelocatedTargetDescriptor(targets[last], readbackDescriptor,
				64, destination.ownerGpu, destination.byteSize)
			|| !BuildStagedSampler(staged.operations[last], readback, plan.operations[last], dyn, true)
			|| (staged.textured
				&& !BuildStagedUpload(image, plan, staged, targets[0], upstream, heap, dyn)))
			return false;
		for (size_t i = 0; i < staged.count; ++i) {
			const auto& operation = plan.operations[i];
			const bool upload = staged.textured && i == 0;
			const uint32_t target = upload ? plan.uploadTargetDescriptorOffset
				: (i == last ? plan.readbackDescriptorOffset : plan.attachmentDescriptorOffset);
			if (!WriteBindingEntry(heap, surface.byteSize, operation.bindingTableOffset, 0, target)
				|| (i == last && !WriteBindingEntry(heap, surface.byteSize, operation.bindingTableOffset,
					1, plan.attachmentDescriptorOffset))
				|| (upload && !WriteBindingEntry(heap, surface.byteSize, operation.bindingTableOffset,
					1, plan.uploadSourceDescriptorOffset))
				|| (staged.textured && i == triangle
					&& !WriteBindingEntry(heap, surface.byteSize, operation.bindingTableOffset,
						2, plan.sampledTextureDescriptorOffset)))
				return false;
			for (size_t j = 0; j < DrawDynamicPolicy::kCount; ++j) {
				const auto& ref = staged.operations[i].dynamicState.references[j];
				if (!ref.location.valid)
					continue;
				const auto kind = (DrawDynamicPolicy::Kind)j;
				const auto spec = DrawDynamicPolicy::Describe(kind);
				uint8_t* output = dyn + operation.dynamicOffsets[j];
				if (!copy(context, ref.address, spec.bytes, output)
					|| !DrawDynamicPolicy::ValidateForDraw(kind, output, spec.bytes,
						staged.operations[i].psBlendKnown, staged.operations[i].psBlend))
					return false;
			}
		}
		return true;
	}

	static bool BuildStagedPairedReadbackState(OwnerImage& image,
		const PairedReadbackPlan& plan,
		const Analyzer::StagedDrawAnalysis& staged,
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const SampledResourceView (&views)[2], CopyDrawRange copy, void* context)
	{
		if (plan.surfaceHeap == 0 || plan.dynamicHeap == 0
			|| plan.surfaceHeap > image.resourceCount
			|| plan.dynamicHeap > image.resourceCount
			|| plan.scratch == 0 || plan.scratch > image.resourceCount)
			return false;
		ResourceRange& surface = image.resources[plan.surfaceHeap - 1];
		ResourceRange& dynamic = image.resources[plan.dynamicHeap - 1];
		ResourceRange& scratch = image.resources[plan.scratch - 1];
		if (surface.kind != kSurfaceState || surface.gpuWrites
			|| dynamic.kind != kDynamicState || dynamic.gpuWrites
			|| scratch.kind != kPostSyncScratch || !scratch.gpuWrites
			|| scratch.byteSize != sizeof(uint64_t) || scratch.mappingBytes != 4096)
			return false;
		memset(surface.ownerCpu, 0, surface.byteSize);
		memset(dynamic.ownerCpu, 0, dynamic.byteSize);
		if (staged.cpsPointer.valid
			&& (!ValidateStagedCpsBounds(dynamic, plan.cpsOffset)
				|| !copy(context, staged.cpsAddress,
					IntelN100Gen12CpsGroup::kGroupBytes,
					(uint8_t*)dynamic.ownerCpu + plan.cpsOffset)
				|| !ValidateStagedCpsGroup(dynamic, plan.cpsOffset)))
			return false;
		uint8_t* heap = (uint8_t*)surface.ownerCpu;
		uint8_t* dyn = (uint8_t*)dynamic.ownerCpu;
		for (size_t i = 0; i < 2; ++i) {
			const StagedOperationPlan& op = plan.operations[i];
			const SampledSnapshot& sampled = plan.sampled[i];
			if (op.targetSpan == 0 || op.targetSpan > image.resourceCount
				|| op.sampledSourceSpan == 0 || op.sampledSourceSpan > image.resourceCount
				|| sampled.payloadCount != 1 || sampled.pairCount != 1
				|| sampled.samplerCount != 1 || !ValidateCopiedRectangleCopy(image,
					staged.operations[i], targets[i], sampled)) {
				return false;
			}
			ResourceRange& destination = image.resources[op.targetSpan - 1];
			ResourceRange& source = image.resources[op.sampledSourceSpan - 1];
			const SampledPayloadPlan& payload = sampled.payloads[0];
			const auto& targetOwner = targets[i].Target();
			CopyLayoutPolicy::SurfaceRead sourceState = {};
			if (destination.kind != kReadbackBuffer || !destination.gpuWrites
				|| destination.sourceGpu != targetOwner.requestedAddress
				|| destination.sourceBytes != targetOwner.requestedBytes
				|| destination.byteSize != targetOwner.requestedBytes
				|| source.kind != kSampledImage || source.gpuWrites
				|| source.sourceGpu != payload.sourceGpu
				|| source.sourceBytes != payload.byteSize
				|| source.byteSize != payload.byteSize
				|| payload.owner.handle == targetOwner.handle
				|| !CopyLayoutPolicy::DecodeSurface(payload.surfaceBytes,
					sizeof(payload.surfaceBytes), CopyLayoutPolicy::kIclYsRgba8,
					sourceState)
				|| sourceState.baseAddress != payload.sourceGpu
				|| sourceState.requiredBytes != payload.byteSize
				|| !CopyLayoutPolicy::ValidateAllocation(sourceState,
					payload.owner.allocationBase, payload.owner.allocationBytes)) {
				return false;
			}
			const size_t destDescriptor = plan.destinationDescriptorOffset[i];
			const size_t sourceDescriptor = plan.sourceDescriptorOffset[i];
			if (destDescriptor > surface.byteSize
				|| SurfacePolicy::kRenderSurfaceStateBytes > surface.byteSize - destDescriptor
				|| sourceDescriptor > surface.byteSize
				|| SurfacePolicy::kRenderSurfaceStateBytes > surface.byteSize - sourceDescriptor)
				return false;
			WriteStagedSurface(heap + destDescriptor, targets[i].SurfaceStateBytes(),
				destination.ownerGpu);
			WriteStagedSurface(heap + sourceDescriptor, payload.surfaceBytes,
				source.ownerGpu);
			if (!Validator::ValidateRelocatedTargetDescriptor(targets[i],
				heap + destDescriptor, SurfacePolicy::kRenderSurfaceStateBytes,
				destination.ownerGpu, destination.byteSize)
				|| !WriteBindingEntry(heap, surface.byteSize,
					op.bindingTableOffset, targets[i].BindingTableIndex(),
					(uint32_t)destDescriptor)
				|| !WriteBindingEntry(heap, surface.byteSize,
					op.bindingTableOffset,
					sampled.pairs[0].bindingTableIndex,
					(uint32_t)sourceDescriptor)
				|| !BuildStagedSampler(staged.operations[i], views[i], op, dyn, true))
				return false;
			for (size_t j = 0; j < DrawDynamicPolicy::kCount; ++j) {
				const auto& ref = staged.operations[i].dynamicState.references[j];
				if (!ref.location.valid)
					continue;
				const auto kind = (DrawDynamicPolicy::Kind)j;
				const auto spec = DrawDynamicPolicy::Describe(kind);
				uint8_t* output = dyn + op.dynamicOffsets[j];
				if (!copy(context, ref.address, spec.bytes, output)
					|| !DrawDynamicPolicy::ValidateForDraw(kind, output, spec.bytes,
						staged.operations[i].psBlendKnown, staged.operations[i].psBlend))
					return false;
			}
		}
		return true;
	}

	static bool BuildStagedTwoPassStateHeaps(OwnerImage& image,
		const StagedDrawPlan& plan, const Analyzer::StagedDrawAnalysis& staged,
		const Validator::Metadata (&targets)[Analyzer::StagedDrawAnalysis::kMaxOperationCount],
		const SampledResourceView& sampledView, CopyDrawRange copy, void* context,
		const SampledResourceView* readbackView,
		const SampledResourceView* sceneInputView, const DualColorTargetProof* dualColor)
	{
		const bool rm006Scene = staged.sceneDepthClear
			&& staged.additionalSceneDraws == 2 && staged.count == 7;
		const size_t sceneClear = rm006Scene ? 1 : staged.ClearIndex();
		const size_t presentClear = rm006Scene ? 5 : staged.SecondClearIndex();
		const size_t last = rm006Scene ? 6 : StagedReadbackOperation(staged);
		const bool hasReadback = staged.twoPassReadback;
		const auto* clearPositions = StagedFetch(image, plan.operations[sceneClear],
			staged.operations[sceneClear], 0);
		const auto* presentPositions = StagedFetch(image, plan.operations[presentClear],
			staged.operations[presentClear], 0);
		const auto* readbackPositions = hasReadback
			? StagedFetch(image, plan.operations[staged.ReadbackIndex()], staged.operations[staged.ReadbackIndex()], 0) : NULL;
		const auto* readbackConstants = hasReadback
			? StagedFetch(image, plan.operations[staged.ReadbackIndex()], staged.operations[staged.ReadbackIndex()], 1) : NULL;
		if (clearPositions == NULL || presentPositions == NULL
			|| !Geometry::ValidateFullScreenRectangle((const uint8_t*)clearPositions->ownerCpu,
				clearPositions->byteSize, targets[sceneClear].RenderFootprint().y64k.width,
				targets[sceneClear].RenderFootprint().y64k.height)
			|| !(rm006Scene
				? StagedTargetChain::ValidateTwoPass(targets[1], targets[2],
					targets[5], targets[6], *sampledView.output, sampledView.staging,
					sampledView.stagingBytes)
				: ValidateTwoPassColorTargets(staged, targets, *sampledView.output,
					sampledView.staging, sampledView.stagingBytes, dualColor))
			|| !Geometry::ValidateFullScreenRectangle(
				(const uint8_t*)presentPositions->ownerCpu, presentPositions->byteSize,
				targets[presentClear].RenderFootprint().y64k.width,
				targets[presentClear].RenderFootprint().y64k.height)
			|| (hasReadback && (readbackView == NULL || readbackPositions == NULL
			|| readbackConstants == NULL
			|| !StagedTargetChain::ValidateTwoPassReadback(targets, sampledView,
				*readbackView, (const uint8_t*)readbackPositions->ownerCpu,
				readbackPositions->byteSize, (const uint8_t*)readbackConstants->ownerCpu,
				readbackConstants->byteSize, staged.ClearIndex(), staged.LastSceneDrawIndex(),
					staged.SecondClearIndex(), staged.SecondTriangleIndex(), staged.ReadbackIndex()))))
			return false;
		const auto& surface = StagedRange(image, plan.surfaceHeap);
		const auto& dynamic = StagedRange(image, plan.dynamicHeap);
		uint8_t* heap = (uint8_t*)surface.ownerCpu;
		uint8_t* dyn = (uint8_t*)dynamic.ownerCpu;
		if (staged.cpsPointer.valid
			&& (!ValidateStagedCpsBounds(dynamic, plan.cpsOffset)
				|| !copy(context, staged.cpsAddress, IntelN100Gen12CpsGroup::kGroupBytes,
					dyn + plan.cpsOffset)
				|| !ValidateStagedCpsGroup(dynamic, plan.cpsOffset)))
			return false;
		const auto& scene = StagedRange(image, plan.attachment);
		const auto& present = StagedRange(image, plan.readback);
		memset(heap, 0, surface.byteSize);
		if (!BuildStagedTwoPassSampledSurfaceHeap(surface,
				plan.spans[plan.attachment], scene,
				targets[rm006Scene ? 1 : staged.ClearIndex()], plan.sampled))
			return false;
		if (dualColor != NULL) {
			const size_t clear = staged.SecondSceneClearIndex();
			const size_t draw = staged.TriangleIndex();
			const size_t right = staged.LastPresentationIndex();
			const auto& target = StagedRange(image, plan.secondaryAttachment);
			const auto* positions = StagedFetch(image, plan.operations[clear], staged.operations[clear], 0);
			const auto& extent = targets[clear].RenderFootprint().y64k;
			if (positions == NULL || !Geometry::ValidateFullScreenRectangle(
					(const uint8_t*)positions->ownerCpu, positions->byteSize, extent.width, extent.height)
				|| !BuildStagedTwoPassSampledSurfaceHeap(surface, plan.spans[plan.secondaryAttachment],
					target, targets[clear], plan.secondarySampled)
				|| !WriteBindingEntry(heap, surface.byteSize, plan.operations[draw].bindingTableOffset,
					dualColor->sceneTarget1->BindingTableIndex(), plan.secondaryDrawDescriptorOffset)
				|| !BuildStagedSampler(staged.operations[right], *dualColor->rightPresentation,
					plan.operations[right], dyn, false))
				return false;
			WriteStagedSurface(heap + plan.secondaryClearDescriptorOffset,
				targets[clear].SurfaceStateBytes(), target.ownerGpu);
			WriteStagedSurface(heap + plan.secondaryDrawDescriptorOffset,
				dualColor->sceneTarget1->SurfaceStateBytes(), target.ownerGpu);
			WriteStagedSurface(heap + plan.rightPresentDescriptorOffset,
				targets[right].SurfaceStateBytes(), present.ownerGpu);
		}
		if (plan.sceneInputSampled.enabled
			&& (sceneInputView == NULL || plan.sceneInputTexture == 0
				|| plan.sceneInputTexture > image.resourceCount
				|| !BuildStagedTwoPassExternalSampledSurfaceHeap(surface,
					StagedRange(image, plan.sceneInputTexture), plan.sceneInputSampled)))
			return false;
		WriteStagedSurface(heap + plan.readbackDescriptorOffset,
			targets[last].SurfaceStateBytes(), present.ownerGpu);
		if (!Validator::ValidateRelocatedTargetDescriptor(targets[staged.SecondTriangleIndex()],
				heap + plan.readbackDescriptorOffset, 64, present.ownerGpu, present.byteSize))
			return false;
		if (!WriteBindingEntry(heap, surface.byteSize,
				plan.operations[last].bindingTableOffset,
				plan.sampledBindingTableIndex, plan.sampledTextureDescriptorOffset))
			return false;
		WriteStagedSurface(heap + plan.attachmentDescriptorOffset,
			targets[staged.ClearIndex()].SurfaceStateBytes(), scene.ownerGpu);
		WriteStagedSurface(heap + plan.sceneDrawDescriptorOffset,
			targets[staged.TriangleIndex()].SurfaceStateBytes(), scene.ownerGpu);
		WriteStagedSurface(heap + plan.presentClearDescriptorOffset,
			targets[staged.SecondClearIndex()].SurfaceStateBytes(), present.ownerGpu);
		if (!Validator::ValidateRelocatedTargetDescriptor(targets[staged.ClearIndex()],
				heap + plan.attachmentDescriptorOffset, 64, scene.ownerGpu, scene.byteSize)
			|| !Validator::ValidateRelocatedTargetDescriptor(targets[staged.TriangleIndex()],
				heap + plan.sceneDrawDescriptorOffset, 64, scene.ownerGpu, scene.byteSize)
			|| !Validator::ValidateRelocatedTargetDescriptor(targets[staged.SecondClearIndex()],
				heap + plan.presentClearDescriptorOffset, 64, present.ownerGpu, present.byteSize)
			|| !BuildStagedSampler(staged.operations[last], sampledView,
				plan.operations[last], dyn, false))
			return false;
		if (plan.sceneInputSampled.enabled
			&& !BuildStagedSampler(staged.operations[staged.TriangleIndex()],
				*sceneInputView, plan.operations[staged.TriangleIndex()], dyn, false))
			return false;
		if (hasReadback) {
			const auto& linear = StagedRange(image, plan.linearReadback);
			const uint8_t* sampledPresent = StagedTwoPassPresentSurfaceBytes(*readbackView, targets[staged.SecondClearIndex()]);
			const uint8_t* samplerBytes = NULL;
			const uint8_t* borderBytes = NULL;
			const auto& pair = readbackView->output->pairs[0];
			const auto* samplerRecord = SampleRecord(*readbackView, pair.samplerStateRecord,
				SampledResolver::kSamplerStateRange, 0,
				SamplerPolicy::kSamplerStateBytes, samplerBytes);
			const auto* borderRecord = SampleRecord(*readbackView, pair.borderStateRecord,
				SampledResolver::kBorderStateRange, 0,
				SamplerPolicy::kBorderColorStateBytes, borderBytes);
			if (sampledPresent == NULL || samplerRecord == NULL || borderRecord == NULL
				|| memcmp(sampledPresent, plan.sampledPresentBytes,
					SurfacePolicy::kRenderSurfaceStateBytes) != 0
				|| memcmp(samplerBytes, plan.readbackSampler.samplerBytes,
					SamplerPolicy::kSamplerStateBytes) != 0
				|| memcmp(borderBytes, plan.readbackSampler.borderBytes,
					SamplerPolicy::kBorderColorStateBytes) != 0
				|| samplerRecord->address != plan.readbackSampler.samplerSourceGpu
				|| borderRecord->address != plan.readbackSampler.borderSourceGpu
				|| !SameSampleOwner(samplerRecord->owner,
					plan.readbackSampler.samplerOwner)
				|| !SameSampleOwner(borderRecord->owner,
					plan.readbackSampler.borderOwner))
				return false;
			WriteStagedSurface(heap + plan.linearReadbackDescriptorOffset,
				targets[staged.ReadbackIndex()].SurfaceStateBytes(), linear.ownerGpu);
			WriteStagedSurface(heap + plan.sampledPresentDescriptorOffset,
				sampledPresent, present.ownerGpu);
			if (!Validator::ValidateRelocatedTargetDescriptor(targets[staged.ReadbackIndex()],
					heap + plan.linearReadbackDescriptorOffset, 64, linear.ownerGpu, linear.byteSize)
				|| !Validator::ValidateRelocatedTargetDescriptor(targets[staged.SecondClearIndex()],
					heap + plan.sampledPresentDescriptorOffset, 64, present.ownerGpu,
					present.byteSize)
				|| !BuildStagedSampler(staged.operations[staged.ReadbackIndex()], *readbackView,
					plan.operations[staged.ReadbackIndex()], dyn, true)
				|| !WriteBindingEntry(heap, surface.byteSize,
					plan.operations[staged.ReadbackIndex()].bindingTableOffset, 1,
					plan.sampledPresentDescriptorOffset))
				return false;
		}

		for (size_t i = 0; i < staged.count; ++i) {
			const auto& op = plan.operations[i];
			const uint32_t target = op.targetDescriptorOffset;
			if (i >= staged.TriangleIndex() && i <= staged.LastSceneDrawIndex()) {
				WriteStagedSurface(heap + target, targets[i].SurfaceStateBytes(), scene.ownerGpu);
				if (!Validator::ValidateRelocatedTargetDescriptor(targets[i], heap + target,
						64, scene.ownerGpu, scene.byteSize))
					return false;
			}
			if (!(staged.sceneDepthClear && i == 0)
				&& !WriteBindingEntry(heap, surface.byteSize, op.bindingTableOffset,
					targets[i].BindingTableIndex(), target))
				return false;
			if (plan.sceneInputSampled.enabled
				&& i == staged.TriangleIndex()
				&& !WriteBindingEntry(heap, surface.byteSize, op.bindingTableOffset,
					plan.sceneInputSampled.pairs[0].bindingTableIndex,
					plan.sceneInputTextureDescriptorOffset))
				return false;
			for (size_t j = 0; j < DrawDynamicPolicy::kCount; ++j) {
				const auto& ref = staged.operations[i].dynamicState.references[j];
				if (!ref.location.valid)
					continue;
				const auto kind = (DrawDynamicPolicy::Kind)j;
				const auto spec = DrawDynamicPolicy::Describe(kind);
				uint8_t* output = dyn + op.dynamicOffsets[j];
				bool copied = false;
				for (size_t priorOp = 0; priorOp <= i && !copied; ++priorOp) {
					const size_t kindLimit = priorOp == i ? j
						: (size_t)DrawDynamicPolicy::kCount;
					for (size_t priorKind = 0; priorKind < kindLimit; ++priorKind) {
						const auto& previous = staged.operations[priorOp].dynamicState.references[priorKind];
						if (previous.location.valid && previous.address == ref.address
							&& DrawDynamicPolicy::Describe((DrawDynamicPolicy::Kind)priorKind).bytes == spec.bytes) {
							if (op.dynamicOffsets[j]
								!= plan.operations[priorOp].dynamicOffsets[priorKind])
								return false;
							copied = true;
							break;
						}
					}
				}
				if ((!copied && !copy(context, ref.address, spec.bytes, output))
					|| !DrawDynamicPolicy::ValidateForDraw(kind, output, spec.bytes,
						staged.operations[i].psBlendKnown, staged.operations[i].psBlend))
					return false;
			}
			for (size_t stage = 0; stage < 2; ++stage) {
				const auto& push = staged.operations[i].pushConstants[stage];
				for (size_t slot = 0; slot < Analyzer::PushConstantPolicy::kSlotCount; ++slot) {
					const auto& range = push.packet.ranges[slot];
					if (!push.valid || range.bytes == 0)
						continue;
					bool copied = false;
					for (size_t priorOp = 0; priorOp <= i && !copied; ++priorOp) {
						const size_t stageLimit = priorOp == i ? stage + 1 : 2;
						for (size_t priorStage = 0; priorStage < stageLimit && !copied; ++priorStage) {
							const auto& prior = staged.operations[priorOp].pushConstants[priorStage];
							if (!prior.valid)
								continue;
							const size_t slotLimit = priorOp == i && priorStage == stage
								? slot : Analyzer::PushConstantPolicy::kSlotCount;
							for (size_t priorSlot = 0; priorSlot < slotLimit; ++priorSlot) {
								const auto& previous = prior.packet.ranges[priorSlot];
								if (previous.bytes == range.bytes
									&& previous.address == range.address) {
									if (op.pushOffsets[stage][slot]
										!= plan.operations[priorOp].pushOffsets[priorStage][priorSlot])
										return false;
									copied = true;
									break;
								}
							}
						}
					}
					if (!copied && !copy(context, range.address, range.bytes,
						dyn + op.pushOffsets[stage][slot]))
						return false;
				}
			}
		}
		return true;
	}

	static bool RelocateStagedCommand(uint32_t* command, const uint32_t* frozen, const OwnerImage& image,
		const StagedDrawPlan& plan, const Analyzer::StagedDrawAnalysis& staged)
	{
		const size_t bytes = image.commandBytes;
		if (frozen == NULL || command == frozen || bytes == 0 || bytes > kMaxCommandBytes)
			return false;
		StagedCommandPatches patches(frozen, command, bytes);
		if (patches.applied == NULL)
			return false;
		const auto& root = staged.operations[0];
		const auto& locations = root.sourceLocations;
		const auto& sba = root.stateBaseAddress;
		const auto& surface = StagedRange(image, plan.surfaceHeap);
		const auto& dynamic = StagedRange(image, plan.dynamicHeap);
		const uint32_t instructionPages = staged.twoPass
			? StagedInstructionHeapUnits(image, plan)
			: (uint32_t)((plan.spans[plan.operations[
				StagedReadbackOperation(staged)].fragmentProgram].imageOffset
				+ plan.spans[plan.operations[StagedReadbackOperation(staged)].fragmentProgram].mappingBytes) >> 12);
		if (instructionPages == 0
			|| !PatchSba(command, bytes, locations.sbaInstruction, sba.values.instruction.address, image.gpuBase)
			|| !PatchSba(command, bytes, locations.sbaSurface, sba.values.surfaceState.address, surface.ownerGpu)
			|| !PatchSba(command, bytes, locations.sbaDynamicState, sba.values.dynamicState.address, dynamic.ownerGpu)
			|| !PatchStateHeapSize(command, bytes, locations.sbaInstructionSize,
				sba.values.instructionSizeUnits, instructionPages)
			|| !PatchStateHeapSize(command, bytes, locations.sbaDynamicStateSize,
				sba.values.dynamicStateSizeUnits, (uint32_t)(dynamic.mappingBytes >> 12)))
			return false;
		if (staged.cpsPointer.valid && !patches.Word(staged.cpsPointer,
				staged.cpsOffset, plan.cpsOffset))
			return false;
		for (size_t i = 0; i < staged.count; ++i) {
			const auto& draw = staged.operations[i];
			const auto& sites = draw.sourceLocations;
			const auto& operation = plan.operations[i];
			const auto& stages = draw.renderStages;
			const bool depthClear = staged.sceneDepthClear && i == 0;
			if ((!depthClear && !patches.Relative(ActivePixelKernelLocation(draw),
					StagedRange(image, operation.fragmentProgram).ownerGpu - image.gpuBase, ActivePixelKernelOffset(stages.pixel)))
				|| !patches.Table(sites.vertexBindingTablePointer,
					stages.vertex.bindingTablePointerOffset, 0)
				|| !patches.Table(sites.pixelBindingTablePointer,
					stages.pixel.bindingTablePointerOffset, operation.bindingTableOffset))
				return false;
			if (operation.vertexProgram != 0) {
				const auto& vertex = StagedRange(image, operation.vertexProgram);
				if (!patches.Relative(sites.vertexKernelPointer,
						vertex.ownerGpu - image.gpuBase, stages.vertex.kernelStartPointer))
					return false;
			}
			if (operation.samplerOffset != 0 && ((stages.pixel.samplerStatePointerOffset & 31) != 0
				|| (operation.samplerOffset & 31) != 0 || !patches.Word(sites.pixelSamplerPointer,
					stages.pixel.samplerStatePointerOffset, operation.samplerOffset)))
				return false;
			for (size_t j = 0; j < DrawDynamicPolicy::kCount; ++j) {
				const auto& ref = draw.dynamicState.references[j];
				if (!ref.location.valid)
					continue;
				const auto spec = DrawDynamicPolicy::Describe((DrawDynamicPolicy::Kind)j);
				const uint32_t replacement = operation.dynamicOffsets[j] | spec.flags;
				bool alreadyPatched = false;
				for (size_t priorOp = 0; priorOp <= i && !alreadyPatched; ++priorOp) {
				const size_t kindLimit = priorOp == i ? j : (size_t)DrawDynamicPolicy::kCount;
				for (size_t priorKind = 0; priorKind < kindLimit; ++priorKind) {
					const auto& prior = staged.operations[priorOp]
						.dynamicState.references[priorKind];
					if (!prior.location.valid || !SameLocation(prior.location, ref.location))
						continue;
					const auto priorSpec = DrawDynamicPolicy::Describe(
						(DrawDynamicPolicy::Kind)priorKind);
					if (prior.encodedPointer != ref.encodedPointer
						|| (plan.operations[priorOp].dynamicOffsets[priorKind]
							| priorSpec.flags) != replacement
						|| !ValidLocation(ref.location, bytes, 1)
						|| command[ref.location.dwordOffset] != replacement)
						return false;
					alreadyPatched = true;
					break;
				}
				}
				if (!alreadyPatched && !patches.Word(ref.location,
						ref.encodedPointer, replacement))
					return false;
			}
			for (size_t j = 0; j < draw.fetchRangeCount; ++j) {
				const auto* source = FindVertexBuffer(draw, draw.fetchRanges[j].binding);
				const auto& range = StagedRange(image, operation.vertexFetch[j]);
				if (source == NULL || !patches.Address(source->pointerLocation,
						source->gpuAddress, range.ownerGpu)
					|| !patches.Word(source->sizeLocation,
						(uint32_t)source->byteSize, (uint32_t)range.byteSize))
					return false;
			}
			for (size_t stage = 0; stage < 2; ++stage) {
				const auto& push = draw.pushConstants[stage];
				if (!push.valid)
					continue;
				for (size_t slot = 0; slot < Analyzer::PushConstantPolicy::kSlotCount; ++slot) {
					const auto& range = push.packet.ranges[slot];
					if (range.bytes == 0)
						continue;
					Analyzer::SourceLocation addressLocation = push.packetLocation;
					const size_t addressOffset = 3 + 2 * slot;
					if (addressLocation.segmentIndex != 0
						|| addressLocation.dwordOffset > SIZE_MAX - addressOffset)
						return false;
					addressLocation.dwordOffset += addressOffset;
					const auto& dynamic = StagedRange(image, plan.dynamicHeap);
					if (!patches.Address(addressLocation, range.address,
						dynamic.ownerGpu + operation.pushOffsets[stage][slot]))
						return false;
				}
			}
			if (operation.indexBuffer != 0) {
				const auto& index = StagedRange(image, operation.indexBuffer);
				if (!patches.Address(draw.indexBuffer.addressLocation,
						draw.indexBuffer.buffer.gpuAddress, index.ownerGpu)
					|| !patches.Word(draw.indexBuffer.sizeLocation,
						(uint32_t)draw.indexBuffer.buffer.byteSize, (uint32_t)index.byteSize)
					|| !patches.Word(draw.firstIndexLocation, draw.directDraw.firstIndex, 0))
					return false;
			}
		}
		const auto& scratch = StagedRange(image, plan.scratch);
		for (size_t i = 0; i < staged.scratchWrites.count; ++i) {
			if (!patches.Address(staged.scratchWrites.destinations[i],
					staged.scratchWrites.address, scratch.ownerGpu))
				return false;
		}
		return true;
	}

	static bool RelocatePairedReadbackCommand(uint32_t* command,
		const uint32_t* frozen, const OwnerImage& image,
		const PairedReadbackPlan& plan,
		const Analyzer::StagedDrawAnalysis& staged)
	{
		const size_t bytes = image.commandBytes;
		if (frozen == NULL || command == frozen || bytes == 0
			|| bytes > kMaxCommandBytes || staged.count != 2)
			return false;
		StagedCommandPatches patches(frozen, command, bytes);
		if (patches.applied == NULL)
			return false;
		const auto& root = staged.operations[0];
		const auto& rootSba = root.stateBaseAddress;
		const ResourceRange& surface = StagedRange(image, plan.surfaceHeap);
		const ResourceRange& dynamic = StagedRange(image, plan.dynamicHeap);
		uint32_t instructionPages = 0;
		for (size_t i = 0; i < 2; ++i) {
			const ResourceRange& fragment = StagedRange(image,
				plan.operations[i].fragmentProgram);
			if (fragment.kind != kFragmentShader || fragment.ownerGpu < image.gpuBase)
				return false;
			const uint64_t end = fragment.ownerGpu - image.gpuBase
				+ fragment.mappingBytes;
			if (end > SIZE_MAX || (end >> 12) > UINT32_MAX)
				return false;
			if ((uint32_t)(end >> 12) > instructionPages)
				instructionPages = (uint32_t)(end >> 12);
		}
		if (instructionPages == 0
			|| !PatchSba(command, bytes, root.sourceLocations.sbaInstruction,
				rootSba.values.instruction.address, image.gpuBase)
			|| !PatchSba(command, bytes, root.sourceLocations.sbaSurface,
				rootSba.values.surfaceState.address, surface.ownerGpu)
			|| !PatchSba(command, bytes, root.sourceLocations.sbaDynamicState,
				rootSba.values.dynamicState.address, dynamic.ownerGpu)
			|| !PatchStateHeapSize(command, bytes,
				root.sourceLocations.sbaInstructionSize,
				rootSba.values.instructionSizeUnits, instructionPages)
			|| !PatchStateHeapSize(command, bytes,
				root.sourceLocations.sbaDynamicStateSize,
				rootSba.values.dynamicStateSizeUnits,
				(uint32_t)(dynamic.mappingBytes >> 12)))
			return false;
		if (staged.cpsPointer.valid && !patches.Word(staged.cpsPointer,
				staged.cpsOffset, plan.cpsOffset))
			return false;
		for (size_t i = 0; i < 2; ++i) {
			const auto& draw = staged.operations[i];
			const auto& sites = draw.sourceLocations;
			const auto& operation = plan.operations[i];
			const auto& stages = draw.renderStages;
			const auto& fragment = StagedRange(image, operation.fragmentProgram);
			if (!patches.Relative(ActivePixelKernelLocation(draw),
					fragment.ownerGpu - image.gpuBase,
					ActivePixelKernelOffset(stages.pixel))
				|| !patches.Table(sites.pixelBindingTablePointer,
					stages.pixel.bindingTablePointerOffset,
					operation.bindingTableOffset))
				return false;
			if (sites.vertexBindingTablePointer.valid) {
				if (!patches.Table(sites.vertexBindingTablePointer,
						stages.vertex.bindingTablePointerOffset,
						operation.bindingTableOffset))
					return false;
			}
			if (operation.samplerOffset == 0
				|| !patches.Word(sites.pixelSamplerPointer,
					stages.pixel.samplerStatePointerOffset,
					operation.samplerOffset))
				return false;
			for (size_t j = 0; j < DrawDynamicPolicy::kCount; ++j) {
				const auto& ref = draw.dynamicState.references[j];
				if (!ref.location.valid)
					continue;
				const uint32_t replacement = operation.dynamicOffsets[j]
					| DrawDynamicPolicy::Describe((DrawDynamicPolicy::Kind)j).flags;
				bool alreadyPatched = false;
				for (size_t priorOp = 0; priorOp <= i && !alreadyPatched; ++priorOp) {
					const size_t kindLimit = priorOp == i ? j
						: (size_t)DrawDynamicPolicy::kCount;
					for (size_t priorKind = 0; priorKind < kindLimit; ++priorKind) {
						const auto& prior = staged.operations[priorOp]
							.dynamicState.references[priorKind];
						if (!prior.location.valid || !SameLocation(prior.location,
								ref.location))
							continue;
						if (plan.operations[priorOp].dynamicOffsets[priorKind]
							!= operation.dynamicOffsets[j]
							|| !patches.Matches(ref.location.dwordOffset, replacement))
							return false;
						alreadyPatched = true;
						break;
					}
				}
				if (!alreadyPatched && !patches.Word(ref.location,
						ref.encodedPointer, replacement))
					return false;
			}
			for (size_t j = 0; j < draw.fetchRangeCount; ++j) {
				const auto* source = FindVertexBuffer(draw,
					draw.fetchRanges[j].binding);
				const ResourceRange& fetch = StagedRange(image,
					operation.vertexFetch[j]);
				if (source == NULL || fetch.kind != kVertexFetch
					|| !patches.Address(source->pointerLocation,
						source->gpuAddress, fetch.ownerGpu)
					|| !patches.Word(source->sizeLocation,
						(uint32_t)source->byteSize, (uint32_t)fetch.byteSize))
					return false;
			}
		}
		const ResourceRange& scratch = StagedRange(image, plan.scratch);
		for (size_t i = 0; i < staged.scratchWrites.count; ++i) {
			if (!patches.Address(staged.scratchWrites.destinations[i],
					staged.scratchWrites.address, scratch.ownerGpu))
				return false;
		}
		return true;
	}

	template<typename Plan>
	static bool PlanStagedFetches(Plan& plan, StagedOperationPlan& operation,
		const Analyzer::DrawStateSnapshot& draw, size_t& cursor, bool reuseExact = false)
	{
		if (draw.indexed) {
			Geometry::IndexSnapshotRange checked = {};
			if (!draw.indexBuffer.valid || !draw.firstIndexLocation.valid
				|| Geometry::GetIndexSnapshotRange(draw.directDraw, &draw.indexBuffer.buffer,
					checked) != Geometry::Success
				|| checked.gpuAddress != draw.indexRange.gpuAddress
				|| checked.byteSize != draw.indexRange.byteSize || checked.byteSize == 0)
				return false;
			if (reuseExact) {
				if (!AddOrReusePlannedSpan(plan, checked.gpuAddress, checked.byteSize,
						checked.byteSize, false, kIndexBuffer, 4096, cursor,
						operation.indexBuffer))
					return false;
			} else {
				operation.indexBuffer = (uint8_t)plan.spanCount;
				if (!AddPlannedSpan(plan, checked.gpuAddress, checked.byteSize,
						checked.byteSize, false, kIndexBuffer, 4096, cursor))
					return false;
			}
		}
		for (size_t i = 0; i < draw.fetchRangeCount; ++i) {
			const auto& fetch = draw.fetchRanges[i];
			const auto* source = FindVertexBuffer(draw, fetch.binding);
			if (source == NULL || fetch.gpuAddress < source->gpuAddress || fetch.byteSize == 0)
				return false;
			const uint64_t prefix = fetch.gpuAddress - source->gpuAddress;
			if (prefix > source->byteSize || fetch.byteSize > source->byteSize - prefix
				|| prefix + fetch.byteSize > UINT32_MAX)
				return false;
			const size_t bytes = (size_t)prefix + fetch.byteSize;
			if (reuseExact) {
				if (!AddOrReusePlannedSpan(plan, source->gpuAddress, bytes, bytes,
						false, kVertexFetch, 4096, cursor, operation.vertexFetch[i]))
					return false;
			} else {
				operation.vertexFetch[i] = (uint8_t)plan.spanCount;
				if (!AddPlannedSpan(plan, source->gpuAddress, bytes, bytes,
						false, kVertexFetch, 4096, cursor))
					return false;
			}
		}
		return true;
	}

	static Result ClearStagedPlanAndFail(StagedDrawPlan& plan, Result result)
	{
		plan = {};
		return result;
	}

	static Result ClearPairedReadbackPlanAndFail(PairedReadbackPlan& plan,
		Result result)
	{
		plan = {};
		return result;
	}

	template<typename Plan>
	static bool AddOrReusePlannedSpan(Plan& plan, uint64_t sourceGpu,
		size_t sourceBytes, size_t logicalBytes, bool gpuWrites,
		ResourceKind kind, size_t alignment, size_t& cursor, uint8_t& index)
	{
		if (sourceBytes != 0 && !gpuWrites) {
			for (size_t i = 1; i < plan.spanCount; ++i) {
				const PlannedSpan& existing = plan.spans[i];
				if (!existing.gpuWrites && existing.kind == kind
					&& existing.sourceGpu == sourceGpu
					&& existing.sourceBytes == sourceBytes
					&& existing.logicalBytes == logicalBytes) {
					index = (uint8_t)i;
					return true;
				}
			}
		}
		if (!AddPlannedSpan(plan, sourceGpu, sourceBytes, logicalBytes,
			gpuWrites, kind, alignment, cursor) || plan.spanCount > UINT8_MAX)
			return false;
		index = (uint8_t)(plan.spanCount - 1);
		return true;
	}

	template<typename Plan>
	static bool AddPlannedSpan(Plan& plan, uint64_t sourceGpu,
		size_t sourceBytes, size_t logicalBytes, bool gpuWrites,
		ResourceKind kind, size_t alignment, size_t& cursor)
	{
		if (plan.spanCount >= kMaxResources || logicalBytes == 0
			|| sourceBytes > logicalBytes
			|| (sourceBytes != 0 && !ValidGpuRange(sourceGpu, sourceBytes))
			|| (sourceBytes == 0 && sourceGpu != 0)
			|| alignment == 0 || (alignment & (alignment - 1)) != 0
			|| !Align(cursor, alignment, cursor))
			return false;
		PlannedSpan span = {};
		span.imageOffset = cursor;
		span.logicalBytes = logicalBytes;
		if (!Align(logicalBytes, 4096, span.mappingBytes)
			|| span.mappingBytes > SIZE_MAX - cursor)
			return false;
		span.gpuWrites = gpuWrites;
		span.kind = kind;
		span.sourceGpu = sourceGpu;
		span.sourceBytes = sourceBytes;
		plan.spans[plan.spanCount++] = span;
		cursor += span.mappingBytes;
		return true;
	}

	template<typename Plan>
	static bool AddAlignedPlannedSpan(Plan& plan, uint64_t sourceGpu,
		size_t sourceBytes, size_t logicalBytes, bool gpuWrites,
		ResourceKind kind, size_t alignment, size_t& cursor)
	{
		size_t aligned = 0;
		if (alignment == 0 || (alignment & (alignment - 1)) != 0
			|| !Align(cursor, alignment, aligned))
			return false;
		if (aligned != cursor && !AddPlannedSpan(plan, 0, 0,
				aligned - cursor, false, kOwnerPadding, 4096, cursor))
			return false;
		return AddPlannedSpan(plan, sourceGpu, sourceBytes, logicalBytes,
			gpuWrites, kind, alignment, cursor);
	}

	template<typename Plan>
	static bool PlanSourcesDisjoint(const Plan& plan)
	{
		for (size_t i = 0; i < plan.spanCount; ++i) {
			const PlannedSpan& span = plan.spans[i];
			if (span.sourceBytes == 0)
				continue;
			for (size_t j = 0; j < i; ++j) {
				const PlannedSpan& previous = plan.spans[j];
				if (previous.sourceBytes == 0)
					continue;
				if (RangesOverlap(span.sourceGpu, span.sourceBytes,
						previous.sourceGpu, previous.sourceBytes))
					return false;
			}
		}
		return true;
	}

	static bool SameLocation(const Analyzer::SourceLocation& left,
		const Analyzer::SourceLocation& right)
	{
		return left.valid == right.valid
			&& (!left.valid || (left.segmentIndex == right.segmentIndex
				&& left.dwordOffset == right.dwordOffset));
	}

	static bool SameLocations(const Analyzer::SourceLocations& left,
		const Analyzer::SourceLocations& right)
	{
		if (!SameLocation(left.sbaSurface, right.sbaSurface)
			|| !SameLocation(left.sbaDynamicState, right.sbaDynamicState)
			|| !SameLocation(left.sbaDynamicStateSize,
				right.sbaDynamicStateSize)
			|| !SameLocation(left.sbaInstructionSize, right.sbaInstructionSize)
			|| !SameLocation(left.sbaInstruction, right.sbaInstruction)
			|| !SameLocation(left.vertexKernelPointer,
				right.vertexKernelPointer)
			|| !SameLocation(left.vertexBindingTablePointer,
				right.vertexBindingTablePointer)
			|| !SameLocation(left.pixelBindingTablePointer,
					right.pixelBindingTablePointer)
				|| !SameLocation(left.vertexSamplerPointer,
					right.vertexSamplerPointer)
				|| !SameLocation(left.pixelSamplerPointer,
					right.pixelSamplerPointer))
			return false;
		for (size_t i = 0; i < 3; ++i) {
			if (!SameLocation(left.pixelKernelPointer[i],
					right.pixelKernelPointer[i]))
				return false;
		}
		return true;
	}

	static bool SameSbeState(const Analyzer::RenderStageState::SbeState& left,
		const Analyzer::RenderStageState::SbeState& right)
	{
		return left.stateKnown == right.stateKnown
			&& left.primitiveIdOverrideAttributeSelect
				== right.primitiveIdOverrideAttributeSelect
			&& left.primitiveIdOverrideComponentMask
				== right.primitiveIdOverrideComponentMask
			&& left.vertexUrbEntryReadOffset == right.vertexUrbEntryReadOffset
			&& left.vertexUrbEntryReadLength == right.vertexUrbEntryReadLength
			&& left.outputAttributeCount == right.outputAttributeCount
			&& left.attributeSwizzleEnable == right.attributeSwizzleEnable
			&& left.forceVertexUrbEntryReadOffset
				== right.forceVertexUrbEntryReadOffset
			&& left.forceVertexUrbEntryReadLength
				== right.forceVertexUrbEntryReadLength
			&& left.pointSpriteTextureCoordinateEnable
				== right.pointSpriteTextureCoordinateEnable
			&& left.constantInterpolationEnable
				== right.constantInterpolationEnable
			&& left.activeComponentFormats == right.activeComponentFormats;
	}

	static bool SameSbeSwizState(
		const Analyzer::RenderStageState::SbeSwizState& left,
		const Analyzer::RenderStageState::SbeSwizState& right)
	{
		return left.stateKnown == right.stateKnown
			&& memcmp(left.attributes, right.attributes, sizeof(left.attributes)) == 0
			&& memcmp(left.wrapShortestEnables, right.wrapShortestEnables,
				sizeof(left.wrapShortestEnables)) == 0;
	}

	static bool MatchPlannedSpan(const DrawPlan& plan, size_t& index,
		size_t& cursor, uint64_t sourceGpu, size_t sourceBytes,
		size_t logicalBytes, bool gpuWrites, ResourceKind kind,
		size_t alignment, const Analyzer::SourceLocation& pointerLocation = {},
		const Analyzer::SourceLocation& sizeLocation = {},
		uint32_t sourceSizeValue = 0, uint32_t vertexBinding = 0)
	{
		if (index >= plan.spanCount || !Align(cursor, alignment, cursor))
			return false;
		const PlannedSpan& span = plan.spans[index++];
		size_t mappingBytes;
		if (!Align(logicalBytes, 4096, mappingBytes))
			return false;
		const bool match = span.imageOffset == cursor
			&& span.logicalBytes == logicalBytes
			&& span.mappingBytes == mappingBytes
			&& span.gpuWrites == gpuWrites && span.kind == kind
			&& span.sourceGpu == sourceGpu && span.sourceBytes == sourceBytes
			&& SameLocation(span.pointerLocation, pointerLocation)
			&& SameLocation(span.sizeLocation, sizeLocation)
			&& span.sourceSizeValue == sourceSizeValue
			&& span.vertexBinding == vertexBinding;
		if (!match || mappingBytes > SIZE_MAX - cursor)
			return false;
		cursor += mappingBytes;
		return true;
	}

	static bool PlanMatches(const DrawPlan& plan, uint64_t sourceCommandGpu,
		size_t commandBytes, size_t segmentCount,
		const Analyzer::Analysis& analysis, const ShaderSpan& vertexShader,
		const ShaderSpan& fragmentShader,
		const IntelN100Gen12RenderTargetValidator::Metadata& target,
		const SampledResourceView& sampledView, SampledSnapshot& sampled)
	{
		DrawDynamicLayout dynamic = {};
		const uint64_t targetAlignment64 = target.RenderFootprint().BaseAlignment();
		if (targetAlignment64 > SIZE_MAX)
			return false;
		if (!BuildSampledSnapshot(analysis.drawState, analysis.rectangleCopy.valid,
				vertexShader, fragmentShader,
			target, sampledView, sampled)
			|| memcmp(&plan.sampled, &sampled, sizeof(sampled)) != 0
			|| !LayoutDrawDynamicState(analysis.drawState, plan.fragmentOnly, sampled.dynamicBlockBytes,
				dynamic)
			|| plan.dynamic.bytes != dynamic.bytes
			|| memcmp(plan.dynamic.offsets, dynamic.offsets,
				sizeof(dynamic.offsets)) != 0
			|| memcmp(plan.dynamic.pushOffsets, dynamic.pushOffsets,
				sizeof(dynamic.pushOffsets)) != 0)
			return false;
		if (!ValidDrawProof(analysis, vertexShader, fragmentShader, target,
				commandBytes, segmentCount, sampled.enabled)
			|| plan.sourceCommandGpu != sourceCommandGpu
			|| plan.commandBytes != commandBytes || plan.segmentCount != segmentCount
			|| plan.instructionBase != analysis.drawState.stateBaseAddress.values
				.instruction.address
			|| plan.surfaceBase != analysis.drawState.stateBaseAddress.values
				.surfaceState.address
			|| plan.fragmentOnly != (analysis.drawState.rectangleClear || analysis.rectangleCopy.valid)
			|| plan.vertexKernel != vertexShader.gpuAddress
			|| plan.fragmentKernel != fragmentShader.gpuAddress
			|| plan.tableAddress != target.BindingTableAddress()
			|| plan.surfaceAddress != target.SurfaceStateAddress()
			|| plan.targetAddress != target.RenderFootprint().BaseAddress()
			|| plan.targetBytes != target.RenderFootprint().MainImageBytes()
			|| plan.targetGpuAlignment != (size_t)targetAlignment64
			|| plan.bindingTableIndex != target.BindingTableIndex()
			|| !SameLocations(plan.sourceLocations,
				analysis.drawState.sourceLocations)
			|| plan.indexed != analysis.drawState.indexed
			|| !SameIndexBuffer(plan.indexBuffer,
				analysis.drawState.indexBuffer)
			|| !SameDraw(plan.directDraw, analysis.drawState.directDraw)
			|| plan.indexRange.gpuAddress
				!= analysis.drawState.indexRange.gpuAddress
			|| plan.indexRange.byteSize
				!= analysis.drawState.indexRange.byteSize
			|| !SameLocation(plan.firstIndexLocation,
				analysis.drawState.firstIndexLocation)
			|| memcmp(plan.entryBytes, target.BindingTableEntryBytes(),
				sizeof(plan.entryBytes)) != 0
			|| memcmp(plan.surfaceBytes, target.SurfaceStateBytes(),
				sizeof(plan.surfaceBytes)) != 0
			|| plan.spanCount == 0 || plan.spanCount > kMaxResources)
			return false;

		size_t index = 0;
		size_t cursor = 0;
		if (!MatchPlannedSpan(plan, index, cursor, sourceCommandGpu,
				commandBytes, commandBytes, false, kCommand, 4096))
			return false;
		if (plan.commandMappingBytes != plan.spans[0].mappingBytes
			|| (!plan.fragmentOnly
				&& !MatchPlannedSpan(plan, index, cursor, vertexShader.gpuAddress,
				vertexShader.byteSize, vertexShader.byteSize, false,
				kVertexShader, 4096))
			|| !MatchPlannedSpan(plan, index, cursor,
				fragmentShader.gpuAddress, fragmentShader.byteSize,
				fragmentShader.byteSize, false, kFragmentShader, 4096))
			return false;
		const Analyzer::DrawStateSnapshot& draw = analysis.drawState;
		if (draw.indexed
			&& !MatchPlannedSpan(plan, index, cursor,
				draw.indexRange.gpuAddress, draw.indexRange.byteSize,
				draw.indexRange.byteSize, false, kIndexBuffer,
				draw.indexBuffer.buffer.indexSize,
				draw.indexBuffer.addressLocation,
				draw.indexBuffer.sizeLocation,
				(uint32_t)draw.indexBuffer.buffer.byteSize))
			return false;
		for (size_t i = 0; i < draw.fetchRangeCount; ++i) {
			const Analyzer::Geometry::FetchRange& fetch = draw.fetchRanges[i];
			const Analyzer::VertexBufferSource* source = FindVertexBuffer(draw,
				fetch.binding);
			if (source == NULL || fetch.gpuAddress < source->gpuAddress)
				return false;
			uint64_t fetchEnd;
			uint64_t sourceEnd;
			if (!Add(fetch.gpuAddress, fetch.byteSize, fetchEnd)
				|| !Add(source->gpuAddress, source->byteSize, sourceEnd)
				|| fetchEnd > sourceEnd)
				return false;
			const size_t prefix = (size_t)(fetch.gpuAddress - source->gpuAddress);
			if (prefix > SIZE_MAX - fetch.byteSize)
				return false;
			const size_t copyBytes = prefix + fetch.byteSize;
			if (!MatchPlannedSpan(plan, index, cursor, source->gpuAddress,
					copyBytes, copyBytes, false, kVertexFetch, 4096,
					source->pointerLocation, source->sizeLocation,
					(uint32_t)source->byteSize, source->binding))
				return false;
		}
		if (sampled.enabled) {
			if (!MatchPlannedSpan(plan, index, cursor, 0, 0,
				sampled.surfaceBlockBytes, false, kSurfaceState, 4096)
				|| !MatchPlannedSpan(plan, index, cursor, 0, 0,
					plan.dynamic.bytes, false, kDynamicState, 4096))
				return false;
			for (size_t i = 0; i < sampled.payloadCount; ++i) {
				const SampledPayloadPlan& payload = sampled.payloads[i];
				if (!MatchPlannedSpan(plan, index, cursor,
					payload.sourceGpu, payload.byteSize, payload.byteSize,
					false, kSampledImage, 4096))
					return false;
			}
		} else {
			const size_t tableBytes =
				((size_t)target.BindingTableIndex() + 1) * sizeof(uint32_t);
			if (!MatchPlannedSpan(plan, index, cursor,
				target.BindingTableAddress(), sizeof(uint32_t), tableBytes,
				false, kBindingTable, 4096)
				|| !MatchPlannedSpan(plan, index, cursor,
					target.SurfaceStateAddress(),
					SurfacePolicy::kRenderSurfaceStateBytes,
					SurfacePolicy::kRenderSurfaceStateBytes,
					false, kSurfaceState, 4096))
				return false;
		}
		if (!sampled.enabled && plan.dynamic.bytes != 0
			&& !MatchPlannedSpan(plan, index, cursor, 0, 0,
				plan.dynamic.bytes, false, kDynamicState, 4096))
			return false;
		if (!MatchPlannedSpan(plan, index, cursor,
			target.RenderFootprint().BaseAddress(),
			(size_t)target.RenderFootprint().MainImageBytes(),
			(size_t)target.RenderFootprint().MainImageBytes(),
			true, kRenderTarget, 4096))
			return false;
		if (!ScratchDisjointFromTargetState(analysis.scratchWrites, target)
			|| !PlanSourcesDisjoint(plan)
			|| !SampledSourcesDisjoint(sampledView, plan)
			|| !DynamicSourcesDisjoint(analysis.drawState, target, sampledView, plan))
			return false;
		if (analysis.scratchWrites.count != 0
			&& !MatchPlannedSpan(plan, index, cursor,
				analysis.scratchWrites.address, sizeof(uint64_t), sizeof(uint64_t),
				true, kPostSyncScratch, 4096))
			return false;
		const PlannedSpan& last = plan.spans[plan.spanCount - 1];
		if (last.logicalBytes > SIZE_MAX - last.imageOffset)
			return false;
		return index == plan.spanCount && cursor == plan.imageMappingBytes
			&& plan.imageBytes == last.imageOffset + last.logicalBytes
			&& plan.imageBytes <= plan.imageMappingBytes;
	}

	template<typename Plan>
	static bool MatchesPlannedOutput(const Plan& plan,
		const OwnerImage& image, uint64_t ownerGpuAddress, size_t cursor)
	{
		if (image.commandMappingBytes != plan.commandMappingBytes
			|| cursor != plan.imageMappingBytes
			|| image.imageBytes != plan.imageBytes
			|| image.imageMappingBytes != cursor
			|| image.resourceCount + 1 != plan.spanCount)
			return false;
		for (size_t i = 0; i < image.resourceCount; ++i) {
			const ResourceRange& range = image.resources[i];
			const PlannedSpan& span = plan.spans[i + 1];
			if (range.ownerGpu != ownerGpuAddress + span.imageOffset
				|| range.byteSize != span.logicalBytes
				|| range.mappingBytes != span.mappingBytes
				|| range.gpuWrites != span.gpuWrites || range.kind != span.kind
				|| range.sourceGpu != span.sourceGpu
				|| range.sourceBytes != span.sourceBytes)
				return false;
		}
		return true;
	}

	static bool ExactNoSamplerShader(const ShaderSpan& shader,
		IntelN100Gen12ShaderEffectPolicy::Stage stage, uint8_t samplerPrefetchCount)
	{
		return shader.effects != NULL && shader.hasExactTrustedSpan
			&& shader.effects->stage == stage
			&& shader.effects->instructionCount != 0
			&& shader.effects->samplerSendCount == 0
			&& shader.effects->samplerIndexMask == 0
			&& samplerPrefetchCount == 0
			&& shader.byteSize != 0
			&& shader.byteSize
				<= IntelN100Gen12ShaderEffectPolicy::kMaxProgramBytes
			&& (shader.byteSize & 15) == 0
			&& ValidGpuRange(shader.gpuAddress, shader.byteSize);
	}

	static bool SameShaderEffects(
		const IntelN100Gen12ShaderEffectPolicy::Analysis& left,
		const IntelN100Gen12ShaderEffectPolicy::Analysis& right)
	{
		return left.stage == right.stage
			&& left.instructionCount == right.instructionCount
			&& left.samplerSendCount == right.samplerSendCount
			&& left.usesSamplerLoadLz == right.usesSamplerLoadLz
			&& left.samplerIndexMask == right.samplerIndexMask
			&& left.uniquePairCount == right.uniquePairCount
			&& left.bindingTableCount == right.bindingTableCount
			&& left.renderTargetWriteCount == right.renderTargetWriteCount
			&& left.renderTargetBindingMask == right.renderTargetBindingMask
			&& IntelN100Gen12ShaderEffectPolicy::SameVertexRawReadBindings(left, right)
			&& left.urbWriteCount == right.urbWriteCount
			&& left.urbEotWriteCount == right.urbEotWriteCount
			&& left.urbWriteEndBytes == right.urbWriteEndBytes
			&& left.urbDynamicSlotOffset == right.urbDynamicSlotOffset
			&& memcmp(left.samplerIndexMaskByBindingTable,
				right.samplerIndexMaskByBindingTable,
				sizeof(left.samplerIndexMaskByBindingTable)) == 0;
	}

	static size_t EnabledPixelVariants(
		const Analyzer::RenderStageState::PixelState& pixel)
	{
		size_t count = 0;
		for (size_t i = 0; i < 3; ++i)
			count += pixel.dispatchEnabled[i] ? 1 : 0;
		return count;
	}

	static uint64_t ActivePixelKernelOffset(
		const Analyzer::RenderStageState::PixelState& pixel)
	{
		for (size_t i = 0; i < 3; ++i) {
			if (pixel.dispatchEnabled[i])
				return pixel.kernelStartPointer[i];
		}
		return 0;
	}

	static const Analyzer::SourceLocation& ActivePixelKernelLocation(
		const Analyzer::DrawStateSnapshot& draw)
	{
		for (size_t i = 0; i < 3; ++i) {
			if (draw.renderStages.pixel.dispatchEnabled[i])
				return draw.sourceLocations.pixelKernelPointer[i];
		}
		return draw.sourceLocations.pixelKernelPointer[0];
	}

	static const Analyzer::VertexBufferSource* FindVertexBuffer(
		const Analyzer::DrawStateSnapshot& draw, uint32_t binding)
	{
		for (size_t i = 0; i < draw.vertexBufferCount; ++i) {
			if (draw.vertexBuffers[i].binding == binding)
				return &draw.vertexBuffers[i];
		}
		return NULL;
	}

	static const ResourceRange* FindResource(const OwnerImage& image,
		ResourceKind kind)
	{
		for (size_t i = 0; i < image.resourceCount; ++i) {
			if (image.resources[i].kind == kind)
				return &image.resources[i];
		}
		return NULL;
	}

	static bool SameDraw(const Geometry::Draw& left,
		const Geometry::Draw& right)
	{
		return left.indexed == right.indexed
			&& left.firstVertex == right.firstVertex
			&& left.vertexCount == right.vertexCount
			&& left.firstIndex == right.firstIndex
			&& left.indexCount == right.indexCount
			&& left.vertexOffset == right.vertexOffset;
	}

	static bool SameIndexBuffer(const Analyzer::IndexBufferSource& left,
		const Analyzer::IndexBufferSource& right)
	{
		return left.valid == right.valid
			&& (!left.valid || (left.buffer.gpuAddress == right.buffer.gpuAddress
				&& left.buffer.byteSize == right.buffer.byteSize
				&& left.buffer.indexSize == right.buffer.indexSize
				&& SameLocation(left.addressLocation, right.addressLocation)
				&& SameLocation(left.sizeLocation, right.sizeLocation)
				&& SameLocation(left.formatLocation, right.formatLocation)));
	}

	static bool PlanRange(OwnerImage& image, uint64_t sourceGpu,
		size_t sourceBytes, size_t byteSize, size_t alignment,
		bool gpuWrites, ResourceKind kind, uint64_t ownerGpuAddress,
		void* destination, size_t destinationCapacity, size_t& cursor)
	{
		if (image.resourceCount >= kMaxResources || sourceBytes == 0
			|| sourceBytes > byteSize || !ValidGpuRange(sourceGpu, sourceBytes)
			|| byteSize == 0 || alignment == 0
			|| (alignment & (alignment - 1)) != 0)
			return false;
		if (!Align(cursor, alignment, cursor) || cursor > destinationCapacity
			|| byteSize > destinationCapacity - cursor)
			return false;
		uint64_t ownerGpu;
		if (!Add(ownerGpuAddress, cursor, ownerGpu)
			|| !ValidGpuRange(ownerGpu, byteSize))
			return false;
		ResourceRange& range = image.resources[image.resourceCount++];
		range = {};
		range.ownerCpu = (uint8_t*)destination + cursor;
		range.ownerGpu = ownerGpu;
		range.byteSize = byteSize;
		if (!Align(byteSize, 4096, range.mappingBytes)
			|| range.mappingBytes > destinationCapacity - cursor)
			return false;
		range.gpuWrites = gpuWrites;
		range.kind = kind;
		range.sourceGpu = sourceGpu;
		range.sourceBytes = sourceBytes;
		cursor += range.mappingBytes;
		return true;
	}

	static bool PlanSyntheticRange(OwnerImage& image, size_t byteSize,
		size_t alignment, bool gpuWrites, ResourceKind kind,
		uint64_t ownerGpuAddress, void* destination, size_t destinationCapacity,
		size_t& cursor)
	{
		if (image.resourceCount >= kMaxResources || byteSize == 0
			|| alignment == 0 || (alignment & (alignment - 1)) != 0
			|| !Align(cursor, alignment, cursor) || cursor > destinationCapacity
			|| byteSize > destinationCapacity - cursor)
			return false;
		uint64_t ownerGpu;
		if (!Add(ownerGpuAddress, cursor, ownerGpu)
			|| !ValidGpuRange(ownerGpu, byteSize))
			return false;
		ResourceRange& range = image.resources[image.resourceCount++];
		range = {};
		range.ownerCpu = (uint8_t*)destination + cursor;
		range.ownerGpu = ownerGpu;
		range.byteSize = byteSize;
		if (!Align(byteSize, 4096, range.mappingBytes)
			|| range.mappingBytes > destinationCapacity - cursor)
			return false;
		range.gpuWrites = gpuWrites;
		range.kind = kind;
		cursor += range.mappingBytes;
		return true;
	}

	static bool RangesAreDisjoint(const OwnerImage& image,
		uint64_t sourceCommandGpu, size_t commandBytes,
		uint64_t ownerGpuAddress, size_t destinationCapacity)
	{
		for (size_t i = 0; i < image.resourceCount; ++i) {
			const ResourceRange& range = image.resources[i];
			if (range.sourceBytes == 0)
				continue;
			if (RangesOverlap(ownerGpuAddress, destinationCapacity,
					range.sourceGpu, range.sourceBytes)
				|| RangesOverlap(sourceCommandGpu, commandBytes,
					range.sourceGpu, range.sourceBytes))
				return false;
			for (size_t j = 0; j < i; ++j) {
				if (RangesOverlap(range.sourceGpu, range.sourceBytes,
						image.resources[j].sourceGpu,
						image.resources[j].sourceBytes))
					return false;
			}
		}
		return true;
	}

	static uint32_t StagedInstructionHeapUnits(const OwnerImage& image,
		const StagedDrawPlan& plan)
	{
		if (plan.spanCount > kMaxResources
			|| plan.imageMappingBytes > image.imageMappingBytes)
			return 0;
		size_t end = 0;
		for (size_t i = 0; i < plan.spanCount; ++i) {
			const PlannedSpan& span = plan.spans[i];
			if (span.kind != kVertexShader && span.kind != kFragmentShader)
				continue;
			if (span.imageOffset > SIZE_MAX - span.mappingBytes)
				return 0;
			const size_t spanEnd = span.imageOffset + span.mappingBytes;
			if (spanEnd > end)
				end = spanEnd;
		}
		const size_t pages = end >> kDynamicStateSizePageShift;
		return end != 0 && (end & ((1u << kDynamicStateSizePageShift) - 1)) == 0
			&& pages <= kDynamicStateSizeUnitsMask ? (uint32_t)pages : 0;
	}

	static uint32_t InstructionHeapUnits(const OwnerImage& image)
	{
		const ResourceRange* fragment = FindResource(image, kFragmentShader);
		if (fragment == NULL || fragment->ownerGpu < image.gpuBase)
			return 0;
		const uint64_t offset = fragment->ownerGpu - image.gpuBase;
		if (offset > image.imageMappingBytes
			|| fragment->mappingBytes > image.imageMappingBytes - offset)
			return 0;
		const uint64_t bytes = offset + fragment->mappingBytes;
		const uint64_t pages = bytes >> kDynamicStateSizePageShift;
		return pages <= kDynamicStateSizeUnitsMask ? (uint32_t)pages : 0;
	}

	static bool PatchSba(uint32_t* command, size_t commandBytes,
		const Analyzer::SourceLocation& location, uint64_t expected,
		uint64_t replacement)
	{
		if (!ValidLocation(location, commandBytes, 2)
			|| (replacement & UINT64_C(0xfff)) != 0
			|| ReadSbaAddress(command, location.dwordOffset) != expected)
			return false;
		WriteSbaAddress(command, location.dwordOffset, replacement);
		return true;
	}

	static bool DisableSbaBaseModify(uint32_t* command, size_t commandBytes,
		const Analyzer::SourceLocation& location, uint64_t expected)
	{
		if (command == NULL || !ValidLocation(location, commandBytes, 2)
			|| location.dwordOffset < 10
			|| command[location.dwordOffset - 10] != UINT32_C(0x61010014)
			|| ReadSbaAddress(command, location.dwordOffset) != expected
			|| (command[location.dwordOffset] & UINT32_C(1)) == 0)
			return false;
		command[location.dwordOffset] &= ~UINT32_C(1);
		return true;
	}

	static bool DisableSbaSizeModify(uint32_t* command, size_t commandBytes,
		const Analyzer::SourceLocation& location, uint32_t expectedUnits)
	{
		if (command == NULL || !ValidLocation(location, commandBytes, 1)
			|| location.dwordOffset < 15
			|| command[location.dwordOffset - 15] != UINT32_C(0x61010014)
			|| expectedUnits == 0
			|| command[location.dwordOffset]
				!= (expectedUnits << kDynamicStateSizePageShift) + UINT32_C(1))
			return false;
		command[location.dwordOffset] &= ~UINT32_C(1);
		return true;
	}

	static bool PatchRelative32(uint32_t* command, size_t commandBytes,
		const Analyzer::SourceLocation& location, uint64_t replacement,
		uint64_t expected)
	{
		if (!ValidLocation(location, commandBytes, 1)
			|| replacement > UINT32_MAX
			|| command[location.dwordOffset] != expected
			|| (replacement & 63) != 0)
			return false;
		command[location.dwordOffset] = (uint32_t)replacement;
		return true;
	}

	static bool PatchAbsolute64(uint32_t* command, size_t commandBytes,
		const Analyzer::SourceLocation& location, uint64_t expected,
		uint64_t replacement)
	{
		uint64_t address = 0;
		if (!ValidLocation(location, commandBytes, 2)
			|| !Analyzer::NormalizeBufferAddress(
				Read64(command, location.dwordOffset), address)
			|| address != expected || !ValidGpuRange(replacement, 1))
			return false;
		Write64(command, location.dwordOffset, replacement);
		return true;
	}

	static bool PatchDword(uint32_t* command, size_t commandBytes,
		const Analyzer::SourceLocation& location, uint32_t expected,
		uint32_t replacement)
	{
		if (!ValidLocation(location, commandBytes, 1)
			|| command[location.dwordOffset] != expected)
			return false;
		command[location.dwordOffset] = replacement;
		return true;
	}

	static bool PatchBindingTableOffset(uint32_t* command,
		size_t commandBytes, const Analyzer::SourceLocation& location)
	{
		if (!ValidLocation(location, commandBytes, 1))
			return false;
		command[location.dwordOffset] = 0;
		return true;
	}

	static bool PatchBtpOffset(uint32_t* command, size_t commandBytes,
		const Analyzer::SourceLocation& location, uint32_t expected,
		uint32_t replacement)
	{
		if (!ValidLocation(location, commandBytes, 1)
			|| command[location.dwordOffset] != expected
			|| (replacement & 31) != 0)
			return false;
		command[location.dwordOffset] = replacement;
		return true;
	}

	static void WriteDword(uint8_t* bytes, uint32_t value)
	{
		bytes[0] = (uint8_t)value;
		bytes[1] = (uint8_t)(value >> 8);
		bytes[2] = (uint8_t)(value >> 16);
		bytes[3] = (uint8_t)(value >> 24);
	}

	static Result ClearAndFail(OwnerImage& image, Result result)
	{
		image = {};
		return result;
	}

	static Result ClearTwoPassAndFail(OwnerImage& image, Result result)
	{
		if (image.cpuBase != NULL && image.imageMappingBytes != 0)
			memset(image.cpuBase, 0, image.imageMappingBytes);
		image = {};
		return result;
	}

	static bool Add(uint64_t left, uint64_t right, uint64_t& result)
	{
		if (right > UINT64_MAX - left)
			return false;
		result = left + right;
		return true;
	}

	static bool ValidGpuRange(uint64_t address, size_t bytes)
	{
		return bytes != 0 && address < kGpuAddressLimitExclusive
			&& (uint64_t)bytes <= kGpuAddressLimitExclusive - address;
	}

	static bool RangesOverlap(uint64_t leftAddress, size_t leftBytes,
		uint64_t rightAddress, size_t rightBytes)
	{
		return leftAddress < rightAddress + (uint64_t)rightBytes
			&& rightAddress < leftAddress + (uint64_t)leftBytes;
	}

	static bool Align(size_t value, size_t alignment, size_t& result)
	{
		const size_t mask = alignment - 1;
		if (value > SIZE_MAX - mask)
			return false;
		result = (value + mask) & ~mask;
		return true;
	}

	static bool ValidLocation(const Analyzer::SourceLocation& location,
		size_t commandBytes, size_t words)
	{
		if (!location.valid || location.segmentIndex != 0
			|| location.dwordOffset > commandBytes / sizeof(uint32_t))
			return false;
		return words <= commandBytes / sizeof(uint32_t)
			- location.dwordOffset;
	}

	static uint64_t Read64(const uint32_t* words, size_t offset)
	{
		return ((uint64_t)words[offset + 1] << 32) | words[offset];
	}

	static uint64_t ReadSbaAddress(const uint32_t* words, size_t offset)
	{
		return (((uint64_t)words[offset + 1] << 32) | words[offset])
			& UINT64_C(0xfffffffffffff000);
	}

	static void Write64(uint32_t* words, size_t offset, uint64_t value)
	{
		words[offset] = (uint32_t)value;
		words[offset + 1] = (uint32_t)(value >> 32);
	}

	static void WriteSbaAddress(uint32_t* words, size_t offset, uint64_t value)
	{
		const uint32_t controls = words[offset] & UINT32_C(0x00000fff);
		words[offset] = (uint32_t)value | controls;
		words[offset + 1] = (uint32_t)(value >> 32);
	}
};

#endif
