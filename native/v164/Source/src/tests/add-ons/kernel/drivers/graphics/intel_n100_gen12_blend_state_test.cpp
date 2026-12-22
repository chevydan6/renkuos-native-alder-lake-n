// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <IntelN100Gen12DrawDynamicState.h>

using Blend = IntelN100Gen12DrawDynamicState;

static void
Write(uint8_t* bytes, size_t word, uint32_t value)
{
	for (unsigned i = 0; i < 4; ++i)
		bytes[word * 4 + i] = (uint8_t)(value >> (i * 8));
}

static bool
Valid(const uint8_t* bytes, uint32_t direct = UINT32_C(0x6198e680))
{
	return Blend::ValidateForDraw(Blend::kBlend, bytes, 68, true, direct);
}

int
main()
{
	// V81T RM004 stdout: PS_BLEND at 0xffffeffeffff17a4 and indirect state
	// at 0x3c0058200. Remaining seven entries were all zero. These are
	// provenance fixtures; production admission decodes the state semantics.
	uint8_t captured[68] = {};
	Write(captured, 0, UINT32_C(0x40000000));
	Write(captured, 1, UINT32_C(0x8e603300));
	Write(captured, 2, UINT32_C(0x0000000b));
	assert(Blend::ValidatePsBlend(UINT32_C(0x6198e680)));
	assert(Valid(captured));
	assert(!Blend::Validate(Blend::kBlend, captured, sizeof(captured)));
	assert(!Blend::ValidateForDraw(Blend::kBlend, captured, 68, false, 0));
	assert(!Blend::ValidateForDraw(Blend::kBlend, NULL, 68, true, 0x6198e680));
	assert(!Blend::ValidateForDraw(Blend::kBlend, captured, 64, true, 0x6198e680));

	// Every direct control and indirect header/entry bit is independently
	// constrained. This covers alternate factors/ops, masks, tests, logic,
	// coverage, clamp changes, reserved bits, and a second enabled target.
	for (unsigned bit = 0; bit < 32; ++bit)
		assert(!Valid(captured, UINT32_C(0x6198e680) ^ (UINT32_C(1) << bit)));
	for (size_t byte = 0; byte < sizeof(captured); ++byte) {
		for (unsigned bit = 0; bit < 8; ++bit) {
			captured[byte] ^= uint8_t(1u << bit);
			assert(!Valid(captured));
			captured[byte] ^= uint8_t(1u << bit);
		}
	}

	uint8_t opaque[68] = {};
	assert(Blend::Validate(Blend::kBlend, opaque, sizeof(opaque)));
	assert(Blend::ValidateForDraw(Blend::kBlend, opaque, 68, false, 0));
	assert(Valid(opaque, UINT32_C(0x418c6200)));
	assert(!Valid(opaque)); // Direct enable with no indirect enable.
	puts("PASS source-over pair; 576 individual bit mutations rejected; opaque unchanged");
	return 0;
}
