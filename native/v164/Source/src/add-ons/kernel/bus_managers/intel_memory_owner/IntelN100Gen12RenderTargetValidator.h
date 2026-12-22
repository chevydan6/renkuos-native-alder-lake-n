// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_RENDER_TARGET_VALIDATOR_H
#define INTEL_N100_GEN12_RENDER_TARGET_VALIDATOR_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "IntelN100Gen12RenderStreamAnalyzer.h"
#include "IntelN100Gen12LinearRgba8RenderTarget.h"
#include "IntelN100Gen12LinearCopyLayout.h"
#include "IntelN100Gen12SampledSurfaceState.h"
#include "IntelN100Gen12ShaderEffectPolicy.h"
#include "IntelN100Gen12Y64KRgba8RenderTarget.h"
#include "IntelN100Gen12TypedReadPolicy.h"
#include "IntelN100Gen12TextureUploadLayout.h"

// Resolves one static GFX120 fragment RT_WRITE target from a captured direct
// draw. It validates copied descriptor bytes and writable owner ranges only;
// it neither snapshots pixels nor authorizes GPU submission.
class IntelN100Gen12RenderTargetValidator {
public:
	typedef IntelN100Gen12RenderStreamAnalyzer Analyzer;
	typedef IntelN100Gen12SampledSurfaceState SurfacePolicy;
	typedef IntelN100Gen12LinearRgba8RenderTarget LinearSurfacePolicy;
	typedef IntelN100Gen12Y64KRgba8RenderTarget Y64KSurfacePolicy;
	typedef IntelN100Gen12ShaderEffectPolicy ShaderPolicy;

	typedef IntelN100Gen12TypedReadPolicy CopyLayoutPolicy;

	enum TargetLayout {
		kYMajorTarget, kYMajor64KTarget, kLinearRgba8Target, kLinearCopyUintTarget,
		kTextureUploadTarget, kShortLinearCopyUintTarget,
		kYMajorUint4TransferTarget, kLinearUint4ClearTarget
	};

	struct TargetFootprint {
		TargetLayout layout;
		uint64_t yMajorBaseAddress;
		SurfacePolicy::SurfaceFootprint yMajor;
		Y64KSurfacePolicy::Footprint y64k;
		LinearSurfacePolicy::Footprint linearRgba8;
		CopyLayoutPolicy::SurfaceRead typedCopy;

		bool HasTypedFootprint() const
		{
			return layout == kLinearCopyUintTarget || layout == kTextureUploadTarget
				|| layout == kShortLinearCopyUintTarget || layout == kLinearUint4ClearTarget;
		}

		uint64_t MainImageBytes() const
		{
			if (HasTypedFootprint())
				return typedCopy.requiredBytes;
			if (layout == kLinearRgba8Target)
				return linearRgba8.bytes;
			return layout == kYMajor64KTarget ? y64k.bytes
			: yMajor.mainImageBytes;
		}

		uint64_t BaseAddress() const
		{
			if (HasTypedFootprint())
				return typedCopy.baseAddress;
			if (layout == kLinearRgba8Target)
				return linearRgba8.baseAddress;
			return layout == kYMajor64KTarget ? y64k.baseAddress
			: yMajorBaseAddress;
		}

		uint64_t BaseAlignment() const
		{
			if (HasTypedFootprint())
				return CopyLayoutPolicy::kPageBytes;
			if (layout == kLinearRgba8Target)
				return 4;
			return layout == kYMajor64KTarget
				? Y64KSurfacePolicy::kBaseAlignment
				: SurfacePolicy::kBaseAddressAlignment;
		}
	};

	static const uint64_t kGpuAddressLimitExclusive = UINT64_C(1) << 48;
	static const unsigned kMaxRenderTargetBindingTableIndex = 7;

	enum Result {
		kSuccess,
		kInvalidArgument,
		kIncompleteDrawState,
		kInvalidShaderAnalysis,
		kInvalidShaderEffect,
		kMultipleRenderTargets,
		kUnsupportedBindingTableIndex,
		kInvalidAddress,
		kOwnerCopyFailed,
		kOwnerResolveFailed,
		kInvalidOwnerRange,
		kInvalidDescriptor,
		kUnsupportedSurface,
		kUndersizedAllocation,
		kOwnerImageInvalid,
		kOwnerImagePermission,
		kOwnerTargetTooSmall,
		kMetadataMismatch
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

	typedef bool (*CopyReadRange)(void*, uint64_t, size_t, void*, OwnerRange&);
	typedef bool (*ResolveWriteRange)(void*, uint64_t, size_t, OwnerRange&);

	struct ShaderEvidence {
		const ShaderPolicy::Analysis* analysis;
		uint64_t kernelStart;
		size_t programBytes;
		bool hasExactTrustedSpan;
	};

	// Descriptor addresses must resolve to client-owned state bytes. The write
	// callback must resolve the entire image footprint to one writable client
	// allocation and return that allocation's full extent in OwnerRange.
	struct Metadata {
		Metadata()
			: fBindingTableIndex(0), fBindingTableEntry(0), fBindingTableAddress(0),
			  fSurfaceStateAddress(0), fSurfaceState(), fFootprint(), fTargetFootprint(), fEntryOwner(),
			  fSurfaceOwner(), fTargetOwner(), fEntryBytes(), fSurfaceBytes()
		{
		}

		uint8_t BindingTableIndex() const { return fBindingTableIndex; }
		uint32_t BindingTableEntry() const { return fBindingTableEntry; }
		uint64_t BindingTableAddress() const { return fBindingTableAddress; }
		uint64_t SurfaceStateAddress() const { return fSurfaceStateAddress; }
		const SurfacePolicy::SurfaceState& Surface() const { return fSurfaceState; }
		const SurfacePolicy::SurfaceFootprint& Footprint() const
		{
			return fFootprint;
		}
		const TargetFootprint& RenderFootprint() const
		{
			return fTargetFootprint;
		}
		const OwnerRange& EntryOwner() const { return fEntryOwner; }
		const OwnerRange& SurfaceOwner() const { return fSurfaceOwner; }
		const OwnerRange& Target() const { return fTargetOwner; }
		const uint8_t* BindingTableEntryBytes() const { return fEntryBytes; }
		const uint8_t* SurfaceStateBytes() const { return fSurfaceBytes; }

	private:
		friend class IntelN100Gen12RenderTargetValidator;
		uint8_t fBindingTableIndex;
		uint32_t fBindingTableEntry;
		uint64_t fBindingTableAddress;
		uint64_t fSurfaceStateAddress;
		SurfacePolicy::SurfaceState fSurfaceState;
		SurfacePolicy::SurfaceFootprint fFootprint;
		TargetFootprint fTargetFootprint;
		OwnerRange fEntryOwner;
		OwnerRange fSurfaceOwner;
		OwnerRange fTargetOwner;
		uint8_t fEntryBytes[sizeof(uint32_t)];
		uint8_t fSurfaceBytes[SurfacePolicy::kRenderSurfaceStateBytes];
	};

	struct OwnerImageSpan {
		uint64_t handle;
		uint64_t gpuAddress;
		const uint8_t* cpuAddress;
		size_t byteSize;
		size_t mappingBytes;
		bool gpuWritable;
		bool command;
	};

	struct OwnerImageView {
		const void* cpuBase;
		uint64_t gpuBase;
		size_t imageBytes;
		size_t imageMappingBytes;
		size_t commandBytes;
		size_t commandMappingBytes;
		uint64_t lifetimeToken;
		const OwnerImageSpan* spans;
		size_t spanCount;
	};

	// Validates the sanitized owner-copy of an RT descriptor without requiring
	// a complete owner image. The only descriptor difference allowed is the
	// relocated surface base address; the supplied owner span must exactly cover
	// the recomputed linear/Y main-image range.
	static bool ValidateRelocatedTargetDescriptor(const Metadata& source,
		const uint8_t* relocatedBytes, size_t relocatedSize,
		uint64_t ownerGpuAddress, size_t ownerBytes)
	{
		if (relocatedBytes == NULL
			|| relocatedSize != SurfacePolicy::kRenderSurfaceStateBytes
			|| ownerBytes == 0 || !source.Target().clientOwned
			|| ((source.RenderFootprint().layout == kShortLinearCopyUintTarget
					|| source.RenderFootprint().layout == kLinearUint4ClearTarget)
				&& ownerGpuAddress % CopyLayoutPolicy::kPageBytes != 0))
			return false;

		SurfacePolicy::SurfaceState originalSurface = {};
		SurfacePolicy::SurfaceFootprint originalYFootprint = {};
		TargetFootprint originalTargetFootprint = {};
		if (!DecodeTarget(source.SurfaceStateBytes(),
				SurfacePolicy::kRenderSurfaceStateBytes, originalSurface,
				originalYFootprint, originalTargetFootprint,
				source.RenderFootprint().layout)
			|| !SameSurface(originalSurface, source.Surface())
			|| !SameFootprint(originalYFootprint, source.Footprint())
			|| !SameTargetFootprint(originalTargetFootprint,
				source.RenderFootprint()))
			return false;

		SurfacePolicy::SurfaceState relocatedSurface = {};
		SurfacePolicy::SurfaceFootprint relocatedYFootprint = {};
		TargetFootprint relocatedTargetFootprint = {};
		if (!DecodeTarget(relocatedBytes, relocatedSize, relocatedSurface,
				relocatedYFootprint, relocatedTargetFootprint,
				originalTargetFootprint.layout)
			|| originalTargetFootprint.layout != relocatedTargetFootprint.layout)
			return false;

		if (originalTargetFootprint.layout == kYMajorTarget) {
			if (!SameSurfaceExceptBase(originalSurface, relocatedSurface)
				|| !SameFootprint(originalYFootprint, relocatedYFootprint))
				return false;
		} else if (!SameTargetDescriptorExceptBase(relocatedBytes,
				source.SurfaceStateBytes())
			|| !SameTargetFootprintExceptBase(originalTargetFootprint,
				relocatedTargetFootprint)) {
			return false;
		}

		const uint64_t base = TargetBase(relocatedSurface,
			relocatedTargetFootprint);
		const uint64_t bytes = relocatedTargetFootprint.MainImageBytes();
		return base == ownerGpuAddress && bytes == ownerBytes
			&& FitsTargetAllocation(relocatedSurface, relocatedTargetFootprint,
				ownerGpuAddress, ownerBytes);
	}

	struct RejectedSurface {
		uint64_t gpuAddress;
		uint32_t dwords[SurfacePolicy::kRenderSurfaceStateBytes / sizeof(uint32_t)];
	};

	// Evidence must be produced by owner code from FindProgramSpan() for the
	// matching dispatched PS kernel in this draw snapshot. The caller keeps the
	// same root lease and VM serialization active for both callbacks.
	static Result Resolve(const Analyzer::Analysis& draw,
		const ShaderEvidence& shader,
		CopyReadRange copyRange, ResolveWriteRange resolveWriteRange,
		void* ownerContext, Metadata& metadata, RejectedSurface* rejected = NULL)
	{
		return ResolveTarget(draw, shader, copyRange, resolveWriteRange,
			ownerContext, -1, false, metadata, rejected);
	}

	// Transfer preflight entry point for the observed GFX120 Y-major UINT4
	// copy destination. The ordinary Resolve API retains its legacy formats.
	static Result ResolveTransfer(const Analyzer::Analysis& draw,
		const ShaderEvidence& shader,
		CopyReadRange copyRange, ResolveWriteRange resolveWriteRange,
		void* ownerContext, Metadata& metadata,
		RejectedSurface* rejected = NULL)
	{
		return ResolveTarget(draw, shader, copyRange, resolveWriteRange,
			ownerContext, -1, true, metadata, rejected);
	}

	// Both callbacks use the same live root lease. Only return a pair after
	// proving both complete writable ranges and their disjoint state records.
	static Result ResolveDualColorTargets(const Analyzer::Analysis& draw,
		const ShaderEvidence& shader, CopyReadRange copyRange,
		ResolveWriteRange resolveWriteRange, void* ownerContext,
		Metadata& first, Metadata& second, RejectedSurface* rejected = NULL)
	{
		first = Metadata();
		second = Metadata();
		if (&first == &second)
			return kInvalidArgument;
		Result result = ResolveTarget(draw, shader, copyRange, resolveWriteRange,
			ownerContext, 0, false, first, rejected);
		if (result == kSuccess)
			result = ResolveTarget(draw, shader, copyRange, resolveWriteRange,
				ownerContext, 1, false, second, rejected);
		if (result == kSuccess && !ValidColorPair(first, second))
			result = kMetadataMismatch;
		if (result != kSuccess) {
			first = Metadata();
			second = Metadata();
		}
		return result;
	}

private:
	static bool ValidColorPair(const Metadata& first, const Metadata& second)
	{
		if (first.RenderFootprint().layout != kYMajor64KTarget
			|| !SameTargetFootprintExceptBase(first.RenderFootprint(),
				second.RenderFootprint())
			|| first.EntryOwner().handle != second.EntryOwner().handle)
			return false;

		const OwnerRange* records[] = { &first.EntryOwner(), &second.EntryOwner(),
			&first.SurfaceOwner(), &second.SurfaceOwner(),
			&first.Target(), &second.Target() };
		for (size_t i = 0; i < sizeof(records) / sizeof(records[0]); ++i) {
			for (size_t j = 0; j < i; ++j) {
				const OwnerRange& a = *records[i];
				const OwnerRange& b = *records[j];
				if (RangesOverlap(a.requestedAddress, a.requestedBytes,
						b.requestedAddress, b.requestedBytes))
					return false;
				if (a.handle == b.handle && (a.allocationBase != b.allocationBase
						|| a.allocationBytes != b.allocationBytes))
					return false;
			}
		}
		return true;
	}

	static Result ResolveTarget(const Analyzer::Analysis& draw,
		const ShaderEvidence& shader, CopyReadRange copyRange,
		ResolveWriteRange resolveWriteRange, void* ownerContext, int colorIndex,
		bool allowTransferUint4, Metadata& metadata,
		RejectedSurface* rejected)
	{
		metadata = Metadata();
		if (rejected != NULL)
			*rejected = {};
		if (shader.analysis == NULL || copyRange == NULL
			|| resolveWriteRange == NULL)
			return kInvalidArgument;
		const bool copy = draw.rectangleCopy.valid;
		const bool clear = draw.drawState.rectangleClear;
		const bool direct = draw.drawState.singleDirectDraw;
		if (!draw.drawState.captured || unsigned(copy) + unsigned(clear) + unsigned(direct) != 1
			|| (clear && !draw.rectangleClear.valid)
			|| ((clear || copy) && draw.drawCount != 1))
			return kIncompleteDrawState;

		const Analyzer::StateBaseAddressState& sba =
			draw.drawState.stateBaseAddress;
		const Analyzer::RenderStageState::PixelState& pixel =
			draw.drawState.renderStages.pixel;
		const auto& sbe = draw.drawState.renderStages.sbe;
		const bool upload = copy && draw.textureUpload;
		const bool twoAttributes = copy && !upload && sbe.outputAttributeCount == 2;
		if (copy && (!sbe.stateKnown || (!twoAttributes && sbe.outputAttributeCount != 3)))
			return kIncompleteDrawState;
		if ((sba.knownBaseMask
				& Analyzer::StateBaseAddressState::kSurfaceStateBase) == 0
			|| !pixel.stateKnown || !pixel.active
			|| !pixel.bindingTablePointerKnown
			|| !shader.hasExactTrustedSpan || shader.programBytes == 0
			|| shader.programBytes > ShaderPolicy::kMaxProgramBytes
			|| (shader.programBytes & 15) != 0
			|| !IsGpuRange(shader.kernelStart, shader.programBytes)
			|| !HasMatchingDispatch(sba, pixel, shader.kernelStart))
			return kIncompleteDrawState;

		if (shader.analysis->stage != ShaderPolicy::kFragmentStage
			|| shader.analysis->instructionCount == 0)
			return kInvalidShaderAnalysis;
		const uint32_t targetMask =
			shader.analysis->renderTargetBindingMask;
		if (targetMask == 0 || shader.analysis->renderTargetWriteCount == 0)
			return kInvalidShaderEffect;
		unsigned bindingTableIndex = 0;
		if (colorIndex >= 0) {
			if (!direct || targetMask != 3 || pixel.bindingTableEntryCount != 2
				|| shader.analysis->renderTargetWriteCount != 2
				|| shader.analysis->uniquePairCount != 0)
				return kInvalidShaderEffect;
			bindingTableIndex = (unsigned)colorIndex;
		} else {
			if ((targetMask & (targetMask - 1)) != 0)
				return kMultipleRenderTargets;
			while ((targetMask & (UINT32_C(1) << bindingTableIndex)) == 0)
				++bindingTableIndex;
		}
		if (bindingTableIndex > kMaxRenderTargetBindingTableIndex
			|| bindingTableIndex >= pixel.bindingTableEntryCount)
			return kUnsupportedBindingTableIndex;

		if (!IsAnalysisConsistent(*shader.analysis))
			return kInvalidShaderAnalysis;
		if (copy && (bindingTableIndex != 0 || pixel.bindingTableEntryCount != 2
				|| shader.analysis->renderTargetWriteCount != 1
				|| !shader.analysis->usesSamplerLoadLz
				|| shader.analysis->samplerSendCount != 1
				|| shader.analysis->uniquePairCount != 1
				|| shader.analysis->samplerIndexMaskByBindingTable[1] != 1))
			return kInvalidShaderEffect;

		const uint64_t surfaceStateBase = sba.values.surfaceState.address;
		uint64_t tableEntryOffset;
		uint64_t tableEntryAddress;
		if (!CheckedMultiply(bindingTableIndex, sizeof(uint32_t),
				tableEntryOffset)
			|| !CheckedAdd(pixel.bindingTablePointerOffset, tableEntryOffset,
				tableEntryOffset)
			|| !CheckedAdd(surfaceStateBase, tableEntryOffset,
				tableEntryAddress)
			|| !IsGpuRange(surfaceStateBase, tableEntryOffset + sizeof(uint32_t))
			|| !IsGpuRange(tableEntryAddress, sizeof(uint32_t)))
			return kInvalidAddress;

		uint8_t entryBytes[sizeof(uint32_t)] = {};
		OwnerRange entryOwner = {};
		if (!copyRange(ownerContext, tableEntryAddress, sizeof(entryBytes),
				entryBytes, entryOwner))
			return kOwnerCopyFailed;
		if (!IsOwnerRangeValid(entryOwner, tableEntryAddress,
				sizeof(entryBytes)))
			return kInvalidOwnerRange;

		const uint32_t entry = ReadDword(entryBytes);
		if ((entry & UINT32_C(0x3f)) != 0)
			return kInvalidDescriptor;
		const uint64_t surfaceOffset = entry & UINT32_C(0xffffffc0);
		uint64_t surfaceStateAddress;
		if (!CheckedAdd(surfaceStateBase, surfaceOffset, surfaceStateAddress)
			|| !IsGpuRange(surfaceStateAddress,
				SurfacePolicy::kRenderSurfaceStateBytes))
			return kInvalidAddress;

		uint8_t surfaceBytes[SurfacePolicy::kRenderSurfaceStateBytes] = {};
		OwnerRange surfaceOwner = {};
		if (!copyRange(ownerContext, surfaceStateAddress, sizeof(surfaceBytes),
				surfaceBytes, surfaceOwner))
			return kOwnerCopyFailed;
		if (!IsOwnerRangeValid(surfaceOwner, surfaceStateAddress,
				sizeof(surfaceBytes)))
			return kInvalidOwnerRange;

		SurfacePolicy::SurfaceState surface = {};
		SurfacePolicy::SurfaceFootprint footprint = {};
		TargetFootprint targetFootprint = {};
		// Two varyings are shared by tiled readback and the short UINT
		// buffer copy. Only the latter can select this exact linear layout.
		const uint32_t format = (ReadDword(surfaceBytes) >> 18) & 0x3ff;
		const bool shortCopy = twoAttributes && (format == 2 || format == 135);
		if (shortCopy && (shader.programBytes != IntelN100Gen12LinearCopyLayout::kShortProgramBytes
				|| !pixel.dispatchEnabled[0] || EnabledPixelVariants(pixel) != 1))
			return kInvalidShaderEffect;
		const bool uintClear = clear && format == SurfacePolicy::kFormatR32G32B32A32Uint
			&& pixel.bindingTableEntryCount == 1 && shader.analysis->renderTargetWriteCount == 1
			&& shader.analysis->samplerSendCount == 0;
		const TargetLayout specialLayout = uintClear ? kLinearUint4ClearTarget
			: shortCopy ? kShortLinearCopyUintTarget
			: allowTransferUint4 && copy && !upload
				&& format == SurfacePolicy::kFormatR32G32B32A32Uint
				? kYMajorUint4TransferTarget
			: upload ? kTextureUploadTarget
			: copy && !twoAttributes ? kLinearCopyUintTarget : kYMajorTarget;
		if (!DecodeTarget(surfaceBytes, sizeof(surfaceBytes), surface,
				footprint, targetFootprint, specialLayout)
			|| (twoAttributes && !shortCopy && targetFootprint.layout != kLinearRgba8Target)) {
			if (rejected != NULL) {
				rejected->gpuAddress = surfaceStateAddress;
				for (size_t i = 0; i < sizeof(surfaceBytes) / sizeof(uint32_t); ++i)
					rejected->dwords[i] = ReadDword(surfaceBytes + i * sizeof(uint32_t));
			}
			return kUnsupportedSurface;
		}

		const uint64_t targetBytes = targetFootprint.MainImageBytes();
		const uint64_t targetAddress = TargetBase(surface, targetFootprint);
		if (targetBytes == 0 || targetBytes > SIZE_MAX)
			return kInvalidAddress;
		OwnerRange targetOwner = {};
		if (!resolveWriteRange(ownerContext, targetAddress,
				(size_t)targetBytes, targetOwner))
			return kOwnerResolveFailed;
		if (!IsOwnerRangeValid(targetOwner, targetAddress,
				(size_t)targetBytes, false))
			return kInvalidOwnerRange;
		if (!FitsTargetAllocation(surface, targetFootprint,
				targetOwner.allocationBase, targetOwner.allocationBytes))
			return kUndersizedAllocation;

		metadata.fBindingTableIndex = (uint8_t)bindingTableIndex;
		metadata.fBindingTableEntry = entry;
		metadata.fBindingTableAddress = tableEntryAddress;
		metadata.fSurfaceStateAddress = surfaceStateAddress;
		metadata.fSurfaceState = surface;
		metadata.fFootprint = footprint;
		metadata.fTargetFootprint = targetFootprint;
		metadata.fEntryOwner = entryOwner;
		metadata.fSurfaceOwner = surfaceOwner;
		metadata.fTargetOwner = targetOwner;
		memcpy(metadata.fEntryBytes, entryBytes, sizeof(entryBytes));
		memcpy(metadata.fSurfaceBytes, surfaceBytes, sizeof(surfaceBytes));
		return kSuccess;
	}

public:
	// Revalidates the rewritten image without consulting client mappings. The
	// supplied span table must come from the queue's already-validated owner-only
	// mapping and remain live under the same serialized root lease.
	static Result ResolveOwnerImage(const Analyzer::Analysis& draw,
		const ShaderEvidence& vertexShader,
		const ShaderEvidence& shader, const Metadata& sourceMetadata,
		const OwnerImageView& image, uint64_t expectedLifetimeToken,
		Metadata& metadata)
	{
		metadata = Metadata();
		if (!ValidOwnerImage(image)
			|| expectedLifetimeToken == 0
			|| image.lifetimeToken != expectedLifetimeToken)
			return kOwnerImageInvalid;
		if (!draw.drawState.captured || !draw.drawState.singleDirectDraw
			|| draw.drawCount != 1)
			return kIncompleteDrawState;
		const Analyzer::StateBaseAddressState& sba =
			draw.drawState.stateBaseAddress;
		const Analyzer::RenderStageState::PixelState& pixel =
			draw.drawState.renderStages.pixel;
		if ((sba.knownBaseMask
				& Analyzer::StateBaseAddressState::kSurfaceStateBase) == 0
			|| !pixel.stateKnown || !pixel.active
			|| !pixel.bindingTablePointerKnown || !shader.hasExactTrustedSpan
			|| !vertexShader.hasExactTrustedSpan
			|| shader.analysis == NULL || shader.programBytes == 0
			|| vertexShader.analysis == NULL || vertexShader.programBytes == 0
			|| shader.programBytes > ShaderPolicy::kMaxProgramBytes
			|| vertexShader.programBytes > ShaderPolicy::kMaxProgramBytes
			|| (shader.programBytes & 15) != 0
			|| (vertexShader.programBytes & 15) != 0
			|| !IsGpuRange(shader.kernelStart, shader.programBytes)
			|| !IsGpuRange(vertexShader.kernelStart,
				vertexShader.programBytes)
			|| vertexShader.analysis->stage != ShaderPolicy::kVertexStage
			|| vertexShader.analysis->instructionCount == 0
			|| shader.analysis->stage != ShaderPolicy::kFragmentStage
			|| shader.analysis->instructionCount == 0
			|| !HasMatchingDispatch(sba, pixel, shader.kernelStart)
			|| !draw.drawState.renderStages.vertex.stateKnown
			|| !draw.drawState.renderStages.vertex.enabled
			|| !sba.MatchesInstructionAddress(
				draw.drawState.renderStages.vertex.kernelStartPointer,
				vertexShader.kernelStart)
			|| sba.values.instruction.address != image.gpuBase
			|| vertexShader.analysis->samplerSendCount != 0
			|| shader.analysis->samplerSendCount != 0
			|| draw.drawState.renderStages.vertex.samplerPrefetchCount != 0
			|| pixel.samplerPrefetchCount != 0)
			return kIncompleteDrawState;
		if (EnabledPixelVariants(pixel) != 1
			|| sourceMetadata.BindingTableIndex() > kMaxRenderTargetBindingTableIndex
			|| sourceMetadata.BindingTableIndex()
				>= pixel.bindingTableEntryCount
			|| shader.analysis->renderTargetBindingMask
				!= (UINT32_C(1) << sourceMetadata.BindingTableIndex())
			|| !IsAnalysisConsistentForTarget(*shader.analysis,
				shader.analysis->renderTargetBindingMask,
				sourceMetadata.BindingTableIndex()))
			return kMetadataMismatch;

		if (!sourceMetadata.EntryOwner().clientOwned
			|| !sourceMetadata.SurfaceOwner().clientOwned
			|| !sourceMetadata.Target().clientOwned
			|| sourceMetadata.EntryOwner().requestedAddress
				!= sourceMetadata.BindingTableAddress()
			|| sourceMetadata.EntryOwner().requestedBytes != sizeof(uint32_t)
			|| sourceMetadata.SurfaceOwner().requestedAddress
				!= sourceMetadata.SurfaceStateAddress()
			|| sourceMetadata.SurfaceOwner().requestedBytes
				!= SurfacePolicy::kRenderSurfaceStateBytes
			|| sourceMetadata.Target().requestedAddress
				!= TargetBase(sourceMetadata.Surface(),
					sourceMetadata.RenderFootprint())
			|| sourceMetadata.Target().requestedBytes
				!= sourceMetadata.RenderFootprint().MainImageBytes()
			|| ReadDword(sourceMetadata.BindingTableEntryBytes())
				!= sourceMetadata.BindingTableEntry())
			return kMetadataMismatch;
		if (RangesOverlap(image.gpuBase, image.imageMappingBytes,
				sourceMetadata.EntryOwner().requestedAddress,
				sourceMetadata.EntryOwner().requestedBytes)
			|| RangesOverlap(image.gpuBase, image.imageMappingBytes,
				sourceMetadata.SurfaceOwner().requestedAddress,
				sourceMetadata.SurfaceOwner().requestedBytes)
			|| RangesOverlap(image.gpuBase, image.imageMappingBytes,
				sourceMetadata.Target().requestedAddress,
				sourceMetadata.Target().requestedBytes))
			return kOwnerImageInvalid;

		SurfacePolicy::SurfaceState originalSurface = {};
		SurfacePolicy::SurfaceFootprint originalFootprint = {};
		TargetFootprint originalTargetFootprint = {};
		if (!DecodeTarget(sourceMetadata.SurfaceStateBytes(),
				SurfacePolicy::kRenderSurfaceStateBytes, originalSurface,
				originalFootprint, originalTargetFootprint)
			|| !SameSurface(originalSurface, sourceMetadata.Surface())
			|| !SameFootprint(originalFootprint, sourceMetadata.Footprint())
			|| !SameTargetFootprint(originalTargetFootprint,
				sourceMetadata.RenderFootprint()))
			return kMetadataMismatch;

		const OwnerImageSpan* shaderSpan = FindOwnerSpan(image,
			shader.kernelStart, shader.programBytes, false);
		const OwnerImageSpan* vertexShaderSpan = FindOwnerSpan(image,
			vertexShader.kernelStart, vertexShader.programBytes, false);
		if (shaderSpan == NULL || vertexShaderSpan == NULL)
			return kOwnerImagePermission;
		if (draw.drawState.fetchRangeCount == 0
			|| draw.drawState.fetchRangeCount > Analyzer::Geometry::kMaxVertexBindings)
			return kOwnerImageInvalid;
		for (size_t i = 0; i < draw.drawState.fetchRangeCount; ++i) {
			const Analyzer::Geometry::FetchRange& fetch =
				draw.drawState.fetchRanges[i];
			if (FindOwnerSpan(image, fetch.gpuAddress, fetch.byteSize, false)
				== NULL)
				return kOwnerImagePermission;
		}

		uint64_t entryOffset;
		uint64_t entryAddress;
		if (!CheckedMultiply(sourceMetadata.BindingTableIndex(),
				sizeof(uint32_t), entryOffset)
			|| !CheckedAdd(pixel.bindingTablePointerOffset, entryOffset,
				entryOffset)
			|| !CheckedAdd(sba.values.surfaceState.address, entryOffset,
				entryAddress)
			|| !IsGpuRange(sba.values.surfaceState.address,
				entryOffset + sizeof(uint32_t)))
			return kInvalidAddress;
		const OwnerImageSpan* entrySpan = FindOwnerSpan(image, entryAddress,
			sizeof(uint32_t), false);
		if (entrySpan == NULL)
			return kOwnerImagePermission;
		const uint32_t entry = ReadDword(entrySpan->cpuAddress
			+ (entryAddress - entrySpan->gpuAddress));
		if ((entry & UINT32_C(0x3f)) != 0)
			return kInvalidDescriptor;
		uint64_t surfaceAddress;
		if (!CheckedAdd(sba.values.surfaceState.address,
				entry & UINT32_C(0xffffffc0), surfaceAddress)
			|| !IsGpuRange(surfaceAddress, SurfacePolicy::kRenderSurfaceStateBytes))
			return kInvalidAddress;
		const OwnerImageSpan* surfaceSpan = FindOwnerSpan(image, surfaceAddress,
			SurfacePolicy::kRenderSurfaceStateBytes, false);
		if (surfaceSpan == NULL)
			return kOwnerImagePermission;
		const uint8_t* surfaceBytes = surfaceSpan->cpuAddress
			+ (surfaceAddress - surfaceSpan->gpuAddress);
		SurfacePolicy::SurfaceState surface = {};
		SurfacePolicy::SurfaceFootprint footprint = {};
		TargetFootprint targetFootprint = {};
		if (!DecodeTarget(surfaceBytes,
				SurfacePolicy::kRenderSurfaceStateBytes, surface, footprint,
				targetFootprint))
			return kMetadataMismatch;
		if (!ValidateRelocatedTargetDescriptor(sourceMetadata, surfaceBytes,
				SurfacePolicy::kRenderSurfaceStateBytes,
				TargetBase(surface, targetFootprint),
				(size_t)targetFootprint.MainImageBytes()))
			return kMetadataMismatch;

		const OwnerImageSpan* targetSpan = FindOwnerSpanAny(image,
			TargetBase(surface, targetFootprint),
			(size_t)targetFootprint.MainImageBytes());
		if (targetSpan == NULL)
			return kOwnerTargetTooSmall;
		if (!targetSpan->gpuWritable)
			return kOwnerImagePermission;
		if (targetSpan->gpuAddress != TargetBase(surface, targetFootprint)
			|| targetSpan->byteSize != targetFootprint.MainImageBytes()
			|| !FitsTargetAllocation(surface, targetFootprint,
				targetSpan->gpuAddress, targetSpan->byteSize))
			return kOwnerTargetTooSmall;
		for (size_t i = 0; i < image.spanCount; ++i) {
			if (image.spans[i].gpuWritable
				&& &image.spans[i] != targetSpan)
				return kOwnerImagePermission;
		}

		metadata = sourceMetadata;
		metadata.fBindingTableEntry = entry;
		metadata.fBindingTableAddress = entryAddress;
		metadata.fSurfaceStateAddress = surfaceAddress;
		metadata.fSurfaceState = surface;
		metadata.fFootprint = footprint;
		metadata.fTargetFootprint = targetFootprint;
		metadata.fEntryOwner = MakeOwnerRange(*entrySpan, entryAddress,
			sizeof(uint32_t));
		metadata.fSurfaceOwner = MakeOwnerRange(*surfaceSpan, surfaceAddress,
			SurfacePolicy::kRenderSurfaceStateBytes);
		metadata.fTargetOwner = MakeOwnerRange(*targetSpan,
			TargetBase(surface, targetFootprint),
			(size_t)targetFootprint.MainImageBytes());
		memcpy(metadata.fEntryBytes, entrySpan->cpuAddress
			+ (entryAddress - entrySpan->gpuAddress), sizeof(uint32_t));
		memcpy(metadata.fSurfaceBytes, surfaceBytes,
			SurfacePolicy::kRenderSurfaceStateBytes);
		return kSuccess;
	}

private:
	static const size_t kMaxOwnerImageSpans = 41;

	static bool ValidOwnerImage(const OwnerImageView& image)
	{
		if (image.cpuBase == NULL || image.gpuBase == 0
			|| image.lifetimeToken == 0
			|| (image.gpuBase & UINT64_C(0xfff)) != 0
			|| image.imageBytes == 0 || image.imageMappingBytes < image.imageBytes
			|| (image.imageMappingBytes & 0xfff) != 0
			|| image.commandBytes == 0 || image.commandBytes > image.imageBytes
			|| image.commandMappingBytes < image.commandBytes
			|| (image.commandMappingBytes & 0xfff) != 0
			|| image.commandMappingBytes > image.imageMappingBytes
			|| image.spans == NULL || image.spanCount == 0
			|| image.spanCount > kMaxOwnerImageSpans
			|| !IsGpuRange(image.gpuBase, image.imageMappingBytes))
			return false;
		size_t totalMapped = 0;
		size_t maxLogicalEnd = 0;
		size_t commandCount = 0;
		for (size_t i = 0; i < image.spanCount; ++i) {
			const OwnerImageSpan& span = image.spans[i];
			if (span.gpuAddress < image.gpuBase)
				return false;
			const uint64_t imageOffset = span.gpuAddress - image.gpuBase;
			if (span.handle == 0 || span.cpuAddress == NULL || span.byteSize == 0
				|| span.mappingBytes < span.byteSize
				|| (span.mappingBytes & 0xfff) != 0
				|| (span.gpuAddress & UINT64_C(0xfff)) != 0
				|| ((uintptr_t)span.cpuAddress & (uintptr_t)0xfff) != 0
				|| !IsGpuRange(span.gpuAddress, span.mappingBytes)
				|| imageOffset > image.imageMappingBytes
				|| span.mappingBytes
					> image.imageMappingBytes - (size_t)imageOffset
				|| imageOffset > image.imageBytes
				|| span.byteSize > image.imageBytes - (size_t)imageOffset
				|| span.mappingBytes > SIZE_MAX - totalMapped
				|| (uintptr_t)span.cpuAddress > UINTPTR_MAX - span.mappingBytes)
				return false;
			if ((uintptr_t)image.cpuBase > UINTPTR_MAX - (size_t)imageOffset
				|| (uintptr_t)span.cpuAddress
				!= (uintptr_t)image.cpuBase + (size_t)imageOffset)
				return false;
			const size_t logicalEnd = (size_t)imageOffset + span.byteSize;
			if (logicalEnd > maxLogicalEnd)
				maxLogicalEnd = logicalEnd;
			totalMapped += span.mappingBytes;
			if (span.command) {
				++commandCount;
				if (span.gpuAddress != image.gpuBase || span.gpuWritable
					|| span.byteSize != image.commandBytes
					|| span.mappingBytes != image.commandMappingBytes)
					return false;
			}
			for (size_t j = 0; j < i; ++j) {
				const OwnerImageSpan& previous = image.spans[j];
				if (RangesOverlap(span.gpuAddress, span.mappingBytes,
						previous.gpuAddress, previous.mappingBytes)
					|| CpuRangesOverlap(span.cpuAddress, span.mappingBytes,
						previous.cpuAddress, previous.mappingBytes))
					return false;
			}
		}
		return totalMapped == image.imageMappingBytes && commandCount == 1
			&& maxLogicalEnd == image.imageBytes;
	}

	static const OwnerImageSpan* FindOwnerSpan(const OwnerImageView& image,
		uint64_t address, size_t bytes, bool gpuWritable)
	{
		if (!IsGpuRange(address, bytes))
			return NULL;
		for (size_t i = 0; i < image.spanCount; ++i) {
			const OwnerImageSpan& span = image.spans[i];
			if (span.gpuWritable != gpuWritable || address < span.gpuAddress)
				continue;
			const uint64_t offset = address - span.gpuAddress;
			if (offset <= span.byteSize && bytes <= span.byteSize - offset)
				return &span;
		}
		return NULL;
	}

	static const OwnerImageSpan* FindOwnerSpanAny(const OwnerImageView& image,
		uint64_t address, size_t bytes)
	{
		if (!IsGpuRange(address, bytes))
			return NULL;
		for (size_t i = 0; i < image.spanCount; ++i) {
			const OwnerImageSpan& span = image.spans[i];
			if (address < span.gpuAddress)
				continue;
			const uint64_t offset = address - span.gpuAddress;
			if (offset <= span.byteSize && bytes <= span.byteSize - offset)
				return &span;
		}
		return NULL;
	}

	static bool CpuRangesOverlap(const void* left, size_t leftBytes,
		const void* right, size_t rightBytes)
	{
		const uintptr_t leftAddress = (uintptr_t)left;
		const uintptr_t rightAddress = (uintptr_t)right;
		return leftAddress < rightAddress + rightBytes
			&& rightAddress < leftAddress + leftBytes;
	}

	static bool RangesOverlap(uint64_t leftAddress, size_t leftBytes,
		uint64_t rightAddress, size_t rightBytes)
	{
		return leftBytes != 0 && rightBytes != 0
			&& leftAddress < rightAddress + (uint64_t)rightBytes
			&& rightAddress < leftAddress + (uint64_t)leftBytes;
	}

	static OwnerRange MakeOwnerRange(const OwnerImageSpan& span,
		uint64_t address, size_t bytes)
	{
		OwnerRange range = {};
		range.handle = span.handle;
		range.clientOwned = false;
		range.allocationBase = span.gpuAddress;
		range.allocationBytes = span.byteSize;
		range.requestedAddress = address;
		range.requestedBytes = bytes;
		range.offset = address - span.gpuAddress;
		return range;
	}

	static bool SameSurface(const SurfacePolicy::SurfaceState& left,
		const SurfacePolicy::SurfaceState& right)
	{
		return left.format == right.format
			&& left.surfaceType == right.surfaceType
			&& left.tileMode == right.tileMode
			&& left.horizontalAlignmentPixels == right.horizontalAlignmentPixels
			&& left.verticalAlignmentRows == right.verticalAlignmentRows
			&& left.renderCacheReadWriteMode == right.renderCacheReadWriteMode
			&& left.samplerL2BypassModeDisable == right.samplerL2BypassModeDisable
			&& left.surfaceArrayEnabled == right.surfaceArrayEnabled
			&& left.width == right.width && left.height == right.height
			&& left.rowPitchBytes == right.rowPitchBytes
			&& left.sampleCount == right.sampleCount
			&& left.mipLevelCount == right.mipLevelCount
			&& left.viewBaseMipLevel == right.viewBaseMipLevel
			&& left.viewMipLevels == right.viewMipLevels
			&& left.mipTailStartLevel == right.mipTailStartLevel
			&& left.baseMipLevel == right.baseMipLevel
			&& left.surfaceMinLod == right.surfaceMinLod
			&& left.qPitch == right.qPitch && left.mocs == right.mocs
			&& left.unormPathInColorPipe == right.unormPathInColorPipe
			&& left.resourceMinLodU4_8 == right.resourceMinLodU4_8
			&& left.shaderChannelRed == right.shaderChannelRed
			&& left.shaderChannelGreen == right.shaderChannelGreen
			&& left.shaderChannelBlue == right.shaderChannelBlue
			&& left.shaderChannelAlpha == right.shaderChannelAlpha
			&& left.depthStencilResource == right.depthStencilResource
			&& left.nullProbingEnabled == right.nullProbingEnabled
			&& left.standardTilingModeExtensions
				== right.standardTilingModeExtensions
			&& left.tileAddressMappingMode == right.tileAddressMappingMode
			&& left.tiledResourceMode == right.tiledResourceMode
			&& left.auxiliaryMode == right.auxiliaryMode
			&& left.auxiliaryBaseAddress == right.auxiliaryBaseAddress
			&& left.memoryCompressionEnabled == right.memoryCompressionEnabled
			&& left.clearValueAddressEnabled == right.clearValueAddressEnabled
			&& left.clearValueAddress == right.clearValueAddress
			&& left.baseAddress == right.baseAddress;
	}

	static bool SameSurfaceExceptBase(const SurfacePolicy::SurfaceState& left,
		const SurfacePolicy::SurfaceState& right)
	{
		SurfacePolicy::SurfaceState copy = right;
		copy.baseAddress = left.baseAddress;
		return SameSurface(left, copy);
	}

	static bool SameTargetDescriptorExceptBase(const uint8_t* left,
		const uint8_t* right)
	{
		for (unsigned i = 0; i < SurfacePolicy::kRenderSurfaceStateBytes; ++i) {
			if (i >= 32 && i < 40)
				continue;
			if (left[i] != right[i])
				return false;
		}
		return true;
	}

	static bool SameFootprint(const SurfacePolicy::SurfaceFootprint& left,
		const SurfacePolicy::SurfaceFootprint& right)
	{
		return left.bytesPerPixel == right.bytesPerPixel
			&& left.minimumRowPitchBytes == right.minimumRowPitchBytes
			&& left.tileWidthBytes == right.tileWidthBytes
			&& left.tileHeightRows == right.tileHeightRows
			&& left.samplerPaddedHeightRows == right.samplerPaddedHeightRows
			&& left.paddedHeightRows == right.paddedHeightRows
			&& left.physicalSamplerPaddingBytes
				== right.physicalSamplerPaddingBytes
			&& left.physicalSamplerTailPaddingBytes
				== right.physicalSamplerTailPaddingBytes
			&& left.mainImageBytes == right.mainImageBytes;
	}

	static bool SameTargetFootprint(const TargetFootprint& left,
		const TargetFootprint& right)
	{
		return SameTargetFootprintExceptBase(left, right)
			&& left.BaseAddress() == right.BaseAddress();
	}

	static bool SameTargetFootprintExceptBase(const TargetFootprint& left,
		const TargetFootprint& right)
	{
		if (left.layout != right.layout)
			return false;
		if (left.HasTypedFootprint())
			return left.typedCopy.width == right.typedCopy.width
				&& left.typedCopy.height == right.typedCopy.height
				&& left.typedCopy.rowPitchBytes == right.typedCopy.rowPitchBytes
				&& left.typedCopy.requiredBytes == right.typedCopy.requiredBytes;
		if (left.layout == kLinearRgba8Target)
			return left.linearRgba8.width == right.linearRgba8.width
				&& left.linearRgba8.height == right.linearRgba8.height
				&& left.linearRgba8.rowPitchBytes
					== right.linearRgba8.rowPitchBytes
				&& left.linearRgba8.bytes == right.linearRgba8.bytes;
		if (left.layout == kYMajor64KTarget)
			return left.y64k.width == right.y64k.width
				&& left.y64k.height == right.y64k.height
				&& left.y64k.rowPitchBytes == right.y64k.rowPitchBytes
				&& left.y64k.paddedHeightRows == right.y64k.paddedHeightRows
				&& left.y64k.bytes == right.y64k.bytes;
		return SameFootprint(left.yMajor, right.yMajor);
	}

	static uint64_t TargetBase(const SurfacePolicy::SurfaceState& surface,
		const TargetFootprint& footprint)
	{
		if (footprint.HasTypedFootprint())
			return footprint.typedCopy.baseAddress;
		if (footprint.layout == kLinearRgba8Target)
			return footprint.linearRgba8.baseAddress;
		return footprint.layout == kYMajor64KTarget
			? footprint.y64k.baseAddress : surface.baseAddress;
	}

	static bool FitsTargetAllocation(
		const SurfacePolicy::SurfaceState& surface,
		const TargetFootprint& footprint, uint64_t allocationBase,
		uint64_t allocationBytes)
	{
		if (footprint.HasTypedFootprint())
			return CopyLayoutPolicy::ValidateAllocation(footprint.typedCopy,
				allocationBase, allocationBytes);
		if (footprint.layout == kLinearRgba8Target)
			return LinearSurfacePolicy::FitsAllocation(footprint.linearRgba8,
				allocationBase, allocationBytes);
		if (footprint.layout == kYMajor64KTarget)
			return Y64KSurfacePolicy::FitsAllocation(footprint.y64k,
				allocationBase, allocationBytes);
		if (footprint.layout == kYMajorUint4TransferTarget)
			return SurfacePolicy::FitsTransferTargetAllocation(surface,
				allocationBase, allocationBytes);
		return SurfacePolicy::FitsAllocation(surface, allocationBase,
			allocationBytes);
	}

	static bool DecodeTarget(const uint8_t* bytes, size_t size,
		SurfacePolicy::SurfaceState& ySurface,
		SurfacePolicy::SurfaceFootprint& yFootprint,
		TargetFootprint& targetFootprint, TargetLayout specialLayout = kYMajorTarget)
	{
		ySurface = {};
		yFootprint = {};
		targetFootprint = {};
		if (bytes == NULL || size != SurfacePolicy::kRenderSurfaceStateBytes)
			return false;
		if (specialLayout == kLinearUint4ClearTarget) {
			// A packed, single-row UINT4 clear writes only the requested interval.
			// DecodeShortLinearUint also accepts RG and multi-row copy views.
			if (((ReadDword(bytes) >> 18) & 0x3ff) != SurfacePolicy::kFormatR32G32B32A32Uint
				|| !CopyLayoutPolicy::DecodeShortLinearUint(bytes, size,
					CopyLayoutPolicy::kCopyDestination, targetFootprint.typedCopy)
				|| targetFootprint.typedCopy.height != 1)
				return false;
			targetFootprint.layout = specialLayout;
			return true;
		}
		if (specialLayout == kShortLinearCopyUintTarget) {
			if (!CopyLayoutPolicy::DecodeShortLinearUint(bytes, size,
					CopyLayoutPolicy::kCopyDestination, targetFootprint.typedCopy))
				return false;
			targetFootprint.layout = specialLayout;
			return true;
		}
		if (specialLayout == kLinearCopyUintTarget || specialLayout == kTextureUploadTarget) {
			const bool valid = specialLayout == kTextureUploadTarget
				? IntelN100Gen12TextureUploadLayout::DecodeUploadTarget(bytes, size, targetFootprint.typedCopy)
				: CopyLayoutPolicy::DecodePackedLinearRgba32Uint(bytes, size, targetFootprint.typedCopy);
			if (!valid)
				return false;
			targetFootprint.layout = specialLayout;
			return true;
		}
		if (specialLayout == kYMajorUint4TransferTarget) {
			if (!SurfacePolicy::DecodeTransferTarget(bytes, size, ySurface)
				|| ySurface.format != SurfacePolicy::kFormatR32G32B32A32Uint
				|| !SurfacePolicy::ComputeTransferTargetFootprint(ySurface,
					yFootprint))
				return false;
			targetFootprint.layout = specialLayout;
			targetFootprint.yMajorBaseAddress = ySurface.baseAddress;
			targetFootprint.yMajor = yFootprint;
			return true;
		}
		const uint32_t d0 = ReadDword(bytes);
		if (((d0 >> 12) & 3) == SurfacePolicy::kTileYMajor) {
			const uint32_t d5 = ReadDword(bytes + 5 * sizeof(uint32_t));
			if (((d5 >> 18) & 3) == 2) {
				Y64KSurfacePolicy::Footprint y64k = {};
				if (!Y64KSurfacePolicy::DecodeSingletonView(bytes, size, y64k))
					return false;
				targetFootprint.layout = kYMajor64KTarget;
				targetFootprint.y64k = y64k;
				return true;
			}
			if (!SurfacePolicy::Decode(bytes, size, ySurface)
				|| !SurfacePolicy::ComputeFootprint(ySurface,
					yFootprint))
				return false;
			targetFootprint.layout = kYMajorTarget;
			targetFootprint.yMajorBaseAddress = ySurface.baseAddress;
			targetFootprint.yMajor = yFootprint;
			return true;
		}

		LinearSurfacePolicy::Footprint linear = {};
		if (!LinearSurfacePolicy::DecodeAndCompute(bytes, size, linear))
			return false;
		targetFootprint.layout = kLinearRgba8Target;
		targetFootprint.linearRgba8 = linear;
		return true;
	}

	static size_t EnabledPixelVariants(
		const Analyzer::RenderStageState::PixelState& pixel)
	{
		size_t count = 0;
		for (size_t i = 0; i < 3; ++i)
			count += pixel.dispatchEnabled[i] ? 1 : 0;
		return count;
	}

	static bool IsAnalysisConsistentForTarget(
		const ShaderPolicy::Analysis& analysis, uint32_t targetMask,
		unsigned targetIndex)
	{
		return targetIndex <= ShaderPolicy::kMaxSupportedRenderTargetIndex
			&& targetMask == (UINT32_C(1) << targetIndex)
			&& IsAnalysisConsistent(analysis);
	}

	static bool IsAnalysisConsistent(const ShaderPolicy::Analysis& analysis)
	{
		if (analysis.instructionCount > ShaderPolicy::kMaxInstructionCount
			|| analysis.samplerSendCount > analysis.instructionCount
			|| analysis.renderTargetWriteCount > analysis.instructionCount
			|| analysis.urbWriteCount > analysis.instructionCount
			|| analysis.urbEotWriteCount > analysis.urbWriteCount
			|| analysis.urbWriteCount != 0 || analysis.urbEotWriteCount != 0)
			return false;

		uint16_t samplerMask = 0;
		size_t pairCount = 0;
		size_t bindingCount = 0;
		for (size_t i = 0; i < ShaderPolicy::kBindingTableEntryCount; ++i) {
			const uint16_t reached = analysis.samplerIndexMaskByBindingTable[i];
			if (reached == 0)
				continue;
			++bindingCount;
			samplerMask |= reached;
			pairCount += CountBits(reached);
		}
		if (samplerMask != analysis.samplerIndexMask
			|| pairCount != analysis.uniquePairCount
			|| bindingCount != analysis.bindingTableCount
			|| (pairCount == 0 && analysis.samplerSendCount != 0)
			|| (pairCount != 0 && analysis.samplerSendCount < pairCount))
			return false;

		return analysis.renderTargetWriteCount != 0;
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

	static bool HasMatchingDispatch(const Analyzer::StateBaseAddressState& sba,
		const Analyzer::RenderStageState::PixelState& pixel, uint64_t kernelStart)
	{
		for (unsigned i = 0; i < 3; ++i) {
			if (pixel.dispatchEnabled[i]
				&& sba.MatchesInstructionAddress(pixel.kernelStartPointer[i],
					kernelStart))
				return true;
		}
		return false;
	}

	static bool IsOwnerRangeValid(const OwnerRange& owner, uint64_t address,
		size_t bytes, bool requireComplete = true)
	{
		if (owner.handle == 0 || !owner.clientOwned || bytes == 0
			|| owner.allocationBytes == 0
			|| owner.allocationBase >= kGpuAddressLimitExclusive
			|| owner.allocationBytes
				> kGpuAddressLimitExclusive - owner.allocationBase
			|| owner.requestedAddress != address
			|| owner.requestedBytes != bytes || address < owner.allocationBase
			|| owner.offset != address - owner.allocationBase
			|| owner.offset > owner.allocationBytes
			|| (requireComplete
				&& (uint64_t)bytes > owner.allocationBytes - owner.offset))
			return false;
		return true;
	}

	static uint32_t ReadDword(const uint8_t* bytes)
	{
		return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8)
			| ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
	}

	static bool CheckedAdd(uint64_t left, uint64_t right, uint64_t& result)
	{
		if (right > UINT64_MAX - left)
			return false;
		result = left + right;
		return true;
	}

	static bool CheckedMultiply(uint64_t left, uint64_t right,
		uint64_t& result)
	{
		if (left != 0 && right > UINT64_MAX / left)
			return false;
		result = left * right;
		return true;
	}

	static bool IsGpuRange(uint64_t address, uint64_t bytes)
	{
		return bytes != 0 && address < kGpuAddressLimitExclusive
			&& bytes <= kGpuAddressLimitExclusive - address;
	}
};

#endif // INTEL_N100_GEN12_RENDER_TARGET_VALIDATOR_H
