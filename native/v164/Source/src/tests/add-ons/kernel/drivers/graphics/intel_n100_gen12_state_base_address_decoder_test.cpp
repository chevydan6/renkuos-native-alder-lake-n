// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include <IntelN100Gen12StateBaseAddressDecoder.h>

using Decoder = IntelN100Gen12StateBaseAddressDecoder;

static const size_t kPacketLength = 22;


static void
SetBase(uint32_t* dwords, size_t dword, uint64_t address, uint32_t mocs,
	bool modifyEnable)
{
	dwords[dword] = ((uint32_t)address & UINT32_C(0xfffff000))
		| ((mocs & UINT32_C(0x7f)) << 4) | (modifyEnable ? 1 : 0);
	dwords[dword + 1] = (uint32_t)(address >> 32);
}


static void
MakeValidPacket(uint32_t* dwords)
{
	memset(dwords, 0, (kPacketLength + 1) * sizeof(uint32_t));
	dwords[0] = UINT32_C(0x61010014);
	SetBase(dwords, 1, UINT64_C(0x0000123456789000), 0x11, true);
	dwords[3] = UINT32_C(0x55) << 16;
	SetBase(dwords, 4, UINT64_C(0x000023456789a000), 0x22, false);
	SetBase(dwords, 6, UINT64_C(0x00003456789ab000), 0x33, true);
	SetBase(dwords, 8, UINT64_C(0x0000456789abc000), 0x44, false);
	SetBase(dwords, 10, UINT64_C(0x000056789abcd000), 0x55, true);
	dwords[12] = (UINT32_C(0x12345) << 12) | 1;
	dwords[13] = UINT32_C(0x23456) << 12;
	dwords[14] = (UINT32_C(0x34567) << 12) | 1;
	dwords[15] = (UINT32_C(0x45678) << 12) | 1;
	SetBase(dwords, 16, UINT64_C(0x00006789abcde000), 0x66, false);
	dwords[18] = UINT32_C(0x56789) << 12;
	SetBase(dwords, 19, UINT64_C(0x0000789abcdef000), 0x77, true);
	dwords[21] = UINT32_C(0x6789a) << 12;
	dwords[22] = UINT32_C(0x05000000); // trailing command, not part of SBA
}


static void
SetSentinel(Decoder::State& state)
{
	state.generalState = {1, 1, true};
	state.surfaceState = {2, 2, true};
	state.dynamicState = {3, 3, true};
	state.indirectObject = {4, 4, true};
	state.instruction = {5, 5, true};
	state.bindlessSurface = {6, 6, true};
	state.bindlessSampler = {7, 7, true};
	state.statelessDataPortMocs = 1;
	state.generalStateSizeUnits = 1;
	state.generalStateSizeModifyEnable = true;
	state.dynamicStateSizeUnits = 1;
	state.dynamicStateSizeModifyEnable = true;
	state.indirectObjectSizeUnits = 1;
	state.indirectObjectSizeModifyEnable = true;
	state.instructionSizeUnits = 1;
	state.instructionSizeModifyEnable = true;
	state.bindlessSurfaceSizeRaw = 1;
	state.bindlessSamplerSizeRaw = 1;
}


static bool
IsZero(const Decoder::State& state)
{
	return state.generalState.address == 0 && state.generalState.mocs == 0
		&& !state.generalState.modifyEnable
		&& state.surfaceState.address == 0 && state.surfaceState.mocs == 0
		&& !state.surfaceState.modifyEnable
		&& state.dynamicState.address == 0 && state.dynamicState.mocs == 0
		&& !state.dynamicState.modifyEnable
		&& state.indirectObject.address == 0 && state.indirectObject.mocs == 0
		&& !state.indirectObject.modifyEnable
		&& state.instruction.address == 0 && state.instruction.mocs == 0
		&& !state.instruction.modifyEnable
		&& state.bindlessSurface.address == 0
		&& state.bindlessSurface.mocs == 0
		&& !state.bindlessSurface.modifyEnable
		&& state.bindlessSampler.address == 0
		&& state.bindlessSampler.mocs == 0
		&& !state.bindlessSampler.modifyEnable
		&& state.statelessDataPortMocs == 0
		&& state.generalStateSizeUnits == 0
		&& !state.generalStateSizeModifyEnable
		&& state.dynamicStateSizeUnits == 0
		&& !state.dynamicStateSizeModifyEnable
		&& state.indirectObjectSizeUnits == 0
		&& !state.indirectObjectSizeModifyEnable
		&& state.instructionSizeUnits == 0
		&& !state.instructionSizeModifyEnable
		&& state.bindlessSurfaceSizeRaw == 0
		&& state.bindlessSamplerSizeRaw == 0;
}


static void
ExpectFailure(const uint32_t* dwords, size_t dwordCount,
	Decoder::Result expected)
{
	Decoder::State state = {};
	SetSentinel(state);
	size_t packetDwordCount = 99;
	assert(Decoder::Decode(dwords, dwordCount, state, packetDwordCount)
		== expected);
	assert(IsZero(state));
	assert(packetDwordCount == 0);
}


static void
TestDecodesEveryFieldAndIgnoresTrailingCommand()
{
	uint32_t packet[kPacketLength + 1];
	MakeValidPacket(packet);
	Decoder::State state = {};
	size_t packetDwordCount = 99;

	assert(Decoder::Decode(packet, kPacketLength + 1, state,
		packetDwordCount) == Decoder::Success);
	assert(packetDwordCount == kPacketLength);
	assert(state.generalState.address == UINT64_C(0x0000123456789000));
	assert(state.generalState.mocs == 0x11 && state.generalState.modifyEnable);
	assert(state.surfaceState.address == UINT64_C(0x000023456789a000));
	assert(state.surfaceState.mocs == 0x22 && !state.surfaceState.modifyEnable);
	assert(state.dynamicState.address == UINT64_C(0x00003456789ab000));
	assert(state.dynamicState.mocs == 0x33 && state.dynamicState.modifyEnable);
	assert(state.indirectObject.address == UINT64_C(0x0000456789abc000));
	assert(state.indirectObject.mocs == 0x44
		&& !state.indirectObject.modifyEnable);
	assert(state.instruction.address == UINT64_C(0x000056789abcd000));
	assert(state.instruction.mocs == 0x55 && state.instruction.modifyEnable);
	assert(state.bindlessSurface.address == UINT64_C(0x00006789abcde000));
	assert(state.bindlessSurface.mocs == 0x66
		&& !state.bindlessSurface.modifyEnable);
	assert(state.bindlessSampler.address == UINT64_C(0x0000789abcdef000));
	assert(state.bindlessSampler.mocs == 0x77
		&& state.bindlessSampler.modifyEnable);
	assert(state.statelessDataPortMocs == 0x55);
	assert(state.generalStateSizeUnits == 0x12345
		&& state.generalStateSizeModifyEnable);
	assert(state.dynamicStateSizeUnits == 0x23456
		&& !state.dynamicStateSizeModifyEnable);
	assert(state.indirectObjectSizeUnits == 0x34567
		&& state.indirectObjectSizeModifyEnable);
	assert(state.instructionSizeUnits == 0x45678
		&& state.instructionSizeModifyEnable);
	assert(state.bindlessSurfaceSizeRaw == 0x56789);
	assert(state.bindlessSamplerSizeRaw == 0x6789a);
}


static void
TestDecodesZeroAndMaximumModifiedAddresses()
{
	uint32_t packet[kPacketLength + 1];
	MakeValidPacket(packet);
	SetBase(packet, 1, 0, 0x12, true);
	SetBase(packet, 4, UINT64_C(0x0000fffffffff000), 0x34, true);
	Decoder::State state = {};
	size_t packetDwordCount = 0;

	assert(Decoder::Decode(packet, kPacketLength + 1, state,
		packetDwordCount) == Decoder::Success);
	assert(packetDwordCount == kPacketLength);
	assert(state.generalState.address == 0);
	assert(state.generalState.mocs == 0x12 && state.generalState.modifyEnable);
	assert(state.surfaceState.address == UINT64_C(0x0000fffffffff000));
	assert(state.surfaceState.mocs == 0x34 && state.surfaceState.modifyEnable);
}


static void
TestRejectsTruncationAndWrongHeader()
{
	uint32_t packet[kPacketLength + 1];
	MakeValidPacket(packet);
	ExpectFailure(packet, kPacketLength - 1, Decoder::TruncatedPacket);

	packet[0] = UINT32_C(0x61020014);
	ExpectFailure(packet, kPacketLength + 1, Decoder::InvalidHeader);
}


static void
TestRejectsReservedBitsInEveryWordClass()
{
	uint32_t packet[kPacketLength + 1];
	MakeValidPacket(packet);
	const size_t baseDwords[] = {1, 4, 6, 8, 10, 16, 19};
	const uint32_t baseReservedBits[] = {1U << 1, 1U << 2, 1U << 3,
		1U << 11};
	for (size_t i = 0; i < sizeof(baseDwords) / sizeof(baseDwords[0]); ++i) {
		for (size_t bit = 0;
			bit < sizeof(baseReservedBits) / sizeof(baseReservedBits[0]); ++bit) {
			MakeValidPacket(packet);
			packet[baseDwords[i]] |= baseReservedBits[bit];
			ExpectFailure(packet, kPacketLength + 1,
				Decoder::InvalidReservedBits);
		}
	}

	MakeValidPacket(packet);
	packet[3] |= 1U;
	ExpectFailure(packet, kPacketLength + 1, Decoder::InvalidReservedBits);
	MakeValidPacket(packet);
	packet[3] |= UINT32_C(1) << 31;
	ExpectFailure(packet, kPacketLength + 1, Decoder::InvalidReservedBits);

	const size_t sizedDwords[] = {12, 13, 14, 15};
	const uint32_t sizeReservedBits[] = {1U << 1, 1U << 11};
	for (size_t i = 0; i < sizeof(sizedDwords) / sizeof(sizedDwords[0]); ++i) {
		for (size_t bit = 0;
			bit < sizeof(sizeReservedBits) / sizeof(sizeReservedBits[0]); ++bit) {
			MakeValidPacket(packet);
			packet[sizedDwords[i]] |= sizeReservedBits[bit];
			ExpectFailure(packet, kPacketLength + 1,
				Decoder::InvalidReservedBits);
		}
	}

	const size_t bindlessSizeDwords[] = {18, 21};
	const uint32_t bindlessReservedBits[] = {1U, 1U << 11};
	for (size_t i = 0;
		i < sizeof(bindlessSizeDwords) / sizeof(bindlessSizeDwords[0]); ++i) {
		for (size_t bit = 0;
			bit < sizeof(bindlessReservedBits) / sizeof(bindlessReservedBits[0]);
			++bit) {
			MakeValidPacket(packet);
			packet[bindlessSizeDwords[i]] |= bindlessReservedBits[bit];
			ExpectFailure(packet, kPacketLength + 1,
				Decoder::InvalidReservedBits);
		}
	}
}


static void
TestRejectsZeroMocsInEveryField()
{
	uint32_t packet[kPacketLength + 1];
	MakeValidPacket(packet);
	const size_t baseDwords[] = {1, 4, 6, 8, 10, 16, 19};
	for (size_t i = 0; i < sizeof(baseDwords) / sizeof(baseDwords[0]); ++i) {
		MakeValidPacket(packet);
		packet[baseDwords[i]] &= ~UINT32_C(0x000007f0);
		ExpectFailure(packet, kPacketLength + 1, Decoder::InvalidMocs);
	}

	MakeValidPacket(packet);
	packet[3] = 0;
	ExpectFailure(packet, kPacketLength + 1, Decoder::InvalidMocs);
}


static void
TestRejectsModifiedAddressesAbove48Bits()
{
	uint32_t packet[kPacketLength + 1];
	const size_t baseDwords[] = {1, 4, 6, 8, 10, 16, 19};
	for (size_t i = 0; i < sizeof(baseDwords) / sizeof(baseDwords[0]); ++i) {
		MakeValidPacket(packet);
		packet[baseDwords[i]] |= 1U;
		packet[baseDwords[i] + 1] = UINT32_C(0x00010000);
		ExpectFailure(packet, kPacketLength + 1, Decoder::InvalidAddress);
	}
}


static void
TestPreservesUnmodifiedAddressAbove48Bits()
{
	uint32_t packet[kPacketLength + 1];
	MakeValidPacket(packet);
	packet[1] &= ~1U;
	packet[2] = UINT32_C(0xabcd1234);
	Decoder::State state = {};
	size_t packetDwordCount = 0;
	assert(Decoder::Decode(packet, kPacketLength + 1, state,
		packetDwordCount) == Decoder::Success);
	assert(state.generalState.address == UINT64_C(0xabcd123456789000));
	assert(packetDwordCount == kPacketLength);
}


static void
TestRejectsNullInputAndZerosOutputs()
{
	Decoder::State state = {};
	SetSentinel(state);
	size_t packetDwordCount = 99;
	assert(Decoder::Decode(NULL, kPacketLength, state, packetDwordCount)
		== Decoder::InvalidArgument);
	assert(IsZero(state));
	assert(packetDwordCount == 0);
}


int
main()
{
	TestDecodesEveryFieldAndIgnoresTrailingCommand();
	TestDecodesZeroAndMaximumModifiedAddresses();
	TestRejectsTruncationAndWrongHeader();
	TestRejectsReservedBitsInEveryWordClass();
	TestRejectsZeroMocsInEveryField();
	TestRejectsModifiedAddressesAbove48Bits();
	TestPreservesUnmodifiedAddressAbove48Bits();
	TestRejectsNullInputAndZerosOutputs();
	return 0;
}
