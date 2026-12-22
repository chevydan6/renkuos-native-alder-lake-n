// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>

#include <IntelN100Gen12VertexInputDecoder.h>

using Decoder = IntelN100Gen12VertexInputDecoder;


static void
TestDecodesPartialVertexBufferRecordsInPacketOrder()
{
	const uint32_t packet[] = {
		UINT32_C(0x78080007),	// two four-dword records; dword length = 4 * 2 - 1
		UINT32_C(0x16124010),	// index 5, L3 disable, MOCS, address modify, pitch 16
		UINT32_C(0x23456000),
		UINT32_C(0x00000001),
		UINT32_C(0x00000100),
		UINT32_C(0x0c032000),	// index 3, null buffer, MOCS 3
		0,
		0,
		0,
		UINT32_C(0x05000000)	// next command is not part of this packet
	};
	Decoder::VertexBufferRecord records[2] = {};
	size_t recordCount = 99;
	size_t packetDwordCount = 99;

	assert(Decoder::DecodeVertexBuffers(packet, 10, records, 2,
		recordCount, packetDwordCount) == Decoder::Success);
	assert(recordCount == 2 && packetDwordCount == 9);
	assert(records[0].vertexBufferIndex == 5);
	assert(records[0].bufferPitch == 16);
	assert(!records[0].nullVertexBuffer);
	assert(records[0].addressModifyEnable);
	assert(records[0].mocs == 0x12);
	assert(records[0].l3BypassDisable);
	assert(records[0].bufferStartingAddress == UINT64_C(0x0000000123456000));
	assert(records[0].bufferSize == 0x100);
	assert(records[1].vertexBufferIndex == 3);
	assert(records[1].nullVertexBuffer);
	assert(records[1].mocs == 3);
	assert(records[1].bufferStartingAddress == 0);
	assert(records[1].bufferSize == 0);
}


static void
TestDecodesSparseRawVertexElementFormatsAndControls()
{
	const uint32_t packet[] = {
		UINT32_C(0x78090003),	// two two-dword elements; dword length = 2 * 2 - 1
		UINT32_C(0x0a00000c),	// valid, VB 2, format 0, offset 12
		UINT32_C(0x12070000),	// C0=SRC, C1=0, C2=NOSTORE, C3=PID
		UINT32_C(0x7e400004),	// valid, VB 31, format 64, offset 4
		UINT32_C(0x43210000)	// C0=STORE_1_INT, C1=STORE_1_FP, C2=STORE_0, C3=STORE_SRC
	};
	Decoder::VertexElementRecord records[2] = {};
	size_t recordCount = 0;
	size_t packetDwordCount = 0;

	assert(Decoder::DecodeVertexElements(packet, 5, records, 2,
		recordCount, packetDwordCount) == Decoder::Success);
	assert(recordCount == 2 && packetDwordCount == 5);
	assert(records[0].valid);
	assert(records[0].vertexBufferIndex == 2);
	assert(records[0].sourceElementOffset == 12);
	assert(records[0].sourceElementFormat == 0);
	assert(records[0].componentControl[0] == 1);
	assert(records[0].componentControl[1] == 2);
	assert(records[0].componentControl[2] == 0);
	assert(records[0].componentControl[3] == 7);
	assert(records[1].vertexBufferIndex == 31);
	assert(records[1].sourceElementOffset == 4);
	assert(records[1].sourceElementFormat == 64);
	assert(records[1].componentControl[0] == 4);
	assert(records[1].componentControl[1] == 3);
	assert(records[1].componentControl[2] == 2);
	assert(records[1].componentControl[3] == 1);
}


static void
TestPreservesUnrecognizedNineBitFormatForLaterValidation()
{
	const uint32_t packet[] = {
		UINT32_C(0x78090001),
		UINT32_C(0x03ff0000),	// format ID 511; decoder preserves raw code
		UINT32_C(0x10000000)
	};
	Decoder::VertexElementRecord record = {};
	size_t recordCount = 0;
	size_t packetDwordCount = 0;

	assert(Decoder::DecodeVertexElements(packet, 3, &record, 1,
		recordCount, packetDwordCount) == Decoder::Success);
	assert(recordCount == 1 && packetDwordCount == 3);
	assert(record.sourceElementFormat == 511);
}


static void
TestRejectsMalformedVertexBufferPacketWithoutPartialOutput()
{
	const uint32_t validPacket[] = {
		UINT32_C(0x78080003), UINT32_C(1) << 16, 0, 0, 0
	};
	Decoder::VertexBufferRecord record = {};
	size_t recordCount = 77;
	size_t packetDwordCount = 77;

	assert(Decoder::DecodeVertexBuffers(validPacket, 4, &record, 1,
		recordCount, packetDwordCount) == Decoder::TruncatedPacket);
	assert(recordCount == 0 && packetDwordCount == 0);
	assert(Decoder::DecodeVertexBuffers(validPacket, 5, &record, 0,
		recordCount, packetDwordCount) == Decoder::OutputCapacityExceeded);
	assert(recordCount == 0 && packetDwordCount == 0);

	uint32_t packet[5] = {};
	for (size_t i = 0; i < 5; ++i)
		packet[i] = validPacket[i];
	packet[0] = UINT32_C(0x78080002);	// wrong four-dword group length
	assert(Decoder::DecodeVertexBuffers(packet, 5, &record, 1,
		recordCount, packetDwordCount) == Decoder::InvalidLength);
	packet[0] = UINT32_C(0x78090003);	// wrong command identifier
	assert(Decoder::DecodeVertexBuffers(packet, 5, &record, 1,
		recordCount, packetDwordCount) == Decoder::InvalidHeader);
	packet[0] = validPacket[0];
	packet[0] |= UINT32_C(1) << 8;	// reserved header bit
	assert(Decoder::DecodeVertexBuffers(packet, 5, &record, 1,
		recordCount, packetDwordCount) == Decoder::InvalidHeader);
	packet[0] = validPacket[0];
	packet[1] = UINT32_C(1) << 12;	// reserved DW0 bit
	assert(Decoder::DecodeVertexBuffers(packet, 5, &record, 1,
		recordCount, packetDwordCount) == Decoder::InvalidReservedBits);
	assert(recordCount == 0 && packetDwordCount == 0);
}


static void
TestRejectsZeroMocsWithoutPartialOutput()
{
	const uint32_t packet[] = {
		UINT32_C(0x78080003), 0, 0, 0, 0
	};
	Decoder::VertexBufferRecord record = {};
	size_t recordCount = 17;
	size_t packetDwordCount = 19;

	assert(Decoder::DecodeVertexBuffers(packet, 5, &record, 1,
		recordCount, packetDwordCount) == Decoder::InvalidMocs);
	assert(recordCount == 0 && packetDwordCount == 0);
}


static void
TestRejectsMalformedVertexElementPacketAndUndefinedControls()
{
	const uint32_t validPacket[] = {
		UINT32_C(0x78090001), 0, 0
	};
	Decoder::VertexElementRecord record = {};
	size_t recordCount = 77;
	size_t packetDwordCount = 77;

	assert(Decoder::DecodeVertexElements(validPacket, 2, &record, 1,
		recordCount, packetDwordCount) == Decoder::TruncatedPacket);
	assert(recordCount == 0 && packetDwordCount == 0);
	assert(Decoder::DecodeVertexElements(validPacket, 3, &record, 0,
		recordCount, packetDwordCount) == Decoder::OutputCapacityExceeded);
	assert(recordCount == 0 && packetDwordCount == 0);

	uint32_t packet[3] = {};
	for (size_t i = 0; i < 3; ++i)
		packet[i] = validPacket[i];
	packet[0] = UINT32_C(0x78090002);	// element records have an odd length field
	assert(Decoder::DecodeVertexElements(packet, 3, &record, 1,
		recordCount, packetDwordCount) == Decoder::InvalidLength);
	packet[0] = UINT32_C(0x78080001);
	assert(Decoder::DecodeVertexElements(packet, 3, &record, 1,
		recordCount, packetDwordCount) == Decoder::InvalidHeader);
	packet[0] = validPacket[0];
	packet[1] = UINT32_C(1) << 12;	// reserved DW0 bit
	assert(Decoder::DecodeVertexElements(packet, 3, &record, 1,
		recordCount, packetDwordCount) == Decoder::InvalidReservedBits);
	packet[1] = 0;
	packet[2] = 1;	// reserved DW1 low bit
	assert(Decoder::DecodeVertexElements(packet, 3, &record, 1,
		recordCount, packetDwordCount) == Decoder::InvalidReservedBits);

	packet[2] = UINT32_C(5) << 28;	// undefined Component 0 control value 5
	assert(Decoder::DecodeVertexElements(packet, 3, &record, 1,
		recordCount, packetDwordCount) == Decoder::InvalidComponentControl);
	packet[2] = UINT32_C(6) << 28;	// undefined Component 0 control value 6
	assert(Decoder::DecodeVertexElements(packet, 3, &record, 1,
		recordCount, packetDwordCount) == Decoder::InvalidComponentControl);
}


static void
TestMaximumLengthPacketsFitFixedCallerStorage()
{
	uint32_t vertexBufferPacket[257] = {};
	vertexBufferPacket[0] = UINT32_C(0x780800ff);	// 64 four-dword records
	for (size_t i = 0; i < 64; ++i)
		vertexBufferPacket[1 + i * 4] = UINT32_C(1) << 16;
	Decoder::VertexBufferRecord vertexBuffers[64] = {};
	size_t recordCount = 0;
	size_t packetDwordCount = 0;
	assert(Decoder::DecodeVertexBuffers(vertexBufferPacket, 257, vertexBuffers,
		64, recordCount, packetDwordCount) == Decoder::Success);
	assert(recordCount == 64 && packetDwordCount == 257);

	uint32_t vertexElementPacket[257] = {};
	vertexElementPacket[0] = UINT32_C(0x780900ff);	// 128 two-dword records
	Decoder::VertexElementRecord vertexElements[128] = {};
	assert(Decoder::DecodeVertexElements(vertexElementPacket, 257, vertexElements,
		128, recordCount, packetDwordCount) == Decoder::Success);
	assert(recordCount == 128 && packetDwordCount == 257);
}


static void
TestRejectsNullInputOrOutputArguments()
{
	Decoder::VertexBufferRecord bufferRecord = {};
	Decoder::VertexElementRecord elementRecord = {};
	size_t recordCount = 0;
	size_t packetDwordCount = 0;
	const uint32_t vbPacket[] = {UINT32_C(0x78080003), UINT32_C(1) << 16,
		0, 0, 0};
	const uint32_t vePacket[] = {UINT32_C(0x78090001), 0, 0};

	assert(Decoder::DecodeVertexBuffers(NULL, 5, &bufferRecord, 1,
		recordCount, packetDwordCount) == Decoder::InvalidArgument);
	assert(Decoder::DecodeVertexBuffers(vbPacket, 5, NULL, 1,
		recordCount, packetDwordCount) == Decoder::InvalidArgument);
	assert(Decoder::DecodeVertexElements(NULL, 3, &elementRecord, 1,
		recordCount, packetDwordCount) == Decoder::InvalidArgument);
	assert(Decoder::DecodeVertexElements(vePacket, 3, NULL, 1,
		recordCount, packetDwordCount) == Decoder::InvalidArgument);
}


int
main()
{
	TestDecodesPartialVertexBufferRecordsInPacketOrder();
	TestDecodesSparseRawVertexElementFormatsAndControls();
	TestPreservesUnrecognizedNineBitFormatForLaterValidation();
	TestRejectsMalformedVertexBufferPacketWithoutPartialOutput();
	TestRejectsZeroMocsWithoutPartialOutput();
	TestRejectsMalformedVertexElementPacketAndUndefinedControls();
	TestMaximumLengthPacketsFitFixedCallerStorage();
	TestRejectsNullInputOrOutputArguments();
	return 0;
}
