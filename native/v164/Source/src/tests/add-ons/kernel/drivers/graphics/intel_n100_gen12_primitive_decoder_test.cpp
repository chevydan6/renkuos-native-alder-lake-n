// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>

#include <IntelN100Gen12PrimitiveDecoder.h>

using Decoder = IntelN100Gen12PrimitiveDecoder;


static void
TestDecodesDynamicDirectDrawFields()
{
	const uint32_t packet[] = {
		UINT32_C(0x7b000808),
		0,					// ANV uses separate VF_TOPOLOGY state
		3,					// vertex count
		7,					// first vertex
		2,					// instance count
		9,					// first instance
		0,					// base vertex
		7,					// extended first vertex
		9,					// extended first instance
		0,					// direct draw ID
		UINT32_C(0x05000000)	// next packet: MI_BATCH_BUFFER_END
	};

	Decoder::Draw draw = {};
	assert(Decoder::Decode(packet, sizeof(packet) / sizeof(packet[0]), draw)
		== Decoder::Success);
	assert(Decoder::kDwordCount == 10);
	assert(!draw.geometry.indexed);
	assert(draw.geometry.firstVertex == 7);
	assert(draw.geometry.vertexCount == 3);
	assert(draw.geometry.firstIndex == 0 && draw.geometry.indexCount == 0);
	assert(draw.geometry.vertexOffset == 0);
	assert(draw.instanceCount == 2 && draw.firstInstance == 9);
}


static void
TestAcceptsDifferentDrawFieldsAndZeroWorkDraw()
{
	uint32_t packet[] = {
		UINT32_C(0x7b000808), 0, 4, 2, 1, 0, 0, 2, 0, 0
	};
	Decoder::Draw draw = {};
	assert(Decoder::Decode(packet, 10, draw) == Decoder::Success);
	assert(draw.geometry.firstVertex == 2 && draw.geometry.vertexCount == 4);
	packet[2] = 7;
	packet[3] = 11;
	packet[4] = 3;
	packet[5] = 5;
	packet[7] = 11;
	packet[8] = 5;
	assert(Decoder::Decode(packet, 10, draw) == Decoder::Success);
	assert(draw.geometry.firstVertex == 11 && draw.geometry.vertexCount == 7);
	assert(draw.instanceCount == 3 && draw.firstInstance == 5);

	packet[2] = 0;
	packet[3] = 0;
	packet[4] = 0;
	packet[5] = 0;
	packet[7] = 0;
	packet[8] = 0;
	assert(Decoder::Decode(packet, 10, draw) == Decoder::Success);
	assert(draw.geometry.vertexCount == 0 && draw.instanceCount == 0);
}


static void
TestDecodesIndexedDirectDrawFields()
{
	const uint32_t packet[] = {
		UINT32_C(0x7b000808),
		UINT32_C(1) << 8, // RANDOM vertex access selects the index buffer
		6,                // index count
		3,                // first index
		2,                // instance count
		5,                // first instance
		UINT32_C(0xfffffffe), // signed base vertex
		UINT32_C(0xfffffffe), // extended base vertex mirrors the signed field
		5,                // extended first instance
		0                 // direct draw ID
	};

	Decoder::Draw draw = {};
	assert(Decoder::Decode(packet, sizeof(packet) / sizeof(packet[0]), draw)
		== Decoder::Success);
	assert(draw.geometry.indexed);
	assert(draw.geometry.firstIndex == 3 && draw.geometry.indexCount == 6);
	assert(draw.geometry.vertexOffset == -2);
	assert(draw.geometry.firstVertex == 0 && draw.geometry.vertexCount == 0);
	assert(draw.instanceCount == 2 && draw.firstInstance == 5);
}


static void
TestRejectsMalformedOrUnsupportedPrimitivePackets()
{
	const uint32_t validPacket[] = {
		UINT32_C(0x7b000808), 0, 3, 0, 1, 0, 0, 0, 0, 0
	};
	Decoder::Draw draw = {};
	draw.instanceCount = 99;
	assert(Decoder::Decode(validPacket, 9, draw) == Decoder::TruncatedPacket);
	assert(draw.instanceCount == 0);

	uint32_t packet[10];
	for (unsigned i = 0; i < 10; ++i)
		packet[i] = validPacket[i];
	packet[0] |= UINT32_C(1) << 8;
	assert(Decoder::Decode(packet, 10, draw) == Decoder::UnsupportedMode);
	packet[0] = validPacket[0] | (UINT32_C(1) << 9);
	assert(Decoder::Decode(packet, 10, draw) == Decoder::UnsupportedMode);
	packet[0] = validPacket[0] | (UINT32_C(1) << 10);
	assert(Decoder::Decode(packet, 10, draw) == Decoder::UnsupportedMode);
	packet[0] = validPacket[0];

	packet[1] = 4;	// effective topology belongs to tracked VF_TOPOLOGY state
	assert(Decoder::Decode(packet, 10, draw) == Decoder::UnsupportedMode);
	packet[1] = 7;
	assert(Decoder::Decode(packet, 10, draw) == Decoder::UnsupportedMode);
	packet[1] = UINT32_C(1) << 8;
	assert(Decoder::Decode(packet, 10, draw) == Decoder::Success);
	packet[6] = 1;
	assert(Decoder::Decode(packet, 10, draw) == Decoder::InvalidField);
	packet[1] = UINT32_C(1) << 9;
	assert(Decoder::Decode(packet, 10, draw) == Decoder::UnsupportedMode);
	packet[1] = UINT32_C(1) << 10;
	assert(Decoder::Decode(packet, 10, draw) == Decoder::InvalidField);

	for (unsigned i = 0; i < 10; ++i)
		packet[i] = validPacket[i];
	packet[6] = 1;
	assert(Decoder::Decode(packet, 10, draw) == Decoder::UnsupportedMode);
	packet[6] = 0;
	packet[7] = 1;
	assert(Decoder::Decode(packet, 10, draw) == Decoder::InvalidField);
	packet[7] = 0;
	packet[8] = 1;
	assert(Decoder::Decode(packet, 10, draw) == Decoder::InvalidField);
	packet[8] = 0;
	packet[9] = 1;
	assert(Decoder::Decode(packet, 10, draw) == Decoder::UnsupportedMode);
}


static void
TestRejectsNullInput()
{
	Decoder::Draw draw = {};
	assert(Decoder::Decode(NULL, 10, draw) == Decoder::InvalidArgument);
	assert(Decoder::Decode(NULL, 0, draw) == Decoder::InvalidArgument);
}


int
main()
{
	TestDecodesDynamicDirectDrawFields();
	TestAcceptsDifferentDrawFieldsAndZeroWorkDraw();
	TestDecodesIndexedDirectDrawFields();
	TestRejectsMalformedOrUnsupportedPrimitivePackets();
	TestRejectsNullInput();
	return 0;
}
