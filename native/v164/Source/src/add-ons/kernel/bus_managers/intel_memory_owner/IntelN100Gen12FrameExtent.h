// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <new>

// Single-sample, one-level GFX120 ICL_Ys. ISL aligns each plane to
// whole 64 KiB tiles. Logical dimensions remain in the packet while
// SurfaceQPitch counts groups of four physical rows.
struct IntelN100Gen12FrameExtent {
	uint32_t width, height;

	// Limit the private frame workspace separately from the packet fields.
	enum { MaxWidth = 1920, MaxHeight = 1080 };

	bool FitsFrame() const
	{
		return Valid() && width <= MaxWidth && height <= MaxHeight;
	}

	struct Plane {
		uint32_t pitch, rows;
		uint32_t QPitch() const { return rows / 4; }
		uint64_t Bytes() const { return uint64_t(pitch) * rows; }
	};

	bool Valid() const
	{
		return width && height && width <= 16384 && height <= 16384;
	}

	Plane RgbaOrDepth() const
	{
		return Valid() ? Plane{((width + 127) & ~127u) * 4, (height + 127) & ~127u}
			: Plane{};
	}

	Plane Stencil() const
	{
		return Valid() ? Plane{(width + 255) & ~255u, (height + 255) & ~255u}
			: Plane{};
	}
};

// A temporary private copy for comparison with the packed owner image.
// Allocate only after the plan has passed the queue's peak budget check.
class IntelN100Gen12FrameStorage {
public:
	IntelN100Gen12FrameStorage() = default;
	IntelN100Gen12FrameStorage(const IntelN100Gen12FrameStorage&) = delete;
	IntelN100Gen12FrameStorage& operator=(const IntelN100Gen12FrameStorage&) = delete;
	~IntelN100Gen12FrameStorage() { delete[] fData; }

	bool Resize(size_t bytes)
	{
		if (!bytes)
			return false;
		if (bytes == fBytes)
			return true;
		delete[] fData;
		fData = new(std::nothrow) uint8_t[bytes];
		fBytes = fData ? bytes : 0;
		return fData != NULL;
	}

	uint8_t* Data() { return fData; }
	const uint8_t* Data() const { return fData; }
	size_t Size() const { return fBytes; }

private:
	uint8_t* fData = NULL;
	size_t fBytes = 0;
};
