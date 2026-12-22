// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#include <IntelN100Gen12LinearCopyLayout.h>
#include <IntelN100Gen12TypedReadPolicy.h>

using Policy = IntelN100Gen12TypedReadPolicy;

static void WriteDword(uint8_t* bytes, size_t index, uint32_t value)
{
	bytes[index * 4] = value & 0xff;
	bytes[index * 4 + 1] = (value >> 8) & 0xff;
	bytes[index * 4 + 2] = (value >> 16) & 0xff;
	bytes[index * 4 + 3] = (value >> 24) & 0xff;
}

static void MakeSurface(uint8_t bytes[64], Policy::SurfaceKind kind,
	uint32_t width, uint32_t height, uint32_t pitch, uint64_t rawBase)
{
	for (size_t i = 0; i < 16; ++i)
		WriteDword(bytes, i, 0);
	WriteDword(bytes, 0, kind == Policy::kIclYsRgba8
		? UINT32_C(0x231d7000)
		: kind == Policy::kLinearR16G16B16A16Uint
			? UINT32_C(0x220d4000) : UINT32_C(0x20094000));
	WriteDword(bytes, 1, kind == Policy::kIclYsRgba8
		? UINT32_C(0xe0000000) | (height / 4)
		: kind == Policy::kLinearR32G32B32A32Uint
			? UINT32_C(0xe0000000) | ((height + 3) / 4)
			: UINT32_C(0xe0000001));
	WriteDword(bytes, 2, ((height - 1) << 16) | (width - 1));
	WriteDword(bytes, 3, pitch - 1);
	WriteDword(bytes, 5, kind == Policy::kIclYsRgba8
		? UINT32_C(0x00080100) : UINT32_C(0x00000100));
	WriteDword(bytes, 7, UINT32_C(0x09770000));
	WriteDword(bytes, 8, (uint32_t)rawBase);
	WriteDword(bytes, 9, (uint32_t)(rawBase >> 32));
}

static void TestCapturedLinearR32UploadSourceExactBounds()
{
	uint8_t bytes[64];
	MakeSurface(bytes, Policy::kLinearR32G32B32A32Uint, 64, 256, 1024,
		UINT64_C(0xffffeffefffb0000));
	Policy::SurfaceRead read = {};
	assert(Policy::ValidateSurface(bytes, sizeof(bytes),
		Policy::kLinearR32G32B32A32Uint, UINT64_C(0xeffefffb0000), 262144,
		read));
	assert(read.baseAddress == UINT64_C(0xeffefffb0000));
	assert(read.requiredBytes == 262144);
	WriteDword(bytes, 0, UINT32_C(0x30094000)); // SurfaceArray enabled
	assert(!Policy::ValidateSurface(bytes, sizeof(bytes),
		Policy::kLinearR32G32B32A32Uint, UINT64_C(0xeffefffb0000), 262144,
		read));
	MakeSurface(bytes, Policy::kLinearR32G32B32A32Uint, 64, 256, 1024,
		UINT64_C(0xffffeffefffb0000));
	WriteDword(bytes, 2, UINT32_C(0x00ff403f)); // dword-2 reserved bit 14
	assert(!Policy::ValidateSurface(bytes, sizeof(bytes),
		Policy::kLinearR32G32B32A32Uint, UINT64_C(0xeffefffb0000), 262144,
		read));
	MakeSurface(bytes, Policy::kLinearR32G32B32A32Uint, 64, 256, 1024,
		UINT64_C(0xffffeffefffb0000));
	assert(!Policy::ValidateSurface(bytes, sizeof(bytes),
		Policy::kLinearR32G32B32A32Uint, UINT64_C(0xeffefffb0000), 262143,
		read));
}

static void TestCapturedIclYsRgba8ReadbackSource()
{
	uint8_t bytes[64];
	MakeSurface(bytes, Policy::kIclYsRgba8, 256, 256, 1024,
		UINT64_C(0xffffeffefffb0000));
	Policy::SurfaceRead read = {};
	assert(Policy::ValidateSurface(bytes, sizeof(bytes), Policy::kIclYsRgba8,
		UINT64_C(0xeffefffb0000), 262144, read));
	assert(read.baseAddress == UINT64_C(0xeffefffb0000));
	assert(read.requiredBytes == 262144);
	assert(!Policy::ValidateSurface(bytes, sizeof(bytes), Policy::kIclYsRgba8,
		UINT64_C(0xeffefffb0000), 262143, read));

	MakeSurface(bytes, Policy::kIclYsRgba8, 64, 128, 512,
		UINT64_C(0xffffeffefffc0000));
	assert(!Policy::ValidateSurface(bytes, sizeof(bytes), Policy::kIclYsRgba8,
		UINT64_C(0xeffefffc0000), 65536, read));
	MakeSurface(bytes, Policy::kIclYsRgba8, 128, 64, 512,
		UINT64_C(0xffffeffefffc0000));
	assert(!Policy::ValidateSurface(bytes, sizeof(bytes), Policy::kIclYsRgba8,
		UINT64_C(0xeffefffc0000), 65536, read));

	MakeSurface(bytes, Policy::kIclYsRgba8, 256, 128, 1024,
		UINT64_C(0xffffeffefffc0000));
	assert(Policy::ValidateSurface(bytes, sizeof(bytes), Policy::kIclYsRgba8,
		UINT64_C(0xeffefffc0000), 131072, read));
	assert(read.requiredBytes == 131072);
	assert(!Policy::ValidateSurface(bytes, sizeof(bytes), Policy::kIclYsRgba8,
		UINT64_C(0xeffefffc0000), 131071, read));

	MakeSurface(bytes, Policy::kIclYsRgba8, 128, 128, 768,
		UINT64_C(0xffffeffefffc0000));
	assert(!Policy::ValidateSurface(bytes, sizeof(bytes), Policy::kIclYsRgba8,
		UINT64_C(0xeffefffc0000), 65536, read));
	MakeSurface(bytes, Policy::kIclYsRgba8, 128, 128, 512,
		UINT64_C(0xffffeffefffc1000));
	assert(!Policy::ValidateSurface(bytes, sizeof(bytes), Policy::kIclYsRgba8,
		UINT64_C(0xeffefffc1000), 65536, read));
	MakeSurface(bytes, Policy::kIclYsRgba8, 128, 128, 512,
		UINT64_C(0xffffeffefffc0000));
	WriteDword(bytes, 2, UINT32_C(0x0000407f)); // reserved dword-2 bit 14
	assert(!Policy::ValidateSurface(bytes, sizeof(bytes), Policy::kIclYsRgba8,
		UINT64_C(0xeffefffc0000), 65536, read));
}

static void TestCapturedLinearR16UploadStagingSource()
{
	uint8_t bytes[64];
	MakeSurface(bytes, Policy::kLinearR16G16B16A16Uint, 1, 2, 8,
		UINT64_C(0xffffeffeffff8000));
	Policy::SurfaceRead read = {};
	assert(Policy::ValidateSurface(bytes, sizeof(bytes),
		Policy::kLinearR16G16B16A16Uint, UINT64_C(0xeffeffff8000), 4096,
		read));
	assert(read.baseAddress == UINT64_C(0xeffeffff8000));
	assert(read.requiredBytes == 4096);
	WriteDword(bytes, 2, UINT32_C(0x00010001)); // width two needs 16 bytes
	assert(!Policy::ValidateSurface(bytes, sizeof(bytes),
		Policy::kLinearR16G16B16A16Uint, UINT64_C(0xeffeffff8000), 4096,
		read));
}

static void TestCapturedUnnormalizedMipNoneSampler()
{
	uint8_t bytes[16] = {};
	WriteDword(bytes, 0, UINT32_C(0x00024000));
	WriteDword(bytes, 3, UINT32_C(0x0007e492));
	uint32_t borderOffset = UINT32_MAX;
	assert(Policy::ValidateLoadLzSampler(bytes, sizeof(bytes), 16,
		borderOffset));
	assert(borderOffset == 0);
	assert(!Policy::ValidateLoadLzSampler(bytes, sizeof(bytes), 15,
		borderOffset));
	WriteDword(bytes, 2, 64); // aligned border pointer after owner relocation
	assert(Policy::ValidateLoadLzSampler(bytes, sizeof(bytes), 80,
		borderOffset));
	assert(borderOffset == 64);
	assert(!Policy::ValidateLoadLzSampler(bytes, sizeof(bytes), 79,
		borderOffset));
	WriteDword(bytes, 0, UINT32_C(0x00124000)); // mip filter enabled
	assert(!Policy::ValidateLoadLzSampler(bytes, sizeof(bytes), 4096,
		borderOffset));
}

static void TestCapturedRm006RawTransformViews()
{
	static const uint64_t addresses[] = {
		UINT64_C(0x7400c04c0), UINT64_C(0x7400c0500),
		UINT64_C(0x7400c0540)
	};
	for (size_t i = 0; i < sizeof(addresses) / sizeof(addresses[0]); ++i) {
		uint8_t bytes[64] = {};
		WriteDword(bytes, 0, UINT32_C(0x87fd4000));
		WriteDword(bytes, 1, UINT32_C(0x60000000));
		WriteDword(bytes, 2, UINT32_C(0x0000002f));
		WriteDword(bytes, 8, (uint32_t)addresses[i]);
		WriteDword(bytes, 9, (uint32_t)(addresses[i] >> 32));
		WriteDword(bytes, 11, UINT32_C(0x30));
		Policy::SurfaceRead read = {};
		assert(Policy::DecodeRm006RawTransformView(bytes, sizeof(bytes), read));
		assert(read.baseAddress == addresses[i]);
		assert(read.requiredBytes == 48);
		assert(Policy::ValidateAllocation(read, UINT64_C(0x740000000),
			UINT64_C(0x4000000)));
		assert(!Policy::ValidateAllocation(read, addresses[i], 47));

		WriteDword(bytes, 2, UINT32_C(0x0000002e)); // 47 bytes, not 48.
		assert(!Policy::DecodeRm006RawTransformView(bytes, sizeof(bytes), read));
		WriteDword(bytes, 2, UINT32_C(0x0000002f));
		WriteDword(bytes, 0, UINT32_C(0x87fd4001)); // Unsupported descriptor control.
		assert(!Policy::DecodeRm006RawTransformView(bytes, sizeof(bytes), read));
	}
}

static void
TestShortLinearCopy()
{
	using Layout = IntelN100Gen12LinearCopyLayout;
	uint8_t src[64], dst[64];
	Policy::SurfaceRead read = {};
	MakeSurface(dst, Policy::kLinearR32G32B32A32Uint, 4, 1, 64, UINT64_C(0xffffeffeff600000));
	assert(Policy::DecodeSurface(dst, 64, Policy::kLinearR32G32B32A32Uint, read));
	assert(read.requiredBytes == 4096);
	assert(!Policy::DecodePackedLinearRgba32Uint(dst, 64, read));
	assert(Policy::DecodeShortLinearUint(dst, 64, Policy::kCopyDestination, read));
	assert(read.requiredBytes == 64 && read.baseAddress == UINT64_C(0xeffeff600000));
	assert(!Policy::DecodeShortLinearUint(dst, 63, Policy::kCopyDestination, read));
	for (size_t i = 0; i < 512; ++i) {
		if (i >= 256 && i < 320)
			continue;
		dst[i / 8] ^= 1 << (i % 8);
		assert(!Policy::DecodeShortLinearUint(dst, 64, Policy::kCopyDestination, read));
		dst[i / 8] ^= 1 << (i % 8);
	}
	WriteDword(dst, 9, 0xfffeeffe);
	assert(!Policy::DecodeShortLinearUint(dst, 64, Policy::kCopyDestination, read));
	MakeSurface(dst, Policy::kLinearR32G32B32A32Uint, 4, 1, 64, Policy::kGpuAddressLimit - 48);
	assert(!Policy::DecodeShortLinearUint(dst, 64, Policy::kCopyDestination, read));
	MakeSurface(dst, Policy::kLinearR32G32B32A32Uint, 4, 1, 64, Policy::kGpuAddressLimit - 64);
	assert(Policy::DecodeShortLinearUint(dst, 64, Policy::kCopyDestination, read));

	// Reconstructed two-varying identity inputs in separate, exact subranges.
	MakeSurface(src, Policy::kLinearR32G32B32A32Uint, 4, 1, 64, 0x100010);
	MakeSurface(dst, Policy::kLinearR32G32B32A32Uint, 4, 1, 64, 0x200030);
	Layout::Surface source = {src, 64, 1, 0x100000, 80};
	Layout::Surface destination = {dst, 64, 2, 0x200000, 112};
	uint8_t positions[36] = {}, constants[48] = {};
	WriteDword(positions, 0, 0x40800000);
	WriteDword(positions, 1, 0x3f800000);
	WriteDword(positions, 4, 0x3f800000);
	for (size_t i = 4; i < 8; ++i)
		WriteDword(constants, i, i % 2 == 0 ? 0x3f800000 : 0x3f000000);
	Layout::Footprints out = {};
	auto valid = [&]() {
		return Layout::ValidateShort(source, destination, positions, sizeof(positions),
			constants, sizeof(constants), out);
	};
	assert(valid() && out.source.requiredBytes == 64 && out.destination.requiredBytes == 64);
	assert(!Layout::Validate(source, destination, positions, sizeof(positions),
		constants, sizeof(constants), out));
	for (size_t i = 0; i < sizeof(positions) + sizeof(constants); ++i) {
		uint8_t& byte = i < sizeof(positions) ? positions[i] : constants[i - sizeof(positions)];
		byte ^= 1;
		assert(!valid() && out.source.requiredBytes == 0 && out.destination.requiredBytes == 0);
		byte ^= 1;
	}
	source.allocationBytes--;
	assert(!valid());
	source.allocationBytes++;
	destination.allocationBytes--;
	assert(!valid());
	destination.allocationBytes++;
	WriteDword(src, 8, 0x100004);
	assert(!valid());
	WriteDword(src, 8, 0x100010);
	destination.allocationId = 1;
	assert(!valid());
	destination.allocationId = 2;
	assert(valid());
	destination.allocationBase = 0x100000;
	WriteDword(dst, 8, 0x100030);
	assert(!valid());
}

int main()
{
	TestShortLinearCopy();
	TestCapturedIclYsRgba8ReadbackSource();
	TestCapturedLinearR16UploadStagingSource();
	TestCapturedLinearR32UploadSourceExactBounds();
	TestCapturedUnnormalizedMipNoneSampler();
	TestCapturedRm006RawTransformViews();
	return 0;
}
