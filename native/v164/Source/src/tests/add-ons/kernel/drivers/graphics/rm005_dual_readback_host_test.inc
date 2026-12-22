// SPDX-License-Identifier: MIT
// Included by the production owner host harness after the VM/arena shims.
#include "rm005_dual_readback_fixture.h"

enum DualReadbackCase {
	kDualPhysicalRejection, kDualSharedAllocation, kDualSeparateAllocation,
	kDualOverlappingOutputs, kDualWrongOwner, kDualBadTable, kDualBadSampler, kDualTruncatedDestination,
	kDualWrongDestinationQPitch, kDualV91dCaptured, kDualV91dWrongSourceQPitch,
	kDualV91dRejectedCleanup, kDualV78WrongSourceQPitch, kDualV91dDirect,
	kDualDepthCandidateDoesNotUsePairFallback
};


// V91D paired readback, RM005-paired-readback.stdout, GPU descriptor
// addresses 0x100004000 and 0x100004080. Their owner identities and
// indirect slot locations in this V91 command fixture are reconstructed.
static const uint32 kV91dReadbackDestinations[2][16] = {
	{
		0x231d4000, 0xe0000060, 0x017f01ff, 0x000007ff,
		0x00000000, 0x00000100, 0x00000000, 0x09770000,
		0x40000000, 0x00000007, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000,
	},
	{
		0x231d4000, 0xe0000060, 0x017f01ff, 0x000007ff,
		0x00000000, 0x00000100, 0x00000000, 0x09770000,
		0x400c0000, 0x00000007, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000,
	}
};


// V91D source slots at 0x100004040 and 0x1000040c0. The physical
// copy's common sampler at 0x3c00440c0 also matches the V78 fixture.
static const uint32 kV91dReadbackSources[2][16] = {
	{
		0x231d7000, 0xe0000060, 0x017f01ff, 0x000007ff,
		0x00000000, 0x00080100, 0x00000000, 0x09770000,
		0xfbe00000, 0xffffeffe, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000,
	},
	{
		0x231d7000, 0xe0000060, 0x017f01ff, 0x000007ff,
		0x00000000, 0x00080100, 0x00000000, 0x09770000,
		0xfbec0000, 0xffffeffe, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000,
	}
};
static const uint32 kV91dSampler[4] = {0x00024000, 0, 0, 0x0007e492};


static int
CheckDualReadback(DualReadbackCase scenario)
{
	const uint64 commandGpu = UINT64_C(0xeffeffe6c000);
	const uint64 scratchGpu = UINT64_C(0xeffeffffe000);
	const bool v91d = scenario == kDualV91dCaptured
		|| scenario == kDualV91dWrongSourceQPitch
		|| scenario == kDualV91dRejectedCleanup
		|| scenario == kDualV91dDirect
		|| scenario == kDualDepthCandidateDoesNotUsePairFallback;
	const uint32 tableOffset = v91d ? 0x60000 : 0x40000;
	const uint32 geometryOffset = v91d ? 0x5c000 : 0x60000;
	const uint64 tableBase = UINT64_C(0xc0000000) + tableOffset;
	const uint64 surfaceBase = UINT64_C(0x100000000);
	const uint64 sourceBase = UINT64_C(0xeffefbe00000);
	const uint64 destBase = UINT64_C(0x740000000);
	const size_t poolBytes = 2 * 1024 * 1024;
	const size_t heapBytes = 64 * 1024 * 1024;
	const size_t imageBytes = 512 * 384 * 4;
	const bool separate = scenario == kDualSeparateAllocation || scenario == kDualWrongOwner;
	uint64 secondDest = destBase + imageBytes;
	if (separate)
		secondDest = UINT64_C(0x750000000);
	else if (scenario == kDualOverlappingOutputs)
		secondDest = destBase + 0x10000;
	else if (scenario == kDualTruncatedDestination)
		secondDest = destBase + heapBytes - 0x10000;
	const uint64 destGpu[] = {destBase, secondDest};

	// The batch, VM_BIND ranges and handles below are physical V91 evidence.
	// V91 did not print the indirect tables, descriptors, code, vertices, source
	// pixels, or the chosen byte offsets in the destination BO. Supply two
	// full 512x384 transfers with V91D destination descriptors and reconstructed
	// V78 source state. V81T's separately captured MRT descriptors locate color A at +0
	// and B at +0xc0000 in the scene heap. The host destination offsets, their
	// distinct seed bytes, the owner slot and any extra BO are test inputs.
	alignas(4096) static uint8 command[8192], scratch[8192], slot[4096];
	alignas(4096) static uint8 shaders[poolBytes], table[poolBytes], surfaces[poolBytes];
	alignas(4096) static uint8 bindless[poolBytes], dynamic[poolBytes];
	alignas(4096) static uint8 scene[heapBytes], destinations[heapBytes], extraDestination[imageBytes];
	memcpy(command, kV91DualReadbackBatch, sizeof(kV91DualReadbackBatch));
	// The two physical command images differ in just the SBA and four geometry
	// addresses. The V91D VM_BIND handles and slot offsets below belong
	// to this same submission. Lease generations and pixels are host inputs.
	if (v91d) {
		uint32* words = (uint32*)command;
		words[17] = 0xc0060041;
		words[59] = 0xc005c000;
		words[63] = 0xc005c040;
		words[288] = 0xc005c080;
		words[292] = 0xc005c0c0;
	}
	memcpy(shaders, kN100V78StandaloneCopyFragment, sizeof(kN100V78StandaloneCopyFragment));
	memcpy(dynamic + 0x44040, kN100V78CopyCcViewports, sizeof(kN100V78CopyCcViewports));
	memcpy(dynamic + 0x44080, kN100V78CopyColorCalc, sizeof(kN100V78CopyColorCalc));
	memcpy(dynamic + 0x440c0, v91d ? kV91dSampler : kN100V78CopySampler, sizeof(kV91dSampler));
	memcpy(dynamic + 0x48000, kN100V78CopyBlend, sizeof(kN100V78CopyBlend));
	if (scenario == kDualBadSampler || scenario == kDualV91dRejectedCleanup)
		memset(dynamic + 0x440c0, 0xff, sizeof(kN100V78CopySampler));
	const uint32 positions[] = {0x44000000, 0x43c00000, 0, 0, 0x43c00000, 0, 0, 0, 0};
	for (unsigned i = 0; i < 2; ++i) {
		memcpy(dynamic + geometryOffset + 0x80*i, positions, sizeof(positions));
		memcpy(dynamic + geometryOffset + 0x40 + 0x80*i, kN100V78CopyVaryings, sizeof(kN100V78CopyVaryings));
		const uint64 src = sourceBase + i * imageBytes;
		const uint64 addresses[] = {destGpu[i], src};
		for (unsigned j = 0; j < 2; ++j) {
			const uint32 offset = (v91d ? 0x4000 : 0x3000) + i * 128 + j * 64;
			uint32* desc = (uint32*)(surfaces + offset);
			if (j == 0) {
				memcpy(desc, kV91dReadbackDestinations[i], sizeof(kV91dReadbackDestinations[i]));
				if (i == 0 && scenario == kDualWrongDestinationQPitch)
					desc[1] = 0xe0000040;
			} else if (v91d) {
				memcpy(desc, kV91dReadbackSources[i], sizeof(kV91dReadbackSources[i]));
				if (i == 0 && scenario == kDualV91dWrongSourceQPitch)
					desc[1] = 0xe0000040;
			} else {
				memcpy(desc, kN100V78CopySourceSurface, sizeof(kN100V78CopySourceSurface));
				// The reconstructed 512x384 source uses rows/4 QPitch = 96.
				desc[1] = 0xe0000060;
				if (i == 0 && scenario == kDualV78WrongSourceQPitch)
					desc[1] = 0xe0000040;
				desc[2] = (383u << 16) | 511u;
				desc[3] = 2047;
			}
			desc[8] = (uint32)addresses[j];
			desc[9] = (uint32)(addresses[j] >> 32);
			if ((addresses[j] >> 47) != 0)
				desc[9] |= 0xffff0000u;
			((uint32*)(table + tableOffset + i * 32))[j] = (uint32)(surfaceBase + offset - tableBase);
		}
	}
	if (scenario == kDualBadTable)
		((uint32*)(table + 0x40020))[1] += 1;
	memset(scene, 0x4a, imageBytes);
	memset(scene + imageBytes, 0x6c, imageBytes);

	static Memory memory = {};
	static Vm vm;
	const Vm::Backend backend = {&memory, Memory::Retain, Memory::Release, Memory::Table,
		Memory::FreeTable, Memory::Pin, Memory::Unpin, &memory, Memory::Valid};
	REQUIRE(vm.Initialize(backend, IntelN100DirectoryUncached));
	struct Binding { uint64 handle, address; size_t size; void* cpu; };
	const uint64 commandHandle = v91d ? 4781 : 21041;
	const uint64 destinationHandle = v91d ? 4749 : 20169;
	const Binding bindings[] = {
		{commandHandle, commandGpu, sizeof(command), command}, {v91d ? 4722u : 20142u, UINT64_C(0x3c0000000), poolBytes, dynamic},
		{v91d ? 4723u : 20143u, surfaceBase, poolBytes, surfaces}, {v91d ? 4724u : 20144u, UINT64_C(0x140000000), poolBytes, bindless},
		{v91d ? 4725u : 20145u, UINT64_C(0xc0000000), poolBytes, table}, {v91d ? 4727u : 20147u, scratchGpu, sizeof(scratch), scratch},
		{v91d ? 4739u : 20159u, UINT64_C(0x300000000), poolBytes, shaders}, {v91d ? 4746u : 20166u, sourceBase, heapBytes, scene},
		{destinationHandle, destBase, heapBytes, destinations}
	};
	for (const Binding& b : bindings)
		REQUIRE(vm.Bind(b.handle, b.cpu, b.address, b.size, 3, true));
	if (scenario == kDualSeparateAllocation)
		REQUIRE(vm.Bind(30001, extraDestination, secondDest, imageBytes, 3, true));
	if (scenario == kDualWrongOwner)
		REQUIRE(vm.BindKernelOwned(30001, extraDestination, secondDest, imageBytes, 3, false));
	REQUIRE(vm.BindKernelOwned(30002, slot, 0x2000000, sizeof(slot), 3, false));
	static Arena arena;
	const Arena::SlotConfig config = {30002, 0x2000000, slot, sizeof(slot)};
	REQUIRE(arena.Initialize(vm, &config, 1));
	uint64 root = 0, lease = 0, ticket = 0;
	Vm::ClientRange selected = {};
	const size_t n = sizeof(kV91DualReadbackBatch);
	REQUIRE(vm.AcquireRoot(root, lease));
	REQUIRE(vm.ResolveClientBufferRangeForSnapshot(lease, commandHandle, 0, n, false, selected));
	REQUIRE(arena.Acquire(ticket) && arena.Snapshot(ticket, lease, commandGpu, n));
	const Arena::ChainEntry entry = {ticket, commandGpu, n};
	static RenderQueuePreflight proof = {};
	static RenderQueueStorage storage;
	RenderBufferSession session = {};
	session.vm = &vm;
	storage.arena = &arena;
	const size_t before = vm.BindingCount();
	const uint64 pinsBeforePreflight = memory.pinCount - memory.unpinCount;
	Analyzer::Report report = {};
	bool bound = false;
	bool built = false;
	if (scenario == kDualPhysicalRejection) {
		const auto result = arena.AnalyzeRenderStream(lease, &entry, 1, proof.workspace, proof.analysis,
			&report, Analyzer::RenderStageState::kBtpAlignment32Byte, scratchGpu + 0x100);
		REQUIRE(result == Analyzer::UnsupportedPacket && report.dwordOffset == 324
			&& report.packet == 0x784b0000);
	} else {
		auto result = Analyzer::UnsupportedPacket;
		if (scenario == kDualV91dDirect) {
			result = arena.AnalyzeRenderStream(lease, &entry, 1, proof.workspace,
				proof.analysis, &report, Analyzer::RenderStageState::kBtpAlignment32Byte,
				scratchGpu + 0x100, &proof.staged, false, false, 0, false, false, true);
		} else {
			result = arena.AnalyzeRenderStream(lease, &entry, 1, proof.workspace,
				proof.analysis, &report, Analyzer::RenderStageState::kBtpAlignment32Byte,
				scratchGpu + 0x100);
			if (result == Analyzer::UnsupportedPacket)
				result = RenderQueueAnalyzeStagedFallbacks(arena, lease, entry,
					proof.workspace, proof.analysis, report, result,
					scratchGpu + 0x100, proof.staged,
					scenario == kDualDepthCandidateDoesNotUsePairFallback);
		}
		dprintf("V91 paired command result=%u packet=%08x dword=%zu\n",
			(unsigned)result, report.packet, report.dwordOffset);
		if (scenario == kDualDepthCandidateDoesNotUsePairFallback) {
			REQUIRE(result != Analyzer::Success && !proof.staged.pairedReadback);
		} else {
		REQUIRE(result == Analyzer::Success);
		built = RenderQueuePrepareStagedImage(&session, &storage, lease, ticket, selected, proof, bound);
		dprintf("V91 paired readback built=%u bound=%u diagnostic=%u reason=%u operand=%#" B_PRIx64 "\n",
			(unsigned)built, (unsigned)bound, proof.drawTrace.operation, proof.drawTrace.reason, proof.drawTrace.operand);
		if (scenario == kDualSharedAllocation || scenario == kDualSeparateAllocation
			|| scenario == kDualV91dCaptured || scenario == kDualV91dDirect) {
			REQUIRE(built && bound && storage.drawImage.cpuBase != NULL);
			for (unsigned i = 0; i < 2; ++i) {
				const uint64 clientSource = sourceBase + i * imageBytes;
				bool found = false;
				for (size_t j = 0; j < storage.drawImage.resourceCount; ++j) {
					const auto& span = storage.drawImage.resources[j];
					if (span.sourceGpu != clientSource || span.gpuWrites || span.byteSize != imageBytes)
						continue;
					REQUIRE(!found && memcmp(span.ownerCpu, scene + i * imageBytes, imageBytes) == 0);
					found = true;
					const uint8 prior = scene[i * imageBytes];
					scene[i * imageBytes] ^= 0xff;
					REQUIRE(((const uint8*)span.ownerCpu)[0] == prior);
					scene[i * imageBytes] = prior;
				}
				REQUIRE(found);
			}
			RenderQueueTransactionContext request = {};
			request.session = &session;
			request.storage = &storage;
			request.lease = lease;
			REQUIRE(RenderQueueCaptureCompletionOutputs(&session, &storage, lease, proof,
				request.completionOutputs, request.clientTargetGpu, request.clientTargetBytes,
				request.ownerTargetCpu));
			REQUIRE(request.completionOutputs.count == 2);
			uint8* clients[] = {destinations, separate ? extraDestination : destinations + imageBytes};
			for (unsigned i = 0; i < 2; ++i) {
				const auto& output = request.completionOutputs.outputs[i];
				REQUIRE(output.gpuAddress == destGpu[i] && output.length == imageBytes
					&& output.handle == (i == 1 && separate ? 30001u : destinationHandle));
				memset((void*)output.ownerBytes, 0x71 + i, imageBytes);
			}
			REQUIRE(!RenderQueueWritebackOutput(&request));
			REQUIRE(vm.BeginRootPublication(lease) && vm.ConfirmRootPublished(lease));
			sFailOutputPage = NULL;
			const size_t firstOutputPages =
				(request.completionOutputs.outputs[0].length + 4095) / 4096;
			const size_t secondOutputPages =
				(request.completionOutputs.outputs[1].length + 4095) / 4096;
			const size_t totalOutputPages = firstOutputPages + secondOutputPages;
			for (size_t failOrdinal = 1; failOrdinal <= totalOutputPages;
				++failOrdinal) {
				sOutputMapAttempts = 0;
				sOutputMapSuccesses = 0;
				sOutputUnmapCalls = 0;
				sFailOutputMapOrdinal = failOrdinal;
				REQUIRE(!RenderQueueWritebackOutput(&request));
				REQUIRE(sOutputMapAttempts == failOrdinal
					&& sOutputMapSuccesses == failOrdinal - 1
					&& sOutputUnmapCalls == failOrdinal - 1
					&& sMappedPages == 0);
				// Copyout must not modify either destination until all pages in both
				// outputs have been mapped successfully.
				for (size_t i = 0; i < imageBytes; ++i)
					REQUIRE(clients[0][i] == 0 && clients[1][i] == 0);
			}
			sFailOutputMapOrdinal = 0;
			sOutputMapAttempts = 0;
			sOutputMapSuccesses = 0;
			sOutputUnmapCalls = 0;
			// The diagnostic pixel sample is optional. A stale/inconsistent
			// target byte count must suppress the sample before dereferencing the
			// supplied owner pointer, while valid completion outputs remain usable.
			uint8 shortOwnerSample[16] = {};
			void* savedOwnerTargetCpu = request.ownerTargetCpu;
			const size_t savedTargetBytes = request.clientTargetBytes;
			request.ownerTargetCpu = shortOwnerSample;
			request.clientTargetBytes = savedTargetBytes - 1;
			REQUIRE(RenderQueueWritebackOutput(&request) && sMappedPages == 0);
			REQUIRE(clients[0][0] == 0x71 && clients[1][0] == 0x72);
			memset(clients[0], 0, imageBytes);
			memset(clients[1], 0, imageBytes);
			request.ownerTargetCpu = savedOwnerTargetCpu;
			request.clientTargetBytes = savedTargetBytes;
			sOutputMapAttempts = 0;
			sOutputMapSuccesses = 0;
			sOutputUnmapCalls = 0;
			REQUIRE(RenderQueueWritebackOutput(&request));
			REQUIRE(sOutputMapAttempts == totalOutputPages
				&& sOutputMapSuccesses == totalOutputPages
				&& sOutputUnmapCalls == totalOutputPages && sMappedPages == 0);
			for (size_t i = 0; i < imageBytes; ++i) {
				REQUIRE(clients[0][i] == 0x71 && clients[1][i] == 0x72);
				REQUIRE(scene[i] == 0x4a && scene[imageBytes + i] == 0x6c);
			}
			REQUIRE(vm.ConfirmRootRetired(lease));
		} else {
			if (scenario == kDualV91dRejectedCleanup) {
				// A malformed sampler forces failure before owner-image publication.
				REQUIRE(!built && !bound
					&& proof.drawTrace.operation == INTEL_RENDER_DRAW_SAMPLED_RESOURCES
					&& proof.drawTrace.reason
						== IntelN100Gen12SampledResourceResolver::kInvalidDescriptor
					&& proof.drawTrace.operand == UINT64_C(0x300000000));
				REQUIRE(storage.drawImage.cpuBase == NULL
					&& storage.drawImage.resourceCount == 0
					&& !storage.drawBound && storage.drawArea < B_OK);
				REQUIRE(memory.pinCount - memory.unpinCount == pinsBeforePreflight);
				REQUIRE(arena.OutstandingCount() == 1
					&& arena.StateFor(ticket) == Arena::Staged
					&& vm.RootStateFor(lease) == Vm::RootLeaseAcquired);
				IntelN100Gen12CompletionOutputs outputs = {};
				uint64 outputGpu = 0;
				size_t outputBytes = 0;
				void* outputCpu = NULL;
				REQUIRE(!RenderQueueCaptureCompletionOutputs(&session, &storage, lease,
					proof, outputs, outputGpu, outputBytes, outputCpu));
				REQUIRE(outputs.count == 0 && outputGpu == 0
					&& outputBytes == 0 && outputCpu == NULL);
			}
			if (scenario == kDualV91dWrongSourceQPitch) {
				REQUIRE(!bound && proof.drawTrace.operation == INTEL_RENDER_DRAW_SAMPLED_RESOURCES
					&& proof.drawTrace.reason == IntelN100Gen12SampledResourceResolver::kInvalidDescriptor);
			}
			if (scenario == kDualV78WrongSourceQPitch) {
				REQUIRE(!bound && proof.drawTrace.operation == INTEL_RENDER_DRAW_SAMPLED_RESOURCES
					&& proof.drawTrace.reason == IntelN100Gen12SampledResourceResolver::kInvalidDescriptor);
			}
			if (scenario == kDualWrongDestinationQPitch) {
				REQUIRE(!bound && proof.drawTrace.operation == INTEL_RENDER_DRAW_COLOR_TARGET
					&& proof.drawTrace.reason == IntelN100Gen12RenderTargetValidator::kUnsupportedSurface
					&& proof.drawTrace.operand == surfaceBase + 0x3000);
			}
			REQUIRE(!built && storage.drawImage.cpuBase == NULL);
			if (bound)
				REQUIRE(RenderQueueReleaseDrawImageLocked(&session, &storage, lease, false));
			REQUIRE(vm.BindingCount() == before && vm.RootStateFor(lease) == Vm::RootLeaseAcquired);
		}
		}
	}
	REQUIRE(arena.Cancel(ticket) && vm.ReleaseRoot(lease, true));
	if (scenario == kDualV91dRejectedCleanup)
		REQUIRE(arena.OutstandingCount() == 0 && vm.RootLeaseCount() == 0);
	if (built)
		REQUIRE(RenderQueueReleaseDrawImageLocked(&session, &storage, 0, true));
	REQUIRE(arena.Uninitialize());
	for (const Binding& b : bindings)
		REQUIRE(vm.Unbind(b.handle, false));
	if (separate)
		REQUIRE(vm.Unbind(30001, false));
	REQUIRE(vm.Unbind(30002, false) && vm.Release() && memory.pinCount == memory.unpinCount);
	if (scenario == kDualV91dRejectedCleanup)
		REQUIRE(arena.OutstandingCount() == 0 && vm.RootLeaseCount() == 0
			&& memory.pinCount == memory.unpinCount);
	return 0;
}
