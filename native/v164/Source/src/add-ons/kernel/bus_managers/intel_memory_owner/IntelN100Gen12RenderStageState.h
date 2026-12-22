// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_RENDER_STAGE_STATE_H
#define INTEL_N100_GEN12_RENDER_STAGE_STATE_H

#include <stddef.h>
#include <stdint.h>


// Stateful, bounded decoding of the GFX120 VS/PS shader pointers and the VS/PS
// binding-table and sampler-state pointers. Packet fields follow the pinned
// gen120.xml import chain (gen110.xml and gen70.xml). This records syntax only;
// it does not dereference a heap or authorize execution.
class IntelN100Gen12RenderStageState {
public:
	enum Result {
		Success,
		InvalidArgument,
		TruncatedPacket,
		InvalidHeader,
		InvalidReservedBits,
		InvalidSamplerPrefetchCount,
		InvalidBtpMode,
		UnsupportedUavAccess,
		UnsupportedActiveStage,
		UnsupportedPacket,
		InvalidSbeAttributeCount
	};

	enum BtpAlignmentMode {
		kBtpAlignmentUnknown,
		kBtpAlignment32Byte,
		kBtpAlignment256Byte
	};

	struct VertexState {
		bool stateKnown;
		bool enabled;
		bool simd8DispatchEnabled;
		bool accessesUav;
		uint64_t kernelStartPointer;
		uint8_t bindingTableEntryCount;
		uint8_t samplerPrefetchCount;
		bool bindingTablePointerKnown;
		uint32_t bindingTablePointerOffset;
		bool samplerPointerKnown;
		uint32_t samplerStatePointerOffset;
	};

	// 3DSTATE_PS_EXTRA from the Gen11 import. A request for source
	// depth or W is a payload input, independent of computed depth.
	// Keep UAV, stencil output, coverage and computed depth unsupported.
	struct PixelInputs {
		bool valid;
		bool attributes;
		bool sourceW;
		bool sourceDepth;
		bool killsPixel;
	};

	static Result DecodePixelInputs(const uint32_t* words, size_t count, PixelInputs& out)
	{
		out = {};
		if (!words)
			return InvalidArgument;
		if (count < 2)
			return TruncatedPacket;
		if (words[0] != 0x784f0000)
			return InvalidHeader;
		const uint32_t flags = words[1];
		if (flags & (1u << 2))
			return UnsupportedUavAccess;
		if ((flags & ~UINT32_C(0x91800100)) || (flags && !(flags & (1u << 31))))
			return UnsupportedPacket;
		out = {bool(flags >> 31), bool(flags & (1u << 8)), bool(flags & (1u << 23)),
			bool(flags & (1u << 24)), bool(flags & (1u << 28))};
		return Success;
	}

	struct PixelState {
		bool stateKnown;
		bool active;
		bool dualSimd8Enabled;
		bool dispatchEnabled[3];
		uint64_t kernelStartPointer[3];
		uint8_t bindingTableEntryCount;
		uint8_t samplerPrefetchCount;
		bool bindingTablePointerKnown;
		uint32_t bindingTablePointerOffset;
		bool samplerPointerKnown;
		uint32_t samplerStatePointerOffset;
	};

	struct SbeState {
		bool stateKnown;
		uint8_t primitiveIdOverrideAttributeSelect;
		uint8_t primitiveIdOverrideComponentMask;
		uint8_t vertexUrbEntryReadOffset;
		uint8_t vertexUrbEntryReadLength;
		uint8_t outputAttributeCount;
		bool attributeSwizzleEnable;
		bool forceVertexUrbEntryReadOffset;
		bool forceVertexUrbEntryReadLength;
		uint32_t pointSpriteTextureCoordinateEnable;
		uint32_t constantInterpolationEnable;
		uint64_t activeComponentFormats;
	};

	struct SbeSwizState {
		bool stateKnown;
		uint16_t attributes[16];
		uint32_t wrapShortestEnables[2];
	};

	struct UnsupportedStageState {
		bool stateKnown;
		bool enabled;
	};

	// Packet state is caller-owned and persistent across ApplyPacket() calls.
	// It starts unknown when zero-initialized. A failed packet clears it so a
	// caller cannot accidentally continue with stale stage state.
	struct State {
		VertexState vertex;
		PixelState pixel;
		UnsupportedStageState hull;
		UnsupportedStageState domain;
		UnsupportedStageState geometry;
		SbeState sbe;
		SbeSwizState sbeSwiz;
	};

	// Applies one packet and reports its fixed GenXML length. Following dwords
	// are ignored. BTP alignment is explicit trusted state because GT_MODE's
	// Binding Table Alignment register field is not encoded in the pointer packet.
	static Result ApplyPacket(const uint32_t* dwords, size_t dwordCount,
		BtpAlignmentMode btpAlignmentMode, State& state,
		size_t& packetDwordCount)
	{
		packetDwordCount = 0;
		if (dwords == NULL || dwordCount == 0) {
			state = {};
			return InvalidArgument;
		}

		const PacketKind kind = IdentifyPacket(dwords[0]);
		if (kind == kUnknownPacket) {
			state = {};
			return UnsupportedPacket;
		}

		const uint32_t expectedHeader = ExpectedHeader(kind);
		if (dwords[0] != expectedHeader) {
			state = {};
			return InvalidHeader;
		}

		const size_t expectedDwords = ExpectedDwords(kind);
		if (dwordCount < expectedDwords) {
			state = {};
			return TruncatedPacket;
		}

		State candidate = state;
		Result result = Success;
		switch (kind) {
			case kVertexShaderPacket:
				result = DecodeVertex(dwords, candidate.vertex);
				break;
			case kPixelShaderPacket:
				result = DecodePixel(dwords, candidate.pixel);
				break;
			case kVertexBindingTablePacket:
				result = DecodeBindingTablePointer(dwords,
					btpAlignmentMode, candidate.vertex.bindingTablePointerOffset);
				if (result == Success)
					candidate.vertex.bindingTablePointerKnown = true;
				break;
			case kPixelBindingTablePacket:
				result = DecodeBindingTablePointer(dwords,
					btpAlignmentMode, candidate.pixel.bindingTablePointerOffset);
				if (result == Success)
					candidate.pixel.bindingTablePointerKnown = true;
				break;
			case kVertexSamplerPointerPacket:
				result = DecodeSamplerPointer(dwords,
					candidate.vertex.samplerStatePointerOffset);
				if (result == Success)
					candidate.vertex.samplerPointerKnown = true;
				break;
			case kPixelSamplerPointerPacket:
				result = DecodeSamplerPointer(dwords,
					candidate.pixel.samplerStatePointerOffset);
				if (result == Success)
					candidate.pixel.samplerPointerKnown = true;
				break;
			case kSbePacket:
				result = DecodeSbe(dwords, candidate.sbe);
				break;
			case kSbeSwizPacket:
				result = DecodeSbeSwiz(dwords, candidate.sbeSwiz);
				break;
			case kUnsupportedHsPacket:
				result = ValidateUnsupportedStagePacket(dwords, kind);
				if (result == Success) {
					candidate.hull.stateKnown = true;
					candidate.hull.enabled =
						(dwords[2] & UINT32_C(0x80000000)) != 0;
					if (candidate.hull.enabled)
						result = UnsupportedActiveStage;
				}
				break;
			case kUnsupportedDsPacket: {
				result = ValidateUnsupportedStagePacket(dwords, kind);
				if (result == Success) {
					candidate.domain.stateKnown = true;
					candidate.domain.enabled = (dwords[7] & UINT32_C(1)) != 0;
					if (candidate.domain.enabled)
						result = UnsupportedActiveStage;
				}
				break;
			}
			case kUnsupportedGsPacket:
				result = ValidateUnsupportedStagePacket(dwords, kind);
				if (result == Success) {
					candidate.geometry.stateKnown = true;
					candidate.geometry.enabled =
						(dwords[7] & UINT32_C(1)) != 0;
					if (candidate.geometry.enabled)
						result = UnsupportedActiveStage;
				}
				break;
			case kUnknownPacket:
				result = UnsupportedPacket;
				break;
		}

		if (result != Success) {
			state = {};
			return result;
		}

		state = candidate;
		packetDwordCount = expectedDwords;
		return Success;
	}

	// The owner emits one color target entry and no sampler or VS table.
	static bool ValidateColorAttachmentOnlyBindings(const State& state)
	{
		return state.pixel.bindingTableEntryCount == 1
			&& state.pixel.samplerPrefetchCount == 0
			&& state.vertex.bindingTableEntryCount == 0
			&& state.vertex.bindingTablePointerOffset == 0
			&& state.vertex.samplerPrefetchCount == 0;
	}

	static bool ValidateForDraw(const State& state)
	{
		return ValidateForDrawState(state, false);
	}

	// Mesh callers separately prove POINTLIST or TRIANGLELIST. ANV can
	// leave sprite coordinate zero enabled on triangles. Keep the VUE
	// window and swizzle checks even for the replaced point attribute.
	static bool ValidateMeshDraw(const State& state, bool points)
	{
		const auto& s = state.sbe;
		if (!s.stateKnown || s.pointSpriteTextureCoordinateEnable > 1)
			return false;
		if (points && (s.pointSpriteTextureCoordinateEnable != 1
			|| s.outputAttributeCount != 2 || s.constantInterpolationEnable
			|| !s.attributeSwizzleEnable || !state.sbeSwiz.stateKnown
			|| state.sbeSwiz.attributes[0] || state.sbeSwiz.attributes[1]))
			return false;
		return ValidateForDrawState(state, true);
	}

private:
	enum PacketKind {
		kUnknownPacket,
		kVertexShaderPacket,
		kPixelShaderPacket,
		kVertexBindingTablePacket,
		kPixelBindingTablePacket,
		kVertexSamplerPointerPacket,
		kPixelSamplerPointerPacket,
		kUnsupportedHsPacket,
		kUnsupportedDsPacket,
		kUnsupportedGsPacket,
		kSbePacket,
		kSbeSwizPacket
	};

	static PacketKind IdentifyPacket(uint32_t header)
	{
		const uint32_t family = header & UINT32_C(0xffffff00);
		switch (family) {
			case UINT32_C(0x78100000): return kVertexShaderPacket;
			case UINT32_C(0x78200000): return kPixelShaderPacket;
			case UINT32_C(0x78260000): return kVertexBindingTablePacket;
			case UINT32_C(0x782a0000): return kPixelBindingTablePacket;
			case UINT32_C(0x782b0000): return kVertexSamplerPointerPacket;
			case UINT32_C(0x782f0000): return kPixelSamplerPointerPacket;
			case UINT32_C(0x781b0000): return kUnsupportedHsPacket;
			case UINT32_C(0x781d0000): return kUnsupportedDsPacket;
			case UINT32_C(0x78110000): return kUnsupportedGsPacket;
			case UINT32_C(0x781f0000): return kSbePacket;
			case UINT32_C(0x78510000): return kSbeSwizPacket;
			default: return kUnknownPacket;
		}
	}

	static uint32_t ExpectedHeader(PacketKind kind)
	{
		switch (kind) {
			case kVertexShaderPacket: return UINT32_C(0x78100007);
			case kPixelShaderPacket: return UINT32_C(0x7820000a);
			case kVertexBindingTablePacket: return UINT32_C(0x78260000);
			case kPixelBindingTablePacket: return UINT32_C(0x782a0000);
			case kVertexSamplerPointerPacket: return UINT32_C(0x782b0000);
			case kPixelSamplerPointerPacket: return UINT32_C(0x782f0000);
			case kUnsupportedHsPacket: return UINT32_C(0x781b0007);
			case kUnsupportedDsPacket: return UINT32_C(0x781d0009);
			case kUnsupportedGsPacket: return UINT32_C(0x78110008);
			case kSbePacket: return UINT32_C(0x781f0004);
			case kSbeSwizPacket: return UINT32_C(0x78510009);
			case kUnknownPacket: break;
		}
		return 0;
	}

	static size_t ExpectedDwords(PacketKind kind)
	{
		switch (kind) {
			case kVertexShaderPacket: return 9;
			case kPixelShaderPacket: return 12;
			case kVertexBindingTablePacket:
			case kPixelBindingTablePacket:
			case kVertexSamplerPointerPacket:
			case kPixelSamplerPointerPacket: return 2;
			case kUnsupportedHsPacket: return 9;
			case kUnsupportedDsPacket: return 11;
			case kUnsupportedGsPacket: return 10;
			case kSbePacket: return 6;
			case kSbeSwizPacket: return 11;
			case kUnknownPacket: break;
		}
		return 0;
	}

	static bool ValidateForDrawState(const State& state, bool mesh)
	{
		if (!state.sbe.stateKnown)
			return !state.sbeSwiz.stateKnown;

		const SbeState& sbe = state.sbe;
		if (sbe.outputAttributeCount > 32
			|| (!mesh && sbe.pointSpriteTextureCoordinateEnable != 0)
			|| sbe.primitiveIdOverrideAttributeSelect != 0
			|| sbe.primitiveIdOverrideComponentMask != 0
			|| !sbe.forceVertexUrbEntryReadOffset
			|| !sbe.forceVertexUrbEntryReadLength
			|| (sbe.outputAttributeCount != 0
				&& sbe.vertexUrbEntryReadLength == 0))
			return false;

		const uint32_t attributeMask = sbe.outputAttributeCount == 32
			? UINT32_MAX : ((UINT32_C(1) << sbe.outputAttributeCount) - 1);
		if ((sbe.constantInterpolationEnable & ~attributeMask) != 0)
			return false;

		if (sbe.attributeSwizzleEnable && sbe.outputAttributeCount != 0
			&& !state.sbeSwiz.stateKnown)
			return false;
		const uint32_t readWindowAttributeCount =
			(uint32_t)sbe.vertexUrbEntryReadLength * 2;
		if (!sbe.attributeSwizzleEnable) {
			if (state.sbeSwiz.stateKnown
				&& (state.sbeSwiz.wrapShortestEnables[0] != 0
					|| state.sbeSwiz.wrapShortestEnables[1] != 0))
				return false;
			for (unsigned i = 0; i < sbe.outputAttributeCount; ++i) {
				if (i >= readWindowAttributeCount
					|| ((sbe.activeComponentFormats >> (i * 2)) & 3) == 0)
					return false;
			}
			return true;
		}
		if (!state.sbeSwiz.stateKnown) {
			for (unsigned i = 0; i < sbe.outputAttributeCount; ++i) {
				if (i >= readWindowAttributeCount
					|| ((sbe.activeComponentFormats >> (i * 2)) & 3) == 0)
					return false;
			}
			return true;
		}

		const SbeSwizState& swiz = state.sbeSwiz;
		if (swiz.wrapShortestEnables[0] != 0
			|| swiz.wrapShortestEnables[1] != 0)
			return false;
		for (unsigned i = 0; i < 16; ++i) {
			const uint16_t detail = swiz.attributes[i];
			if (i >= sbe.outputAttributeCount)
				continue;
			unsigned source = i;
			if (sbe.attributeSwizzleEnable) {
				// This subset supports direct VUE attribute selection only.
				// Constant/facing swizzles and component overrides remain closed.
				if ((detail & ~UINT16_C(0x001f)) != 0)
					return false;
				source = detail & 0x1f;
			} else if (detail != 0) {
				return false;
			}
			if (source >= 32 || source >= readWindowAttributeCount)
				return false;
			const unsigned format =
				(unsigned)((sbe.activeComponentFormats >> (source * 2)) & 3);
			if (format == 0)
				return false;
		}
		for (unsigned i = 16; i < sbe.outputAttributeCount; ++i) {
			if (i >= readWindowAttributeCount
				|| ((sbe.activeComponentFormats >> (i * 2)) & 3) == 0)
				return false;
		}
		return true;
	}

	static Result ValidateUnsupportedStagePacket(const uint32_t* dwords,
		PacketKind kind)
	{
		// These masks include every field defined by the pinned GenXML. HS and
		// DS are defined in gen120.xml; GS is imported from gen110.xml.
		static const uint32_t kHsAllowedMasks[9] = {
			UINT32_C(0xffffffff), UINT32_C(0x3bff3000), UINT32_C(0xa001ff1f),
			UINT32_C(0xffffffc0), UINT32_C(0xffffffff), UINT32_C(0xfffffc0f),
			UINT32_C(0xffffffff), UINT32_C(0x1ffffbff), UINT32_C(0x00000000)
		};
		static const uint32_t kDsAllowedMasks[11] = {
			UINT32_C(0xffffffff), UINT32_C(0xffffffc0), UINT32_C(0xffffffff),
			UINT32_C(0x7bff6080), UINT32_C(0xfffffc0f), UINT32_C(0xffffffff),
			UINT32_C(0x01f3fbf0), UINT32_C(0x7fe0061f), UINT32_C(0x07ffffff),
			UINT32_C(0xffffffc0), UINT32_C(0xffffffff)
		};
		static const uint32_t kGsAllowedMasks[10] = {
			UINT32_C(0xffffffff), UINT32_C(0xffffffc0), UINT32_C(0xffffffff),
			UINT32_C(0xfbff38bf), UINT32_C(0xfffffc0f), UINT32_C(0xffffffff),
			UINT32_C(0x7fffffff), UINT32_C(0x00ffffff), UINT32_C(0xc7ff01ff),
			UINT32_C(0x07ffffff)
		};

		const uint32_t* allowedMasks = NULL;
		size_t dwordCount = 0;
		switch (kind) {
			case kUnsupportedHsPacket:
				allowedMasks = kHsAllowedMasks;
				dwordCount = sizeof(kHsAllowedMasks) / sizeof(kHsAllowedMasks[0]);
				break;
			case kUnsupportedDsPacket:
				allowedMasks = kDsAllowedMasks;
				dwordCount = sizeof(kDsAllowedMasks) / sizeof(kDsAllowedMasks[0]);
				break;
			case kUnsupportedGsPacket:
				allowedMasks = kGsAllowedMasks;
				dwordCount = sizeof(kGsAllowedMasks) / sizeof(kGsAllowedMasks[0]);
				break;
			default:
				return InvalidArgument;
		}

		for (size_t i = 1; i < dwordCount; ++i) {
			if ((dwords[i] & ~allowedMasks[i]) != 0)
				return InvalidReservedBits;
		}
		return Success;
	}

	static Result DecodeSbe(const uint32_t* dwords, SbeState& state)
	{
		// GFX12 GenXML: 3DSTATE_SBE is six dwords.
		if ((dwords[1] & UINT32_C(0xc0000000)) != 0)
			return InvalidReservedBits;

		const uint8_t outputAttributeCount = (dwords[1] >> 22) & 0x3f;
		if (outputAttributeCount > 32)
			return InvalidSbeAttributeCount;

		SbeState decoded = {};
		decoded.stateKnown = true;
		decoded.primitiveIdOverrideAttributeSelect = dwords[1] & 0x1f;
		decoded.primitiveIdOverrideComponentMask = (dwords[1] >> 16) & 0xf;
		decoded.vertexUrbEntryReadOffset = (dwords[1] >> 5) & 0x3f;
		decoded.vertexUrbEntryReadLength = (dwords[1] >> 11) & 0x1f;
		decoded.outputAttributeCount = outputAttributeCount;
		decoded.attributeSwizzleEnable =
			(dwords[1] & (UINT32_C(1) << 21)) != 0;
		decoded.forceVertexUrbEntryReadOffset =
			(dwords[1] & (UINT32_C(1) << 28)) != 0;
		decoded.forceVertexUrbEntryReadLength =
			(dwords[1] & (UINT32_C(1) << 29)) != 0;
		decoded.pointSpriteTextureCoordinateEnable = dwords[2];
		decoded.constantInterpolationEnable = dwords[3];
		decoded.activeComponentFormats = (uint64_t)dwords[4]
			| ((uint64_t)dwords[5] << 32);
		state = decoded;
		return Success;
	}

	static Result DecodeSbeSwiz(const uint32_t* dwords, SbeSwizState& state)
	{
		SbeSwizState decoded = {};
		decoded.stateKnown = true;
		for (unsigned i = 0; i < 16; ++i) {
			const uint32_t packed = dwords[1 + i / 2];
			decoded.attributes[i] = (packed >> ((i & 1) * 16)) & 0xffff;
		}
		decoded.wrapShortestEnables[0] = dwords[9];
		decoded.wrapShortestEnables[1] = dwords[10];
		state = decoded;
		return Success;
	}

	static Result DecodeVertex(const uint32_t* dwords, VertexState& state)
	{
		static const uint32_t kAllowedMasks[9] = {
			UINT32_C(0xffffffff), UINT32_C(0xffffffc0), UINT32_C(0xffffffff),
			UINT32_C(0x7bff3080), UINT32_C(0xfffffc0f), UINT32_C(0xffffffff),
			UINT32_C(0x01f1fbf0), UINT32_C(0xffc00607), UINT32_C(0x07ffffff)
		};
		for (size_t i = 1; i < 9; ++i) {
			if ((dwords[i] & ~kAllowedMasks[i]) != 0)
				return InvalidReservedBits;
		}

		const uint8_t samplerPrefetchCount = (dwords[3] >> 27) & 0x7;
		if (samplerPrefetchCount > 4)
			return InvalidSamplerPrefetchCount;
		if ((dwords[3] & (UINT32_C(1) << 12)) != 0)
			return UnsupportedUavAccess;

		VertexState decoded = state;
		decoded.stateKnown = true;
		decoded.enabled = (dwords[7] & UINT32_C(1)) != 0;
		decoded.simd8DispatchEnabled = (dwords[7] & (UINT32_C(1) << 2)) != 0;
		decoded.accessesUav = false;
		decoded.kernelStartPointer = ReadOffset(dwords, 1);
		decoded.bindingTableEntryCount = (dwords[3] >> 18) & 0xff;
		decoded.samplerPrefetchCount = samplerPrefetchCount;
		state = decoded;
		return Success;
	}

	static Result DecodePixel(const uint32_t* dwords, PixelState& state)
	{
		static const uint32_t kAllowedMasks[12] = {
			UINT32_C(0xffffffff), UINT32_C(0xffffffc0), UINT32_C(0xffffffff),
			UINT32_C(0xffffe880), UINT32_C(0xfffffc0f), UINT32_C(0xffffffff),
			UINT32_C(0xff800bff), UINT32_C(0x007f7f7f),
			UINT32_C(0xffffffc0), UINT32_C(0xffffffff),
			UINT32_C(0xffffffc0), UINT32_C(0xffffffff)
		};
		for (size_t i = 1; i < 12; ++i) {
			if ((dwords[i] & ~kAllowedMasks[i]) != 0)
				return InvalidReservedBits;
		}

		const uint8_t samplerPrefetchCount = (dwords[3] >> 27) & 0x7;
		if (samplerPrefetchCount > 4)
			return InvalidSamplerPrefetchCount;

		PixelState decoded = state;
		decoded.stateKnown = true;
		static const size_t kKernelPointerDwords[3] = {1, 8, 10};
		for (unsigned i = 0; i < 3; ++i) {
			decoded.dispatchEnabled[i] =
				(dwords[6] & (UINT32_C(1) << i)) != 0;
			decoded.kernelStartPointer[i] =
				ReadOffset(dwords, kKernelPointerDwords[i]);
		}
		decoded.active = decoded.dispatchEnabled[0] || decoded.dispatchEnabled[1]
			|| decoded.dispatchEnabled[2];
		// GFX120 uses this bit for a distinct dual-SIMD8 dispatch variant.
		// Preserve it so owner policy can reject it until both programs are
		// separately decoded and validated.
		decoded.dualSimd8Enabled =
			(dwords[6] & (UINT32_C(1) << 5)) != 0;
		decoded.bindingTableEntryCount = (dwords[3] >> 18) & 0xff;
		decoded.samplerPrefetchCount = samplerPrefetchCount;
		state = decoded;
		return Success;
	}

	static Result DecodeBindingTablePointer(const uint32_t* dwords,
		BtpAlignmentMode mode, uint32_t& byteOffset)
	{
		if ((dwords[1] & UINT32_C(0xffff001f)) != 0)
			return InvalidReservedBits;
		const uint32_t encodedOffset = dwords[1] & UINT32_C(0x0000ffe0);
		if (encodedOffset == 0) {
			byteOffset = 0;
			return Success;
		}
		if (mode != kBtpAlignment32Byte && mode != kBtpAlignment256Byte)
			return InvalidBtpMode;

		byteOffset = mode == kBtpAlignment32Byte
			? encodedOffset : encodedOffset << 3;
		return Success;
	}

	static Result DecodeSamplerPointer(const uint32_t* dwords,
		uint32_t& byteOffset)
	{
		if ((dwords[1] & UINT32_C(0x1f)) != 0)
			return InvalidReservedBits;
		byteOffset = dwords[1] & UINT32_C(0xffffffe0);
		return Success;
	}

	static uint64_t ReadOffset(const uint32_t* dwords, size_t lowDword)
	{
		return (uint64_t)dwords[lowDword + 1] << 32
			| (dwords[lowDword] & UINT32_C(0xffffffc0));
	}
};

#endif // INTEL_N100_GEN12_RENDER_STAGE_STATE_H
