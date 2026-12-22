// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "IntelN100Gen12TransferDescriptors.h"
#include "IntelN100Gen12TransferPayload.h"
#include "IntelN100Gen12TransferImage.h"
#include "intel_n100_fake_vm_backend.h"
#include "intel_n100_rm001_v62_shader_fixture.h"

using D = IntelN100Gen12TransferDescriptors;
using Binding = IntelN100Gen12TransferPayload<128>::Binding;

static uint8_t surface[20480], dynamic[16384];
static const D::Heaps heaps = {surface, sizeof(surface), dynamic, sizeof(dynamic), 4096, 8192};

struct Owner {
	uint64_t handle, allocationBase, allocationBytes, offset, requestedBytes;
	bool clientOwned;
	uint64_t requestedAddress;
};

static Owner
Range(uint64_t handle, uint64_t base, size_t size, size_t offset, size_t bytes)
{
	return {handle, base, size, offset, bytes, true, base + offset};
}

static void
CheckPlan(const D::Frozen& base, const D::Frozen& mip)
{
	auto src = Range(105, 0xeffefd600000, 8388608, 0, 256);
	auto dst = Range(108, 0xeffefcc00000, 1048576, 0, 4096);
	for (int change = 0; change < 6; change++) {
		auto a = src;
		auto b = dst;
		switch (change) {
			case 1: a.offset += 4; a.requestedAddress += 4; break;
			case 2: b.offset += 4096; b.requestedAddress += 4096; break;
			case 3: a.requestedBytes--; break;
			case 4: b.requestedBytes--; break;
			case 5: b.requestedBytes += 4096; break;
		}
		IntelN100Gen12TransferRanges<4> ranges;
		assert(ranges.Append(0, 0, a, b));
		assert(ranges.Append(1, 1, a, b));
		IntelN100Gen12TransferLayout<4> layout;
		assert(layout.Build(ranges));
		assert(D::MatchesPlan(0, base, layout) == (change == 0 || change == 5));
		assert(D::MatchesPlan(1, mip, layout) == (change == 0 || change == 1 || change == 3));
		assert(!D::MatchesPlan(2, mip, layout));
		assert(!D::MatchesPlan(0, mip, layout));
		assert(!D::MatchesPlan(1, base, layout));
	}
}

static void
Reject(size_t draw, const D::Frozen& inputs, const Binding& binding, const D::Heaps& h)
{
	uint8_t oldSurface[sizeof(surface)], oldDynamic[sizeof(dynamic)];
	memcpy(oldSurface, surface, sizeof(surface));
	memcpy(oldDynamic, dynamic, sizeof(dynamic));
	assert(!D::Write(draw, inputs, binding, h));
	assert(!D::Verify(draw, inputs, binding, h));
	assert(memcmp(oldSurface, surface, sizeof(surface)) == 0);
	assert(memcmp(oldDynamic, dynamic, sizeof(dynamic)) == 0);
}

static void
Corrupt(size_t draw, const D::Frozen& f, const Binding& b, uint8_t* slot, size_t bytes)
{
	for (size_t i = 0; i < bytes; ++i) {
		slot[i] ^= 0x80;
		assert(!D::Verify(draw, f, b, heaps));
		slot[i] ^= 0x80;
	}
	assert(D::Verify(draw, f, b, heaps));
}

static void
CheckRgbaUpload()
{
	D::Frozen base = {
		{0x231db000, 0xe000000d, 0x180064, 511, 0, 0x700, 0, 0x9770000, 0x100000},
		{0x231d4000, 0xe0000007, 0x180064, 403, 0, 0x100, 0, 0x9770000, 0x200000},
		{0x24000, 0, 64, 0x7e492}, {}};
	const Binding binding = {0x300000, 0x400000, 0};
	assert(D::Write(0, base, binding, heaps) && D::Verify(0, base, binding, heaps));
	for (unsigned change = 0; change < 3; ++change) {
		auto src = Range(1, 0x200000, 12288, 0, 10100 - (change == 1));
		auto dst = Range(2, 0x100000, 28672, 0, 28672 - 4096 * (change == 2));
		IntelN100Gen12TransferRanges<8> ranges;
		for (unsigned level = 0; level < 7; ++level)
			assert(ranges.Append(level, level, src, dst));
		IntelN100Gen12TransferLayout<8> layout;
		assert(layout.Build(ranges));
		assert(D::MatchesPlan(0, base, layout) == (change == 0));
	}
	base.sampled[3]++;
	Reject(0, base, binding, heaps);
	base.sampled[3]--;
	base.sampled[8] = base.target[8] + 4096;
	Reject(0, base, binding, heaps);
}


static void
CheckImageDataFailures(const D::Frozen& pair)
{
	using Image = IntelN100Gen12TransferImage;
	static SizedFakeVmBackend<2> backend;
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	const auto source = Range(1, UINT64_C(0xeffefd600000), 4096, 0, 256);
	const auto target = Range(2, UINT64_C(0xeffefcc00000), 4096, 0, 4096);
	assert(vm.Bind(source.handle, backend.backingPages[0], source.allocationBase,
		source.allocationBytes, 3, false));
	assert(vm.Bind(target.handle, backend.backingPages[1], target.allocationBase,
		target.allocationBytes, 3, true));
	uint64_t root = 0, lease = 0;
	assert(vm.AcquireRoot(root, lease));
	Image::Payload::Ranges ranges;
	assert(ranges.Append(0, 0, source, target));
	static Image::Payload payload;
	assert(payload.Plan(vm, lease, ranges));
	static Image::State state;
	IntelN100Gen12TransferVertices vertices = {};
	struct {
		uint8_t viewport[8], color[24], blend[68];
	} indirect = {};
	assert(state.Append(0, vertices, indirect, kN100V62CopyFragment,
		sizeof(kN100V62CopyFragment), false));
	alignas(4096) static uint8_t storage[128 * 1024];
	Image image;
	assert(image.Plan(4096, state, payload, sizeof(storage)));
	constexpr uint64_t gpu = 0x40000000;
	const size_t bytes = image.imageMappingBytes;
	assert(image.BuildData(vm, lease, ranges, payload, state, &pair, gpu, storage, bytes));
	Image::VerifyFailure failure;
	auto reject = [&](const D::Frozen* input, size_t capacity, const char* reason, size_t draw) {
		assert(!image.VerifyData(payload, state, input, gpu, storage, capacity, &failure));
		assert(failure.reason != NULL && strcmp(failure.reason, reason) == 0
			&& failure.drawOrdinal == draw);
	};
	reject(NULL, bytes, "missing-pairs", 0);
	reject(&pair, bytes - 1, "image-layout", 0);
	storage[image.spans[Image::Dynamic].imageOffset] ^= 1;
	reject(&pair, bytes, "state-heaps", 0);
	storage[image.spans[Image::Dynamic].imageOffset] ^= 1;
	storage[image.spans[Image::Instruction].imageOffset] ^= 1;
	reject(&pair, bytes, "state-heaps", 0);
	storage[image.spans[Image::Instruction].imageOffset] ^= 1;
	auto mismatched = pair;
	mismatched.sampled[8] += 16;
	reject(&mismatched, bytes, "descriptor-plan", 1);
	storage[image.spans[Image::Surface].imageOffset] ^= 1;
	reject(&pair, bytes, "descriptor-copy", 1);
	storage[image.spans[Image::Surface].imageOffset] ^= 1;
	assert(image.VerifyData(payload, state, &pair, gpu, storage, bytes, &failure));
	assert(failure.reason == NULL && failure.drawOrdinal == 0);
	payload.DiscardCapture();
	reject(&pair, bytes, "payload-binding", 1);
	assert(vm.ReleaseRoot(lease, true) && vm.Unbind(source.handle, false)
		&& vm.Unbind(target.handle, false) && vm.Release());
	puts("PASS transfer image verification reasons and draw ordinals");
}


int
main(int argc, char** argv)
{
	CheckRgbaUpload();
	const D::Frozen base = {
		{0x20097000, 0xe0000002, 0x70001, 127, 0, 0x100, 0, 0x9770000, 0xfcc00000, 0xffffeffe},
		{0x20094000, 0xe0000002, 0x70001, 31, 0, 0x100, 0, 0x9770000, 0xfd600000, 0xffffeffe},
		{0x24000, 0, 64, 0x7e492}, {1, 2, 3, 4}};
	const D::Frozen mip = {
		{0x231db000, 0xe0000004, 0x70007, 127, 0, 0x411, 0, 0x9770000, 0xfcc00000, 0xffffeffe},
		{0x231db000, 0xe0000004, 0x70007, 127, 0, 0x400, 0, 0x9770000, 0xfcc00000, 0xffffeffe},
		{0x24000, 0, 0, 0x7e492}, {}};
	CheckPlan(base, mip);
	CheckImageDataFailures(base);
	const Binding a = {0x100300, 0x200000, 0};
	const Binding b = {a.target, a.target, 1};
	memset(dynamic, 0xa5, sizeof(dynamic));
	memset(surface, 0xa5, sizeof(surface));
	assert(D::Write(0, base, a, heaps));
	assert(D::Write(1, mip, b, heaps));
	assert(D::Write(127, mip, b, heaps));
	assert(D::Verify(127, mip, b, heaps));
	assert(D::Verify(1, mip, b, heaps));
	assert(D::Verify(0, base, a, heaps));
	assert(dynamic[4095] == 0xa5 && surface[64] == 0xa5 && surface[4352] == 0xa5);
	Corrupt(0, base, a, surface, 32);
	Corrupt(0, base, a, surface + 4096, 128);
	Corrupt(0, base, a, dynamic + 4096, 32);
	Corrupt(0, base, a, dynamic + 8192, 64);
	Corrupt(1, mip, b, surface + 4224, 128);
	assert(!D::Verify(0, base, Binding{a.sampled + 4, a.target, 0}, heaps));
	// A last-table write must leave even the first surface pair intact.
	static uint8_t largeSurface[1024 * 160], largeDynamic[1024 * (384 + 96)];
	D::Heaps large = {largeSurface, sizeof(largeSurface), largeDynamic,
		sizeof(largeDynamic), 1024 * 384, 1024 * (384 + 32), D::Slots(129)};
	for (size_t i = 0; i < 1024; i++)
		assert(D::Write(i, i % 2 ? mip : base, i % 2 ? b : a, large));
	for (size_t i = 0; i < 1024; i++)
		assert(D::Verify(i, i % 2 ? mip : base, i % 2 ? b : a, large));
	assert(!D::Write(1024, base, a, large));
	large.slots--;
	assert(!D::Write(0, base, a, large));
	large.slots++;
	large.surfaceBytes--;
	assert(!D::Write(1023, mip, b, large));
	large.surfaceBytes++;
	large.borderBase -= 64;
	assert(!D::Write(1023, mip, b, large));
	Reject(128, base, a, heaps);
	Reject(SIZE_MAX, base, a, heaps);
	Reject(1, mip, a, heaps);
	Reject(1, mip, {a.sampled, a.target, 1}, heaps);
	Reject(1, mip, {a.target, a.target, 2}, heaps);
	Reject(0, base, {a.target + 32, a.target, 0}, heaps);
	Reject(0, base, {a.sampled, a.target + 4, 0}, heaps);
	Reject(0, base, {a.sampled + 1, a.target, 0}, heaps);
	Reject(0, base, {UINT64_C(0xfffffffffffc), a.target, 0}, heaps);
	Reject(0, base, {a.sampled, UINT64_C(1) << 48, 0}, heaps);
	D::Frozen bad = base;
	bad.sampler[2] |= 1;
	Reject(0, bad, a, heaps);
	bad = base;
	bad.sampled[2]++;
	Reject(0, bad, a, heaps);
	bad = mip;
	bad.sampled[8] -= 4096;
	Reject(1, bad, b, heaps);
	auto h = heaps;
	h.surfaceBytes--;
	Reject(127, mip, b, h);
	h = heaps;
	h.dynamicBytes--;
	Reject(127, mip, b, h);
	h = heaps;
	h.samplerBase = h.borderBase - 32;
	Reject(0, base, a, h);
	h = heaps;
	h.borderBase = UINT32_MAX - 63;
	Reject(127, mip, b, h);
	h = heaps;
	h.dynamic = surface + 4096;
	Reject(0, base, a, h);
	h = heaps;
	h.surface = NULL;
	Reject(0, base, a, h);
	puts("PASS descriptor slots, relocation, corruption and atomic rejection");
	if (argc == 1)
		return 0;

	// Optional replay: original target, sampled and sampler records per draw.
	// Border contents and private payload addresses are modeled on the host.
	FILE* in = fopen(argv[1], "rb");
	assert(in != NULL);
	D::Frozen frozen[104] = {};
	Binding bindings[104] = {};
	for (auto& f : frozen) {
		assert(fread(f.target, 1, 64, in) == 64);
		assert(fread(f.sampled, 1, 64, in) == 64);
		assert(fread(f.sampler, 1, 16, in) == 16);
	}
	assert(fgetc(in) == EOF && !ferror(in));
	fclose(in);
	// Use the observed source offsets and the tile envelopes of the J run.
	// These modeled ranges have no live client ownership on the host.
	IntelN100Gen12TransferRanges<128> ranges;
	Owner read = {}, write = {};
	for (size_t i = 0; i < 104; ++i) {
		const auto& f = frozen[i];
		const size_t level = f.target[5] & 15;
		if (level == 0) {
			const size_t length = (f.sampled[3] + 1) * ((f.sampled[2] >> 16) + 1);
			read = Range(105, 0xeffefd600000, 8388608, f.sampled[8] - 0xfd600000, length);
			const size_t bytes = i < 12 ? 4096 : i == 12 ? 94208 : i < 95 ? 8192 : 475136;
			write = Range(108, 0xeffefcc00000, 1048576, f.target[8] - 0xfcc00000, bytes);
		}
		assert(ranges.Append(i, level, read, write));
	}
	IntelN100Gen12TransferLayout<128> plan;
	assert(plan.Build(ranges));
	assert(plan.ImageCount() == 20 && plan.StorageRequired() == 273 * 4096);
	for (size_t i = 0; i < 104; ++i) {
		assert(D::MatchesPlan(i, frozen[i], plan));
		assert(!D::MatchesPlan(i, frozen[(i + 4) % 104], plan));
	}
	for (unsigned high = 0; high <= 1; high++) {
		unsigned uploads = 0;
		uint64_t target = 0;
		for (size_t i = 0; i < 104; i++) {
			const auto& f = frozen[i];
			const size_t level = f.target[5] & 15;
			const uint64_t heap = (uint64_t(high) << 47) + 0x100000000;
			if (level == 0)
				target = heap + (++uploads * 0x100000);
			const uint64_t source = level ? target : heap + (f.sampled[8] & 0xfffff);
			bindings[i] = {source, target, level};
			assert(D::Write(i, f, bindings[i], heaps));
		}
		assert(uploads == 20);
		for (size_t i = 0; i < 104; i++)
			assert(D::Verify(i, frozen[i], bindings[i], heaps));
	}
	puts("PASS 104 J pairs, 20 uploads, 84 mip transitions, both GPU address halves");
	return 0;
}
