// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_PRIMITIVE_DECODER_H
#define INTEL_N100_GEN12_PRIMITIVE_DECODER_H

#include <stddef.h>
#include <stdint.h>

#include "IntelN100Gen12Geometry.h"


// Decodes the fixed-length, nonconditional Gen12 3DPRIMITIVE_EXTENDED form
// emitted by ANV for direct vkCmdDraw and vkCmdDrawIndexed commands.
// Predicate/UAV-coherency and indirect-parameter modes are rejected until
// their state is validated too. This derives draw metadata only: it does not
// validate pipeline state or resources, and it never authorizes submission.
// Packet fields follow Mesa 26.3.0's GFX120 generated pack data. Effective
// topology is tracked separately from this packet in VF_TOPOLOGY state.
class IntelN100Gen12PrimitiveDecoder {
public:
	enum Result {
		Success,
		InvalidArgument,
		TruncatedPacket,
		InvalidHeader,
		UnsupportedMode,
		InvalidField
	};

	struct Draw {
		IntelN100Gen12Geometry::Draw geometry;
		uint32_t instanceCount;
		uint32_t firstInstance;
	};

	static const size_t kDwordCount = 10;
	static const size_t kRectListClearDwordCount = 7;

	// dwordCount is the number of available words at this stream position. On
	// success the caller advances by kDwordCount; remaining words are later
	// packets in the same immutable batch snapshot.
	static Result Decode(const uint32_t* dwords, size_t dwordCount,
		Draw& draw)
	{
		draw = {};
		if (dwords == NULL)
			return InvalidArgument;
		if (dwordCount < kDwordCount)
			return TruncatedPacket;

		// The command type/subtype/opcode, dword length (8, with bias 2),
		// and Extended Parameters Present bit form the Gen12 direct ANV header.
		// Predicate, UAV coherency, indirect-parameter, and reserved bits remain
		// zero in this supported direct-draw form.
		if ((dwords[0] & ~kHeaderModeMask) != kDirectDrawHeader)
			return InvalidHeader;
		if ((dwords[0] & kHeaderModeMask) != 0)
			return UnsupportedMode;

		const uint32_t primitiveControl = dwords[1];
		if ((primitiveControl & ~kPrimitiveControlAllowedMask) != 0)
			return InvalidField;
		if ((primitiveControl & kEndOffsetMask) != 0)
			return UnsupportedMode;
		const bool indexed = (primitiveControl & kVertexAccessMask) != 0;

		// ANV programs the Vulkan topology in the separate VF_TOPOLOGY state
		// packet. Its GFX120 direct-draw packet leaves these bits zero; do not
		// mistake a packet-local value for the effective topology state.
		if ((primitiveControl & kTopologyMask) != 0)
			return UnsupportedMode;

		// ANV's direct vkCmdDraw emits BaseVertexLocation=0. Indexed draws use
		// that field as their signed base vertex and require a tracked index
		// buffer in the stream analyzer.
		if (!indexed && dwords[6] != 0)
			return UnsupportedMode;

		// Gen12's extended parameters carry baseVertex/firstVertex,
		// firstInstance, and drawID. ANV mirrors the corresponding direct-draw
		// field and uses drawID zero. Require consistency so later analysis
		// cannot observe two different descriptions of the draw.
		if (dwords[7] != (indexed ? dwords[6] : dwords[3])
			|| dwords[8] != dwords[5])
			return InvalidField;
		if (dwords[9] != 0)
			return UnsupportedMode;

		draw.geometry = indexed
			? IntelN100Gen12Geometry::Draw{true, 0, 0, dwords[3], dwords[2],
				(int32_t)dwords[6]}
			: IntelN100Gen12Geometry::Draw{false, dwords[3], dwords[2], 0, 0, 0};
		draw.instanceCount = dwords[4];
		draw.firstInstance = dwords[5];
		return Success;
	}

	// V53's one-operation BLORP clear is a non-extended RECTLIST primitive.
	// Keep it separate from the ordinary Vulkan direct-draw decoder so its
	// narrow count/instance shape cannot widen normal primitive admission.
	static Result DecodeRectListClear(const uint32_t* dwords, size_t dwordCount,
		Draw& draw)
	{
		draw = {};
		if (dwords == NULL)
			return InvalidArgument;
		if (dwordCount < kRectListClearDwordCount)
			return TruncatedPacket;
		if (dwords[0] != kRectListClearHeader)
			return InvalidHeader;
		if (dwords[1] != kRectListTopology)
			return UnsupportedMode;
		if (dwords[2] != 3 || dwords[3] != 0 || dwords[4] != 1
			|| dwords[5] != 0 || dwords[6] != 0)
			return InvalidField;

		draw.geometry = {false, 0, 3, 0, 0, 0};
		draw.instanceCount = 1;
		draw.firstInstance = 0;
		return Success;
	}

	// The submit deadline is 100 ms and a timed-out RCS is not reset, so the
	// GPU work of one draw must stay bounded. Instancing is never admitted
	// (instanced fetch is rejected), and a zero stride lets the vertex count
	// grow without growing the checked fetch range. Quake II's largest draws
	// are a few thousand vertices.
	static const uint32_t kMaxDrawVertices = UINT32_C(1) << 20;

	static bool WithinExecutionLimits(const Draw& draw)
	{
		const IntelN100Gen12Geometry::Draw& geometry = draw.geometry;
		return draw.instanceCount == 1 && draw.firstInstance == 0
			&& (geometry.indexed ? geometry.indexCount : geometry.vertexCount)
				<= kMaxDrawVertices;
	}

private:
	static const uint32_t kRectListClearHeader = UINT32_C(0x7b000005);
	static const uint32_t kRectListTopology = UINT32_C(15);
	static const uint32_t kTopologyMask = UINT32_C(0x0000003f);
	static const uint32_t kDirectDrawHeader = UINT32_C(0x7b000808);
	static const uint32_t kHeaderModeMask = UINT32_C(0x00000700);
	static const uint32_t kVertexAccessMask = UINT32_C(0x00000100);
	static const uint32_t kEndOffsetMask = UINT32_C(0x00000200);
	static const uint32_t kPrimitiveControlAllowedMask =
		kTopologyMask | kVertexAccessMask | kEndOffsetMask;
};

#endif // INTEL_N100_GEN12_PRIMITIVE_DECODER_H
