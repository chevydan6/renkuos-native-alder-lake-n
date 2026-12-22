// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_TYPED_READ_POLICY_H
#define INTEL_N100_GEN12_TYPED_READ_POLICY_H

#include <stddef.h>
#include <stdint.h>

#include "IntelN100Gen12Y64KRgba8RenderTarget.h"

// Narrow descriptor policy for three captured GFX120 BLORP LD_LZ reads.
// It proves descriptor shape and the complete conservative source range; it
// does not authorize a shader or a submission by itself.
class IntelN100Gen12TypedReadPolicy {
public:
	enum SurfaceKind {
		kIclYsRgba8,
		kLinearR16G16B16A16Uint,
		kLinearR32G32B32A32Uint
	};

	static const size_t kSurfaceStateBytes = 64;
	static const size_t kSamplerStateBytes = 16;
	static const uint64_t kGpuAddressLimit = UINT64_C(1) << 48;
	static const uint32_t kMaxDimension = 16384;
	static const uint32_t kPageBytes = 4096;

	struct SurfaceRead {
		uint64_t baseAddress;
		size_t requiredBytes;
		uint32_t width;
		uint32_t height;
		uint32_t rowPitchBytes;
	};

	static bool IdentifySurface(const uint8_t* bytes, size_t size,
		SurfaceKind& kind)
	{
		if (bytes == NULL || size != kSurfaceStateBytes)
			return false;
		const uint32_t d0 = ReadDword(bytes, 0);
		const uint32_t d5 = ReadDword(bytes, 5);
		const uint32_t format = (d0 >> 18) & 0x3ff;
		const uint32_t tileMode = (d0 >> 12) & 3;
		if (format == 199 && tileMode == 3
			&& ((d5 >> 18) & 3) == 2)
			kind = kIclYsRgba8;
		else if (format == 131 && tileMode == 0)
			kind = kLinearR16G16B16A16Uint;
		else if (format == 2 && tileMode == 0)
			kind = kLinearR32G32B32A32Uint;
		else
			return false;
		return true;
	}

	enum ShortCopyRole { kCopySource, kCopyDestination };

	static const uint32_t kFullCopyRows = 4;
	static const size_t kFullCopyBytes = size_t(kMaxDimension) * 16 * kFullCopyRows;

	static bool ValidShortRange(uint64_t base, size_t bytes)
	{
		if (bytes == kFullCopyBytes)
			return base != 0 && base % kPageBytes == 0
				&& base <= kGpuAddressLimit - bytes;
		return (bytes == 24 || (bytes >= 16 && bytes <= kMaxDimension * 16
				&& bytes % 16 == 0))
			&& base != 0 && base % (bytes == 24 ? 8 : 16) == 0
			&& base <= kGpuAddressLimit - bytes;
	}

	// Views for the short BLORP program. Single-row views use isolated
	// padding. The four-row view is packed, with no bytes beyond the copy.
	static bool DecodeShortLinearUint(const uint8_t* bytes, size_t size,
		ShortCopyRole role, SurfaceRead& read)
	{
		if (bytes == NULL || size != kSurfaceStateBytes
			|| (role != kCopySource && role != kCopyDestination))
			return false;
		if ((ReadDword(bytes, 2) >> 16) != 0) {
			SurfaceRead packed = {};
			if (!DecodePackedLinearRgba32Uint(bytes, size, packed)
				|| packed.width != kMaxDimension || packed.height != kFullCopyRows
				|| packed.requiredBytes != kFullCopyBytes
				|| !ValidShortRange(packed.baseAddress, packed.requiredBytes))
				return false;
			read = packed;
			return true;
		}
		const bool rg = ReadDword(bytes, 0) == UINT32_C(0x221d4000);
		const uint32_t widthMinusOne = ReadDword(bytes, 2);
		if ((!rg && ReadDword(bytes, 0) != UINT32_C(0x20094000))
			|| ReadDword(bytes, 1) != UINT32_C(0xe0000001)
			|| (rg ? widthMinusOne != 2 : widthMinusOne >= kMaxDimension))
			return false;
		const uint32_t width = widthMinusOne + 1;
		const uint32_t pitch = width * (rg ? 8 : 16);
		const uint32_t channels = rg && role == kCopySource
			? UINT32_C(0x09410000) : UINT32_C(0x09770000);
		if (ReadDword(bytes, 3) != pitch - 1 || ReadDword(bytes, 4) != 0
			|| ReadDword(bytes, 5) != 0x100 || ReadDword(bytes, 6) != 0
			|| ReadDword(bytes, 7) != channels)
			return false;
		for (size_t i = 10; i < 16; ++i) {
			if (ReadDword(bytes, i) != 0)
				return false;
		}
		const uint64_t raw = ReadDword(bytes, 8) | ((uint64_t)ReadDword(bytes, 9) << 32);
		uint64_t base;
		if (!DecodeCanonicalAddress(raw, base) || !ValidShortRange(base, pitch))
			return false;
		read = {base, pitch, width, 1, pitch};
		return true;
	}

	static bool DecodeSurface(const uint8_t* bytes, size_t size,
		SurfaceKind kind, SurfaceRead& read)
	{
		return DecodeSurfaceImpl(bytes, size, kind, read, false);
	}

	// BLORP buffer-to-image reads use tightly packed rows inside a staging
	// allocation. Only the transfer preflight accepts this exact interval.
	static bool DecodeTransferUint4Source(const uint8_t* bytes, size_t size,
		SurfaceRead& read)
	{
		return DecodeSurfaceImpl(bytes, size, kLinearR32G32B32A32Uint, read, true);
	}

private:
	static bool DecodeSurfaceImpl(const uint8_t* bytes, size_t size,
		SurfaceKind kind, SurfaceRead& read, bool transferUpload)
	{
		if (bytes == NULL || size != kSurfaceStateBytes
			|| (kind != kIclYsRgba8
				&& kind != kLinearR16G16B16A16Uint
				&& kind != kLinearR32G32B32A32Uint))
			return false;
		if (kind == kIclYsRgba8) {
			IntelN100Gen12Y64KRgba8RenderTarget::Footprint footprint = {};
			if (!IntelN100Gen12Y64KRgba8RenderTarget::DecodeAndCompute(
					bytes, size, footprint)
				|| footprint.bytes > SIZE_MAX)
				return false;
			SurfaceRead result = {footprint.baseAddress,
				(size_t)footprint.bytes, footprint.width, footprint.height,
				footprint.rowPitchBytes};
			read = result;
			return true;
		}

		const uint32_t d0 = ReadDword(bytes, 0);
		const uint32_t d1 = ReadDword(bytes, 1);
		const uint32_t d2 = ReadDword(bytes, 2);
		const uint32_t d3 = ReadDword(bytes, 3);
		const uint32_t format = (d0 >> 18) & 0x3ff;
		const uint32_t tileMode = (d0 >> 12) & 3;
		const bool rgba16 = kind == kLinearR16G16B16A16Uint;
		const uint32_t expectedFormat = rgba16 ? 131 : 2;
		const uint32_t width = (d2 & 0x3fff) + 1;
		const uint32_t height = ((d2 >> 16) & 0x3fff) + 1;
		const uint32_t pitch = (d3 & 0x3ffff) + 1;
		const uint32_t bytesPerPixel = rgba16 ? 8 : 16;
		const uint32_t qPitch = d1 & 0x7fff;
		const uint64_t rawAddress = (uint64_t)ReadDword(bytes, 8)
			| ((uint64_t)ReadDword(bytes, 9) << 32);
		uint64_t baseAddress;
		uint64_t expectedQPitch;
		if (!AlignUp(height, 4, expectedQPitch))
			return false;
		expectedQPitch /= 4;
		if (format != expectedFormat || tileMode != 0
			|| (d1 & UINT32_C(0xffff8000)) != UINT32_C(0xe0000000)
			|| qPitch != expectedQPitch
			|| (d0 & UINT32_C(0x00000fff)) != 0
			|| (d0 & (UINT32_C(1) << 28)) != 0
			|| (d2 & UINT32_C(0xc000c000)) != 0
			|| ((d0 >> 14) & 3) != 1 || ((d0 >> 16) & 3) != 1
			|| (d0 >> 29) != 1 || (d3 & UINT32_C(0xfffc0000)) != 0
			|| ReadDword(bytes, 4) != 0
			|| ReadDword(bytes, 5) != UINT32_C(0x00000100)
			|| ReadDword(bytes, 6) != 0
			|| ReadDword(bytes, 7) != UINT32_C(0x09770000)
			|| ReadDword(bytes, 10) != 0 || ReadDword(bytes, 11) != 0
			|| ReadDword(bytes, 12) != 0 || ReadDword(bytes, 13) != 0
			|| ReadDword(bytes, 14) != 0 || ReadDword(bytes, 15) != 0
			|| width == 0 || width > kMaxDimension
			|| height == 0 || height > kMaxDimension
			|| pitch < width * bytesPerPixel || pitch % bytesPerPixel != 0
			|| !DecodeCanonicalAddress(rawAddress, baseAddress))
			return false;

		if (transferUpload) {
			uint64_t length;
			if (kind != kLinearR32G32B32A32Uint || pitch != width * bytesPerPixel
				|| baseAddress == 0 || (baseAddress & 3) != 0
				|| !CheckedMultiply(pitch, height, length) || length > SIZE_MAX
				|| length > kGpuAddressLimit - baseAddress)
				return false;
			read = {baseAddress, (size_t)length, width, height, pitch};
			return true;
		}
		if (baseAddress % kPageBytes != 0)
			return false;

		uint64_t paddedHeight;
		if (!AlignUp(height, 4, paddedHeight))
			return false;
		uint64_t byteCount;
		if (!CheckedMultiply(pitch, paddedHeight, byteCount)
			|| !AlignUp(byteCount, kPageBytes, byteCount)
			|| baseAddress > kGpuAddressLimit - byteCount
			|| byteCount > SIZE_MAX)
			return false;

		SurfaceRead result = {baseAddress, (size_t)byteCount, width, height, pitch};
		read = result;
		return true;
	}

public:
	static bool DecodePackedLinearRgba32Uint(const uint8_t* bytes, size_t size,
		SurfaceRead& read)
	{
		SurfaceRead decoded = {};
		if (!DecodeSurface(bytes, size, kLinearR32G32B32A32Uint, decoded)
			|| decoded.rowPitchBytes != uint64_t(decoded.width) * 16
			|| decoded.requiredBytes != uint64_t(decoded.rowPitchBytes) * decoded.height)
			return false;
		read = decoded;
		return true;
	}

	// The captured RM006 vertex shader uses this exact Gen12 RAW buffer view
	// shape for three 48-byte per-draw transforms. Keep it separate from the
	// texture-surface decoder: an accepted view still needs a lease-resolved
	// client allocation before it can be placed in an execution image.
	static bool DecodeRm006RawTransformView(const uint8_t* bytes, size_t size,
		SurfaceRead& read)
	{
		if (bytes == NULL || size != kSurfaceStateBytes)
			return false;
		const uint32_t d0 = ReadDword(bytes, 0);
		const uint32_t d1 = ReadDword(bytes, 1);
		const uint32_t d2 = ReadDword(bytes, 2);
		const uint32_t d3 = ReadDword(bytes, 3);
		const uint64_t rawAddress = (uint64_t)ReadDword(bytes, 8)
			| ((uint64_t)ReadDword(bytes, 9) << 32);
		uint64_t baseAddress;
		if (d0 != UINT32_C(0x87fd4000)
			|| d1 != UINT32_C(0x60000000)
			|| d2 != UINT32_C(0x0000002f) || d3 != 0
			|| ReadDword(bytes, 4) != 0 || ReadDword(bytes, 5) != 0
			|| ReadDword(bytes, 6) != 0 || ReadDword(bytes, 7) != 0
			|| ReadDword(bytes, 10) != 0
			|| ReadDword(bytes, 11) != UINT32_C(0x30)
			|| ReadDword(bytes, 12) != 0 || ReadDword(bytes, 13) != 0
			|| ReadDword(bytes, 14) != 0 || ReadDword(bytes, 15) != 0
			|| !DecodeCanonicalAddress(rawAddress, baseAddress)
			|| baseAddress % 16 != 0
			|| baseAddress > kGpuAddressLimit - 48)
			return false;

		SurfaceRead decoded = {baseAddress, 48, 48, 1, 48};
		read = decoded;
		return true;
	}

	// A packed upload can begin inside a page. Preserve the logical read
	// interval for staging but require the enclosing pages of the padded
	// rows to belong to the same allocation as the resolved payload.
	static bool CoversTransferUploadPages(const SurfaceRead& read,
		uint64_t allocationBase, uint64_t allocationBytes)
	{
		uint64_t rows;
		uint64_t length;
		uint64_t end;
		if (!ValidateAllocation(read, allocationBase, allocationBytes)
			|| !AlignUp(read.height, 4, rows)
			|| !CheckedMultiply(read.rowPitchBytes, rows, length)
			|| length < read.requiredBytes
			|| length > kGpuAddressLimit - read.baseAddress
			|| !AlignUp(read.baseAddress + length, kPageBytes, end))
			return false;

		const uint64_t start = read.baseAddress & ~(uint64_t(kPageBytes) - 1);
		return start >= allocationBase && end <= allocationBase + allocationBytes;
	}

	static bool ValidateAllocation(const SurfaceRead& read,
		uint64_t allocationBase, uint64_t allocationBytes)
	{
		return read.requiredBytes != 0
			&& allocationBase < kGpuAddressLimit
			&& allocationBytes != 0
			&& allocationBytes <= kGpuAddressLimit - allocationBase
			&& read.baseAddress >= allocationBase
			&& read.baseAddress - allocationBase <= allocationBytes
			&& read.requiredBytes <= allocationBytes
				- (read.baseAddress - allocationBase);
	}

	static bool ValidateSurface(const uint8_t* bytes, size_t size,
		SurfaceKind kind, uint64_t allocationBase, uint64_t allocationBytes,
		SurfaceRead& read)
	{
		SurfaceRead decoded = {};
		if (!DecodeSurface(bytes, size, kind, decoded)
			|| !ValidateAllocation(decoded, allocationBase, allocationBytes))
			return false;
		read = decoded;
		return true;
	}

	static bool ValidateLoadLzSampler(const uint8_t* bytes, size_t size,
		uint64_t dynamicHeapBytes, uint32_t& borderOffset)
	{
		if (bytes == NULL || size != kSamplerStateBytes)
			return false;
		const uint32_t d0 = ReadDword(bytes, 0);
		const uint32_t d1 = ReadDword(bytes, 1);
		const uint32_t d2 = ReadDword(bytes, 2);
		const uint32_t d3 = ReadDword(bytes, 3);
		const uint32_t offset = d2 & UINT32_C(0xffffffc0);
		if (d0 != UINT32_C(0x00024000) || d1 != 0
			|| (d2 & 63) != 0 || d3 != UINT32_C(0x0007e492)
			|| dynamicHeapBytes < 16 || offset > dynamicHeapBytes - 16)
			return false;
		borderOffset = offset;
		return true;
	}

private:
	static uint32_t ReadDword(const uint8_t* bytes, size_t index)
	{
		const size_t offset = index * sizeof(uint32_t);
		return (uint32_t)bytes[offset] | ((uint32_t)bytes[offset + 1] << 8)
			| ((uint32_t)bytes[offset + 2] << 16)
			| ((uint32_t)bytes[offset + 3] << 24);
	}

	static bool DecodeCanonicalAddress(uint64_t raw, uint64_t& decoded)
	{
		const uint64_t mask = kGpuAddressLimit - 1;
		const uint64_t low = raw & mask;
		const uint64_t sign = UINT64_C(1) << 47;
		const uint64_t upper = raw & ~mask;
		const uint64_t canonical = (low & sign) != 0
			? low | ~mask : low;
		if (upper != 0 && raw != canonical)
			return false;
		decoded = low;
		return true;
	}

	static bool AlignUp(uint64_t value, uint32_t alignment, uint64_t& result)
	{
		const uint64_t mask = alignment - 1;
		if (value > UINT64_MAX - mask)
			return false;
		result = (value + mask) & ~mask;
		return true;
	}

	static bool CheckedMultiply(uint64_t left, uint64_t right,
		uint64_t& result)
	{
		if (right != 0 && left > UINT64_MAX / right)
			return false;
		result = left * right;
		return true;
	}
};

#endif // INTEL_N100_GEN12_TYPED_READ_POLICY_H
