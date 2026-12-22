// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_VERTEX_INPUT_DECODER_H
#define INTEL_N100_GEN12_VERTEX_INPUT_DECODER_H

#include <stddef.h>
#include <stdint.h>


// Decodes the variable-length GFX120 3DSTATE_VERTEX_BUFFERS and
// 3DSTATE_VERTEX_ELEMENTS packets into bounded raw records. A vertex-buffer
// result contains only the records in that packet; it is a partial state
// update, not a complete binding table. A stateful consumer must combine the
// records with current vertex-element, VF_INSTANCING, VF_SGVS, and
// VF_SGVS_2 state before deriving vertex fetches for IntelN100Gen12Geometry.
// These decoders do not infer resource ownership, shader use, format size or
// alignment, or effective instancing. They do not authorize submission.
class IntelN100Gen12VertexInputDecoder {
public:
	enum Result {
		Success,
		InvalidArgument,
		TruncatedPacket,
		InvalidHeader,
		InvalidLength,
		InvalidReservedBits,
		InvalidMocs,
		InvalidComponentControl,
		OutputCapacityExceeded
	};

	struct VertexBufferRecord {
		uint32_t vertexBufferIndex;
		uint32_t bufferPitch;
		bool nullVertexBuffer;
		bool addressModifyEnable;
		uint32_t mocs;
		bool l3BypassDisable;
		uint64_t bufferStartingAddress;
		uint32_t bufferSize;
	};

	struct VertexElementRecord {
		uint32_t sourceElementOffset;
		bool edgeFlagEnable;
		// Raw nine-bit ISL surface-format value. This value is sparse; zero is
		// a valid format code and unknown codes are preserved for later policy.
		uint32_t sourceElementFormat;
		bool valid;
		uint32_t vertexBufferIndex;
		// Raw VFCOMP values indexed by source/destination component 0 through 3.
		uint8_t componentControl[4];
	};

	// dwordCount is the number of available words at this stream position.
	// recordCapacity bounds writes through records. On success, recordCount is
	// the number of partial binding records and packetDwordCount is the command
	// length including its header. On failure both counts are zero. Input
	// records are preserved in packet order, including sparse VB indices.
	static Result DecodeVertexBuffers(const uint32_t* dwords, size_t dwordCount,
		VertexBufferRecord* records, size_t recordCapacity,
		size_t& recordCount, size_t& packetDwordCount)
	{
		recordCount = 0;
		packetDwordCount = 0;
		if (dwords == NULL || records == NULL)
			return InvalidArgument;
		if (dwordCount < 1)
			return TruncatedPacket;

		if ((dwords[0] & kHeaderMask) != kVertexBuffersHeader)
			return InvalidHeader;

		const uint32_t dwordLength = dwords[0] & kLengthMask;
		if (dwordLength < 3 || ((dwordLength + 1) % 4) != 0)
			return InvalidLength;

		const size_t count = (dwordLength + 1) / 4;
		const size_t packetLength = dwordLength + kLengthBias;
		if (dwordCount < packetLength)
			return TruncatedPacket;
		if (recordCapacity < count)
			return OutputCapacityExceeded;

		// Validate the complete packet before writing any output records.
		for (size_t i = 0; i < count; ++i) {
			const uint32_t dword0 = dwords[1 + i * 4];
			if ((dword0 & kVertexBufferReservedMask) != 0)
				return InvalidReservedBits;
			if ((dword0 & kMocsMask) == 0)
				return InvalidMocs;
		}

		for (size_t i = 0; i < count; ++i) {
			const size_t offset = 1 + i * 4;
			const uint32_t dword0 = dwords[offset];
			VertexBufferRecord& record = records[i];
			record.bufferPitch = dword0 & kBufferPitchMask;
			record.nullVertexBuffer = (dword0 & kNullVertexBufferMask) != 0;
			record.addressModifyEnable =
				(dword0 & kAddressModifyEnableMask) != 0;
			record.mocs = (dword0 & kMocsMask) >> 16;
			record.l3BypassDisable = (dword0 & kL3BypassDisableMask) != 0;
			record.vertexBufferIndex = (dword0 & kVertexBufferIndexMask) >> 26;
			record.bufferStartingAddress =
				((uint64_t)dwords[offset + 2] << 32) | dwords[offset + 1];
			record.bufferSize = dwords[offset + 3];
		}

		recordCount = count;
		packetDwordCount = packetLength;
		return Success;
	}

	// dwordCount, recordCapacity, and result-count behavior match
	// DecodeVertexBuffers. Raw format IDs are not interpreted or filtered.
	static Result DecodeVertexElements(const uint32_t* dwords, size_t dwordCount,
		VertexElementRecord* records, size_t recordCapacity,
		size_t& recordCount, size_t& packetDwordCount)
	{
		recordCount = 0;
		packetDwordCount = 0;
		if (dwords == NULL || records == NULL)
			return InvalidArgument;
		if (dwordCount < 1)
			return TruncatedPacket;

		if ((dwords[0] & kHeaderMask) != kVertexElementsHeader)
			return InvalidHeader;

		const uint32_t dwordLength = dwords[0] & kLengthMask;
		if (dwordLength < 1 || (dwordLength % 2) == 0)
			return InvalidLength;

		const size_t count = (dwordLength + 1) / 2;
		const size_t packetLength = dwordLength + kLengthBias;
		if (dwordCount < packetLength)
			return TruncatedPacket;
		if (recordCapacity < count)
			return OutputCapacityExceeded;

		// Validate reserved bits and enum encodings before writing any records.
		for (size_t i = 0; i < count; ++i) {
			const uint32_t dword0 = dwords[1 + i * 2];
			const uint32_t dword1 = dwords[2 + i * 2];
			if ((dword0 & kVertexElementDword0ReservedMask) != 0
				|| (dword1 & kVertexElementDword1ReservedMask) != 0)
				return InvalidReservedBits;

			for (uint32_t component = 0; component < 4; ++component) {
				if (!IsDefinedComponentControl(ComponentControl(dword1,
						component)))
					return InvalidComponentControl;
			}
		}

		for (size_t i = 0; i < count; ++i) {
			const uint32_t dword0 = dwords[1 + i * 2];
			const uint32_t dword1 = dwords[2 + i * 2];
			VertexElementRecord& record = records[i];
			record.sourceElementOffset = dword0 & kSourceElementOffsetMask;
			record.edgeFlagEnable = (dword0 & kEdgeFlagEnableMask) != 0;
			record.sourceElementFormat =
				(dword0 & kSourceElementFormatMask) >> 16;
			record.valid = (dword0 & kValidMask) != 0;
			record.vertexBufferIndex = (dword0 & kVertexBufferIndexMask) >> 26;
			for (uint32_t component = 0; component < 4; ++component)
				record.componentControl[component] = ComponentControl(dword1,
					component);
		}

		recordCount = count;
		packetDwordCount = packetLength;
		return Success;
	}

private:
	static uint8_t ComponentControl(uint32_t dword, uint32_t component)
	{
		return (dword >> (28 - 4 * component)) & 0x7;
	}

	static bool IsDefinedComponentControl(uint8_t control)
	{
		return control <= 4 || control == 7;
	}

	static const uint32_t kHeaderMask = UINT32_C(0xffffff00);
	static const uint32_t kLengthMask = UINT32_C(0x000000ff);
	static const uint32_t kLengthBias = 2;
	static const uint32_t kVertexBuffersHeader = UINT32_C(0x78080000);
	static const uint32_t kVertexElementsHeader = UINT32_C(0x78090000);
	static const uint32_t kVertexBufferReservedMask = UINT32_C(0x01809000);
	static const uint32_t kBufferPitchMask = UINT32_C(0x00000fff);
	static const uint32_t kNullVertexBufferMask = UINT32_C(1) << 13;
	static const uint32_t kAddressModifyEnableMask = UINT32_C(1) << 14;
	static const uint32_t kMocsMask = UINT32_C(0x007f0000);
	static const uint32_t kL3BypassDisableMask = UINT32_C(1) << 25;
	static const uint32_t kVertexBufferIndexMask = UINT32_C(0xfc000000);
	static const uint32_t kVertexElementDword0ReservedMask = UINT32_C(0x00007000);
	static const uint32_t kVertexElementDword1ReservedMask = UINT32_C(0x8888ffff);
	static const uint32_t kSourceElementOffsetMask = UINT32_C(0x00000fff);
	static const uint32_t kEdgeFlagEnableMask = UINT32_C(1) << 15;
	static const uint32_t kSourceElementFormatMask = UINT32_C(0x01ff0000);
	static const uint32_t kValidMask = UINT32_C(1) << 25;
};

#endif // INTEL_N100_GEN12_VERTEX_INPUT_DECODER_H
