// SPDX-License-Identifier: MIT
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>

extern "C" void test_failure(const char* expression, int line)
{
	fprintf(stderr, "production preflight check failed at %d: %s\n", line, expression);
	exit(1);
}

// Each scenario runs in a single-threaded process. Check lock ownership
// across the real owner close and confirmed-reset callbacks.
static void* heldMutex;

// No team clone is mapped in the explicit client destruction fixture.
extern "C" int32_t _get_area_info(int32_t, void*, size_t)
{
	std::abort();
}

extern "C" int32_t smp_get_current_cpu(void)
{
	return 3;
}

extern "C" int64_t system_time(void)
{
	// Host-only monotonic event clock for lifecycle log fixtures. This is not
	// physical timing evidence and is never linked into the owner module.
	static int64_t time = 0;
	return ++time;
}

extern "C" int mutex_lock(void* mutex)
{
	if (mutex == nullptr || heldMutex != nullptr)
		std::abort();
	heldMutex = mutex;
	return 0;
}

extern "C" void mutex_unlock(void* mutex)
{
	if (mutex == nullptr || heldMutex != mutex)
		std::abort();
	heldMutex = nullptr;
}

extern "C" int run_owner_prepare_test(int scenario);

static void*
RunPairedReadbackOnGuardedStack(void*)
{
	// Scenario 52 is the positive paired-readback production path. Run it on a
	// 16 KiB stack with a guard to model the RenkuOS kernel stack budget.
	return (void*)(intptr_t)run_owner_prepare_test(52);
}

int main(int argc, char** argv)
{
	if (argc != 2)
		return 2;
	char* end = NULL;
	const long scenario = strtol(argv[1], &end, 10);
	if (end == argv[1] || *end != 0 || scenario < 0 || scenario > 117)
		return 2;
	if (scenario == 58) {
		pthread_attr_t attributes;
#ifdef HOST_SANITIZED
		// ASan/UBSan add substantial host-only stack overhead; the fixed-size
		// budget is asserted by the ordinary build above, not the sanitizer run.
		const size_t stackBytes = 64 * 1024;
#else
		const size_t stackBytes = 16 * 1024;
#endif
		if (pthread_attr_init(&attributes) != 0
			|| pthread_attr_setguardsize(&attributes, 4096) != 0
			|| pthread_attr_setstacksize(&attributes, stackBytes) != 0)
			return 3;
		pthread_t thread;
		if (pthread_create(&thread, &attributes,
				RunPairedReadbackOnGuardedStack, nullptr) != 0)
			return 4;
		pthread_attr_destroy(&attributes);
		void* result = nullptr;
		if (pthread_join(thread, &result) != 0)
			return 5;
		return (int)(intptr_t)result;
	}
	const int result = run_owner_prepare_test((int)scenario);
	return heldMutex == nullptr ? result : 1;
}

extern "C" void source_test_event(bool bind, const void* source);
extern "C" bool fail_second_pass_copy(const void* source, size_t bytes);
// X has 29 client allocations plus primary and arena. Allow three owner stores.
static constexpr int storeCount = 34;
static void* stores[storeCount];
static size_t storeBytes[storeCount];
static const void* expectedStore[storeCount];
static unsigned checkedStores;

extern "C" bool watch_frame_store(int id, const void* address, const void* expected, size_t bytes)
{
	if (id < 42 || id >= 42 + storeCount || !address || !expected || !bytes)
		return false;
	const int index = id - 42;
	if (stores[index] != address || storeBytes[index] != bytes || expectedStore[index])
		return false;
	expectedStore[index] = expected;
	return true;
}

extern "C" unsigned checked_frame_stores()
{
	return checkedStores;
}

static bool nullStoreAddress;
static bool failStoreDelete;

extern "C" void set_store_faults(bool nullAddress, bool failDelete)
{
	nullStoreAddress = nullAddress;
	failStoreDelete = failDelete;
}

extern "C" int renku_vm_page_store_create(size_t bytes, void** address)
{
	source_test_event(true, nullptr);
	int index = 0;
	while (index < storeCount && stores[index])
		++index;
	if (index == storeCount)
		return -1;
	void*& store = stores[index];
	if (store != nullptr || posix_memalign(&store, 4096, bytes) != 0)
		return -1;
	storeBytes[index] = bytes;
	memset(store, 0, bytes);
	*address = nullStoreAddress ? nullptr : store;
	return 42 + index;
}

extern "C" int delete_area(int id)
{
	if (id < 42 || id >= 42 + storeCount)
		return -1;
	void*& store = stores[id - 42];
	if (store == nullptr || failStoreDelete)
		return -1;
	const int index = id - 42;
	if (expectedStore[index]) {
		if (memcmp(store, expectedStore[index], storeBytes[index])) {
			fprintf(stderr, "client store %d changed before release\n", id);
			abort();
		}
		expectedStore[index] = nullptr;
		++checkedStores;
	}
	storeBytes[index] = 0;
	free(store);
	store = nullptr;
	return 0;
}

extern "C" int user_memcpy(void* dst, const void* src, size_t n)
{
	if (fail_second_pass_copy(src, n))
		return -1;
	memcpy(dst, src, n);
	source_test_event(false, src);
	return 0;
}

extern "C" void kernel_trace(const char* f, ...) asm("__wrap_dprintf");
extern "C" void kernel_trace(const char* f, ...)
{
	va_list args;
	va_start(args, f);
	vfprintf(stderr, f, args);
	va_end(args);
}

// A kernel assertion reached during a host replay is always fatal.
extern "C" void
debugger(const char* message)
{
	fprintf(stderr, "kernel assertion during owner replay: %s\n", message ? message : "");
	abort();
}


extern "C" bool
read_frame_fixture(void* buffer, size_t bytes)
{
	return fread(buffer, 1, bytes, stdin) == bytes;
}

// The submit fixture supplies an initialized VM and arena. Reaching a
// native page backend instead of the fixture backend is a test failure.
extern "C" int32_t renku_vm_page_run_create(size_t, void**, uint64_t*) { std::abort(); }
extern "C" int32_t renku_vm_page_run_delete(int32_t) { std::abort(); }
extern "C" int32_t renku_vm_page_store_pin(void*, uint64_t*) { std::abort(); }
extern "C" int32_t renku_vm_page_store_unpin_device(void*, uint64_t, bool) { std::abort(); }


extern "C" unsigned frame_store_count()
{
	unsigned count = 0;
	for (void* store : stores) {
		if (store)
			++count;
	}
	return count;
}

extern "C" bool frame_stores_empty()
{
	return frame_store_count() == 0;
}
