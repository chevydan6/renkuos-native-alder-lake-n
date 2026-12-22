// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include <IntelN100Gen12RenderStageState.h>

using Decoder = IntelN100Gen12RenderStageState;

static const size_t kVsDwords = 9;
static const size_t kPsDwords = 12;
static const size_t kPointerDwords = 2;

static void
MakeVs(uint32_t* dwords)
{
	memset(dwords, 0, kVsDwords * sizeof(uint32_t));
	dwords[0] = UINT32_C(0x78100007);
	dwords[1] = UINT32_C(0x00001040);
	dwords[2] = UINT32_C(0x00000001);
	dwords[3] = UINT32_C(0x00000000);
	dwords[7] = UINT32_C(1) | (UINT32_C(1) << 2);
}

static void
MakePs(uint32_t* dwords)
{
	memset(dwords, 0, kPsDwords * sizeof(uint32_t));
	dwords[0] = UINT32_C(0x7820000a);
	dwords[1] = UINT32_C(0x00002040);
	dwords[2] = UINT32_C(0x00000002);
	dwords[3] = UINT32_C(0x35) << 18;
	dwords[6] = UINT32_C(0x5);
	dwords[8] = UINT32_C(0x00003040);
	dwords[9] = UINT32_C(0x00000003);
	dwords[10] = UINT32_C(0x00004040);
	dwords[11] = UINT32_C(0x00000004);
}

static void
MakeBtp(uint32_t* dwords, bool pixel, uint32_t encodedOffset)
{
	dwords[0] = pixel ? UINT32_C(0x782a0000) : UINT32_C(0x78260000);
	dwords[1] = encodedOffset;
}

static void
MakeSamplerPointer(uint32_t* dwords, bool pixel, uint32_t byteOffset)
{
	dwords[0] = pixel ? UINT32_C(0x782f0000) : UINT32_C(0x782b0000);
	dwords[1] = byteOffset;
}

static void
MakeSbe(uint32_t* dwords)
{
	memset(dwords, 0, 6 * sizeof(uint32_t));
	dwords[0] = UINT32_C(0x781f0004);
	dwords[1] = (UINT32_C(1) << 5) | (UINT32_C(1) << 11)
		| (UINT32_C(1) << 21) | (UINT32_C(2) << 22)
		| (UINT32_C(1) << 28) | (UINT32_C(1) << 29);
	dwords[4] = UINT32_C(3) | (UINT32_C(3) << 2);
}

static void
MakeSbeSwiz(uint32_t* dwords)
{
	memset(dwords, 0, 11 * sizeof(uint32_t));
	dwords[0] = UINT32_C(0x78510009);
	dwords[1] = UINT32_C(1) << 16; // Output 1 maps to source attribute 1.
}

static void
TestAppliesGen12SbePackets()
{
	Decoder::State state = {};
	uint32_t sbe[6] = {};
	size_t consumed = 0;
	MakeSbe(sbe);
	assert(Decoder::ApplyPacket(sbe, 6, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	assert(consumed == 6);

	uint32_t swiz[11] = {};
	MakeSbeSwiz(swiz);
	assert(Decoder::ApplyPacket(swiz, 11, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	assert(consumed == 11);
}

static void
TestValidatesSbeVaryingMappings()
{
	Decoder::State state = {};
	uint32_t sbe[6] = {};
	uint32_t swiz[11] = {};
	size_t consumed = 0;
	MakeSbe(sbe);
	assert(Decoder::ApplyPacket(sbe, 6, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	assert(state.sbe.stateKnown && state.sbe.vertexUrbEntryReadOffset == 1);
	assert(state.sbe.vertexUrbEntryReadLength == 1
		&& state.sbe.outputAttributeCount == 2);
	assert(state.sbe.forceVertexUrbEntryReadOffset
		&& state.sbe.forceVertexUrbEntryReadLength);
	assert(state.sbe.attributeSwizzleEnable
		&& state.sbe.activeComponentFormats == UINT64_C(0xf));
	assert(!Decoder::ValidateForDraw(state));

	MakeSbeSwiz(swiz);
	assert(Decoder::ApplyPacket(swiz, 11, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	assert(state.sbeSwiz.stateKnown && state.sbeSwiz.attributes[1] == 1);
	assert(Decoder::ValidateForDraw(state));

	// SourceAttribute is a VUE slot index, not the number of fragment inputs.
	// One input can select the second slot in its read window.
	state = {};
	MakeSbe(sbe);
	sbe[1] = (UINT32_C(1) << 5) | (UINT32_C(1) << 11)
		| (UINT32_C(1) << 21) | (UINT32_C(1) << 22)
		| (UINT32_C(1) << 28) | (UINT32_C(1) << 29);
	assert(Decoder::ApplyPacket(sbe, 6, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	memset(swiz, 0, sizeof(swiz));
	swiz[0] = UINT32_C(0x78510009);
	swiz[1] = UINT32_C(1);
	assert(Decoder::ApplyPacket(swiz, 11, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	assert(Decoder::ValidateForDraw(state));

	// A different three-output pipeline maps source attributes 2, 0, and 1.
	state = {};
	MakeSbe(sbe);
	sbe[1] = (UINT32_C(1) << 5) | (UINT32_C(2) << 11)
		| (UINT32_C(1) << 21) | (UINT32_C(3) << 22)
		| (UINT32_C(1) << 28) | (UINT32_C(1) << 29);
	sbe[4] = UINT32_C(3) | (UINT32_C(2) << 2) | (UINT32_C(1) << 4);
	assert(Decoder::ApplyPacket(sbe, 6, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	memset(swiz, 0, sizeof(swiz));
	MakeSbeSwiz(swiz);
	swiz[1] = UINT32_C(2);
	swiz[2] = UINT32_C(1);
	assert(Decoder::ApplyPacket(swiz, 11, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	assert(Decoder::ValidateForDraw(state));
}

static void
TestDisabledSbeSwizzleIgnoresRetainedTableContents()
{
	Decoder::State state = {};
	uint32_t sbe[6] = {};
	uint32_t swiz[11] = {};
	size_t consumed = 0;
	MakeSbe(sbe);
	sbe[1] &= ~(UINT32_C(1) << 21);
	assert(Decoder::ApplyPacket(sbe, 6, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	MakeSbeSwiz(swiz);
	assert(Decoder::ApplyPacket(swiz, 11, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	assert(!state.sbe.attributeSwizzleEnable);
	assert(Decoder::ValidateForDraw(state));
}

static void
TestSbeSwizzleIgnoresEntriesBeyondOutputCount()
{
	Decoder::State state = {};
	uint32_t sbe[6] = {};
	uint32_t swiz[11] = {};
	size_t consumed = 0;
	MakeSbe(sbe);
	sbe[1] &= ~(UINT32_C(0x3f) << 22);
	sbe[1] |= UINT32_C(1) << 22;
	assert(Decoder::ApplyPacket(sbe, 6, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	MakeSbeSwiz(swiz);
	assert(Decoder::ApplyPacket(swiz, 11, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	assert(state.sbe.outputAttributeCount == 1
		&& state.sbe.attributeSwizzleEnable);
	assert(Decoder::ValidateForDraw(state));
}

static void
TestAcceptsZeroVaryingStaticColorPipeline()
{
	Decoder::State state = {};
	uint32_t sbe[6] = {};
	size_t consumed = 0;
	MakeSbe(sbe);
	sbe[1] = (UINT32_C(1) << 21) | (UINT32_C(1) << 28)
		| (UINT32_C(1) << 29);
	sbe[4] = 0;
	assert(Decoder::ApplyPacket(sbe, 6, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	assert(Decoder::ValidateForDraw(state));
}

static void
TestRejectsInvalidSbeVaryingMappingsAndBounds()
{
	Decoder::State state = {};
	uint32_t sbe[6] = {};
	uint32_t swiz[11] = {};
	size_t consumed = 0;
	MakeSbe(sbe);
	assert(Decoder::ApplyPacket(sbe, 6, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	MakeSbeSwiz(swiz);
	swiz[1] = UINT32_C(2); // Source index escapes the two-slot URB read window.
	assert(Decoder::ApplyPacket(swiz, 11, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	assert(!Decoder::ValidateForDraw(state));

	MakeSbe(sbe);
	sbe[1] = (sbe[1] & ~(UINT32_C(0x3f) << 22)) | (UINT32_C(33) << 22);
	Decoder::State cleared = {};
	assert(Decoder::ApplyPacket(sbe, 6, Decoder::kBtpAlignmentUnknown,
		cleared, consumed) == Decoder::InvalidSbeAttributeCount);
	assert(!cleared.sbe.stateKnown && !cleared.sbeSwiz.stateKnown);

	MakeSbe(sbe);
	sbe[2] = 1; // Point-sprite coordinates are not in the current draw subset.
	state = {};
	assert(Decoder::ApplyPacket(sbe, 6, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	MakeSbeSwiz(swiz);
	assert(Decoder::ApplyPacket(swiz, 11, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	assert(!Decoder::ValidateForDraw(state));

	MakeSbe(sbe);
	sbe[1] |= 1; // Primitive-ID override is not in the current pipeline subset.
	state = {};
	assert(Decoder::ApplyPacket(sbe, 6, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	MakeSbeSwiz(swiz);
	assert(Decoder::ApplyPacket(swiz, 11, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	assert(!Decoder::ValidateForDraw(state));

	MakeSbe(sbe);
	sbe[1] &= ~(UINT32_C(0x1f) << 11); // Active varyings cannot read zero URB slots.
	state = {};
	assert(Decoder::ApplyPacket(sbe, 6, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	MakeSbeSwiz(swiz);
	assert(Decoder::ApplyPacket(swiz, 11, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	assert(!Decoder::ValidateForDraw(state));

	MakeSbe(sbe);
	sbe[1] &= ~((UINT32_C(1) << 28) | (UINT32_C(1) << 29));
	state = {};
	assert(Decoder::ApplyPacket(sbe, 6, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	MakeSbeSwiz(swiz);
	assert(Decoder::ApplyPacket(swiz, 11, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	assert(!Decoder::ValidateForDraw(state));

	// Without swizzling, every emitted attribute still needs an active format.
	MakeSbe(sbe);
	sbe[1] &= ~(UINT32_C(1) << 21);
	sbe[4] = UINT32_C(3);
	state = {};
	assert(Decoder::ApplyPacket(sbe, 6, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	assert(!Decoder::ValidateForDraw(state));
}

static bool
IsZero(const Decoder::State& state)
{
	const Decoder::VertexState& vs = state.vertex;
	const Decoder::PixelState& ps = state.pixel;
	if (vs.stateKnown || vs.enabled || vs.simd8DispatchEnabled || vs.accessesUav
		|| vs.kernelStartPointer != 0 || vs.bindingTableEntryCount != 0
		|| vs.samplerPrefetchCount != 0 || vs.bindingTablePointerKnown
		|| vs.bindingTablePointerOffset != 0 || vs.samplerPointerKnown
		|| vs.samplerStatePointerOffset != 0 || ps.stateKnown || ps.active
		|| ps.dualSimd8Enabled
		|| ps.bindingTableEntryCount != 0 || ps.samplerPrefetchCount != 0
		|| ps.bindingTablePointerKnown || ps.bindingTablePointerOffset != 0
		|| ps.samplerPointerKnown || ps.samplerStatePointerOffset != 0)
		return false;
	if (state.hull.stateKnown || state.hull.enabled
		|| state.domain.stateKnown || state.domain.enabled
		|| state.geometry.stateKnown || state.geometry.enabled
		|| state.sbe.stateKnown
		|| state.sbe.primitiveIdOverrideAttributeSelect != 0
		|| state.sbe.primitiveIdOverrideComponentMask != 0
		|| state.sbe.vertexUrbEntryReadOffset != 0
		|| state.sbe.vertexUrbEntryReadLength != 0
		|| state.sbe.outputAttributeCount != 0
		|| state.sbe.attributeSwizzleEnable
		|| state.sbe.forceVertexUrbEntryReadOffset
		|| state.sbe.forceVertexUrbEntryReadLength
		|| state.sbe.pointSpriteTextureCoordinateEnable != 0
		|| state.sbe.constantInterpolationEnable != 0
		|| state.sbe.activeComponentFormats != 0
		|| state.sbeSwiz.stateKnown
		|| state.sbeSwiz.wrapShortestEnables[0] != 0
		|| state.sbeSwiz.wrapShortestEnables[1] != 0)
		return false;
	for (unsigned i = 0; i < 16; ++i) {
		if (state.sbeSwiz.attributes[i] != 0)
			return false;
	}
	for (unsigned i = 0; i < 3; ++i) {
		if (ps.dispatchEnabled[i] || ps.kernelStartPointer[i] != 0)
			return false;
	}
	return true;
}

static bool
IsVertexAndPixelZero(const Decoder::State& state)
{
	Decoder::State copy = state;
	copy.hull = {};
	copy.domain = {};
	copy.geometry = {};
	return IsZero(copy);
}

static void
SetSentinel(Decoder::State& state)
{
	state = {};
	state.vertex.stateKnown = true;
	state.vertex.enabled = true;
	state.vertex.simd8DispatchEnabled = true;
	state.vertex.accessesUav = true;
	state.vertex.kernelStartPointer = 0x1000;
	state.vertex.bindingTableEntryCount = 1;
	state.vertex.samplerPrefetchCount = 1;
	state.vertex.bindingTablePointerKnown = true;
	state.vertex.bindingTablePointerOffset = 0x2000;
	state.vertex.samplerPointerKnown = true;
	state.vertex.samplerStatePointerOffset = 0x3000;
	state.pixel.stateKnown = true;
	state.pixel.active = true;
	state.pixel.dualSimd8Enabled = true;
	state.pixel.dispatchEnabled[0] = true;
	state.pixel.dispatchEnabled[1] = true;
	state.pixel.dispatchEnabled[2] = true;
	state.pixel.kernelStartPointer[0] = 0x4000;
	state.pixel.kernelStartPointer[1] = 0x5000;
	state.pixel.kernelStartPointer[2] = 0x6000;
	state.pixel.bindingTableEntryCount = 1;
	state.pixel.samplerPrefetchCount = 1;
	state.pixel.bindingTablePointerKnown = true;
	state.pixel.bindingTablePointerOffset = 0x5000;
	state.pixel.samplerPointerKnown = true;
	state.pixel.samplerStatePointerOffset = 0x6000;
	state.hull.stateKnown = true;
	state.domain.stateKnown = true;
	state.geometry.stateKnown = true;
	state.sbe.stateKnown = true;
	state.sbe.primitiveIdOverrideAttributeSelect = 4;
	state.sbe.primitiveIdOverrideComponentMask = 3;
	state.sbe.vertexUrbEntryReadOffset = 3;
	state.sbe.vertexUrbEntryReadLength = 4;
	state.sbe.outputAttributeCount = 2;
	state.sbe.attributeSwizzleEnable = true;
	state.sbe.forceVertexUrbEntryReadOffset = true;
	state.sbe.forceVertexUrbEntryReadLength = true;
	state.sbe.pointSpriteTextureCoordinateEnable = 1;
	state.sbe.constantInterpolationEnable = 2;
	state.sbe.activeComponentFormats = 0x1234;
	state.sbeSwiz.stateKnown = true;
	state.sbeSwiz.attributes[0] = 0x0123;
	state.sbeSwiz.wrapShortestEnables[0] = 1;
	state.sbeSwiz.wrapShortestEnables[1] = 2;
}

static void
ExpectFailure(const uint32_t* dwords, size_t dwordCount,
	Decoder::BtpAlignmentMode mode, Decoder::Result expected)
{
	Decoder::State state = {};
	SetSentinel(state);
	size_t packetDwordCount = 99;
	assert(Decoder::ApplyPacket(dwords, dwordCount, mode, state,
		packetDwordCount) == expected);
	assert(IsZero(state));
	assert(packetDwordCount == 0);
}

static void
TestAppliesVsAndPersistentPointers()
{
	Decoder::State state = {};
	uint32_t packet[kVsDwords + 1] = {};
	MakeVs(packet);
	packet[kVsDwords] = UINT32_C(0x05000000);
	size_t consumed = 0;
	assert(Decoder::ApplyPacket(packet, kVsDwords + 1,
		Decoder::kBtpAlignment32Byte, state, consumed) == Decoder::Success);
	assert(consumed == kVsDwords);
	assert(state.vertex.stateKnown && state.vertex.enabled);
	assert(state.vertex.simd8DispatchEnabled && !state.vertex.accessesUav);
	assert(state.vertex.kernelStartPointer == UINT64_C(0x0000000100001040));
	assert(state.vertex.bindingTableEntryCount == 0);
	assert(state.vertex.samplerPrefetchCount == 0);
	assert(!state.vertex.bindingTablePointerKnown);

	MakeBtp(packet, false, UINT32_C(0x2460));
	assert(Decoder::ApplyPacket(packet, kPointerDwords,
		Decoder::kBtpAlignment32Byte, state, consumed) == Decoder::Success);
	assert(consumed == kPointerDwords);
	assert(state.vertex.bindingTablePointerKnown);
	assert(state.vertex.bindingTablePointerOffset == UINT32_C(0x2460));
	assert(state.vertex.stateKnown && state.vertex.enabled);

	MakeSamplerPointer(packet, false, UINT32_C(0x12340));
	assert(Decoder::ApplyPacket(packet, kPointerDwords,
		Decoder::kBtpAlignmentUnknown, state, consumed) == Decoder::Success);
	assert(state.vertex.samplerPointerKnown);
	assert(state.vertex.samplerStatePointerOffset == UINT32_C(0x12340));

	MakeVs(packet);
	packet[3] = (UINT32_C(0x55) << 18) | (UINT32_C(4) << 27);
	assert(Decoder::ApplyPacket(packet, kVsDwords,
		Decoder::kBtpAlignmentUnknown, state, consumed) == Decoder::Success);
	assert(state.vertex.bindingTableEntryCount == 0x55);
	assert(state.vertex.samplerPrefetchCount == 4);
	assert(state.vertex.bindingTablePointerKnown
		&& state.vertex.bindingTablePointerOffset == UINT32_C(0x2460));
	assert(state.vertex.samplerPointerKnown
		&& state.vertex.samplerStatePointerOffset == UINT32_C(0x12340));
}

static void
TestBtpAlignmentModesAndSamplerPointerAlignment()
{
	Decoder::State state = {};
	assert(!state.vertex.stateKnown && !state.pixel.stateKnown);
	uint32_t packet[kPointerDwords] = {};
	size_t consumed = 0;
	MakeBtp(packet, true, UINT32_C(0x2460));
	assert(Decoder::ApplyPacket(packet, kPointerDwords,
		Decoder::kBtpAlignment32Byte, state, consumed) == Decoder::Success);
	assert(state.pixel.bindingTablePointerOffset == UINT32_C(0x2460));

	MakeBtp(packet, true, UINT32_C(0x2460));
	assert(Decoder::ApplyPacket(packet, kPointerDwords,
		Decoder::kBtpAlignment256Byte, state, consumed) == Decoder::Success);
	assert(state.pixel.bindingTablePointerOffset == UINT32_C(0x12300));

	MakeSamplerPointer(packet, true, UINT32_C(0x12340));
	assert(Decoder::ApplyPacket(packet, kPointerDwords,
		Decoder::kBtpAlignmentUnknown, state, consumed) == Decoder::Success);
	assert(state.pixel.samplerStatePointerOffset == UINT32_C(0x12340));
	assert(!state.pixel.stateKnown);
}

static void
TestAppliesPsDispatchVariantsAndZeroPrefetch()
{
	Decoder::State state = {};
	uint32_t packet[kPsDwords] = {};
	MakePs(packet);
	size_t consumed = 0;
	assert(Decoder::ApplyPacket(packet, kPsDwords,
		Decoder::kBtpAlignmentUnknown, state, consumed) == Decoder::Success);
	assert(consumed == kPsDwords);
	assert(state.pixel.stateKnown && state.pixel.active);
	assert(state.pixel.dispatchEnabled[0]);
	assert(!state.pixel.dispatchEnabled[1]);
	assert(state.pixel.dispatchEnabled[2]);
	assert(state.pixel.kernelStartPointer[0]
		== UINT64_C(0x0000000200002040));
	assert(state.pixel.kernelStartPointer[1]
		== UINT64_C(0x0000000300003040));
	assert(state.pixel.kernelStartPointer[2]
		== UINT64_C(0x0000000400004040));
	assert(state.pixel.bindingTableEntryCount == 0x35);
	assert(state.pixel.samplerPrefetchCount == 0);

	uint32_t pointer[kPointerDwords] = {};
	MakeSamplerPointer(pointer, true, UINT32_C(0x12340));
	assert(Decoder::ApplyPacket(pointer, kPointerDwords,
		Decoder::kBtpAlignmentUnknown, state, consumed) == Decoder::Success);
	assert(state.pixel.samplerPointerKnown);
	assert(state.pixel.samplerStatePointerOffset == UINT32_C(0x12340));
	assert(state.pixel.samplerPrefetchCount == 0);
}

static void
TestRetainsDualSimd8DispatchVariantBit()
{
	Decoder::State state = {};
	uint32_t packet[kPsDwords] = {};
	MakePs(packet);
	packet[6] |= UINT32_C(1) << 5;
	size_t consumed = 0;
	assert(Decoder::ApplyPacket(packet, kPsDwords,
		Decoder::kBtpAlignmentUnknown, state, consumed) == Decoder::Success);
	assert(state.pixel.stateKnown && state.pixel.active);
	assert(state.pixel.dualSimd8Enabled);
}

static void
TestRecordsDisabledVsAndPsStagesAsKnown()
{
	Decoder::State state = {};
	uint32_t packet[kPsDwords] = {};
	size_t consumed = 0;
	MakeVs(packet);
	packet[7] = 0;
	assert(Decoder::ApplyPacket(packet, kVsDwords,
		Decoder::kBtpAlignmentUnknown, state, consumed) == Decoder::Success);
	assert(state.vertex.stateKnown && !state.vertex.enabled);
	assert(!state.vertex.simd8DispatchEnabled);

	MakePs(packet);
	packet[6] = 0;
	assert(Decoder::ApplyPacket(packet, kPsDwords,
		Decoder::kBtpAlignmentUnknown, state, consumed) == Decoder::Success);
	assert(state.pixel.stateKnown && !state.pixel.active);
	assert(!state.pixel.dispatchEnabled[0] && !state.pixel.dispatchEnabled[1]
		&& !state.pixel.dispatchEnabled[2]);
}

static void
TestRejectsTruncationAndWrongHeaders()
{
	uint32_t packet[kPsDwords] = {};
	MakeVs(packet);
	ExpectFailure(packet, kVsDwords - 1, Decoder::kBtpAlignmentUnknown,
		Decoder::TruncatedPacket);
	packet[0] = UINT32_C(0x78100006);
	ExpectFailure(packet, kVsDwords, Decoder::kBtpAlignmentUnknown,
		Decoder::InvalidHeader);

	MakePs(packet);
	ExpectFailure(packet, kPsDwords - 1, Decoder::kBtpAlignmentUnknown,
		Decoder::TruncatedPacket);
	packet[0] = UINT32_C(0x78200009);
	ExpectFailure(packet, kPsDwords, Decoder::kBtpAlignmentUnknown,
		Decoder::InvalidHeader);

	MakeBtp(packet, false, UINT32_C(0x20));
	ExpectFailure(packet, 1, Decoder::kBtpAlignment32Byte,
		Decoder::TruncatedPacket);
	packet[0] = UINT32_C(0x78260001);
	ExpectFailure(packet, kPointerDwords, Decoder::kBtpAlignment32Byte,
		Decoder::InvalidHeader);

	MakeSamplerPointer(packet, true, UINT32_C(0x20));
	ExpectFailure(packet, 1, Decoder::kBtpAlignmentUnknown,
		Decoder::TruncatedPacket);
	packet[0] = UINT32_C(0x782f0001);
	ExpectFailure(packet, kPointerDwords, Decoder::kBtpAlignmentUnknown,
		Decoder::InvalidHeader);
}

static void
TestRejectsReservedBitsAndInvalidSamplerPrefetchValues()
{
	uint32_t packet[kPsDwords] = {};
	MakeVs(packet);
	packet[1] |= 1;
	ExpectFailure(packet, kVsDwords, Decoder::kBtpAlignmentUnknown,
		Decoder::InvalidReservedBits);
	MakeVs(packet);
	packet[3] |= 1;
	ExpectFailure(packet, kVsDwords, Decoder::kBtpAlignmentUnknown,
		Decoder::InvalidReservedBits);
	MakeVs(packet);
	packet[6] |= UINT32_C(1) << 19;
	ExpectFailure(packet, kVsDwords, Decoder::kBtpAlignmentUnknown,
		Decoder::InvalidReservedBits);
	MakeVs(packet);
	packet[3] |= UINT32_C(5) << 27;
	ExpectFailure(packet, kVsDwords, Decoder::kBtpAlignmentUnknown,
		Decoder::InvalidSamplerPrefetchCount);

	MakePs(packet);
	packet[3] |= 1;
	ExpectFailure(packet, kPsDwords, Decoder::kBtpAlignmentUnknown,
		Decoder::InvalidReservedBits);
	MakePs(packet);
	packet[6] |= UINT32_C(1) << 10;
	ExpectFailure(packet, kPsDwords, Decoder::kBtpAlignmentUnknown,
		Decoder::InvalidReservedBits);
	MakePs(packet);
	packet[3] |= UINT32_C(5) << 27;
	ExpectFailure(packet, kPsDwords, Decoder::kBtpAlignmentUnknown,
		Decoder::InvalidSamplerPrefetchCount);

	MakeBtp(packet, false, UINT32_C(0x20));
	packet[1] |= 1;
	ExpectFailure(packet, kPointerDwords, Decoder::kBtpAlignment32Byte,
		Decoder::InvalidReservedBits);
	MakeBtp(packet, false, UINT32_C(0x20));
	packet[1] |= UINT32_C(1) << 16;
	ExpectFailure(packet, kPointerDwords, Decoder::kBtpAlignment32Byte,
		Decoder::InvalidReservedBits);
	MakeSamplerPointer(packet, false, UINT32_C(0x20));
	packet[1] |= 1;
	ExpectFailure(packet, kPointerDwords, Decoder::kBtpAlignmentUnknown,
		Decoder::InvalidReservedBits);
}

static void
TestRejectsEveryGenXmlReservedBit()
{
	static const uint32_t kVsAllowed[9] = {
		UINT32_C(0xffffffff), UINT32_C(0xffffffc0), UINT32_C(0xffffffff),
		UINT32_C(0x7bff3080), UINT32_C(0xfffffc0f), UINT32_C(0xffffffff),
		UINT32_C(0x01f1fbf0), UINT32_C(0xffc00607), UINT32_C(0x07ffffff)
	};
	static const uint32_t kPsAllowed[12] = {
		UINT32_C(0xffffffff), UINT32_C(0xffffffc0), UINT32_C(0xffffffff),
		UINT32_C(0xffffe880), UINT32_C(0xfffffc0f), UINT32_C(0xffffffff),
		UINT32_C(0xff800bff), UINT32_C(0x007f7f7f),
		UINT32_C(0xffffffc0), UINT32_C(0xffffffff),
		UINT32_C(0xffffffc0), UINT32_C(0xffffffff)
	};
	uint32_t packet[kPsDwords] = {};
	for (size_t dword = 1; dword < kVsDwords; ++dword) {
		for (unsigned bit = 0; bit < 32; ++bit) {
			const uint32_t mask = UINT32_C(1) << bit;
			if ((kVsAllowed[dword] & mask) != 0)
				continue;
			MakeVs(packet);
			packet[dword] |= mask;
			ExpectFailure(packet, kVsDwords,
				Decoder::kBtpAlignmentUnknown, Decoder::InvalidReservedBits);
		}
	}

	for (size_t dword = 1; dword < kPsDwords; ++dword) {
		for (unsigned bit = 0; bit < 32; ++bit) {
			const uint32_t mask = UINT32_C(1) << bit;
			if ((kPsAllowed[dword] & mask) != 0)
				continue;
			MakePs(packet);
			packet[dword] |= mask;
			ExpectFailure(packet, kPsDwords,
				Decoder::kBtpAlignmentUnknown, Decoder::InvalidReservedBits);
		}
	}

	for (unsigned bit = 0; bit < 32; ++bit) {
		const uint32_t mask = UINT32_C(1) << bit;
		MakeBtp(packet, false, UINT32_C(0x20));
		if ((UINT32_C(0x0000ffe0) & mask) == 0) {
			packet[1] |= mask;
			ExpectFailure(packet, kPointerDwords,
				Decoder::kBtpAlignment32Byte, Decoder::InvalidReservedBits);
		}

		MakeSamplerPointer(packet, false, UINT32_C(0x20));
		if ((UINT32_C(0xffffffe0) & mask) == 0) {
			packet[1] |= mask;
			ExpectFailure(packet, kPointerDwords,
				Decoder::kBtpAlignmentUnknown, Decoder::InvalidReservedBits);
		}
	}
}

static void
TestRejectsUnknownBtpModeAndUavAccess()
{
	uint32_t packet[kPsDwords] = {};
	MakeBtp(packet, false, UINT32_C(0x20));
	ExpectFailure(packet, kPointerDwords, Decoder::kBtpAlignmentUnknown,
		Decoder::InvalidBtpMode);

	MakeVs(packet);
	packet[3] |= UINT32_C(1) << 12;
	ExpectFailure(packet, kVsDwords, Decoder::kBtpAlignmentUnknown,
		Decoder::UnsupportedUavAccess);
}

static void
TestRejectsActiveUnsupportedStagesButAcceptsDisabledState()
{
	uint32_t packet[12] = {};
	struct UnsupportedStageCase {
		uint32_t header;
		size_t dwords;
		size_t enableDword;
		uint32_t enableMask;
		unsigned stateIndex;
	};
	const UnsupportedStageCase cases[] = {
		{UINT32_C(0x781b0007), 9, 2, UINT32_C(1) << 31, 0},
		{UINT32_C(0x781d0009), 11, 7, UINT32_C(1), 1},
		{UINT32_C(0x78110008), 10, 7, UINT32_C(1), 2}
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		memset(packet, 0, sizeof(packet));
		packet[0] = cases[i].header;
		packet[cases[i].enableDword] = cases[i].enableMask;
		ExpectFailure(packet, cases[i].dwords, Decoder::kBtpAlignmentUnknown,
			Decoder::UnsupportedActiveStage);
		packet[cases[i].enableDword] = 0;
		Decoder::State state = {};
		size_t consumed = 0;
		assert(Decoder::ApplyPacket(packet, cases[i].dwords,
			Decoder::kBtpAlignmentUnknown, state, consumed) == Decoder::Success);
		assert(consumed == cases[i].dwords);
		assert(IsVertexAndPixelZero(state));
		if (cases[i].stateIndex == 0)
			assert(state.hull.stateKnown && !state.hull.enabled);
		else if (cases[i].stateIndex == 1)
			assert(state.domain.stateKnown && !state.domain.enabled);
		else
			assert(state.geometry.stateKnown && !state.geometry.enabled);
	}
}

static void
TestRejectsReservedBitsInDisabledUnsupportedStages()
{
	struct ReservedStageCase {
		uint32_t header;
		size_t dwords;
		size_t reservedDword;
		uint32_t reservedMask;
	};
	const ReservedStageCase cases[] = {
		{UINT32_C(0x781b0007), 9, 1, UINT32_C(1)},
		{UINT32_C(0x781b0007), 9, 8, UINT32_C(1)},
		{UINT32_C(0x781b0007), 9, 7, UINT32_C(1) << 10},
		{UINT32_C(0x781d0009), 11, 1, UINT32_C(1)},
		{UINT32_C(0x781d0009), 11, 3, UINT32_C(1)},
		{UINT32_C(0x781d0009), 11, 7, UINT32_C(1) << 11},
		{UINT32_C(0x78110008), 10, 1, UINT32_C(1)},
		{UINT32_C(0x78110008), 10, 8, UINT32_C(1) << 9}
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		uint32_t packet[12] = {};
		packet[0] = cases[i].header;
		packet[cases[i].reservedDword] = cases[i].reservedMask;
		ExpectFailure(packet, cases[i].dwords,
			Decoder::kBtpAlignmentUnknown, Decoder::InvalidReservedBits);
	}
}

static void
TestAcceptsDefinedPrimitiveIdNotRequiredFieldInDisabledDs()
{
	uint32_t packet[11] = {};
	packet[0] = UINT32_C(0x781d0009);
	packet[7] = UINT32_C(1) << 9;
	Decoder::State state = {};
	size_t consumed = 0;
	assert(Decoder::ApplyPacket(packet, 11, Decoder::kBtpAlignmentUnknown,
		state, consumed) == Decoder::Success);
	assert(consumed == 11);
	assert(IsVertexAndPixelZero(state));
	assert(state.domain.stateKnown && !state.domain.enabled);
}

static void
TestRejectsNullAndUnknownPacketsWithClearedOutput()
{
	Decoder::State state = {};
	SetSentinel(state);
	size_t consumed = 88;
	assert(Decoder::ApplyPacket(NULL, 4, Decoder::kBtpAlignment32Byte,
		state, consumed) == Decoder::InvalidArgument);
	assert(IsZero(state) && consumed == 0);

	uint32_t unknown = UINT32_C(0x12345678);
	SetSentinel(state);
	consumed = 88;
	assert(Decoder::ApplyPacket(&unknown, 1, Decoder::kBtpAlignment32Byte,
		state, consumed) == Decoder::UnsupportedPacket);
	assert(IsZero(state) && consumed == 0);
}

static void
TestPixelInputs()
{
	uint32_t w[] = {0x784f0000, 0};
	Decoder::PixelInputs inputs;
	assert(Decoder::DecodePixelInputs(NULL, 2, inputs) == Decoder::InvalidArgument);
	for (size_t i = 0; i < 2; ++i)
		assert(Decoder::DecodePixelInputs(w, i, inputs) == Decoder::TruncatedPacket);
	for (unsigned bit = 0; bit < 32; ++bit) {
		w[0] ^= 1u << bit;
		assert(Decoder::DecodePixelInputs(w, 2, inputs) == Decoder::InvalidHeader);
		w[0] ^= 1u << bit;
	}
	const unsigned fields[] = {8, 23, 24, 28, 31};
	for (unsigned combination = 0; combination < 32; ++combination) {
		w[1] = 0;
		for (unsigned j = 0; j < 5; ++j)
			w[1] |= ((combination >> j) & 1u) << fields[j];
		const bool accepted = !combination || (combination & 16);
		assert((Decoder::DecodePixelInputs(w, 2, inputs) == Decoder::Success) == accepted);
		assert(inputs.valid == bool(combination & 16));
		assert(inputs.attributes == (accepted && (combination & 1)));
		assert(inputs.sourceW == (accepted && (combination & 2)));
		assert(inputs.sourceDepth == (accepted && (combination & 4)));
		assert(inputs.killsPixel == (accepted && (combination & 8)));
		for (unsigned bit = 0; bit < 32; ++bit) {
			if (bit == 8 || bit == 23 || bit == 24 || bit == 28 || bit == 31)
				continue;
			w[1] |= 1u << bit;
			assert(Decoder::DecodePixelInputs(w, 2, inputs) == (bit == 2
				? Decoder::UnsupportedUavAccess : Decoder::UnsupportedPacket));
			assert(!inputs.valid && !inputs.attributes && !inputs.sourceDepth
				&& !inputs.sourceW && !inputs.killsPixel);
			w[1] ^= 1u << bit;
		}
	}
}


int
main()
{
	TestPixelInputs();
	TestAppliesGen12SbePackets();
	TestValidatesSbeVaryingMappings();
	TestDisabledSbeSwizzleIgnoresRetainedTableContents();
	TestSbeSwizzleIgnoresEntriesBeyondOutputCount();
	TestAcceptsZeroVaryingStaticColorPipeline();
	TestRejectsInvalidSbeVaryingMappingsAndBounds();
	TestAppliesVsAndPersistentPointers();
	TestBtpAlignmentModesAndSamplerPointerAlignment();
	TestAppliesPsDispatchVariantsAndZeroPrefetch();
	TestRetainsDualSimd8DispatchVariantBit();
	TestRecordsDisabledVsAndPsStagesAsKnown();
	TestRejectsTruncationAndWrongHeaders();
	TestRejectsReservedBitsAndInvalidSamplerPrefetchValues();
	TestRejectsEveryGenXmlReservedBit();
	TestRejectsUnknownBtpModeAndUavAccess();
	TestRejectsActiveUnsupportedStagesButAcceptsDisabledState();
	TestRejectsReservedBitsInDisabledUnsupportedStages();
	TestAcceptsDefinedPrimitiveIdNotRequiredFieldInDisabledDs();
	TestRejectsNullAndUnknownPacketsWithClearedOutput();
	return 0;
}
