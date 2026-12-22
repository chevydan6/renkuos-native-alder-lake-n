# Mesa 26.3.0 ANV patch set

This patch targets the Mesa 26.3.0 source archive pinned for the RenkuOS
ANV work (SHA-256
`91d729aa68bb89e4ec857841300bbe922bcb3e52b1f97566ca83930d3b28343a`).

The series in this directory is 0001-0032, 0053, 0054, 0056-0060, 0064-0077
and 0080-0086. No files 0033-0052, 0055, 0061-0063, 0078 or 0079 exist.
Sections below that describe those numbers are history. Their changes were
folded into later patches (the private RCS path into 0069, for example) or
dropped. Read the patch files, not this README, for what the series applies.

Patch `0086` drops draws with no instances or no vertices/indices on the
RenkuOS kernel, which rejects them, and the rejection would lose the device.
Vulkan allows such draws and they do nothing. It also prints one line to
stderr for the first draw over the kernel's limits (one instance, first
instance 0, at most 1 << 20 vertices/indices). Such a draw still reaches the
kernel, which rejects it. `build/scripts/tests/test_renkuos_skip_draw` checks
both cases.

Patch `0053` restores the RenkuOS WSI source overlay that was present in the
retained V80 native build source but missing from the pristine Mesa archive
and earlier numbered patch series. It adds the presenter/readback sources and
the Haiku WSI hooks required before `0059` can apply. The patch is generated
from `.worktrees/v80-host-transfer-map/mesa-v80-e65b-fivefile/src/vulkan/wsi`
and is now the reproducible source input; the prior worktree itself is not a
build dependency. Verify the 0053 patch SHA through the build note.

Verify the source archive against the SHA-256 above before extraction. Apply the
complete numbered patch series to a pristine source directory with
`build/scripts/apply_mesa_anv_patches <mesa-source-dir>`. It uses GNU `patch`
because this series contains zero-context insertion hunks, checks the source
version, and applies patches in numeric order. It rejects an already-patched or
incompatible tree. Re-extract the pinned archive if a patch fails partway
through.

Before package staging, `build/scripts/check_mesa_anv_patch_level` requires
the binary markers of 0032, 0064-0077 and 0080-0085. The markers of the debug
and trace patches (0064, 0065, 0067, 0068, 0070, 0073, 0075-0077 and 0080)
are required only while that patch file is in this directory. Later patches
use them as context, so they can't be removed yet without regenerating the
patches that follow. The check emits deterministic
metadata containing every numbered patch payload hash and the required marker
hashes. The package script checks the staged DSO and extracts the final package
to verify its DSO is identical to the validated build input; it writes a
detached note binding the package hash to those identities. Jam keeps that
note outside the runtime package so the system-image delta stays at the ANV
DSO. Patch 0064 changes
no default capture setting: binary dump records are emitted only when
`ANV_DEBUG=shader-dump` is explicitly set.

Patch `0033` adds a controlled RenkuOS RCS discovery path for lab images.
`RENKUOS_PRIVATE_RCS=1` selects the private query during enumeration,
and logical device creation repeats admission on its own descriptor. The
kernel only admits the owner of an open session with effective UID 0 when
the image's `intel_extreme_private_rcs` driver setting is enabled. The private
query describes synchronous RCS execution. The ordinary query retains its
public capability checks, including the context isolation requirement.

`0001-anv-select-gfx-targets.patch` adds `-Dintel-vulkan-gfx=...` so a
single-driver ANV build can compile only the selected per-generation libraries
and internal shader bundles. The default `all` retains every GFX generation
supported by ANV. Other Intel consumers such as Iris or HasVK keep the shared
shader bundle set broad.

`0002-anv-kmd-backend-device-queue-lifecycle.patch` routes context/VM
lifecycle, device-status checks, and queue-engine lifecycle through ANV's KMD
backend table. It also validates that a backend has its mandatory operations
before ANV uses it. It is an interface refactor; RenkuOS discovery, kernel
services, and hardware submission are not implemented by this patch.

`0003-anv-kmd-backend-physical-device.patch` moves physical-device parameter
queries and memory-type initialization through that same table. It validates
the two callbacks before physical-device setup.

`0004-anv-select-build-profiles.patch` adds `-Dintel-perf-metrics=...` to
select Intel performance-query metric sets and `-Dintel-jay=...` to control
the JAY compiler. Metrics default to `all`. JAY defaults to `auto`: it stays
enabled for selected ANV generations that use it and whenever Iris is also
built; an N100-only ANV profile can omit it. Explicit `enabled` and `disabled`
values remain available for developer builds.

`0005-anv-kmd-backend-register-policy.patch` moves two GFX12 register
permissions into the KMD backend table: disabling HiZ planes and programming
the state-cache performance fix. The current i915 backend permits both writes;
Xe permits neither, matching Mesa's existing behavior. A native backend should
leave each permission false until its command validator accepts that register.
The patch adds assertions for the i915/Xe policy and passes the selected ANV
generation flags into `anv_tests`.

`0006-anv-native-renkuos-discovery.patch` adds a Haiku-only ANV enumerator for
`/dev/gpu/intel_render_*` and validates the shared `RenderDevice.h` query
before considering a node. Its gate requires N100 identity, Gen12, buffer,
VM, queue, sync, render-engine support, and the ANV backend's object, VM,
queue, timeline-sync, validated-submit, and device-status operations. The
kernel reports CPU-visible buffer objects and software VM binding when the
per-client services open. GPU-usable BO, engine, queue, and sync capabilities
are absent, and the native ANV backend-operation mask is incomplete, so the
callback correctly returns no Vulkan device. Configure the Haiku build with
`-Drenkuos-private-headers=<path-to-headers/private/graphics/intel_extreme>`.

For an N100 GFX 12.0 build, configure with `-Dintel-vulkan-gfx=120`,
`-Dintel-rt=disabled`, and `-Dintel-elk=false`. Mesa CLC still needs LLVM to
generate Intel's internal shader kernels.

The Linux GFX 12.0 build completed `src/intel/vulkan/libvulkan_intel.so` with
one ANV generation library, one Intel shader bundle, and 13 GFX 12.0
translation units. The full target was then rebuilt after applying patches
`0002` and `0003` to an isolated copy of the pinned source. Ninja completed the
patched production graph and relinked the driver. The resulting 24 MB x86-64
ELF has SHA-256
`4fecc76b4a2c470fadcfaaad7c3976dcdc75a4f154cb9df8860d242dedb95a59`; `readelf`
confirms it still needs `libdrm.so.2`. The temporary build used the existing
GFX 12.0 build graph and the local LLVM/SPIR-V library search path. A standalone
runtime check confirmed the completeness helper rejects either missing
physical-device callback; the integrated `anv_tests` target was not run in that
earlier validation. This is a Linux build artifact, not a RenkuOS-native ICD,
and it has not been loaded on the N100.

After applying patches `0001`–`0005` to the pinned source, the GFX 12.0 ANV
shared library and `anv_tests` target rebuilt successfully. Meson reported
`1/1 intel - mesa:anv_tests OK`; the test includes the KMD capability
assertions. This validates Linux ANV code and policy wiring, not native device
discovery, submission, or GPU rendering on RenkuOS.

The build-profile patch was also built with GFX 12.0, ADL metrics, and JAY
omitted; the linked library is 17,522,192 bytes. The matching GFX 12.0 build
with all metric sets and JAY enabled is 24,127,352 bytes, so the selected
profile reduces this Linux driver artifact by 6,605,160 bytes (27.4%). The
profile check also confirms `intel-jay=auto` retains JAY when ANV and Iris are
both selected; the GFX 12.0 ANV shared library and Iris archive both built in
that configuration. These are build-closure measurements, not source-checkout
size or native RenkuOS runtime results; the artifact still depends on
`libdrm.so.2`.

See [ANV-N100-KMD-PORT-MAP.md](ANV-N100-KMD-PORT-MAP.md) for the selected
build-graph audit, KMD-type branch categories, and the native service gaps
identified in the current RenkuOS kernel interfaces.

Patch `0006` has a standalone discovery-gate test and Haiku-only device scan.
The gate test passes with the RenkuOS UAPI header; native Meson/kernel builds
and N100 execution remain pending.

`0007-anv-native-renkuos-kmd.patch` adds a Haiku-only ANV KMD backend for the
current RenkuOS buffer ABI. It wires buffer create, map, unmap, and destroy to
the render-node ioctls and reports the object-operation bit. Patch
`0008-anv-renkuos-vm-bind.patch` connects ordinary ANV BO bind/unbind callbacks
to the per-client VM ioctls and enforces 4 KiB VA alignment. Sparse binding
returns `VK_ERROR_FEATURE_NOT_PRESENT`. The kernel reports CPU-buffer and
software-VM capabilities, but no root publication, queue submission,
synchronization, device status, or physical-device initialization exists, so
the Vulkan gate stays closed. Patch `0008` applies to the `0007` backend and
the pinned allocator source. Native Haiku Mesa build and N100 execution remain
pending. `IntelN100Gen12TlbInvalidate.h` now factors the bounded Gen12 engine
invalidation sequence used during native setup, but is not yet tied to
per-client VM root updates or retirement. The kernel buffer service now offers
a private root-use lease with display-independent, read-only DMA admission,
reservation revalidation, bind/unbind exclusion, and explicit publication
states; an attempted or published root cannot be released until retirement is
recorded. No queue consumes these callbacks yet.
These patches do not remove the `dep_libdrm` slot from ANV's Meson graph.
On Haiku, Mesa sets that dependency to `null_dep` when KMS DRM is unavailable.

`0009-anv-isolate-renkuos-kmd-sources.patch` excludes the i915 and Xe
submission implementations from Haiku builds while keeping the shared ANV
generation code. The native KMD selector dispatches RenkuOS explicitly and
returns no backend for Linux KMD types; a Haiku test covers those results.
Linux builds retain both existing backends. The patch-stack check applied
`0007`, `0008`, and `0009` in order to scratch copies of the affected files
from the pinned source tree. The nine excluded C translation units contain
3,532 lines and 126,776 source bytes in the pinned Mesa tree.
This removes Linux submission implementations from the native build closure;
it does not complete the RenkuOS queue or remove the `dep_libdrm` slot. A native
build and final-link audit are still required.

## Full source replay — 2026-11-28

The pinned archive was extracted into a fresh temporary directory and patches
`0001`–`0009` were applied in order with `patch --batch --forward --fuzz=0
-p1`. All nine commands succeeded and produced no reject files. Patch `0008`
reported three `-1` line offsets; it used zero fuzz. The complete resulting
source tree matched a separate reviewed replay byte-for-byte. The archive
SHA-256 is
`91d729aa68bb89e4ec857841300bbe922bcb3e52b1f97566ca83930d3b28343a`; the
corrected `0008` and `0009` hashes are respectively
`b8c1ecd6ea2dce962ad0a7745879c1bc27c54a38fa2e505232dd0030bf1fa0f2` and
`50aeca7d84d11fc3c5f25d932575bd91b7485354f3a2141bdf39bcf87551a739`.
The tree fingerprint is
`73abb6e5c5c0f2175f043c74f6f523e5f9808300c6d4a15f810170865eb97395` over
13,750 sorted entries (relative path, entry type, mode, file-content SHA-256,
or symlink target).

This is a reproducible source-application check only. No Mesa configure,
compile, package, final-link audit, ANV load, N100 execution, or GPU workload
was part of this replay. Native discovery and public submission remain gated.

The kernel submission arena validates its kernel-owned snapshots before
allowing slots into the submit-ready state. `SnapshotChain` copies an ordered
primary chain, accepts only first-level PPGTT links to the next supplied batch,
rewrites those checked links to kernel-owned slots, and validates the rewritten
chain. The Gen12 allowlist otherwise accepts MI_NOOP, restricted PIPE_CONTROL
flushes and immediate PPGTT post-sync writes, PPGTT MI_STORE_DATA_IMM dword
writes to mapped writable BOs, and a final MI_BATCH_BUFFER_END. ANV rendering
streams remain unsupported. The queue is unimplemented and unadvertised; full
packet, address, register, cache-visibility, root-publication, and retirement
handling is still required. The current change passed a host C++11 header
syntax compile and the focused `intel_n100_client_vm_test` and
`intel_n100_gen12_batch_validator_test` host tests. No hardware queue consumes
the arena yet. A retired root lease remains recorded until cleanup but no
longer authorizes range checks, copies, validation, or new submission. Validation
reports include the result, batch index, dword offset, packet header, packet
count, and rejected destination address for kernel-side diagnostics.

`0010-renkuos-gfx120-no-compaction.patch` adds a compiler configuration bit that
disables EU instruction compaction only for the RenkuOS KMD at GFX 12.0. ANV
sets it immediately after compiler creation and before shader UUID or disk-cache
identity is computed; the bit is included in compiler configuration identity.
The patch applies cleanly after `0001`–`0009` to the pinned Mesa 26.3.0 source.
The modified ANV/compiler sources and test were built; the focused policy test
passed and the full `anv_tests` suite passed 13/13. Independent review confirmed
the gate, cache identity, initialization ordering, and encoder selection. The
policy test does not inspect final emitted instruction length or compaction
bits. The current RenkuOS discovery path still cannot construct a physical
device, so this override has not been exercised by a live native ANV runtime or
N100. The GFX120 shader-effect scanner currently rejects compact instructions
and accepts only its documented static sampled-read and render-target-write
subset; it is a fail-closed preflight component, not general shader validation.

`0011-haiku-disable-unsupported-oa-sysfs.patch` prevents the Haiku build from
using Linux DRM sysfs device discovery and reports OA metrics unavailable for
the RenkuOS KMD, which does not implement the i915/Xe OA stream interface. It
preserves the Linux i915/Xe paths and keeps unsupported performance queries
disabled on RenkuOS.

`0012-haiku-anv-image-modifier-state.patch` keeps ANV's internal image
modifier bookkeeping available on Haiku while withholding the DRM modifier and
dma-buf Vulkan extensions from the RenkuOS KMD, which has no dma-buf interface.

`0013-haiku-anv-state-wait-fallback.patch` supplies the ANV allocator's
low-frequency concurrent pool-growth wait/wake path with a pthread condition
variable when Mesa futex support is unavailable. Linux and other supported
futex paths remain unchanged.

`0014-remove-unused-libdrm-include.patch` removes an unused `xf86drm.h`
include from `anv_device.c`; native Haiku builds do not link libdrm.

`0015-haiku-exclude-libdrm-enumerator.patch` excludes ANV's DRM-node
physical-device constructor when RenkuOS discovery is selected. That path
remains fail-closed until the native physical-device construction path is
implemented; Linux DRM enumeration remains unchanged.

`0016-remove-unused-syscall-include.patch` removes a Linux syscall header from
ANV's test-only GEM stub; the file does not use syscall declarations. This lets
the focused ANV unit-test targets compile against the Haiku SDK.

`0017-anv-discovery-test-prototype.patch` declares the RenkuOS discovery test
entry point before its definition, satisfying Mesa's `-Wmissing-prototypes`
policy without weakening compiler diagnostics.

`0018-haiku-disable-drm-sync-copy.patch` leaves ANV's DRM sync-payload copy
callback unset when the RenkuOS discovery backend is selected. Native sync
payload copying is unsupported until the RenkuOS execution backend provides
it; Vulkan synchronization operations requiring that callback remain rejected
by Mesa's existing `VK_ERROR_FEATURE_NOT_PRESENT` path.

`0019-anv-slab-test-generation-flags.patch` gives the slab BO unit test the
same configured ANV hardware-generation defines as the main ANV tests; it
previously included `anv_private.h` without any generation enabled.

`0020-anv-kmd-lifecycle-haiku-test.patch` makes the lifecycle unit test check
that the Linux i915/Xe backends are absent and the native RenkuOS backend stays
incomplete until queue/device operations are implemented.

`0021-anv-null-va-heap-bind.patch` maps only ANV's exact driver-owned 8 GiB
null-initialized VA heap through RenkuOS's dedicated Gen12 null-range ioctls.
It rejects BO bindings, non-null ranges, queued or synchronized sparse work,
misalignment, and out-of-range addresses; the kernel remains responsible for
its own ABI validation. This removes the unconditional ANV device-init failure
at null-heap setup but does not enable normal sparse binding, root publication,
queue submission, Vulkan discovery, or GPU execution. The request-shape test
passed on the physical N100 CPU as part of the `RenkuOS.*` ANV test filter
(3/3); `/dev/gpu` is absent, so no null-range ioctl or GPU operation was
executed during that run.

`0022-anv-renkuos-synchronous-queue-submit.patch` adds ANV queue create/destroy,
single-batch submission, and synchronous completion callbacks over the private
render queue ABI. It rejects chained or multiple batch BOs and requires CPU
wait/signal support from every `vk_sync` before submitting. The backend
operation mask and discovery gate remain closed: Mesa currently selects DRM
sync objects and has no native CPU wait/signal `vk_sync` provider, and the
kernel owner has not yet wired its production queue to hardware publication,
completion, and retirement. The
Haiku-target `anv_tests` binary passed the focused KMD/RenkuOS CPU filter 4/4 on
the N100; this did not enumerate a Vulkan device or execute GPU work.

`0023-anv-renkuos-host-cpu-sync.patch` adds a native host-side binary sync type
using Mesa's C11 mutex and monotonic condition variable helpers, and wraps it
with Mesa's generic timeline sync type for timeline semaphores. ANV selects
these sync types only for RenkuOS. External sync-handle import/export remains
unsupported. This makes the queue's synchronous CPU wait/signal contract
available to ANV; it does not establish hardware queue completion.

`0024-anv-renkuos-binary-wait-consume.patch` consumes direct binary semaphore
wait payloads after successful synchronous queue submission, while preserving
wait-and-signal aliases. It gives emulated timeline points a distinct sync type
so a binary wait does not reset a timeline value, and uses the selected native
sync type for ANV's queue-private sync objects. The RenkuOS ANV tests and ICD
cross-built with this patch; the Haiku test binary and any GPU behavior still
require target validation.

`0025-anv-select-sync-type-by-capability.patch` selects the registered timeline
sync type for TRTT and sparse fallback waits, and the direct binary sync type
for ANV's internal async-submit signal. It avoids using the unset DRM syncobj
type on RenkuOS and returns `VK_ERROR_FEATURE_NOT_PRESENT` when the required
sync capability is unavailable. The focused selector assertions and both ANV
targets cross-built. The `KmdBackend.*:RenkuOS.*` filter passed 4/4 on the N100
CPU; those tests exercise policy and host synchronization without opening a GPU
device, and `/dev/gpu` was absent. This does not open queue submission or device
discovery gates.

`0026-anv-renkuos-native-device-callbacks.patch` adds RenkuOS physical-device
memory initialization from Haiku's system-memory query, a single coherent LLC
UMA memory type, render-session capability validation during logical-device
setup, and queue-before-session teardown checks. Its
`anv_renkuos_device_session_is_supported()` predicate is called from logical
device setup and rejects a short or wrong-version ABI record, non-Intel/N100
Gen12 identity, missing CPU-buffer-object, buffer-object, VM_BIND,
queue-submit, synchronization or RCS-isolation capability, absent RCS engine,
or nonzero reserved fields. The
focused regression exercises each missing capability and malformed session
case. It supplies lifecycle callbacks required by ANV's backend completeness
predicate while leaving the backend operation mask at CPU BO plus VM and
Vulkan device discovery closed. Queue status can only report Mesa's already-
latched device-lost state; the private ABI has no independent hardware
reset/status query, and the kernel queue has not yet demonstrated
completion/retirement on hardware.

`0027-anv-renkuos-native-physical-device.patch` connects the native enumerator
to ANV's physical-device lifecycle and appends successful devices to Mesa's
instance list. The candidate helper owns each opened node descriptor until the
constructor has duplicated it, then closes it once on success, gate rejection,
or constructor failure. It keeps discovery gated on the existing RenderDevice
capabilities and backend operation mask, and rejects candidates unless ANV's
context-isolation invariant holds. RenkuOS stops advertising external memory,
semaphore and fence sharing, rejects memory-fd import/export, and excludes the
i915 GEM helpers omitted from the Haiku build. The Haiku cross-build of `anv_tests` and
`libvulkan_intel.so` succeeds;
the test binary is not runnable on the Linux build host, and no target or GPU
execution is claimed.

`0028-anv-renkuos-no-ccs-image-policy.patch` clears the effective AUX-map
capability after KMD parameter setup for RenkuOS, which suppresses Gen12 queue
init AUX-map writes. It also disables AUX usage in image layouts, compression
queries, and DRM modifier queries/creation while preserving other KMDs' CCS
support. The focused `RenkuOS.Gfx120ImageAuxPolicy` test and all 14 `anv_tests`
passed on the Linux host; no RenkuOS build or hardware execution is claimed.

`0029-anv-renkuos-context-isolation-capability.patch` makes ANV require the
explicit `INTEL_RENDER_CAP_RCS_CONTEXT_ISOLATION` capability in addition to an
available RCS engine before mapping Mesa's `has_context_isolation` flag. Its
discovery checks cover missing isolation, isolation with RCS, and isolation
without RCS. The kernel does not advertise this capability yet; ANV device
creation and public submission remain gated pending owner-context and physical
isolation qualification. The patch and ANV tests cross-built from the pinned
source; the Haiku test binary was not run on the Linux host, and no N100
execution is claimed.

`0030-anv-renkuos-terminate-primary-batches.patch` disables ANV's primary
batch-to-batch chaining optimization for RenkuOS and puts any even-dword
alignment NOOP before `MI_BATCH_BUFFER_END`, leaving the end command in the
last dword submitted by the single-batch queue ABI. Its lifecycle regression
checks both alignment parities, the terminal opcode and submitted length, and
that i915/Xe retain their existing chainability policy. This covers
single-batch primary finalization; the queue backend still rejects command
buffers requiring multiple batch BOs, and secondary-buffer execution is not
qualified for submission. Discovery and public submission remain gated, so
this is an ABI-shape regression, not hardware validation.

`0031-anv-renkuos-retry-bo-unbind-on-close.patch` retries VM unbind from the
RenkuOS BO close callback. Mesa still reaches `gem_close` after an earlier
unbind callback fails; the native callback now preserves the BO if unbind
continues to fail (including an active root lease), and destroys it only when
unbind succeeds or confirms that no VM mapping exists. It releases a VA
reservation retained by `anv_bo_finish` only after the retry succeeds or
confirms no mapping; when ANV's first unbind already succeeded, the null heap
prevents a double free.
The backend unit test covers failed retry retention, successful retry and VA
reuse, and the already-freed path. Target retirement and cleanup remain
unverified until N100 hardware is attached.

`0032-anv-renkuos-preserve-vma-on-bind-failure.patch` fixes the distinct BO
allocation failure path where Mesa freed a VMA immediately after
`vm_bind_bo()` failed, before the RenkuOS BO close callback could retry the
unbind. The RenkuOS path now attempts unbind before freeing the VMA and keeps
the reservation on failure; the close callback can release it after a later
successful retry, while persistent failure leaves the kernel BO and VA
reserved for session cleanup. The backend test covers cleanup failure,
successful close retry and permanent failure. No queue or discovery gate is
changed.

`0033-anv-renkuos-private-rcs-admission.patch` lets the controlled diagnostic
request a kernel-authorized private RCS session. ANV reauthorizes its logical
device descriptor, keeps the public capability query independent, and reports
the native owner failure details on submission errors. The V25 N100 run
reached `vkCreateDevice` through this path.

`0034-anv-renkuos-initialize-vm-page-alignment.patch` initializes ANV's memory
alignment to the 4 KiB granularity of RenderDevice VM bindings. On V25 the
RenkuOS backend left this field unset, which tripped the alignment assertion
while initializing the logical-device VA heaps. The backend test now checks
the alignment and uses the current submit ABI's zero-initialized failure stage.

`0035-anv-renkuos-preserve-native-ioctl-status.patch` recovers Haiku's native
status from `errno` when libc returns `-1`. BO close can then distinguish an
already-absent binding from a busy or failed unbind. `RENKUOS_ANV_TRACE=1`
prints ioctl entry and result records during controlled diagnostics. V26
timed out before the flat workload saved any output and reported only `-1`
from the unbind retry. The trace records preserve the first native error.

`0036-anv-haiku-grow-state-table-backing-on-demand.patch` grows the Haiku
state-table file before mapping each new extent. Haiku's BFS reserves blocks on
file extension, so reserving a 1 GiB file per state pool can exceed the entire
boot volume. The table keeps its existing growth limit and shared mappings.
The host regression exercises initial size, growth, a failed resize, updates
through both mappings, and the size limit.

`0037-anv-release-state-table-waiters-on-growth-failure.patch` marks a table
unavailable after a failed growth and wakes threads waiting for it. Issued
entries remain mapped. Pending and later reservations fail until teardown.
The pool callers return allocation failure before using an invalid entry and
keep chunks without metadata reserved until the pool is torn down.
The host regression injects a resize failure with a concurrent waiter and
checks that both callers and a later retry return an error. A second host
regression checks pool insertion and the return of a chunk after metadata
allocation fails.

`0038-anv-renkuos-map-command-staging-outside-null-range.patch` places
RenkuOS command staging BOs in the regular VA heap. The separate null range
remains reserved, and the render owner continues to validate and execute its
own command image. V28's eighth ordinary bind failed in the position of the
first command staging BO. The trace now records the BO name, handle, address,
and size for each bind. The host test checks the heap selection for RenkuOS
and Xe.

`0039-anv-renkuos-use-owner-context-restore-for-constant-buffers.patch`
omits the client-side `CS_DEBUG_MODE2` write for admitted GFX120 private
queues. The render owner sets constant-buffer address mode in the required
context restore profile before it publishes a client transaction. V29
reached the upstream context-isolation assertion before submission. The
host regression checks that the private path emits no register write and
that ordinary queue initialization still requires isolation for the write.

`0040-anv-renkuos-trace-rejected-command-words.patch` includes up to 128
dwords from the mapped application command buffer in an opt-in failure trace.
This lets the kernel's reported dword offset be compared with the batch
that ANV generated. V30 reached the owner with a 424-byte initialization
batch and exposed the analyzer's obsolete multisample packet encoding.

V31 advanced past that packet and captured the initialization batch through
its first rejected `CS_CHICKEN1` write. Patches `0041` and `0042` omit
register writes for state the owner already restores and the unused GFX12
surface-base scratch register write. Patch `0043` uses the owner's private
raster defaults and matching initial L3 partition. The L3 change is scoped
to the default setup call and the expected partition. Patch `0044` defers
the instruction heap base and limit until command buffers need shader
access. The device-initialization batch runs before the heap's first BO is
bound. Client register-write and mapping validation remain in effect.

V32 completed native ANV initialization on the N100. The flat workload
then found an uninitialized modifier field in ordinary image creation.
Patch `0045` initializes Haiku's `vk_image` modifier field to the same
no-modifier sentinel used by the other platforms that store the field.

V33 reached fragment shader compilation. Patch `0046` installs the ANV
performance callback on the RenkuOS compiler before the shared BRW
compiler selects a fragment dispatch width.

Patch `0054` emits the full drawing rectangle before private GFX120 BLORP
render operations. Patch `0055` caps the VS URB entry count to the
memory owner's 256 KiB budget and preserves the entry size and start
needed by BLORP's vertex fetcher. The 128-byte copy entries are limited
to 1,792 when the available range begins at 32 KiB.

The N100 candidate archives list the exact Mesa diagnostic overlay and
the SHA-256 identities of the packaged runtime. The native queue
diagnostics used to collect command and shader evidence are in that
overlay. Those early candidates kept public submission disabled.

Patch `0057` constrains the GFX120 RenkuOS workaround BO fallback bindless
surface SBA operand to the hardware's low 48 bits. Ordinary source addresses
continue through their established validation. The public CTS trace confirmed
the producer changed precisely the bindless high dword in both affected
batches. The combined owner candidate then passed device info, sampler
creation, 128-byte allocation, fence and triangle on the physical N100.

Patch `0058` sizes recording-owned GFX120 RenkuOS graphics push data to its
32-byte read units and initializes the rounded allocation. The logical
producer copies keep their original bounds. Physical RenkuMark diagnostics
captured the full previously rejected 320-byte range in the padded allocation.
RenkuMark's staged owner admission and sampled presentation remain under test.

Patch `0059` tracks changes to the native view surface extent and
reconfigures the CPU-assisted presenter when replacing a swapchain.
The physical ordinary-user N100 fixture verified 256×256, 256×128 and
128×256, including acquisition failure for the replaced chains and
successful image reuse for all three extents.

Patch `0060` reports the unavailable extended descriptor modes on RenkuOS
GFX120. The physical RM001 r7 diagnostic selected Granite's conventional
descriptor sets and emitted a binding-table sampler send that passed the
existing host shader-effects check. Owner admission still stops at the
captured active vertex constant packet before the frame can render.

Patch `0061` selects SIMD8 for ordinary RenkuOS GFX120 fragment draws.
Explicit dispatch overrides and shaders requiring a fixed dispatch width keep
their existing behavior. The diagnostic ICD passed independent flat, indexed
and textured draw checks on the N100 without shader debug overrides.

Patch `0062` expresses a dedicated-allocation preference for non-sparse
RenkuOS host-transfer images. Granite honors this preference. On the N100
this allowed RM002 to create its 64×64 texture and reach queue submission.
Applications can still suballocate, so the backend also needs nonzero-offset
mapping support. This preference alone does not qualify host image copy.

Patch `0063` maps an interior range of a RenkuOS buffer object through the
kernel's whole-buffer mapping interface. ANV checks the logical range before
translating it to the backing allocation. It tracks each granted view and
releases the kernel mapping when the final view is unmapped. The host
regression is `3rdparty/mesa/tests/run-anv-renkuos-map-host.py`.

Patch `0064` adds an opt-in, bounded capture of the exact post-relocation
shader bytes passed to ANV's shader-heap upload. With `ANV_DEBUG=shader-dump`,
the existing MDA archive records the bytes with a separate
`ANV_SHADER_CAPTURE_0064.marker` member. Short binary entry names carry the
source hash, stage, actual shader-heap GPU virtual address, and declared size
to stay within the ustar filename limit. Archive
failure remains diagnostic-only and never fails Vulkan device creation or
submission. This supports correlation with owner snapshot evidence; it does
not claim the owner readback matched unless the owner-side range and bytes
are independently verified.

Patch `0065` propagates tar padding, end-marker, flush and seek failures from
the MDA writer into its sticky error state. This lets the optional 0064 capture
stop after a failed member write; it does not turn archive failures into Vulkan
errors. `3rdparty/mesa/tests/test_mda_tar_writer_errors.c`, run through
`build/scripts/tests/test_apply_mesa_anv_tar_error_patch`, injects failures in
the byte-backed and streamed writer paths against the pinned Mesa 26.3.0 source.

Patch `0066` restores the exact capability and backend-operation checks for
the optional private/validated RCS path, records that mode on the physical
device, and supplies the native WSI callbacks required by the RenkuOS overlay.
The context-isolated path remains separate. Private-mode swapchain advertising
remains disabled unless `RENKUOS_EXPERIMENTAL_WSI` is explicitly enabled;
unsupported or partial capability masks are rejected.

Patch `0067` keeps an explicitly configured `MDA_OUTPUT_DIR` fail-closed.
If that directory cannot be created, the optional archive is skipped instead
of silently redirecting output into the application working directory. This
prevents a guest capture from landing at an unexpected path; the application
continues without debug archive output.

Patch `0068` adds the explicit `RENKUOS_ANV_UPLOAD_CAPTURE_ONLY=1` mode. It
retains the same `anv-shaders` MDA archive, 0064 marker, and raw upload member
format while suppressing the legacy assembly entries only in that mode. With
the existing per-upload count and byte limits, this mode bounds the complete
archive to the raw payload total plus tar metadata and padding. At teardown it
writes a bounded summary member with attempted/captured/skipped counts, bytes,
writer errors, and a completeness flag. Skips and write failures also produce a
runtime log marker; the capture indexer rejects missing or incomplete summaries.

Patch `0071` records wall time on the guest's monotonic `system_time()`
clock, in microseconds. Enable the existing `RENKUOS_ANV_TRACE=1` before
creating the queue and native swapchain. Each buffer stops accepting
samples at its limit. Allocation failure skips that trace. The new rows
go to stderr at object teardown. The existing per-ioctl prints remain
part of the measured workload. Crashes can leave no timing rows.

* `RENKU_ANV` covers the first 366 private scratch ioctl calls including
  the existing trace prints. `i` starts at zero. A successful `seq` is the
  owner transaction number within this queue. The owner also assigns a
  separate global image sequence. Check the launch and command sizes.
* `RENKU_WSI` covers the first 180 admitted presents per swapchain. `i`
  starts at zero and `image` identifies a reused swapchain slot. The
  begin-to-submitted interval includes common WSI submission work. The
  wait and retrace pairs bracket the readback fence and WaitForRetrace.
  Subsequent stamps mark bitmap initialization, start and end of the
  pixel conversion, return from DrawBitmap and entry to present_end.
  The drawn interval includes SetViewBitmap. Missing stages remain zero.
  Require successful results before computing durations. Neither these
  host intervals nor an ioctl duration measures GPU execution alone.
* `RENKU_CPU_SCOPE` records the CPU count and the executing processor's
  APERF/MPERF capability. On supported systems with one to four CPUs,
  `RENKU_CPU` samples successful indices 0, 16, ... 176. The query runs
  after the end stamp, before releasing the image, outside WSI locks.
  Its time is recorded separately and contributes to frame latency.
  `enabled` is a decimal mask. Slots are in CPU index order. Use the
  first sample to prime the shared kernel history. Exclude failed calls,
  disabled CPUs, zero Hz and long gaps. Active time is cumulative busy
  time in microseconds for the entire CPU. Frequency is an estimate over
  active cycles since a prior kernel measurement. Other callers and the
  kernel cache affect that interval.

Run `build/scripts/tests/test_apply_mesa_anv_present_timing_patch` on
an x86 host with the Mesa 26.3.0 source directory patched through 0070
as its argument. It uses a fake guest clock, CPU queries and presentation
backend to exercise the timing helpers and the readback fence path.

Patch `0072` adds the experimental retrace publication path. It requires
`RENKUOS_WSI_PHASE=1` at runtime. Leaving it unset preserves the existing
presentation path. The ANV library must include
`RENKUOS_ANV_PATCH_0072_RETRACE_PUBLICATION` even when the experiment is
disabled. Package staging and build-note verification check this marker
independently of any runtime evidence.

### 0073 — Primary batch count rejection

With RENKUOS_ANV_TRACE enabled, a rejected render primary with zero or
multiple batch objects logs the queue handle, object count, ANV total
batch size and backend VkResult before queue error translation. The
counter includes any secondary work. It does not measure submitted
bytes. The transport still requires one object. There is no batch
flattening, retry or change to the submission limit.

### 0074 — Linear private render primary

On the private RCS path, ANV can join up to 16 main batch allocations
within the first 128 KiB of primary storage. This is the sum of the
8, 8, 16, 32 and 64 KiB allocations observed during image staging.
Only direct first-level links to the next main allocation are removed.
Each run begins on a qword boundary. The final batch end stays last.
Command buffers retain their original storage for replay. A coherent
temporary buffer holds one linear copy until the synchronous transport
returns. The owner takes a separate immutable snapshot, validates the
complete stream and its resources, and retains the execution image
through retirement. No internal link is submitted separately.

An extended private scratch request identifies streams larger than
16 KiB. Smaller submissions use the existing format. Ordinary public
submissions and sync-only operations retain their previous behavior.
The owner can still reject unsupported rendering operations. Run
3rdparty/mesa/tests/batch-count/test.py with the absolute Mesa build
directory to exercise the queue using a host transport stub.

### 0075 — Inspect indirect state after private transfer rejection

Set both `RENKUOS_ANV_TRACE=1` and `RENKUOS_ANV_TRANSFER_TRACE=1` to
record the mapped state of a rejected private linked primary. The extra
trace is disabled by default. It requires zero sequence and matching owner
draw-preflight failure information with no cleanup failure. It leaves
submission results, signaling and the public ABI unchanged.

Each draw records its two vertex buffers, two binding table entries,
sampler 0 and both surface descriptors. Reads must fit one mapped BO in
the expected device state pool. The trace never follows the image payload
addresses in the descriptors. Treat this as private diagnostic data.
Incomplete captures cannot establish any draw dependency. Even a complete
trace describes mapped userspace state at failure, without proving owner
permissions, GPU execution or retirement.

### 0076 — Inspect state after the first mixed frame rejection

Enable RENKUOS_ANV_TRACE and RENKUOS_ANV_FRAME_STATE together for a
private diagnostic. The additional trace runs only after a failed joined
primary with K's stream-analysis result, no sequence and no cleanup error.
The packet walker checks the command layout before collecting state from
mapped device pools. Each trace row names the pointer packet by dword.
Zero table entries are recorded without following them. The trace stops
on a failed pool lookup. It leaves queue results unchanged.

A complete trace describes userspace tables, nonzero surface entries,
sampler records and selected fixed state. It cannot establish the backing
image contents, shader access, ownership, visibility or GPU completion.
