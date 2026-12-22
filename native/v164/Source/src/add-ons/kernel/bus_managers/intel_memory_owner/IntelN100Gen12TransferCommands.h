// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_TRANSFER_COMMANDS_H
#define INTEL_N100_GEN12_TRANSFER_COMMANDS_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "IntelN100Gen12RenderStreamAnalyzer.h"

// Rewrites only decoder-proven pointer fields in a private, flat copy of one
// GFX120 transfer command stream. This is a byte relocation helper; it does
// not authorize publication or execution.
class IntelN100Gen12TransferCommands {
public:
	typedef IntelN100Gen12RenderStreamAnalyzer Analyzer;

	struct Heap {
		uint64_t base;
		uint64_t bytes;
	};

	struct Heaps {
		Heap surface;
		Heap dynamic;
		Heap instruction;
		Heap scratch;
		uint64_t scratchAddress;
	};

	struct DrawRelocation {
		uint64_t vertexAddress[2];
		uint64_t pixelKernelOffset[3];
		uint32_t bindingTableOffset;
		uint32_t samplerOffset;
		size_t dynamicCount;
		uint32_t dynamicOffset[Analyzer::DrawDynamicPolicy::kCount];
	};

	// `words` must be the request-private copy, never the caller's original
	// stream. Each draw record supplies absolute VB addresses and byte offsets
	// relative to the relocated heaps. All sync writes target scratchAddress.
	// The routine validates every site and value before making its first write.
	static bool Relocate(uint32_t* words, size_t wordCount,
		const Analyzer::Transfer* transfers, size_t transferCount,
		const DrawRelocation* draws, const Heaps& heaps,
		uint8_t* siteBitmap, size_t siteBitmapBytes,
		Analyzer::RenderStageState::BtpAlignmentMode btpAlignment)
	{
		if (words == NULL || transfers == NULL || draws == NULL
			|| siteBitmap == NULL || siteBitmapBytes < (wordCount + 7) / 8
			|| transferCount == 0 || transferCount > Analyzer::kMaxTransfers
			|| (btpAlignment != Analyzer::RenderStageState::kBtpAlignment32Byte
				&& btpAlignment != Analyzer::RenderStageState::kBtpAlignment256Byte
			)
			|| !ValidHeap(heaps.surface) || !ValidHeap(heaps.dynamic)
			|| !ValidHeap(heaps.instruction) || !ValidHeap(heaps.scratch)
			|| heaps.scratch.bytes < 4096
			|| !RangeContains(heaps.scratch, heaps.scratchAddress, sizeof(uint64_t))
			|| (heaps.scratchAddress & 7) != 0)
			return false;
		if (Overlaps(heaps.surface, heaps.dynamic)
			|| Overlaps(heaps.surface, heaps.instruction)
			|| Overlaps(heaps.surface, heaps.scratch)
			|| Overlaps(heaps.dynamic, heaps.instruction)
			|| Overlaps(heaps.dynamic, heaps.scratch)
			|| Overlaps(heaps.instruction, heaps.scratch))
			return false;

		const Analyzer::DrawStateSnapshot& first = transfers[0].draw;
		if (!first.captured || !ValidSba(first.stateBaseAddress)
			|| !SameSba(first.stateBaseAddress, transfers, transferCount)
			|| !ValidLocation(first.sourceLocations.sbaSurface, wordCount, 2)
			|| !ValidLocation(first.sourceLocations.sbaDynamicState, wordCount, 2)
			|| !ValidLocation(first.sourceLocations.sbaDynamicStateSize, wordCount, 1)
			|| !ValidLocation(first.sourceLocations.sbaInstruction, wordCount, 2)
			|| !ValidLocation(first.sourceLocations.sbaInstructionSize, wordCount, 1)
			|| !CanEncodeHeapSize(heaps.dynamic.bytes)
			|| !CanEncodeHeapSize(heaps.instruction.bytes))
			return false;

		// SBA sites are shared by every draw. Make sure the decoder reports the
		// same five locations on all snapshots before treating them as one site.
		for (size_t i = 1; i < transferCount; ++i) {
			const Analyzer::SourceLocations& a = first.sourceLocations;
			const Analyzer::SourceLocations& b = transfers[i].draw.sourceLocations;
			if (!transfers[i].draw.captured
				|| !SameLocation(a.sbaSurface, b.sbaSurface)
				|| !SameLocation(a.sbaDynamicState, b.sbaDynamicState)
				|| !SameLocation(a.sbaDynamicStateSize, b.sbaDynamicStateSize)
				|| !SameLocation(a.sbaInstruction, b.sbaInstruction)
				|| !SameLocation(a.sbaInstructionSize, b.sbaInstructionSize))
				return false;
		}

		for (size_t i = 0; i < transferCount; ++i) {
			const Analyzer::Transfer& transfer = transfers[i];
			const Analyzer::DrawStateSnapshot& draw = transfer.draw;
			const DrawRelocation& relocation = draws[i];
			const Analyzer::SourceLocations& sites = draw.sourceLocations;
			if (!draw.captured || draw.vertexBufferCount != 2
				|| !transfer.fetchSync.valid || !transfer.renderFlush.valid
				|| !ValidLocation(transfer.fetchSync, wordCount, 6)
				|| !ValidLocation(transfer.renderFlush, wordCount, 6)
				|| !ValidLocation(sites.pixelBindingTablePointer, wordCount, 1)
				|| !ValidLocation(sites.pixelSamplerPointer, wordCount, 1)
				|| relocation.dynamicCount != draw.dynamicState.count
				|| relocation.dynamicCount > Analyzer::DrawDynamicPolicy::kCount)
				return false;
			for (size_t j = 0; j < draw.vertexBufferCount; ++j) {
				const Analyzer::VertexBufferSource& vb = draw.vertexBuffers[j];
				if (vb.binding != j || vb.byteSize == 0
					|| !ValidLocation(vb.pointerLocation, wordCount, 2)
					|| !RangeContains(heaps.dynamic, relocation.vertexAddress[j],
						vb.byteSize)
					|| !ValidGpuRange(relocation.vertexAddress[j], vb.byteSize))
					return false;
			}
			for (unsigned j = 0; j < 3; ++j) {
				if (!ValidLocation(sites.pixelKernelPointer[j], wordCount, 2)
					|| (relocation.pixelKernelOffset[j] & 63) != 0
				|| !HeapOffsetContains(heaps.instruction,
						relocation.pixelKernelOffset[j], 1))
					return false;
			}
			if (!HeapOffsetContains(heaps.surface, relocation.bindingTableOffset, 8)
				|| (btpAlignment == Analyzer::RenderStageState::kBtpAlignment32Byte
					? (relocation.bindingTableOffset > UINT32_C(0xffe0)
						|| (relocation.bindingTableOffset & 31) != 0)
					: (relocation.bindingTableOffset > UINT32_C(0x7ff00)
						|| (relocation.bindingTableOffset & 255) != 0))
				|| !HeapOffsetContains(heaps.dynamic, relocation.samplerOffset, 16)
				|| relocation.samplerOffset > UINT32_C(0xffffffe0)
				|| (relocation.samplerOffset & 31) != 0)
				return false;
			size_t dynamicSites = 0;
			for (unsigned j = 0; j < Analyzer::DrawDynamicPolicy::kCount; ++j) {
				const Analyzer::DrawDynamicReference& ref =
					draw.dynamicState.references[j];
				if (!ref.location.valid)
					continue;
				const Analyzer::DrawDynamicPolicy::Descriptor spec =
					Analyzer::DrawDynamicPolicy::Describe(
						(Analyzer::DrawDynamicPolicy::Kind)j);
				if (!ValidLocation(ref.location, wordCount, 1)
					|| (relocation.dynamicOffset[j] & (spec.alignment - 1)) != 0
					|| !HeapOffsetContains(heaps.dynamic,
						relocation.dynamicOffset[j], spec.bytes))
					return false;
				++dynamicSites;
			}
			if (dynamicSites != relocation.dynamicCount)
				return false;
			if (!ValidSync(words, transfer.fetchSync, wordCount)
				|| (transfer.hostFlush
					? (i + 1 != transferCount
						|| words[transfer.renderFlush.dwordOffset] != 0x7a000204
						|| words[transfer.renderFlush.dwordOffset + 1] != 0x10103023
						|| !IntelN100Gen12BatchValidator::IsPipeControlBarrier(
							words + transfer.renderFlush.dwordOffset, 6))
					: !ValidSync(words, transfer.renderFlush, wordCount))
				|| (transfer.setupSync.valid && (i != 0
					|| !ValidSync(words, transfer.setupSync, wordCount)
					|| words[transfer.setupSync.dwordOffset] != 0x7a000004
					|| words[transfer.setupSync.dwordOffset + 1] != 0x105002)))
				return false;
		}

		// Reject every alias between write sites, including a site reported under
		// two distinct decoded fields. The caller supplies a bitset so this check
		// remains bounded without a large kernel stack allocation.
		memset(siteBitmap, 0, (wordCount + 7) / 8);
		const size_t siteCount = 8 + transferCount * kDrawSiteSlots;
		for (size_t i = 0; i < siteCount; ++i) {
			size_t word = 0;
			if (!PatchSite(i, transfers, transferCount, first, word))
				continue;
			if (word >= wordCount || (siteBitmap[word >> 3]
				& (uint8_t(1) << (word & 7))) != 0)
				return false;
			siteBitmap[word >> 3] |= uint8_t(1) << (word & 7);
		}

		// All validation is complete. The remaining stores cannot fail.
		WriteHeapBase(words, first.sourceLocations.sbaSurface, heaps.surface.base);
		WriteHeapBase(words, first.sourceLocations.sbaDynamicState, heaps.dynamic.base);
		WriteHeapBase(words, first.sourceLocations.sbaInstruction, heaps.instruction.base);
		words[first.sourceLocations.sbaDynamicStateSize.dwordOffset] =
			(uint32_t)(heaps.dynamic.bytes >> 12) << 12 | 1;
		words[first.sourceLocations.sbaInstructionSize.dwordOffset] =
			(uint32_t)(heaps.instruction.bytes >> 12) << 12 | 1;
		for (size_t i = 0; i < transferCount; ++i) {
			const Analyzer::Transfer& transfer = transfers[i];
			const DrawRelocation& relocation = draws[i];
			const Analyzer::DrawStateSnapshot& draw = transfer.draw;
			for (size_t j = 0; j < 2; ++j)
				WriteAddress(words, draw.vertexBuffers[j].pointerLocation,
					relocation.vertexAddress[j]);
			for (unsigned j = 0; j < 3; ++j)
				WriteOffset(words, draw.sourceLocations.pixelKernelPointer[j],
					relocation.pixelKernelOffset[j], UINT32_C(0xffffffc0));
			WriteBindingTableOffset(words, draw.sourceLocations.pixelBindingTablePointer,
				relocation.bindingTableOffset, btpAlignment);
			WriteSamplerOffset(words, draw.sourceLocations.pixelSamplerPointer,
				relocation.samplerOffset);
			for (unsigned j = 0; j < Analyzer::DrawDynamicPolicy::kCount; ++j) {
				const Analyzer::DrawDynamicReference& ref = draw.dynamicState.references[j];
				if (ref.location.valid) {
					const Analyzer::DrawDynamicPolicy::Descriptor spec =
						Analyzer::DrawDynamicPolicy::Describe(
							(Analyzer::DrawDynamicPolicy::Kind)j);
					words[ref.location.dwordOffset] = relocation.dynamicOffset[j]
						| spec.flags;
				}
			}
			WriteSync(words, transfer.fetchSync, heaps.scratchAddress);
			if (!transfer.hostFlush)
				WriteSync(words, transfer.renderFlush, heaps.scratchAddress);
			if (transfer.setupSync.valid)
				WriteSync(words, transfer.setupSync, heaps.scratchAddress);
		}
		return true;
	}

private:
	static const size_t kDrawSiteSlots = 18
		+ Analyzer::DrawDynamicPolicy::kCount;

	static bool SameLocation(const Analyzer::SourceLocation& a,
		const Analyzer::SourceLocation& b)
	{
		return a.valid == b.valid && (!a.valid || (a.segmentIndex == b.segmentIndex
			&& a.dwordOffset == b.dwordOffset));
	}

	static bool ValidLocation(const Analyzer::SourceLocation& site,
		size_t wordCount, size_t words)
	{
		return site.valid && site.segmentIndex == 0 && site.dwordOffset <= wordCount
			&& words <= wordCount - site.dwordOffset;
	}

	static bool ValidGpuRange(uint64_t base, uint64_t bytes)
	{
		return base < (UINT64_C(1) << 48) && bytes != 0
			&& bytes <= (UINT64_C(1) << 48) - base;
	}

	static bool ValidHeap(const Heap& heap)
	{
		return heap.bytes != 0 && (heap.base & 0xfff) == 0
			&& (heap.bytes & 0xfff) == 0 && ValidGpuRange(heap.base, heap.bytes);
	}

	static bool RangeContains(const Heap& heap, uint64_t address, uint64_t bytes)
	{
		return bytes != 0 && address >= heap.base && address - heap.base <= heap.bytes
			&& bytes <= heap.bytes - (address - heap.base);
	}

	static bool HeapOffsetContains(const Heap& heap, uint64_t offset,
		uint64_t bytes)
	{
		return offset <= heap.bytes && bytes <= heap.bytes - offset
			&& offset <= UINT64_MAX - heap.base
			&& ValidGpuRange(heap.base + offset, bytes);
	}

	static bool Overlaps(const Heap& a, const Heap& b)
	{
		return a.base < b.base + b.bytes && b.base < a.base + a.bytes;
	}

	static bool CanEncodeHeapSize(uint64_t bytes)
	{
		return bytes != 0 && (bytes & 0xfff) == 0
			&& (bytes >> 12) <= UINT32_C(0xfffff);
	}

	static bool ValidSba(const Analyzer::StateBaseAddressState& sba)
	{
		const uint32_t bases = Analyzer::StateBaseAddressState::kSurfaceStateBase
			| Analyzer::StateBaseAddressState::kDynamicStateBase
			| Analyzer::StateBaseAddressState::kInstructionBase;
		const uint32_t sizes = Analyzer::StateBaseAddressState::kDynamicStateSize
			| Analyzer::StateBaseAddressState::kInstructionSize;
		return (sba.knownBaseMask & bases) == bases
			&& (sba.knownSizeMask & sizes) == sizes
			&& sba.values.surfaceState.modifyEnable
			&& sba.values.dynamicState.modifyEnable
			&& sba.values.instruction.modifyEnable
			&& sba.values.dynamicStateSizeModifyEnable
			&& sba.values.instructionSizeModifyEnable;
	}

	static bool SameSba(const Analyzer::StateBaseAddressState& expected,
		const Analyzer::Transfer* transfers, size_t count)
	{
		for (size_t i = 0; i < count; ++i) {
			const Analyzer::StateBaseAddressState& actual =
				transfers[i].draw.stateBaseAddress;
			if (!ValidSba(actual)
				|| actual.values.surfaceState.address != expected.values.surfaceState.address
				|| actual.values.dynamicState.address != expected.values.dynamicState.address
				|| actual.values.instruction.address != expected.values.instruction.address
				|| actual.values.dynamicStateSizeUnits != expected.values.dynamicStateSizeUnits
				|| actual.values.instructionSizeUnits != expected.values.instructionSizeUnits)
				return false;
		}
		return true;
	}

	static bool ValidSync(const uint32_t* words,
		const Analyzer::SourceLocation& site, size_t wordCount)
	{
		if (!ValidLocation(site, wordCount, 6))
			return false;
		const uint32_t* packet = words + site.dwordOffset;
		return (packet[0] & UINT32_C(0xfffff9ff)) == UINT32_C(0x7a000004)
			&& (packet[1] & UINT32_C(0x0000c000)) == UINT32_C(0x00004000)
			&& (packet[2] & 3) == 0 && (packet[3] >> 16) == 0;
	}

	static bool PatchSite(size_t index, const Analyzer::Transfer* transfers,
		size_t count, const Analyzer::DrawStateSnapshot& first, size_t& word)
	{
		if (index < 8) {
			const Analyzer::SourceLocation* sba[] = {
				&first.sourceLocations.sbaSurface,
				&first.sourceLocations.sbaDynamicState,
				&first.sourceLocations.sbaDynamicStateSize,
				&first.sourceLocations.sbaInstruction,
				&first.sourceLocations.sbaInstructionSize};
			const size_t offsets[] = {0, 1, 0, 1, 0, 0, 1, 0};
			const size_t mapping[] = {0, 0, 1, 1, 2, 3, 3, 4};
			word = sba[mapping[index]]->dwordOffset + offsets[index];
			return true;
		}
		index -= 8;
		const size_t drawIndex = index / kDrawSiteSlots;
		const size_t slot = index % kDrawSiteSlots;
		if (drawIndex >= count)
			return false;
		const Analyzer::Transfer& transfer = transfers[drawIndex];
		const Analyzer::DrawStateSnapshot& draw = transfer.draw;
		const Analyzer::SourceLocations& sites = draw.sourceLocations;
		if (slot < 4) {
			const Analyzer::SourceLocation& sync = slot < 2
				? transfer.fetchSync : transfer.renderFlush;
			if (slot >= 2 && transfer.hostFlush)
				return false;
			word = sync.dwordOffset + 2 + (slot & 1);
			return true;
		}
		if (slot < 8) {
			const size_t vb = (slot - 4) / 2;
			word = draw.vertexBuffers[vb].pointerLocation.dwordOffset + ((slot - 4) & 1);
			return true;
		}
		if (slot < 14) {
			const size_t pointer = (slot - 8) / 2;
			word = sites.pixelKernelPointer[pointer].dwordOffset + ((slot - 8) & 1);
			return true;
		}
		if (slot == 14) word = sites.pixelBindingTablePointer.dwordOffset;
		else if (slot == 15) word = sites.pixelSamplerPointer.dwordOffset;
		else if (slot < 18) {
			if (!transfer.setupSync.valid)
				return false;
			word = transfer.setupSync.dwordOffset + 2 + (slot - 16);
		} else {
			const size_t descriptor = slot - 18;
			if (descriptor >= Analyzer::DrawDynamicPolicy::kCount
				|| !draw.dynamicState.references[descriptor].location.valid)
				return false;
			word = draw.dynamicState.references[descriptor].location.dwordOffset;
		}
		return true;
	}

	static void WriteHeapBase(uint32_t* words,
		const Analyzer::SourceLocation& site, uint64_t base)
	{
		words[site.dwordOffset] = (words[site.dwordOffset] & UINT32_C(0x00000fff))
			| (uint32_t)base;
		words[site.dwordOffset + 1] = (uint32_t)(base >> 32);
	}

	static void WriteAddress(uint32_t* words,
		const Analyzer::SourceLocation& site, uint64_t address)
	{
		words[site.dwordOffset] = (uint32_t)address;
		words[site.dwordOffset + 1] = (uint32_t)(address >> 32);
	}

	static void WriteOffset(uint32_t* words,
		const Analyzer::SourceLocation& site, uint64_t offset, uint32_t mask)
	{
		words[site.dwordOffset] = (uint32_t)offset & mask;
		words[site.dwordOffset + 1] = (uint32_t)(offset >> 32);
	}

	static void WriteBindingTableOffset(uint32_t* words,
		const Analyzer::SourceLocation& site, uint32_t offset,
		Analyzer::RenderStageState::BtpAlignmentMode mode)
	{
		const uint32_t encoded = mode == Analyzer::RenderStageState::kBtpAlignment32Byte
			? offset : offset >> 3;
		words[site.dwordOffset] = (words[site.dwordOffset]
			& ~UINT32_C(0x0000ffe0)) | encoded;
	}

	static void WriteSamplerOffset(uint32_t* words,
		const Analyzer::SourceLocation& site, uint32_t offset)
	{
		words[site.dwordOffset] = (words[site.dwordOffset]
			& UINT32_C(0x1f)) | offset;
	}

	static void WriteSync(uint32_t* words,
		const Analyzer::SourceLocation& site, uint64_t address)
	{
		words[site.dwordOffset + 2] = (uint32_t)address;
		words[site.dwordOffset + 3] = (uint32_t)(address >> 32);
	}
};

#endif // INTEL_N100_GEN12_TRANSFER_COMMANDS_H
