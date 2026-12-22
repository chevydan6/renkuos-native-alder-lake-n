// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include <IntelN100Gen12RawBufferReadResolver.h>

using Resolver = IntelN100Gen12RawBufferReadResolver;
using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;

static const uint64_t kSurfaceBase = UINT64_C(0x100000000);
static const uint64_t kPayloadBase = UINT64_C(0x200000000);
static const uint32_t kBtpOffsets[] = {0x40, 0x80, 0xa0};

struct Mapping {
	uint64_t base;
	uint64_t handle;
	size_t size;
	uint8_t* bytes;
};

struct CopyContext {
	Mapping surface;
	Mapping descriptor;
	Mapping payload;
	size_t calls;
	size_t failCall;
	int invalidOwnerCall;
	bool surfaceTruncated;
	bool separateDescriptor;
	bool payloadTruncated;
};

static void
WriteDword(uint8_t* bytes, size_t offset, uint32_t value)
{
	bytes[offset] = (uint8_t)value;
	bytes[offset + 1] = (uint8_t)(value >> 8);
	bytes[offset + 2] = (uint8_t)(value >> 16);
	bytes[offset + 3] = (uint8_t)(value >> 24);
}

static uint32_t
ReadDword(const uint8_t* bytes, size_t offset)
{
	return (uint32_t)bytes[offset]
		| ((uint32_t)bytes[offset + 1] << 8)
		| ((uint32_t)bytes[offset + 2] << 16)
		| ((uint32_t)bytes[offset + 3] << 24);
}

static void
EncodeRawDescriptor(uint8_t* bytes, uint64_t payloadAddress)
{
	memset(bytes, 0, 64);
	WriteDword(bytes, 0, UINT32_C(0x87fd4000));
	WriteDword(bytes, 4, UINT32_C(0x60000000));
	WriteDword(bytes, 8, UINT32_C(0x0000002f));
	WriteDword(bytes, 32, (uint32_t)payloadAddress);
	WriteDword(bytes, 36, (uint32_t)(payloadAddress >> 32));
	WriteDword(bytes, 44, UINT32_C(0x30));
}

static void
Initialize(CopyContext& context, uint8_t* surfaceBytes, size_t surfaceSize,
	uint8_t* payloadBytes, size_t payloadSize, uint64_t payloadAddress)
{
	context = {};
	context.surface = {kSurfaceBase, 101, surfaceSize, surfaceBytes};
	context.payload = {payloadAddress, 202, payloadSize, payloadBytes};
	for (size_t i = 0; i < 3; ++i) {
		const uint32_t descriptorOffset = UINT32_C(0x400) + (uint32_t)i * 64;
		WriteDword(surfaceBytes, kBtpOffsets[i] + 12, descriptorOffset);
		EncodeRawDescriptor(surfaceBytes + descriptorOffset, payloadAddress + i * 0x1000);
	}
	for (size_t i = 0; i < payloadSize; ++i)
		payloadBytes[i] = (uint8_t)(0x31 + i * 7);
}

static bool
CopyMappedRange(void* opaque, uint64_t address, size_t bytes, void* destination,
	Resolver::OwnerRange& owner)
{
	auto& context = *(CopyContext*)opaque;
	++context.calls;
	if (context.failCall == context.calls)
		return false;
	auto copyFrom = [&](const Mapping& mapping, bool truncate) {
		if (address < mapping.base)
			return false;
		const uint64_t offset = address - mapping.base;
		const size_t available = truncate && mapping.size != 0
			? mapping.size - 1 : mapping.size;
		if (offset > available || bytes > available - (size_t)offset)
			return false;
		memcpy(destination, mapping.bytes + offset, bytes);
		owner = {mapping.handle, true, mapping.base, mapping.size,
			address, bytes, offset};
		if (context.invalidOwnerCall == (int)context.calls) {
			owner.clientOwned = false;
			owner.handle = 0;
		}
		return true;
	};
	if (copyFrom(context.surface, context.surfaceTruncated)
		|| (context.separateDescriptor
			&& copyFrom(context.descriptor, false))
		|| copyFrom(context.payload, context.payloadTruncated))
		return true;
	return false;
}

static Resolver::StageInput
MakeInput(size_t operationIndex, const ShaderPolicy::Analysis& shader)
{
	return {&shader, (uint8_t)operationIndex, 42, 77, true, true,
		kSurfaceBase, true, kBtpOffsets[operationIndex - 2], true, 4, 32};
}

static void
AssertCleared(const uint8_t* staging, const Resolver::Output& output)
{
	assert(output.operationIndex == 0 && output.rootLease == 0 && output.ticket == 0);
	assert(output.bindingEntryAddress == 0 && output.descriptorAddress == 0
		&& output.payloadAddress == 0 && output.stagedBytes == 0);
	for (size_t i = 0; i < Resolver::kStagingBytes; ++i)
		assert(staging[i] == 0);
}

static void
TestThreeOperationViewsCopyExactBytesAndCarryOwnership()
{
	uint8_t surface[4096] = {};
	uint8_t payload[0x3000] = {};
	CopyContext context = {};
	Initialize(context, surface, sizeof(surface), payload, sizeof(payload), kPayloadBase);
	ShaderPolicy::Analysis shader = {};
	shader.stage = ShaderPolicy::kVertexStage;
	shader.vertexRawReadSendCount = 3;
	shader.vertexRawReadBtiMask = UINT16_C(1) << 3;
	for (size_t i = 0; i < 3; ++i) {
		const size_t operation = i + 2;
		Resolver::StageInput input = MakeInput(operation, shader);
		Resolver::Output output = {};
		uint8_t staging[Resolver::kStagingBytes];
		memset(staging, 0xa5, sizeof(staging));
		assert(Resolver::Resolve(input, CopyMappedRange, &context, staging,
			sizeof(staging), output) == Resolver::kSuccess);
		assert(output.operationIndex == operation && output.rootLease == 42
			&& output.ticket == 77);
		assert(output.bindingEntryAddress == kSurfaceBase + kBtpOffsets[i] + 12);
		assert(output.descriptorAddress == kSurfaceBase + 0x400 + i * 64);
		assert(output.payloadAddress == kPayloadBase + i * 0x1000);
		assert(output.bindingEntryOwner.handle == 101
			&& output.descriptorOwner.handle == 101
			&& output.payloadOwner.handle == 202);
		assert(output.bindingEntryOwner.clientOwned && output.descriptorOwner.clientOwned
			&& output.payloadOwner.clientOwned);
		assert(output.bindingEntryOffset == 0 && output.descriptorOffset == 4
			&& output.payloadOffset == 68 && output.stagedBytes == sizeof(staging));
		assert(context.calls == 3);
		assert(ReadDword(staging, 0) == 0x400 + i * 64);
		uint8_t frozen[Resolver::kStagingBytes];
		memcpy(frozen, staging, sizeof(frozen));
		memset(surface, 0x5a, sizeof(surface));
		memset(payload, 0xc3, sizeof(payload));
		assert(memcmp(staging, frozen, sizeof(frozen)) == 0);
		Initialize(context, surface, sizeof(surface), payload, sizeof(payload), kPayloadBase);
	}
}

static void
TestDescriptorMayUseASeparateClientAllocation()
{
	uint8_t surface[4096] = {};
	uint8_t descriptors[4096] = {};
	uint8_t payload[0x3000] = {};
	CopyContext context = {};
	Initialize(context, surface, sizeof(surface), payload, sizeof(payload),
		kPayloadBase);
	for (size_t i = 0; i < 3; ++i)
		memcpy(descriptors + i * 64, surface + 0x400 + i * 64, 64);
	context.surface.size = 0x100;
	context.descriptor = {kSurfaceBase + 0x400, 303, sizeof(descriptors), descriptors};
	context.separateDescriptor = true;
	ShaderPolicy::Analysis shader = {};
	shader.stage = ShaderPolicy::kVertexStage;
	shader.vertexRawReadSendCount = 3;
	shader.vertexRawReadBtiMask = UINT16_C(1) << 3;
	Resolver::StageInput input = MakeInput(2, shader);
	Resolver::Output output = {};
	uint8_t staging[Resolver::kStagingBytes] = {};
	assert(Resolver::Resolve(input, CopyMappedRange, &context, staging,
		sizeof(staging), output) == Resolver::kSuccess);
	assert(output.bindingEntryOwner.handle == 101);
	assert(output.descriptorOwner.handle == 303);
	assert(output.payloadOwner.handle == 202);
	assert(output.bindingEntryOwner.allocationBase == kSurfaceBase);
	assert(output.descriptorOwner.allocationBase == kSurfaceBase + 0x400);
	assert(output.payloadOwner.allocationBase == kPayloadBase);
}

static void
TestRejectsBadIdentityStageAndDescriptorWithoutLeakingPartialProof()
{
	uint8_t surface[4096] = {};
	uint8_t payload[0x3000] = {};
	CopyContext context = {};
	Initialize(context, surface, sizeof(surface), payload, sizeof(payload), kPayloadBase);
	ShaderPolicy::Analysis shader = {};
	shader.stage = ShaderPolicy::kVertexStage;
	shader.vertexRawReadSendCount = 3;
	shader.vertexRawReadBtiMask = UINT16_C(1) << 3;
	uint8_t staging[Resolver::kStagingBytes];
	Resolver::Output output = {};
	auto expectFail = [&](Resolver::StageInput input, Resolver::Result expected) {
		memset(staging, 0xa5, sizeof(staging));
		output.rootLease = 999;
		assert(Resolver::Resolve(input, CopyMappedRange, &context, staging,
			sizeof(staging), output) == expected);
		AssertCleared(staging, output);
	};
	Resolver::StageInput input = MakeInput(2, shader);
	input.rootLease = 0;
	expectFail(input, Resolver::kInvalidLeaseOrTicket);
	input = MakeInput(2, shader);
	input.ticket = 0;
	expectFail(input, Resolver::kInvalidLeaseOrTicket);
	input = MakeInput(2, shader);
	input.operationIndex = 5;
	expectFail(input, Resolver::kInvalidShader);
	input = MakeInput(2, shader);
	input.bindingTablePointerKnown = false;
	expectFail(input, Resolver::kIncompleteStageState);
	input = MakeInput(2, shader);
	input.btpAlignmentBytes = 64;
	expectFail(input, Resolver::kInvalidAddress);

	input = MakeInput(2, shader);
	WriteDword(surface, kBtpOffsets[0] + 12, 0x401);
	expectFail(input, Resolver::kInvalidTableEntry);
	WriteDword(surface, kBtpOffsets[0] + 12, 0x400);
	WriteDword(surface, 0x400, UINT32_C(0x87fd4001));
	expectFail(input, Resolver::kInvalidDescriptor);

	EncodeRawDescriptor(surface + 0x400, (UINT64_C(1) << 48) - 32);
	assert(Resolver::Resolve(input, CopyMappedRange, &context, staging,
		sizeof(staging), output) == Resolver::kInvalidDescriptor);
	AssertCleared(staging, output);
}

static void
TestRejectsBadOwnerBoundsCopyFailuresTruncationAndAliases()
{
	uint8_t surface[4096] = {};
	uint8_t payload[0x3000] = {};
	ShaderPolicy::Analysis shader = {};
	shader.stage = ShaderPolicy::kVertexStage;
	shader.vertexRawReadSendCount = 3;
	shader.vertexRawReadBtiMask = UINT16_C(1) << 3;
	const Resolver::StageInput input = MakeInput(3, shader);
	uint8_t staging[Resolver::kStagingBytes];
	Resolver::Output output = {};
	for (size_t failure = 1; failure <= 3; ++failure) {
		CopyContext context = {};
		Initialize(context, surface, sizeof(surface), payload, sizeof(payload), kPayloadBase);
		context.failCall = failure;
		memset(staging, 0xa5, sizeof(staging));
		assert(Resolver::Resolve(input, CopyMappedRange, &context, staging,
			sizeof(staging), output) == Resolver::kCopyFailed);
		AssertCleared(staging, output);
	}
	for (size_t invalid = 1; invalid <= 3; ++invalid) {
		CopyContext context = {};
		Initialize(context, surface, sizeof(surface), payload, sizeof(payload), kPayloadBase);
		context.invalidOwnerCall = invalid;
		assert(Resolver::Resolve(input, CopyMappedRange, &context, staging,
			sizeof(staging), output) == Resolver::kInvalidOwnerRange);
		AssertCleared(staging, output);
	}
	CopyContext truncatedSurface = {};
	Initialize(truncatedSurface, surface, 0x430, payload, sizeof(payload), kPayloadBase);
	assert(Resolver::Resolve(input, CopyMappedRange, &truncatedSurface, staging,
		sizeof(staging), output) == Resolver::kCopyFailed);
	AssertCleared(staging, output);
	CopyContext truncatedPayload = {};
	Initialize(truncatedPayload, surface, sizeof(surface), payload, 47, kPayloadBase);
	assert(Resolver::Resolve(input, CopyMappedRange, &truncatedPayload, staging,
		sizeof(staging), output) == Resolver::kCopyFailed);
	AssertCleared(staging, output);

	CopyContext alias = {};
	Initialize(alias, surface, sizeof(surface), payload, sizeof(payload), kPayloadBase);
	const uint64_t overlappingPayload = kSurfaceBase + 0x440;
	EncodeRawDescriptor(surface + 0x440, overlappingPayload);
	WriteDword(surface, kBtpOffsets[1] + 12, 0x440);
	assert(Resolver::Resolve(input, CopyMappedRange, &alias, staging,
		sizeof(staging), output) == Resolver::kAliasedRanges);
	AssertCleared(staging, output);
}

static void
TestRejectsInsufficientStagingAndInvalidCopyCallback()
{
	uint8_t staging[Resolver::kStagingBytes] = {};
	ShaderPolicy::Analysis shader = {};
	shader.stage = ShaderPolicy::kVertexStage;
	Resolver::StageInput input = MakeInput(2, shader);
	Resolver::Output output = {};
	assert(Resolver::Resolve(input, NULL, NULL, staging, sizeof(staging), output)
		== Resolver::kInvalidArgument);
	assert(output.rootLease == 0 && output.ticket == 0);
	CopyContext context = {};
	assert(Resolver::Resolve(input, CopyMappedRange, &context, staging,
		sizeof(staging) - 1, output) == Resolver::kStagingTooSmall);
	assert(output.rootLease == 0 && output.ticket == 0);
}

int
main()
{
	TestThreeOperationViewsCopyExactBytesAndCarryOwnership();
	TestDescriptorMayUseASeparateClientAllocation();
	TestRejectsBadIdentityStageAndDescriptorWithoutLeakingPartialProof();
	TestRejectsBadOwnerBoundsCopyFailuresTruncationAndAliases();
	TestRejectsInsufficientStagingAndInvalidCopyCallback();
	return 0;
}
