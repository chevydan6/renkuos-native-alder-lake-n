// SPDX-License-Identifier: MIT
#include <RenderBufferModule.h>
#include <RenderQueueModule.h>
#include <intel_gtt.h>

#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <inttypes.h>
#include <initializer_list>
#include <mutex>
#include <thread>

enum { B_OK = 0, B_ERROR = -1, B_BAD_VALUE = -2, B_NO_MEMORY = -3,
	B_DEV_INVALID_IOCTL = -4, B_NO_INIT = -5, B_NOT_ALLOWED = -6,
	B_BAD_ADDRESS = -7, B_BAD_DATA = -8 };

struct mutex { std::mutex* lock; };
static int liveLocks;
static std::atomic<int> lockCount;
static thread_local bool holdingLock;

static void
mutex_init(mutex* lock, const char*)
{
	lock->lock = new std::mutex;
	++liveLocks;
}

static void
mutex_destroy(mutex* lock)
{
	delete lock->lock;
	--liveLocks;
}

struct MutexLocker {
	explicit MutexLocker(mutex& lock) : held(*lock.lock)
	{
		assert(!holdingLock);
		held.lock();
		holdingLock = true;
		++lockCount;
	}

	~MutexLocker()
	{
		holdingLock = false;
		held.unlock();
	}

	std::mutex& held;
};

#include "device_type.inc"

constexpr int INTEL_PAGE_TABLE_CONTROL = 0;
constexpr int PAGE_TABLE_ENABLED = 1;
constexpr int i830_GTT_BASE = 0x10000;
constexpr int i915_GTT_BASE = 0x1c;
#define ERROR(...) std::fprintf(stderr, __VA_ARGS__)

struct intel_info {
	DeviceType* type;
	uint32* registers;
	struct { struct { struct { uint64 base_registers[1]; } h0; } u; } display;
	uint64 gtt_physical_base;
};

static uint32 read32(uint32* address) { return *address; }

static uint64
get_pci_config(decltype(intel_info::display)&, int reg, int size)
{
	assert(reg == i915_GTT_BASE && size == 4);
	return 0x12340000;
}

static status_t
SelectGtt(intel_info& info, uint64 addr, uint64 barSize, size_t gttSize)
{
	const int mmioIndex = 0;
#include "gtt_base.inc"
	return B_OK;
}

static intel_info device;
static const char* gRenderDeviceNames[] = {"render", nullptr};
static intel_info* gRenderDeviceInfo[] = {&device};
struct thread_info { team_id team; };
static int find_thread(const char*) { return 1; }
static status_t get_thread_info(int, thread_info* info) { info->team = 2; return B_OK; }
static int32 atomic_get(int32* value) { return *value; }
static void atomic_set(int32* value, int32 next) { *value = next; }
#define dprintf(...) ((void)0)
#define B_PRId32 PRId32

#include "client.inc"

static status_t get_module(const char*, module_info**);
static void put_module(const char*) {}
static void log_vblank_counts(const intel_render_client&) {}
static void (*beforeCopy)(void*, const void*, size_t);

static status_t
user_memcpy(void* dest, const void* source, size_t size)
{
	assert(!holdingLock);
	if (beforeCopy != nullptr)
		beforeCopy(dest, source, size);
	std::memcpy(dest, source, size);
	return B_OK;
}

#include "hooks.inc"

static bool bufferService;
static int closedQueues;
static int closedBuffers;
static uint64 nextSession;
static std::mutex gate;
static std::condition_variable gateChanged;
static bool submitPaused;
static bool resumeSubmit;
static intel_render_client* activeClient;

static status_t
Submit(uint64, uint64 queue, uint64 command, uint64, uint64, uint64 scratch,
	uint64 scratchOffset, uint64* sequence, uint32* stage, intel_render_queue_failure_info* result)
{
	assert(!holdingLock);
	if (command == 4) {
		assert(scratch == 11 && scratchOffset == 8);
		*sequence = 17;
		return B_OK;
	}
	*stage = INTEL_RENDER_QUEUE_FAILURE_COMMAND_BINDING;
	result->struct_size = sizeof(*result);
	result->abi_version = INTEL_RENDER_ABI_VERSION_1;
	result->queue_handle = command == 3 ? queue + 1 : queue;
	result->failure_stage = *stage;
	result->flags = INTEL_RENDER_QUEUE_FAILURE_INFO_STATUS_VALID;
	result->operation_status = B_ERROR;
	if (command == 2) {
		assert(result != &activeClient->lastQueueFailureInfo);
		std::unique_lock<std::mutex> lock(gate);
		submitPaused = true;
		gateChanged.notify_one();
		gateChanged.wait(lock, [] { return resumeSubmit; });
	}
	result->detail0 = command;
	result->detail1 = command * 10;
	return B_ERROR;
}

static intel_render_private_queue_module_info queues = {
	{}, nullptr, nullptr, Submit,
	[](uint64) -> status_t { ++closedQueues; return B_OK; },
};
static intel_render_buffer_objects_module_info buffers = {
	{}, [](team_id, uint64* session) -> status_t { *session = ++nextSession; return B_OK; },
	[](uint64) -> status_t { ++closedBuffers; return B_OK; },
	nullptr, nullptr, nullptr, nullptr,
};

static status_t
get_module(const char* name, module_info** module)
{
	if (std::strcmp(name, INTEL_RENDER_PRIVATE_QUEUE_MODULE_NAME) == 0) {
		*module = &queues.info;
		return B_OK;
	}
	assert(std::strcmp(name, INTEL_RENDER_BUFFER_OBJECTS_MODULE_NAME) == 0);
	if (!bufferService)
		return B_NO_INIT;
	*module = &buffers.info;
	return B_OK;
}

static status_t
SubmitCommand(intel_render_client& client, uint64 command)
{
	intel_render_queue_submit request = {};
	request.struct_size = sizeof(request);
	request.abi_version = INTEL_RENDER_ABI_VERSION_1;
	request.queue_handle = 99;
	request.command_buffer_handle = command;
	request.command_size = 8;
	return render_queue_ioctl(client, INTEL_RENDER_IOCTL_QUEUE_SUBMIT,
		&request, sizeof(request));
}

static void
SubmitScratch(intel_render_client& client)
{
	intel_render_queue_scratch_submit request = {};
	request.struct_size = sizeof(request);
	request.abi_version = INTEL_RENDER_ABI_VERSION_1;
	request.queue_handle = 99;
	request.command_buffer_handle = 4;
	request.command_size = 8;
	request.scratch_buffer_handle = 11;
	request.scratch_offset = 8;
	assert(render_queue_ioctl(client, INTEL_RENDER_IOCTL_QUEUE_SUBMIT_SCRATCH,
		&request, sizeof(request)) == B_OK);
	assert(request.sequence == 17);
}

static status_t
Query(intel_render_client& client, intel_render_queue_failure_info& request,
	uint64 queue = 99)
{
	request = {};
	request.struct_size = sizeof(request);
	request.abi_version = INTEL_RENDER_ABI_VERSION_1;
	request.queue_handle = queue;
	return render_queue_ioctl(client, INTEL_RENDER_IOCTL_QUEUE_FAILURE_INFO,
		&request, sizeof(request));
}

static void
TestGtt()
{
	constexpr uint64 mib = 1 << 20;
	uint32 control = 0xabcdef01;
	DeviceType type(INTEL_GROUP_ALD | INTEL_TYPE_MOBILE);
	intel_info info = {&type, &control, {{{0x20000000}}}, 0};
	assert(SelectGtt(info, 64 * mib, 16 * mib, 8 * mib) == B_OK);
	assert(info.gtt_physical_base == 72 * mib);
	assert(SelectGtt(info, 64 * mib, 16 * mib - 1, 8 * mib) == B_BAD_VALUE);
	assert(SelectGtt(info, UINT64_MAX - 16 * mib + 1, 16 * mib, 8 * mib) == B_OK);
	assert(SelectGtt(info, UINT64_MAX - 16 * mib + 2, 16 * mib, 8 * mib) == B_BAD_VALUE);
	for (int model : {INTEL_GROUP_TGL, INTEL_GROUP_BDW, INTEL_GROUP_HAS}) {
		type = model;
		assert(SelectGtt(info, 64 * mib, 4 * mib, mib) == B_OK);
		assert(info.gtt_physical_base == 66 * mib);
	}
	type = INTEL_GROUP_91x;
	assert(SelectGtt(info, 64 * mib, 4 * mib, mib) == B_OK);
	assert(info.gtt_physical_base == 0x12340000);
	type = INTEL_GROUP_85x;
	assert(SelectGtt(info, 64 * mib, 4 * mib, mib) == B_OK);
	assert(info.gtt_physical_base == 0xabcdef00);
	control = 1;
	assert(SelectGtt(info, 64 * mib, 4 * mib, mib) == B_OK);
	assert(info.gtt_physical_base == 0x20010000);
}

static void
TestFailureRecord()
{
	void* cookie;
	assert(render_device_open("render", 0, &cookie) == B_OK);
	assert(liveLocks == 1);
	auto& inert = *static_cast<intel_render_client*>(cookie);
	intel_render_queue_failure_info info;
	assert(Query(inert, info) == B_NO_INIT);
	assert(render_device_free(cookie) == B_OK);
	assert(liveLocks == 0 && closedBuffers == 0 && closedQueues == 0);

	bufferService = true;
	void* secondCookie;
	assert(render_device_open("render", 0, &cookie) == B_OK);
	assert(render_device_open("render", 0, &secondCookie) == B_OK);
	auto& client = *static_cast<intel_render_client*>(cookie);
	auto& second = *static_cast<intel_render_client*>(secondCookie);
	activeClient = &client;
	assert(liveLocks == 2);
	assert(&client.failureLock != &second.failureLock);
	client.private_rcs_admitted = 1;
	assert(Query(client, info) == B_BAD_VALUE);
	int previousLocks = lockCount;
	assert(SubmitCommand(client, 1) == B_ERROR);
	assert(lockCount == previousLocks + 1);

	std::thread submitter([&] { assert(SubmitCommand(client, 2) == B_ERROR); });
	{
		std::unique_lock<std::mutex> lock(gate);
		gateChanged.wait(lock, [] { return submitPaused; });
	}
	previousLocks = lockCount;
	assert(Query(client, info) == B_OK);
	assert(info.detail0 == 1 && info.detail1 == 10);
	assert(lockCount == previousLocks + 1);
	assert(Query(second, info) == B_BAD_VALUE);
	{
		std::lock_guard<std::mutex> lock(gate);
		resumeSubmit = true;
	}
	gateChanged.notify_one();
	submitter.join();

	assert(Query(client, info, 98) == B_BAD_VALUE);
	beforeCopy = [](void*, const void* source, size_t size) {
		if (size == sizeof(intel_render_queue_failure_info)
			&& static_cast<const intel_render_queue_failure_info*>(source)->flags != 0) {
			assert(source != &activeClient->lastQueueFailureInfo);
			beforeCopy = nullptr;
			SubmitScratch(*activeClient);
		}
	};
	assert(Query(client, info) == B_OK);
	assert(info.detail0 == 2 && info.detail1 == 20 && info.operation_status == B_ERROR);
	assert(beforeCopy == nullptr && Query(client, info) == B_BAD_VALUE);
	assert(SubmitCommand(client, 3) == B_ERROR);
	assert(Query(client, info) == B_BAD_VALUE);

	assert(render_device_close(cookie) == B_OK && liveLocks == 2);
	assert(render_device_free(cookie) == B_OK && liveLocks == 1);
	assert(render_device_close(secondCookie) == B_OK && liveLocks == 1);
	assert(render_device_free(secondCookie) == B_OK && liveLocks == 0);
	assert(closedQueues == 2 && closedBuffers == 2);
}

int
main()
{
	TestGtt();
	TestFailureRecord();
	return 0;
}
