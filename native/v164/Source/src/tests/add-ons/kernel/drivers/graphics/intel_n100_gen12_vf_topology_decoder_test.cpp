// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>

#include <IntelN100Gen12VfTopologyDecoder.h>

using Decoder = IntelN100Gen12VfTopologyDecoder;


static void
TestDecodesVulkanPrimitiveTopologies()
{
	static const uint32_t topologies[] = {
		1, 2, 3, 4, 5, 6, 9, 10, 11, 12, 32, 33, 63
	};
	for (uint32_t topology : topologies) {
		const uint32_t packet[] = {UINT32_C(0x784b0000), topology};
		uint32_t decoded = UINT32_MAX;
		assert(Decoder::Decode(packet, 2, decoded) == Decoder::Success);
		assert(decoded == topology);
	}
}


static void
TestRejectsInvalidAndMalformedTopologyPackets()
{
	const uint32_t validPacket[] = {UINT32_C(0x784b0000), 4};
	uint32_t topology = UINT32_MAX;
	assert(Decoder::Decode(validPacket, 1, topology)
		== Decoder::TruncatedPacket);
	assert(topology == 0);

	uint32_t packet[] = {UINT32_C(0x784b0000), 4};
	packet[0] |= UINT32_C(1) << 8;
	assert(Decoder::Decode(packet, 2, topology) == Decoder::InvalidHeader);
	packet[0] = validPacket[0];

	static const uint32_t invalidTopologies[] = {0, 7, 8, 13, 31};
	for (uint32_t invalid : invalidTopologies) {
		packet[1] = invalid;
		assert(Decoder::Decode(packet, 2, topology)
			== Decoder::InvalidTopology);
		assert(topology == 0);
	}

	packet[1] = UINT32_C(1) << 8;
	assert(Decoder::Decode(packet, 2, topology) == Decoder::InvalidField);
	assert(Decoder::Decode(NULL, 2, topology) == Decoder::InvalidArgument);
}


int
main()
{
	TestDecodesVulkanPrimitiveTopologies();
	TestRejectsInvalidAndMalformedTopologyPackets();
	return 0;
}
