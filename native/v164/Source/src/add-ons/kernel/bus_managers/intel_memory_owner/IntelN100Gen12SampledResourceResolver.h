// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_SAMPLED_RESOURCE_RESOLVER_H
#define INTEL_N100_GEN12_SAMPLED_RESOURCE_RESOLVER_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "IntelN100Gen12SampledSurfaceState.h"
#include "IntelN100Gen12SamplerState.h"
#include "IntelN100Gen12ShaderEffectPolicy.h"
#include "IntelN100Gen12TypedReadPolicy.h"
#include "IntelN100Gen12LinearCopyLayout.h"
#include "IntelN100Gen12TextureUploadLayout.h"

// Resolves the statically reachable sampled descriptors of one GFX120 shader
// stage. The caller supplies fixed output arrays and staging storage. Owner
// callbacks must use one live, caller-serialized VM lease for the entire call.
// This validates copied bytes and owner intervals; it does not publish GPU work.
class IntelN100Gen12SampledResourceResolver {
public:
	typedef IntelN100Gen12SampledSurfaceState SurfacePolicy;
	typedef IntelN100Gen12SamplerState SamplerPolicy;
	typedef IntelN100Gen12ShaderEffectPolicy ShaderPolicy;

	static const size_t kMaxSampledPairs = 64;
	static const size_t kMaxRangeRecords = 224;
	static const uint64_t kGpuAddressLimitExclusive = UINT64_C(1) << 48;
	static const size_t kNoStagingOffset = SIZE_MAX;

	enum Stage {
		kVertexStage = 0,
		kFragmentStage = 1
	};

	enum RangeKind {
		kBindingTableEntryRange,
		kSurfaceStateRange,
		kSamplerStateRange,
		kBorderStateRange,
		kImagePayloadRange
	};

	enum Result {
		kSuccess,
		kInvalidArgument,
		kIncompleteShaderSpan,
		kShaderStageMismatch,
		kShaderStartMismatch,
		kUnsupportedShaderEffect,
		kInvalidShaderAnalysis,
		kIncompleteStageState,
		kInvalidStageState,
		kInvalidAddress,
		kInvalidDescriptor,
		kOwnerCopyFailed,
		kOwnerResolveFailed,
		kInvalidOwnerRange,
		kAliasedImageAndRenderTarget,
		kOutputCapacityExceeded,
		kStagingCapacityExceeded
	};

	struct OwnerRange {
		uint64_t handle;
		bool clientOwned;
		uint64_t allocationBase;
		uint64_t allocationBytes;
		uint64_t requestedAddress;
		size_t requestedBytes;
		uint64_t offset;
	};

	typedef bool (*CopyStateRange)(void*, uint64_t, size_t, void*, OwnerRange&);
	typedef bool (*ResolveReadRange)(void*, uint64_t, size_t, OwnerRange&);

	// The trusted-span flag may only be set by owner code that binds the exact
	// stage and command KSP to compiler metadata. A client-selected byte count
	// alone is never sufficient proof of complete shader reachability.
	struct ShaderEvidence {
		const ShaderPolicy::Analysis* analysis;
		Stage stage;
		uint64_t commandKernelStart;
		uint64_t metadataKernelStart;
		size_t programBytes;
		bool hasExactTrustedSpan;
	};

	struct StageInput {
		Stage stage;
		bool stageActive;
		ShaderEvidence shader;
		// Set only from the draw adapter's independently validated RT metadata.
		// The range must cover the complete writable target footprint. The
		// resolver checks the shader BTI and rejects image payload aliasing.
		bool validatedRenderTargetKnown;
		uint8_t validatedRenderTargetBindingTableIndex;
		OwnerRange validatedRenderTargetOwner;
		OwnerRange secondColorTargetOwner;

		bool surfaceStateBaseKnown;
		uint64_t surfaceStateBase;
		// Owner lookup of the declared bindless heap anchor under the capture lease.
		OwnerRange bindlessHeapOwner;
		bool dynamicStateBaseKnown;
		uint64_t dynamicStateBase;
		bool dynamicStateSizeKnown;
		uint64_t dynamicStateBytes;

		bool bindingTablePointerKnown;
		uint32_t bindingTablePointerOffset;
		bool bindingTableEntryCountKnown;
		uint32_t bindingTableEntryCount;
		bool samplerPointerKnown;
		uint32_t samplerPointerOffset;
		bool samplerCountBucketKnown;
		uint8_t samplerCountBucket;
		uint16_t btpAlignmentBytes;
	};

	struct RangeRecord {
		RangeKind kind;
		uint16_t index;
		uint64_t address;
		size_t byteCount;
		size_t stagingOffset;
		OwnerRange owner;
	};

	struct SampledPair {
		uint8_t bindingTableIndex;
		uint8_t samplerIndex;
		uint16_t bindingTableEntryRecord;
		uint16_t surfaceStateRecord;
		uint16_t samplerStateRecord;
		uint16_t borderStateRecord;
		uint16_t imagePayloadRecord;
	};

	// The arrays belong to the caller and should live in request/arena storage,
	// not as a local object on the kernel stack. On failure, arrays whose
	// capacities are within the implementation limits are zeroed, and the
	// staging prefix written by this call is erased. Oversized capacities are
	// rejected without trusting them for a clearing length.
	struct Output {
		SampledPair* pairs;
		size_t pairCapacity;
		size_t pairCount;
		RangeRecord* records;
		size_t recordCapacity;
		size_t recordCount;
		size_t stagedByteCount;
		bool stageKnown;
		Stage stage;
		uint64_t shaderKernelStart;
		size_t shaderProgramBytes;
	};

	static Result Resolve(const StageInput& input, CopyStateRange copyRange,
		ResolveReadRange resolveRange, void* ownerContext, uint8_t* staging,
		size_t stagingCapacity, Output& output)
	{
		return ResolveDescriptors(input, copyRange, resolveRange, ownerContext,
			staging, stagingCapacity, output, kOrdinarySample);
	}

	// Stages a typed copy source under the owner lease. Publication still
	// requires copied payloads, immutable draw proof, and image revalidation.
	static Result StageLinearCopySource(const StageInput& input,
		CopyStateRange copyRange, ResolveReadRange resolveRange,
		void* ownerContext, uint8_t* staging, size_t stagingCapacity, Output& output)
	{
		return ResolveDescriptors(input, copyRange, resolveRange, ownerContext,
			staging, stagingCapacity, output, kLinearCopy);
	}

	// Only for a frozen Y-major transfer target. This is not execution proof.
	static Result StageTransferUploadSource(const StageInput& input,
		const SurfacePolicy::SurfaceState& target, CopyStateRange copyRange,
		ResolveReadRange resolveRange, void* ownerContext, uint8_t* staging,
		size_t stagingCapacity, Output& output)
	{
		return ResolveDescriptors(input, copyRange, resolveRange, ownerContext,
			staging, stagingCapacity, output, kTransferUpload, &target);
	}

	static Result StageShortLinearCopySource(const StageInput& input,
		CopyStateRange copyRange, ResolveReadRange resolveRange,
		void* ownerContext, uint8_t* staging, size_t stagingCapacity, Output& output)
	{
		return ResolveDescriptors(input, copyRange, resolveRange, ownerContext,
			staging, stagingCapacity, output, kShortLinearCopy);
	}

	static Result StageTiledReadbackSource(const StageInput& input,
		CopyStateRange copyRange, ResolveReadRange resolveRange,
		void* ownerContext, uint8_t* staging, size_t stagingCapacity, Output& output)
	{
		return ResolveDescriptors(input, copyRange, resolveRange, ownerContext,
			staging, stagingCapacity, output, kTiledReadback);
	}

	static Result StageTextureUploadSource(const StageInput& input,
		CopyStateRange copyRange, ResolveReadRange resolveRange,
		void* ownerContext, uint8_t* staging, size_t stagingCapacity, Output& output)
	{
		return ResolveDescriptors(input, copyRange, resolveRange, ownerContext,
			staging, stagingCapacity, output, kTextureUpload);
	}

	static Result StageUploadedTextureSample(const StageInput& input,
		CopyStateRange copyRange, ResolveReadRange resolveRange,
		void* ownerContext, uint8_t* staging, size_t stagingCapacity, Output& output)
	{
		return ResolveDescriptors(input, copyRange, resolveRange, ownerContext,
			staging, stagingCapacity, output, kUploadedTextureSample);
	}

private:
	typedef IntelN100Gen12TypedReadPolicy CopyLayoutPolicy;
	enum ReadOperation {
		kOrdinarySample, kLinearCopy, kTiledReadback, kTextureUpload, kUploadedTextureSample,
		kShortLinearCopy, kTransferUpload
	};

	static Result ResolveDescriptors(const StageInput& input, CopyStateRange copyRange,
		ResolveReadRange resolveRange, void* ownerContext, uint8_t* staging,
		size_t stagingCapacity, Output& output, ReadOperation operation,
		const SurfacePolicy::SurfaceState* transferTarget = NULL)
	{
		const bool typedSurface = operation != kOrdinarySample;
		const bool typedCopy = typedSurface && operation != kUploadedTextureSample;
		const size_t pairCapacity = output.pairCapacity;
		const size_t recordCapacity = output.recordCapacity;
		SampledPair* pairs = output.pairs;
		RangeRecord* records = output.records;
		ClearOutput(output);
		if (pairCapacity > kMaxSampledPairs
			|| recordCapacity > kMaxRangeRecords
			|| (pairCapacity != 0 && pairs == NULL)
			|| (recordCapacity != 0 && records == NULL)
			|| copyRange == NULL || resolveRange == NULL)
			return kInvalidArgument;

		size_t stagingWritten = 0;
		if (input.stage != kVertexStage && input.stage != kFragmentStage)
			return Fail(kInvalidArgument, output, staging, stagingWritten);
		if (input.shader.analysis == NULL)
			return Fail(kInvalidArgument, output, staging, stagingWritten);
		if (!input.shader.hasExactTrustedSpan || input.shader.programBytes == 0
			|| input.shader.programBytes > ShaderPolicy::kMaxProgramBytes
			|| (input.shader.programBytes & 15) != 0)
			return Fail(kIncompleteShaderSpan, output, staging, stagingWritten);
		if (input.shader.stage != input.stage)
			return Fail(kShaderStageMismatch, output, staging, stagingWritten);
		if (input.shader.analysis->stage
			!= (ShaderPolicy::Stage)input.stage)
			return Fail(kShaderStageMismatch, output, staging, stagingWritten);
		if (!IsGpuRange(input.shader.commandKernelStart,
				input.shader.programBytes)
			|| input.shader.metadataKernelStart
				!= input.shader.commandKernelStart)
			return Fail(kShaderStartMismatch, output, staging, stagingWritten);

		const ShaderPolicy::Analysis& shader = *input.shader.analysis;
		const bool hasRenderTargetEffect =
			shader.renderTargetWriteCount != 0
			|| shader.renderTargetBindingMask != 0;
		const OwnerRange& secondTarget = input.secondColorTargetOwner;
		const bool dualColor = secondTarget.handle != 0;
		if (dualColor) {
			const OwnerRange& first = input.validatedRenderTargetOwner;
			if (typedSurface || !hasRenderTargetEffect || !input.stageActive
				|| input.validatedRenderTargetBindingTableIndex != 0
				|| !input.bindingTableEntryCountKnown || input.bindingTableEntryCount != 2
				|| !IsOwnerRangeValid(secondTarget, secondTarget.requestedAddress,
					secondTarget.requestedBytes)
				|| secondTarget.requestedBytes != first.requestedBytes
				|| RangesOverlap(first.requestedAddress, first.requestedBytes,
					secondTarget.requestedAddress, secondTarget.requestedBytes))
				return Fail(kInvalidOwnerRange, output, staging, stagingWritten);
		}
		if (hasRenderTargetEffect != input.validatedRenderTargetKnown)
			return Fail(hasRenderTargetEffect ? kUnsupportedShaderEffect
				: kInvalidShaderAnalysis, output, staging, stagingWritten);
		if (hasRenderTargetEffect) {
			const unsigned targetBti =
				input.validatedRenderTargetBindingTableIndex;
			if (input.stage != kFragmentStage
				|| targetBti > ShaderPolicy::kMaxSupportedRenderTargetIndex
				|| shader.renderTargetWriteCount == 0
				|| shader.renderTargetBindingMask
					!= (dualColor ? UINT32_C(3) : UINT32_C(1) << targetBti)
				|| shader.samplerIndexMaskByBindingTable[targetBti] != 0)
				return Fail(kInvalidShaderAnalysis, output, staging,
					stagingWritten);
			if (!IsOwnerRangeValid(input.validatedRenderTargetOwner,
					input.validatedRenderTargetOwner.requestedAddress,
					input.validatedRenderTargetOwner.requestedBytes))
				return Fail(kInvalidOwnerRange, output, staging, stagingWritten);
		}
		if (!IsInternallyConsistent(shader,
			input.validatedRenderTargetKnown,
			input.validatedRenderTargetBindingTableIndex, typedCopy, dualColor))
			return Fail(kInvalidShaderAnalysis, output, staging, stagingWritten);
		if (typedCopy && (input.stage != kFragmentStage
				|| !hasRenderTargetEffect || input.validatedRenderTargetBindingTableIndex != 0
				|| shader.renderTargetWriteCount != 1 || !shader.usesSamplerLoadLz
				|| shader.samplerSendCount != 1 || shader.uniquePairCount != 1
				|| shader.samplerIndexMaskByBindingTable[1] != 1
				|| input.bindingTableEntryCount != 2 || input.samplerCountBucket != 1))
			return Fail(kInvalidShaderAnalysis, output, staging, stagingWritten);
		if (operation == kShortLinearCopy) {
			if (input.shader.programBytes != IntelN100Gen12LinearCopyLayout::kShortProgramBytes)
				return Fail(kIncompleteShaderSpan, output, staging, stagingWritten);
			const OwnerRange& target = input.validatedRenderTargetOwner;
			if (!CopyLayoutPolicy::ValidShortRange(target.requestedAddress, target.requestedBytes))
				return Fail(kInvalidOwnerRange, output, staging, stagingWritten);
		}
		if (operation == kUploadedTextureSample
			&& (input.stage != kFragmentStage || !hasRenderTargetEffect
				|| input.validatedRenderTargetBindingTableIndex != 0
				|| shader.renderTargetWriteCount != 1 || shader.usesSamplerLoadLz
				|| shader.samplerSendCount != 1 || shader.uniquePairCount != 1
				|| shader.samplerIndexMaskByBindingTable[2] != 1
				|| input.bindingTableEntryCount != 3))
			return Fail(kInvalidShaderAnalysis, output, staging, stagingWritten);

		const size_t pairCount = CountPairs(shader);
		if (pairCount > kMaxSampledPairs || pairCount > pairCapacity)
			return Fail(kOutputCapacityExceeded, output, staging, stagingWritten);
		if (pairCount == 0) {
			output.stageKnown = true;
			output.stage = input.stage;
			output.shaderKernelStart = input.shader.commandKernelStart;
			output.shaderProgramBytes = input.shader.programBytes;
			return kSuccess;
		}

		Result stateResult = ValidateStageState(input);
		if (stateResult != kSuccess)
			return Fail(stateResult, output, staging, stagingWritten);

		for (unsigned bti = 0; bti < ShaderPolicy::kBindingTableEntryCount;
			++bti) {
			const uint16_t samplers =
				shader.samplerIndexMaskByBindingTable[bti];
				if (samplers == 0)
					continue;
				if (bti >= ShaderPolicy::kTypedSurfaceTableEntryCount
					|| bti >= input.bindingTableEntryCount)
					return Fail(kInvalidDescriptor, output, staging,
						stagingWritten);

				uint64_t tableOffset;
				uint64_t tableAddress;
				if (!CheckedAdd(input.bindingTablePointerOffset,
						(uint64_t)bti * sizeof(uint32_t), tableOffset)
					|| !CheckedAdd(input.surfaceStateBase, tableOffset,
						tableAddress)
					|| !IsGpuRange(tableAddress, sizeof(uint32_t)))
					return Fail(kInvalidAddress, output, staging,
						stagingWritten);

				uint16_t bindingRecord;
				Result rangeResult = CopyRecord(kBindingTableEntryRange,
					(uint16_t)bti, tableAddress, sizeof(uint32_t), copyRange,
					ownerContext, staging, stagingCapacity, stagingWritten,
					output, bindingRecord);
				if (rangeResult != kSuccess)
					return Fail(rangeResult, output, staging, stagingWritten);
				const uint8_t* entryBytes = StagedBytes(output, staging,
					bindingRecord);
				const uint32_t entry = ReadDword(entryBytes);
				if ((entry & 0x3f) != 0)
					return Fail(kInvalidDescriptor, output, staging,
						stagingWritten);
				const uint64_t surfaceOffset = entry & UINT32_C(0xffffffc0);
				uint64_t surfaceStateAddress;
				if (!CheckedAdd(input.surfaceStateBase, surfaceOffset,
						surfaceStateAddress)
					|| !IsGpuRange(surfaceStateAddress,
						SurfacePolicy::kRenderSurfaceStateBytes))
					return Fail(kInvalidAddress, output, staging,
						stagingWritten);

				uint16_t surfaceRecord;
				rangeResult = CopyRecord(kSurfaceStateRange, (uint16_t)bti,
					surfaceStateAddress,
					SurfacePolicy::kRenderSurfaceStateBytes, copyRange,
					ownerContext, staging, stagingCapacity, stagingWritten,
					output, surfaceRecord);
				if (rangeResult != kSuccess)
					return Fail(rangeResult, output, staging, stagingWritten);
				const uint8_t* surfaceBytes = StagedBytes(output, staging, surfaceRecord);
				SurfacePolicy::SurfaceState surface = {};
				SurfacePolicy::SurfaceFootprint footprint = {};
				CopyLayoutPolicy::SurfaceRead copySurface = {};
				if (typedSurface) {
					if (!DecodeTypedSurface(operation, surfaceBytes, copySurface))
						return Fail(kInvalidDescriptor, output, staging, stagingWritten);
				} else if (!SurfacePolicy::Decode(surfaceBytes,
						SurfacePolicy::kRenderSurfaceStateBytes, surface)
					|| !SurfacePolicy::ComputeFootprint(surface, footprint)
					|| footprint.mainImageBytes > SIZE_MAX)
					return Fail(kInvalidDescriptor, output, staging,
						stagingWritten);

				const uint64_t payloadBase = typedSurface ? copySurface.baseAddress : surface.baseAddress;
				const size_t payloadBytes = typedSurface ? copySurface.requiredBytes
					: (size_t)footprint.mainImageBytes;
				if (operation == kTransferUpload) {
					const OwnerRange& target = input.validatedRenderTargetOwner;
					if (transferTarget == NULL
						|| !SurfacePolicy::ComputeTransferTargetFootprint(*transferTarget, footprint)
						|| transferTarget->baseAddress != target.requestedAddress
						|| footprint.mainImageBytes != target.requestedBytes
						|| copySurface.width != transferTarget->width
						|| copySurface.height != transferTarget->height)
						return Fail(kInvalidDescriptor, output, staging, stagingWritten);
				}
				if (operation == kShortLinearCopy
					&& payloadBytes != input.validatedRenderTargetOwner.requestedBytes)
					return Fail(kInvalidDescriptor, output, staging, stagingWritten);
				uint16_t imageRecord;
				rangeResult = ResolveRecord(kImagePayloadRange, (uint16_t)bti,
					payloadBase, payloadBytes,
					resolveRange, ownerContext, output, imageRecord);
				if (rangeResult != kSuccess)
					return Fail(rangeResult, output, staging, stagingWritten);
				const OwnerRange& imageOwner = output.records[imageRecord].owner;
				const bool fits = typedSurface
					? CopyLayoutPolicy::ValidateAllocation(copySurface,
						imageOwner.allocationBase, imageOwner.allocationBytes)
					: SurfacePolicy::FitsAllocation(surface, imageOwner.allocationBase,
						imageOwner.allocationBytes);
				if (!fits || (operation == kTransferUpload
						&& !CopyLayoutPolicy::CoversTransferUploadPages(copySurface,
							imageOwner.allocationBase, imageOwner.allocationBytes)))
					return Fail(kInvalidOwnerRange, output, staging,
						stagingWritten);

				for (unsigned samplerIndex = 0; samplerIndex < 16;
					samplerIndex++) {
					if ((samplers & (uint16_t(1) << samplerIndex)) == 0)
						continue;
					uint64_t samplerOffset;
					uint64_t samplerAddress;
					if (!CheckedAdd(input.samplerPointerOffset,
							(uint64_t)samplerIndex * SamplerPolicy::kSamplerStateBytes,
							samplerOffset)
						|| samplerOffset > input.dynamicStateBytes
							|| SamplerPolicy::kSamplerStateBytes
								> input.dynamicStateBytes - samplerOffset
						|| !CheckedAdd(input.dynamicStateBase, samplerOffset,
							samplerAddress)
						|| !IsGpuRange(samplerAddress,
							SamplerPolicy::kSamplerStateBytes))
						return Fail(kInvalidAddress, output, staging,
							stagingWritten);

					uint16_t samplerRecord;
					rangeResult = CopyRecord(kSamplerStateRange,
						(uint16_t)samplerIndex, samplerAddress,
						SamplerPolicy::kSamplerStateBytes, copyRange,
						ownerContext, staging, stagingCapacity, stagingWritten,
						output, samplerRecord);
					if (rangeResult != kSuccess)
						return Fail(rangeResult, output, staging,
							stagingWritten);
				SamplerPolicy::SamplerState sampler = {};
				const uint8_t* samplerBytes = StagedBytes(output, staging, samplerRecord);
				const bool samplerValid = typedCopy
					? CopyLayoutPolicy::ValidateLoadLzSampler(samplerBytes,
						SamplerPolicy::kSamplerStateBytes, input.dynamicStateBytes,
						sampler.borderColorOffset)
					: SamplerPolicy::Decode(samplerBytes, SamplerPolicy::kSamplerStateBytes,
						input.dynamicStateBytes, sampler);
				if (!samplerValid)
						return Fail(kInvalidDescriptor, output, staging,
							stagingWritten);

					uint64_t borderAddress;
					if (!CheckedAdd(input.dynamicStateBase,
							sampler.borderColorOffset, borderAddress)
						|| !IsGpuRange(borderAddress,
							SamplerPolicy::kBorderColorStateBytes))
						return Fail(kInvalidAddress, output, staging,
							stagingWritten);
					uint16_t borderRecord;
					rangeResult = CopyRecord(kBorderStateRange,
						(uint16_t)samplerIndex, borderAddress,
						SamplerPolicy::kBorderColorStateBytes, copyRange,
						ownerContext, staging, stagingCapacity, stagingWritten,
						output, borderRecord);
					if (rangeResult != kSuccess)
						return Fail(rangeResult, output, staging,
							stagingWritten);

					if (output.pairCount >= output.pairCapacity
						|| output.pairCount >= kMaxSampledPairs)
						return Fail(kOutputCapacityExceeded, output, staging,
							stagingWritten);
					SampledPair pair = {};
					pair.bindingTableIndex = (uint8_t)bti;
					pair.samplerIndex = (uint8_t)samplerIndex;
					pair.bindingTableEntryRecord = bindingRecord;
					pair.surfaceStateRecord = surfaceRecord;
					pair.samplerStateRecord = samplerRecord;
					pair.borderStateRecord = borderRecord;
					pair.imagePayloadRecord = imageRecord;
					output.pairs[output.pairCount++] = pair;
				}
		}

		if (hasRenderTargetEffect) {
			for (size_t i = 0; i < output.pairCount; ++i) {
				const SampledPair& pair = output.pairs[i];
				if (pair.imagePayloadRecord >= output.recordCount)
					return Fail(kInvalidShaderAnalysis, output, staging,
						stagingWritten);
				const OwnerRange& image =
					output.records[pair.imagePayloadRecord].owner;
				const OwnerRange& target = input.validatedRenderTargetOwner;
				if (output.records[pair.imagePayloadRecord].kind
						!= kImagePayloadRange)
					return Fail(kInvalidShaderAnalysis, output, staging,
						stagingWritten);
				if (image.handle == target.handle) {
					if (typedSurface)
						return Fail(kAliasedImageAndRenderTarget, output, staging, stagingWritten);
					if (image.allocationBase != target.allocationBase
						|| image.allocationBytes != target.allocationBytes)
						return Fail(kInvalidOwnerRange, output, staging,
							stagingWritten);
					if (RangesOverlap(image.offset, image.requestedBytes,
							target.offset, target.requestedBytes))
						return Fail(kAliasedImageAndRenderTarget, output, staging,
							stagingWritten);
				}
				if (RangesOverlap(image.requestedAddress,
						image.requestedBytes, target.requestedAddress,
						target.requestedBytes))
					return Fail(kAliasedImageAndRenderTarget, output, staging,
						stagingWritten);
			}
		}

		if (output.pairCount != pairCount)
			return Fail(kInvalidShaderAnalysis, output, staging, stagingWritten);
		output.stagedByteCount = stagingWritten;
		output.stageKnown = true;
		output.stage = input.stage;
		output.shaderKernelStart = input.shader.commandKernelStart;
		output.shaderProgramBytes = input.shader.programBytes;
		return kSuccess;
	}

	static bool DecodeTypedSurface(ReadOperation operation, const uint8_t* state,
		CopyLayoutPolicy::SurfaceRead& decoded)
	{
		const size_t bytes = SurfacePolicy::kRenderSurfaceStateBytes;
		switch (operation) {
			case kTransferUpload:
				return CopyLayoutPolicy::DecodeTransferUint4Source(state, bytes, decoded);
			case kLinearCopy:
				return CopyLayoutPolicy::DecodePackedLinearRgba32Uint(state, bytes, decoded);
			case kShortLinearCopy:
				return CopyLayoutPolicy::DecodeShortLinearUint(state, bytes, CopyLayoutPolicy::kCopySource, decoded);
			case kTiledReadback:
				return CopyLayoutPolicy::DecodeSurface(state, bytes,
					CopyLayoutPolicy::kIclYsRgba8, decoded);
			case kTextureUpload:
				return CopyLayoutPolicy::DecodeSurface(state, bytes,
					CopyLayoutPolicy::kLinearR16G16B16A16Uint, decoded)
					&& decoded.width == 1 && decoded.height == 2 && decoded.rowPitchBytes == 8;
			case kUploadedTextureSample:
				return IntelN100Gen12TextureUploadLayout::DecodeSampledView(state, bytes, decoded);
			case kOrdinarySample:
				return false;
		}
		return false;
	}

	static bool IsGpuRange(uint64_t address, size_t bytes)
	{
		if (bytes == 0 || address >= kGpuAddressLimitExclusive)
			return false;
		const uint64_t length = (uint64_t)bytes;
		return (size_t)length == bytes
			&& length <= kGpuAddressLimitExclusive - address;
	}

	static bool CheckedAdd(uint64_t left, uint64_t right, uint64_t& result)
	{
		if (right > UINT64_MAX - left)
			return false;
		result = left + right;
		return true;
	}

	static uint32_t ReadDword(const uint8_t* bytes)
	{
		return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8)
			| ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
	}

	static size_t CountBits(uint16_t value)
	{
		size_t count = 0;
		while (value != 0) {
			count += value & 1U;
			value = uint16_t(value >> 1);
		}
		return count;
	}

	static size_t CountPairs(const ShaderPolicy::Analysis& analysis)
	{
		size_t count = 0;
		for (size_t i = 0; i < ShaderPolicy::kBindingTableEntryCount; ++i)
			count += CountBits(analysis.samplerIndexMaskByBindingTable[i]);
		return count;
	}

	static bool IsInternallyConsistent(const ShaderPolicy::Analysis& analysis,
		bool allowRenderTargetWrite, uint8_t renderTargetBindingTableIndex,
		bool typedCopy, bool dualColor)
	{
		ShaderPolicy::Policy policy = {};
		for (size_t i = 0; i < ShaderPolicy::kBindingTableEntryCount; ++i)
			policy.allowedSamplerIndexMaskByBindingTable[i] =
				analysis.samplerIndexMaskByBindingTable[i];
		policy.allowRenderTargetWrite = allowRenderTargetWrite;
		policy.authorizedRenderTargetBindingTableIndex =
			renderTargetBindingTableIndex;
		policy.allowSamplerLoadLz = typedCopy;
		return ShaderPolicy::IsAllowed(analysis, policy, dualColor);
	}

	static Result ValidateStageState(const StageInput& input)
	{
		if (!input.stageActive || !input.surfaceStateBaseKnown
			|| !input.dynamicStateBaseKnown
			|| !input.dynamicStateSizeKnown
			|| !input.bindingTablePointerKnown
			|| !input.bindingTableEntryCountKnown
			|| !input.samplerPointerKnown
			|| !input.samplerCountBucketKnown)
			return kIncompleteStageState;
		if (input.surfaceStateBase >= kGpuAddressLimitExclusive
			|| input.dynamicStateBase >= kGpuAddressLimitExclusive
			|| input.surfaceStateBase % SurfacePolicy::kBaseAddressAlignment != 0
			|| input.dynamicStateBase % SurfacePolicy::kBaseAddressAlignment != 0
			|| input.dynamicStateBytes % SurfacePolicy::kBaseAddressAlignment != 0
			|| input.dynamicStateBytes
				> kGpuAddressLimitExclusive - input.dynamicStateBase
			|| input.bindingTableEntryCount > UINT8_MAX
			|| input.samplerCountBucket > 4
			|| (input.btpAlignmentBytes != 32
				&& input.btpAlignmentBytes != 256))
			return kInvalidStageState;

		const uint64_t maxBindingPointer =
			UINT64_C(0x7ff) * input.btpAlignmentBytes;
		if (input.bindingTablePointerOffset > maxBindingPointer
			|| input.bindingTablePointerOffset % input.btpAlignmentBytes != 0
			|| input.samplerPointerOffset % 32 != 0)
			return kInvalidStageState;
		return kSuccess;
	}

	static bool IsOwnerRangeValid(const OwnerRange& owner, uint64_t address,
		size_t bytes)
	{
		if (owner.handle == 0 || !owner.clientOwned
			|| owner.allocationBytes == 0 || bytes == 0
			|| owner.allocationBase >= kGpuAddressLimitExclusive
			|| owner.allocationBytes
				> kGpuAddressLimitExclusive - owner.allocationBase
			|| owner.requestedAddress != address
			|| owner.requestedBytes != bytes
			|| address < owner.allocationBase
			|| owner.offset != address - owner.allocationBase
			|| owner.offset > owner.allocationBytes
			|| (uint64_t)bytes > owner.allocationBytes - owner.offset)
			return false;
		return true;
	}

	static bool RangesOverlap(uint64_t firstAddress, size_t firstBytes,
		uint64_t secondAddress, size_t secondBytes)
	{
		if (firstBytes == 0 || secondBytes == 0
			|| firstBytes > UINT64_MAX - firstAddress
			|| secondBytes > UINT64_MAX - secondAddress)
			return true;
		return firstAddress < secondAddress + (uint64_t)secondBytes
			&& secondAddress < firstAddress + (uint64_t)firstBytes;
	}

	static int FindRecord(const Output& output, RangeKind kind,
		uint64_t address, size_t bytes)
	{
		for (size_t i = 0; i < output.recordCount; ++i) {
			const RangeRecord& record = output.records[i];
			if (record.kind == kind && record.address == address
				&& record.byteCount == bytes)
				return (int)i;
		}
		return -1;
	}

	static Result AppendRecord(Output& output, RangeKind kind, uint16_t index,
		uint64_t address, size_t bytes, size_t stagingOffset,
		const OwnerRange& owner, uint16_t& recordIndex)
	{
		if (output.recordCount >= output.recordCapacity
			|| output.recordCount >= kMaxRangeRecords
			|| output.recordCount > UINT16_MAX)
			return kOutputCapacityExceeded;
		RangeRecord record = {};
		record.kind = kind;
		record.index = index;
		record.address = address;
		record.byteCount = bytes;
		record.stagingOffset = stagingOffset;
		record.owner = owner;
		recordIndex = (uint16_t)output.recordCount;
		output.records[output.recordCount++] = record;
		return kSuccess;
	}

	static Result CopyRecord(RangeKind kind, uint16_t index, uint64_t address,
		size_t bytes, CopyStateRange copyRange, void* context,
		uint8_t* staging, size_t stagingCapacity, size_t& stagingWritten,
		Output& output, uint16_t& recordIndex)
	{
		const int existing = FindRecord(output, kind, address, bytes);
		if (existing >= 0) {
			recordIndex = (uint16_t)existing;
			return kSuccess;
		}
		if (output.recordCount >= output.recordCapacity
			|| output.recordCount >= kMaxRangeRecords)
			return kOutputCapacityExceeded;
		if (staging == NULL || bytes > stagingCapacity - stagingWritten)
			return kStagingCapacityExceeded;

		const size_t offset = stagingWritten;
		memset(staging + offset, 0, bytes);
		stagingWritten += bytes;
		OwnerRange owner = {};
		if (!copyRange(context, address, bytes, staging + offset, owner))
			return kOwnerCopyFailed;
		if (!IsOwnerRangeValid(owner, address, bytes))
			return kInvalidOwnerRange;
		return AppendRecord(output, kind, index, address, bytes, offset, owner,
			recordIndex);
	}

	static Result ResolveRecord(RangeKind kind, uint16_t index,
		uint64_t address, size_t bytes, ResolveReadRange resolveRange,
		void* context, Output& output, uint16_t& recordIndex)
	{
		const int existing = FindRecord(output, kind, address, bytes);
		if (existing >= 0) {
			recordIndex = (uint16_t)existing;
			return kSuccess;
		}
		if (output.recordCount >= output.recordCapacity
			|| output.recordCount >= kMaxRangeRecords)
			return kOutputCapacityExceeded;
		OwnerRange owner = {};
		if (!resolveRange(context, address, bytes, owner))
			return kOwnerResolveFailed;
		if (!IsOwnerRangeValid(owner, address, bytes))
			return kInvalidOwnerRange;
		return AppendRecord(output, kind, index, address, bytes,
			kNoStagingOffset, owner, recordIndex);
	}

	static const uint8_t* StagedBytes(const Output& output,
		const uint8_t* staging, uint16_t recordIndex)
	{
		return staging + output.records[recordIndex].stagingOffset;
	}

	static void ClearOutput(Output& output)
	{
		output.pairCount = 0;
		output.recordCount = 0;
		output.stagedByteCount = 0;
		output.stageKnown = false;
		output.stage = kVertexStage;
		output.shaderKernelStart = 0;
		output.shaderProgramBytes = 0;
		if (output.pairs != NULL && output.pairCapacity <= kMaxSampledPairs)
			memset(output.pairs, 0,
				output.pairCapacity * sizeof(SampledPair));
		if (output.records != NULL
			&& output.recordCapacity <= kMaxRangeRecords)
			memset(output.records, 0,
				output.recordCapacity * sizeof(RangeRecord));
	}

	static Result Fail(Result result, Output& output, uint8_t* staging,
		size_t stagingWritten)
	{
		if (staging != NULL && stagingWritten != 0)
			memset(staging, 0, stagingWritten);
		ClearOutput(output);
		return result;
	}
};

#endif // INTEL_N100_GEN12_SAMPLED_RESOURCE_RESOLVER_H
