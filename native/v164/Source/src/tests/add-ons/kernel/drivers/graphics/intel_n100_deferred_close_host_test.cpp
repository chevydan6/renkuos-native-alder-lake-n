// SPDX-License-Identifier: MIT
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cinttypes>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include "IntelN100RenderQueue.h"
#include "IntelN100PinnedVmBudget.h"

using uint32 = uint32_t;
using int32 = int32_t;
using status_t = int;
using uint64 = uint64_t;
using team_id = int;
constexpr int B_BUSY = -1, B_BAD_VALUE = -2, B_NOT_ALLOWED = -3, B_SYSTEM_TEAM = 1;
static bool sBufferLock;
static void mutex_lock(bool* lock) { assert(!*lock); *lock = true; }
static void mutex_unlock(bool* lock) { assert(*lock); *lock = false; }
static status_t RenderBufferCurrentTeam(team_id& owner) { owner = 2; return 0; }
constexpr int B_OK = 0;
static unsigned arenaCalls, areaCalls, vmReleases, unbinds;
static bool deferArenaRelease;
static uint64_t sRenderVmPinnedBytes = 4096;
static unsigned sRenderBufferSessionCount = 2;
#define B_PRIu32 PRIu32
#define B_PRIu64 PRIu64
static uint64 system_time() { return 42; }
static unsigned ticketReleases;
#define B_PRId32 PRId32
static char sReclaimRecord[512];
static unsigned sReclaimRecordCount;
static void host_dprintf(const char* format, ...) {
    char message[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    std::fprintf(stderr, "%s", message);
    if (std::strstr(message, "event=ticket_release") != nullptr)
        ++ticketReleases;
    if (std::strstr(message, "buffer session reclaimed") != nullptr) {
        std::strncpy(sReclaimRecord, message, sizeof(sReclaimRecord) - 1);
        sReclaimRecord[sizeof(sReclaimRecord) - 1] = '\0';
        ++sReclaimRecordCount;
    }
}
#define dprintf(...) host_dprintf(__VA_ARGS__)

// Model an unbind that temporarily fails on the middle segment.
struct IntelN100ClientVm {
    struct OwnerImageSegment { unsigned handle; bool bound, gpuWrites; };
    unsigned attempts[3]{};
    bool Unbind(unsigned handle, bool wrote) {
        assert(handle >= 1 && handle <= 3);
        assert(wrote == (handle != 1));
        ++attempts[handle - 1];
        return handle != 2 || attempts[handle - 1] > 1;
    }
};
struct RenderQueueInstance { IntelN100RenderQueue queue; };
struct FakeArena {
    unsigned outstanding = 0;
    bool Uninitialize() {
        assert(outstanding == 0);
        ++arenaCalls;
        return !deferArenaRelease || arenaCalls > 1;
    }
    unsigned OutstandingCount() const { return outstanding; }
};
static unsigned drawAreaCalls, transferDrops;
struct FakeTransfer {
    bool retained = false;
    void Unset() {
        assert(retained && drawAreaCalls == 2 && !transferDrops);
        retained = false;
        ++transferDrops;
    }
    ~FakeTransfer() { assert(!retained); }
};
struct RenderQueueStorage {
    FakeTransfer transfer;
    IntelN100RenderQueueHandleTable handles;
    RenderQueueInstance* instances[IntelN100RenderQueueHandleTable::kMaxQueues]{};
    unsigned instanceCount = 0;
    bool closing = false;
    FakeArena* arena = new FakeArena;
    bool arenaInitialized = true;
    bool ownerFaulted = false, rcsFaulted = false, retireContextActive = false;
    uint64 commandHandle = 0, commandGpuAddress = 0, indexScratchHandle = 0;
    uint64 indexScratchGpuAddress = 0, indexScratchCapacity = 0;
    int commandArea = -1, indexScratchArea = -1, drawArea = -1, auxiliaryArea = -1;
    void *commandAddress = nullptr, *indexScratchAddress = nullptr;
    void *drawAddress = nullptr, *auxiliaryAddress = nullptr;
    bool drawBound = false, auxiliaryBound = false;
    uint64 frameCharge = 0;
    uint64 drawGpu = 0, drawBytes = 0, drawMappingBytes = 0, auxiliaryGpu = 0;
    uint32 drawSegmentCount = 0;
    struct { uint64 lifetimeToken = 0; } drawImage;
    ~RenderQueueStorage() { assert(!drawSegmentCount && !drawImage.lifetimeToken); }
    IntelN100ClientVm::OwnerImageSegment *drawSegments = nullptr, *auxiliarySegments = nullptr;
};
struct RenderBufferObject {
    unsigned handle, backingArea, allocationSize;
    RenderBufferObject* next;
};
struct Vm : IntelN100ClientVm {
    bool UnbindKernelOwnedForLease(uint64, uint64, bool) { std::abort(); }
    bool UnbindKernelOwnedImageForLease(uint64, OwnerImageSegment*, uint32, bool) {
        std::abort();
    }
    bool bound = true;
    bool HasBinding(unsigned handle) const { assert(handle == 7); return bound; }
    bool Unbind(unsigned handle, bool used) {
        assert(handle == 7 && used && bound);
        bound = false;
        ++unbinds;
        return true;
    }
    bool Release() { ++vmReleases; return !bound; }
    unsigned RootLeaseCount() const { return 0; }
    unsigned BindingCount() const { return bound ? 1 : 0; }
};
struct RenderBufferSession {
#include "receipt.inc"
    uint64 id;
    team_id owner;
    uint64_t lastQueueHandle, lastQueueSequence;
    bool closing, vmUsedByDevice, vmUsedBeforeReset;
    uint64_t vmPinnedBytes, vmTablePages;
    RenderQueueStorage* queues;
    Vm* vm;
    RenderBufferObject* objects;
    RenderBufferSession* next;
};
static RenderBufferSession* sRenderBufferSessions;
struct Request { RenderBufferSession* session; RenderQueueStorage* storage; };
static RenderBufferSession* sRenderQueuePriorSession;
static RenderQueueStorage* sRenderQueuePriorStorage;
static int delete_area(unsigned area) {
    if (area == 12) {
        assert(sBufferLock && !transferDrops);
        return ++drawAreaCalls == 1 ? -1 : B_OK;
    }
    assert(area == 11);
    return ++areaCalls == 1 ? -1 : B_OK;
}
#include "reapers.inc"

static void TestPartialSegmentRelease() {
    IntelN100ClientVm vm{};
    IntelN100ClientVm::OwnerImageSegment segments[] = {
        {1, true, false}, {2, true, true}, {3, true, true}
    };
    assert(!RenderQueueUnbindOwnerSegments(&vm, segments, 3, true));
    assert(segments[0].bound && segments[1].bound && !segments[2].bound);
    assert(vm.attempts[0] == 0 && vm.attempts[1] == 1 && vm.attempts[2] == 1);
    assert(RenderQueueUnbindOwnerSegments(&vm, segments, 3, true));
    assert(!segments[0].bound && !segments[1].bound && !segments[2].bound);
    assert(RenderQueueUnbindOwnerSegments(&vm, segments, 3, true));
    assert(vm.attempts[0] == 1 && vm.attempts[1] == 2 && vm.attempts[2] == 1);
}

static void TestRetainedDrawReaperRetry() {
    deferArenaRelease = false;
    drawAreaCalls = transferDrops = arenaCalls = vmReleases = sReclaimRecordCount = 0;
    sRenderBufferSessionCount = 1;
    sRenderVmPinnedBytes = 0;
    auto* session = static_cast<RenderBufferSession*>(std::calloc(1, sizeof(RenderBufferSession)));
    assert(session);
    session->id = 31;
    session->owner = 7;
    session->closing = true;
    session->vmUsedBeforeReset = true;
    session->lastQueueHandle = 4;
    session->lastQueueSequence = 20;
    session->vm = new Vm;
    session->vm->bound = false;
    auto* storage = new RenderQueueStorage;
    session->queues = storage;
    IntelN100ClientVm::OwnerImageSegment parts[] = {
        {1, true, false}, {2, true, true}, {3, true, true}
    };
    storage->drawSegments = parts;
    storage->drawSegmentCount = 3;
    storage->drawImage.lifetimeToken = 42;
    storage->drawBound = true;
    storage->drawArea = 12;
    storage->frameCharge = session->vmPinnedBytes = 8192;
    sRenderVmPinnedBytes = 12288;
    storage->transfer.retained = true;
    sRenderBufferSessions = session;
    mutex_lock(&sBufferLock);
    ReapClosedRenderBufferSessionsLocked();
    assert(sRenderVmPinnedBytes == 12288 && session->vmPinnedBytes == 8192);
    assert(storage->closing && storage->drawBound && storage->transfer.retained);
    assert(parts[0].bound && parts[1].bound && !parts[2].bound);
    assert(arenaCalls == 1 && !drawAreaCalls && !vmReleases && !sReclaimRecordCount);
    ReapClosedRenderBufferSessionsLocked();
    assert(!storage->drawBound && storage->transfer.retained && storage->drawArea == 12);
    assert(storage->drawSegmentCount == 3 && storage->drawImage.lifetimeToken == 42);
    assert(!parts[0].bound && !parts[1].bound && !parts[2].bound);
    const auto* attempts = session->vm->attempts;
    assert(attempts[0] == 1 && attempts[1] == 2 && attempts[2] == 1);
    assert(sRenderVmPinnedBytes == 12288 && session->vmPinnedBytes == 8192);
    assert(drawAreaCalls == 1 && !transferDrops && !vmReleases && !sReclaimRecordCount);
    ReapClosedRenderBufferSessionsLocked();
    assert(!sRenderBufferSessions && !sRenderBufferSessionCount);
    assert(arenaCalls == 1 && drawAreaCalls == 2 && transferDrops == 1 && vmReleases == 1);
    assert(sReclaimRecordCount == 1 && std::strstr(sReclaimRecord,
        "id=31 team=7 device_used=1 last_admitted_queue=4 last_admitted_sequence=20 ") != nullptr);
    ReapClosedRenderBufferSessionsLocked();
    assert(sReclaimRecordCount == 1 && transferDrops == 1 && vmReleases == 1);
    assert(sRenderVmPinnedBytes == 4096);
    mutex_unlock(&sBufferLock);
}

static void TestActiveTicketBlocksReclaim() {
    arenaCalls = 0;
    sRenderVmPinnedBytes = 0;
    sRenderBufferSessionCount = 1;
    sReclaimRecord[0] = '\0';
    sReclaimRecordCount = 0;

    auto* session = static_cast<RenderBufferSession*>(
        std::calloc(1, sizeof(RenderBufferSession)));
    assert(session);
    session->id = 30;
    session->owner = 7;
    session->closing = true;
    session->vmUsedByDevice = true;
    session->lastQueueHandle = 4;
    session->lastQueueSequence = 19;
    session->queues = new RenderQueueStorage;
    session->queues->closing = true;
    session->queues->arena->outstanding = 1;
    sRenderBufferSessions = session;

    mutex_lock(&sBufferLock);
    ReapClosedRenderBufferSessionsLocked();
    mutex_unlock(&sBufferLock);
    assert(sRenderBufferSessions == session && sRenderBufferSessionCount == 1);
    assert(session->queues != nullptr && arenaCalls == 0);
    assert(sReclaimRecordCount == 0);

    session->queues->arena->outstanding = 0;
    mutex_lock(&sBufferLock);
    ReapClosedRenderBufferSessionsLocked();
    mutex_unlock(&sBufferLock);
    assert(sRenderBufferSessions == nullptr && sRenderBufferSessionCount == 0);
    assert(arenaCalls == 1 && sReclaimRecordCount == 1);
    assert(std::strstr(sReclaimRecord,
        "id=30 team=7 device_used=1 last_admitted_queue=4 last_admitted_sequence=19") != nullptr);
}

static void TestDeferredClose(bool queueCloseRequested, bool busyArena) {
    deferArenaRelease = busyArena;
    const unsigned expectedArenaCalls = busyArena ? 2 : 1;
    arenaCalls = areaCalls = vmReleases = unbinds = 0;
    sRenderVmPinnedBytes = 4096;
    sRenderBufferSessionCount = 2;
    sReclaimRecord[0] = '\0';
    sReclaimRecordCount = 0;
    RenderBufferSession live{};
    live.id = 20;
    live.owner = 3;
    auto validateLiveSession = [&]() {
        RenderBufferSession* result = nullptr;
        mutex_lock(&sBufferLock);
        assert(ValidateRenderBufferSessionLocked(live.id, live.owner, result) == B_OK);
        assert(result == &live);
        mutex_unlock(&sBufferLock);
    };
    auto* s = static_cast<RenderBufferSession*>(std::calloc(1, sizeof(RenderBufferSession)));
    assert(s);
    sRenderBufferSessions = s;
    s->next = &live;
    s->id = 10;
    s->owner = 2;
    s->vmUsedByDevice = true;
    s->vmPinnedBytes = 4096;
    s->vm = new Vm;
    s->objects = static_cast<RenderBufferObject*>(std::malloc(sizeof(RenderBufferObject)));
    assert(s->objects);
    *s->objects = {7, 11, 4096, nullptr};

    s->queues = new RenderQueueStorage;
    auto* instance = new RenderQueueInstance;
    auto& queue = instance->queue;
    assert(queue.Initialize());
    uint32 slot;
    assert(s->queues->handles.Insert(1, &queue, &slot));
    s->queues->instances[slot] = instance;
    s->queues->instanceCount = 1;
    const uint64_t ticket = 5;
    uint64_t sequence = 0;
    assert(queue.Begin(3, &ticket, 1, sequence));
    s->queues->arena->outstanding = 1;
    s->lastQueueHandle = 1;
    s->lastQueueSequence = sequence;
    assert(queue.BeginPublicationAttempt(sequence) && queue.ConfirmPublished(sequence));

    if (queueCloseRequested) {
        assert(RenderPrivateQueueCloseSession(10) == B_BUSY);
        assert(!s->closing && s->queues->closing);
    }
    assert(RenderBufferClose(10) == B_OK);
    assert(!sBufferLock && s->closing);
    assert(!queue.CanBeginSubmission() && sRenderBufferSessions == s);
    assert(sReclaimRecordCount == 0);
    assert(arenaCalls == 0 && areaCalls == 0 && sRenderVmPinnedBytes == 4096);
    assert(sReclaimRecordCount == 0);
    assert(queue.ObserveCompletion(sequence) && queue.ConfirmRetirement(sequence, true, true));
    IntelN100RenderQueue::RetiredSubmission retired{};
    assert(queue.TakeReclaimable(retired) && retired.tickets[0] == ticket);
    s->queues->arena->outstanding = 0;

    if (busyArena) {
        validateLiveSession();
        assert(sRenderBufferSessions == s && sRenderBufferSessionCount == 2);
        assert(s->queues && s->queues->handles.IsEmpty() && s->queues->instanceCount == 0);
        assert(s->vm->bound && s->objects && sRenderVmPinnedBytes == 4096);
        assert(arenaCalls == 1 && areaCalls == 0 && unbinds == 0 && vmReleases == 0);
        assert(sReclaimRecordCount == 0);
    }
    validateLiveSession(); // First area deletion is held busy.
    assert(s->queues == nullptr && s->objects && sRenderBufferSessionCount == 2);
    assert(unbinds == 1 && sRenderVmPinnedBytes == 0 && s->vmPinnedBytes == 0);
    assert(vmReleases == 0 && arenaCalls == expectedArenaCalls && areaCalls == 1);
    validateLiveSession();
    validateLiveSession();
    assert(sRenderBufferSessions == &live && sRenderBufferSessionCount == 1);
    assert(sReclaimRecordCount == 1);
    assert(std::strstr(sReclaimRecord,
        "id=10 team=2 device_used=1 last_admitted_queue=1 last_admitted_sequence=") != nullptr);
    assert(std::strstr(sReclaimRecord,
        "queue_handles=0 queue_instances=0 outstanding_tickets=0 root_leases=0 bindings=0 vm_pins=0 table_pages=0 objects=0") != nullptr);
    assert(unbinds == 1 && arenaCalls == expectedArenaCalls && areaCalls == 2 && vmReleases == 1);
    assert(RenderBufferClose(10) == B_BAD_VALUE && !sBufferLock);
    assert(sReclaimRecordCount == 1);
}

// The game has released the final ticket. A subsequent ANV error before
// ioctl leaves the last admitted identity unchanged and no eleventh ticket.
static void TestUsedContextAfterRejectedSubmit() {
    arenaCalls = ticketReleases = sReclaimRecordCount = 0;
    deferArenaRelease = false;
    sRenderBufferSessionCount = 2;
    auto* game = static_cast<RenderBufferSession*>(std::calloc(1, sizeof(RenderBufferSession)));
    assert(game);
    RenderBufferSession next{};
    next.id = 4;
    next.owner = 3;
    next.queues = new RenderQueueStorage;
    game->next = &next;
    game->id = game->owner = 2;
    game->queues = new RenderQueueStorage;
    game->lastQueueHandle = 1;
    game->lastQueueSequence = 10;
    game->lifecycleReceipt = {1, 10, 10, 10, 1, 2, 3, 4, 5, 10, 1, ~1u, 10, true};
    sRenderBufferSessions = game;
    mutex_lock(&sBufferLock);
    assert(FinishRetirement({game, game->queues}));
    assert(FinishRetirement({game, game->queues}));
    mutex_unlock(&sBufferLock);
    assert(RenderPrivateQueueCloseSession(2) == B_BUSY);
    assert(RenderBufferClose(2) == B_OK && ticketReleases == 1);
    mutex_lock(&sBufferLock);
    RenderBufferSession* found = nullptr;
    assert(ValidateRenderBufferSessionLocked(4, 3, found) == B_OK && found == &next);
    assert(game->queues->retireContextActive && game->queues->arena != nullptr);
    assert(sReclaimRecordCount == 0 && arenaCalls == 0);
    assert(FinishRetirement({&next, next.queues}));
    assert(!game->queues->retireContextActive && game->queues->arena == nullptr);
    assert(next.queues->retireContextActive && sReclaimRecordCount == 0);
    assert(ValidateRenderBufferSessionLocked(4, 3, found) == B_OK);
    assert(sRenderBufferSessionCount == 1 && sRenderBufferSessions == &next);
    assert(sReclaimRecordCount == 1 && arenaCalls == 1 && ticketReleases == 1);
    assert(std::strstr(sReclaimRecord,
        "id=2 team=2 device_used=1 last_admitted_queue=1 last_admitted_sequence=10 ") != nullptr);
    mutex_unlock(&sBufferLock);
    sRenderBufferSessions = sRenderQueuePriorSession = nullptr;
    sRenderQueuePriorStorage = nullptr;
    delete next.queues->arena;
    delete next.queues;
}

int main() {
    TestUsedContextAfterRejectedSubmit();
    TestPartialSegmentRelease();
    TestRetainedDrawReaperRetry();
    TestActiveTicketBlocksReclaim();
    TestDeferredClose(true, false);
    TestDeferredClose(false, false);
    TestDeferredClose(true, true);
    TestDeferredClose(false, true);
}
