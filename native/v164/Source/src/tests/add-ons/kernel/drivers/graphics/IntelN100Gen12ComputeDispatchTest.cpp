// SPDX-License-Identifier: MIT

#include "IntelN100Gen12ComputeDispatch.h"

#include <assert.h>
#include <string.h>


using Decoder = IntelN100Gen12ComputeDispatch;

// Media block from the V152 physical diagnostic, batch dwords 69 through 102.
static const uint32_t kPhysicalMedia[] = {
	0x70000007, 0, 0, 0x00df0200, 0, 0x00020002, 0, 0, 0,
	0x70020002, 0, 0x20, 0x4c000,
	0x70010002, 0, 0x40, 0x4c040,
	0x7105000d, 0, 0, 0, 0, 0, 0, 1, 0, 0, 1, 0, 1, 1, UINT32_MAX,
	0x70040000, 0
};


int
main()
{
	static_assert(sizeof(kPhysicalMedia) / sizeof(uint32_t) == Decoder::kMediaDwords,
		"invalid captured media span");
	Decoder::Dispatch dispatch;
	uint32_t words[Decoder::kMediaDwords];
	memcpy(words, kPhysicalMedia, sizeof(words));

	assert(Decoder::Decode(words, Decoder::kMediaDwords, dispatch));
	assert(dispatch.descriptors.offset == 0x4c000 && dispatch.descriptors.size == 32);
	assert(dispatch.constants.offset == 0x4c040 && dispatch.constants.size == 64);
	assert(dispatch.walker.threads == 1 && dispatch.walker.simdWidth == 8);
	assert(dispatch.walker.lastThreadMask == 1);

	for (size_t dwords = 0; dwords < Decoder::kMediaDwords; dwords++)
		assert(!Decoder::Decode(words, dwords, dispatch));

	const struct {
		size_t index;
		uint32_t word;
	} invalid[] = {
		{1, 0x1000}, // Scratch address.
		{10, 1}, // Reserved descriptor load word.
		{11, 64}, // More than one descriptor.
		{12, 0xffffffe0}, // Misaligned descriptor.
		{15, 96}, // CURBE exceeds VFE capacity.
		{16, 0x4c000}, // CURBE overlaps the interface descriptor.
		{16, 0xffffffc1}, // Misaligned CURBE.
		{17, 0x7105040d}, // Indirect parameters.
		{18, 1}, // Unloaded descriptor.
		{22, 1}, // Nonzero group start.
		{24, 0}, // Zero X dimension.
		{28, 1}, // Nonzero resume Z.
		{30, 0x101}, // Lane mask exceeds SIMD8.
		{30, 5}, // Noncontiguous lanes.
		{31, 0}, // Invalid bottom mask.
		{33, 0x80}, // MEDIA_STATE_FLUSH control.
	};
	for (const auto& test : invalid) {
		words[test.index] = test.word;
		assert(!Decoder::Decode(words, Decoder::kMediaDwords, dispatch));
		assert(dispatch.constants.size == 0 && dispatch.walker.threads == 0);
		words[test.index] = kPhysicalMedia[test.index];
	}

	// Independent direct dispatch with another location, SIMD and group shape.
	words[12] = 0x1000;
	words[16] = 0x7000;
	words[21] = 0x40000002;
	words[24] = 4;
	words[27] = 3;
	words[29] = 2;
	words[30] = 0x7fff;
	assert(Decoder::Decode(words, Decoder::kMediaDwords, dispatch));
	assert(dispatch.walker.simdWidth == 16 && dispatch.walker.threads == 3);
	assert(dispatch.walker.groups[0] == 4 && dispatch.walker.groups[1] == 3
		&& dispatch.walker.groups[2] == 2);

	// Synthetic IDD exercising an offset above 4 GiB and a nonzero BT.
	uint32_t id[Decoder::kDescriptorDwords] = {0x2040, 1, 0, 0, 0x282, 0, 3, 2};
	Decoder::Descriptor descriptor;
	assert(Decoder::DecodeDescriptor(id, Decoder::kDescriptorDwords, dispatch,
		descriptor));
	assert(descriptor.kernelOffset == UINT64_C(0x100002040));
	assert(descriptor.bindingOffset == 0x280 && descriptor.bindingCount == 2);
	assert(descriptor.crossThreadBytes == 64 && descriptor.perThreadBytes == 0);

	assert(!Decoder::DecodeDescriptor(id, Decoder::kDescriptorDwords - 1, dispatch,
		descriptor));
	id[7] = 3;
	assert(!Decoder::DecodeDescriptor(id, Decoder::kDescriptorDwords, dispatch,
		descriptor));
	id[7] = 0;
	id[5] = 1u << 16;
	assert(!Decoder::DecodeDescriptor(id, Decoder::kDescriptorDwords, dispatch,
		descriptor));
	dispatch.walker.threads = id[6] = 2;
	assert(Decoder::DecodeDescriptor(id, Decoder::kDescriptorDwords, dispatch,
		descriptor));
	assert(descriptor.perThreadBytes == 32);
	id[6] |= 1 << 21;
	assert(!Decoder::DecodeDescriptor(id, Decoder::kDescriptorDwords, dispatch,
		descriptor));
	assert(descriptor.kernelOffset == 0);
}
