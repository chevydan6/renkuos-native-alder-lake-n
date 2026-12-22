// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#include <IntelN100Gen12VertexFormat.h>

using FormatPolicy = IntelN100Gen12VertexFormat;


static void
AssertFormat(uint32_t rawFormat, uint32_t byteSize, uint32_t alignment)
{
	FormatPolicy::Info info = {};
	assert(FormatPolicy::Lookup(rawFormat, info));
	assert(info.byteSize == byteSize);
	assert(info.alignment == alignment);
}


static void
TestCodeZeroIsRgba32AndCommonByteAddressedFormatsHaveSourceSizes()
{
	AssertFormat(0, 16, 4);       // ISL_FORMAT_R32G32B32A32_FLOAT
	AssertFormat(320, 1, 1);      // ISL_FORMAT_R8_UNORM
	AssertFormat(403, 3, 1);      // ISL_FORMAT_R8G8B8_UNORM
	AssertFormat(199, 4, 1);      // ISL_FORMAT_R8G8B8A8_UNORM
	AssertFormat(270, 2, 2);      // ISL_FORMAT_R16_FLOAT
	AssertFormat(411, 6, 2);      // ISL_FORMAT_R16G16B16_FLOAT
	AssertFormat(128, 8, 2);      // ISL_FORMAT_R16G16B16A16_UNORM
	AssertFormat(216, 4, 4);      // ISL_FORMAT_R32_FLOAT
	AssertFormat(133, 8, 4);      // ISL_FORMAT_R32G32_FLOAT
	AssertFormat(64, 12, 4);      // ISL_FORMAT_R32G32B32_FLOAT
}


static void
TestPackedAnd64BitFormatsUseConservativeRequiredAlignment()
{
	AssertFormat(194, 4, 4);      // ISL_FORMAT_R10G10B10A2_UNORM
	AssertFormat(211, 4, 4);      // ISL_FORMAT_R11G11B10_FLOAT
	AssertFormat(141, 8, 8);      // ISL_FORMAT_R64_FLOAT
	AssertFormat(5, 16, 8);       // ISL_FORMAT_R64G64_FLOAT
	AssertFormat(445, 24, 8);     // ISL_FORMAT_R64G64B64_PASSTHRU
	AssertFormat(407, 32, 8);     // ISL_FORMAT_R64G64B64A64_FLOAT
}


static void
TestRejectsUnknownSparseAndUnsupportedFormats()
{
	const uint32_t unsupported[] = {
		63,       // Undefined gap in the sparse hardware enumeration.
		385,      // ISL_FORMAT_R1_UNORM: one bit is not byte-addressable.
		390,      // ISL_FORMAT_BC1_UNORM: compressed 4x4 block.
		200,      // ISL_FORMAT_R8G8B8A8_UNORM_SRGB is not GFX12 VB-supported.
		213,      // ISL_FORMAT_R10G10B10_FLOAT_A2_UNORM is not GFX12 VB-supported.
		408,      // ISL_FORMAT_R64G64B64_FLOAT: CSV reports 196 bits per block.
		511,      // In-range nine-bit value with no whitelist entry.
		512,
		UINT32_MAX
	};

	for (size_t i = 0; i < sizeof(unsupported) / sizeof(unsupported[0]); ++i) {
		FormatPolicy::Info info = {99, 99};
		assert(!FormatPolicy::Lookup(unsupported[i], info));
		assert(info.byteSize == 0 && info.alignment == 0);
	}
}


int
main()
{
	TestCodeZeroIsRgba32AndCommonByteAddressedFormatsHaveSourceSizes();
	TestPackedAnd64BitFormatsUseConservativeRequiredAlignment();
	TestRejectsUnknownSparseAndUnsupportedFormats();
	return 0;
}
