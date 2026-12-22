// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_RAW_BUFFER_READ_RESOLVER_H
#define INTEL_N100_GEN12_RAW_BUFFER_READ_RESOLVER_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "IntelN100Gen12ShaderEffectPolicy.h"
#include "IntelN100Gen12SampledSurfaceState.h"
#include "IntelN100Gen12TypedReadPolicy.h"

// Resolves the one captured RM006 vertex RAW-buffer view shape. The caller
// supplies callbacks bound to one live owner lease and an immutable staging
// area. This class validates references and copies bytes; it never publishes
// work or authorizes a shader on its own.
class IntelN100Gen12RawBufferReadResolver {
public:
	static const size_t kBindingEntryBytes = sizeof(uint32_t);
	static const size_t kStagingBytes = kBindingEntryBytes
		+ IntelN100Gen12TypedReadPolicy::kSurfaceStateBytes + 48;
	static const uint64_t kGpuAddressLimitExclusive = UINT64_C(1) << 48;
	static const uint8_t kTransformBindingTableIndex = 3;

	enum Result {
		kSuccess,
		kInvalidArgument,
		kInvalidLeaseOrTicket,
		kInvalidShader,
		kIncompleteStageState,
		kInvalidAddress,
		kInvalidOwnerRange,
		kInvalidTableEntry,
		kInvalidDescriptor,
		kCopyFailed,
		kStagingTooSmall,
		kAliasedRanges
	};

	struct OwnerRange {
		uint64_t handle;
		bool clientOwned;
		uint64_t allocationBase;
		uint64_t allocationBytes;
		uint64_t requestedAddress;
		size_t requestedBytes;
		uint64_t offset;
	};

	struct StageInput {
		const IntelN100Gen12ShaderEffectPolicy::Analysis* shader;
		uint8_t operationIndex;
		// Kernel supplied from the request currently being preflighted. The
		// resolver copies these IDs into Output so the image builder can reject
		// records carried over from another ticket or root lease.
		uint64_t rootLease;
		uint64_t ticket;
		bool vertexStageActive;
		bool surfaceStateBaseKnown;
		uint64_t surfaceStateBase;
		bool bindingTablePointerKnown;
		uint32_t bindingTablePointerOffset;
		bool bindingTableEntryCountKnown;
		uint32_t bindingTableEntryCount;
		uint16_t btpAlignmentBytes;
	};

	struct Output {
		uint8_t operationIndex;
		uint64_t rootLease;
		uint64_t ticket;
		OwnerRange bindingEntryOwner;
		OwnerRange descriptorOwner;
		OwnerRange payloadOwner;
		uint64_t bindingEntryAddress;
		uint64_t descriptorAddress;
		uint64_t payloadAddress;
		size_t bindingEntryOffset;
		size_t descriptorOffset;
		size_t payloadOffset;
		size_t stagedBytes;
	};

	typedef bool (*CopyClientRange)(void*, uint64_t, size_t, void*, OwnerRange&);

	static Result Resolve(const StageInput& input, CopyClientRange copyRange,
		void* context, uint8_t* staging, size_t stagingCapacity, Output& output)
	{
		output = {};
		if (copyRange == NULL || staging == NULL)
			return kInvalidArgument;
		if (stagingCapacity < kStagingBytes)
			return kStagingTooSmall;
		memset(staging, 0, kStagingBytes);
		if (input.rootLease == 0 || input.ticket == 0)
			return Fail(kInvalidLeaseOrTicket, staging, output);
		if (input.shader == NULL || !input.vertexStageActive
			|| input.operationIndex < 2 || input.operationIndex > 4
			|| input.shader->stage != IntelN100Gen12ShaderEffectPolicy::kVertexStage
			|| input.shader->vertexRawReadSendCount != 3
			|| input.shader->vertexRawReadBtiMask
				!= (UINT16_C(1) << kTransformBindingTableIndex))
			return Fail(kInvalidShader, staging, output);
		if (!input.surfaceStateBaseKnown || !input.bindingTablePointerKnown
			|| !input.bindingTableEntryCountKnown
			|| input.bindingTableEntryCount <= kTransformBindingTableIndex)
			return Fail(kIncompleteStageState, staging, output);
		const uint64_t maxBindingPointer = UINT64_C(0x7ff)
			* input.btpAlignmentBytes;
		if (input.surfaceStateBase >= kGpuAddressLimitExclusive
			|| input.surfaceStateBase
				% IntelN100Gen12SampledSurfaceState::kBaseAddressAlignment != 0
			|| input.bindingTableEntryCount > UINT8_MAX
			|| (input.btpAlignmentBytes != 32 && input.btpAlignmentBytes != 256)
			|| input.bindingTablePointerOffset > maxBindingPointer
			|| input.bindingTablePointerOffset % input.btpAlignmentBytes != 0)
			return Fail(kInvalidAddress, staging, output);

		uint64_t entryOffset;
		uint64_t entryAddress;
		if (!CheckedAdd(input.bindingTablePointerOffset,
				size_t(kTransformBindingTableIndex) * sizeof(uint32_t), entryOffset)
			|| !CheckedAdd(input.surfaceStateBase, entryOffset, entryAddress)
			|| !IsGpuRange(entryAddress, kBindingEntryBytes))
			return Fail(kInvalidAddress, staging, output);
		OwnerRange entryOwner = {};
		const Result entryResult = CopyAndValidate(copyRange, context, entryAddress,
			kBindingEntryBytes, staging, entryOwner);
		if (entryResult != kSuccess)
			return Fail(entryResult, staging, output);
		const uint32_t entry = ReadDword(staging);
		if (entry == 0 || (entry & UINT32_C(0x3f)) != 0)
			return Fail(kInvalidTableEntry, staging, output);

		uint64_t descriptorAddress;
		if (!CheckedAdd(input.surfaceStateBase, entry & UINT32_C(0xffffffc0),
				descriptorAddress)
			|| !IsGpuRange(descriptorAddress,
				IntelN100Gen12TypedReadPolicy::kSurfaceStateBytes))
			return Fail(kInvalidAddress, staging, output);
		OwnerRange descriptorOwner = {};
		const Result descriptorResult = CopyAndValidate(copyRange, context, descriptorAddress,
				IntelN100Gen12TypedReadPolicy::kSurfaceStateBytes,
				staging + kBindingEntryBytes, descriptorOwner);
		if (descriptorResult != kSuccess)
			return Fail(descriptorResult, staging, output);

		IntelN100Gen12TypedReadPolicy::SurfaceRead read = {};
		if (!IntelN100Gen12TypedReadPolicy::DecodeRm006RawTransformView(
				staging + kBindingEntryBytes,
				IntelN100Gen12TypedReadPolicy::kSurfaceStateBytes, read)
			|| read.requiredBytes != 48)
			return Fail(kInvalidDescriptor, staging, output);
		OwnerRange payloadOwner = {};
		const Result payloadResult = CopyAndValidate(copyRange, context, read.baseAddress,
				read.requiredBytes,
				staging + kBindingEntryBytes
					+ IntelN100Gen12TypedReadPolicy::kSurfaceStateBytes,
				payloadOwner);
		if (payloadResult != kSuccess)
			return Fail(payloadResult, staging, output);

		if (RangesOverlap(entryAddress, kBindingEntryBytes, descriptorAddress,
				IntelN100Gen12TypedReadPolicy::kSurfaceStateBytes)
			|| RangesOverlap(entryAddress, kBindingEntryBytes, read.baseAddress,
				read.requiredBytes)
			|| RangesOverlap(descriptorAddress,
				IntelN100Gen12TypedReadPolicy::kSurfaceStateBytes,
				read.baseAddress, read.requiredBytes))
			return Fail(kAliasedRanges, staging, output);

		output.bindingEntryOwner = entryOwner;
		output.operationIndex = input.operationIndex;
		output.rootLease = input.rootLease;
		output.ticket = input.ticket;
		output.descriptorOwner = descriptorOwner;
		output.payloadOwner = payloadOwner;
		output.bindingEntryAddress = entryAddress;
		output.descriptorAddress = descriptorAddress;
		output.payloadAddress = read.baseAddress;
		output.bindingEntryOffset = 0;
		output.descriptorOffset = kBindingEntryBytes;
		output.payloadOffset = kBindingEntryBytes
			+ IntelN100Gen12TypedReadPolicy::kSurfaceStateBytes;
		output.stagedBytes = kStagingBytes;
		return kSuccess;
	}

private:
	static bool IsGpuRange(uint64_t address, size_t bytes)
	{
		return bytes != 0 && address < kGpuAddressLimitExclusive
			&& (uint64_t)bytes <= kGpuAddressLimitExclusive - address;
	}

	static bool CheckedAdd(uint64_t left, uint64_t right, uint64_t& result)
	{
		if (right > UINT64_MAX - left)
			return false;
		result = left + right;
		return true;
	}

	static bool ValidOwnerRange(const OwnerRange& owner, uint64_t address,
		size_t bytes)
	{
		return owner.handle != 0 && owner.clientOwned
			&& owner.allocationBase < kGpuAddressLimitExclusive
			&& owner.allocationBytes != 0
			&& owner.allocationBytes <= kGpuAddressLimitExclusive - owner.allocationBase
			&& owner.requestedAddress == address
			&& owner.requestedBytes == bytes
			&& owner.offset == address - owner.allocationBase
			&& address >= owner.allocationBase
			&& owner.offset <= owner.allocationBytes
			&& bytes <= owner.allocationBytes - owner.offset;
	}

	static Result CopyAndValidate(CopyClientRange copyRange, void* context,
		uint64_t address, size_t bytes, void* destination, OwnerRange& owner)
	{
		owner = {};
		if (!IsGpuRange(address, bytes))
			return kInvalidAddress;
		if (!copyRange(context, address, bytes, destination, owner))
			return kCopyFailed;
		return ValidOwnerRange(owner, address, bytes)
			? kSuccess : kInvalidOwnerRange;
	}

	static uint32_t ReadDword(const uint8_t* bytes)
	{
		return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8)
			| ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
	}

	static bool RangesOverlap(uint64_t left, size_t leftBytes,
		uint64_t right, size_t rightBytes)
	{
		return left < right + rightBytes && right < left + leftBytes;
	}

	static Result Fail(Result result, uint8_t* staging, Output& output)
	{
		memset(staging, 0, kStagingBytes);
		output = {};
		return result;
	}
};

#endif // INTEL_N100_GEN12_RAW_BUFFER_READ_RESOLVER_H
