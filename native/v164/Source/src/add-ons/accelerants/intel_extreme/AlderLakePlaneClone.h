/* SPDX-License-Identifier: MIT */
#ifndef INTEL_EXTREME_ALDER_LAKE_PLANE_CLONE_H
#define INTEL_EXTREME_ALDER_LAKE_PLANE_CLONE_H
#include <SupportDefs.h>
#include <stddef.h>

struct AlderLakeCloneInput {
	uint32 sourceControl, sourceColor, sourceStride, sourcePosition, sourceSize, sourceOffset,
		sourceSurface;
	uint32 sourceWm0, sourceSagv;
	uint32 sourceHTotal, targetHTotal, sourceVTotal, targetVTotal, sourcePipeSize;
	// Verified conservative clock bounds, not the requested mode alone.
	uint32 sourcePixelFloorKHz, targetPixelCeilKHz;
	uint32 frameBufferOffset, allocationBytes, apertureBytes, width, height, bytesPerRow;
	uint32 mbusControl, poweredSlices, activePipes, ddb[32], ddbCount;
#ifdef RENKUOS_N100_NATIVE_CLONE
	bool nativeClone;
#endif
};
struct AlderLakeClonePlan {
	uint32 control, color, stride, position, size, offset, surface, pipeSize, ddb, wm0, sagv;
	uint32 minimumBlocks;
};
static inline uint64 CloneCeil(uint64 n, uint64 d)
{
	return n / d + (n % d != 0);
}

// Linux icl_ddi_combo_pll_get_freq, including display12+ 38.4MHz fractional
// doubling workaround. Floor intermediate clocks deliberately: the result
// underestimates source rate, making subsequent target/source bounds safe.
static inline status_t DecodeAlderLakeComboPixelFloor(
	uint32 cfg0, uint32 cfg1, uint32 refKHz, uint32 linkM, uint32 linkN, uint32* pixelFloorKHz)
{
	if (!pixelFloorKHz || !linkM || !linkN || linkM > 0xffffff || linkN > 0xffffff
		|| (refKHz != 19200 && refKHz != 24000 && refKHz != 38400))
		return B_BAD_VALUE;
	unsigned p, k;
	switch ((cfg1 >> 2) & 15) {
	case 1:
		p = 2;
		break;
	case 2:
		p = 3;
		break;
	case 4:
		p = 5;
		break;
	case 8:
		p = 7;
		break;
	default:
		return B_BAD_VALUE;
	}
	switch ((cfg1 >> 6) & 7) {
	case 1:
		k = 1;
		break;
	case 2:
		k = 2;
		break;
	case 4:
		k = 3;
		break;
	default:
		return B_BAD_VALUE;
	}
	unsigned q = (cfg1 & 0x200) ? ((cfg1 >> 10) & 255) : 1;
	if (!q)
		return B_BAD_VALUE;
	uint64 fraction = (cfg0 >> 10) & 0x7fff, integer = cfg0 & 0x3ff;
	if (refKHz == 38400) {
		refKHz = 19200;
		fraction *= 2;
	}
	uint64 dco = (integer * 32768 + fraction) * refKHz / 32768;
	if (dco < 7998000 || dco > 10000000)
		return B_BAD_VALUE;
	uint64 symbol = dco / (p * q * k * 5), pixel = symbol * linkM / linkN;
	if (pixel < 25000 || pixel > 600000)
		return B_BAD_VALUE;
	*pixelFloorKHz = (uint32)pixel;
	return B_OK;
}

// Conservative envelope of Linux skl_wm_method1/method2 for identical linear
// RGB8 geometry. Method2 rounds consumption UP to whole lines, so scaling only
// the old block count is unsafe. Bound both latency methods independently,
// including the method1 +1 and final block guard. No latency is invented.
static inline status_t BoundAlderLakeCloneWatermark(uint32 oldWm, uint32 width, uint32 htotal,
	uint32 sourceFloor, uint32 targetCeil, uint32* wm, uint32* minimum)
{
	if (!wm || !minimum || !sourceFloor || targetCeil < 25000 || targetCeil > 165001
		|| sourceFloor < 25000 || sourceFloor > 600000 || !width || width > 4096 || htotal < width
		|| htotal > 8192 || (oldWm & ~0x803fdfffU) || (oldWm & 0x80000000U) == 0)
		return B_BAD_VALUE;
	uint64 blocks = oldWm & 0x1fff, lines = (oldWm >> 14) & 255;
	uint64 perLine = CloneCeil((uint64)width * 4, 512) + 1;
	if (blocks < perLine || blocks < 2 || !lines)
		return B_BAD_VALUE;
	// Source method1 implies latency*pixels <= (blocks-2)*512/4.
	// Source method2 implies latency*pixels <= lines*htotal.
	uint64 latencyPixelsA = (blocks - 2) * 512 / 4 + 1;
	uint64 latencyPixelsB = lines * htotal;
	uint64 latencyPixels = latencyPixelsA > latencyPixelsB ? latencyPixelsA : latencyPixelsB;
	uint64 method1 = CloneCeil(latencyPixels * targetCeil * 4, (uint64)sourceFloor * 512) + 1;
	uint64 lineCount = CloneCeil(latencyPixels * targetCeil, (uint64)sourceFloor * htotal);
	uint64 method2 = lineCount * perLine;
	uint64 selected = method1 > method2 ? method1 : method2;
	uint64 nextBlocks = selected + 1, nextLines = CloneCeil(selected, perLine);
	if (nextBlocks < perLine)
		nextBlocks = perLine;
	if (nextBlocks > 0x1fff || nextLines > 255)
		return B_BAD_VALUE;
	uint64 minBlocks = nextBlocks + CloneCeil(nextBlocks, 10) + 1;
	if (minBlocks > 2048)
		return B_BAD_VALUE;
	*wm = 0x80000000U | ((uint32)nextLines << 14) | (uint32)nextBlocks;
	*minimum = (uint32)minBlocks;
	return B_OK;
}

#ifdef RENKUOS_N100_NATIVE_CLONE
static inline bool
AlderLakeCloneTimingsMatch(const AlderLakeCloneInput& in)
{
	if (in.nativeClone) {
		// Exact live totals and active geometry, including both low halves.
		// Keep using A's 2080 for the latency bound AND method2 divisor.
		// This only overestimates the lines consumed on B (2200 >= 2080).
		// Method1 already scales by the conservative pixel-clock ratio.
		return in.sourceHTotal == ((2079U << 16) | 1919U)
			&& in.targetHTotal == ((2199U << 16) | 1919U)
			&& in.sourceVTotal == ((1111U << 16) | 1079U)
			&& in.targetVTotal == ((1124U << 16) | 1079U)
			&& in.sourcePixelFloorKHz == 138724 && in.targetPixelCeilKHz == 148501;
	}
	return in.sourceHTotal == in.targetHTotal && in.sourceVTotal == in.targetVTotal;
}
#endif

static inline status_t BuildAlderLakeClonePlan(
	const AlderLakeCloneInput& in, AlderLakeClonePlan* out)
{
	if (!out || in.width != 1920 || in.height != 1080 || in.bytesPerRow != 7680
		|| in.activePipes != 3 || in.poweredSlices != 15 || (in.mbusControl & 0xc0000000U)
		|| in.ddbCount > 32 || !in.ddbCount
#ifdef RENKUOS_N100_NATIVE_CLONE
		|| !AlderLakeCloneTimingsMatch(in)
#else
		|| in.sourceHTotal != in.targetHTotal || in.sourceVTotal != in.targetVTotal
#endif
		|| in.sourcePosition || in.sourceOffset
		|| in.sourceStride != in.bytesPerRow / 64 || in.sourceSurface != in.frameBufferOffset
		|| (in.frameBufferOffset & 4095) || in.frameBufferOffset > in.apertureBytes
		|| in.allocationBytes > in.apertureBytes - in.frameBufferOffset
		|| (uint64)in.bytesPerRow * in.height > in.allocationBytes
		|| (in.sourceControl & 0x8f800000U) != 0x84000000U || (in.sourceControl & ~0xff800000U) != 8
		|| in.sourceColor != 0x2000
		|| (in.sourceControl & 0x70000000U) != 0x10000000U
		|| (in.mbusControl & 0x1c000000U) != 0x1c000000U
		|| (in.sourceHTotal & 0xffffU) + 1 != in.width
		|| (in.sourceVTotal & 0xffffU) + 1 != in.height)
		return B_BAD_VALUE;
	uint32 size = ((in.height - 1) << 16) | (in.width - 1),
		   pipeSize = ((in.width - 1) << 16) | (in.height - 1);
	if (in.sourceSize != size || in.sourcePipeSize != pipeSize)
		return B_BAD_VALUE;
	// ADLP descriptor4096 blocks/four1024-block slices; A+B routing reserves
	// S1/S2 to A and S3/S4 to B. Preserve the complete existing A allocation.
	// Plane DDB register coordinates are local to each MBUS, not global
	// physical slice indices. Linux skl_watermark.c mbus_ddb_offset() and
	// skl_crtc_allocate_ddb() subtract S3/S4 base2048 before allocating B
	// planes. Thus A and B may have identical local register ranges without
	// sharing physical DBUF blocks under the guarded unjoined A+B routing.
	unsigned existing = 0;
	for (unsigned i = 0; i < in.ddbCount; i++) {
		if (in.ddb[i] == 0)
			continue;
		if (in.ddb[i] != 0x07ff0000U || ++existing > 1)
			return B_BUSY;
	}
	if (existing != 1)
		return B_BAD_VALUE;
	AlderLakeClonePlan plan = { };
	uint32 m0, ms;
	status_t s = BoundAlderLakeCloneWatermark(in.sourceWm0, in.width, (in.sourceHTotal >> 16) + 1,
		in.sourcePixelFloorKHz, in.targetPixelCeilKHz, &plan.wm0, &m0);
	if (s != B_OK)
		return s;
	s = BoundAlderLakeCloneWatermark(in.sourceSagv, in.width, (in.sourceHTotal >> 16) + 1,
		in.sourcePixelFloorKHz, in.targetPixelCeilKHz, &plan.sagv, &ms);
	if (s != B_OK)
		return s;
	plan.minimumBlocks = m0 > ms ? m0 : ms;
	plan.control = in.sourceControl;
	plan.color = in.sourceColor;
	plan.stride = in.sourceStride;
	plan.position = 0;
	plan.size = size;
	plan.offset = 0;
	plan.surface = in.frameBufferOffset;
	plan.pipeSize = pipeSize;
	// B physical [2048,4096) minus MBUS base2048 -> local [0,2048).
	// PLANE_BUF_CFG encodes the inclusive local end and local start.
	plan.ddb = 0x07ff0000U;
	*out = plan;
	return B_OK;
}
#endif
