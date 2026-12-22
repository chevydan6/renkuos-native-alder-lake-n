// SPDX-License-Identifier: MIT
#include "intel_n100_q2009c_copy_fixture.h"

enum ShortCopyCase {
	kOriginal, kInterior, kAliased, kTruncatedSource, kTruncatedTarget,
	kReadOnlyTarget, kBadConstants, kStaleTicket, kBadMask, kCorruptShader,
	kShort32, kShort24, kWrongSourceChannels, kWrongTargetChannels,
	kMismatchedSizes, kMisalignedSource,
	kFourRows, kSmallSourceBo, kSmallTargetBo, kWrongPitch, kPartialRect, kLastRowMissing
};

static int
CheckShortCopy(ShortCopyCase scenario, uint32 rowWidth = 0)
{
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	static Memory memory = {};
	static Vm vm;
	const Vm::Backend backend = {&memory, Memory::Retain, Memory::Release,
		Memory::Table, Memory::FreeTable, Memory::Pin, Memory::Unpin,
		&memory, Memory::Valid};
	alignas(4096) static uint8 command[8192], slot[4096], scratch[8192];
	alignas(4096) static uint8 instruction[2 << 20], dynamic[2 << 20];
	alignas(4096) static uint8 table[2 << 20], surfaces[2 << 20], bindless[2 << 20];
	alignas(4096) static uint8 source[1 << 20], destination[1 << 20];

	const uint64 commandGpu = UINT64_C(0xeffeffff5000);
	const uint64 scratchGpu = UINT64_C(0xeffeffffe000);
	const bool multi = scenario >= kFourRows;
	const uint64 sourceGpu = multi ? UINT64_C(0xeffeff000000) : UINT64_C(0xeffeff800000);
	const uint64 targetGpu = multi ? UINT64_C(0xeffefee00000) : UINT64_C(0xeffeff600000);
	const size_t bytes = rowWidth != 0 ? rowWidth * 16
		: multi ? sizeof(source) : scenario == kShort32 ? 32 : scenario == kShort24
		|| scenario == kWrongSourceChannels || scenario == kWrongTargetChannels
		|| scenario == kMisalignedSource ? 24 : 64;
	const size_t src = scenario == kTruncatedSource ? sizeof(source) - (bytes - 16)
		: scenario == kInterior ? 0x110 : scenario == kMisalignedSource ? 4 : 0;
	const size_t dst = scenario == kTruncatedTarget ? sizeof(destination) - (bytes - 16)
		: scenario == kInterior ? 0xff0 : scenario == kShort32 ? 64 : scenario == kShort24 ? 128 : 0;
	// The 32/24-byte targets are BLORP reconstructions. C captured the
	// 64-byte target and D captured the four-row target.
	const uint32 width = multi ? 16384 : bytes == 24 ? 3 : bytes / 16;
	const float widthFloat = width;
	uint32 widthBits;
	memcpy(&widthBits, &widthFloat, sizeof(widthBits));
	const uint32 heightBits = multi && scenario != kPartialRect ? 0x40800000 : 0x3f800000;
	const uint32 pos[] = {widthBits, heightBits, 0, 0, heightBits, 0, 0, 0, 0};
	const uint32 entries[] = {0x3ffe2000, 0x3ffe2040};
	uint32 target[16];
	memcpy(target, kQ2Target, sizeof(target));
	// Q2-009-D on V113 used the identical command and FS bytes as C.
	// The destination is captured, the source is reconstructed from BLORP.
	target[2] = multi ? 0x00033fff : width - 1;
	target[3] = multi ? 0x0003ffff : bytes - 1;
	target[8] = uint32(targetGpu);
	if (scenario == kWrongPitch)
		target[3] -= 16;
	target[8] += dst;
	if (bytes == 24)
		target[0] = 0x221d4000;
	if (scenario == kWrongTargetChannels)
		target[7] = 0x09410000;
	memcpy(surfaces + 0x2000, target, sizeof(target));
	target[8] = uint32((scenario == kAliased ? targetGpu : sourceGpu) + src);
	if (scenario == kLastRowMissing)
		target[2] -= 1 << 16;
	if (scenario == kMismatchedSizes) {
		target[2] = 1;
		target[3] = 31;
	}
	if (bytes == 24 && scenario != kWrongSourceChannels)
		target[7] = 0x09410000;
	memcpy(surfaces + 0x2040, target, sizeof(target));
	memcpy(table + 0x20000, entries, sizeof(entries));
	memcpy(command, kQ2Batch, sizeof(kQ2Batch));
	memcpy(instruction + 0x100, kQ2Program, sizeof(kQ2Program));
	memcpy(dynamic + 0x54000, pos, sizeof(pos));
	memcpy(dynamic + 0x54040, kN100V78CopyVaryings, sizeof(kN100V78CopyVaryings));
	memcpy(dynamic + 0x440c0, kN100V78CopySampler, sizeof(kN100V78CopySampler));
	memcpy(dynamic + 0x44040, kN100V78CopyCcViewports, sizeof(kN100V78CopyCcViewports));
	memcpy(dynamic + 0x44080, kN100V78CopyColorCalc, sizeof(kN100V78CopyColorCalc));
	memcpy(dynamic + 0x48000, kN100V78CopyBlend, sizeof(kN100V78CopyBlend));
	if (scenario == kBadConstants)
		dynamic[0x54040 + 19] ^= 0x80;
	if (scenario == kBadMask)
		dynamic[0x48007] = 0x80;
	if (scenario == kCorruptShader)
		instruction[0x100 + 32] ^= 1;
	static uint8 expected[sizeof(source)];
	// Encode the word offset across all four rows. Page or row swaps must
	// change the expected output even at identical offsets within a page.
	for (size_t i = 0; i < bytes; i += 4) {
		const uint32 tag = uint32(i / 4) * UINT32_C(0x9e3779b1) + 13;
		memcpy(expected + i, &tag, sizeof(tag));
	}
	memset(source, 0x71, sizeof(source));
	memset(destination, 0xa5, sizeof(destination));
	if (scenario != kTruncatedSource)
		memcpy(source + src, expected, bytes);
	REQUIRE(vm.Initialize(backend, IntelN100DirectoryUncached));
	REQUIRE(vm.Bind(100, command, commandGpu, sizeof(command), 3, true));
	REQUIRE(vm.Bind(101, source, sourceGpu, sizeof(source) - (scenario == kSmallSourceBo ? 4096 : 0), 3, true));
	REQUIRE(vm.Bind(102, destination, targetGpu, sizeof(destination) - (scenario == kSmallTargetBo ? 4096 : 0), 3, scenario != kReadOnlyTarget));
	REQUIRE(vm.Bind(103, scratch, scratchGpu, sizeof(scratch), 3, true));
	REQUIRE(vm.BindKernelOwned(104, slot, 0x2000000, sizeof(slot), 3, false));
	REQUIRE(vm.Bind(105, instruction, UINT64_C(0x300000000), sizeof(instruction), 3, true));
	REQUIRE(vm.Bind(106, table, UINT64_C(0xc0000000), sizeof(table), 3, true));
	REQUIRE(vm.Bind(107, surfaces, UINT64_C(0x100000000), sizeof(surfaces), 3, true));
	REQUIRE(vm.Bind(108, bindless, UINT64_C(0x140000000), sizeof(bindless), 3, true));
	REQUIRE(vm.Bind(109, dynamic, UINT64_C(0x3c0000000), sizeof(dynamic), 3, true));
	static Arena arena;
	const Arena::SlotConfig slotConfig = {104, 0x2000000, slot, sizeof(slot)};
	REQUIRE(arena.Initialize(vm, &slotConfig, 1));
	uint64 root = 0, lease = 0, ticket = 0;
	REQUIRE(vm.AcquireRoot(root, lease));
	Vm::ClientRange selected = {};
	REQUIRE(vm.ResolveClientBufferRangeForSnapshot(lease, 100, 0, sizeof(kQ2Batch), false, selected));
	REQUIRE(arena.Acquire(ticket) && arena.Snapshot(ticket, lease, commandGpu, sizeof(kQ2Batch)));
	const Arena::ChainEntry entry = {ticket, commandGpu, sizeof(kQ2Batch)};
	static RenderQueuePreflight proof = {};
	Analyzer::Report report = {};
	REQUIRE(arena.AnalyzeRenderStream(lease, &entry, 1, proof.workspace, proof.analysis,
		&report, Analyzer::RenderStageState::kBtpAlignment32Byte, scratchGpu + 0x100)
		== Analyzer::Success);
	REQUIRE(proof.analysis.IsSingleTypedDraw() && proof.analysis.rectangleCopy.valid);
	static RenderQueueStorage storage;
	storage.arena = &arena;
	RenderBufferSession session = {};
	session.vm = &vm;
	const auto bindingsBefore = vm.BindingCount();
	uint64 presentedTicket = ticket;
	if (scenario == kStaleTicket) {
		REQUIRE(arena.Cancel(ticket) && arena.Acquire(ticket) && ticket != presentedTicket);
		REQUIRE(arena.Snapshot(ticket, lease, commandGpu, sizeof(kQ2Batch)));
	}
	memset(command, 0xcd, sizeof(kQ2Batch));
	bool bound = false;
	const bool built = RenderQueuePrepareSingleDraw(&session, &storage, lease, presentedTicket,
		selected, sizeof(kQ2Batch), &proof, bound);
	const bool oversized = rowWidth > 16384;
	const bool success = scenario == kOriginal || (scenario == kInterior && !oversized)
		|| scenario == kShort32 || scenario == kShort24 || scenario == kFourRows;
	dprintf("host short copy case=%d bytes=%zu built=%d operation=%u reason=%d\n",
		int(scenario), bytes, int(built), unsigned(proof.drawTrace.operation), int(proof.drawTrace.reason));
	uint32 operation = oversized ? INTEL_RENDER_DRAW_COLOR_TARGET
		: INTEL_RENDER_DRAW_VERIFY_MAPPING;
	switch (scenario) {
		case kCorruptShader:
			operation = INTEL_RENDER_DRAW_PIXEL_PROGRAM;
			break;
		case kSmallTargetBo:
		case kWrongPitch:
		case kReadOnlyTarget:
		case kTruncatedTarget:
		case kWrongTargetChannels:
			operation = INTEL_RENDER_DRAW_COLOR_TARGET;
			break;
		case kLastRowMissing:
		case kSmallSourceBo:
		case kAliased:
		case kTruncatedSource:
		case kWrongSourceChannels:
		case kMismatchedSizes:
		case kMisalignedSource:
			operation = INTEL_RENDER_DRAW_SAMPLED_RESOURCES;
			break;
		case kStaleTicket:
			operation = INTEL_RENDER_DRAW_COMMAND_SNAPSHOT;
			break;
		case kPartialRect:
		case kBadConstants:
		case kBadMask:
			operation = INTEL_RENDER_DRAW_BUILD_IMAGE;
			break;
		default:
			break;
	}
	REQUIRE(success == built && !storage.ownerFaulted && proof.drawTrace.operation == operation);
	REQUIRE(bound == (operation >= INTEL_RENDER_DRAW_COMMAND_SNAPSHOT)
		&& storage.drawBound == bound && storage.auxiliaryBound == bound);
	if (success) {
		REQUIRE(bound && storage.drawBound && proof.drawPlan.sampled.shortLinearCopy);
		const void* frozenSource = NULL;
		for (size_t i = 0; i < storage.drawImage.resourceCount; ++i) {
			const auto& span = storage.drawImage.resources[i];
			if (span.kind == Snapshot::kSampledImage || span.kind == Snapshot::kRenderTarget) {
				REQUIRE(span.byteSize == bytes && span.mappingBytes == ((bytes + 4095) & ~size_t(4095)));
				for (size_t j = bytes; j < span.mappingBytes; ++j)
					REQUIRE(static_cast<const uint8*>(span.ownerCpu)[j] == 0);
			}
			if (span.kind != Snapshot::kSampledImage)
				continue;
			REQUIRE(frozenSource == NULL && !span.gpuWrites && span.sourceGpu == sourceGpu + src
				&& span.byteSize == bytes && span.sourceBytes == bytes);
			frozenSource = span.ownerCpu;
		}
		memset(source + src, 0xef, bytes);
		REQUIRE(frozenSource != NULL && memcmp(frozenSource, expected, bytes) == 0);
		RenderQueueTransactionContext request = {};
		request.session = &session;
		request.storage = &storage;
		request.lease = lease;
		REQUIRE(RenderQueueCaptureCompletionOutputs(&session, &storage, lease, proof,
			request.completionOutputs, request.clientTargetGpu, request.clientTargetBytes,
			request.ownerTargetCpu));
		REQUIRE(request.completionOutputs.count == 1 && request.clientTargetGpu == targetGpu + dst
			&& request.clientTargetBytes == bytes);
		// Model GPU output only. The real completion callback publishes it.
		memcpy(request.ownerTargetCpu, frozenSource, bytes);
		REQUIRE(!RenderQueueWritebackOutput(&request) && destination[dst] == 0xa5);
		REQUIRE(vm.BeginRootPublication(lease) && vm.ConfirmRootPublished(lease));
		REQUIRE(RenderQueueWritebackOutput(&request) && vm.ConfirmRootRetired(lease));
	} else {
		REQUIRE(storage.drawImage.cpuBase == NULL && vm.RootStateFor(lease) == Vm::RootLeaseAcquired);
	}
	for (size_t i = 0; i < sizeof(destination); ++i) {
		const bool copied = success && i >= dst && i - dst < bytes;
		REQUIRE(destination[i] == (copied ? expected[i - dst] : 0xa5));
	}
	if (success)
		REQUIRE(vm.ReleaseRoot(lease, true));
	if (scenario == kStaleTicket)
		REQUIRE(!arena.Cancel(presentedTicket) && arena.OutstandingCount() == 1);
	REQUIRE(arena.Cancel(ticket) && arena.OutstandingCount() == 0);
	if (success)
		REQUIRE(RenderQueueReleaseDrawImageLocked(&session, &storage, 0, true));
	RenderQueueClearPreflightEvidence(&storage);
	REQUIRE(storage.shaderEvidenceCount == 0 && storage.renderTargetMetadataCount == 0);
	if (!success && bound)
		REQUIRE(RenderQueueReleaseDrawImageLocked(&session, &storage, lease, false));
	// The test provides its own slot and models a quiescent context here.
	// Actual switch-away and session reclamation require kernel receipts.
	REQUIRE(arena.Uninitialize());
	storage.arena = NULL;
	REQUIRE(RenderQueueReleaseArenaLocked(&session, &storage, success ? 0 : lease));
	if (!success)
		REQUIRE(vm.ReleaseRoot(lease, true));
	REQUIRE(vm.RootLeaseCount() == 0 && vm.BindingCount() == bindingsBefore
		&& sMappedPages == 0 && storage.drawArea < 0 && storage.auxiliaryArea < 0
		&& !storage.drawBound && !storage.auxiliaryBound);
	for (uint64 i = 100; i <= 109; ++i)
		REQUIRE(vm.Unbind(i, false));
	REQUIRE(vm.Release() && memory.pinCount == memory.unpinCount);
	for (bool used : memory.used)
		REQUIRE(!used);
	return 0;
}
