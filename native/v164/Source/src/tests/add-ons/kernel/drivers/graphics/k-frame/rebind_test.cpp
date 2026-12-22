// SPDX-License-Identifier: MIT
#include "IntelN100Gen12DepthStencilRebind.h"
#include "IntelN100Gen12RenderStreamAnalyzer.h"
#include <assert.h>
#include <initializer_list>
#include <stdio.h>
#include <string.h>

using R = IntelN100Gen12DepthStencilRebind;
static uint32_t words[24046];
static const uint64_t scratch = 0xeffeffffe100ull;

static void
Check(size_t prior, size_t offset, R::Phase phase, uint64_t base, size_t span)
{
	R::Result out = {};
	const size_t end = offset + span;
	assert(R::Decode(words, end, prior, offset, phase, scratch, out));
	assert(out.depth.base == base && out.depth.bytes == 262144);
	assert(out.stencil.base == base + 262144 && out.stencil.bytes == 65536);
	assert(out.dwords == span && out.packets == (span == 42 ? 7 : 6));
	assert(!R::State::DecodeSetup(words + offset, span, out.depth));
	assert(!R::Decode(words, end, prior, offset, phase, scratch + 8, out));
	assert(!R::Decode(words, end, prior, offset, phase == R::AfterDepthClear
		? R::AfterColorClear : R::AfterDepthClear, scratch, out));
	assert(!R::Decode(words, end, SIZE_MAX, offset, phase, scratch, out));
	assert(!R::Decode(words, end, prior, SIZE_MAX, phase, scratch, out));
	assert(!R::Decode(NULL, end, prior, offset, phase, scratch, out));
	for (size_t i = offset; i < end; ++i)
		assert(!R::Decode(words, i, prior, offset, phase, scratch, out));
	size_t mutations = 0;
	for (size_t i = prior; i < end; ++i) {
		if (phase == R::AfterColorClear && i >= prior + 43 && i < offset - 37)
			continue;
		for (unsigned bit = 0; bit < 32; ++bit) {
			words[i] ^= 1u << bit;
			if (R::Decode(words, end, prior, offset, phase, scratch, out)) {
				fprintf(stderr, "unexpected acceptance at %zu bit %u\n", i, bit);
				assert(false);
			}
			assert(out.depth.bytes == 0 && out.stencil.bytes == 0 && out.dwords == 0);
			words[i] ^= 1u << bit;
			++mutations;
		}
	}
	printf("PASS DW%zu, %zu truncations and %zu single-bit changes rejected\n",
		offset, span, mutations);
}

static void
CheckTransitions()
{
	R::State::Footprint depth;
	assert(R::State::DecodeSetup(words + 211, 24, depth));
	R::Transition result;
	auto reject = [&](const uint32_t* p, size_t available) {
		assert(!R::DecodeAfterClear(p, available, depth, scratch, result));
		assert(!result.dwords && !result.packets && !result.flushOffset
			&& !result.pair.depth.bytes && !result.pair.stencil.bytes);
	};
	assert(R::DecodeAfterClear(words + 248, 42, depth, scratch, result));
	assert(result.flushOffset == 30 && result.dwords == 42 && result.packets == 7);
	assert(R::DecodeSync(words + 272, 6, scratch) == R::SetupSync);
	assert(R::DecodeSync(words + 278, 6, scratch) == R::ExtendedFlush);
	assert(R::DecodeSync(words + 938, 6, scratch) == R::ClearFlush);
	// A D32/S8 rebind can be followed by a depth flush and vertex
	// state instead of the extended flush and barrier of a color clear.
	uint32_t geometry[37];
	memcpy(geometry, words + 248, 30 * 4);
	memcpy(geometry + 30, words + 938, 6 * 4);
	geometry[36] = 0x78080003;
	for (size_t n = 0; n < 36; ++n)
		reject(geometry, n);
	assert(R::DecodeAfterClear(geometry, 37, depth, scratch, result));
	assert(result.dwords == 36 && result.packets == 6 && result.flushOffset == 30
		&& result.pair.stencil.bytes == 65536);
	for (unsigned bit = 0; bit < 192; ++bit) {
		geometry[30 + bit / 32] ^= 1u << (bit % 32);
		reject(geometry, 36);
		geometry[30 + bit / 32] ^= 1u << (bit % 32);
	}
	reject(nullptr, 42);
	reject(words + 272, 6);
	reject(words + 278, 6);
	for (size_t n = 0; n < 42; ++n)
		reject(words + 248, n);
	depth.rowPitch++;
	reject(words + 248, 42);
	assert(R::State::DecodeSetup(words + 901, 24, depth));
	reject(words + 248, 42);
	assert(R::DecodeAfterClear(words + 938, 6, depth, scratch, result));
	assert(!result.pair.stencil.bytes && result.dwords == 6 && result.packets == 1
		&& !result.flushOffset && result.pair.depth.base == depth.base);
	for (size_t n = 0; n < 6; ++n)
		reject(words + 938, n);

	// The ordinary render path checks the destination and flush, while
	// the captured pass additionally checks the exact immediate.
	uint32_t direct[6];
	memcpy(direct, words + 938, sizeof(direct));
	for (unsigned bit = 0; bit < 192; ++bit) {
		direct[bit / 32] ^= 1u << (bit % 32);
		assert(R::DecodeAfterClear(direct, 6, depth, scratch, result) == (bit >= 128));
		direct[bit / 32] ^= 1u << (bit % 32);
	}
	// A larger independent stencil allocation can be bound without
	// implying the adjacency required by the frame history profile.
	uint32_t independent[42];
	memcpy(independent, words + 248, sizeof(independent));
	independent[1] = 0x310007ff;
	independent[9] = 0x300001ff;
	independent[4] = independent[12] = (255u << 17) | (511u << 1);
	independent[2] = 0x400000;
	independent[3] = independent[11] = 0;
	independent[10] = 0x800000;
	depth = {512, 256, 2048, 0x400000, 524288};
	assert(R::DecodeAfterClear(independent, 42, depth, scratch, result));
	assert(result.pair.stencil.base == 0x800000 && result.pair.stencil.bytes == 131072);
	puts("PASS direct and rebind-before-flush transitions, all prefixes and 192 direct mutations");
}

static void
CheckRelocation(size_t offset)
{
	using State = R::State;
	uint32_t w[State::kSetupDwords];
	memcpy(w, words + offset, sizeof(w));
	State::Pair pair;
	assert(State::DecodePair(w, 24, pair));
	const auto original = pair;
	const uint64_t d = 0xfffc0000, s = 0x100000000;
	auto reject = [&](uint64_t db, uint64_t sb, size_t dn = 262144,
		size_t sn = 65536, size_t count = 24) {
		assert(!State::RelocatePair(w, count, pair, db, dn, sb, sn));
		assert(!memcmp(w, words + offset, sizeof(w)));
	};
	for (size_t i = 0; i < 24; ++i)
		reject(d, s, 262144, 65536, i);
	reject(d, s, 262143);
	reject(d, s, 262144, 65535);
	reject(d, s - 65536);
	reject(d, s + 1);
	reject(d, State::kGpuLimit + s);
	reject(State::kGpuLimit / 2 - 65536, s);
	reject(pair.stencil.base, s);
	reject(d, pair.depth.base + 65536);
	reject(pair.depth.base, s);
	reject(d, pair.stencil.base);
	pair.depth.width++;
	reject(d, s);
	pair = original;
	pair.stencil.rowPitch++;
	reject(d, s);
	pair = original;
	assert(State::RelocatePair(w, 24, pair, d, 262144, s, 65536));
	assert(State::DecodePair(w, 24, pair) && pair.depth.base == d && pair.stencil.base == s);
	assert(State::RelocatePair(w, 24, pair, original.depth.base, 262144,
		original.stencil.base, 65536));
	assert(!memcmp(w, words + offset, sizeof(w)));
	printf("PASS DW%zu paired relocation, atomic rejection and canonical round trip\n", offset);
}

static void
CheckPairs()
{
	using State = R::State;
	State::Pair pair;
	uint32_t w[State::kSetupDwords];
	for (size_t i = 0; i < State::kSetupDwords; ++i)
		w[i] = words[248 + i];
	auto decode = [&]() {
		const bool ok = State::DecodePair(w, State::kSetupDwords, pair);
		if (!ok)
			assert(!pair.depth.bytes && !pair.stencil.bytes);
		return ok;
	};
	assert(decode() && pair.depth.bytes == 262144 && pair.stencil.bytes == 65536);
	assert(!State::DecodePair(words + 211, 24, pair)); // null S8
	assert(!State::DecodePair(nullptr, 24, pair));
	for (size_t n = 0; n < 24; ++n)
		assert(!State::DecodePair(w, n, pair));

	// Independent allocations. The packet decoder proves shape only,
	// while the frame rebind separately requires adjacency and history.
	auto address = [&](unsigned dw, uint64_t a) {
		w[dw] = uint32_t(a);
		w[dw + 1] = uint32_t(a >> 32) | (a >> 47 ? 0xffff0000u : 0u);
	};
	address(2, 0x100000000);
	address(10, 0x400000000);
	for (unsigned width = 256; width <= 1024; width += 256) {
		for (unsigned height = 256; height <= 1024; height += 256) {
			w[1] = 0x31000000 | (width * 4 - 1);
			w[9] = 0x30000000 | (width - 1);
			w[4] = w[12] = ((height - 1) << 17) | ((width - 1) << 1);
			w[7] = w[15] = height / 4;
			assert(decode() && pair.depth.bytes == width * height * 4
				&& pair.stencil.bytes == width * height && pair.stencil.rowPitch == width);
			State::Footprint depth;
			assert(!State::DecodeSetup(w, 24, depth));
		}
	}
	// 1024 by 1024. Four MiB of depth followed by one MiB of S8.
	address(10, 0x100400000);
	assert(decode());
	address(10, 0x1003f0000);
	assert(!decode());
	address(10, 0x100400001);
	assert(!decode());
	address(10, State::kGpuLimit - 0x100000);
	assert(decode());
	w[11] &= 0xffff;
	assert(!decode());
	address(10, State::kGpuLimit - 0xf0000);
	assert(!decode());
	address(10, State::kGpuLimit / 2 - 0xf0000);
	assert(!decode());
	address(10, 0x100000);
	address(2, State::kGpuLimit / 2 - 0x3f0000);
	assert(!decode());
	address(2, State::kGpuLimit - 0x400000);
	assert(decode());
	w[3] &= 0xffff;
	assert(!decode());
	address(2, 0x100000000);
	w[9] |= 1u << 25; // compressed stencil
	assert(!decode());
	w[9] &= ~(1u << 25);
	w[9] ^= 1;
	assert(!decode());
	w[9] ^= 1;
	w[15]++;
	assert(!decode());
	puts("PASS D32/S8 typed pair, 16 dimensions, disjointness, address and auxiliary controls");
}

static void
CheckPrefix()
{
	using A = IntelN100Gen12RenderStreamAnalyzer;
	static A::Workspace work;
	static A::StagedDrawAnalysis temporary;
	const auto mode = A::RenderStageState::kBtpAlignment32Byte;
	A::DepthClearPrefix prefix = {};
	A::Report report;
	A::BatchView view = {0x100000, words, sizeof(words)};
	struct Ranges {
		uint64_t denied;
		bool depth, stencil, scratchSeen;
	} ranges = {};
	auto check = [](void* context, uint64_t address, size_t bytes) {
		auto& r = *static_cast<Ranges*>(context);
		r.depth |= address == 0xeffeffc00000ull && bytes == 262144;
		r.stencil |= address == 0xeffeffc40000ull && bytes == 65536;
		r.scratchSeen |= address == scratch && bytes == 8;
		return address != r.denied;
	};
	auto inspect = [&](size_t n) {
		view.byteCount = n * 4;
		const auto result = A::InspectDepthClearPrefix(view, check, &ranges,
			work, temporary, &report, mode, scratch, prefix);
		assert(!temporary.count && !temporary.sceneDepthClear && !temporary.twoPass);
		if (result != A::Success)
			assert(!prefix.next && !prefix.flush && !prefix.transition.dwords);
		return result;
	};
	assert(A::AnalyzeStagedTwoPassDraw(view, check, &ranges, work, temporary,
		&report, mode, nullptr, nullptr, scratch, 0, true) == A::UnsupportedPacket);
	assert(report.dwordOffset == 248 && report.depthRebind && !temporary.count);
	// The ordinary route still rejects at the same packet. Do not classify
	// a truncated rebind or a missing barrier as a complete transition.
	auto rejected = [&](size_t count, unsigned extra) {
		view.byteCount = count * 4;
		assert(A::AnalyzeStagedTwoPassDraw(view, check, &ranges, work, temporary,
			&report, mode, nullptr, nullptr, scratch, extra, true) == A::UnsupportedPacket);
		assert(report.dwordOffset == 248 && report.packet == words[248]
			&& !report.gpuAddress && !temporary.count);
		return report.depthRebind;
	};
	for (unsigned extra = 0; extra <= A::StagedDrawAnalysis::kMaxAdditionalSceneDraws; ++extra) {
		for (size_t end = 249; end < 290; ++end)
			assert(!rejected(end, extra));
		assert(rejected(290, extra));
		for (unsigned site : {249u, 257u, 272u, 278u, 285u}) {
			words[site] ^= 1;
			assert(!rejected(290, extra));
			words[site] ^= 1;
		}
		assert(rejected(24046, extra));
	}
	puts("PASS ordinary depth rejection recognizes complete rebind in all three scene layouts");
	// Isolate two independent parser requirements on CPU-only copies.
	// These shortened prefixes end at PS_EXTRA and cannot run on a GPU.
	assert(R::DecodeSync(words + 278, 6, scratch) == R::ExtendedFlush);
	assert(R::DecodeSync(words + 938, 6, scratch) == R::ClearFlush);
	using Stage = A::RenderStageState;
	Stage::PixelInputs inputs;
	assert(Stage::DecodePixelInputs(words + 620, 2, inputs) == Stage::Success);
	assert(inputs.valid && inputs.sourceDepth && inputs.sourceW
		&& !inputs.attributes && !inputs.killsPixel);
	uint32_t control[622];
	memcpy(control, words, 248 * sizeof(uint32_t));
	auto expectStop = [&](size_t end, size_t site, uint32_t header, A::Result expected) {
		const A::BatchView copy = {view.sourceGpuAddress, control, end * sizeof(uint32_t)};
		for (unsigned extra = 0; extra <= A::StagedDrawAnalysis::kMaxAdditionalSceneDraws; ++extra) {
			assert(A::AnalyzeStagedTwoPassDraw(copy, check, &ranges, work, temporary,
				&report, mode, nullptr, nullptr, scratch, extra, true) == expected);
			assert(report.dwordOffset == site && report.packet == header && !report.depthRebind
				&& !temporary.count && !report.gpuAddress);
		}
	};
	// Retain the extended flush and barrier, omitting just the rebind
	// and its setup sync. The flush itself still fails at the same site.
	memcpy(control + 248, words + 278, (622 - 278) * sizeof(uint32_t));
	expectStop(622 - 30, 248, words[278], A::UnsupportedPacket);
	// The second clear uses an ordinary immediate flush. With that
	// syntax, the next stop maps back to the fullscreen PS_EXTRA.
	memcpy(control + 248, words + 938, 6 * sizeof(uint32_t));
	memcpy(control + 254, words + 290, (622 - 290) * sizeof(uint32_t));
	const size_t pixel = 620 - 36;
	for (uint32_t mask : {0u, 1u << 23, 1u << 24}) {
		control[pixel + 1] = words[621] & ~mask;
		expectStop(pixel + 2, pixel, words[620], A::UnsupportedPacket);
	}
	// With neither input, PS_EXTRA parses and the incomplete prefix
	// fails at its end. The real first pass requires both inputs.
	control[pixel + 1] = words[621] & ~(3u << 23);
	expectStop(pixel + 2, pixel + 2, 0, A::InvalidChain);
	puts("PASS CPU prefix controls reject extended flush and either fullscreen depth or W input");
	ranges = {};
	assert(inspect(24046) == A::Success);
	assert(prefix.setup == 211 && prefix.primitive == 241 && prefix.flush == 278
		&& prefix.next == 290 && prefix.transition.packets == 7);
	assert(ranges.depth && ranges.stencil && ranges.scratchSeen);
	for (size_t count = 0; count < 290; ++count)
		assert(inspect(count) != A::Success);
	assert(inspect(290) == A::Success);
	const uint64_t deny[] = {scratch, 0xeffeffc00000ull, 0xeffeffc40000ull};
	for (uint64_t addr : deny) {
		view.sourceGpuAddress = addr;
		assert(inspect(290) == A::OverlappingSourceRange);
	}
	// A collision confined to the suffix must also reject the view.
	view.sourceGpuAddress = scratch - 290 * 4;
	assert(inspect(290) == A::Success);
	assert(inspect(24046) == A::OverlappingSourceRange);
	view.sourceGpuAddress = 0x100000;
	for (uint64_t addr : deny) {
		ranges.denied = addr;
		assert(inspect(290) == A::OwnerRejected && report.gpuAddress == addr);
	}
	ranges = {};
	for (size_t i = 248; i < 290; ++i) {
		words[i] ^= 1;
		if (i == 259) {
			// Changing the high address word can select a valid disjoint
			// stencil plane. Require its own range check at the new VA.
			const uint64_t moved = 0xeffeffc40000ull ^ (1ull << 32);
			assert(inspect(290) == A::Success && prefix.transition.pair.stencil.base == moved);
			ranges.denied = moved;
			assert(inspect(290) == A::OwnerRejected && report.gpuAddress == moved);
			ranges = {};
		} else
			assert(inspect(290) != A::Success);
		words[i] ^= 1;
	}
	uint32_t saved[6];
	memcpy(saved, words + 248, sizeof(saved));
	memcpy(words + 248, words + 938, sizeof(saved));
	assert(inspect(254) == A::Success && prefix.flush == 248 && prefix.next == 254
		&& !prefix.transition.pair.stencil.bytes);
	memcpy(words + 248, saved, sizeof(saved));
	A::ClearPairPrefix pair;
	auto inspectPair = [&](size_t n) {
		view.byteCount = n * 4;
		const auto result = A::InspectClearPair(view, check, &ranges, work, temporary,
			&report, mode, scratch, pair);
		assert(!temporary.count && !temporary.sceneDepthClear);
		if (result != A::Success)
			assert(!pair.depth.next && !pair.color && !pair.next && !pair.writes.count);
		return result;
	};
	assert(inspectPair(24046) == A::Success);
	assert(pair.depth.next == 290 && pair.depth.flush == 278 && pair.color == 493
		&& pair.restore == 500 && pair.next == 536 && pair.writes.count == 6
		&& pair.writes.address == scratch);
	const size_t sites[] = {43, 237, 274, 280, 489, 526};
	for (size_t j = 0; j < 6; ++j) {
		const auto& loc = pair.writes.destinations[j];
		assert(loc.valid && !loc.segmentIndex && loc.dwordOffset == sites[j]);
	}
	for (size_t n = 0; n < 536; ++n)
		assert(inspectPair(n) != A::Success);
	assert(inspectPair(536) == A::Success);
	for (size_t i = 463; i < 536; ++i) {
		for (unsigned bit = 0; bit < 32; ++bit) {
			words[i] ^= 1u << bit;
			assert(inspectPair(536) != A::Success);
			words[i] ^= 1u << bit;
		}
	}
	assert(inspectPair(536) == A::Success);
	A::FirstPassPrefix pass;
	auto initialPass = [&](size_t n) {
		view.byteCount = n * 4;
		const auto status = A::InspectFirstPass(view, check, &ranges, work, temporary,
			&report, mode, scratch, pass);
		assert(!temporary.count && !temporary.sceneDepthClear);
		if (status != A::Success)
			assert(!pass.clears.depth.next && !pass.pixelInputs && !pass.primitive
				&& !pass.constants && !pass.next && !pass.writes.count);
		return status;
	};
	assert(initialPass(24046) == A::Success);
	assert(pass.primitive == 715 && pass.pixelInputs == 620 && pass.flush == 725
		&& pass.next == 737 && pass.writes.count == 7 && pass.writes.destinations[6].dwordOffset == 727
		&& pass.vertexKernel == 0x4e40 && pass.pixelKernel == 0x5040
		&& pass.constants == 0x3c005c2c0ull);
	for (size_t n = 536; n < 737; ++n)
		assert(initialPass(n) != A::Success);
	assert(initialPass(737) == A::Success);
	ranges.denied = pass.constants;
	assert(initialPass(737) == A::OwnerRejected && report.gpuAddress == ranges.denied);
	ranges = {};
	words[614] ^= 1u << 11;
	assert(initialPass(737) != A::Success);
	words[614] ^= 1u << 11;
	const size_t changed[] = {615, 638, 717, 719, 720};
	for (size_t pos : changed) {
		words[pos] ^= 1;
		assert(initialPass(737) != A::Success);
		words[pos] ^= 1;
	}
	const size_t packets[] = {620, 621, 725, 726, 727, 728, 729, 730, 731, 732, 733, 734, 735, 736};
	for (size_t pos : packets) {
		for (unsigned bit = 0; bit < 32; ++bit) {
			words[pos] ^= 1u << bit;
			assert(initialPass(737) != A::Success);
			words[pos] ^= 1u << bit;
		}
	}
	assert(initialPass(737) == A::Success);
	A::SecondClearPrefix both;
	auto inspectBoth = [&](size_t n) {
		view.byteCount = n * 4;
		const auto status = A::InspectSecondClears(view, check, &ranges, work, temporary,
			&report, mode, scratch, both);
		assert(!temporary.count && !temporary.sceneDepthClear && !temporary.twoPass);
		if (status != A::Success)
			assert(!both.first.next && !both.second.depth.next && !both.second.next
				&& !both.second.writes.count && !both.attachments.stencil.bytes);
		return status;
	};
	assert(inspectBoth(24046) == A::Success && report.dwordOffset == 1190);
	const auto& b = both.second;
	assert(both.first.next == 737 && b.depth.setup == 901 && b.depth.primitive == 931
		&& b.depth.flush == 938 && b.depth.next == 944 && !b.depth.transition.pair.stencil.bytes
		&& b.color == 1147 && b.restore == 1154 && b.next == 1190 && b.writes.count == 11);
	const size_t allSites[] = {43, 237, 274, 280, 489, 526, 727, 927, 940, 1143, 1180};
	for (size_t i = 0; i < b.writes.count; ++i)
		assert(b.writes.destinations[i].dwordOffset == allSites[i]);
	for (size_t n = 737; n < 1190; ++n)
		assert(inspectBoth(n) != A::Success);
	assert(inspectBoth(1190) == A::Success);
	const uint64_t planes[] = {0xeffeffc50000ull, 0xeffeffc90000ull};
	for (auto addr : planes) {
		ranges.denied = addr;
		assert(inspectBoth(1190) == A::OwnerRejected && report.gpuAddress == addr);
		ranges = {};
		view.sourceGpuAddress = addr;
		assert(inspectBoth(1190) == A::OverlappingSourceRange);
		view.sourceGpuAddress = 0x100000;
	}
	for (size_t pos = 938; pos < 1190; ++pos) {
		if (pos >= 944 && pos < 1154)
			continue;
		for (unsigned bit = 0; bit < 32; ++bit) {
			words[pos] ^= 1u << bit;
			assert(inspectBoth(1190) != A::Success);
			words[pos] ^= 1u << bit;
		}
	}
	const size_t colorSites[] = {461, 1115};
	for (auto site : colorSites) {
		uint32_t savedTable[2] = {words[site], words[site + 1]};
		words[site + 1] = words[site == 461 ? 210 : 900];
		assert(inspectBoth(1190) == A::IncompleteState);
		const size_t tail = (1190 - site - 2) * sizeof(uint32_t);
		memmove(words + site, words + site + 2, tail);
		assert(inspectBoth(1188) == A::IncompleteState);
		memmove(words + site + 2, words + site, tail);
		memcpy(words + site, savedTable, sizeof(savedTable));
	}
	// A separately placed first stencil can alias the second depth.
	const auto savedStencil = words[258];
	words[258] = words[903];
	assert(inspectBoth(1190) == A::OverlappingSourceRange);
	words[258] = savedStencil;
	// Keep the second pair internally consistent but alias the first S8.
	words[903] = words[1156] = words[258];
	words[1164] = words[258] + 262144;
	assert(inspectBoth(1190) == A::OverlappingSourceRange);
	words[903] = words[1156] = uint32_t(planes[0]);
	words[1164] = uint32_t(planes[1]);
	assert(inspectBoth(1190) == A::Success);
	A::IndexedSetup setup;
	auto inspectSetup = [&](size_t n) {
		view.byteCount = n * 4;
		const auto status = A::InspectIndexedSetup(view, check, &ranges, work, temporary,
			&report, mode, scratch, setup);
		assert(!temporary.count && !temporary.sceneDepthClear && !temporary.twoPass);
		if (status != A::Success)
			assert(!setup.clears.first.next && !setup.clears.second.next && !setup.index.valid
				&& !setup.vertex.byteSize && !setup.pixelInputs && !setup.next);
		return status;
	};
	assert(inspectSetup(24046) == A::Success && report.dwordOffset == 1361);
	assert(setup.vertex.pointerLocation.dwordOffset == 1192 && setup.vertex.byteSize == 64
		&& setup.index.addressLocation.dwordOffset == 1352 && setup.index.buffer.indexSize == 4
		&& setup.index.buffer.byteSize == 24 && setup.vertexKernel == 0x200
		&& setup.pixelKernel == 0x380 && setup.pixelInputs == 1276 && setup.next == 1361);
	const uint64_t addresses[] = {setup.vertex.gpuAddress, setup.index.buffer.gpuAddress};
	for (auto addr : addresses) {
		ranges.denied = addr;
		assert(inspectSetup(1361) == A::OwnerRejected && report.gpuAddress == addr);
		ranges = {};
		view.sourceGpuAddress = addr;
		assert(inspectSetup(1361) == A::OverlappingSourceRange);
		view.sourceGpuAddress = 0x100000;
	}
	ranges = {};
	for (size_t n = 1190; n < 1361; ++n)
		assert(inspectSetup(n) != A::Success);
	const size_t edits[] = {1191, 1194, 1277, 1292, 1294, 1297, 1354};
	for (auto pos : edits) {
		words[pos] ^= 1;
		assert(inspectSetup(1361) != A::Success);
		words[pos] ^= 1;
	}
	words[1294] ^= 3u << 16;
	assert(inspectSetup(1361) != A::Success);
	words[1294] ^= 3u << 16;
	words[1295] ^= 1u << 16;
	assert(inspectSetup(1361) != A::Success);
	words[1295] ^= 1u << 16;
	words[1352] = words[1192];
	assert(inspectSetup(1361) == A::InvalidGeometry);
	words[1352] = uint32_t(addresses[1]);
	assert(inspectSetup(1361) == A::Success);
	// Scratch sites are finalized at the second rebind. Never discard a
	// later post-sync destination while advancing to the indexed setup.
	uint32_t tailWords[6];
	memcpy(tailWords, words + 1361, sizeof(tailWords));
	memmove(words + 1196, words + 1190, (1361 - 1190) * 4);
	memcpy(words + 1190, words + 1178, sizeof(tailWords));
	assert(inspectSetup(1367) == A::UnsupportedPacket && report.dwordOffset == 1190);
	memmove(words + 1190, words + 1196, (1361 - 1190) * 4);
	memcpy(words + 1361, tailWords, sizeof(tailWords));
	assert(inspectSetup(24046) == A::Success);
	puts("PASS indexed setup DW1190 through DW1360, 64-byte vertex and 24-byte index bindings");
	puts("PASS second clears DW931/1147, immediate flush DW938, stencil DW1154, next DW1190");
	puts("PASS driver first pass DW715, flush DW725 and invalidate DW731, next DW737");
	puts("PASS driver color clear DW493, null restore DW500, six scratch writes, 2336 mutations");
	puts("PASS driver clear prefix DW241, delayed flush DW278, next DW290, three owner denials");
}


int
main(int argc, char** argv)
{
	assert(argc == 2);
	FILE* f = fopen(argv[1], "rb");
	assert(f != NULL && fread(words, 1, sizeof(words), f) == sizeof(words));
	assert(fgetc(f) == EOF && !ferror(f));
	fclose(f);
	CheckPrefix();
	CheckPairs();
	CheckTransitions();
	CheckRelocation(248);
	CheckRelocation(1154);
	Check(211, 248, R::AfterDepthClear, 0xeffeffc00000ull, 42);
	Check(901, 1154, R::AfterColorClear, 0xeffeffc50000ull, 36);
	R::Result out;
	assert(!R::Decode(words, 24046, 211, 1154, R::AfterColorClear, scratch, out));

	// Relocate both depth references and the attached stencil to low VA.
	words[213] = words[250] = 0x400000;
	words[258] = 0x440000;
	words[214] = words[251] = words[259] = 0;
	assert(R::Decode(words, 24046, 211, 248, R::AfterDepthClear, scratch, out));
	assert(out.stencil.base == 0x440000);
	words[237] = words[274] = words[280] = 0x440000;
	words[238] = words[275] = words[281] = 0;
	assert(!R::Decode(words, 24046, 211, 248, R::AfterDepthClear, 0x440000, out));
	puts("PASS relocated pair and scratch overlap rejection");
}
