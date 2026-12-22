// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_STATE_BASE_ADDRESS_DECODER_H
#define INTEL_N100_GEN12_STATE_BASE_ADDRESS_DECODER_H

#include <stddef.h>
#include <stdint.h>


// Decodes the fixed GFX120 STATE_BASE_ADDRESS packet into its encoded heap
// bases and size fields. This is syntax-only: it does not authorize GPU access,
// resolve mapped ownership, or infer the contents of any heap.
class IntelN100Gen12StateBaseAddressDecoder {
public:
	static const size_t kInstructionBaseDword = 10;
	static const size_t kInstructionSizeDword = 15;

	enum Result {
		Success,
		InvalidArgument,
		TruncatedPacket,
		InvalidHeader,
		InvalidReservedBits,
		InvalidMocs,
		InvalidAddress
	};

	struct HeapBase {
		uint64_t address;
		uint32_t mocs;
		bool modifyEnable;
	};

	struct State {
		HeapBase generalState;
		HeapBase surfaceState;
		HeapBase dynamicState;
		HeapBase indirectObject;
		HeapBase instruction;
		HeapBase bindlessSurface;
		HeapBase bindlessSampler;
		uint32_t statelessDataPortMocs;

		uint32_t generalStateSizeUnits;
		bool generalStateSizeModifyEnable;
		uint32_t dynamicStateSizeUnits;
		bool dynamicStateSizeModifyEnable;
		uint32_t indirectObjectSizeUnits;
		bool indirectObjectSizeModifyEnable;
		uint32_t instructionSizeUnits;
		bool instructionSizeModifyEnable;
		uint32_t bindlessSurfaceSizeRaw;
		uint32_t bindlessSamplerSizeRaw;
	};

	// dwordCount is the number of available words at this stream position.
	// The packet is exactly 22 dwords, but any following command words are
	// ignored. On entry and on every failure, state and packetDwordCount are
	// zero. On success, packetDwordCount is 22.
	static Result Decode(const uint32_t* dwords, size_t dwordCount, State& state,
		size_t& packetDwordCount)
	{
		state = State();
		packetDwordCount = 0;
		if (dwords == NULL)
			return InvalidArgument;
		if (dwordCount < kPacketDwordCount)
			return TruncatedPacket;
		if (dwords[0] != kHeader)
			return InvalidHeader;

		// Validate all reserved bits before interpreting or assigning any fields.
		const size_t baseDwords[] = {1, 4, 6, 8, kInstructionBaseDword, 16, 19};
		for (size_t i = 0; i < sizeof(baseDwords) / sizeof(baseDwords[0]); ++i) {
			if ((dwords[baseDwords[i]] & kBaseReservedMask) != 0)
				return InvalidReservedBits;
		}
		if ((dwords[3] & kStatelessMocsReservedMask) != 0)
			return InvalidReservedBits;

		const size_t sizedDwords[] = {12, 13, 14, kInstructionSizeDword};
		for (size_t i = 0; i < sizeof(sizedDwords) / sizeof(sizedDwords[0]);
			i++) {
			if ((dwords[sizedDwords[i]] & kSizeReservedMask) != 0)
				return InvalidReservedBits;
		}
		if ((dwords[18] & kBindlessSizeReservedMask) != 0
			|| (dwords[21] & kBindlessSizeReservedMask) != 0)
			return InvalidReservedBits;

		// GenXML marks every MOCS field as nonzero.
		for (size_t i = 0; i < sizeof(baseDwords) / sizeof(baseDwords[0]); ++i) {
			if ((dwords[baseDwords[i]] & kMocsMask) == 0)
				return InvalidMocs;
		}
		if ((dwords[3] & kStatelessDataPortMocsMask) == 0)
			return InvalidMocs;

		// Hardware addresses are 48 bits when a base is modified. Preserve wider
		// encoded values when the corresponding modify bit is clear.
		for (size_t i = 0; i < sizeof(baseDwords) / sizeof(baseDwords[0]); ++i) {
			const size_t dword = baseDwords[i];
			if ((dwords[dword] & kModifyEnableMask) != 0
				&& (dwords[dword + 1] & kAddressAbove48BitsMask) != 0)
				return InvalidAddress;
		}

		State decoded = {};
		decoded.generalState = DecodeHeapBase(dwords, 1);
		decoded.surfaceState = DecodeHeapBase(dwords, 4);
		decoded.dynamicState = DecodeHeapBase(dwords, 6);
		decoded.indirectObject = DecodeHeapBase(dwords, 8);
		decoded.instruction = DecodeHeapBase(dwords, kInstructionBaseDword);
		decoded.bindlessSurface = DecodeHeapBase(dwords, 16);
		decoded.bindlessSampler = DecodeHeapBase(dwords, 19);
		decoded.statelessDataPortMocs =
			(dwords[3] & kStatelessDataPortMocsMask) >> 16;
		decoded.generalStateSizeUnits = dwords[12] >> 12;
		decoded.generalStateSizeModifyEnable =
			(dwords[12] & kModifyEnableMask) != 0;
		decoded.dynamicStateSizeUnits = dwords[13] >> 12;
		decoded.dynamicStateSizeModifyEnable =
			(dwords[13] & kModifyEnableMask) != 0;
		decoded.indirectObjectSizeUnits = dwords[14] >> 12;
		decoded.indirectObjectSizeModifyEnable =
			(dwords[14] & kModifyEnableMask) != 0;
		decoded.instructionSizeUnits = dwords[kInstructionSizeDword] >> 12;
		decoded.instructionSizeModifyEnable =
			(dwords[kInstructionSizeDword] & kModifyEnableMask) != 0;
		decoded.bindlessSurfaceSizeRaw = dwords[18] >> 12;
		decoded.bindlessSamplerSizeRaw = dwords[21] >> 12;

		state = decoded;
		packetDwordCount = kPacketDwordCount;
		return Success;
	}

private:
	static HeapBase DecodeHeapBase(const uint32_t* dwords, size_t dword)
	{
		HeapBase base = {};
		base.address = ((uint64_t)dwords[dword + 1] << 32)
			| (dwords[dword] & kAddressLowMask);
		base.mocs = (dwords[dword] & kMocsMask) >> 4;
		base.modifyEnable = (dwords[dword] & kModifyEnableMask) != 0;
		return base;
	}

	static const size_t kPacketDwordCount = 22;
	static const uint32_t kHeader = UINT32_C(0x61010014);
	static const uint32_t kBaseReservedMask = UINT32_C(0x0000080e);
	static const uint32_t kMocsMask = UINT32_C(0x000007f0);
	static const uint32_t kStatelessDataPortMocsMask = UINT32_C(0x007f0000);
	static const uint32_t kModifyEnableMask = UINT32_C(1);
	static const uint32_t kAddressLowMask = UINT32_C(0xfffff000);
	static const uint32_t kStatelessMocsReservedMask = UINT32_C(0xff80ffff);
	static const uint32_t kSizeReservedMask = UINT32_C(0x00000ffe);
	static const uint32_t kBindlessSizeReservedMask = UINT32_C(0x00000fff);
	static const uint32_t kAddressAbove48BitsMask = UINT32_C(0xffff0000);
};

#endif // INTEL_N100_GEN12_STATE_BASE_ADDRESS_DECODER_H
