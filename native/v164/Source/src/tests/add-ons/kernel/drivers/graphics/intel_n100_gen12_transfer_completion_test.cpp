// SPDX-License-Identifier: MIT
#include <assert.h>
#include "render/RenderQueueStartup.h"
#include <stdint.h>
#include <initializer_list>
#include <string.h>
#include <type_traits>

#include <IntelN100Gen12TransferCompletion.h>
#include "intel_n100_fake_vm_backend.h"

using Completion = IntelN100Gen12TransferCompletion<8, 4>;
using Payload = IntelN100Gen12TransferPayload<8>;
using Vm = IntelN100ClientVm;

static_assert(!std::is_copy_constructible<Completion>::value, "single writeback");
static_assert(!std::is_copy_assignable<Completion>::value, "single writeback");
static_assert(!std::is_move_constructible<Completion>::value, "stable identity");
static_assert(!std::is_move_assignable<Completion>::value, "stable identity");

struct Owner {
	uint64_t handle;
	bool clientOwned;
	uint64_t allocationBase;
	uint64_t allocationBytes;
	uint64_t requestedAddress;
	size_t requestedBytes;
	uint64_t offset;
};

struct Fixture {
	FakeVmBackend backend;
	Vm vm;
	uint64_t lease;
	Payload payload;
	uint8_t backing[4 * 4096];
	Completion::Identity id;
	Completion::WritebackEvidence evidence = {703, true, true, true};

	Fixture()
	{
		assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
		assert(vm.Bind(60, backend.backingPages[0], 0x870000, 4096, 3, false));
		assert(vm.Bind(61, backend.backingPages[1], 0x880000, 16384, 3, true));
		assert(vm.Bind(62, backend.backingPages[5], 0x890000, 4096, 3, false));
		for (unsigned i = 1; i <= 4; i++)
			memset(backend.backingPages[i], 0x5a, 4096);
		uint64_t root;
		assert(vm.AcquireRoot(root, lease));
		id = {&vm, lease, 11, 23, UINT64_C(0x100000013), 703, 991};
		assert(Capture());
	}

	bool Capture(bool readonly = false, bool overlap = false, bool mismatch = false)
	{
		Payload::Ranges ranges;
		Owner source = {60, true, 0x870000, 4096, 0x870020, 32, 32};
		for (size_t i = 0; i < 3; ++i) {
			const size_t offset = i == 2 ? 3 * 4096 + 64 : i * 4096;
			Owner target = {61, true, 0x880000, 16384, 0x880000 + offset,
				i == 2 ? size_t(32) : size_t(4096), offset};
			if (readonly && i == 0)
				target = {62, true, 0x890000, 4096, 0x890100, 32, 256};
			if (mismatch)
				target.handle = 63;
			if (overlap && i == 1) {
				target.offset = 2048;
				target.requestedAddress = 0x880800;
			}
			if (!ranges.Append(i, 0, source, target))
				return false;
		}
		return payload.Capture(vm, lease, ranges, backing, sizeof(backing));
	}

	bool Prepare(Completion& c)
	{
		const bool ok = c.PrepareCaptured(vm, lease, payload, backing, sizeof(backing));
		const auto startup = RenderQueueStartup::ForRetained(c);
		assert(!startup.depth && !startup.push);
		return ok;
	}

	void Publish()
	{
		assert(vm.BeginRootPublication(lease));
		assert(vm.ConfirmRootPublished(lease));
	}

	void Finish()
	{
		assert(vm.Unbind(62, false));
		assert(vm.Unbind(61, true) && vm.Unbind(60, false));
		assert(vm.Release() && backend.PinnedCount() == 0);
	}
};

static void
TestCompletion()
{
	Fixture origin, other;
	Completion c, duplicate;
	assert(origin.lease == other.lease);
	auto checkStartup = [&](bool prepared) {
		RenderQueueStartup startup = {true, true};
		assert(!RenderQueueStartup::SelectRetained(c, true, startup));
		assert(!startup.depth && !startup.push);
		startup = {true, true};
		assert(RenderQueueStartup::SelectRetained(c, false, startup) == prepared);
		assert(!startup.depth && !startup.push);
	};
	checkStartup(false);
	assert(origin.Prepare(c) && origin.Prepare(duplicate));
	checkStartup(true);
	assert(c.ImageCount() == 3 && c.OutputCount() == 2);
	assert(c.Outputs()[0].gpuAddress == 0x880000 && c.Outputs()[0].length == 8192);
	assert(c.Outputs()[0].ownerBytes == origin.backing + 4096);
	assert(c.Outputs()[1].gpuAddress == 0x883040 && c.Outputs()[1].length == 32);
	assert(c.Outputs()[1].ownerBytes == origin.backing + 3 * 4096 + 64);
	const auto id = origin.id;
	const auto evidence = origin.evidence;
	assert(!c.Arm(other.id));
	assert(c.Arm(id) && !c.Arm(id) && !duplicate.Arm(id));
	checkStartup(false);
	assert(!c.WriteBack(id, evidence));
	assert(origin.vm.BeginRootPublication(origin.lease));
	assert(!c.CancelBeforeSubmit() && !duplicate.CancelBeforeSubmit());
	assert(!c.WriteBack(id, evidence));
	assert(origin.vm.ConfirmRootPublished(origin.lease));
	other.Publish();
	assert(!c.CancelBeforeSubmit());
	assert(!c.WriteBack(other.id, evidence));
	for (unsigned i = 0; i < 6; i++) {
		auto bad = id;
		switch (i) {
			case 0: bad.lease++; break;
			case 1: bad.queueHandle++; break;
			case 2: bad.ticket++; break;
			case 3: bad.queueSequence -= UINT64_C(1) << 32; break;
			case 4: bad.sequence++; break;
			case 5: bad.nonce++; break;
		}
		assert(!c.WriteBack(bad, evidence));
	}
	for (unsigned i = 0; i < 4; i++) {
		auto bad = evidence;
		switch (i) {
			case 0: bad.sequence++; break;
			case 1: bad.clientSwitchedAway = false; break;
			case 2: bad.retireCookieMatched = false; break;
			case 3: bad.engineIdleAndErrorClear = false; break;
		}
		assert(!c.WriteBack(id, bad));
	}

	memset(origin.backing + 4096, 0x39, 3 * 4096);
	assert(c.WriteBack(id, evidence));
	assert(!duplicate.WriteBack(id, evidence));
	memset(origin.backing + 4096, 0, 3 * 4096);
	assert(!c.WriteBack(id, evidence));
	for (unsigned i = 0; i < 16384; i++) {
		const bool changed = i < 8192 || (i >= 0x3040 && i < 0x3060);
		assert(origin.backend.backingPages[1 + i / 4096][i % 4096]
			== (changed ? 0x39 : 0x5a));
		assert(other.backend.backingPages[1 + i / 4096][i % 4096] == 0x5a);
	}
	assert(!c.ConfirmRetired(id, true, true));
	assert(!origin.vm.ReleaseRoot(origin.lease, true));
	assert(origin.vm.ConfirmRootRetired(origin.lease));
	assert(!c.ConfirmRetired(id, false, true));
	assert(!c.ConfirmRetired(id, true, false));
	assert(!c.ConfirmRetired(other.id, true, true));
	assert(c.ConfirmRetired(id, true, true));
	assert(!c.AccountTerminal(id));
	assert(!origin.vm.ReleaseRoot(origin.lease, false));
	assert(!c.AccountTerminal(id));
	assert(origin.vm.ReleaseRoot(origin.lease, true));
	assert(!c.AccountTerminal(other.id));
	assert(c.AccountTerminal(id) && !c.AccountTerminal(id));
	assert(c.OutputCount() == 0 && c.ImageCount() == 0);
	assert(c.CurrentStage() == Completion::Terminal && !c.CancelBeforeSubmit());
	checkStartup(false);
	assert(other.vm.ConfirmRootRetired(other.lease));
	assert(other.vm.ReleaseRoot(other.lease, true));
	origin.Finish();
	other.Finish();
}

static void
TestNoStoreCancellation()
{
	Fixture f;
	Completion cancelled, armed;
	assert(f.Prepare(cancelled) && cancelled.CancelBeforeSubmit());
	assert(cancelled.OutputCount() == 0 && !cancelled.Arm(f.id));
	assert(f.Prepare(armed) && armed.Arm(f.id));
	assert(f.vm.BeginRootPublication(f.lease));
	assert(!armed.CancelBeforeSubmit());
	assert(!f.vm.ReleaseRoot(f.lease, true));
	assert(f.vm.CancelRootPublication(f.lease));
	assert(armed.CancelBeforeSubmit());
	assert(!armed.Arm(f.id) && !armed.AccountTerminal(f.id));
	assert(f.vm.ReleaseRoot(f.lease, true));
	f.Finish();
}

static void
TestCaptureIdentity()
{
	Fixture f;
	Completion c;
	Vm otherVm;
	uint8_t other[sizeof(f.backing)] = {};
	assert(!c.PrepareCaptured(f.vm, f.lease, f.payload, other, sizeof(other)));
	assert(!c.PrepareCaptured(f.vm, f.lease, f.payload, f.backing + 1, sizeof(other)));
	assert(!c.PrepareCaptured(f.vm, f.lease, f.payload, f.backing, sizeof(other) - 1));
	assert(!c.PrepareCaptured(f.vm, f.lease, f.payload, f.backing, sizeof(other) + 1));
	assert(!c.PrepareCaptured(f.vm, f.lease + 1, f.payload, f.backing, sizeof(other)));
	assert(!c.PrepareCaptured(otherVm, f.lease, f.payload, f.backing, sizeof(other)));
	assert(c.CurrentStage() == Completion::Empty);
	IntelN100Gen12TransferCompletion<8, 1> limited;
	assert(!limited.PrepareCaptured(f.vm, f.lease, f.payload, f.backing, sizeof(other)));
	assert(limited.ImageCount() == 0 && limited.OutputCount() == 0);
	assert(!f.Capture(true));
	assert(!f.Prepare(c));
	assert(!f.Capture(false, true));
	assert(!f.Capture(false, false, true));
	assert(!f.Prepare(c));
	assert(f.vm.ReleaseRoot(f.lease, true));
	f.Finish();
}

static void
TestAmbiguousPublication()
{
	Fixture f;
	Completion c;
	assert(f.Prepare(c) && c.Arm(f.id));
	assert(f.vm.BeginRootPublication(f.lease));
	assert(!c.WriteBack(f.id, f.evidence) && !c.CancelBeforeSubmit());
	assert(!f.vm.ReleaseRoot(f.lease, true));
	assert(!f.vm.Unbind(61, true) && f.backend.PinnedCount() == 6);
	assert(!c.ConfirmRetired(f.id, true, true));
	// Modeled recovery of the VM cannot turn incomplete work into success.
	assert(f.vm.ConfirmRootRetired(f.lease));
	assert(!c.ConfirmRetired(f.id, true, true));
	assert(f.vm.ReleaseRoot(f.lease, true));
	assert(!c.WriteBack(f.id, f.evidence) && !c.AccountTerminal(f.id));
	f.Finish();
}

// Use the frame friend in this test TU only. The real frame builder owns
// image validation. Exercise the same private retention and public lifecycle.
struct XFrameTest {};
template<class> class IntelN100Gen12FrameImage;
template<> class IntelN100Gen12FrameImage<XFrameTest> {
public:
	static bool Prepare(Completion& c, Vm& vm, uint64_t lease, const Owner* images,
		const uint8_t* data, size_t bytes, bool badLast)
	{
		for (size_t i = 0; i < 5; ++i) {
			const auto& a = images[i];
			c.fImages[i] = {a.handle, a.allocationBase, a.allocationBytes,
				a.offset, bytes, data + i * bytes};
		}
		if (badLast)
			++c.fImages[4].handle;
		return c.PrepareRetained(vm, lease, 5);
	}

	static void InvalidateLast(Completion& c) { ++c.fOutputs[4].handle; }
};

static void
TestFiveOutputs(bool failLast)
{
	using Frame = IntelN100Gen12FrameImage<XFrameTest>;
	static_assert(Completion::kMaxOutputsValue == 4 && Vm::kMaxCompletionOutputs == 4,
		"ordinary transfers retain at most four outputs");
	static const size_t plane = 262144;
	static SizedFakeVmBackend<577> backend;
	static uint8_t pixels[5 * plane], expected[576 * 4096];
	memset(backend.backingPages, 0x5a, sizeof(backend.backingPages));
	memset(expected, 0x5a, sizeof(expected));
	Vm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	const uint64_t a = 0xeffeffc00000, b = 0xeffeffa00000, c = 0xeffeffef0000;
	assert(vm.Bind(22, backend.backingPages[0], a, 4 * plane, 3, true));
	assert(vm.Bind(25, backend.backingPages[256], b, 4 * plane, 3, true));
	assert(vm.Bind(20, backend.backingPages[512], c, plane, 3, true));
	assert(vm.Bind(60, backend.backingPages[576], 0x870000, 4096, 3, false));
	const Owner images[] = {
		{22, true, a, 4 * plane, a, plane, 0},
		{22, true, a, 4 * plane, a + 0x50000, plane, 0x50000},
		{22, true, a, 4 * plane, a + 0xa0000, plane, 0xa0000},
		{25, true, b, 4 * plane, b, plane, 0},
		{20, true, c, plane, c, plane, 0}
	};
	const size_t offsets[] = {0, 0x50000, 0xa0000, 4 * plane, 8 * plane};
	uint64_t root, lease;
	assert(vm.AcquireRoot(root, lease));
	Payload generic;
	Payload::Ranges ranges;
	const Owner source = {60, true, 0x870000, 4096, 0x870020, 32, 32};
	for (size_t i = 0; i < 5; ++i) {
		assert(ranges.Append(i, 0, source, images[i]));
		memset(pixels + i * plane, 0x30 + i, plane);
		if (!failLast)
			memcpy(expected + offsets[i], pixels + i * plane, plane);
	}
	assert(generic.Plan(vm, lease, ranges));
	const auto n = generic.Planned().StorageRequired();
	auto storage = new uint8_t[n];
	assert(generic.Capture(vm, lease, ranges, storage, n));
	Completion record;
	assert(!record.PrepareCaptured(vm, lease, generic, storage, n));
	delete[] storage;
	assert(!Frame::Prepare(record, vm, lease, images, pixels, plane, true));
	assert(record.CurrentStage() == Completion::Empty && !record.OutputCount());
	assert(Frame::Prepare(record, vm, lease, images, pixels, plane, false));
	assert(record.HasPreparedFrame() && record.OutputCount() == 5 && record.ImageCount() == 5);
	Completion::Identity id = {&vm, lease, 11, 23, 19, 703, 991};
	assert(record.Arm(id) && vm.BeginRootPublication(lease) && vm.ConfirmRootPublished(lease));
	assert(!vm.WriteClientOutputsForCompletion(lease, record.Outputs(), 5));
	assert(!record.WriteBack(id, {703, true, false, true}));
	if (failLast)
		Frame::InvalidateLast(record);
	assert(record.WriteBack(id, {703, true, true, true}) == !failLast);
	assert(record.CurrentStage() == (failLast ? Completion::Faulted : Completion::WritebackComplete));
	assert(!memcmp(backend.backingPages, expected, sizeof(expected)));
	assert(!record.WriteBack(id, {703, true, true, true}) && !record.CancelBeforeSubmit());
	assert(!vm.ReleaseRoot(lease, true) && vm.ConfirmRootRetired(lease));
	assert(record.ConfirmRetired(id, true, true) == !failLast);
	assert(!record.CanAccountTerminal(id) && vm.ReleaseRoot(lease, true));
	assert(record.AccountTerminal(id) == !failLast);
	assert(record.OutputCount() == (failLast ? 5u : 0u));
	assert(vm.Unbind(60, false) && vm.Unbind(20, true) && vm.Unbind(25, true)
		&& vm.Unbind(22, true) && !vm.BindingCount() && !vm.RootLeaseCount() && vm.Release());
	assert(!backend.PinnedCount() && backend.tableAllocations == backend.tableFrees);
}


static void
TestOrderedOutputs(size_t count, bool failLast)
{
	const size_t capacity = 1024;
	assert(count > Vm::kMaxCompletionOutputs && count <= capacity);
	using Ordered = IntelN100Gen12TransferCompletion<capacity, capacity>;
	using Batch = IntelN100Gen12TransferPayload<capacity>;
	const size_t bytes = count * 4096;
	static SizedFakeVmBackend<capacity + 1> backend;
	memset(backend.backingPages, 0x5a, sizeof(backend.backingPages));
	Vm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	assert(vm.Bind(60, backend.backingPages[0], 0x870000, 4096, 3, false));
	assert(vm.Bind(61, backend.backingPages[1], 0x880000, bytes, 3, true));
	uint64_t root, lease;
	assert(vm.AcquireRoot(root, lease));
	Batch payload;
	Batch::Ranges ranges;
	const Owner source = {60, true, 0x870000, 4096, 0x870020, 32, 32};
	for (size_t i = 0; i < count; i++) {
		const size_t offset = 64 + i * 4096;
		const Owner target = {61, true, 0x880000, bytes, 0x880000 + offset, 64, offset};
		assert(ranges.Append(i, 0, source, target));
	}
	assert(payload.Plan(vm, lease, ranges));
	const size_t n = payload.Planned().StorageRequired();
	auto storage = new uint8_t[n];
	assert(payload.Capture(vm, lease, ranges, storage, n));
	using Limited = IntelN100Gen12TransferCompletion<capacity, Vm::kMaxCompletionOutputs>;
	Limited::PrepareFailure failure;
	Limited limited;
	assert(!limited.PrepareCaptured(vm, lease, payload, storage, n, &failure));
	assert(failure.reason && !strcmp(failure.reason, "output-limit"));
	assert(failure.imageOrdinal == Vm::kMaxCompletionOutputs + 1);
	assert(failure.outputsBuilt == Vm::kMaxCompletionOutputs);
	assert(limited.OutputCount() == 0);
	// Capture identity fails before inspecting an image or building outputs.
	assert(!limited.PrepareCaptured(vm, lease + 1, payload, storage, n, &failure));
	assert(failure.reason && !strcmp(failure.reason, "capture"));
	assert(failure.imageOrdinal == 0 && failure.outputsBuilt == 0);
	Ordered record;
	Ordered::PrepareFailure retainedFailure;
	assert(record.PrepareCaptured(vm, lease, payload, storage, n, &retainedFailure));
	assert(retainedFailure.reason == NULL);
	assert(record.OutputCount() == count && !record.IsFrameUpload());
	for (size_t i = 0; i < count; i++) {
		const auto& output = record.Outputs()[i];
		assert(output.gpuAddress == 0x880040 + 4096 * i && output.length == 64);
		memset(const_cast<void*>(output.ownerBytes), 0x70 + i % 128, 64);
	}
	Ordered::Identity id = {&vm, lease, 11, 23, 19, 703, 991};
	assert(record.Arm(id));
	assert(vm.BeginRootPublication(lease) && vm.ConfirmRootPublished(lease));
	assert(!vm.WriteClientOutputsForCompletion(lease, record.Outputs(), count));
	if (failLast)
		const_cast<Vm::CompletionOutput*>(record.Outputs())[count - 1].handle++;
	assert(record.WriteBack(id, {703, true, true, true}) == !failLast);
	for (size_t i = 0; i < bytes; ++i) {
		bool written = !failLast && i % 4096 >= 64 && i % 4096 < 128;
		assert(backend.backingPages[1 + i / 4096][i % 4096]
			== (written ? 0x70 + (i / 4096) % 128 : 0x5a));
	}
	assert(!record.WriteBack(id, {703, true, true, true}));
	assert(vm.ConfirmRootRetired(lease));
	assert(record.ConfirmRetired(id, true, true) == !failLast);
	assert(vm.ReleaseRoot(lease, true));
	assert(record.AccountTerminal(id) == !failLast);
	assert(vm.Unbind(61, true) && vm.Unbind(60, false) && vm.Release());
	delete[] storage;
}

static void
TestDependentCompletion()
{
	Fixture fixture;
	Payload::Ranges ranges;
	const Owner first = {61, true, 0x880000, 16384, 0x880000, 4096, 0};
	const Owner second = {61, true, 0x880000, 16384, 0x881000, 4096, 4096};
	const Owner output = {61, true, 0x880000, 16384, 0x883040, 32, 3 * 4096 + 64};
	const Owner input = {60, true, 0x870000, 4096, 0x870020, 32, 32};
	for (unsigned i = 0; i < input.requestedBytes; ++i)
		fixture.backend.backingPages[0][32 + i] = 0xb0 + i;
	assert(ranges.Append(0, 0, input, first));
	assert(ranges.AppendDependentCopy(1, first, second));
	assert(ranges.AppendDependentCopy(2, second, output));
	uint8_t storage[4 * 4096];
	assert(fixture.payload.Capture(fixture.vm, fixture.lease, ranges, storage, sizeof(storage)));

	const uint64_t base = 0x100000;
	Payload::Binding upload, copy, readback;
	assert(fixture.payload.BindDraw(0, base, upload) && upload.sampled == base + 32);
	assert(fixture.payload.BindDraw(1, base, copy) && copy.sampled == upload.target);
	assert(fixture.payload.BindDraw(2, base, readback) && readback.sampled == copy.target);
	Completion completion;
	assert(completion.PrepareCaptured(fixture.vm, fixture.lease, fixture.payload,
		storage, sizeof(storage)));
	assert(completion.ImageCount() == 3 && completion.OutputCount() == 2);

	assert(completion.Arm(fixture.id));
	fixture.Publish();
	// Emulate the three GPU operations using their relocated bindings.
	// The real completion code must preserve the untouched client gap.
	for (unsigned i = 0; i < output.requestedBytes; ++i)
		storage[upload.target - base + i] = storage[upload.sampled - base + i];
	memcpy(storage + copy.target - base, storage + copy.sampled - base, 32);
	memcpy(storage + readback.target - base, storage + readback.sampled - base, 32);
	assert(!completion.WriteBack(fixture.id, {703, true, false, true}));
	assert(fixture.backend.backingPages[4][64] == 0x5a);
	assert(completion.WriteBack(fixture.id, fixture.evidence));
	assert(!completion.WriteBack(fixture.id, fixture.evidence));
	for (unsigned page = 1; page <= 4; ++page) {
		for (unsigned offset = 0; offset < 4096; ++offset) {
			unsigned expected = 0x5a;
			if (page < 3 && offset < 32)
				expected = 0xb0 + offset;
			if (page == 4 && offset >= 64 && offset < 96)
				expected = 0xb0 + offset - 64;
			assert(fixture.backend.backingPages[page][offset] == expected);
		}
	}
	assert(fixture.vm.ConfirmRootRetired(fixture.lease));
	assert(completion.ConfirmRetired(fixture.id, true, true));
	assert(fixture.vm.ReleaseRoot(fixture.lease, true));
	assert(completion.AccountTerminal(fixture.id));
	fixture.Finish();
}


static void
TestAdjacentFramePlanes(bool failLast)
{
	using Frame = IntelN100Gen12FrameImage<XFrameTest>;
	// Model two depth allocations with stencil gaps, adjacent world and
	// warp colors in one BO and a separately allocated final swap image.
	constexpr size_t plane = 1536 * 256, allocation = 1024 * 1024;
	static SizedFakeVmBackend<864> backend;
	static uint8_t pixels[5 * plane], expected[3 * allocation + plane];
	memset(backend.backingPages, 0x5a, sizeof(backend.backingPages));
	memset(expected, 0x5a, sizeof(expected));
	Vm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	const uint64_t a = 0xeffeffc00000, b = 0xeffeffa00000, c = 0xeffeff800000;
	const uint64_t d = 0xeffeffea0000;
	assert(vm.Bind(22, backend.backingPages[0], a, allocation, 3, true));
	assert(vm.Bind(23, backend.backingPages[256], b, allocation, 3, true));
	assert(vm.Bind(24, backend.backingPages[512], c, allocation, 3, true));
	assert(vm.Bind(20, backend.backingPages[768], d, plane, 3, true));
	Owner images[] = {
		{22, true, a, allocation, a, plane, 0},
		{23, true, b, allocation, b, plane, 0},
		{24, true, c, allocation, c, plane, 0},
		{24, true, c, allocation, c + plane, plane, plane},
		{20, true, d, plane, d, plane, 0}
	};
	uint64_t root, lease;
	assert(vm.AcquireRoot(root, lease));
	Completion record;
	images[3].offset--;
	assert(!Frame::Prepare(record, vm, lease, images, pixels, plane, false));
	assert(record.CurrentStage() == Completion::Empty && !record.OutputCount());
	images[3].offset++;
	assert(Frame::Prepare(record, vm, lease, images, pixels, plane, false));
	assert(record.ImageCount() == 5 && record.OutputCount() == 5);
	const size_t offsets[] = {0, allocation, 2 * allocation, 2 * allocation + plane, 3 * allocation};
	for (size_t i = 0; i < 5; ++i) {
		assert(record.Outputs()[i].length == plane);
		memset(pixels + i * plane, 0x40 + i, plane);
		if (!failLast)
			memcpy(expected + offsets[i], pixels + i * plane, plane);
	}
	Completion::Identity id = {&vm, lease, 11, 23, 19, 703, 991};
	assert(record.Arm(id) && vm.BeginRootPublication(lease) && vm.ConfirmRootPublished(lease));
	if (failLast)
		Frame::InvalidateLast(record);
	assert(record.WriteBack(id, {703, true, true, true}) == !failLast);
	assert(!memcmp(backend.backingPages, expected, sizeof(expected)));
	assert(vm.ConfirmRootRetired(lease));
	assert(record.ConfirmRetired(id, true, true) == !failLast);
	assert(vm.ReleaseRoot(lease, true) && record.AccountTerminal(id) == !failLast);
	assert(vm.Unbind(20, true) && vm.Unbind(24, true) && vm.Unbind(23, true)
		&& vm.Unbind(22, true) && vm.Release());
	assert(!backend.PinnedCount() && backend.tableAllocations == backend.tableFrees);
}


int
main()
{
	for (size_t count : {5u, 8u, 976u, 1024u}) {
		TestOrderedOutputs(count, false);
		TestOrderedOutputs(count, true);
	}
	TestFiveOutputs(false);
	TestFiveOutputs(true);
	TestAdjacentFramePlanes(false);
	TestAdjacentFramePlanes(true);
	TestCompletion();
	TestDependentCompletion();
	TestNoStoreCancellation();
	TestCaptureIdentity();
	TestAmbiguousPublication();
	return 0;
}
