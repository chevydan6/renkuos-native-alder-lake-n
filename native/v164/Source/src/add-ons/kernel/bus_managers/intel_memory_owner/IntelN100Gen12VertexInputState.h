// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_VERTEX_INPUT_STATE_H
#define INTEL_N100_GEN12_VERTEX_INPUT_STATE_H

#include <stddef.h>
#include <stdint.h>

#include "IntelN100Gen12Geometry.h"
#include "IntelN100Gen12VertexFormat.h"
#include "IntelN100Gen12VertexInputDecoder.h"


// Reduces the persistent GFX120 vertex-input packets into bounded geometry
// inputs. VB packets update individual bindings; VE packets replace the full
// element array. Instancing and both system-value packets must be supplied as
// known state before a draw can be converted. This does not validate resource
// ownership or authorize command publication.
class IntelN100Gen12VertexInputState {
public:
	static const size_t kMaxBindings = 33;
	static const size_t kMaxElements = 64;
	static const uint8_t kStoreSource = 1;
	static const uint8_t kStoreZero = 2;
	static const uint8_t kStoreOneFloat = 3;
	static const uint8_t kStoreOneInteger = 4;
	static const uint8_t kNoStore = 0;

	typedef IntelN100Gen12VertexInputDecoder Decoder;
	typedef IntelN100Gen12Geometry Geometry;

	enum Result {
		Success,
		InvalidArgument,
		UnknownState,
		BindingOutOfRange,
		DuplicateBinding,
		TooManyElements,
		InvalidState,
		InvalidVertexElement,
		MissingBinding,
		InvalidVertexBuffer,
		UnsupportedFeature,
		UnsupportedFormat
	};

	struct SystemValue {
		bool enabled;
		uint32_t element;
		uint32_t component;
		// VF_SGVS_2 XP0/XP1 source-select fields. XP2 has no source-select
		// field and leaves this zero.
		uint32_t sourceSelect;
	};

	struct SystemValues {
		SystemValue vertexId;
		SystemValue instanceId;
	};

	struct ExtendedSystemValues {
		SystemValue values[3];
	};

	struct GeometryInputs {
		Geometry::VertexBuffer vertexBuffers[Geometry::kMaxVertexBindings];
		size_t vertexBufferCount;
		Geometry::VertexElement vertexElements[Geometry::kMaxVertexElements];
		size_t vertexElementCount;
		size_t urbInputBytes;
	};

	IntelN100Gen12VertexInputState()
		:
		fVertexBuffers(),
		fVertexBufferKnown(),
		fVertexElements(),
		fVertexElementCount(0),
		fVertexElementsKnown(false),
		fInstancingKnown(),
		fInstancingEnabled(),
		fInstancingStepRate(),
		fSystemValues(),
		fSystemValuesKnown(false),
		fExtendedSystemValues(),
		fExtendedSystemValuesKnown(false)
	{
	}

	// Apply a partial 3DSTATE_VERTEX_BUFFERS update. Validation is completed
	// before any slot is changed, so duplicate or out-of-range records cannot
	// leave a partially updated state.
	Result ApplyVertexBuffers(const Decoder::VertexBufferRecord* records,
		size_t recordCount)
	{
		if (recordCount > kMaxBindings
			|| (recordCount != 0 && records == NULL))
			return InvalidArgument;

		for (size_t i = 0; i < recordCount; ++i) {
			if (records[i].vertexBufferIndex >= kMaxBindings)
				return BindingOutOfRange;
			for (size_t previous = 0; previous < i; ++previous) {
				if (records[previous].vertexBufferIndex
						== records[i].vertexBufferIndex)
					return DuplicateBinding;
			}
		}

		for (size_t i = 0; i < recordCount; ++i) {
			const uint32_t index = records[i].vertexBufferIndex;
			fVertexBuffers[index] = records[i];
			fVertexBufferKnown[index] = true;
		}
		return Success;
	}

	// 3DSTATE_VERTEX_ELEMENTS replaces all prior element state.
	Result ReplaceVertexElements(const Decoder::VertexElementRecord* records,
		size_t recordCount)
	{
		if (recordCount > kMaxElements)
			return TooManyElements;
		if (recordCount != 0 && records == NULL)
			return InvalidArgument;

		for (size_t i = 0; i < kMaxElements; ++i)
			fVertexElements[i] = {};
		for (size_t i = 0; i < recordCount; ++i)
			fVertexElements[i] = records[i];
		fVertexElementCount = recordCount;
		fVertexElementsKnown = true;
		return Success;
	}

	// VF_INSTANCING is indexed by VE slot and is independently persistent.
	Result SetInstancing(uint32_t element, bool enabled, uint32_t stepRate)
	{
		if (element >= kMaxElements)
			return InvalidState;
		fInstancingKnown[element] = true;
		fInstancingEnabled[element] = enabled;
		fInstancingStepRate[element] = stepRate;
		return Success;
	}

	Result SetSystemValues(const SystemValues& values)
	{
		if (!IsSystemValueValid(values.vertexId, false)
			|| !IsSystemValueValid(values.instanceId, false))
			return InvalidState;
		fSystemValues = values;
		fSystemValuesKnown = true;
		return Success;
	}

	Result SetExtendedSystemValues(const ExtendedSystemValues& values)
	{
		for (size_t i = 0; i < 3; ++i) {
			if (!IsSystemValueValid(values.values[i], i < 2))
				return InvalidState;
		}
		fExtendedSystemValues = values;
		fExtendedSystemValuesKnown = true;
		return Success;
	}

	// Produce only real per-vertex memory fetches. Constant dummy VEs and
	// system-value VEs stay out of Geometry's buffer range calculation.
	Result BuildGeometryInputs(GeometryInputs& inputs) const
	{
		return BuildGeometryInputsInternal(inputs, false);
	}

	// BLORP RECTLIST clears may route one SGVS component into a VUE element
	// while fetching its other components from a vertex buffer. Keep that
	// mixed source/system-value case confined to the separately validated
	// disabled-VS clear operation.
	Result BuildRectListClearGeometryInputs(GeometryInputs& inputs) const
	{
		return BuildGeometryInputsInternal(inputs, true);
	}

	bool HasRectListClearSystemValueState() const
	{
		if (!fSystemValuesKnown || !fExtendedSystemValuesKnown
			|| fSystemValues.vertexId.enabled
			|| !fSystemValues.instanceId.enabled
			|| fSystemValues.instanceId.element != 0
			|| fSystemValues.instanceId.component != 1
			|| fSystemValues.instanceId.sourceSelect != 0)
			return false;
		for (size_t i = 0; i < 3; ++i) {
			if (fExtendedSystemValues.values[i].enabled)
				return false;
		}
		return true;
	}

	// The BLORP copy shader expects constants in specific VUE slots.
	// Fetch containment alone would allow those slots to be permuted.
	bool HasRectListCopyVertexInput(bool tiledReadback) const
	{
		return HasRectListVertexInput(tiledReadback ? 4 : 5, tiledReadback ? 48 : 64);
	}

	bool HasTwoFloat2Inputs() const
	{
		if (!fVertexElementsKnown || fVertexElementCount != 2)
			return false;
		for (size_t i = 0; i < 2; ++i) {
			const auto& e = fVertexElements[i];
			if (!e.valid || e.edgeFlagEnable || e.vertexBufferIndex || e.sourceElementOffset != i * 8
				|| e.sourceElementFormat != 133 || e.componentControl[0] != kStoreSource
				|| e.componentControl[1] != kStoreSource || e.componentControl[2] != kStoreZero
				|| e.componentControl[3] != kStoreOneFloat)
				return false;
		}
		return true;
	}

	bool HasRectListDepthClearVertexInput() const
	{
		return HasRectListVertexInput(2, 16);
	}

private:
	bool HasRectListVertexInput(size_t elementCount, size_t attributeBytes) const
	{
		if (!fVertexElementsKnown || fVertexElementCount != elementCount
			|| !fVertexBufferKnown[0] || !fVertexBufferKnown[1]
			|| fVertexBuffers[0].bufferPitch != 12
			|| fVertexBuffers[0].bufferSize != 36
			|| fVertexBuffers[1].bufferPitch != 0
			|| fVertexBuffers[1].bufferSize != attributeBytes)
			return false;

		const uint32_t offsets[] = {0, 0, 16, 32, 48};
		const uint8_t controls[][4] = {
			{kStoreSource, kStoreZero, kStoreZero, kStoreZero},
			{kStoreSource, kStoreSource, kStoreSource, kStoreOneFloat},
			{kStoreSource, kStoreSource, kStoreSource, kStoreSource},
			{kStoreSource, kStoreSource, kStoreSource, kStoreSource},
			{kStoreSource, kStoreSource, kStoreSource, kStoreSource},
		};
		for (size_t i = 0; i < elementCount; ++i) {
			const Decoder::VertexElementRecord& element = fVertexElements[i];
			if (!element.valid || element.edgeFlagEnable
				|| element.sourceElementOffset != offsets[i]
				|| element.vertexBufferIndex != (i == 1 ? 0u : 1u)
				|| element.sourceElementFormat != (i == 1 ? 64u : 0u))
				return false;
			for (size_t component = 0; component < 4; ++component) {
				if (element.componentControl[component] != controls[i][component])
					return false;
			}
		}
		return true;
	}

	Result BuildGeometryInputsInternal(GeometryInputs& inputs,
		bool allowMixedSystemValues) const
	{
		inputs = {};
		if (!fVertexElementsKnown || !fSystemValuesKnown
			|| !fExtendedSystemValuesKnown)
			return UnknownState;
		GeometryInputs candidate = {};

		bool systemTargets[kMaxElements][4] = {};
		if (!AddSystemTarget(fSystemValues.vertexId, systemTargets)
			|| !AddSystemTarget(fSystemValues.instanceId, systemTargets))
			return InvalidState;
		for (size_t i = 0; i < 3; ++i) {
			if (!AddSystemTarget(fExtendedSystemValues.values[i],
					systemTargets))
				return InvalidState;
		}

		for (size_t elementIndex = 0;
			elementIndex < fVertexElementCount; ++elementIndex) {
			const Decoder::VertexElementRecord& source =
				fVertexElements[elementIndex];
			// Bound the unpacked VF output, including slots with no memory
			// fetch. Packing only removes components from this bound.
			IntelN100Gen12VertexFormat::Info format = {};
			const bool knownFormat = IntelN100Gen12VertexFormat::Lookup(
				source.sourceElementFormat, format);
			candidate.urbInputBytes += (knownFormat && format.alignment != 8) ? 16 : 32;
			bool hasSystemTarget = false;
			for (size_t component = 0; component < 4; ++component)
				hasSystemTarget = hasSystemTarget
					|| systemTargets[elementIndex][component];

			if (hasSystemTarget && !source.valid)
				return InvalidState;
			if (!source.valid)
				continue;

			bool hasSourceComponent = false;
			for (size_t component = 0; component < 4; ++component) {
				const uint8_t control = source.componentControl[component];
				if (control == 7)
					return UnsupportedFeature;
				if (control > kStoreOneInteger)
					return InvalidVertexElement;
				hasSourceComponent = hasSourceComponent
					|| control == kStoreSource;
			}

			if (hasSystemTarget) {
				for (size_t component = 0; component < 4; ++component) {
					if (systemTargets[elementIndex][component]
						&& source.componentControl[component] == kStoreSource)
						return InvalidState;
				}
				if (!hasSourceComponent)
					continue;
				if (!allowMixedSystemValues)
					return InvalidState;
			}
			if (!hasSourceComponent)
				continue;
			if (source.componentControl[0] != kStoreSource
				|| source.edgeFlagEnable)
				return UnsupportedFeature;
			if (!fInstancingKnown[elementIndex])
				return UnknownState;
			if (fInstancingEnabled[elementIndex])
				return UnsupportedFeature;

			if (source.vertexBufferIndex >= kMaxBindings)
				return BindingOutOfRange;
			if (!fVertexBufferKnown[source.vertexBufferIndex])
				return MissingBinding;
			const Decoder::VertexBufferRecord& buffer =
				fVertexBuffers[source.vertexBufferIndex];
			if (buffer.nullVertexBuffer || buffer.bufferSize == 0)
				return InvalidVertexBuffer;

			if (!knownFormat)
				return UnsupportedFormat;

			size_t outputBuffer = candidate.vertexBufferCount;
			for (size_t i = 0; i < candidate.vertexBufferCount; ++i) {
				if (candidate.vertexBuffers[i].binding
						== source.vertexBufferIndex) {
					outputBuffer = i;
					break;
				}
			}
			if (outputBuffer == candidate.vertexBufferCount) {
				if (candidate.vertexBufferCount
						>= Geometry::kMaxVertexBindings)
					return TooManyElements;
				Geometry::VertexBuffer& output =
					candidate.vertexBuffers[candidate.vertexBufferCount++];
				output.binding = source.vertexBufferIndex;
				output.gpuAddress = buffer.bufferStartingAddress;
				output.byteSize = buffer.bufferSize;
				output.stride = buffer.bufferPitch;
			}

			if (candidate.vertexElementCount >= Geometry::kMaxVertexElements)
				return TooManyElements;
			Geometry::VertexElement& output =
				candidate.vertexElements[candidate.vertexElementCount++];
			output.binding = source.vertexBufferIndex;
			output.offset = source.sourceElementOffset;
			output.byteSize = format.byteSize;
			output.alignment = format.alignment;
		}

		inputs = candidate;
		return Success;
	}

	private:
	static bool IsSystemValueValid(const SystemValue& value,
		bool hasSourceSelect)
	{
		return !value.enabled || (value.element < kMaxElements
			&& value.component < 4
			&& (!hasSourceSelect || value.sourceSelect <= 1));
	}

	bool AddSystemTarget(const SystemValue& value,
		bool targets[kMaxElements][4]) const
	{
		if (!value.enabled)
			return true;
		if (value.element >= fVertexElementCount || value.component >= 4
			|| targets[value.element][value.component])
			return false;
		targets[value.element][value.component] = true;
		return true;
	}

	Decoder::VertexBufferRecord fVertexBuffers[kMaxBindings];
	bool fVertexBufferKnown[kMaxBindings];
	Decoder::VertexElementRecord fVertexElements[kMaxElements];
	size_t fVertexElementCount;
	bool fVertexElementsKnown;
	bool fInstancingKnown[kMaxElements];
	bool fInstancingEnabled[kMaxElements];
	uint32_t fInstancingStepRate[kMaxElements];
	SystemValues fSystemValues;
	bool fSystemValuesKnown;
	ExtendedSystemValues fExtendedSystemValues;
	bool fExtendedSystemValuesKnown;
};

#endif // INTEL_N100_GEN12_VERTEX_INPUT_STATE_H
