// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_BATCH_VALIDATOR_H
#define INTEL_N100_GEN12_BATCH_VALIDATOR_H

#include <stddef.h>
#include <stdint.h>

// Fail-closed first step toward the N100 command validator. Packet definitions
// follow Mesa 26.3.0 src/intel/genxml/gen120.xml. This accepts MI_NOOP,
// restricted PIPE_CONTROL flushes and immediate PPGTT post-sync writes,
// PPGTT MI_STORE_DATA_IMM dword writes to mapped writable BOs, and a final
// MI_BATCH_BUFFER_END. An optional callback admits one terminal, first-level
// PPGTT MI_BATCH_BUFFER_START for private chain validation. It still does not
// accept ANV rendering batches.
// Queue submission stays disabled until semantic, address, register, and state
// validation covers every command reachable from a submitted batch.
class IntelN100Gen12BatchValidator {
public:
	typedef bool (*RangeCheck)(void*, uint64_t, size_t, bool);
	typedef bool (*BatchStartCheck)(void*, uint64_t);

	enum Result {
		Success,
		InvalidArgument,
		InvalidAddress,
		InvalidSize,
		UnsupportedPacket,
		InvalidBatchTarget,
		BatchTransfer,
		MissingTerminator,
		TrailingPacket,
		InvalidMemoryRange
	};
	struct Report {
		Result result;
		size_t dwordOffset;
		size_t packetCount;
		uint32_t packet;
		uint64_t gpuAddress;
		unsigned batchIndex;
	};

	static const size_t kPipeControlDwordCount = 6;

	static bool IsPipeControl(uint32_t packet)
	{
		return (packet & kPipeHeaderMatchMask) == kPipeHeaderOpcode;
	}

	static bool IsPipeControlBarrier(const uint32_t* words, size_t available)
	{
		if (words == NULL || available < kPipeControlDwordCount)
			return false;
		// Address-space invalidation belongs to the owner. Disabling indirect
		// state pointers could invalidate the render analyzer's tracked state.
		const uint32_t excludedFlags = kPipePostSyncMask | kRenderBarrierExcludedFlags;
		if ((words[1] & excludedFlags) != 0)
			return false;
		uint64_t address = 0;
		return ValidatePipeControl(words[0], words, 0, available, NULL, NULL,
			address) == Success;
	}

	// A color clear and a later render-target draw need RT write flush and
	// pixel scoreboard stall. ANV may combine them with HDC and the paired
	// depth flush/depth stall and CS stall from its pending flush bits.
	static bool IsColorClearToDrawBarrier(const uint32_t* words, size_t available)
	{
		if (!IsPipeControlBarrier(words, available))
			return false;

		const uint32_t colorDependency = kRenderTargetCacheFlush | kPixelScoreboardStall;
		const uint32_t combinedDependency = colorDependency | kDepthCacheFlush
			| kDepthStall | kCommandStreamerStall;
		return words[1] == colorDependency
			|| (words[0] == (kPipeHeaderBase | kHdcPipelineFlush)
				&& words[1] == combinedDependency);
	}

	static bool IsTerminalIndirectStateDisable(const uint32_t* words,
		size_t available, bool afterScoreboardStall)
	{
		if (!afterScoreboardStall || words == NULL
			|| available < kPipeControlDwordCount
			|| words[1] != (kCommandStreamerStall | kIndirectStatePointersDisable))
			return false;
		const bool endsImmediately = available == kPipeControlDwordCount + 1
			&& words[kPipeControlDwordCount] == kMiBatchBufferEnd;
		const bool hasOneInertPad = available == kPipeControlDwordCount + 2
			&& words[kPipeControlDwordCount] == 0
			&& words[kPipeControlDwordCount + 1] == kMiBatchBufferEnd;
		if (!endsImmediately && !hasOneInertPad)
			return false;
		uint64_t address = 0;
		return ValidatePipeControl(words[0], words, 0, available, NULL, NULL,
			address) == Success;
	}

	static bool IsScoreboardStall(const uint32_t* words, size_t available)
	{
		return IsPipeControlBarrier(words, available)
			&& words[1] == (kCommandStreamerStall | kPixelScoreboardStall);
	}

	static bool IsPipeControlScratchWrite(const uint32_t* words,
		size_t available, uint64_t scratchAddress)
	{
		if (words == NULL || available < kPipeControlDwordCount
			|| scratchAddress == 0
			|| (words[1] & (kPipePostSyncMask | kRenderBarrierExcludedFlags))
				!= kPipeWriteImmediate)
			return false;
		uint64_t address = 0;
		return ValidatePipeControl(words[0], words, 0, available,
			MatchScratch, &scratchAddress, address) == Success;
	}

	static Result Validate(const uint32_t* dwords, size_t byteCount,
		uint64_t batchGpuAddress, size_t slotCapacity,
		RangeCheck rangeCheck = NULL, void* rangeContext = NULL,
		Report* report = NULL, BatchStartCheck batchStartCheck = NULL,
		void* batchStartContext = NULL)
	{
		if (report != NULL)
			*report = {InvalidArgument, 0, 0, 0, 0, 0};
		if (dwords == NULL)
			return Finish(report, InvalidArgument, 0, 0, 0, 0);
		if (((uintptr_t)dwords & (sizeof(uint32_t) - 1)) != 0)
			return Finish(report, InvalidArgument, 0, 0, 0, 0);
		if (byteCount == 0 || (byteCount & (sizeof(uint32_t) - 1)) != 0
			|| byteCount > slotCapacity)
			return Finish(report, InvalidSize, 0, 0, 0, 0);

		const uint64_t addressLimit = UINT64_C(1) << 48;
		if ((batchGpuAddress & 7) != 0 || batchGpuAddress >= addressLimit
			|| (uint64_t)byteCount > addressLimit - batchGpuAddress)
			return Finish(report, InvalidAddress, 0, 0, dwords[0], 0);

		const size_t dwordCount = byteCount / sizeof(uint32_t);
		size_t packetCount = 0;
		for (size_t i = 0; i < dwordCount;) {
			const uint32_t packet = dwords[i];
			if ((packet & kMiTypeMask) == 0
				&& (packet & kMiOpcodeMask) == 0) {
				// Reject MI_NOOP's Identification Number Register Write Enable.
				if ((packet & kMiNoopRegisterWriteEnable) != 0)
					return Finish(report, UnsupportedPacket, i, packetCount,
						packet, 0);
				// The remaining identification-number field has no effect.
				++packetCount;
				++i;
				continue;
			}

			if (packet == kMiBatchBufferEnd)
				return Finish(report, i + 1 == dwordCount ? Success
					: TrailingPacket, i, packetCount + 1, packet, 0);

			if (IsBatchBufferStart(packet)) {
				// ANV's primary Gen12 chain uses a first-level PPGTT transfer.
				// Calls, GGTT targets, predication, resource-streamer mode and
				// noncanonical header bits are deliberately outside this contract.
				if (packet != kMiBatchBufferStartHeader
					|| dwordCount - i < kBatchBufferStartDwordCount)
					return Finish(report, UnsupportedPacket, i, packetCount,
						packet, 0);
				if ((dwords[i + 1] & 7) != 0 || (dwords[i + 2] >> 16) != 0)
					return Finish(report, InvalidAddress, i, packetCount,
						packet, 0);
				const uint64_t target = ((uint64_t)dwords[i + 2] << 32)
					| dwords[i + 1];
				if (target >= addressLimit || batchStartCheck == NULL
					|| !batchStartCheck(batchStartContext, target))
					return Finish(report, InvalidBatchTarget, i, packetCount,
						packet, target);

				// ANV pads an odd-length batch with at most one MI_NOOP after
				// its 3-dword transfer. No executable packet may follow it.
				const size_t remaining = dwordCount
					- (i + kBatchBufferStartDwordCount);
				if (remaining > 1 || (remaining == 1
						&& dwords[i + kBatchBufferStartDwordCount] != 0))
					return Finish(report, TrailingPacket, i, packetCount + 1,
						packet, target);
				return Finish(report, BatchTransfer, i, packetCount + 1,
					packet, target);
			}

			if (IsStoreDataImmediate(packet)) {
				// Gen12 dword form is four dwords. Reject qword and GGTT modes,
				// all reserved header bits, noncanonical core mode, and any address
				// outside writable pages of this client's PPGTT.
				if ((packet & (kMiOpcodeMask | kStoreLengthMask))
						!= kStoreHeaderBase
					|| (packet & ~kStoreHeaderAllowedMask) != 0
					|| (packet & kStoreLengthMask) != kStoreDwordLength
					|| dwordCount - i < kStoreDwordCount)
					return Finish(report, UnsupportedPacket, i, packetCount,
						packet, 0);
				if ((dwords[i + 1] & 3) != 0 || (dwords[i + 2] >> 16) != 0)
					return Finish(report, UnsupportedPacket, i, packetCount,
						packet, 0);
				const uint64_t address = ((uint64_t)dwords[i + 2] << 32)
					| (uint64_t)(dwords[i + 1] & ~UINT32_C(3));
				if (address >= addressLimit || (address & 3) != 0)
					return Finish(report, InvalidAddress, i, packetCount,
						packet, address);
				if (rangeCheck == NULL
					|| !rangeCheck(rangeContext, address, sizeof(uint32_t), true))
					return Finish(report, InvalidMemoryRange, i, packetCount,
						packet, address);
				i += kStoreDwordCount;
				++packetCount;
				continue;
			}

			if (IsPipeControl(packet)) {
				uint64_t address = 0;
				Result result = ValidatePipeControl(packet, dwords, i,
					dwordCount, rangeCheck, rangeContext, address);
				if (result != Success)
					return Finish(report, result, i, packetCount, packet,
						address);
				i += kPipeControlDwordCount;
				++packetCount;
				continue;
			}

			return Finish(report, UnsupportedPacket, i, packetCount, packet, 0);
		}

		return Finish(report, MissingTerminator, dwordCount, packetCount, 0, 0);
	}

private:
	static bool MatchScratch(void* context, uint64_t address, size_t bytes,
		bool write)
	{
		return write && bytes == sizeof(uint64_t)
			&& address == *static_cast<const uint64_t*>(context);
	}

	static Result Finish(Report* report, Result result, size_t dwordOffset,
		size_t packetCount, uint32_t packet, uint64_t gpuAddress)
	{
		if (report != NULL)
			*report = {result, dwordOffset, packetCount, packet, gpuAddress, 0};
		return result;
	}

	static bool IsStoreDataImmediate(uint32_t packet)
	{
		return (packet & kMiTypeMask) == 0
			&& (packet & kMiOpcodeMask) == kMiStoreDataImmediateOpcode;
	}

	static bool IsBatchBufferStart(uint32_t packet)
	{
		return (packet & kMiTypeMask) == 0
			&& (packet & kMiOpcodeMask) == kMiBatchBufferStartOpcode;
	}

	static Result ValidatePipeControl(uint32_t header, const uint32_t* dwords,
		size_t index, size_t dwordCount, RangeCheck rangeCheck,
		void* rangeContext, uint64_t& address)
	{
		if ((header & kPipeHeaderAllowedMask) != kPipeHeaderBase
			|| (header & kPipeLengthMask) != kPipeLength
			|| dwordCount - index < kPipeControlDwordCount)
			return UnsupportedPacket;

		// Cache flush/stall bits and TLB invalidation are safe for this client's
		// PPGTT. Reject notification, protected memory, GGTT, register post-sync,
		// and every undocumented/reserved flag. Only NoWrite and WriteImmediate
		// post-sync operations are accepted.
		const uint32_t flags = dwords[index + 1];
		if ((flags & ~kPipeControlSafeFlags) != 0
			|| (flags & kPipePostSyncMask) > kPipeWriteImmediate)
			return UnsupportedPacket;

		if ((flags & kPipePostSyncMask) == 0) {
			for (unsigned i = 2; i < kPipeControlDwordCount; ++i) {
				if (dwords[index + i] != 0)
					return UnsupportedPacket;
			}
			return Success;
		}

		if ((dwords[index + 2] & 3) != 0
			|| (dwords[index + 3] >> 16) != 0)
			return InvalidAddress;
		address = ((uint64_t)dwords[index + 3] << 32)
			| (uint64_t)(dwords[index + 2] & ~UINT32_C(3));
		if (address >= (UINT64_C(1) << 48) || (address & 7) != 0)
			return InvalidAddress;
		if (rangeCheck == NULL
			|| !rangeCheck(rangeContext, address, sizeof(uint64_t), true))
			return InvalidMemoryRange;
		return Success;
	}

	static const uint32_t kMiTypeMask = UINT32_C(0xe0000000);
	static const uint32_t kMiOpcodeMask = UINT32_C(0x1f800000);
	static const uint32_t kMiNoopRegisterWriteEnable = UINT32_C(0x00400000);
	static const uint32_t kMiBatchBufferEnd = UINT32_C(0x05000000);
	static const uint32_t kMiStoreDataImmediateOpcode = UINT32_C(0x10000000);
	static const uint32_t kMiBatchBufferStartOpcode = UINT32_C(0x18800000);
	static const uint32_t kMiBatchBufferStartHeader = UINT32_C(0x18800101);
	static const uint32_t kStoreLengthMask = UINT32_C(0x000003ff);
	static const uint32_t kStoreDwordLength = UINT32_C(2);
	static const uint32_t kStoreHeaderBase = UINT32_C(0x10000002);
	static const uint32_t kStoreHeaderAllowedMask = UINT32_C(0x1f8007ff);
	static const size_t kStoreDwordCount = 4;
	static const size_t kBatchBufferStartDwordCount = 3;
	static const uint32_t kPipeHeaderBase = UINT32_C(0x7a000004);
	static const uint32_t kPipeHeaderOpcode = UINT32_C(0x7a000000);
	static const uint32_t kPipeHeaderMatchMask = UINT32_C(0xff000000);
	static const uint32_t kPipeHeaderAllowedMask = UINT32_C(0xfffff9ff);
	static const uint32_t kPipeLengthMask = UINT32_C(0x000000ff);
	static const uint32_t kPipeLength = UINT32_C(4);
	static const uint32_t kPipePostSyncMask = UINT32_C(0x0000c000);
	static const uint32_t kPipeWriteImmediate = UINT32_C(0x00004000);
	static const uint32_t kHdcPipelineFlush = UINT32_C(1) << 9;
	static const uint32_t kDepthCacheFlush = UINT32_C(1) << 0;
	static const uint32_t kPixelScoreboardStall = UINT32_C(1) << 1;
	static const uint32_t kRenderTargetCacheFlush = UINT32_C(1) << 12;
	static const uint32_t kDepthStall = UINT32_C(1) << 13;
	static const uint32_t kCommandStreamerStall = UINT32_C(1) << 20;
	static const uint32_t kIndirectStatePointersDisable = UINT32_C(1) << 9;
	static const uint32_t kRenderBarrierExcludedFlags =
		(UINT32_C(1) << 18) | kIndirectStatePointersDisable;
	static const uint32_t kPipeControlSafeFlags = UINT32_C(0x7414febf);
};

#endif // INTEL_N100_GEN12_BATCH_VALIDATOR_H
