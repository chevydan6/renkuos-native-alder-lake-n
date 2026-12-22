// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>

#include <IntelN100Gen12VfStateDecoder.h>

using Decoder = IntelN100Gen12VfStateDecoder;

static void
TestDecodesInstancingAndRejectsReservedBits()
{
	const uint32_t packet[] = {0x78490001, 0x00000102, 7};
	Decoder::Instancing result = {};
	assert(Decoder::DecodeInstancing(packet, 3, result) == Decoder::Success);
	assert(result.element == 2);
	assert(result.enabled);
	assert(result.stepRate == 7);

	const uint32_t reserved[] = {0x78490001, 0x00000142, 7};
	assert(Decoder::DecodeInstancing(reserved, 3, result)
		== Decoder::InvalidField);
	assert(result.element == 0 && !result.enabled && result.stepRate == 0);
	assert(Decoder::DecodeInstancing(packet, 2, result)
		== Decoder::TruncatedPacket);
}


static void
TestDecodesSystemValueTargetsAndClearsOnFailure()
{
	const uint32_t packet[] = {
		0x784a0000,
		UINT32_C(3) | (UINT32_C(2) << 13) | (UINT32_C(1) << 15)
			| (UINT32_C(5) << 16) | (UINT32_C(1) << 29)
			| (UINT32_C(1) << 31)
	};
	Decoder::SystemValues result = {};
	assert(Decoder::DecodeSystemValues(packet, 2, result)
		== Decoder::Success);
	assert(result.vertexId.enabled && result.vertexId.element == 3
		&& result.vertexId.component == 2);
	assert(result.instanceId.enabled && result.instanceId.element == 5
		&& result.instanceId.component == 1);

	const uint32_t reserved[] = {0x784a0000, packet[1] | (1u << 6)};
	assert(Decoder::DecodeSystemValues(reserved, 2, result)
		== Decoder::InvalidField);
	assert(!result.vertexId.enabled && !result.instanceId.enabled);
	assert(Decoder::DecodeSystemValues(packet, 1, result)
		== Decoder::TruncatedPacket);
}


static void
TestDecodesExtendedSystemTargetsAndRejectsUnknownSourceSelect()
{
	const uint32_t packet[] = {
		0x78560001,
		UINT32_C(4) | (UINT32_C(1) << 12) | (UINT32_C(2) << 13)
			| (UINT32_C(1) << 15) | (UINT32_C(6) << 16)
			| (UINT32_C(1) << 28) | (UINT32_C(1) << 29)
			| (UINT32_C(1) << 31),
		UINT32_C(8) | (UINT32_C(3) << 13) | (UINT32_C(1) << 15)
	};
	Decoder::ExtendedSystemValues result = {};
	assert(Decoder::DecodeExtendedSystemValues(packet, 3, result)
		== Decoder::Success);
	assert(result.values[0].enabled && result.values[0].element == 4
		&& result.values[0].component == 2
		&& result.values[0].sourceSelect == 1);
	assert(result.values[1].enabled && result.values[1].element == 6
		&& result.values[1].component == 1
		&& result.values[1].sourceSelect == 1);
	assert(result.values[2].enabled && result.values[2].element == 8
		&& result.values[2].component == 3);

	const uint32_t invalidSource[] = {
		0x78560001, packet[1] | (1u << 11), packet[2]
	};
	assert(Decoder::DecodeExtendedSystemValues(invalidSource, 3, result)
		== Decoder::InvalidField);
	assert(!result.values[0].enabled && !result.values[1].enabled
		&& !result.values[2].enabled);
	assert(Decoder::DecodeExtendedSystemValues(packet, 2, result)
		== Decoder::TruncatedPacket);
}


int
main()
{
	TestDecodesInstancingAndRejectsReservedBits();
	TestDecodesSystemValueTargetsAndClearsOnFailure();
	TestDecodesExtendedSystemTargetsAndRejectsUnknownSourceSelect();
	return 0;
}
