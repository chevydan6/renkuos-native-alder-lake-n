// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <IntelN100Gen12PushConstantPolicy.h>

using Policy = IntelN100Gen12PushConstantPolicy;

struct ReadContext {
	uint64_t base;
	size_t bytes;
	uint8_t data[4096];
	unsigned reads;
};

static bool
ReadOwned(void* context, uint64_t address, size_t bytes, void* output)
{
	auto* source = static_cast<ReadContext*>(context);
	if (address < source->base || address - source->base > source->bytes
		|| bytes > source->bytes - (address - source->base))
		return false;
	memcpy(output, source->data + address - source->base, bytes);
	++source->reads;
	return true;
}

static void
WriteCapturedPacket(uint32_t* words, bool vertex, uint64_t address,
	uint16_t units = 1)
{
	memset(words, 0, Policy::kPacketDwords * sizeof(uint32_t));
	words[0] = (vertex ? UINT32_C(0x78150009) : UINT32_C(0x78170009))
		| (UINT32_C(4) << 8);
	words[2] = uint32_t(units) << 16;
	words[9] = (uint32_t)address;
	words[10] = (uint32_t)(address >> 32);
}

int
main()
{
	const uint64_t dynamicBase = UINT64_C(0x3c0000000);
	const size_t dynamicBytes = 2 * 1024 * 1024;
	const uint64_t clientConstants = UINT64_C(0x3c00581e0);
	const uint64_t ownerBase = UINT64_C(0x4c0000000);
	uint32_t vertexWords[Policy::kPacketDwords];
	uint32_t pixelWords[Policy::kPacketDwords];
	WriteCapturedPacket(vertexWords, true, clientConstants);
	WriteCapturedPacket(pixelWords, false, clientConstants);
	uint32_t sourceVertexWords[Policy::kPacketDwords];
	memcpy(sourceVertexWords, vertexWords, sizeof(sourceVertexWords));

	Policy::Packet vertex = {};
	Policy::Packet pixel = {};
	assert(Policy::Decode(vertexWords, Policy::kPacketDwords, 4,
		dynamicBase, dynamicBytes, vertex));
	assert(Policy::Decode(pixelWords, Policy::kPacketDwords, 4,
		dynamicBase, dynamicBytes, pixel));
	assert(vertex.stage == Policy::Vertex && pixel.stage == Policy::Pixel);
	assert(vertex.ranges[3].address == clientConstants
		&& vertex.ranges[3].bytes == 32);

	const uint64_t lateConstants = UINT64_C(0x3c0058420);
	uint32_t latePixelWords[Policy::kPacketDwords];
	WriteCapturedPacket(latePixelWords, false, lateConstants, 10);
	Policy::Packet latePixel = {};
	assert(Policy::Decode(latePixelWords, Policy::kPacketDwords, 4,
		dynamicBase, dynamicBytes, latePixel));
	assert(latePixel.ranges[3].address == lateConstants
		&& latePixel.ranges[3].bytes == 320);
	const Policy::Packet* capturedSequence[2] = {&vertex, &latePixel};
	ReadContext sequenceMemory = {clientConstants, 896, {}, 0};
	memset(sequenceMemory.data, 0x31, 32);
	memset(sequenceMemory.data + (lateConstants - clientConstants), 0x72, 320);
	Policy::Snapshot sequence = {};
	assert(Policy::Capture(capturedSequence, ReadOwned, &sequenceMemory, sequence));
	assert(sequence.size == 352 && sequenceMemory.reads == 2);
	assert(sequence.offsets[0][3] == 0 && sequence.offsets[1][3] == 32);
	assert(sequence.bytes[32] == 0x72 && sequence.bytes[351] == 0x72);
	assert(Policy::Relocate(latePixelWords, Policy::kPacketDwords, latePixel, 4,
		dynamicBase, dynamicBytes, sequence, ownerBase, 4096));
	Policy::Packet relocatedLarge = {};
	assert(Policy::Decode(latePixelWords, Policy::kPacketDwords, 4,
		ownerBase, 4096, relocatedLarge));
	assert(relocatedLarge.ranges[3].address == ownerBase + 32
		&& relocatedLarge.ranges[3].bytes == 320);

	ReadContext source = {clientConstants, 32, {}, 0};
	memset(source.data, 0x5a, sizeof(source.data));
	const Policy::Packet* pair[2] = {&vertex, &pixel};
	Policy::Snapshot snapshot = {};
	assert(Policy::Capture(pair, ReadOwned, &source, snapshot));
	assert(snapshot.size == 32 && source.reads == 1);
	assert(snapshot.bytes[0] == 0x5a);

	assert(Policy::Relocate(vertexWords, Policy::kPacketDwords, vertex, 4,
		dynamicBase, dynamicBytes, snapshot, ownerBase, 4096));
	assert(Policy::Relocate(pixelWords, Policy::kPacketDwords, pixel, 4,
		dynamicBase, dynamicBytes, snapshot, ownerBase, 4096));
	Policy::Packet relocated = {};
	assert(Policy::Decode(vertexWords, Policy::kPacketDwords, 4,
		ownerBase, 4096, relocated));
	assert(relocated.ranges[3].address == ownerBase
		&& relocated.ranges[3].bytes == 32);

	Policy::Packet rejected = {};
	assert(!Policy::Decode(sourceVertexWords, Policy::kPacketDwords, 3,
		dynamicBase, dynamicBytes, rejected));
	assert(!Policy::Decode(sourceVertexWords, Policy::kPacketDwords - 1, 4,
		dynamicBase, dynamicBytes, rejected));
	assert(!Policy::Decode(sourceVertexWords, Policy::kPacketDwords, 4,
		dynamicBase + dynamicBytes - 32, 32, rejected));
	uint32_t malformed[Policy::kPacketDwords];
	memcpy(malformed, sourceVertexWords, sizeof(malformed));
	malformed[9] |= 1;
	assert(!Policy::Decode(malformed, Policy::kPacketDwords, 4,
		dynamicBase, dynamicBytes, rejected));
	memcpy(malformed, sourceVertexWords, sizeof(malformed));
	malformed[2] = 0;
	assert(!Policy::Decode(malformed, Policy::kPacketDwords, 4,
		dynamicBase, dynamicBytes, rejected));
	assert(Policy::Decode(sourceVertexWords, Policy::kPacketDwords, 4,
		dynamicBase, dynamicBytes, vertex));

	uint32_t unchanged[Policy::kPacketDwords];
	memcpy(unchanged, sourceVertexWords, sizeof(unchanged));
	assert(!Policy::Relocate(sourceVertexWords, Policy::kPacketDwords, vertex, 4,
		dynamicBase, dynamicBytes, snapshot, ownerBase, 31));
	assert(memcmp(sourceVertexWords, unchanged, sizeof(unchanged)) == 0);

	ReadContext shortLease = {clientConstants, 31, {}, 0};
	const Policy::Packet* shortPair[2] = {&vertex, &pixel};
	assert(!Policy::Capture(shortPair, ReadOwned, &shortLease, snapshot));
	assert(snapshot.size == 0 && shortLease.reads == 0);
	puts("Captured Gen12 push-constant policy passed");
	return 0;
}
