// SPDX-License-Identifier: MIT

#include "IntelN100Gen12ComputeStream.h"

#include <assert.h>


using Decoder = IntelN100Gen12ComputeStream;

// V152 physical compute diagnostic, complete primary.
static const uint32_t kPhysical[] = {
	0x7a000204, 0x00101000, 0x00000000, 0x00000000,
	0x00000000, 0x00000000, 0x7a000204, 0x00103001,
	0x00000000, 0x00000000, 0x00000000, 0x00000000,
	0x69041310, 0x61010014, 0x00000041, 0x00000000,
	0x00040000, 0xc0000041, 0x00000000, 0xc0000041,
	0x00000003, 0x00000041, 0x00000000, 0x00000041,
	0x00000003, 0xc0000001, 0xfffff001, 0xfffff001,
	0xc0000001, 0x40000041, 0x00000001, 0xfffff000,
	0x00000041, 0x00000000, 0x00000000, 0x7a000004,
	0x0000040c, 0x00000000, 0x00000000, 0x00000000,
	0x00000000, 0x791c0007, 0x00000000, 0x00000000,
	0x00000000, 0x00000000, 0xf1bf173d, 0x53d97b95,
	0xae2ae662, 0x008844cc, 0x7a000204, 0x50107021,
	0xffffe100, 0x0000effe, 0x00000001, 0x00000000,
	0x7a000404, 0x00000c1c, 0x00000000, 0x00000000,
	0x00000000, 0x00000000, 0x69041312, 0x7a000004,
	0x00100000, 0x00000000, 0x00000000, 0x00000000,
	0x00000000, 0x70000007, 0x00000000, 0x00000000,
	0x00df0200, 0x00000000, 0x00020002, 0x00000000,
	0x00000000, 0x00000000, 0x70020002, 0x00000000,
	0x00000020, 0x0004c000, 0x70010002, 0x00000000,
	0x00000040, 0x0004c040, 0x7105000d, 0x00000000,
	0x00000000, 0x00000000, 0x00000000, 0x00000000,
	0x00000000, 0x00000001, 0x00000000, 0x00000000,
	0x00000001, 0x00000000, 0x00000001, 0x00000001,
	0xffffffff, 0x70040000, 0x00000000, 0x7a000204,
	0x00100020, 0x00000000, 0x00000000, 0x00000000,
	0x00000000, 0x7a000004, 0x00100002, 0x00000000,
	0x00000000, 0x00000000, 0x00000000, 0x7a000004,
	0x00100200, 0x00000000, 0x00000000, 0x00000000,
	0x00000000, 0x05000000,
};


int
main()
{
	static_assert(sizeof(kPhysical) / sizeof(uint32_t) == Decoder::kDwords,
		"incorrect size of the captured primary");
	Decoder::Stream stream;
	assert(Decoder::Decode(kPhysical, Decoder::kDwords, 1, stream));
	assert(stream.descriptors.address == UINT64_C(0x3c004c000));
	assert(stream.constants.address == UINT64_C(0x3c004c040));
	assert(stream.state.instruction.address == UINT64_C(0x300000000));
	assert(stream.postSyncAddress == UINT64_C(0xeffeffffe100));

	for (size_t count = 0; count < Decoder::kDwords; count++)
		assert(!Decoder::Decode(kPhysical, count, 1, stream));
	assert(!Decoder::Decode(kPhysical, Decoder::kDwords + 1, 1, stream));

	uint32_t words[Decoder::kDwords];
	memcpy(words, kPhysical, sizeof(words));
	const struct {
		size_t dword;
		uint32_t value;
	} rejected[] = {
		{1, 0}, {12, 0x69041312}, {20, 0x10000}, {26, 0x1001},
		{41, 0x791c0008}, {49, 0x018844cc}, {52, 0xffffe101}, {53, 0x10000}, {54, 0},
		{57, 0}, {62, 0x69041310}, {64, 0}, {72, 0x00e00200}, {94, 2},
		{104, 0x00100000}, {110, 0x00100000}, {116, 0x00100000},
		{121, 0},
	};
	for (const auto& mutation : rejected) {
		words[mutation.dword] = mutation.value;
		assert(!Decoder::Decode(words, Decoder::kDwords, 1, stream));
		words[mutation.dword] = kPhysical[mutation.dword];
	}
	words[94] = UINT32_MAX;
	words[97] = UINT32_MAX;
	words[99] = UINT32_MAX;
	assert(!Decoder::Decode(words, Decoder::kDwords, UINT64_MAX, stream));

	const Decoder::Image image = {
		{0x100000, 4096}, {0x200000, 8192}, {0x300000, 4096},
		{0x400000, 4096}, {0x500008, 8}, 0x80, 0x200
	};
	uint32_t relocated[Decoder::kDwords];
	assert(Decoder::Relocate(kPhysical, Decoder::kDwords, 1, image, relocated,
		Decoder::kDwords));
	assert(Decoder::Decode(relocated, Decoder::kDwords, 1, stream));
	assert(stream.descriptors.address == 0x100080 && stream.constants.address == 0x100200);
	assert(stream.state.instruction.address == image.instruction.address);
	assert(stream.state.instructionSizeUnits == 2);
	assert(stream.state.generalStateSizeUnits == 0);
	assert(stream.state.indirectObjectSizeUnits == 0);
	assert(stream.state.bindlessSurfaceSizeRaw == 63);
	assert(stream.postSyncAddress == image.scratch.address);
	assert(relocated[104] == kPhysical[104] && relocated[116] == kPhysical[116]);

	Decoder::Image invalid = image;
	invalid.constantOffset = invalid.descriptorOffset;
	relocated[0] = 0;
	assert(!Decoder::Relocate(kPhysical, Decoder::kDwords, 1, invalid, relocated,
		Decoder::kDwords));
	assert(relocated[0] == 0);
	invalid = image;
	invalid.scratch.address = invalid.surface.address;
	assert(!Decoder::Relocate(kPhysical, Decoder::kDwords, 1, invalid, relocated,
		Decoder::kDwords));
	invalid = image;
	invalid.instruction.address = (UINT64_C(1) << 48) - 4096;
	assert(!Decoder::Relocate(kPhysical, Decoder::kDwords, 1, invalid, relocated,
		Decoder::kDwords));
}
