/*
 * Copyright 2026, RenkuOS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef INTEL_EXTREME_RENDER_DEVICE_H
#define INTEL_EXTREME_RENDER_DEVICE_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#define INTEL_RENDER_IOCTL_QUERY_DEVICE UINT32_C(0x91504e40)
#define INTEL_RENDER_IOCTL_BUFFER_CREATE UINT32_C(0x91504e41)
#define INTEL_RENDER_IOCTL_BUFFER_DESTROY UINT32_C(0x91504e42)
#define INTEL_RENDER_IOCTL_BUFFER_MAP UINT32_C(0x91504e43)
#define INTEL_RENDER_IOCTL_BUFFER_UNMAP UINT32_C(0x91504e44)
#define INTEL_RENDER_IOCTL_VM_BIND UINT32_C(0x91504e45)
#define INTEL_RENDER_IOCTL_VM_UNBIND UINT32_C(0x91504e46)
#define INTEL_RENDER_IOCTL_VM_BIND_NULL UINT32_C(0x91504e47)
#define INTEL_RENDER_IOCTL_VM_UNBIND_NULL UINT32_C(0x91504e48)
#define INTEL_RENDER_IOCTL_QUEUE_CREATE UINT32_C(0x91504e49)
#define INTEL_RENDER_IOCTL_QUEUE_DESTROY UINT32_C(0x91504e4a)
#define INTEL_RENDER_IOCTL_QUEUE_SUBMIT UINT32_C(0x91504e4b)
#define INTEL_RENDER_IOCTL_QUEUE_FAILURE_INFO UINT32_C(0x91504e4c)
// Opt in to the controlled private RCS path on this open session.
#define INTEL_RENDER_IOCTL_QUERY_PRIVATE_RCS UINT32_C(0x91504e4d)
// Submit a command range with an explicit scratch BO reference.
#define INTEL_RENDER_IOCTL_QUEUE_SUBMIT_SCRATCH UINT32_C(0x91504e4e)
#define INTEL_RENDER_ABI_VERSION_1 UINT32_C(1)
#define INTEL_RENDER_N100_DEVICE_ID UINT16_C(0x46d1)
#define INTEL_RENDER_MAX_BUFFER_SIZE UINT64_C(1073741824)
#define INTEL_RENDER_MAX_COMMAND_SIZE (UINT64_C(4096) * 4)
// Only private scratch submits may carry a linearized primary. One owner
// slot grows on demand from 128 KiB to 1 MiB. Every packet still goes
// through the same immutable snapshot, ownership and relocation checks.
#define INTEL_RENDER_SCRATCH_LINEAR_PRIMARY UINT32_C(1)
#define INTEL_RENDER_MAX_LINEAR_PRIMARY_SIZE (UINT64_C(1024) * 1024)
#define INTEL_RENDER_VM_BIND_WRITABLE UINT32_C(1)
#define INTEL_RENDER_VM_NULL_RANGE_SIZE (UINT64_C(8) << 30)
#define INTEL_RENDER_VM_NULL_RANGE_ALIGNMENT (UINT64_C(2) << 20)

enum intel_render_capability {
	// Pageable CPU allocation and user mapping only; no GPU use is implied.
	INTEL_RENDER_CAP_CPU_BUFFER_OBJECTS = 1u << 0,
	// GPU-usable BO lifecycle. Requires matching VM binding and retirement.
	INTEL_RENDER_CAP_BUFFER_OBJECTS = 1u << 1,
	// Per-client PPGTT page tables can be bound; no queue can use them yet.
	INTEL_RENDER_CAP_VM_BIND = 1u << 2,
	INTEL_RENDER_CAP_QUEUE_SUBMIT = 1u << 3,
	INTEL_RENDER_CAP_SYNCHRONIZATION = 1u << 4,
	// All RCS contexts start from and restore an isolated owner-built state.
	// Advertise only after physical context-isolation qualification.
	INTEL_RENDER_CAP_RCS_CONTEXT_ISOLATION = 1u << 5,
	// Synchronous experimental execution on an admitted session only.
	INTEL_RENDER_CAP_PRIVATE_RCS = 1u << 6,
	// Validated RCS available through the ordinary public device query when
	// the system administrator enables public RCS access.
	INTEL_RENDER_CAP_VALIDATED_RCS = 1u << 7
};

enum intel_render_engine {
	INTEL_RENDER_ENGINE_RENDER = 1u << 0,
	INTEL_RENDER_ENGINE_COPY = 1u << 1
};

enum intel_render_queue_failure_stage {
	INTEL_RENDER_QUEUE_FAILURE_NONE = 0,
	INTEL_RENDER_QUEUE_FAILURE_ARGUMENTS = 1,
	INTEL_RENDER_QUEUE_FAILURE_CURRENT_TEAM = 2,
	INTEL_RENDER_QUEUE_FAILURE_DMA_ADMISSION = 3,
	INTEL_RENDER_QUEUE_FAILURE_NON_DIRECT_DMA = 4,
	INTEL_RENDER_QUEUE_FAILURE_SESSION_VALIDATION = 5,
	INTEL_RENDER_QUEUE_FAILURE_QUEUE_LOOKUP = 6,
	INTEL_RENDER_QUEUE_FAILURE_QUEUE_BUSY = 7,
	INTEL_RENDER_QUEUE_FAILURE_COMMAND_BUFFER = 8,
	INTEL_RENDER_QUEUE_FAILURE_COMMAND_BINDING = 9,
	INTEL_RENDER_QUEUE_FAILURE_BACKING_PREPARATION = 10,
	INTEL_RENDER_QUEUE_FAILURE_ARENA_PREPARATION = 11,
	INTEL_RENDER_QUEUE_FAILURE_PREFLIGHT_ALLOCATION = 12,
	INTEL_RENDER_QUEUE_FAILURE_ROOT_LEASE = 13,
	INTEL_RENDER_QUEUE_FAILURE_PREFLIGHT = 14,
	INTEL_RENDER_QUEUE_FAILURE_OWNER_IMAGE = 15,
	INTEL_RENDER_QUEUE_FAILURE_OWNER_TRANSACTION = 16,
	INTEL_RENDER_QUEUE_FAILURE_SAFE_ABORT_RELEASE = 17,
	INTEL_RENDER_QUEUE_FAILURE_SUCCESS_CLEANUP = 18,
	INTEL_RENDER_QUEUE_FAILURE_TICKET_CANCEL = 19,
	INTEL_RENDER_QUEUE_FAILURE_DRAW_IMAGE_RELEASE = 20,
	INTEL_RENDER_QUEUE_FAILURE_ARENA_RELEASE = 21,
	INTEL_RENDER_QUEUE_FAILURE_ROOT_RELEASE = 22,
	// Detailed private preflight stages; these do not change the ioctl layout.
	INTEL_RENDER_QUEUE_FAILURE_RANGE_RESOLUTION = 23,
	INTEL_RENDER_QUEUE_FAILURE_ARENA_TICKET = 24,
	INTEL_RENDER_QUEUE_FAILURE_COMMAND_SNAPSHOT = 25,
	INTEL_RENDER_QUEUE_FAILURE_STREAM_ANALYSIS = 26,
	INTEL_RENDER_QUEUE_FAILURE_STREAM_CLASSIFICATION = 27,
	INTEL_RENDER_QUEUE_FAILURE_SETUP_PLAN = 28,
	INTEL_RENDER_QUEUE_FAILURE_SETUP_AUXILIARY = 29,
	INTEL_RENDER_QUEUE_FAILURE_SETUP_AUXILIARY_BIND = 30,
	INTEL_RENDER_QUEUE_FAILURE_SETUP_IMAGE_BIND = 31,
	INTEL_RENDER_QUEUE_FAILURE_SETUP_SNAPSHOT = 32,
	INTEL_RENDER_QUEUE_FAILURE_SETUP_SNAPSHOT_SIZE = 33,
	INTEL_RENDER_QUEUE_FAILURE_SETUP_IMAGE_BUILD = 34,
	INTEL_RENDER_QUEUE_FAILURE_SETUP_IMAGE_VALIDATE = 35,
	INTEL_RENDER_QUEUE_FAILURE_DRAW_PREFLIGHT = 36
};

// Input: struct_size and abi_version. Output: PCI identity, generation, and
// operations implemented by this kernel ABI. VM_BIND reports software PPGTT
// management only until queue submission and retirement are implemented.
// A larger caller struct_size is accepted when bufferLength covers it, but
// the kernel reads and writes only this known 64-byte prefix.
struct intel_render_device_info {
	uint32_t struct_size;
	uint32_t abi_version;
	uint32_t vendor_id;
	uint32_t device_id;
	uint32_t revision_id;
	uint32_t graphics_generation;
	uint32_t capabilities;
	uint32_t engine_mask;
	uint32_t reserved[8];
};

/* V1 exposes CPU-visible pageable memory only. No GPU address or DMA
 * capability is implied by creating or mapping one of these objects. */
struct intel_render_buffer_create {
	uint32_t struct_size;
	uint32_t abi_version;
	uint32_t flags;
	uint32_t reserved;
	uint64_t size;
	uint64_t handle;
	uint64_t allocation_size;
};

struct intel_render_buffer_reference {
	uint32_t struct_size;
	uint32_t abi_version;
	uint64_t handle;
	uint64_t reserved;
};

struct intel_render_buffer_map {
	uint32_t struct_size;
	uint32_t abi_version;
	uint32_t area_id;
	uint32_t reserved;
	uint64_t handle;
	uint64_t address;
	uint64_t size;
};

/* Installs a per-client PPGTT mapping for a pinned BO. This enables page-table
 * management only; the current ABI has no queue submission, so the root is
 * not published to hardware and this does not authorize GPU execution. */
struct intel_render_vm_bind {
	uint32_t struct_size;
	uint32_t abi_version;
	uint32_t flags;
	uint32_t reserved;
	uint64_t handle;
	uint64_t gpu_address;
};

/* ANV's driver-owned null-initialized 8 GiB heap. The kernel maps this with
 * Gen12 2 MiB null PDE leaves; this operation is not general sparse binding. */
struct intel_render_vm_null_range {
	uint32_t struct_size;
	uint32_t abi_version;
	uint32_t flags;
	uint32_t reserved;
	uint64_t gpu_address;
	uint64_t size;
};

// A queue is private to the buffer session that creates it. Queue submit takes
// only a session-owned BO handle and byte range; it never accepts a GPU or
// physical address. The initial ABI is synchronous: success means execution,
// completion, context switch-away, TLB invalidation, and resource retirement
// have all been proven by the kernel owner. Failures after possible publication
// retain all resources and fault the queue until owner recovery proves safety.
struct intel_render_queue_create {
	uint32_t struct_size;
	uint32_t abi_version;
	uint32_t flags;
	uint32_t reserved;
	uint64_t handle;
};

struct intel_render_queue_reference {
	uint32_t struct_size;
	uint32_t abi_version;
	uint32_t reserved;
	uint32_t reserved2;
	uint64_t queue_handle;
};

struct intel_render_queue_submit {
	uint32_t struct_size;
	uint32_t abi_version;
	uint32_t flags;
	// Must be zero on input. On failure, the owner returns the failing stage.
	uint32_t failure_stage;
	uint64_t queue_handle;
	uint64_t command_buffer_handle;
	uint64_t command_offset;
	uint64_t command_size;
	uint64_t sequence;
};

// Scratch-aware queue submit. The first 56 bytes retain the queue-submit
// prefix; struct_size is exactly 72 for this distinct opcode. Scratch names
// a disposable, 8-byte-aligned qword wholly inside a session-owned buffer.
// The owner redirects accepted post-sync writes and discards their contents.
struct intel_render_queue_scratch_submit {
	uint32_t struct_size;
	uint32_t abi_version;
	uint32_t flags;
	uint32_t failure_stage;
	uint64_t queue_handle;
	uint64_t command_buffer_handle;
	uint64_t command_offset;
	uint64_t command_size;
	uint64_t sequence;
	uint64_t scratch_buffer_handle;
	uint64_t scratch_offset;
};

enum intel_render_queue_failure_info_flag {
	INTEL_RENDER_QUEUE_FAILURE_INFO_STATUS_VALID = 1u << 0,
	INTEL_RENDER_QUEUE_FAILURE_INFO_RESULT_VALID = 1u << 1,
	INTEL_RENDER_QUEUE_FAILURE_INFO_DETAIL0_VALID = 1u << 2,
	INTEL_RENDER_QUEUE_FAILURE_INFO_DETAIL1_VALID = 1u << 3,
	INTEL_RENDER_QUEUE_FAILURE_INFO_CLEANUP_VALID = 1u << 4
};

enum intel_render_queue_failure_result_kind {
	INTEL_RENDER_QUEUE_FAILURE_RESULT_NONE = 0,
	INTEL_RENDER_QUEUE_FAILURE_RESULT_STATUS = 1,
	INTEL_RENDER_QUEUE_FAILURE_RESULT_BOOLEAN = 2,
	INTEL_RENDER_QUEUE_FAILURE_RESULT_ENUM = 3
};

enum intel_render_queue_failure_detail_kind {
	INTEL_RENDER_QUEUE_FAILURE_DETAIL_NONE = 0,
	INTEL_RENDER_QUEUE_FAILURE_DETAIL_COMMAND_RANGE = 1,
	INTEL_RENDER_QUEUE_FAILURE_DETAIL_ARENA_TICKET = 2,
	INTEL_RENDER_QUEUE_FAILURE_DETAIL_ANALYZER_REPORT = 3,
	INTEL_RENDER_QUEUE_FAILURE_DETAIL_STREAM_CLASSIFICATION = 4,
	INTEL_RENDER_QUEUE_FAILURE_DETAIL_SETUP_PLAN = 5,
	INTEL_RENDER_QUEUE_FAILURE_DETAIL_AUXILIARY_LAYOUT = 6,
	INTEL_RENDER_QUEUE_FAILURE_DETAIL_SNAPSHOT_SIZE = 7,
	INTEL_RENDER_QUEUE_FAILURE_DETAIL_OWNER_IMAGE = 8,
	INTEL_RENDER_QUEUE_FAILURE_DETAIL_QUEUE_TRANSACTION = 9,
	INTEL_RENDER_QUEUE_FAILURE_DETAIL_OWNER_IMAGE_GATE = 10,
	INTEL_RENDER_QUEUE_FAILURE_DETAIL_TRANSACTION_TRACE = 11,
	INTEL_RENDER_QUEUE_FAILURE_DETAIL_DRAW_PREFLIGHT = 12
};

// The draw-preflight detail carries an operation ID and one bounded operand.
enum intel_render_draw_preflight_operation {
	INTEL_RENDER_DRAW_STAGE_STATE = 1,
	INTEL_RENDER_DRAW_VERTEX_PROGRAM = 2,
	INTEL_RENDER_DRAW_PIXEL_PROGRAM = 3,
	INTEL_RENDER_DRAW_COLOR_TARGET = 4,
	INTEL_RENDER_DRAW_SAMPLED_RESOURCES = 5,
	INTEL_RENDER_DRAW_PLAN = 6,
	INTEL_RENDER_DRAW_AUXILIARY_ALLOCATE = 7,
	INTEL_RENDER_DRAW_AUXILIARY_BIND = 8,
	INTEL_RENDER_DRAW_IMAGE_BIND = 9,
	INTEL_RENDER_DRAW_COMMAND_SNAPSHOT = 10,
	INTEL_RENDER_DRAW_BUILD_IMAGE = 11,
	INTEL_RENDER_DRAW_VERIFY_MAPPING = 12,
	INTEL_RENDER_DRAW_SAMPLED_VIEW = 13
};

// Transaction trace: detail0 bytes 0..3 are phase, forcewake stage, domain,
// and workCalled. operation_result is the forcewake group error. detail1 is
// phase-specific (remaining microseconds, bootstrap report, or client report).
enum intel_render_transaction_phase {
	INTEL_RENDER_TX_GROUP = 1,
	INTEL_RENDER_TX_STATE = 2,
	INTEL_RENDER_TX_BOOTSTRAP_INPUT = 3,
	INTEL_RENDER_TX_BOOTSTRAP_BUDGET = 4,
	INTEL_RENDER_TX_BOOTSTRAP_STATE = 5,
	INTEL_RENDER_TX_BOOTSTRAP_REQUEST = 6,
	INTEL_RENDER_TX_BOOTSTRAP_EVIDENCE = 7,
	INTEL_RENDER_TX_BOOTSTRAP_COMMIT = 8,
	INTEL_RENDER_TX_CLIENT_CLOCK = 9,
	INTEL_RENDER_TX_CLIENT_IMAGE = 10,
	INTEL_RENDER_TX_CLIENT_TRANSACTION = 11,
	INTEL_RENDER_TX_CALLBACK_COMPLETE = 12,
	INTEL_RENDER_TX_FINAL_POWER = 13,
	INTEL_RENDER_TX_FINAL_DMA = 14,
	INTEL_RENDER_TX_FINAL_OWNERSHIP = 15,
	INTEL_RENDER_TX_CSB_BUDGET = 16,
	INTEL_RENDER_TX_CSB_EVENT = 17,
	INTEL_RENDER_TX_CSB_POLL = 18,
	INTEL_RENDER_TX_COMPLETION_SAFE = 19,
	INTEL_RENDER_TX_COMPLETION_VISIBLE = 20,
	INTEL_RENDER_TX_NONCE = 21,
	INTEL_RENDER_TX_COMPLEMENT = 22,
	INTEL_RENDER_TX_SEQUENCE = 23,
	INTEL_RENDER_TX_IDLE_READ = 24,
	INTEL_RENDER_TX_IDLE_BIT = 25,
	INTEL_RENDER_TX_FINAL_SAFE = 26,
	INTEL_RENDER_TX_CLIENT_CSB = 27
};

// detail0 for OWNER_IMAGE_GATE identifies the first owner-side queue gate that
// failed. detail1 contains only the bounded input or state documented by that
// operation; operation_status/result retain the native status or bool result.
enum intel_render_queue_owner_image_operation {
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_NONE = 0,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BACKING_NOT_READY = 1,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BACKING_ALREADY_ATTEMPTED = 2,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BACKING_APERTURE_QUERY = 3,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BACKING_ALLOCATE = 4,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BACKING_APERTURE_RANGE = 5,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BACKING_GGTT_RANGE = 6,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BACKING_MAPPING_OVERLAP = 7,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BACKING_RENDER_OVERLAP = 8,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BACKING_QUEUE_OVERLAP = 9,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_RENDER_BUFFER_HANDLE = 10,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_QUEUE_NOT_READY = 11,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_QUEUE_HANDLE = 12,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_SUBMISSION_SEQUENCE = 13,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BOOTSTRAP_INITIALIZED = 14,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BOOTSTRAP_DEFAULT_CONTEXT = 15,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BOOTSTRAP_RETIRED = 16,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BOOTSTRAP_SHUTDOWN = 17,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BOOTSTRAP_LIFECYCLE = 18,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BOOTSTRAP_OBSERVATION = 19,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BOOTSTRAP_GROUP_REUSE = 20,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BOOTSTRAP_RENDER_OWNER = 21,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BOOTSTRAP_DIRECT_DMA = 22,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BOOTSTRAP_CSB_STATE = 23,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BOOTSTRAP_CSB_ACCEPTED = 24,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_BOOTSTRAP_CSB_TAG = 25,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_INITIAL_AWAY_TAG = 26,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_ANV_PROFILE = 27,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_COOKIE_MAPPING = 28,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_QUEUE_BEGIN = 29,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_QUEUE_SEQUENCE_WIDTH = 30,
	INTEL_RENDER_QUEUE_OWNER_IMAGE_OP_COMPLETION_OUTPUTS = 31
};

// Input: struct_size, abi_version, and queue_handle; all other fields must be
// zero. Output: the first owner failure and any separate cleanup failure from
// the last failed submit on this open descriptor. detail0/detail1 are bounded
// values whose meanings are given by detail_kind. For ANALYZER_REPORT,
// detail0[63:32] is the packet header, detail0[31:0] is the dword offset, and
// detail1 is the GPU address. This is separate so queue-submit stays stable.
struct intel_render_queue_failure_info {
	uint32_t struct_size;
	uint32_t abi_version;
	// Input must be zero. Output contains the valid-field mask above.
	uint32_t flags;
	uint32_t failure_stage;
	uint64_t queue_handle;
	int32_t operation_status;
	int32_t operation_result;
	uint32_t result_kind;
	uint32_t detail_kind;
	uint32_t cleanup_stage;
	int32_t cleanup_status;
	uint64_t detail0;
	uint64_t detail1;
};

#if defined(__cplusplus)
extern "C" {
#endif
bool IntelRenderQueryRequestIsValid(uint32_t abiVersion, uint32_t structSize,
	size_t bufferLength);
bool IntelRenderQueryBuildResult(const struct intel_render_device_info* request,
	size_t bufferLength, uint32_t vendorId, uint32_t deviceId,
	uint32_t revisionId, uint32_t graphicsGeneration, uint32_t capabilities,
	uint32_t engineMask,
	struct intel_render_device_info* result);
bool IntelRenderAdmitPrivateRcs(bool enabled, uint32_t effectiveUid,
	struct intel_render_device_info* info);
bool IntelRenderAdmitPublicRcs(bool enabled, bool publicEnabled,
	struct intel_render_device_info* info);
bool IntelRenderBufferCreateRequestIsValid(
	const struct intel_render_buffer_create* request, size_t bufferLength);
bool IntelRenderBufferReferenceRequestIsValid(
	const struct intel_render_buffer_reference* request, size_t bufferLength);
bool IntelRenderBufferMapRequestIsValid(
	const struct intel_render_buffer_map* request, size_t bufferLength);
bool IntelRenderVmBindRequestIsValid(const struct intel_render_vm_bind* request,
	size_t bufferLength);
bool IntelRenderVmNullRangeRequestIsValid(
	const struct intel_render_vm_null_range* request, size_t bufferLength);
bool IntelRenderQueueCreateRequestIsValid(
	const struct intel_render_queue_create* request, size_t bufferLength);
bool IntelRenderQueueReferenceRequestIsValid(
	const struct intel_render_queue_reference* request, size_t bufferLength);
bool IntelRenderQueueSubmitRequestIsValid(
	const struct intel_render_queue_submit* request, size_t bufferLength);
bool IntelRenderQueueScratchSubmitRequestIsValid(
	const struct intel_render_queue_scratch_submit* request,
	size_t bufferLength);
bool IntelRenderQueueFailureInfoRequestIsValid(
	const struct intel_render_queue_failure_info* request, size_t bufferLength);
#if defined(__cplusplus)
}
#endif

#if defined(__cplusplus)
// The per-session failure-info query is read-only and remains available after
// queue admission closes; every operation that can change queue state needs
// an admitted session.
static inline bool
IntelRenderQueueRequiresAdmission(uint32_t opcode)
{
	return opcode != INTEL_RENDER_IOCTL_QUEUE_FAILURE_INFO;
}

static_assert(sizeof(intel_render_device_info) == 64,
	"intel_render_device_info ABI size");
static_assert(offsetof(intel_render_device_info, capabilities) == 24,
	"intel_render_device_info capabilities offset");
static_assert(sizeof(intel_render_buffer_create) == 40,
	"intel_render_buffer_create ABI size");
static_assert(sizeof(intel_render_buffer_reference) == 24,
	"intel_render_buffer_reference ABI size");
static_assert(sizeof(intel_render_buffer_map) == 40,
	"intel_render_buffer_map ABI size");
static_assert(sizeof(intel_render_vm_bind) == 32,
	"intel_render_vm_bind ABI size");
static_assert(sizeof(intel_render_vm_null_range) == 32,
	"intel_render_vm_null_range ABI size");
static_assert(sizeof(intel_render_queue_create) == 24,
	"intel_render_queue_create ABI size");
static_assert(sizeof(intel_render_queue_reference) == 24,
	"intel_render_queue_reference ABI size");
static_assert(offsetof(intel_render_queue_reference, queue_handle) == 16,
	"intel_render_queue_reference queue handle offset");
static_assert(sizeof(intel_render_queue_submit) == 56,
	"intel_render_queue_submit ABI size");
static_assert(offsetof(intel_render_queue_submit, failure_stage) == 12,
	"intel_render_queue_submit failure stage offset");
static_assert(offsetof(intel_render_queue_submit, sequence) == 48,
	"intel_render_queue_submit sequence offset");
static_assert(sizeof(intel_render_queue_scratch_submit) == 72,
	"intel_render_queue_scratch_submit ABI size");
static_assert(offsetof(intel_render_queue_scratch_submit,
	scratch_buffer_handle) == 56,
	"intel_render_queue_scratch_submit scratch handle offset");
static_assert(offsetof(intel_render_queue_scratch_submit, sequence) == 48,
	"intel_render_queue_scratch_submit base prefix sequence offset");
static_assert(offsetof(intel_render_queue_scratch_submit, scratch_offset) == 64,
	"intel_render_queue_scratch_submit scratch offset offset");
static_assert(sizeof(intel_render_queue_failure_info) == 64,
	"intel_render_queue_failure_info ABI size");
static_assert(offsetof(intel_render_queue_failure_info, queue_handle) == 16,
	"intel_render_queue_failure_info queue handle offset");
static_assert(offsetof(intel_render_queue_failure_info, detail0) == 48,
	"intel_render_queue_failure_info detail offset");
#endif

#endif // INTEL_EXTREME_RENDER_DEVICE_H
