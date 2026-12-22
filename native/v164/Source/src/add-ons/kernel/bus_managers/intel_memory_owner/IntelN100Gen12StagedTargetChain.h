// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_STAGED_TARGET_CHAIN_H
#define INTEL_N100_GEN12_STAGED_TARGET_CHAIN_H

#include "IntelN100Gen12RenderTargetValidator.h"
#include "IntelN100Gen12SampledResourceResolver.h"

// Associations between the three operations in an original flat or indexed
// batch. Inputs are captured under one live lease. The shared render
// attachment must have one owner image for the clear, draw, and sampled copy.
class IntelN100Gen12StagedTargetChain {
public:
	typedef IntelN100Gen12RenderTargetValidator TargetValidator;
	typedef IntelN100Gen12SampledResourceResolver Resolver;

	struct SampledResourceView {
		const Resolver::StageInput* input;
		const Resolver::Output* output;
		const uint8_t* staging;
		size_t stagingBytes;
	};

	struct TwoPassImageLayout {
		size_t sceneOffset;
		size_t sceneBytes;
		size_t sceneMappingBytes;
		size_t presentOffset;
		size_t presentBytes;
		size_t presentMappingBytes;
		size_t imageBytes;
		size_t imageMappingBytes;
		size_t targetAlignment;
	};

	static bool PlanTwoPassImageLayout(const TargetValidator::Metadata& scene,
		const TargetValidator::Metadata& present, size_t prefixBytes,
		TwoPassImageLayout& layout)
	{
		layout = {};
		const uint64_t sceneBytes = scene.Target().requestedBytes;
		const uint64_t presentBytes = present.Target().requestedBytes;
		const uint64_t sceneAlignment = scene.RenderFootprint().BaseAlignment();
		const uint64_t presentAlignment = present.RenderFootprint().BaseAlignment();
		if (!scene.Target().clientOwned || !present.Target().clientOwned
			|| scene.Target().handle == 0 || present.Target().handle == 0
			|| scene.Target().handle == present.Target().handle
			|| sceneBytes == 0 || presentBytes == 0
			|| scene.RenderFootprint().MainImageBytes() > sceneBytes
			|| present.RenderFootprint().MainImageBytes() > presentBytes
			|| sceneBytes > SIZE_MAX || presentBytes > SIZE_MAX
			|| sceneAlignment == 0 || presentAlignment == 0
			|| (sceneAlignment & (sceneAlignment - 1)) != 0
			|| (presentAlignment & (presentAlignment - 1)) != 0
			|| sceneAlignment > SIZE_MAX || presentAlignment > SIZE_MAX)
			return false;
		const size_t alignment = (size_t)(sceneAlignment > presentAlignment
			? sceneAlignment : presentAlignment);
		size_t sceneOffset = 0;
		size_t sceneMapping = 0;
		size_t presentOffset = 0;
		size_t presentMapping = 0;
		size_t end = 0;
		if (!Align(prefixBytes, alignment, sceneOffset)
			|| !Align((size_t)sceneBytes, 4096, sceneMapping)
			|| sceneOffset > SIZE_MAX - sceneMapping
			|| !Align(sceneOffset + sceneMapping, alignment, presentOffset)
			|| !Align((size_t)presentBytes, 4096, presentMapping)
			|| presentOffset > SIZE_MAX - presentMapping)
			return false;
		end = presentOffset + presentMapping;
		if (!Align(end, 4096, end))
			return false;
		layout = {sceneOffset, (size_t)sceneBytes, sceneMapping,
			presentOffset, (size_t)presentBytes, presentMapping, end, end, alignment};
		return true;
	}


	// The two clears and their following draws must target two stable images.
	// The sampled image in the final draw must be the scene image produced by
	// the first draw, while the second render target remains independent.
	static bool ValidateTwoPass(
		const TargetValidator::Metadata& sceneClear,
		const TargetValidator::Metadata& sceneDraw,
		const TargetValidator::Metadata& presentClear,
		const TargetValidator::Metadata& presentDraw,
		const Resolver::Output& sampled, const uint8_t* staging,
		size_t stagingBytes, bool secondSceneTarget = false)
	{
		const auto& sceneFootprint = sceneClear.RenderFootprint();
		const auto& presentFootprint = presentClear.RenderFootprint();
		const auto& scene = sceneClear.Target();
		const auto& present = presentClear.Target();
		if (sceneFootprint.layout != TargetValidator::kYMajor64KTarget
			|| presentFootprint.layout != TargetValidator::kYMajor64KTarget
			|| sceneFootprint.MainImageBytes() == 0
			|| presentFootprint.MainImageBytes() == 0
			|| scene.requestedBytes < sceneFootprint.MainImageBytes()
			|| present.requestedBytes < presentFootprint.MainImageBytes()
			|| (secondSceneTarget
				? sceneClear.BindingTableIndex() != 0 || sceneDraw.BindingTableIndex() != 1
				: sceneClear.BindingTableIndex() != sceneDraw.BindingTableIndex())
			|| presentClear.BindingTableIndex() != presentDraw.BindingTableIndex()
			|| !SameRange(scene, sceneDraw.Target())
			|| !SameRange(present, presentDraw.Target())
			|| !scene.clientOwned || !present.clientOwned
			|| scene.handle == present.handle
			|| RangesOverlap(scene.requestedAddress, scene.requestedBytes,
				present.requestedAddress, present.requestedBytes)
			|| !EquivalentSingletonViews(sceneClear, sceneDraw)
			|| !EquivalentSingletonViews(presentClear, presentDraw)
			|| !sampled.stageKnown || sampled.stage != Resolver::kFragmentStage
			|| sampled.pairCount != 1 || sampled.pairs == NULL
			|| sampled.records == NULL || sampled.recordCount == 0
			|| sampled.pairCapacity < sampled.pairCount
			|| sampled.recordCapacity < sampled.recordCount
			|| sampled.pairs[0].bindingTableIndex == presentClear.BindingTableIndex()
			|| sampled.pairs[0].imagePayloadRecord >= sampled.recordCount
			|| sampled.pairs[0].surfaceStateRecord >= sampled.recordCount)
			return false;

		const auto& payload = sampled.records[sampled.pairs[0].imagePayloadRecord];
		const auto& surface = sampled.records[sampled.pairs[0].surfaceStateRecord];
		if (payload.kind != Resolver::kImagePayloadRange
			|| payload.address != sceneFootprint.BaseAddress()
			|| payload.byteCount != sceneFootprint.MainImageBytes()
			|| payload.stagingOffset != Resolver::kNoStagingOffset
			|| !SameRange(scene, payload.owner)
			|| surface.kind != Resolver::kSurfaceStateRange
			|| surface.byteCount != 64
			|| !surface.owner.clientOwned
			|| surface.address < surface.owner.allocationBase
			|| surface.address - surface.owner.allocationBase > surface.owner.allocationBytes
			|| surface.byteCount > surface.owner.allocationBytes
				- (surface.address - surface.owner.allocationBase)
			|| surface.stagingOffset > sampled.stagedByteCount
			|| surface.byteCount > sampled.stagedByteCount - surface.stagingOffset
			|| sampled.stagedByteCount > stagingBytes || staging == NULL
			|| !TargetValidator::ValidateRelocatedTargetDescriptor(sceneDraw,
				staging + surface.stagingOffset, 64,
				sceneFootprint.BaseAddress(), sceneFootprint.MainImageBytes()))
			return false;
		return true;
	}

	static bool Validate(const TargetValidator::Metadata& clear,
		const TargetValidator::Metadata& draw, const TargetValidator::Metadata& copy,
		const Resolver::Output& readback, const uint8_t* staging, size_t stagingBytes,
		const uint8_t* positions, size_t positionBytes,
		const uint8_t* constants, size_t constantBytes)
	{
		const auto& color = clear.RenderFootprint();
		const auto& buffer = copy.RenderFootprint();
		if (color.layout != TargetValidator::kYMajor64KTarget
			|| draw.RenderFootprint().layout != TargetValidator::kYMajor64KTarget
			|| buffer.layout != TargetValidator::kLinearRgba8Target
			|| clear.BindingTableIndex() != 0 || draw.BindingTableIndex() != 0
			|| copy.BindingTableIndex() != 0
			|| !SameRange(clear.Target(), draw.Target())
			|| color.y64k.width != buffer.linearRgba8.width
			|| color.y64k.height != buffer.linearRgba8.height
			|| buffer.linearRgba8.rowPitchBytes != uint64_t(buffer.linearRgba8.width) * 4
			|| buffer.MainImageBytes() != uint64_t(buffer.linearRgba8.rowPitchBytes)
				* buffer.linearRgba8.height
			|| clear.Target().handle == copy.Target().handle
			|| (color.BaseAddress() < buffer.BaseAddress() + buffer.MainImageBytes()
				&& buffer.BaseAddress() < color.BaseAddress() + color.MainImageBytes())
			|| memcmp(clear.SurfaceStateBytes(), draw.SurfaceStateBytes(), 64) != 0
			|| !IntelN100Gen12Geometry::ValidateFullScreenRectangle(positions,
				positionBytes, buffer.linearRgba8.width, buffer.linearRgba8.height)
			|| !IntelN100Gen12Geometry::ValidateIdentityCopyConstants(constants,
				constantBytes, true))
			return false;
		if (!readback.stageKnown || readback.stage != Resolver::kFragmentStage
			|| readback.pairCount != 1 || readback.pairCapacity < 1 || readback.pairs == NULL
			|| readback.recordCount != 5 || readback.recordCapacity < 5 || readback.records == NULL
			|| staging == NULL || readback.stagedByteCount > stagingBytes)
			return false;
		const auto& pair = readback.pairs[0];
		if (pair.bindingTableIndex != 1 || pair.samplerIndex != 0
			|| pair.imagePayloadRecord >= readback.recordCount
			|| pair.surfaceStateRecord >= readback.recordCount)
			return false;
		const auto& payload = readback.records[pair.imagePayloadRecord];
		const auto& surface = readback.records[pair.surfaceStateRecord];
		return payload.kind == Resolver::kImagePayloadRange && payload.index == 1
			&& payload.address == color.BaseAddress()
			&& payload.byteCount == color.MainImageBytes()
			&& payload.stagingOffset == Resolver::kNoStagingOffset
			&& SameRange(clear.Target(), payload.owner)
			&& surface.kind == Resolver::kSurfaceStateRange && surface.index == 1
			&& surface.byteCount == 64 && surface.stagingOffset <= readback.stagedByteCount
			&& surface.byteCount <= readback.stagedByteCount - surface.stagingOffset
			&& memcmp(staging + surface.stagingOffset, clear.SurfaceStateBytes(), 64) == 0;
	}

	// The owner supplies both resolver outputs and the target metadata from
	// the same serialized VM lease. Positions and constants are owner copies.
	template<size_t Capacity>
	static bool ValidateTwoPassReadback(const TargetValidator::Metadata (&targets)[Capacity],
		const SampledResourceView& presentSample, const SampledResourceView& readbackSample,
		const uint8_t* positions, size_t positionBytes, const uint8_t* constants,
		size_t constantBytes, size_t clear = 0, size_t geometry = 1, size_t secondClear = 2,
		size_t presentDraw = 3, size_t readback = 4)
	{
		static_assert(Capacity >= 5, "two-pass readback requires five target records");
		if (!(clear < geometry && geometry < secondClear && secondClear < presentDraw
				&& presentDraw < readback && readback < Capacity))
			return false;
		const auto& scene = targets[clear].Target();
		const auto& present = targets[secondClear].Target();
		const auto& linear = targets[readback].Target();
		return IndependentTargets(scene, present) && IndependentTargets(scene, linear)
			&& IndependentTargets(present, linear)
			&& MatchesSampledStage(targets[presentDraw], presentSample, false)
			&& MatchesSampledStage(targets[readback], readbackSample, true)
			&& ValidateTwoPass(targets[clear], targets[geometry], targets[secondClear], targets[presentDraw],
				*presentSample.output, presentSample.staging, presentSample.stagingBytes)
			&& Validate(targets[secondClear], targets[presentDraw], targets[readback], *readbackSample.output,
				readbackSample.staging, readbackSample.stagingBytes, positions, positionBytes,
				constants, constantBytes);
	}

private:
	static bool EquivalentSingletonViews(const TargetValidator::Metadata& first,
		const TargetValidator::Metadata& second)
	{
		const auto& a = first.RenderFootprint();
		const auto& b = second.RenderFootprint();
		const uint8_t* x = first.SurfaceStateBytes();
		const uint8_t* y = second.SurfaceStateBytes();
		if (memcmp(x, y, 64) == 0)
			return true;
		// SurfaceArray is immaterial for these independently validated single
		// layer, base-layer-zero 2D views. Preserve every other descriptor bit.
		return a.layout == TargetValidator::kYMajor64KTarget
			&& b.layout == TargetValidator::kYMajor64KTarget
			&& a.y64k.width == b.y64k.width && a.y64k.height == b.y64k.height
			&& a.y64k.rowPitchBytes == b.y64k.rowPitchBytes
			&& a.y64k.baseAddress == b.y64k.baseAddress
			&& a.y64k.bytes == b.y64k.bytes
			&& x[0] == y[0] && x[1] == y[1] && x[2] == y[2]
			&& ((x[3] ^ y[3]) & ~uint8_t(0x10)) == 0
			&& memcmp(x + 4, y + 4, 60) == 0;
	}

	static bool IndependentTargets(const TargetValidator::OwnerRange& first,
		const TargetValidator::OwnerRange& second)
	{
		// Resolver metadata contains checked VM allocation extents. Distinct
		// handles must also describe disjoint allocations.
		return first.clientOwned && second.clientOwned && first.handle != 0
			&& second.handle != 0 && first.handle != second.handle
			&& !RangesOverlap(first.allocationBase, first.allocationBytes,
				second.allocationBase, second.allocationBytes);
	}

	static bool MatchesSampledStage(const TargetValidator::Metadata& target,
		const SampledResourceView& view, bool readback)
	{
		if (view.input == NULL || view.output == NULL || view.staging == NULL)
			return false;
		const auto& input = *view.input;
		const auto& output = *view.output;
		const auto& shader = input.shader;
		// The V62 presentation shader has three table entries and no sampler
		// prefetch. The BLORP load_lz shader has two entries and one prefetch bucket.
		if (!input.stageActive || input.stage != Resolver::kFragmentStage
			|| !input.validatedRenderTargetKnown || input.validatedRenderTargetBindingTableIndex != 0
			|| target.BindingTableIndex() != 0
			|| !SameRange(target.Target(), input.validatedRenderTargetOwner)
			|| !input.bindingTableEntryCountKnown
			|| input.bindingTableEntryCount != (readback ? 2u : 3u)
			|| !input.samplerCountBucketKnown
			|| input.samplerCountBucket != (readback ? 1u : 0u)
			|| !shader.hasExactTrustedSpan || shader.stage != Resolver::kFragmentStage
			|| shader.analysis == NULL || shader.commandKernelStart != shader.metadataKernelStart
			|| shader.commandKernelStart != output.shaderKernelStart
			|| shader.programBytes != output.shaderProgramBytes || shader.programBytes == 0
			|| shader.programBytes > Resolver::ShaderPolicy::kMaxProgramBytes
			|| (shader.programBytes & 15) != 0
			|| shader.commandKernelStart >= TargetValidator::kGpuAddressLimitExclusive
			|| shader.programBytes
				> TargetValidator::kGpuAddressLimitExclusive - shader.commandKernelStart
			|| !output.stageKnown || output.stage != Resolver::kFragmentStage
			|| output.recordCount != 5 || output.recordCapacity < 5 || output.records == NULL
			|| output.pairCount != 1 || output.pairCapacity < 1 || output.pairs == NULL)
			return false;
		const auto& pair = output.pairs[0];
		if (pair.bindingTableIndex == 0 || pair.bindingTableIndex >= input.bindingTableEntryCount
			|| pair.samplerIndex >= 16
			|| (readback && (pair.bindingTableIndex != 1 || pair.samplerIndex != 0))
			|| !MatchesRecord(output, pair.bindingTableEntryRecord, Resolver::kBindingTableEntryRange,
				pair.bindingTableIndex)
			|| !MatchesRecord(output, pair.surfaceStateRecord, Resolver::kSurfaceStateRange,
				pair.bindingTableIndex)
			|| !MatchesRecord(output, pair.samplerStateRecord, Resolver::kSamplerStateRange,
				pair.samplerIndex)
			|| !MatchesRecord(output, pair.borderStateRecord, Resolver::kBorderStateRange,
				pair.samplerIndex)
			|| !MatchesRecord(output, pair.imagePayloadRecord, Resolver::kImagePayloadRange,
				pair.bindingTableIndex))
			return false;
		const auto& effects = *shader.analysis;
		Resolver::ShaderPolicy::Policy policy = {};
		policy.allowedSamplerIndexMaskByBindingTable[pair.bindingTableIndex]
			= uint16_t(1) << pair.samplerIndex;
		policy.allowRenderTargetWrite = true;
		policy.authorizedRenderTargetBindingTableIndex = 0;
		policy.allowSamplerLoadLz = readback;
		return effects.stage == Resolver::ShaderPolicy::kFragmentStage
			&& effects.instructionCount == shader.programBytes / 16
			&& effects.renderTargetWriteCount == 1 && effects.renderTargetBindingMask == 1
			&& effects.samplerSendCount == 1 && effects.uniquePairCount == 1
			&& effects.usesSamplerLoadLz == readback
			&& Resolver::ShaderPolicy::IsAllowed(effects, policy);
	}

	static bool MatchesRecord(const Resolver::Output& output, size_t which,
		Resolver::RangeKind kind, uint16_t index)
	{
		return which < output.recordCount && output.records[which].kind == kind
			&& output.records[which].index == index;
	}

	static bool Align(size_t value, size_t alignment, size_t& output)
	{
		if (alignment == 0 || (alignment & (alignment - 1)) != 0
			|| value > SIZE_MAX - (alignment - 1))
			return false;
		output = (value + alignment - 1) & ~(alignment - 1);
		return true;
	}

	static bool RangesOverlap(uint64_t a, uint64_t aBytes,
		uint64_t b, uint64_t bBytes)
	{
		return aBytes != 0 && bBytes != 0 && a <= UINT64_MAX - aBytes
			&& b <= UINT64_MAX - bBytes && a < b + bBytes && b < a + aBytes;
	}
	template<typename OtherOwner>
	static bool SameRange(const TargetValidator::OwnerRange& left, const OtherOwner& right)
	{
		return left.clientOwned && right.clientOwned && left.handle != 0
			&& left.handle == right.handle && left.allocationBase == right.allocationBase
			&& left.allocationBytes == right.allocationBytes
			&& left.requestedAddress == right.requestedAddress
			&& left.requestedBytes == right.requestedBytes && left.offset == right.offset;
	}
};

#endif // INTEL_N100_GEN12_STAGED_TARGET_CHAIN_H
