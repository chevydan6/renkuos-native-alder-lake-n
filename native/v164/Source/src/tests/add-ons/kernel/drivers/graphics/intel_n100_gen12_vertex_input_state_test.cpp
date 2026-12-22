// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>

#include <IntelN100Gen12VertexInputState.h>

using State = IntelN100Gen12VertexInputState;
using Decoder = IntelN100Gen12VertexInputDecoder;

static Decoder::VertexBufferRecord
MakeBuffer(uint32_t index, uint64_t address, uint32_t size, uint32_t pitch)
{
	Decoder::VertexBufferRecord record = {};
	record.vertexBufferIndex = index;
	record.bufferPitch = pitch;
	record.bufferStartingAddress = address;
	record.bufferSize = size;
	return record;
}


static Decoder::VertexElementRecord
MakeElement(uint32_t buffer, uint32_t offset, uint32_t format)
{
	Decoder::VertexElementRecord record = {};
	record.valid = true;
	record.vertexBufferIndex = buffer;
	record.sourceElementOffset = offset;
	record.sourceElementFormat = format;
	record.componentControl[0] = 1; // STORE_SRC
	for (size_t i = 1; i < 4; ++i)
		record.componentControl[i] = 2; // STORE_0
	return record;
}


static void
SetNoSystemValues(State& state)
{
	State::SystemValues values = {};
	State::ExtendedSystemValues extended = {};
	assert(state.SetSystemValues(values) == State::Success);
	assert(state.SetExtendedSystemValues(extended) == State::Success);
}


static void
TestBuildsInterleavedFetchesFromMergedPartialBufferState()
{
	State state;
	const Decoder::VertexBufferRecord first[] = {
		MakeBuffer(0, 0x200000, 256, 16)
	};
	const Decoder::VertexBufferRecord second[] = {
		MakeBuffer(1, 0x300000, 512, 24)
	};
	assert(state.ApplyVertexBuffers(first, 1) == State::Success);
	assert(state.ApplyVertexBuffers(second, 1) == State::Success);

	const Decoder::VertexElementRecord elements[] = {
		MakeElement(0, 4, 216), // ISL_FORMAT_R32_FLOAT
		MakeElement(1, 8, 133)  // ISL_FORMAT_R32G32_FLOAT
	};
	assert(state.ReplaceVertexElements(elements, 2) == State::Success);
	assert(state.SetInstancing(0, false, 1) == State::Success);
	assert(state.SetInstancing(1, false, 1) == State::Success);
	SetNoSystemValues(state);

	State::GeometryInputs inputs = {};
	assert(state.BuildGeometryInputs(inputs) == State::Success);
	assert(inputs.vertexBufferCount == 2);
	assert(inputs.vertexBuffers[0].binding == 0);
	assert(inputs.vertexBuffers[0].gpuAddress == 0x200000);
	assert(inputs.vertexBuffers[1].binding == 1);
	assert(inputs.vertexBuffers[1].byteSize == 512);
	assert(inputs.vertexElementCount == 2);
	assert(inputs.vertexElements[0].byteSize == 4);
	assert(inputs.vertexElements[0].alignment == 4);
	assert(inputs.vertexElements[1].byteSize == 8);
	assert(inputs.vertexElements[1].alignment == 4);
	assert(inputs.urbInputBytes == 32);
}


static void
TestRejectsUnknownOrEnabledPerInstanceState()
{
	State unknown;
	const Decoder::VertexBufferRecord buffer[] = {
		MakeBuffer(0, 0x200000, 64, 16)
	};
	const Decoder::VertexElementRecord element[] = {MakeElement(0, 0, 216)};
	assert(unknown.ApplyVertexBuffers(buffer, 1) == State::Success);
	assert(unknown.ReplaceVertexElements(element, 1) == State::Success);
	SetNoSystemValues(unknown);
	State::GeometryInputs inputs = {};
	assert(unknown.BuildGeometryInputs(inputs) == State::UnknownState);

	State perInstance;
	assert(perInstance.ApplyVertexBuffers(buffer, 1) == State::Success);
	assert(perInstance.ReplaceVertexElements(element, 1) == State::Success);
	assert(perInstance.SetInstancing(0, true, 1) == State::Success);
	SetNoSystemValues(perInstance);
	assert(perInstance.BuildGeometryInputs(inputs) == State::UnsupportedFeature);
}


static void
TestRejectsSystemValueTargetsOutsideOrOverlappingFetchElements()
{
	State outside;
	const Decoder::VertexElementRecord element[] = {MakeElement(0, 0, 216)};
	assert(outside.ReplaceVertexElements(element, 1) == State::Success);
	State::SystemValues system = {};
	system.vertexId.enabled = true;
	system.vertexId.element = 1;
	assert(outside.SetSystemValues(system) == State::Success);
	assert(outside.SetExtendedSystemValues({}) == State::Success);
	State::GeometryInputs inputs = {};
	assert(outside.BuildGeometryInputs(inputs) == State::InvalidState);

	State overlap;
	const Decoder::VertexBufferRecord buffer[] = {
		MakeBuffer(0, 0x200000, 64, 16)
	};
	assert(overlap.ApplyVertexBuffers(buffer, 1) == State::Success);
	assert(overlap.ReplaceVertexElements(element, 1) == State::Success);
	assert(overlap.SetInstancing(0, false, 1) == State::Success);
	system = {};
	system.vertexId.enabled = true;
	system.vertexId.element = 0;
	assert(overlap.SetSystemValues(system) == State::Success);
	assert(overlap.SetExtendedSystemValues({}) == State::Success);
	assert(overlap.BuildGeometryInputs(inputs) == State::InvalidState);
}


static void
TestFiltersSyntheticAndConstantElementsWithoutFakeBufferReads()
{
	State state;
	Decoder::VertexElementRecord synthetic = {};
	synthetic.valid = true;
	synthetic.sourceElementFormat = 0;
	for (size_t i = 0; i < 4; ++i)
		synthetic.componentControl[i] = 2; // STORE_0
	assert(state.ReplaceVertexElements(&synthetic, 1) == State::Success);
	assert(state.SetSystemValues({}) == State::Success);
	State::ExtendedSystemValues extended = {};
	extended.values[0].enabled = true;
	extended.values[0].element = 0;
	extended.values[0].component = 2;
	assert(state.SetExtendedSystemValues(extended) == State::Success);
	State::GeometryInputs inputs = {};
	assert(state.BuildGeometryInputs(inputs) == State::Success);
	assert(inputs.vertexBufferCount == 0);
	assert(inputs.vertexElementCount == 0);
	assert(inputs.urbInputBytes == 16);
}


static void
TestRejectsUnsupportedFormatsAndAppliesElementReplacement()
{
	State state;
	const Decoder::VertexBufferRecord buffers[] = {
		MakeBuffer(0, 0x200000, 128, 16),
		MakeBuffer(1, 0x300000, 128, 16)
	};
	assert(state.ApplyVertexBuffers(buffers, 2) == State::Success);
	const Decoder::VertexElementRecord oldElements[] = {
		MakeElement(0, 0, 216), MakeElement(1, 0, 216)
	};
	assert(state.ReplaceVertexElements(oldElements, 2) == State::Success);
	const Decoder::VertexElementRecord replacement[] = {
		MakeElement(1, 4, 511)
	};
	assert(state.ReplaceVertexElements(replacement, 1) == State::Success);
	assert(state.SetInstancing(0, false, 1) == State::Success);
	SetNoSystemValues(state);
	State::GeometryInputs inputs = {};
	assert(state.BuildGeometryInputs(inputs) == State::UnsupportedFormat);

	const Decoder::VertexElementRecord supported[] = {
		MakeElement(1, 4, 216)
	};
	assert(state.ReplaceVertexElements(supported, 1) == State::Success);
	assert(state.SetInstancing(0, false, 1) == State::Success);
	assert(state.BuildGeometryInputs(inputs) == State::Success);
	assert(inputs.vertexBufferCount == 1);
	assert(inputs.vertexBuffers[0].binding == 1);

	State partial;
	assert(partial.ApplyVertexBuffers(buffers, 2) == State::Success);
	const Decoder::VertexElementRecord mixed[] = {
		MakeElement(0, 0, 216), MakeElement(1, 0, 511)
	};
	assert(partial.ReplaceVertexElements(mixed, 2) == State::Success);
	assert(partial.SetInstancing(0, false, 1) == State::Success);
	assert(partial.SetInstancing(1, false, 1) == State::Success);
	SetNoSystemValues(partial);
	inputs = {};
	assert(partial.BuildGeometryInputs(inputs) == State::UnsupportedFormat);
	assert(inputs.vertexBufferCount == 0 && inputs.vertexElementCount == 0);
}


static void
TestRejectsDuplicateAndOutOfRangePartialBindingsAtomically()
{
	State state;
	const Decoder::VertexBufferRecord initial[] = {
		MakeBuffer(0, 0x200000, 64, 16)
	};
	assert(state.ApplyVertexBuffers(initial, 1) == State::Success);
	const Decoder::VertexBufferRecord invalid[] = {
		MakeBuffer(1, 0x300000, 64, 16),
		MakeBuffer(1, 0x400000, 64, 16)
	};
	assert(state.ApplyVertexBuffers(invalid, 2) == State::DuplicateBinding);
	const Decoder::VertexBufferRecord outOfRange[] = {
		MakeBuffer(33, 0x500000, 64, 16)
	};
	assert(state.ApplyVertexBuffers(outOfRange, 1) == State::BindingOutOfRange);
	const Decoder::VertexElementRecord element[] = {MakeElement(1, 0, 216)};
	assert(state.ReplaceVertexElements(element, 1) == State::Success);
	assert(state.SetInstancing(0, false, 1) == State::Success);
	SetNoSystemValues(state);
	State::GeometryInputs inputs = {};
	assert(state.BuildGeometryInputs(inputs) == State::MissingBinding);
}


static void
TestInvalidElementReplacementPreservesPriorState()
{
	State state;
	const Decoder::VertexBufferRecord buffer[] = {
		MakeBuffer(0, 0x200000, 64, 16)
	};
	const Decoder::VertexElementRecord original[] = {
		MakeElement(0, 4, 216)
	};
	assert(state.ApplyVertexBuffers(buffer, 1) == State::Success);
	assert(state.ReplaceVertexElements(original, 1) == State::Success);
	assert(state.SetInstancing(0, false, 1) == State::Success);
	SetNoSystemValues(state);

	State::GeometryInputs before = {};
	assert(state.BuildGeometryInputs(before) == State::Success);
	assert(before.vertexBufferCount == 1 && before.vertexElementCount == 1);
	assert(before.vertexElements[0].offset == 4);

	assert(state.ReplaceVertexElements(NULL, 1) == State::InvalidArgument);
	State::GeometryInputs after = {};
	assert(state.BuildGeometryInputs(after) == State::Success);
	assert(after.vertexBufferCount == before.vertexBufferCount);
	assert(after.vertexElementCount == before.vertexElementCount);
	assert(after.vertexBuffers[0].binding == before.vertexBuffers[0].binding);
	assert(after.vertexElements[0].offset == before.vertexElements[0].offset);
	assert(after.vertexElements[0].binding == before.vertexElements[0].binding);
	assert(after.vertexElements[0].byteSize == before.vertexElements[0].byteSize);
	assert(after.vertexElements[0].alignment == before.vertexElements[0].alignment);
	assert(after.vertexBuffers[0].gpuAddress == before.vertexBuffers[0].gpuAddress);
	assert(after.vertexBuffers[0].byteSize == before.vertexBuffers[0].byteSize);
	assert(after.vertexBuffers[0].stride == before.vertexBuffers[0].stride);

	Decoder::VertexElementRecord oversized[State::kMaxElements + 1] = {};
	assert(state.ReplaceVertexElements(oversized, State::kMaxElements + 1)
		== State::TooManyElements);
	after = {};
	assert(state.BuildGeometryInputs(after) == State::Success);
	assert(after.vertexBufferCount == before.vertexBufferCount);
	assert(after.vertexElementCount == before.vertexElementCount);
	assert(after.vertexBuffers[0].binding == before.vertexBuffers[0].binding);
	assert(after.vertexElements[0].offset == before.vertexElements[0].offset);
	assert(after.vertexElements[0].binding == before.vertexElements[0].binding);
	assert(after.vertexElements[0].byteSize == before.vertexElements[0].byteSize);
	assert(after.vertexElements[0].alignment == before.vertexElements[0].alignment);
	assert(after.vertexBuffers[0].gpuAddress == before.vertexBuffers[0].gpuAddress);
	assert(after.vertexBuffers[0].byteSize == before.vertexBuffers[0].byteSize);
	assert(after.vertexBuffers[0].stride == before.vertexBuffers[0].stride);
}


int
main()
{
	TestBuildsInterleavedFetchesFromMergedPartialBufferState();
	TestRejectsUnknownOrEnabledPerInstanceState();
	TestRejectsSystemValueTargetsOutsideOrOverlappingFetchElements();
	TestFiltersSyntheticAndConstantElementsWithoutFakeBufferReads();
	TestRejectsUnsupportedFormatsAndAppliesElementReplacement();
	TestRejectsDuplicateAndOutOfRangePartialBindingsAtomically();
	TestInvalidElementReplacementPreservesPriorState();
	return 0;
}
