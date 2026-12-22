// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_DRAW_DYNAMIC_STATE_H
#define INTEL_N100_GEN12_DRAW_DYNAMIC_STATE_H

#include <stddef.h>
#include <stdint.h>

// GenXML GFX120 formats used by a single viewport and one color attachment.
class IntelN100Gen12DrawDynamicState {
public:
	enum Kind { kSfViewport, kCcViewport, kScissor, kColorCalc, kBlend, kCount };

	struct Descriptor {
		uint32_t packet;
		uint32_t alignment;
		uint32_t bytes;
		uint32_t flags;
	};

	static Descriptor Describe(Kind kind)
	{
		switch (kind) {
			case kSfViewport: return {0x78210000, 64, 64, 0};
			case kCcViewport: return {0x78230000, 32, 8, 0};
			// Wa_1409725701 aligns the first scissor to 64 bytes.
			case kScissor: return {0x780f0000, 64, 8, 0};
			case kColorCalc: return {0x780e0000, 64, 24, 1};
			case kBlend: return {0x78240000, 64, 68, 1};
			case kCount: break;
		}
		return {};
	}

	static Kind Identify(uint32_t packet)
	{
		for (unsigned i = 0; i < kCount; ++i) {
			if (Describe((Kind)i).packet == packet)
				return (Kind)i;
		}
		return kCount;
	}

	// GFX120 source-over: independent alpha uses ONE / INV_SRC_ALPHA;
	// RGB uses SRC_ALPHA / INV_SRC_ALPHA. No tests, coverage or logic ops.
	static bool ValidatePsBlend(uint32_t controls)
	{
		if ((controls & (UINT32_C(1) << 29)) == 0)
			return (controls & ~UINT32_C(0x5ffffe80)) == 0;
		return (controls & ~UINT32_C(0x7ffffe80)) == 0
			&& (controls & (UINT32_C(1) << 30)) != 0
			&& (controls & (UINT32_C(1) << 7)) != 0
			&& ((controls >> 9) & 31) == 19
			&& ((controls >> 14) & 31) == 3
			&& ((controls >> 19) & 31) == 19
			&& ((controls >> 24) & 31) == 1;
	}

	// Mesh shaders with three interpolated attributes may retain their
	// program across opaque and translucent draws. Both the packet and
	// indirect blend record still require the supported factor equations.
	static bool MeshBlendMatches(unsigned attributes, bool enabled)
	{
		return attributes == 3 || attributes == (enabled ? 2u : 1u);
	}

	static bool BlendEnabled(bool known, uint32_t controls)
	{
		return known && (controls & (UINT32_C(1) << 29)) != 0;
	}

	static bool ValidateForDraw(Kind kind, const uint8_t* bytes, size_t size,
		bool psBlendKnown, uint32_t psBlend)
	{
		if (kind != kBlend)
			return Validate(kind, bytes, size);
		if (bytes == NULL || size != Describe(kBlend).bytes
			|| (psBlendKnown && !ValidatePsBlend(psBlend)))
			return false;
		const bool indirectEnabled = (Read(bytes, 1) >> 31) != 0;
		if (!indirectEnabled)
			return !BlendEnabled(psBlendKnown, psBlend)
				&& Validate(kBlend, bytes, size);
		if (!BlendEnabled(psBlendKnown, psBlend)
			|| Read(bytes, 0) != (UINT32_C(1) << 30))
			return false;
		const uint32_t entry = Read(bytes, 1);
		// ADD for RGB and alpha, all channels writable, no reserved bit4.
		if ((entry & UINT32_C(0x001c00ff)) != 0
			|| ((entry >> 8) & 31) != 19
			|| ((entry >> 13) & 31) != 1
			|| ((entry >> 21) & 31) != 19
			|| ((entry >> 26) & 31) != 3
			// Clamp both inputs and result to the target's UNORM range.
			|| Read(bytes, 2) != UINT32_C(0x0000000b))
			return false;
		// Only RT0 is enabled. Do not admit a second attachment or logic op.
		for (size_t i = 3; i < 17; ++i) {
			if (Read(bytes, i) != 0)
				return false;
		}
		return true;
	}

	static bool Validate(Kind kind, const uint8_t* bytes, size_t size)
	{
		if (bytes == NULL || kind >= kCount || size != Describe(kind).bytes)
			return false;
		switch (kind) {
			case kSfViewport: {
				static constexpr uint32_t kMaxMagnitude[16] = {
					0x46000000, 0x46000000, 0x3f800000, 0x47000000,
					0x47000000, 0x3f800000, 0, 0,
					0x49800000, 0x49800000, 0x49800000, 0x49800000,
					0x47000000, 0x47000000, 0x47000000, 0x47000000,
				};
				for (size_t i = 0; i < 16; ++i) {
					if (!BoundedFloat(Read(bytes, i), kMaxMagnitude[i]))
						return false;
				}
				return Read(bytes, 6) == 0 && Read(bytes, 7) == 0
					&& Ordered(Read(bytes, 8), Read(bytes, 9))
					&& Ordered(Read(bytes, 10), Read(bytes, 11))
					&& Ordered(Read(bytes, 12), Read(bytes, 13))
					&& Ordered(Read(bytes, 14), Read(bytes, 15));
			}
			case kCcViewport: {
				const uint32_t low = Read(bytes, 0);
				const uint32_t high = Read(bytes, 1);
				return Ordered(0, low) && Ordered(low, 0x3f800000)
					&& Ordered(0, high) && Ordered(high, 0x3f800000);
			}
			case kScissor: {
				const uint32_t min = Read(bytes, 0);
				const uint32_t max = Read(bytes, 1);
				// Inverted bounds encode an empty scissor.
				return ((min | max) & UINT32_C(0xc000c000)) == 0;
			}
			case kColorCalc:
				if (Read(bytes, 0) != 0 || Read(bytes, 1) != 0)
					return false;
				for (size_t i = 2; i < 6; ++i) {
					if (!BoundedFloat(Read(bytes, i), 0x49800000))
						return false;
				}
				return true;
			case kBlend:
				// Dither and independent-alpha selection do not add a target.
				// Alpha test, alpha coverage, logic, and blending remain gated.
				if ((Read(bytes, 0) & ~UINT32_C(0x40f80000)) != 0)
					return false;
				for (size_t i = 1; i < 17; i += 2) {
					const uint32_t entry = Read(bytes, i);
					const uint32_t clamp = Read(bytes, i + 1);
					if ((entry & UINT32_C(0x80000010)) != 0
						|| (clamp & ~UINT32_C(0x7800001f)) != 0
						|| ((clamp >> 2) & 3) == 3)
						return false;
				}
				return true;
			case kCount: break;
		}
		return false;
	}

private:
	static uint32_t Read(const uint8_t* bytes, size_t dword)
	{
		const uint8_t* word = bytes + dword * sizeof(uint32_t);
		return uint32_t(word[0]) | (uint32_t(word[1]) << 8)
			| (uint32_t(word[2]) << 16) | (uint32_t(word[3]) << 24);
	}

	static bool BoundedFloat(uint32_t bits, uint32_t maxMagnitude)
	{
		return (bits & UINT32_C(0x7fffffff)) <= maxMagnitude;
	}

	static uint32_t FloatOrderKey(uint32_t bits)
	{
		const uint32_t magnitude = bits & UINT32_C(0x7fffffff);
		return bits >> 31 ? UINT32_C(0x80000000) - magnitude
			: UINT32_C(0x80000000) + magnitude;
	}

	static bool Ordered(uint32_t low, uint32_t high)
	{
		return FloatOrderKey(low) <= FloatOrderKey(high);
	}
};

#endif // INTEL_N100_GEN12_DRAW_DYNAMIC_STATE_H
