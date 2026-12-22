// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_VF_TOPOLOGY_DECODER_H
#define INTEL_N100_GEN12_VF_TOPOLOGY_DECODER_H

#include <stddef.h>
#include <stdint.h>


// Decodes the GFX120 3DSTATE_VF_TOPOLOGY packet emitted by ANV. This is
// syntax/state decoding only; the caller must retain the latest valid value
// and require one before accepting a draw. It does not authorize submission.
// Packet fields follow Mesa 26.3.0's generated GFX120 pack data and
// genX_gfx_state.c Vulkan-to-Intel topology mapping.
class IntelN100Gen12VfTopologyDecoder {
public:
	enum Result {
		Success,
		InvalidArgument,
		TruncatedPacket,
		InvalidHeader,
		InvalidTopology,
		InvalidField
	};

	static const size_t kDwordCount = 2;

	// dwordCount is the number of available words at this stream position. On
	// success the caller advances by kDwordCount; later words are following
	// batch packets.
	static Result Decode(const uint32_t* dwords, size_t dwordCount,
		uint32_t& topology)
	{
		topology = 0;
		if (dwords == NULL)
			return InvalidArgument;
		if (dwordCount < kDwordCount)
			return TruncatedPacket;
		if (dwords[0] != kHeader)
			return InvalidHeader;
		if ((dwords[1] & ~kTopologyMask) != 0)
			return InvalidField;

		const uint32_t candidate = dwords[1] & kTopologyMask;
		if (!IsVulkanTopology(candidate))
			return InvalidTopology;
		topology = candidate;
		return Success;
	}

	// RECTLIST is not a Vulkan primitive topology. This decodes its state
	// syntax for the separate, operation-typed private clear path; the stream
	// analyzer must still prove the entire disabled-VS clear operation before
	// exposing a successful clear result.
	static Result DecodeRectList(const uint32_t* dwords, size_t dwordCount,
		uint32_t& topology)
	{
		topology = 0;
		if (dwords == NULL)
			return InvalidArgument;
		if (dwordCount < kDwordCount)
			return TruncatedPacket;
		if (dwords[0] != kHeader)
			return InvalidHeader;
		if ((dwords[1] & ~kTopologyMask) != 0)
			return InvalidField;
		if ((dwords[1] & kTopologyMask) != kRectList)
			return InvalidTopology;
		topology = kRectList;
		return Success;
	}

private:
	static bool IsVulkanTopology(uint32_t topology)
	{
		// Mesa maps point/line/triangle and adjacency topologies to Gen12
		// encodings 1-6 and 9-12. Tessellation maps patch sizes 1-32 to 32-63.
		return (topology >= 1 && topology <= 6)
			|| (topology >= 9 && topology <= 12)
			|| (topology >= 32 && topology <= 63);
	}

	static const uint32_t kHeader = UINT32_C(0x784b0000);
	static const uint32_t kTopologyMask = UINT32_C(0x0000003f);
	static const uint32_t kRectList = UINT32_C(15);
};

#endif // INTEL_N100_GEN12_VF_TOPOLOGY_DECODER_H
