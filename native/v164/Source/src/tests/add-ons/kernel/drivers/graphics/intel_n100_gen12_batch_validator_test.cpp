// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>

#include <IntelN100Gen12BatchValidator.h>

using Validator = IntelN100Gen12BatchValidator;

static const uint64_t kBatchAddress = UINT64_C(0x2000000);
static const size_t kCapacity = 4096;

static void
TestAcceptsOnlyAddressFreeTerminatedBatches()
{
	const uint32_t batch[] = {0x00001234, 0x05000000};
	assert(Validator::Validate(batch, sizeof(batch), kBatchAddress, kCapacity)
		== Validator::Success);

	const uint32_t onlyEnd[] = {0x05000000};
	assert(Validator::Validate(onlyEnd, sizeof(onlyEnd), kBatchAddress,
		kCapacity) == Validator::Success);
}


static void
TestRejectsMalformedRangesAndTerminators()
{
	const uint32_t batch[] = {0x00000000, 0x05000000};
	assert(Validator::Validate(NULL, sizeof(batch), kBatchAddress, kCapacity)
		== Validator::InvalidArgument);
	assert(Validator::Validate(batch, 0, kBatchAddress, kCapacity)
		== Validator::InvalidSize);
	assert(Validator::Validate(batch, sizeof(batch) - 1, kBatchAddress,
		kCapacity) == Validator::InvalidSize);
	assert(Validator::Validate(batch, sizeof(batch), kBatchAddress + 4,
		kCapacity) == Validator::InvalidAddress);
	assert(Validator::Validate(batch, sizeof(batch), kBatchAddress,
		sizeof(batch) - 1) == Validator::InvalidSize);

	const uint32_t noTerminator[] = {0x00000000};
	assert(Validator::Validate(noTerminator, sizeof(noTerminator),
		kBatchAddress, kCapacity) == Validator::MissingTerminator);
	const uint32_t endContext[] = {0x05000001};
	assert(Validator::Validate(endContext, sizeof(endContext), kBatchAddress,
		kCapacity) == Validator::UnsupportedPacket);
	const uint32_t noopRegisterWrite[] = {0x00400000, 0x05000000};
	assert(Validator::Validate(noopRegisterWrite, sizeof(noopRegisterWrite),
		kBatchAddress, kCapacity) == Validator::UnsupportedPacket);
	const uint32_t trailing[] = {0x05000000, 0x00000000};
	assert(Validator::Validate(trailing, sizeof(trailing), kBatchAddress,
		kCapacity) == Validator::TrailingPacket);
}


static void
TestRejectsCommandsOutsideTheSafeSubset()
{
	// MI_LOAD_REGISTER_IMM, one register/data pair. Register writes need a
	// Gen12 engine-specific allowlist and are not accepted by this parser.
	const uint32_t registerWrite[] = {0x11000001, 0x00002000, 0};
	assert(Validator::Validate(registerWrite, sizeof(registerWrite),
		kBatchAddress, kCapacity) == Validator::UnsupportedPacket);

	// MI_BATCH_BUFFER_START can transfer execution to an unchecked stream.
	const uint32_t chainedBatch[] = {0x18800001, 0, 0, 0x05000000};
	assert(Validator::Validate(chainedBatch, sizeof(chainedBatch),
		kBatchAddress, kCapacity) == Validator::UnsupportedPacket);
}


int
main()
{
	TestAcceptsOnlyAddressFreeTerminatedBatches();
	TestRejectsMalformedRangesAndTerminators();
	TestRejectsCommandsOutsideTheSafeSubset();
	return 0;
}
