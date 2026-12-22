// SPDX-License-Identifier: MIT

#include <assert.h>

#include "IntelN100Gen12ComputeImage.h"
#include "intel_n100_fake_vm_backend.h"


using Vm = IntelN100ClientVm;
using Image = IntelN100Gen12ComputeImage<Vm, 4>;

static const uint64_t kInput = 0x800000;
static const uint64_t kOutput = 0x900000;
static const size_t kPage = 4096;

static void
AssertPage(const uint8_t* bytes, uint8_t value, size_t count)
{
	for (size_t i = 0; i < count; i++)
		assert(bytes[i] == value);
}


static void
TestPhysicalAlias()
{
	using Backend = SizedFakeVmBackend<2>;
	Backend backing;
	Vm vm;
	auto api = backing.Backend();
	api.pin = [](void* context, void* address, uint64_t& physical) {
		if (!Backend::Pin(context, address, physical))
			return false;
		physical = UINT64_C(0x40000000);
		return true;
	};
	api.unpin = [](void* context, void* address, uint64_t physical, bool written) {
		Backend& backend = *static_cast<Backend*>(context);
		if (address == backend.backingPages[1])
			physical += kPage;
		return Backend::Unpin(context, address, physical, written);
	};
	assert(vm.Initialize(api, IntelN100DirectoryUncached));
	assert(vm.Bind(1, backing.backingPages[0], kInput, kPage, 3, false));
	assert(vm.Bind(2, backing.backingPages[1], kOutput, kPage, 3, true));
	uint64_t root, lease;
	assert(vm.AcquireRoot(root, lease));

	const Image::Access distinctAddresses[] = {{kInput, 32, false}, {kOutput, 32, true}};
	Image image;
	assert(!image.Plan(vm, lease, distinctAddresses, 2, 2 * kPage));
	assert(vm.ReleaseRoot(lease, true));
	assert(vm.Unbind(2, false) && vm.Unbind(1, false));
	assert(vm.Release() && backing.PinnedCount() == 0);
}


int
main()
{
	TestPhysicalAlias();
	SizedFakeVmBackend<8> backend;
	Vm vm;
	assert(vm.Initialize(backend.Backend(), IntelN100DirectoryUncached));
	assert(vm.Bind(1, backend.backingPages[0], kInput, kPage, 3, false));
	assert(vm.Bind(2, backend.backingPages[1], kOutput, kPage * 2, 3, true));
	memset(backend.backingPages[0], 0x12, kPage);
	memset(backend.backingPages[1], 0x34, kPage);
	memset(backend.backingPages[2], 0x56, kPage);
	uint64_t root, lease;
	assert(vm.AcquireRoot(root, lease));

	Image image;
	Image::Access accesses[] = {
		{kInput + 12, 19, false},
		{kOutput + kPage - 14, 32, true}
	};
	assert(!image.Plan(vm, lease + 1, accesses, 2, 3 * kPage));
	assert(!image.Plan(vm, lease, accesses, 2, 3 * kPage - 1));
	const Image::Access rejected[] = {
		{kInput + 18, 2, false},  // Alias first range.
		{kInput + 256, 32, true}, // Read-only VM pages.
		{kOutput + 2 * kPage - 16, 32, true}, // Cross the allocation end.
		{UINT64_C(0xfffffffffffc), 8, false}, // Cross 48-bit extent.
	};
	for (const auto& range : rejected) {
		const Image::Access test[] = {accesses[0], range};
		assert(!image.Plan(vm, lease, test, 2, 3 * kPage));
	}
	assert(image.SpanCount() == 0 && image.MappingBytes() == 0);
	assert(image.Plan(vm, lease, accesses, 2, 3 * kPage));
	assert(image.SpanCount() == 2 && image.MappingBytes() == 3 * kPage);
	assert(image.SpanAt(0)->pageOffset == 0 && !image.SpanAt(0)->writes);
	assert(image.SpanAt(1)->pageOffset == kPage && image.SpanAt(1)->writes);
	assert(image.SpanAt(1)->mappingBytes == 2 * kPage && image.SpanAt(2) == NULL);

	alignas(kPage) uint8_t guarded[5 * kPage];
	memset(guarded, 0x7a, sizeof(guarded));
	uint8_t* backing = guarded + kPage;
	assert(!image.Capture(backing, 2 * kPage));
	assert(!image.Capture(backing + 1, 3 * kPage));
	assert(image.Capture(backing, 3 * kPage));
	assert(!image.Capture(backing, 3 * kPage));
	AssertPage(guarded, 0x7a, kPage);
	AssertPage(guarded + 4 * kPage, 0x7a, kPage);
	AssertPage(backing, 0, 12);
	AssertPage(backing + 12, 0x12, 19);
	AssertPage(backing + 31, 0, kPage - 31);

	memset(backend.backingPages[0], 0x99, kPage);
	AssertPage(backing + 12, 0x12, 19);

	const size_t outputOffset = image.SpanAt(1)->dataOffset;
	uint64_t address;
	assert(!image.RelocatedAddress(1, UINT64_C(0xffffffffe000), address));
	assert(image.RelocatedAddress(1, 0x1000000, address));
	assert(address == 0x1000000 + outputOffset);
	AssertPage(backing + kPage, 0, kPage - 14);
	AssertPage(backing + outputOffset, 0x34, 14);
	AssertPage(backing + outputOffset + 14, 0x56, 18);
	AssertPage(backing + outputOffset + 32, 0, kPage - 18);
	memset(backing + outputOffset, 0xf1, 32);

	const Image::Identity id = {&vm, lease, 50, 60, UINT64_C(0x100000007), 70, 80};
	const Image::Evidence evidence = {70, true, true, true};
	assert(!image.WriteBack(id, evidence));
	assert(image.Arm(id) && !image.Arm(id));
	assert(!image.WriteBack(id, evidence));

	Image duplicate;
	alignas(kPage) uint8_t other[3 * kPage];
	assert(duplicate.Plan(vm, lease, accesses, 2, sizeof(other)));
	assert(duplicate.Capture(other, sizeof(other)));
	assert(!duplicate.Arm(id));

	assert(vm.BeginRootPublication(lease));
	assert(!image.WriteBack(id, evidence));
	assert(vm.ConfirmRootPublished(lease));
	auto wrong = id;
	wrong.queueSequence ^= UINT64_C(1) << 32;
	assert(!image.WriteBack(wrong, evidence));
	assert(!image.WriteBack(id, {71, true, true, true}));
	assert(!image.WriteBack(id, {70, false, true, true}));
	assert(!image.WriteBack(id, {70, true, false, true}));
	assert(!image.WriteBack(id, {70, true, true, false}));
	AssertPage(backend.backingPages[1], 0x34, kPage);
	AssertPage(backend.backingPages[2], 0x56, kPage);

	assert(image.WriteBack(id, evidence));
	assert(!image.WriteBack(id, evidence));
	AssertPage(backend.backingPages[0], 0x99, kPage);
	AssertPage(backend.backingPages[1], 0x34, kPage - 14);
	AssertPage(backend.backingPages[1] + kPage - 14, 0xf1, 14);
	AssertPage(backend.backingPages[2], 0xf1, 18);
	AssertPage(backend.backingPages[2] + 18, 0x56, kPage - 18);

	assert(!image.ConfirmRetired(id, true));
	assert(vm.ConfirmRootRetired(lease));
	assert(!image.ConfirmRetired(id, false));
	assert(image.ConfirmRetired(id, true));
	assert(!image.AccountTerminal(id));
	assert(vm.ReleaseRoot(lease, true));
	assert(image.AccountTerminal(id));
	assert(!image.AccountTerminal(id));
	assert(vm.Unbind(2, true) && vm.Unbind(1, false));
	assert(vm.Release() && backend.PinnedCount() == 0);
}
