// SPDX-License-Identifier: MIT
// The runner supplies unchanged production budget/bind/unbind bodies. Only
// session lookup, system information, locks and device pin callbacks are fakes.
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <IntelN100ClientVm.h>
#include <IntelN100PinnedVmBudget.h>

using uint64 = uint64_t;
using uint32 = uint32_t;
using status_t = int32_t;
using team_id = int32_t;
static const status_t B_OK = 0;
static const status_t B_NO_MEMORY = INT32_MIN;
static const status_t B_BAD_VALUE = INT32_MIN + 5;
static const status_t B_BUSY = INT32_MIN + 14;
static const uint32 INTEL_RENDER_VM_BIND_WRITABLE = 1;
static const uint64 B_PAGE_SIZE = 4096;
struct system_info { uint64 max_pages; };
static uint64 sPhysicalPages = UINT64_C(1048576); // 4 GiB.
static bool sInfoFails;
static status_t get_system_info(system_info* info)
{
	info->max_pages = sPhysicalPages;
	return sInfoFails ? B_BAD_VALUE : B_OK;
}

struct RenderBufferObject {
	uint64 handle;
	size_t allocationSize;
	void* backingAddress;
};
struct RenderBufferSession {
	IntelN100ClientVm* vm;
	uint64 vmPinnedBytes;
	RenderBufferObject* object;
};
static RenderBufferSession* sSession;
static uint64 sRenderVmPinnedBytes;
static unsigned sEnsureCalls;
static int sBufferLock;
static void mutex_lock(int* lock) { assert((*lock)++ == 0); }
static void mutex_unlock(int* lock) { assert(--*lock == 0); }
static status_t RenderBufferCurrentTeam(team_id& owner) { owner = 7; return B_OK; }
static status_t ValidateRenderBufferSessionLocked(uint64 id, team_id owner,
	RenderBufferSession*& session)
{
	assert(sBufferLock == 1);
	session = sSession;
	return id == 1 && owner == 7 && session != NULL ? B_OK : B_BAD_VALUE;
}
static RenderBufferObject* FindRenderBufferObjectLocked(RenderBufferSession* session,
	uint64 handle)
{
	return session->object->handle == handle ? session->object : NULL;
}
static status_t RenderBufferEnsureVmLocked(RenderBufferSession* session)
{
	++sEnsureCalls;
	return session->vm != NULL ? B_OK : B_BAD_VALUE;
}

static void KernelDiagnostic(const char* format, ...)
{
	va_list args;
	va_start(args, format);
	vfprintf(stderr, format, args);
	va_end(args);
}
#define dprintf KernelDiagnostic
#include "vm_bind_budget_production.inc"
#undef dprintf

struct Backend {
	alignas(4096) uint64 tables[16][512] = {};
	bool tableUsed[16] = {};
	alignas(4096) uint8_t backing[8192] = {};
	bool pinned[2] = {};
	unsigned pinCalls = 0, unpinCalls = 0, dirtyUnpins = 0;
	unsigned tableAttempts = 0, failTableAt = 0, failPinAt = 0;
	bool failUnpin = false;
	static bool Retain(void*) { return true; }
	static void Release(void*) {}
	static bool Table(void* opaque, IntelN100PpgttVm::Page& page)
	{
		Backend& b = *(Backend*)opaque;
		if (++b.tableAttempts == b.failTableAt) return false;
		for (unsigned i = 0; i < 16; ++i) {
			if (b.tableUsed[i]) continue;
			b.tableUsed[i] = true;
			page = {i + 1, b.tables[i], UINT64_C(0x1000000) + i * 4096};
			return true;
		}
		return false;
	}
	static bool FreeTable(void* opaque, uint64 token)
	{
		Backend& b = *(Backend*)opaque;
		if (token == 0 || token > 16 || !b.tableUsed[token - 1]) return false;
		b.tableUsed[token - 1] = false;
		return true;
	}
	static bool Pin(void* opaque, void* address, uint64& physical)
	{
		Backend& b = *(Backend*)opaque;
		if (++b.pinCalls == b.failPinAt) return false;
		const uintptr_t delta = (uintptr_t)address - (uintptr_t)b.backing;
		if (delta >= sizeof(b.backing) || (delta & 4095) != 0) return false;
		const unsigned i = delta / 4096;
		assert(!b.pinned[i]);
		b.pinned[i] = true;
		physical = UINT64_C(0x40000000) + i * 4096;
		return true;
	}
	static bool Unpin(void* opaque, void* address, uint64 physical, bool dirty)
	{
		Backend& b = *(Backend*)opaque;
		++b.unpinCalls;
		if (b.failUnpin) return false;
		const uintptr_t delta = (uintptr_t)address - (uintptr_t)b.backing;
		if (delta >= sizeof(b.backing) || (delta & 4095) != 0) return false;
		const unsigned i = delta / 4096;
		assert(b.pinned[i] && physical == UINT64_C(0x40000000) + i * 4096);
		b.pinned[i] = false;
		b.dirtyUnpins += dirty;
		return true;
	}
	static bool Valid(void*, uint64 physical) { return intel_n100_ppgtt_page(physical); }
	IntelN100ClientVm::Backend Functions()
	{
		return {this, Retain, Release, Table, FreeTable, Pin, Unpin, NULL, Valid};
	}
};

struct Fixture {
	Backend backend;
	IntelN100ClientVm vm;
	RenderBufferObject object = {30, 8192, backend.backing};
	RenderBufferSession session = {&vm, 0, &object};
	Fixture()
	{
		sPhysicalPages = 1048576;
		sInfoFails = false;
		sEnsureCalls = 0;
		sRenderVmPinnedBytes = 0;
		sSession = &session;
		assert(vm.Initialize(backend.Functions(), IntelN100DirectoryUncached));
	}
	~Fixture()
	{
		assert(!vm.HasBinding(object.handle) && vm.BindingCount() == 0);
		assert(!backend.pinned[0] && !backend.pinned[1]);
		uint64 physical = 0;
		bool writable = false;
		assert(!vm.Translate(0x740000000, physical, writable));
		assert(vm.Release() && sBufferLock == 0);
		sSession = NULL;
	}
	status_t Bind() { return RenderBufferVmBind(1, object.handle, 0x740000000,
		INTEL_RENDER_VM_BIND_WRITABLE); }
};

static void TestBudgetRejectionBeforePinning()
{
	for (unsigned mode = 0; mode < 5; ++mode) {
		Fixture f;
		if (mode == 0) f.session.vmPinnedBytes =
			IntelN100PinnedVmBudget::PerSessionLimit(UINT64_C(4) << 30) - 4096;
		if (mode == 1) sRenderVmPinnedBytes =
			IntelN100PinnedVmBudget::TotalLimit(UINT64_C(4) << 30) - 4096;
		if (mode == 2) sPhysicalPages = 1;
		if (mode == 3) sInfoFails = true;
		if (mode == 4) sPhysicalPages = UINT64_MAX;
		const uint64 clientBefore = f.session.vmPinnedBytes;
		const uint64 totalBefore = sRenderVmPinnedBytes;
		const unsigned tablesBefore = f.backend.tableAttempts;
		assert(f.Bind() == B_NO_MEMORY);
		assert(sEnsureCalls == 0 && f.backend.pinCalls == 0);
		assert(f.backend.tableAttempts == tablesBefore && f.vm.BindingCount() == 0);
		assert(f.session.vmPinnedBytes == clientBefore && sRenderVmPinnedBytes == totalBefore);
		assert(RenderBufferVmUnbind(1, f.object.handle, false) == B_BAD_VALUE);
		assert(f.session.vmPinnedBytes == clientBefore && sRenderVmPinnedBytes == totalBefore);
	}
}

static void TestFailedBindRollbackAndRetainedRetry()
{
	for (unsigned mode = 0; mode < 3; ++mode) {
		Fixture f;
		f.session.vmPinnedBytes = 4096;
		sRenderVmPinnedBytes = 12288; // Another session's accounting remains intact.
		if (mode == 2) f.backend.failTableAt = f.backend.tableAttempts + 1;
		else f.backend.failPinAt = 2;
		f.backend.failUnpin = mode == 1;
		assert(f.Bind() == (mode == 1 ? B_NO_MEMORY : B_BAD_VALUE));
		assert(sEnsureCalls == 1 && f.backend.pinCalls == 2);
		const uint64 retained = mode == 1 ? f.object.allocationSize : 0;
		assert(f.vm.HasBinding(f.object.handle) == (mode == 1));
		assert(f.session.vmPinnedBytes == 4096 + retained);
		assert(sRenderVmPinnedBytes == 12288 + retained);
		if (mode != 1) {
			assert(RenderBufferVmUnbind(1, f.object.handle, false) == B_BAD_VALUE);
			assert(f.session.vmPinnedBytes == 4096 && sRenderVmPinnedBytes == 12288);
			continue;
		}
		const unsigned pinsBefore = f.backend.pinCalls;
		assert(f.Bind() == B_BUSY && f.backend.pinCalls == pinsBefore);
		assert(RenderBufferVmUnbind(1, f.object.handle, false) == B_BUSY);
		assert(f.session.vmPinnedBytes == 12288 && sRenderVmPinnedBytes == 20480);
		f.backend.failUnpin = false;
		assert(RenderBufferVmUnbind(1, f.object.handle, false) == B_OK);
		assert(f.session.vmPinnedBytes == 4096 && sRenderVmPinnedBytes == 12288);
		assert(RenderBufferVmUnbind(1, f.object.handle, false) == B_BAD_VALUE);
		assert(f.session.vmPinnedBytes == 4096 && sRenderVmPinnedBytes == 12288);
	}
}

static void TestSuccessfulBindChargesAndReleasesOnce()
{
	Fixture f;
	f.session.vmPinnedBytes = 4096;
	sRenderVmPinnedBytes = 12288;
	assert(f.Bind() == B_OK && f.vm.HasBinding(f.object.handle));
	assert(f.session.vmPinnedBytes == 12288 && sRenderVmPinnedBytes == 20480);
	assert(f.Bind() == B_BUSY && f.backend.pinCalls == 2);
	assert(RenderBufferVmUnbind(1, f.object.handle, true) == B_OK);
	assert(f.session.vmPinnedBytes == 4096 && sRenderVmPinnedBytes == 12288);
	assert(f.backend.dirtyUnpins == 2);
	assert(RenderBufferVmUnbind(1, f.object.handle, false) == B_BAD_VALUE);
	assert(f.session.vmPinnedBytes == 4096 && sRenderVmPinnedBytes == 12288);
}

int main()
{
	TestBudgetRejectionBeforePinning();
	TestFailedBindRollbackAndRetainedRetry();
	TestSuccessfulBindChargesAndReleasesOnce();
	puts("PASS production VM_BIND budget rejection, rollback, retained retry and charge release");
}
