// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_VF_STATE_DECODER_H
#define INTEL_N100_GEN12_VF_STATE_DECODER_H

#include <stddef.h>
#include <stdint.h>


// Decodes the fixed-length GFX120 VF_INSTANCING, VF_SGVS, and VF_SGVS_2
// packets into persistent typed state. These are syntax decoders only; they
// do not check VE-array membership, resource ownership, or submission safety.
// Field layouts follow Mesa 26.3.0 GenXML gen80.xml and gen110.xml.
class IntelN100Gen12VfStateDecoder {
public:
	enum Result {
		Success,
		InvalidArgument,
		TruncatedPacket,
		InvalidHeader,
		InvalidField
	};

	struct Instancing {
		uint32_t element;
		bool enabled;
		uint32_t stepRate;
	};

	struct SystemValue {
		bool enabled;
		uint32_t element;
		uint32_t component;
		uint32_t sourceSelect;
	};

	struct SystemValues {
		SystemValue vertexId;
		SystemValue instanceId;
	};

	struct ExtendedSystemValues {
		SystemValue values[3];
	};

	static const size_t kInstancingDwordCount = 3;
	static const size_t kSystemValuesDwordCount = 2;
	static const size_t kExtendedSystemValuesDwordCount = 3;

	static Result DecodeInstancing(const uint32_t* dwords, size_t dwordCount,
		Instancing& result)
	{
		result = {};
		if (dwords == NULL)
			return InvalidArgument;
		if (dwordCount < kInstancingDwordCount)
			return TruncatedPacket;
		if (dwords[0] != kInstancingHeader)
			return InvalidHeader;
		if ((dwords[1] & ~kInstancingDword1AllowedMask) != 0)
			return InvalidField;

		result.element = dwords[1] & kElementMask;
		result.enabled = (dwords[1] & kEnableMask) != 0;
		result.stepRate = dwords[2];
		return Success;
	}

	static Result DecodeSystemValues(const uint32_t* dwords,
		size_t dwordCount, SystemValues& result)
	{
		result = {};
		if (dwords == NULL)
			return InvalidArgument;
		if (dwordCount < kSystemValuesDwordCount)
			return TruncatedPacket;
		if (dwords[0] != kSystemValuesHeader)
			return InvalidHeader;
		if ((dwords[1] & ~kSystemValuesDword1AllowedMask) != 0)
			return InvalidField;

		result.vertexId.element = dwords[1] & kVertexIdElementMask;
		result.vertexId.component = (dwords[1] & kVertexIdComponentMask)
			>> kVertexIdComponentShift;
		result.vertexId.enabled = (dwords[1] & kVertexIdEnableMask) != 0;
		result.instanceId.element = (dwords[1] & kInstanceIdElementMask)
			>> kInstanceIdElementShift;
		result.instanceId.component = (dwords[1]
			& kInstanceIdComponentMask) >> kInstanceIdComponentShift;
		result.instanceId.enabled =
			(dwords[1] & kInstanceIdEnableMask) != 0;
		return Success;
	}

	static Result DecodeExtendedSystemValues(const uint32_t* dwords,
		size_t dwordCount, ExtendedSystemValues& result)
	{
		result = {};
		if (dwords == NULL)
			return InvalidArgument;
		if (dwordCount < kExtendedSystemValuesDwordCount)
			return TruncatedPacket;
		if (dwords[0] != kExtendedSystemValuesHeader)
			return InvalidHeader;
		if ((dwords[1] & ~kExtendedDword1AllowedMask) != 0
			|| (dwords[2] & ~kExtendedDword2AllowedMask) != 0)
			return InvalidField;

		result.values[0] = DecodeExtendedValue(dwords[1],
			kXp0ElementMask, kXp0ComponentMask, kXp0EnableMask,
			kXp0SourceSelectMask, 0, kXp0ComponentShift,
			kXp0SourceSelectShift);
		result.values[1] = DecodeExtendedValue(dwords[1],
			kXp1ElementMask, kXp1ComponentMask, kXp1EnableMask,
			kXp1SourceSelectMask, kXp1ElementShift,
			kXp1ComponentShift, kXp1SourceSelectShift);
		result.values[2] = DecodeExtendedValue(dwords[2],
			kXp2ElementMask, kXp2ComponentMask, kXp2EnableMask, 0,
			0, kXp2ComponentShift, 0);
		return Success;
	}

private:
	static SystemValue DecodeExtendedValue(uint32_t dword,
		uint32_t elementMask, uint32_t componentMask, uint32_t enableMask,
		uint32_t sourceSelectMask, uint32_t elementShift,
		uint32_t componentShift, uint32_t sourceSelectShift)
	{
		SystemValue value = {};
		value.enabled = (dword & enableMask) != 0;
		value.element = (dword & elementMask) >> elementShift;
		value.component = (dword & componentMask) >> componentShift;
		if (sourceSelectMask != 0)
			value.sourceSelect = (dword & sourceSelectMask)
				>> sourceSelectShift;
		return value;
	}

	static const uint32_t kInstancingHeader = UINT32_C(0x78490001);
	static const uint32_t kSystemValuesHeader = UINT32_C(0x784a0000);
	static const uint32_t kExtendedSystemValuesHeader = UINT32_C(0x78560001);
	static const uint32_t kElementMask = UINT32_C(0x0000003f);
	static const uint32_t kEnableMask = UINT32_C(0x00000100);
	static const uint32_t kInstancingDword1AllowedMask =
		kElementMask | kEnableMask;
	static const uint32_t kVertexIdElementMask = UINT32_C(0x0000003f);
	static const uint32_t kVertexIdComponentMask = UINT32_C(0x00006000);
	static const uint32_t kVertexIdEnableMask = UINT32_C(0x00008000);
	static const uint32_t kInstanceIdElementMask = UINT32_C(0x003f0000);
	static const uint32_t kInstanceIdComponentMask = UINT32_C(0x60000000);
	static const uint32_t kInstanceIdEnableMask = UINT32_C(0x80000000);
	static const uint32_t kSystemValuesDword1AllowedMask =
		kVertexIdElementMask | kVertexIdComponentMask | kVertexIdEnableMask
		| kInstanceIdElementMask | kInstanceIdComponentMask
		| kInstanceIdEnableMask;
	static const uint32_t kXp0ElementMask = UINT32_C(0x0000003f);
	static const uint32_t kXp0SourceSelectMask = UINT32_C(0x00001000);
	static const uint32_t kXp0ComponentMask = UINT32_C(0x00006000);
	static const uint32_t kXp0EnableMask = UINT32_C(0x00008000);
	static const uint32_t kXp1ElementMask = UINT32_C(0x003f0000);
	static const uint32_t kXp1SourceSelectMask = UINT32_C(0x10000000);
	static const uint32_t kXp1ComponentMask = UINT32_C(0x60000000);
	static const uint32_t kXp1EnableMask = UINT32_C(0x80000000);
	static const uint32_t kXp2ElementMask = UINT32_C(0x0000003f);
	static const uint32_t kXp2ComponentMask = UINT32_C(0x00006000);
	static const uint32_t kXp2EnableMask = UINT32_C(0x00008000);
	static const uint32_t kExtendedDword1AllowedMask =
		kXp0ElementMask | kXp0SourceSelectMask | kXp0ComponentMask
		| kXp0EnableMask | kXp1ElementMask | kXp1SourceSelectMask
		| kXp1ComponentMask | kXp1EnableMask;
	static const uint32_t kExtendedDword2AllowedMask =
		kXp2ElementMask | kXp2ComponentMask | kXp2EnableMask;
	static const uint32_t kVertexIdComponentShift = 13;
	static const uint32_t kInstanceIdElementShift = 16;
	static const uint32_t kInstanceIdComponentShift = 29;
	static const uint32_t kXp1ElementShift = 16;
	static const uint32_t kXp0ComponentShift = 13;
	static const uint32_t kXp1ComponentShift = 29;
	static const uint32_t kXp2ComponentShift = 13;
	static const uint32_t kXp0SourceSelectShift = 12;
	static const uint32_t kXp1SourceSelectShift = 28;
};

#endif // INTEL_N100_GEN12_VF_STATE_DECODER_H
