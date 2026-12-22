// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_TRANSFER_BATCH_H
#define INTEL_N100_GEN12_TRANSFER_BATCH_H

#include "IntelN100Gen12TransferCommands.h"
#include "IntelN100Gen12TransferImage.h"

// Heap workspace. Relocation consumes the original decoder records before
// the second parse reuses their storage to check the private command image.
class IntelN100Gen12TransferBatch {
public:
	using Commands = IntelN100Gen12TransferCommands;
	using Image = IntelN100Gen12TransferImage;
	using Analyzer = Commands::Analyzer;
	using Policy = Analyzer::DrawDynamicPolicy;
	using State = Image::State;

	bool Build(const Image& image, const State& state, const void* frozen,
		size_t bytes, uint8_t* base, uint64_t gpu, Analyzer::TransferRun& run,
		Analyzer::Workspace& workspace)
	{
		const auto mode = Analyzer::RenderStageState::kBtpAlignment32Byte;
		if (!base || !frozen || !run.transfers || run.count != state.Count()
			|| run.count > run.capacity || run.capacity > Analyzer::kMaxTransfers
			|| bytes != image.spans[Image::Command].logicalBytes
			|| bytes > Image::Snapshot::kMaxCommandBytes || bytes % 4 != 0
			|| image.spanCount != Image::Count || !run.terminalDisable.valid)
			return false;

		auto heap = [&](size_t index) -> Commands::Heap {
			const auto& span = image.spans[index];
			return {gpu + span.imageOffset, span.mappingBytes};
		};
		const Commands::Heaps heaps = {heap(Image::Surface), heap(Image::Dynamic),
			heap(Image::Instruction), heap(Image::Scratch), heap(Image::Scratch).base};
		const auto* words = static_cast<const uint32_t*>(frozen);
		const size_t count = run.count;
		const size_t terminal = run.terminalDisable.dwordOffset;
		for (size_t i = 0; i < count; i++) {
			const auto& op = run.transfers[i];
			const auto& draw = op.draw;
			if (draw.vertexBufferCount != 2 || draw.dynamicState.count != 3)
				return false;
			size_t dynamic = 0, code = 0;
			if (!state.Offsets(i, dynamic, code))
				return false;
			auto& patch = fDraws[i];
			patch = {};
			patch.vertexAddress[0] = heaps.dynamic.base + dynamic + State::kPosition;
			patch.vertexAddress[1] = heaps.dynamic.base + dynamic + State::kAttributes;
			for (unsigned j = 0; j < 3; j++)
				patch.pixelKernelOffset[j] = code;
			patch.bindingTableOffset = Image::Descriptors::TableOffset(i);
			patch.samplerOffset = uint32_t(state.DynamicBytes() + 32 * i);
			patch.dynamicCount = 3;
			patch.dynamicOffset[Policy::kCcViewport] = dynamic + State::kViewport;
			patch.dynamicOffset[Policy::kColorCalc] = dynamic + State::kColor;
			patch.dynamicOffset[Policy::kBlend] = dynamic + State::kBlend;
			fOrder[i] = {op.fetchSync.dwordOffset, op.renderFlush.dwordOffset,
				op.invalidate.dwordOffset, op.invalidateFlags, draw.vertexBuffers[1].byteSize,
				op.setupSync, op.hostFlush};
		}
		auto* copy = reinterpret_cast<uint32_t*>(base);
		memcpy(copy, words, bytes);
		if (!Commands::Relocate(copy, bytes / 4, run.transfers, count, fDraws,
				heaps, fPatched, sizeof(fPatched), mode))
			return false;
		for (size_t i = 0; i < bytes / 4; i++) {
			if (!(fPatched[i / 8] & (1u << (i % 8))) && copy[i] != words[i])
				return false;
		}

		Analyzer::Report report = {};
		Commands::Heap pool = heaps.dynamic;
		if (Analyzer::AnalyzeTransfers({gpu, copy, bytes}, Contains, &pool,
				workspace, run, &report, mode, heaps.scratchAddress) != Analyzer::Success
			|| run.count != count || !run.terminalDisable.valid
			|| run.terminalDisable.dwordOffset != terminal)
			return false;
		for (size_t i = 0; i < count; i++) {
			if (!Check(run.transfers[i], heaps, fDraws[i], fOrder[i]))
				return false;
		}
		return true;
	}

private:
	struct Order {
		size_t fetch;
		size_t flush;
		size_t invalidate;
		uint32_t flags;
		size_t attributes;
		Analyzer::SourceLocation setup;
		bool hostFlush;
	};

	static bool Contains(void* context, uint64_t address, size_t bytes)
	{
		const auto& pool = *static_cast<const Commands::Heap*>(context);
		return address >= pool.base && bytes != 0 && bytes <= pool.bytes
			&& address - pool.base <= pool.bytes - bytes;
	}

	static bool Check(const Analyzer::Transfer& op, const Commands::Heaps& heaps,
		const Commands::DrawRelocation& patch, const Order& order)
	{
		const auto& draw = op.draw;
		const auto& sba = draw.stateBaseAddress.values;
		const auto& pixel = draw.renderStages.pixel;
		if (sba.surfaceState.address != heaps.surface.base
			|| sba.dynamicState.address != heaps.dynamic.base
			|| sba.instruction.address != heaps.instruction.base
			|| sba.dynamicStateSizeUnits != heaps.dynamic.bytes / 4096
			|| sba.instructionSizeUnits != heaps.instruction.bytes / 4096
			|| draw.vertexBufferCount != 2 || draw.fetchRangeCount != 2
			|| draw.dynamicState.count != patch.dynamicCount
			|| pixel.bindingTablePointerOffset != patch.bindingTableOffset
			|| pixel.samplerStatePointerOffset != patch.samplerOffset
			|| op.fetchSync.dwordOffset != order.fetch
			|| op.renderFlush.dwordOffset != order.flush
			|| op.invalidate.dwordOffset != order.invalidate
			|| op.invalidateFlags != order.flags || op.hostFlush != order.hostFlush
			|| op.setupSync.valid != order.setup.valid
			|| (order.setup.valid && op.setupSync.dwordOffset != order.setup.dwordOffset))
			return false;
		for (size_t j = 0; j < 2; j++) {
			const auto& v = draw.vertexBuffers[j];
			const auto& f = draw.fetchRanges[draw.fetchRanges[0].binding == j ? 0 : 1];
			if (v.binding != j || v.gpuAddress != patch.vertexAddress[j]
				|| v.byteSize != (j == 0 ? 36 : order.attributes)
				|| f.binding != j || f.gpuAddress != v.gpuAddress || f.byteSize != v.byteSize)
				return false;
		}
		for (unsigned j = 0; j < 3; j++) {
			if (pixel.kernelStartPointer[j] != patch.pixelKernelOffset[j])
				return false;
		}
		for (unsigned j = 0; j < Policy::kCount; j++) {
			const auto& ref = draw.dynamicState.references[j];
			if (ref.location.valid != (j == Policy::kCcViewport
					|| j == Policy::kColorCalc || j == Policy::kBlend)
				|| (ref.location.valid && ref.address != heaps.dynamic.base + patch.dynamicOffset[j]))
				return false;
		}
		return true;
	}

	Commands::DrawRelocation fDraws[Analyzer::kMaxTransfers];
	Order fOrder[Analyzer::kMaxTransfers];
	uint8_t fPatched[(Analyzer::kMaxDwords + 7) / 8];
};

#endif
