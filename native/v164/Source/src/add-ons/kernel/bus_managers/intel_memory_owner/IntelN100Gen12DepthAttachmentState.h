// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_DEPTH_ATTACHMENT_STATE_H
#define INTEL_N100_GEN12_DEPTH_ATTACHMENT_STATE_H

#include "IntelN100Gen12FrameExtent.h"
#include <stddef.h>
#include <stdint.h>

class IntelN100Gen12DepthAttachmentState {
public:
	using Extent = IntelN100Gen12FrameExtent;
	static const size_t kSetupDwords = 24;
	static const uint32_t kBaseAlignment = 65536;
	static const uint64_t kGpuLimit = UINT64_C(1) << 48;

	enum Compare {
		kAlways = 0,
		kLess = 2,
		kGreaterOrEqual = 7
	};

	struct Access {
		bool write;
		bool test;
		Compare compare;
	};

	struct Footprint {
		uint32_t width;
		uint32_t height;
		uint32_t rowPitch;
		uint64_t base;
		size_t bytes;
	};

	// GFX120 WM_DEPTH_STENCIL, with every state-modify bit enabled and
	// stencil tests, writes, masks, and references disabled.
	static bool DecodeAccess(const uint32_t* words, size_t available,
		Access& access)
	{
		return DecodeAccessFields(words, available, access, false);
	}

	// The mesh pass clears and retains a writable depth attachment even
	// when a primitive only reads it. Only LESS may suppress depth writes.
	static bool DecodeMeshAccess(const uint32_t* words, size_t available)
	{
		Access access;
		return DecodeAccessFields(words, available, access, true)
			&& access.test && access.compare == kLess && (words[1] & 16);
	}

private:
	static bool DecodeAccessFields(const uint32_t* words, size_t available,
		Access& access, bool allowReadOnlyLess)
	{
		access = {};
		if (words == NULL || available < 4 || words[0] != 0x784e0002
			|| (words[1] & ~UINT32_C(0xf3)) != 0 || words[2] != 0
			|| words[3] != 0)
			return false;
		const bool write = (words[1] & 1) != 0;
		const bool test = (words[1] & 2) != 0;
		const uint32_t compare = words[1] >> 5;
		if ((!test && compare != kAlways)
			|| (test && compare != kLess && compare != kGreaterOrEqual)
			|| (test && !write && !(allowReadOnlyLess && compare == kLess)))
			return false;
		access = {write, test, static_cast<Compare>(compare)};
		return true;
	}

public:
	// This packet group defines a one-level, one-layer GFX120 D32_FLOAT
	// writable TileYs attachment. The caller proves single-sample rendering,
	// synchronization, and the effective packet group for each operation.
	static bool DecodeSetup(const uint32_t* words, size_t available,
		Footprint& attachment, const Extent* expected = NULL)
	{
		attachment = {};
		if (words == NULL || available < kSetupDwords || words[8] != 0x78060006
			|| words[9] != 0xe0000000 || words[10] || words[11] || words[12]
			|| words[13] != 4 || words[14] || words[15])
			return false;
		return DecodeDepth(words, attachment, expected);
	}

	// The first clear defines the logical extent of a private frame.
	// Later groups must use the independently retained value.
	static bool DecodeFrameSetup(const uint32_t* words, size_t available,
		Footprint& attachment)
	{
		attachment = {};
		if (!words || available < kSetupDwords)
			return false;
		const Extent extent = {((words[4] >> 1) & 0x3fff) + 1,
			((words[4] >> 17) & 0x3fff) + 1};
		return extent.FitsFrame() && DecodeSetup(words, available, attachment, &extent);
	}

	struct Pair {
		Footprint depth;
		Footprint stencil;
	};

	// Gen12 has independent D32 and S8 surfaces. Restrict this decoder
	// to complete single-sample TileYs tiles with no auxiliary storage.
	// Neither plane is resolved or authorized here. WM_DEPTH_STENCIL
	// determines whether a bound S8 plane can actually be written.
	static bool DecodePair(const uint32_t* words, size_t available, Pair& result,
		const Extent* expected = NULL)
	{
		result = {};
		Footprint depth = {};
		if (!words || available < kSetupDwords || !DecodeDepth(words, depth, expected) || !depth.base
			|| words[8] != 0x78060006 || (words[9] & 0xfffe0000) != 0x30000000
			|| words[12] != words[4] || words[13] != 4
			|| words[14] != words[6])
			return false;

		// Do not widen legacy callers. Padded planes require the caller
		// to provide an independently established logical extent.
		const Extent extent = {depth.width, depth.height};
		const auto stencil = extent.Stencil();
		const uint32_t pitch = (words[9] & 0x1ffff) + 1;
		if ((!expected && (depth.width % 256 || depth.height % 256))
			|| pitch != stencil.pitch || words[15] != stencil.QPitch())
			return false;
		const uint64_t bytes = stencil.Bytes();
		const uint64_t raw = words[10] | (uint64_t(words[11]) << 32);
		const uint64_t base = raw & (kGpuLimit - 1);
		const uint64_t half = kGpuLimit / 2;
		if (words[3] != (uint32_t(depth.base >> 32) | (depth.base >= half ? 0xffff0000u : 0u))
			|| !base || (base & (kBaseAlignment - 1))
			|| raw != (base < half ? base : base | ~(kGpuLimit - 1))
			|| bytes > (base < half ? half : kGpuLimit) - base
			|| depth.bytes > (depth.base < half ? half : kGpuLimit) - depth.base
			|| bytes > SIZE_MAX || (base < depth.base + depth.bytes && depth.base < base + bytes))
			return false;
		result.depth = depth;
		result.stencil = {depth.width, depth.height, pitch, base, size_t(bytes)};
		return true;
	}

	// The caller proves ownership of the source and reserves both destination
	// spans. Validate the entire replacement before modifying either address.
	static bool RelocatePair(uint32_t* words, size_t available, const Pair& captured,
		uint64_t depthBase, size_t depthBytes, uint64_t stencilBase, size_t stencilBytes,
		const Extent* expected = NULL)
	{
		Pair current;
		if (!DecodePair(words, available, current, expected)
			|| !SamePlane(current.depth, captured.depth)
			|| !SamePlane(current.stencil, captured.stencil)
			|| depthBytes != current.depth.bytes || stencilBytes != current.stencil.bytes
			|| depthBase >= kGpuLimit || stencilBase >= kGpuLimit)
			return false;

		uint32_t copy[kSetupDwords];
		for (size_t i = 0; i < kSetupDwords; ++i)
			copy[i] = words[i];
		EncodeAddress(copy + 2, depthBase);
		EncodeAddress(copy + 10, stencilBase);
		Pair relocated;
		if (!DecodePair(copy, kSetupDwords, relocated, expected)
			|| Overlap(relocated.depth, current.depth)
			|| Overlap(relocated.depth, current.stencil)
			|| Overlap(relocated.stencil, current.depth)
			|| Overlap(relocated.stencil, current.stencil))
			return false;
		words[2] = copy[2];
		words[3] = copy[3];
		words[10] = copy[10];
		words[11] = copy[11];
		return true;
	}

private:
	static bool SamePlane(const Footprint& a, const Footprint& b)
	{
		return a.base == b.base && a.bytes == b.bytes && a.width == b.width
			&& a.height == b.height && a.rowPitch == b.rowPitch;
	}

	static bool Overlap(const Footprint& a, const Footprint& b)
	{
		return a.base < b.base + b.bytes && b.base < a.base + a.bytes;
	}

	static void EncodeAddress(uint32_t* words, uint64_t base)
	{
		words[0] = uint32_t(base);
		words[1] = uint32_t(base >> 32) | (base >= kGpuLimit / 2 ? 0xffff0000u : 0u);
	}

	// Both callers establish the full 24-dword packet span first.
	static bool DecodeDepth(const uint32_t* words, Footprint& attachment, const Extent* expected)
	{
		if (words[0] != 0x78050006
			|| (words[1] & UINT32_C(0xfffc0000)) != 0x31000000
			|| (words[4] & ~UINT32_C(0x7ffe7ffe)) != 0
			|| words[5] != 4 || words[6] != 0x84000000
			|| (words[7] & ~UINT32_C(0x7fff)) != 0
			|| words[16] != 0x78070003 || words[17] != 0x08000000
			|| words[18] != 0 || words[19] != 0 || words[20] != 0
			|| words[21] != 0x78040001 || words[22] != 0 || words[23] != 0)
			return false;

		// ICL_Ys, one sample at 32 bits per element: a 64 KiB tile
		// spans 128 elements by 128 rows, with 512 bytes per row.
		const uint32_t width = ((words[4] >> 1) & 0x3fff) + 1;
		const uint32_t height = ((words[4] >> 17) & 0x3fff) + 1;
		const uint32_t pitch = (words[1] & 0x3ffff) + 1;
		const Extent extent = {width, height};
		const auto plane = extent.RgbaOrDepth();
		if ((expected && (expected->width != width || expected->height != height))
			|| (!expected && (width % 128 || height % 128))
			|| pitch != plane.pitch || words[7] != plane.QPitch())
			return false;

		const uint64_t encoded = words[2] | (uint64_t(words[3]) << 32);
		if (encoded >= kGpuLimit && (encoded >> 47) != UINT64_C(0x1ffff))
			return false;
		const uint64_t base = encoded & (kGpuLimit - 1);
		const uint64_t bytes = plane.Bytes();
		if ((base & (kBaseAlignment - 1)) != 0 || bytes > kGpuLimit - base
			|| bytes > SIZE_MAX)
			return false;

		attachment.width = width;
		attachment.height = height;
		attachment.rowPitch = pitch;
		attachment.base = base;
		attachment.bytes = static_cast<size_t>(bytes);
		return true;
	}
};

#endif
