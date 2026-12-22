// SPDX-License-Identifier: MIT
#include "../intel_n100_rcs_queue_fixture.h"
#include "mesh_indices.h"

extern "C" bool read_frame_fixture(void*, size_t);

extern "C" bool frame_stores_empty();
extern "C" unsigned frame_store_count();
extern "C" bool watch_frame_store(int, const void*, const void*, size_t);
extern "C" unsigned checked_frame_stores();
static bool SimulateConfirmedResetHandoff(bool, bool);

namespace FrameSubmitHost {
static status_t RenderBufferCurrentTeam(team_id& team) { team = 32; return B_OK; }
static status_t NativeDmaAdmit() { return B_OK; }
static bool NativeDmaStillDirect() { return true; }
static bool NativeRenderPreparePrivateQueueBacking() { return true; }
#include "owner_frame_hardware_test.inc"
#include HOST_OWNER_SUBMIT
}

// A rebind after a clear is meaningful only within a complete pass history.
// Reconstruct the immutable state before attributing an error to a shader.
// No resource is bound, authorized or published by this diagnostic path.
static bool
InspectHostFrame(RenderBufferSession* session, RenderQueueStorage* storage,
	uint64 queueHandle, uint64 lease, uint64 ticket, const IntelN100ClientVm::ClientRange& selection,
	uint64 scratch)
{
	using Image = IntelN100Gen12FrameImage<IntelN100ClientVm>;
	using Programs = Image::State::Programs;
	using Policy = IntelN100Gen12ShaderEffectPolicy;
	if (!scratch || !session->vm || !storage->arena
		|| selection.requestedBytes % 4 || selection.requestedBytes / 4 > Programs::History::Run::MaxCommands
		|| !IntelN100PinnedVmBudget::CanReserve(session->vmPinnedBytes, sRenderVmPinnedBytes,
			sizeof(Image::State::Workspace) + sizeof(Image::Inspection), RenderBufferPhysicalBytes()))
		return false;
	ObjectDeleter<Image::State::Workspace> work(new(std::nothrow) Image::State::Workspace());
	Image::Layout plan, actual;
	if (!work.IsSet() || !Image::PlanSnapshot(*session->vm, lease, *storage->arena, ticket,
			selection, scratch, work->programs.work, Image::Data::Max, plan)
		|| !IntelN100PinnedVmBudget::CanReserve(session->vmPinnedBytes, sRenderVmPinnedBytes,
			sizeof(Image::State::Workspace) + sizeof(Image::Inspection) + plan.temporaryBytes,
			RenderBufferPhysicalBytes())
		|| !Image::AssembleSnapshot(*session->vm, lease, *storage->arena, ticket, selection,
			scratch, plan.arena.base, plan.bytes, *work.Get(), actual) || plan.bytes != actual.bytes)
		return false;

	ObjectDeleter<Image::Inspection> proof(new(std::nothrow) Image::Inspection());
	if (!proof.IsSet() || !Image::InspectAssembly(*session->vm, lease, *work.Get(), *proof.Get()))
		return false;
	// Compare the ordinary validator on the original VM with the exact
	// relocated code span below. Supply only the decoded instruction SBA.
	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
	using SBA = Analyzer::StateBaseAddressState;
	static Analyzer::Analysis semantic;
	semantic.drawState.stateBaseAddress = {};
	auto& sba = semantic.drawState.stateBaseAddress;
	const void* original = NULL;
	size_t length = 0, used = 0;
	REQUIRE(storage->arena->GetSnapshot(*session->vm, lease, ticket, selection,
		&original, &length) && length == selection.requestedBytes && length >= 35 * 4);
	// Inspect the original ticket independently of the relocated image. The
	// owner classifier in the caller must still reject this stream at the rebind.
	{
		struct Ranges {
			IntelN100ClientVm* vm;
			uint64 lease, denied;
		} ranges = {session->vm, lease, 0};
		auto check = [](void* context, uint64_t address, size_t bytes) {
			auto& r = *static_cast<Ranges*>(context);
			IntelN100ClientVm::ClientRange range = {};
			return address != r.denied && r.vm->RootLeaseAllowsAccess(r.lease)
				&& r.vm->ClientBufferRangeAllowed(address, bytes, false)
				&& r.vm->ResolveClientRangeForSnapshot(r.lease, address, bytes, false, range);
		};
		Analyzer::BatchView view = {selection.requestedAddress,
			static_cast<const uint32*>(original), length};
		Analyzer::IndexedSetup setup = {};
		Analyzer::Report detail = {};
		auto inspect = [&]() {
			return Analyzer::InspectIndexedSetup(view, check, &ranges, proof->analyzer,
				proof->temporary, &detail, Analyzer::RenderStageState::kBtpAlignment32Byte,
				scratch, setup);
		};
		REQUIRE(inspect() == Analyzer::Success && detail.dwordOffset == 1361);
		const auto& passes = work->surface.data.images.capture.uniforms.tables.direct.plan.history.passes;
		const auto& relocated = proof->run.setup;
		const auto& first = setup.clears.first.clears.depth;
		const auto& second = setup.clears.second;
		REQUIRE(first.primitive == 241 && first.flush == 278 && first.next == 290
			&& first.transition.pair.depth.base == passes[0].attachments.depth.base
			&& first.transition.pair.stencil.base == passes[0].attachments.stencil.base
			&& second.depth.primitive == 931 && second.depth.flush == 938
			&& second.depth.next == 944 && second.restore == 1154 && second.next == 1190
			&& setup.clears.attachments.depth.base == passes[1].attachments.depth.base
			&& setup.clears.attachments.stencil.base == passes[1].attachments.stencil.base
			&& setup.next == relocated.next && setup.vertexKernel == relocated.vertexKernel
			&& setup.pixelKernel == relocated.pixelKernel && second.writes.count == 11);
		for (size_t i = 0; i < second.writes.count; ++i)
			REQUIRE(second.writes.destinations[i].dwordOffset
				== relocated.clears.second.writes.destinations[i].dwordOffset);
		const uint64 required[] = {scratch, first.transition.pair.depth.base,
			first.transition.pair.stencil.base, setup.clears.attachments.depth.base,
			setup.clears.attachments.stencil.base, setup.vertex.gpuAddress,
			setup.index.buffer.gpuAddress};
		for (uint64 address : required) {
			ranges.denied = address;
			REQUIRE(inspect() == Analyzer::OwnerRejected && detail.gpuAddress == address);
			REQUIRE(!setup.next && !setup.index.valid && !setup.vertex.byteSize
				&& !setup.clears.first.next && !setup.clears.second.next);
		}
		ranges.denied = 0;
		REQUIRE(inspect() == Analyzer::Success && setup.next == 1361);
		dprintf("PASS original VM ticket both clears through DW1361, 11 scratch sites, 7 required ranges\n");
	}
	REQUIRE(Programs::SBA::Decode(static_cast<const uint32*>(original) + 13,
		length / 4 - 13, sba.values, used) == Programs::SBA::Success && used == 22
		&& sba.values.instruction.modifyEnable && sba.values.instructionSizeModifyEnable);
	sba.knownBaseMask = SBA::kInstructionBase;
	sba.knownSizeMask = SBA::kInstructionSize;

	// The original vertex constants live outside the dynamic heap. Check
	// their captured VM ranges separately from strict owner-heap decoding.
	using Push = IntelN100Gen12PushConstantPolicy;
	const auto& images = work->surface.data.images;
	const auto& direct = images.capture.uniforms.tables.direct;
	const auto* source = static_cast<const uint32*>(original);
	const auto base = sba.values.dynamicState.address;
	const uint64 capacity = uint64(sba.values.dynamicStateSizeUnits) << 12;
	REQUIRE(direct.committed == 596 && proof->run.committed == direct.committed
		&& direct.records[0].vsAddressWord == 1361 + 9);
	REQUIRE(Push::MatchSlot3(source, length / 4, direct.plan.history.nonIndexed - 12,
		base, capacity, Push::Pixel, direct.fullscreen.range.requestedAddress, 64));
	// Use only the exact interval already resolved by FrameInputs for this draw.
	auto resolve = [](void* context, uint64_t address, size_t bytes) -> uint64_t {
		const auto& r = *static_cast<const IntelN100ClientVm::ClientRange*>(context);
		return r.requestedAddress == address && r.requestedBytes == bytes ? r.handle : 0;
	};
	for (size_t i = 0; i < direct.committed; ++i) {
		const auto& record = direct.records[i];
		const auto& vs = direct.constants[2 * i].range;
		const auto& ps = direct.constants[2 * i + 1].range;
		REQUIRE(vs.handle == 104 && vs.requestedBytes == 32 && vs.requestedAddress == record.vs
			&& record.vs == direct.records[0].vs + 256 * i
			&& ps.handle == 2 && ps.requestedBytes == 32 && ps.requestedAddress == record.ps);
		REQUIRE(!Push::IsInside(base, capacity, record.vs, 32)
			&& !Push::MatchSlot3(source, length / 4, record.vsAddressWord,
				base, capacity, Push::Vertex, record.vs, 32)
			&& Push::MatchSlot3(source, length / 4, record.psAddressWord,
				base, capacity, Push::Pixel, record.ps, 32));
		auto interval = vs;
		Push::ExternalSourceResolver external = {resolve, &interval};
		Push::Packet decoded = {};
		const size_t header = record.vsAddressWord - 9;
		REQUIRE(Push::Decode(source + header, length / 4 - header, Push::kMocs,
			base, capacity, decoded, &external) && decoded.stage == Push::Vertex
			&& decoded.externalHandles[3] == vs.handle && decoded.ranges[3].bytes == 32
			&& decoded.ranges[3].address == record.vs);
		--interval.requestedBytes;
		REQUIRE(!Push::Decode(source + header, length / 4 - header, Push::kMocs,
			base, capacity, decoded, &external) && !decoded.externalHandles[3]);
		// InspectAssembly has already checked both relocated packets strictly.
		REQUIRE(proof->records[i].vsAddressWord == record.vsAddressWord
			&& proof->records[i].psAddressWord == record.psAddressWord);
	}
	dprintf("PASS original VM constants 596 external VS from DW1361, 597 heap PS, relocated indexed pairs verified\n");

	// Order by first use: clear pixel, fullscreen pair, indexed pair.
	const unsigned order[] = {4, 2, 3, 0, 1};
	struct SpanResult {
		size_t bytes;
		Policy::Result result;
		Policy::FailureTrace trace;
	} spans[Programs::Count] = {};
	for (unsigned i : order) {
		const auto& program = work->programs.uploads[i];
		const size_t bytes = i == 2 ? size_t(Programs::CodeBytes) : program.length;
		const bool vertex = i == 0 || i == 2;
		const auto stage = vertex ? Policy::kVertexStage : Policy::kFragmentStage;
		Policy::Analysis effects = {};
		Policy::FailureTrace trace = {};
		size_t exact = 0;
		const auto result = Policy::FindProgramSpan(work->programs.heap + program.offset, bytes,
			stage, effects, exact, &trace);
		RenderQueueShaderEvidence evidence = {};
		RenderQueueDrawPreflightTrace clientTrace = {};
		const bool accepted = RenderQueueValidateShaderSpan(session, storage, lease, semantic,
			program.offset, stage, evidence, clientTrace);
		REQUIRE(accepted == (result == Policy::Success) && accepted == (i == 4));
		if (accepted) {
			REQUIRE(!memcmp(storage->shaderSnapshot, work->programs.heap + program.offset, bytes));
			REQUIRE(evidence.programBytes == bytes && exact == bytes && evidence.stage == stage
				&& evidence.gpuAddress == sba.values.instruction.address + program.offset);
		} else {
			REQUIRE(trace.valid && clientTrace.reason == int32(result)
				&& clientTrace.kind == INTEL_RENDER_QUEUE_FAILURE_RESULT_ENUM
				&& clientTrace.operand == program.offset + trace.instructionOffset
				&& !evidence.programBytes && !evidence.gpuAddress);
			REQUIRE(bytes >= sizeof(trace.instruction)
				&& trace.instructionOffset <= bytes - sizeof(trace.instruction)
				&& !memcmp(storage->shaderSnapshot + trace.instructionOffset,
					trace.instruction, sizeof(trace.instruction)));
		}
		spans[i] = {bytes, result, trace};
	}
	{
		const auto& depth = proof->run.setup.clears.first.clears.depth;
		dprintf("intel_memory_owner: CPU frame inspection queue=%" B_PRIu64
			" depth_clear=%" B_PRIuSIZE " flush=%" B_PRIuSIZE " next=%" B_PRIuSIZE
			" indexed=%" B_PRIuSIZE " writes=%" B_PRIuSIZE "\n",
			queueHandle, depth.primitive, depth.flush, depth.next,
			proof->run.committed, size_t(proof->run.writes.count));
	}

	for (unsigned i : order) {
		const auto& program = work->programs.uploads[i];
		const auto& trace = spans[i].trace;
		dprintf("intel_memory_owner: CPU frame shader queue=%" B_PRIu64
			" slot=%u offset=%u bytes=%u result=%u traced=%u instruction=%u opcode=%u\n",
			queueHandle, i, unsigned(program.offset), unsigned(spans[i].bytes), unsigned(spans[i].result),
			unsigned(trace.valid), unsigned(trace.instructionOffset), unsigned(trace.opcode));
	}
	dprintf("PASS original client shader validator matches all five relocated span results\n");
	return true;
}


// Exercise the owner's real diagnostic selection on the recorded command
// and VM ranges. X restores state pools and view mappings, but texture,
// indirect descriptor and index payloads and GPU signals remain modeled.
template<class Allocate>
static int
CheckMeshSubmission(Vm& vm, RenderBufferSession& session, Memory& memory, Allocate allocate, bool malformed)
{
	size_t bytes = 95472;
	const size_t commandBytes = 131072;
	const uint64 base = UINT64_C(0xeffeffec2000);
	uint8* command = allocate(110, commandBytes);
	REQUIRE(read_frame_fixture(command, bytes));
#ifndef HOST_MESH_POOLS
	static ModelMeshViews views;
	REQUIRE(views.Build(reinterpret_cast<const uint32*>(command), bytes / 4));
#else
	uint8* shaderPool = NULL;
	uint8* planes[5] = {};
#endif
	auto bind = [&](uint32 handle, uint64 va, size_t size) {
		auto* ptr = allocate(handle, size);
		memset(ptr, 0, size);
#ifdef HOST_MESH_POOLS
		if (handle == 22) {
			planes[0] = ptr;
			planes[1] = ptr + 0xa0000;
			planes[2] = ptr + 0x50000;
		}
		if (handle == 25)
			planes[3] = ptr;
		if (handle == 20)
			planes[4] = ptr;
		if (handle == 18)
			shaderPool = ptr;
		if (handle >= 2 && handle <= 5)
			REQUIRE(read_frame_fixture(ptr, size));
#else
		if (handle == 3) {
			ModelMeshRaw(ptr + 0x50000, 0);
			for (size_t k = 0; k < 2048; ++k) {
				if (views.bases[k])
					ModelMeshRaw(ptr + 0x50140 + k * 64, views.bases[k]);
			}
		}
		if (handle == 5) {
			// The surface-state base is 0x50000 bytes into the table pool.
			for (size_t j = 0; j < 65536; j += 32) {
				const uint32 second = views.bases[j / 32] ? 0x40000140 + 2 * j : 0x40000040;
				const uint32 table[] = {0x40000000, second, 0x40000080,
					0x400000c0, 0x40000100};
				memcpy(ptr + 0x50000 + j, table, sizeof(table));
			}
		}
#endif
		if (handle == 29) {
			const uint32 quad[] = {0, 1, 2, 0, 3, 1};
			memcpy(ptr + 128, quad, sizeof(quad));
		}
		if (handle == 71 || handle == 94)
			ModelMeshIndices(ptr, handle == 94);
		REQUIRE(vm.Bind(handle, ptr, va, size, 3, true));
	};
	bind(7, 0xeffeffffe000ULL, 8192);
	bind(18, 0x300000000ULL, 2097152);
	bind(2, 0x3c0000000ULL, 2097152);
	bind(3, 0x100000000ULL, 2097152);
#ifdef HOST_MESH_POOLS
	bind(4, 0x140000000ULL, 2097152);
	bind(27, 0x2bffb1000ULL, 323584);
	const unsigned expectedStores = 31;
#else
	const unsigned expectedStores = 13;
#endif
	bind(5, 0xc0000000ULL, 2097152);
	bind(22, 0xeffeffc00000ULL, 1048576);
	bind(29, 0xeffeff600000ULL, 1048576);
	bind(60, 0xeffefee00000ULL, 1048576);
	bind(71, 0xeffefea00000ULL, 1048576);
	bind(81, 0xeffefe800000ULL, 2097152);
	bind(94, 0xeffefe000000ULL, 1048576);
#ifdef HOST_MESH_POOLS
	// Reuse the original mappings, including color handle 22. Only the
	// missing X backing stores are zero-filled here.
	for (unsigned i = 0; i < 16; ++i) {
		uint64 map[3];
		REQUIRE(read_frame_fixture(map, sizeof(map)) && map[0] && map[0] <= UINT32_MAX
			&& (map[2] == 1048576 || map[2] == 262144));
		bind(uint32(map[0]), map[1], map[2]);
	}
	uint64 root = 0, lease = 0;
	REQUIRE(vm.AcquireRoot(root, lease));
	unsigned targets = 0;
	for (unsigned i = 0; i < 517; ++i) {
		uint64 view[3];
		Vm::ClientRange range;
		REQUIRE(read_frame_fixture(view, sizeof(view)));
		const bool target = view[1] == 0xeffeffca0000ULL || view[1] == 0xeffeffa00000ULL
			|| view[1] == 0xeffeffef0000ULL;
		if (target) {
			REQUIRE(view[2] == 262144);
			++targets;
		}
		REQUIRE(vm.ResolveClientRangeForSnapshot(lease, view[1], view[2], target, range)
			&& range.handle == view[0]);
	}
	REQUIRE(targets == 3 && session.allocatedBytes == 34279424 && vm.ReleaseRoot(lease, true));
	// The old synthetic arena above the primary overlaps X color handle 20.
	const uint64 arenaBase = base - commandBytes;
#else
	const uint64 arenaBase = base + commandBytes;
#endif
	if (malformed)
		command[22859 * 4] ^= 1; // remove a required warp-to-postprocess barrier bit
	sRenderBufferNextHandle = 1000;
	REQUIRE(vm.Bind(110, command, base, commandBytes, 3, false));
	void* slot = NULL;
	const area_id slotArea = renku_vm_page_store_create(commandBytes, &slot);
	REQUIRE(slotArea >= B_OK && slot && frame_store_count() == expectedStores);
	const Arena::SlotConfig config = {111, arenaBase, slot, commandBytes};
	REQUIRE(vm.BindKernelOwned(111, slot, config.gpuAddress, commandBytes, 3, false));
	session.queues = new(std::nothrow) RenderQueueStorage;
	REQUIRE(session.queues);
	auto& storage = *session.queues;
	storage.arena = new(std::nothrow) Arena;
	REQUIRE(storage.arena && storage.arena->Initialize(vm, &config, 1));

	storage.arenaInitialized = true;
	storage.commandHandle = 111;
	storage.commandArea = slotArea;
	storage.commandAddress = slot;
	storage.commandGpuAddress = config.gpuAddress;
	const uint64 charge = session.allocatedBytes;
	REQUIRE(!sRenderVmPinnedBytes);
	sRenderVmPinnedBytes = session.vmPinnedBytes = charge;
	auto* instance = new(std::nothrow) RenderQueueInstance;
	REQUIRE(instance);
	auto& queue = instance->queue;
	uint32 queueSlot = 0;
	REQUIRE(queue.Initialize() && storage.handles.Insert(1, &queue, &queueSlot));
	storage.instances[queueSlot] = instance;
	storage.instanceCount = 1;
	session.id = 92;
	session.owner = 32;
	REQUIRE(!sRenderBufferSessions && !sRenderBufferSessionCount);
	sRenderBufferSessions = &session;
	sRenderBufferSessionCount = 1;
	uint64 sequence = 0;
	uint32 outerStage = 0;
	intel_render_queue_failure_info outer = {};
	auto submit = [&](uint64 offset) {
		return FrameSubmitHost::RenderPrivateQueueSubmit(92, 1, 110, offset, bytes,
			7, 256, &sequence, &outerStage, &outer);
	};

#ifdef HOST_MESH_POOLS
	REQUIRE(shaderPool && read_frame_fixture(shaderPool, 65536));
	uint8 control = 0;
	REQUIRE(read_frame_fixture(&control, 1) && control <= 35);
	const bool points = control == 8;
	const bool translucent = control == 12;
	if (control == 22 || control == 29) {
		// Replay the immutable AZ or BA primary against the modeled X bindings. The
		// unmatched resource state must still stop the queue before execution.
		bytes = control == 22 ? 86272 : 35104;
		REQUIRE(!malformed && read_frame_fixture(command, bytes));
	} else if (control >= 15) {
		// Move the following commands as one block. Preserve every captured
		// payload and use the original mappings through retirement.
		const auto insert = [&](size_t word, uint32 value) {
			const size_t at = word * sizeof(uint32);
			memmove(command + at + sizeof(uint32), command + at, bytes - at);
			*reinterpret_cast<uint32*>(command + at) = value;
			bytes += sizeof(uint32);
		};
		REQUIRE(!malformed && bytes + 2 * sizeof(uint32) <= commandBytes);
		if (control >= 30) {
			if (control < 34) {
				// UI rebind begins at an odd dword in the X fixture.
				const size_t at = control == 31 ? 23311 : 23305;
				REQUIRE(reinterpret_cast<uint32*>(command)[at] == 0x7a000004);
				insert(at, control == 32 ? 1 : 0);
				if (control == 33)
					insert(at, 0);
			} else {
				insert(241, 0);
				insert(control == 34 ? 273 : 279, 0);
			}
		} else if (control == 23) {
			insert(241, 0);
		} else if (control >= 24) {
			// Shift the selected clear to an odd dword with an earlier legal join.
			insert(22413, 0);
			const size_t word = control == 25 ? 23059 : control == 26 ? 23275 : 22623;
			REQUIRE(reinterpret_cast<uint32*>(command)[word] == 0x7b000005);
			insert(word, control == 27 ? 1 : 0);
			if (control == 28) {
				REQUIRE(bytes + sizeof(uint32) <= commandBytes);
				insert(word, 0);
			}
		} else if (control == 19 || control == 21) {
			// One earlier join makes the color-clear pointer end odd.
			insert(22413, 0);
			insert(22473, control == 21 ? 1 : 0);
		} else if (control == 20) {
			// PS_BLEND precedes the dynamic pointer on the warp draw.
			insert(22819, 0);
		} else {
			insert(control == 16 ? 22439 : control == 17 ? 23599 : 22413,
				control == 18 ? 1 : 0);
		}
	} else if (control >= 12) {
		// Insert a tested blend interval around twelve indexed triangle
		// draws. Restore depth writes before the next vertex layout.
		const size_t begin = 21469 * sizeof(uint32);
		const size_t end = 21869 * sizeof(uint32);
		REQUIRE(!malformed && bytes + 12 * sizeof(uint32) <= commandBytes);
		memmove(command + end + 16, command + end, bytes - end);
		memcpy(command + end, command + 435 * sizeof(uint32), 16);
		bytes += 16;
		memmove(command + begin + 32, command + begin, bytes - begin);
		REQUIRE(read_frame_fixture(command + begin, 32));
		bytes += 32;
	} else if (control >= 8) {
		const size_t at = 21907 * sizeof(uint32);
		const size_t extra = 144 * sizeof(uint32);
		REQUIRE(!malformed && bytes + extra <= commandBytes);
		memmove(command + at + extra, command + at, bytes - at);
		REQUIRE(read_frame_fixture(command + at, extra));
		bytes += extra;
	}
	const bool padded = control == 7 || (control >= 15 && control <= 17)
		|| control == 19 || control == 20 || (control >= 23 && control <= 26)
		|| control == 30 || control == 31 || control >= 34;
	if (control == 7) {
		// Model two consecutive alignment words before a primitive.
		const size_t at = 485 * sizeof(uint32);
		REQUIRE(!malformed && bytes + 8 <= commandBytes);
		memmove(command + at + 8, command + at, bytes - at);
		memset(command + at, 0, 8);
		bytes += 8;
	}
	const bool wrapper = control == 6;
	if (!malformed && (!control || wrapper || padded || points || translucent)) {
		// As in the UI fixture, start with one retired queue entry. The
		// preceding game uploads are not executed by this fixture.
		const uint32 noop[] = {0, 0x05000000};
		memcpy(command + bytes, noop, sizeof(noop));
		uint64 previous = 0, ticket = 0;
		auto& arena = *storage.arena;
		REQUIRE(vm.AcquireRoot(root, lease) && arena.Acquire(ticket)
			&& arena.Snapshot(ticket, lease, base + bytes, sizeof(noop)));
		REQUIRE(RenderQueueEnsureAuxiliaryLocked(&storage) == B_OK
			&& RenderQueueBindAuxiliaryForLease(&session, &storage, lease));
		REQUIRE(queue.Begin(lease, &ticket, 1, previous) && previous == 1
			&& queue.BeginPublicationAttempt(previous) && vm.BeginRootPublication(lease)
			&& vm.ConfirmRootPublished(lease) && queue.ConfirmPublished(previous)
			&& queue.ObserveCompletion(previous) && queue.IsComplete(previous)
			&& vm.ConfirmRootRetired(lease) && vm.ReleaseRoot(lease, true)
			&& queue.ConfirmRetirement(previous, true, true));
		IntelN100RenderQueue::RetiredSubmission retired = {};
		REQUIRE(queue.TakeReclaimable(retired) && retired.ticketCount == 1
			&& retired.sequence == previous && !retired.abortedByReset
			&& retired.tickets[0] == ticket && retired.rootLease == lease && arena.Cancel(ticket));
		session.lastQueueHandle = 1;
		session.lastQueueSequence = previous;
		session.vmUsedByDevice = true;
		storage.retireContextActive = true;
		sRenderQueuePriorSession = &session;
		sRenderQueuePriorStorage = &storage;
		FrameSubmitHost::sPlanes = 5;
		FrameSubmitHost::sFinalCheckFails = wrapper;
		FrameSubmitHost::EnableHardware(2, 2);
		const auto status = submit(0);
		dprintf("HOST mesh status=%d stage=%u result=%u sequence=%u writes=%u\n", int(status),
			outerStage, unsigned(outer.operation_result), unsigned(sequence), FrameSubmitHost::sFrameWrites);
		REQUIRE(status == (wrapper ? B_IO_ERROR : B_OK) && sequence == (wrapper ? 0u : 2u)
			&& FrameSubmitHost::sFrameExecutions == 1
			&& FrameSubmitHost::sFrameWrites == 5 && queue.CanBeginSubmission()
			&& queue.LastSubmitted() == 2 && !vm.RootLeaseActive()
			&& !storage.retireContextActive && !storage.drawBound && !storage.transfer.IsSet()
			&& !storage.frameCharge && !storage.ownerFaulted && !sRenderQueuePriorSession
			&& !sRenderQueuePriorStorage && session.lifecycleReceipt.transaction == 2
			&& bool(session.lifecycleReceipt.ticketReleaseTimeUs) == !wrapper);
		for (unsigned i = 0; i < 5; ++i) {
			REQUIRE(planes[i]);
			for (size_t j = 0; j < 262144; ++j)
				REQUIRE(planes[i][j] == i + 1);
		}
		for (size_t i = 0; i < 65536; ++i)
			REQUIRE(!planes[0][0x40000 + i] && !planes[0][0x90000 + i]);
		REQUIRE(FrameSubmitHost::RenderPrivateQueueCloseSession(92) == B_OK);
		REQUIRE(ObserveHostClose(92) == B_OK && !sRenderBufferSessions && !sRenderBufferSessionCount
			&& !sRenderVmPinnedBytes && frame_stores_empty() && memory.pinCount == memory.unpinCount);
		dprintf("PASS X production entry, modeled completion, five planes, stencil guards and final close (%s)\n",
			wrapper ? "wrapper failure" : padded ? "padded" : points ? "points"
				: translucent ? "translucent" : "success");
		return 0;
	}
	const auto earlyClear = control == 5;
	const auto expected = (control == 22 || control == 29) ? RenderQueueFramePreparation::InvalidSnapshot
		: control == 14 ? RenderQueueFramePreparation::InvalidMeshImage
		: control == 10 ? RenderQueueFramePreparation::InvalidMeshPrograms
		: control == 11 ? RenderQueueFramePreparation::InvalidMeshMaterials
		: control >= 4 ? RenderQueueFramePreparation::InvalidSnapshot
		: control == 3 ? RenderQueueFramePreparation::InvalidMeshImage
		: control == 2 ? RenderQueueFramePreparation::InvalidMeshPrograms
		: control == 1 ? RenderQueueFramePreparation::InvalidMeshMaterials
		: RenderQueueFramePreparation::UnsupportedMeshPipeline;
#else
	const bool earlyClear = false;
	// Synthetic views cover only the vertex side of the pipeline.
	const auto expected = RenderQueueFramePreparation::InvalidMeshMaterials;
#endif
	FrameSubmitHost::EnableHardware(1, 1);
	REQUIRE(submit(0) == B_BAD_DATA);
	dprintf("mesh fixture stage=%u result=%u detail=%llu\n", unsigned(outerStage),
		unsigned(outer.operation_result), (unsigned long long)outer.detail1);
	if (earlyClear) {
		REQUIRE(outerStage == 26 && outer.operation_result == 7 && !outer.detail1);
	} else {
		REQUIRE(outerStage == 36 && outer.detail1 == 248 && outer.operation_result
			== (malformed ? RenderQueueFramePreparation::InvalidSnapshot : expected));
	}
	REQUIRE(!sequence && !FrameSubmitHost::sFrameExecutions
		&& !vm.RootLeaseActive() && !storage.arena && !storage.drawBound
		&& !storage.transfer.IsSet() && !session.vmUsedByDevice && !queue.LastSubmitted());
	REQUIRE(FrameSubmitHost::RenderPrivateQueueCloseSession(92) == B_OK);
	REQUIRE(ObserveHostClose(92) == B_OK && !sRenderBufferSessions && !sRenderBufferSessionCount
		&& !sRenderVmPinnedBytes && frame_stores_empty() && memory.pinCount == memory.unpinCount);
	dprintf("PASS production mesh preflight, modeled indices, %s, no publication\n",
		malformed ? "bad barrier rejected" :
			expected == RenderQueueFramePreparation::InvalidSnapshot ? "invalid snapshot rejected" :
			expected == RenderQueueFramePreparation::InvalidMeshMaterials
				? "invalid fragment state rejected"
				: expected == RenderQueueFramePreparation::InvalidMeshPrograms
					? "invalid program rejected"
					: expected == RenderQueueFramePreparation::InvalidMeshImage
						? "invalid private image rejected" : "pipeline unsupported");
	return 0;
}

static int
CheckFrameClassification(bool modelConstants, bool successor, bool destroyClients, bool unusedQueue,
	bool executeFrame, bool wrapperFailure, int meshScenario)
{
	struct Mapping {
		uint64 address, bytes;
		uint32 handle, pool;
	};
	static Memory memory = {};
	auto* client = new(std::nothrow) Vm;
	auto* owner = static_cast<RenderBufferSession*>(calloc(1, sizeof(RenderBufferSession)));
	REQUIRE(client && owner && frame_stores_empty());
	auto& vm = *client;
	auto& session = *owner;
	session.vm = client;
	const Vm::Backend backend = {&memory, Memory::Retain, Memory::Release,
		Memory::Table, Memory::FreeTable, Memory::Pin, Memory::Unpin, &memory, Memory::Valid};
	const size_t bytes = 24046 * 4;
	const uint64 base = UINT64_C(0x560000000);
	const size_t commandBytes = 24 * 4096;
	Mapping maps[13];
	auto allocate = [&](uint32 handle, size_t size) {
		auto* object = static_cast<RenderBufferObject*>(calloc(1, sizeof(RenderBufferObject)));
		REQUIRE(object);
		object->handle = handle;
		object->logicalSize = object->allocationSize = size;
		object->mappingArea = -1;
		object->backingArea = renku_vm_page_store_create(size, &object->backingAddress);
		REQUIRE(object->backingArea >= B_OK && object->backingAddress);
		object->next = session.objects;
		session.objects = object;
		++session.objectCount;
		session.allocatedBytes += size;
		return static_cast<uint8*>(object->backingAddress);
	};
	if (meshScenario >= 98) {
		REQUIRE(vm.Initialize(backend, IntelN100DirectoryUncached));
		return CheckMeshSubmission(vm, session, memory, allocate, meshScenario == 99);
	}
	uint8* command = allocate(110, commandBytes);
	REQUIRE(read_frame_fixture(command + 64, bytes) && read_frame_fixture(maps, sizeof(maps)));
	REQUIRE(vm.Initialize(backend, IntelN100DirectoryUncached));
	const size_t capacity = 4241 * 4096;
	size_t used = 0;
	for (const auto& m : maps) {
		REQUIRE(m.bytes <= capacity - used);
		REQUIRE(vm.Bind(m.handle, allocate(m.handle, m.bytes), m.address, m.bytes, 3,
			m.handle == 7 || m.handle == 16 || m.handle == 22 || m.handle == 25));
		used += m.bytes;
	}
	REQUIRE(used == capacity);
	auto locate = [&](uint32 handle, uint64 address, size_t length) -> uint8* {
		for (const auto& m : maps) {
			if (m.handle == handle && address >= m.address && length <= m.bytes
				&& address - m.address <= m.bytes - length) {
				auto* object = FindRenderBufferObjectLocked(&session, handle);
				REQUIRE(object);
				return static_cast<uint8*>(object->backingAddress) + (address - m.address);
			}
		}
		return NULL;
	};
	for (unsigned i = 0; i < 1830; ++i) {
		struct Record {
			uint64 address;
			uint32 handle, word, kind, length;
			uint8 data[64];
		} r;
		REQUIRE(read_frame_fixture(&r, sizeof(r)) && r.length && r.length <= sizeof(r.data));
		uint8* dst = locate(r.handle, r.address, r.length);
		REQUIRE(dst != NULL);
		memcpy(dst, r.data, r.length);
	}
	for (unsigned i = 0; i < 5; ++i) {
		struct Program {
			uint32 offset, length;
			uint8 digest[32];
		} u;
		REQUIRE(read_frame_fixture(&u, sizeof(u)) && u.length);
		uint8* dst = locate(18, UINT64_C(0x300000000) + u.offset, u.length);
		uint8 digest[32];
		REQUIRE(dst && read_frame_fixture(dst, u.length)
			&& IntelN100ShaderDigest::Sha256(dst, u.length, digest)
			&& !memcmp(digest, u.digest, sizeof(digest)));
	}
	// The log does not contain vertex, index, uniform or pixel bytes.
	// Model the Q2-050 UI rectangle. Scenario 92 also models constants below.
	const float vertices[] = {-1,-1,0,0, 1,1,1,1, -1,1,0,1, 1,-1,1,0};
	const uint32 indices[] = {0, 1, 2, 0, 3, 1};
	uint8* geometry = locate(29, UINT64_C(0xeffeff600000), 128 + sizeof(indices));
	REQUIRE(geometry);
	memcpy(geometry, vertices, sizeof(vertices));
	memcpy(geometry + 128, indices, sizeof(indices));
	// Scenario 92 appends modeled constants to the same pinned capture.
	// Keep the originals separate for checking the prepared command pointers.
	struct Constant {
		uint32 dw;
		uint8 data[64];
	};
	static Constant constants[1 + 2 * 596];
	auto constantAddress = [](const uint8* commands, uint32 dw) {
		uint64 address = 0;
		memcpy(&address, commands + (dw + 9) * 4, sizeof(address));
		return address & UINT64_C(0xffffffffffff);
	};
	if (modelConstants) {
		REQUIRE(sizeof(Constant) == 68 && read_frame_fixture(constants, sizeof(constants)));
		unsigned i = 0;
		for (const auto& record : constants) {
			const bool vertex = i % 2;
			const size_t length = i == 0 ? 64 : 32;
			REQUIRE(record.dw <= bytes / 4 - 11 && (!i || record.dw > constants[i - 1].dw));
			uint32 header;
			memcpy(&header, command + 64 + record.dw * 4, sizeof(header));
			REQUIRE(header == (vertex ? 0x78150409u : 0x78170409u));
			uint8* dst = locate(vertex ? 104 : 2, constantAddress(command + 64, record.dw), length);
			REQUIRE(dst);
			memcpy(dst, record.data, length);
			++i;
		}
	}
	// Check whole client allocations, including the neighboring stencil,
	// sampled image and scratch bytes, across cancellation and rejection.
	const uint32 watched[] = {7, 16, 22, 25};
	const size_t lengths[] = {0x2000, 0x40000, 0x100000, 0x100000};
	static uint8 baseline[0x242000];
	auto checkClients = [&](bool capture) {
		size_t offset = 0;
		for (unsigned i = 0; i < 4; ++i) {
			auto* object = FindRenderBufferObjectLocked(&session, watched[i]);
			REQUIRE(object && object->backingAddress && object->logicalSize == lengths[i]
				&& lengths[i] <= sizeof(baseline) - offset);
			if (capture) {
				memcpy(baseline + offset, object->backingAddress, lengths[i]);
				REQUIRE(watch_frame_store(object->backingArea, object->backingAddress,
					baseline + offset, lengths[i]));
			} else
				REQUIRE(!memcmp(baseline + offset, object->backingAddress, lengths[i]));
			offset += lengths[i];
		}
		REQUIRE(offset == sizeof(baseline) && !checked_frame_stores());
	};
	checkClients(true);
	REQUIRE(vm.Bind(110, command, base, commandBytes, 3, false));
	void* slot = NULL;
	const area_id slotArea = renku_vm_page_store_create(commandBytes, &slot);
	REQUIRE(slotArea >= B_OK && slot && frame_store_count() == 15);
	const Arena::SlotConfig config = {111, base + commandBytes, slot, commandBytes};
	REQUIRE(vm.BindKernelOwned(111, slot, config.gpuAddress, commandBytes, 3, false));
	session.queues = new(std::nothrow) RenderQueueStorage;
	REQUIRE(session.queues);
	auto& storage = *session.queues;
	storage.arena = new(std::nothrow) Arena;
	REQUIRE(storage.arena && storage.arena->Initialize(vm, &config, 1));
	auto& arena = *storage.arena;
	storage.arenaInitialized = true;
	storage.commandHandle = 111;
	storage.commandArea = slotArea;
	storage.commandAddress = slot;
	storage.commandGpuAddress = config.gpuAddress;
	const uint64 charge = session.allocatedBytes;
	REQUIRE(!sRenderVmPinnedBytes && charge == capacity + commandBytes);
	sRenderVmPinnedBytes = session.vmPinnedBytes = charge;
	uint64 root = 0, lease = 0, ticket = 0;
	Vm::ClientRange selected = {}, scratch = {};
	REQUIRE(vm.AcquireRoot(root, lease));
	REQUIRE(vm.ResolveClientBufferRangeForSnapshot(lease, 110, 64, bytes, false, selected));
	REQUIRE(vm.ResolveClientBufferRangeForSnapshot(lease, 7, 256, 8, true, scratch));
	REQUIRE(arena.Acquire(ticket) && arena.Snapshot(ticket, lease, selected.requestedAddress, bytes));
	memset(command, 0, commandBytes);
	static RenderQueuePreflight proof = {};
	intel_render_queue_failure_info failure = {};
	status_t result = B_BAD_DATA;
	uint32 stage = 0;
	bool transfer = false, bound = false, built = false;
	REQUIRE(!InspectHostFrame(&session, &storage, 1, lease + 1, ticket,
		selected, scratch.requestedAddress));
	using Prep = RenderQueueFramePreparation;
	sRenderBufferNextHandle = 1000;
	const uint32 invalid = 7;
	bool frame = false;
	memcpy(geometry + 128, &invalid, sizeof(invalid));
	REQUIRE(RenderQueueClassifySnapshot(&session, &storage, 1, lease, ticket, selected,
		scratch.requestedAddress, &proof, &failure, result, stage, transfer, bound, built, frame)
		== Analyzer::UnsupportedPacket);
	REQUIRE(stage == INTEL_RENDER_QUEUE_FAILURE_DRAW_PREFLIGHT && !frame
		&& failure.operation_result == Prep::BuildFailed && result == B_BAD_DATA
		&& failure.detail_kind == INTEL_RENDER_QUEUE_FAILURE_DETAIL_DRAW_PREFLIGHT
		&& failure.detail0 == INTEL_RENDER_DRAW_BUILD_IMAGE && failure.detail1 == 248
		&& !transfer && !bound && !built && !storage.drawBound && storage.drawArea < B_OK
		&& !storage.transfer.IsSet() && !storage.frameCharge && !storage.drawSegmentCount);
	checkClients(false);
	memcpy(geometry + 128, indices, sizeof(indices));
	intel_render_queue_failure_info valid = {};
	REQUIRE(RenderQueueClassifySnapshot(&session, &storage, 1, lease, ticket, selected,
		scratch.requestedAddress, &proof, &valid, result, stage, transfer, bound, built, frame)
		== Analyzer::UnsupportedPacket);
	dprintf("HOST frame classification prepared=%u reason=%u stage=%u status=%d\n",
		unsigned(frame), unsigned(valid.operation_result), unsigned(stage), int(result));
	REQUIRE(frame && transfer && bound && built && result == B_OK && !valid.flags
		&& storage.drawBound && storage.transfer.IsSet() && !storage.shaderEvidenceCount);
	REQUIRE(InspectHostFrame(&session, &storage, 1, lease, ticket, selected, scratch.requestedAddress));
	const auto startup = RenderQueueStartup::ForRetained(*storage.transfer.Get());
	REQUIRE(startup.depth && startup.push && storage.transfer->OutputCount() == 4
		&& storage.drawSegmentCount == 16 && storage.drawImage.lifetimeToken == lease
		&& storage.drawImage.commandBytes == bytes && storage.frameCharge
		&& session.vmPinnedBytes == charge + storage.frameCharge
		&& sRenderVmPinnedBytes == session.vmPinnedBytes);
	if (modelConstants) {
		const auto& batch = storage.drawSegments[0];
		REQUIRE(batch.cpuAddress && batch.logicalBytes == bytes);
		unsigned i = 0;
		for (const auto& record : constants) {
			const auto& part = storage.drawSegments[i ? 6 : 5];
			const uint64 address = constantAddress(static_cast<const uint8*>(batch.cpuAddress),
				record.dw);
			const size_t length = i == 0 ? 64 : 32;
			REQUIRE(part.cpuAddress && address >= part.gpuAddress && length <= part.logicalBytes
				&& address - part.gpuAddress <= part.logicalBytes - length);
			const auto* dst = static_cast<const uint8*>(part.cpuAddress) + (address - part.gpuAddress);
			REQUIRE(!memcmp(dst, record.data, length));
			++i;
		}
		dprintf("PASS 1193 modeled constant records match relocated command addresses\n");
	}
	// Build only in host memory. Use the prepared command mapping and
	// leased root and production auxiliary mappings with a synthetic profile.
	using Aux = IntelN100RenderQueueAuxiliaryLayout;
	REQUIRE(RenderQueueEnsureAuxiliaryLocked(&storage) == B_OK
		&& RenderQueueBindAuxiliaryForLease(&session, &storage, lease));
	auto* retire = static_cast<uint32*>(storage.auxiliaryAddress);
	const uint64 auxiliaryGpu = storage.auxiliaryGpu;
	const area_id auxiliaryArea = storage.auxiliaryArea;
	auto checkAuxiliary = [&]() {
		const auto& batch = storage.auxiliarySegments[0];
		const auto& cookie = storage.auxiliarySegments[1];
		REQUIRE(storage.auxiliaryBound && storage.auxiliaryAddress == retire
			&& storage.auxiliaryArea == auxiliaryArea && storage.auxiliaryGpu == auxiliaryGpu
			&& batch.command && !batch.gpuWrites && batch.gpuAddress == auxiliaryGpu
			&& !cookie.command && cookie.gpuWrites && cookie.gpuAddress == auxiliaryGpu + Aux::kCookieOffset
			&& vm.HasBinding(batch.handle) && vm.HasBinding(cookie.handle)
			&& Aux::ImageMatchesForLease(vm, retire, auxiliaryGpu, storage.auxiliarySegments, 2));
	};
	checkAuxiliary();
	static Fixture image = {};
	auto input = MakeInput();
	input.pml4Dma = root;
	input.retireBatchGpu = auxiliaryGpu;
	input.retireBatchMappingBytes = Aux::kPageBytes;
	input.cookieGpu = input.cookieMappingBase = auxiliaryGpu + Aux::kCookieOffset;
	input.cookieMappingBytes = Aux::kPageBytes;
	input.clientBatchGpu = storage.drawImage.gpuBase;
	input.clientBatchMappingBytes = storage.drawImage.commandMappingBytes;
	startup.Apply(input);
	QueueImage::Output output = {};
	REQUIRE(QueueImage::Build(input, image.clientContext, sizeof(image.clientContext),
		image.retireContext, sizeof(image.retireContext), image.clientRing,
		sizeof(image.clientRing), image.retireRing, sizeof(image.retireRing),
		retire, Aux::kPageBytes, output));
	auto contextRoot = [](const uint32* context) {
		return (uint64(context[1024 + 0x31]) << 32) | context[1024 + 0x33];
	};
	REQUIRE(contextRoot(image.clientContext) == root && contextRoot(image.retireContext) == root);
	using Batch = NativeGpu::RcsRetireBatch;
	for (unsigned i = 0; i < Batch::kStoreCount; ++i) {
		const auto* store = retire + Batch::kStoreDwordCount * i;
		REQUIRE(store[0] == Batch::kMiStoreDataImmediate
			&& ((uint64(store[2]) << 32) | store[1]) == input.cookieGpu + sizeof(uint32) * i
			&& store[3] == (i == 0 ? input.nonce : i == 1 ? ~input.nonce : input.sequence));
	}
	REQUIRE(retire[Batch::kDwordCount - 1] == Batch::kMiBatchBufferEnd);
	dprintf("PASS both contexts reference the leased root, three stores target the bound cookie page\n");
	const uint32 expected[] = {
		0x78520003, 0, 0, 0, 0,
		0x79120000, 6, 0x79130000, 0x60006, 0x79140000, 0xc0006,
		0x79150000, 0x120006, 0x79160000, 0x180008, 0x786d1f00, 4,
		0x18800101, uint32(input.clientBatchGpu), uint32(input.clientBatchGpu >> 32),
		0x04000001, 0x02800000
	};
	REQUIRE(image.clientContext[1024 + 7] == 176
		&& !memcmp(image.clientRing + 22, expected, sizeof(expected))
		&& image.retireContext[1024 + 7] == 24
		&& image.retireRing[2] == uint32(input.retireBatchGpu)
		&& image.retireRing[3] == uint32(input.retireBatchGpu >> 32)
		&& storage.transfer->OutputCount() == 4 && arena.OutstandingCount() == 1);
	dprintf("PASS host prepared frame queue image, depth and push, client=176 retire=24\n");
	// Distinguish accidental writeback from copying identical zeroes.
	// Only the host fixture changes the private copies. No publication.
	struct ExpectedOutput {
		uint32 handle, offset, segment;
	};
	const ExpectedOutput expectedOutputs[] = {
		{22, 0, 7}, {25, 0, 11}, {22, 0x50000, 9}, {16, 0, 12}
	};
	for (const auto& target : expectedOutputs) {
		const auto& part = storage.drawSegments[target.segment];
		REQUIRE(part.cpuAddress && part.gpuWrites && part.logicalBytes == 0x40000);
		unsigned found = 0;
		for (unsigned i = 0; i < 4; ++i) {
			const auto& output = storage.transfer->Outputs()[i];
			if (output.handle != target.handle || output.ownerBytes != part.cpuAddress)
				continue;
			auto* object = FindRenderBufferObjectLocked(&session, target.handle);
			REQUIRE(object && output.length == part.logicalBytes);
			uint8* dst = locate(target.handle, output.gpuAddress, output.length);
			REQUIRE(dst && dst == static_cast<uint8*>(object->backingAddress) + target.offset);
			memset(part.cpuAddress, 0xa0 + target.segment, part.logicalBytes);
			REQUIRE(memcmp(dst, part.cpuAddress, part.logicalBytes));
			++found;
		}
		REQUIRE(found == 1);
	}
	checkClients(false);
	REQUIRE(storage.transfer->CancelBeforeSubmit());
	checkClients(false);
	RenderQueueStartup::ForRetained(*storage.transfer.Get()).Apply(input);
	REQUIRE(!input.initializeDepthState && !input.allocatePushConstants
		&& !storage.transfer->OutputCount() && !storage.transfer->Sequence());
	REQUIRE(RenderQueueReleaseDrawImageLocked(&session, &storage, lease, false)
		&& !storage.drawBound && !storage.transfer.IsSet() && !storage.frameCharge
		&& session.vmPinnedBytes == charge && sRenderVmPinnedBytes == charge);
	checkClients(false);
	dprintf("PASS production classifier prepared frame, 16 segments, four outputs, cancelled\n");
	// The large-command ABI requires offset zero. Restore from the frozen
	// arena before cancelling the separate classifier fixture.
	const void* original = NULL;
	size_t length = 0;
	REQUIRE(arena.GetSnapshot(vm, lease, ticket, selected, &original, &length) && length == bytes);
	memcpy(command, original, bytes);
	REQUIRE(arena.Cancel(ticket) && !arena.OutstandingCount() && vm.ReleaseRoot(lease, true));
	auto* instance = new(std::nothrow) RenderQueueInstance;
	REQUIRE(instance);
	auto& queue = instance->queue;
	uint32 queueSlot = 0;
	REQUIRE(queue.Initialize() && storage.handles.Insert(1, &queue, &queueSlot));
	storage.instances[queueSlot] = instance;
	storage.instanceCount = 1;
	session.id = 92;
	session.owner = 32;
	REQUIRE(!sRenderBufferSessions && !sRenderBufferSessionCount);
	sRenderBufferSessions = &session;
	sRenderBufferSessionCount = 1;
	uint64 sequence = 0;
	uint32 outerStage = 0;
	intel_render_queue_failure_info outer = {};
	auto submit = [&](uint64 offset) {
		return FrameSubmitHost::RenderPrivateQueueSubmit(92, 1, 110, offset, bytes,
			7, 256, &sequence, &outerStage, &outer);
	};
	memcpy(geometry + 128, &invalid, sizeof(invalid));
	if (unusedQueue) {
		// The queue has no submission history. The VM still has the client,
		// arena and auxiliary mappings from the independent preparation test.
		REQUIRE(!session.vmUsedByDevice && !storage.retireContextActive
			&& !queue.LastSubmitted() && !sRenderQueuePriorSession && !sRenderQueuePriorStorage);
		sequence = 99;
		REQUIRE(submit(0) == B_BAD_DATA && !sequence && outerStage == stage
			&& outer.queue_handle == 1 && outer.failure_stage == stage
			&& outer.operation_status == B_BAD_DATA
			&& outer.operation_result == failure.operation_result
			&& outer.detail_kind == failure.detail_kind && outer.detail0 == failure.detail0
			&& outer.detail1 == failure.detail1 && !outer.cleanup_stage && !outer.cleanup_status);
		REQUIRE(queue.CanBeginSubmission() && !queue.LastSubmitted() && !session.vmUsedByDevice
			&& !session.lastQueueHandle && !session.lastQueueSequence && !storage.retireContextActive
			&& !sRenderQueuePriorSession && !sRenderQueuePriorStorage && !vm.RootLeaseActive()
			&& !storage.arena && !storage.arenaInitialized && !storage.ownerFaulted && !storage.drawBound
			&& !storage.transfer.IsSet() && !storage.frameCharge && !storage.shaderEvidenceCount
			&& !storage.commandHandle && !storage.commandAddress && storage.commandArea < B_OK
			&& !storage.auxiliaryBound && !storage.auxiliaryAddress && storage.auxiliaryArea < B_OK
			&& vm.BindingCount() == 14 && frame_store_count() == 14
			&& memory.pinCount - memory.unpinCount == charge / 4096
			&& session.vmPinnedBytes == charge && sRenderVmPinnedBytes == charge);
		checkClients(false);
		dprintf("PASS unused queue rejected invalid index without device use, retained context or new pins\n");
		REQUIRE(FrameSubmitHost::RenderPrivateQueueCloseSession(92) == B_OK);
		REQUIRE(ObserveHostClose(92) == B_OK);
		REQUIRE(!sRenderBufferSessions && !sRenderBufferSessionCount && !sRenderVmPinnedBytes
			&& !sRenderQueuePriorSession && !sRenderQueuePriorStorage && frame_stores_empty()
			&& memory.pinCount == memory.unpinCount && RenderBufferClose(92) == B_BAD_VALUE);
		for (bool inUse : memory.used)
			REQUIRE(!inUse);
		REQUIRE(checked_frame_stores() == 4);
		dprintf("PASS unused queue reclaimed without reset or successor, all client stores released\n");
		return 0;
	}
	// Model one retired ledger entry. No game upload or device execution.
	const uint32 noop[] = {0, 0x05000000};
	memcpy(command + bytes, noop, sizeof(noop));
	uint64 previous = 0;
	REQUIRE(vm.AcquireRoot(root, lease) && arena.Acquire(ticket)
		&& arena.Snapshot(ticket, lease, base + bytes, sizeof(noop)));
	REQUIRE(contextRoot(image.retireContext) == root
		&& RenderQueueBindAuxiliaryForLease(&session, &storage, lease));
	checkAuxiliary();
	REQUIRE(queue.Begin(lease, &ticket, 1, previous) && previous == 1
		&& queue.BeginPublicationAttempt(previous) && vm.BeginRootPublication(lease)
		&& vm.ConfirmRootPublished(lease) && queue.ConfirmPublished(previous)
		&& queue.ObserveCompletion(previous) && queue.IsComplete(previous)
		&& vm.ConfirmRootRetired(lease) && vm.ReleaseRoot(lease, true)
		&& queue.ConfirmRetirement(previous, true, true));
	IntelN100RenderQueue::RetiredSubmission retired = {};
	REQUIRE(queue.TakeReclaimable(retired) && retired.ticketCount == 1
		&& retired.sequence == previous && !retired.abortedByReset
		&& retired.tickets[0] == ticket && retired.rootLease == lease && arena.Cancel(ticket));
	session.lastQueueHandle = 1;
	session.lastQueueSequence = previous;
	session.vmUsedByDevice = true;
	storage.retireContextActive = true;
	sRenderQueuePriorSession = &session;
	sRenderQueuePriorStorage = &storage;
	const uint64 pins = memory.pinCount - memory.unpinCount;
	dprintf("BEGIN outer submit replay\n");
	REQUIRE(submit(64) == B_BAD_VALUE && outerStage == INTEL_RENDER_QUEUE_FAILURE_ARGUMENTS);
	// Repeat malformed input on a reused queue without retaining failed images.
	for (unsigned attempt = 0; attempt < 3; ++attempt) {
		const uint32 badIndex = invalid + attempt;
		memcpy(geometry + 128, &badIndex, sizeof(badIndex));
		sequence = 99;
		REQUIRE(submit(0) == B_BAD_DATA && !sequence && outer.queue_handle == 1
			&& outer.failure_stage == outerStage && outer.operation_status == B_BAD_DATA
			&& outer.result_kind == INTEL_RENDER_QUEUE_FAILURE_RESULT_ENUM
			&& (outer.flags & INTEL_RENDER_QUEUE_FAILURE_INFO_STATUS_VALID)
			&& (outer.flags & INTEL_RENDER_QUEUE_FAILURE_INFO_RESULT_VALID)
			&& (outer.flags & INTEL_RENDER_QUEUE_FAILURE_INFO_DETAIL0_VALID)
			&& !(outer.flags & INTEL_RENDER_QUEUE_FAILURE_INFO_CLEANUP_VALID));
		REQUIRE(!storage.shaderEvidenceCount);
		REQUIRE(outerStage == stage && outer.operation_result == failure.operation_result
			&& (outer.flags & INTEL_RENDER_QUEUE_FAILURE_INFO_DETAIL1_VALID)
			&& outer.detail0 == failure.detail0 && outer.detail1 == failure.detail1
			&& outer.detail_kind == failure.detail_kind && !outer.cleanup_stage && !outer.cleanup_status);
		checkClients(false);
		REQUIRE(queue.CanBeginSubmission() && queue.LastSubmitted() == previous && !vm.RootLeaseActive()
			&& !arena.OutstandingCount() && !storage.ownerFaulted && storage.retireContextActive
			&& !storage.drawBound && !storage.transfer.IsSet() && !storage.frameCharge
			&& memory.pinCount - memory.unpinCount == pins);
	}
	dprintf("PASS outer submit rejected invalid index, zero sequences, tickets and roots released, prior context retained\n");
	if (executeFrame) {
		memcpy(geometry + 128, indices, sizeof(indices));
		FrameSubmitHost::sFinalCheckFails = wrapperFailure;
		FrameSubmitHost::EnableHardware(previous + 1, 2);
		for (unsigned round = 0; round < (wrapperFailure ? 1u : 3u); ++round) {
			const status_t status = submit(0);
			dprintf("HOST integrated frame status=%d stage=%u operation=%u sequence=%u writes=%u\n",
				int(status), unsigned(outerStage), unsigned(outer.operation_result),
				unsigned(sequence), FrameSubmitHost::sFrameWrites);
			REQUIRE(status == (wrapperFailure ? B_IO_ERROR : B_OK)
				&& sequence == (wrapperFailure ? 0 : previous + 1)
				&& FrameSubmitHost::sFrameExecutions == round + 1 && FrameSubmitHost::sFrameWrites == 4
				&& queue.CanBeginSubmission() && queue.LastSubmitted() == previous + 1
				&& !vm.RootLeaseActive() && (!storage.arena || !storage.arena->OutstandingCount()) && !storage.ownerFaulted
				&& !storage.retireContextActive && !storage.drawBound && !storage.transfer.IsSet()
				&& !storage.frameCharge && memory.pinCount - memory.unpinCount == (wrapperFailure ? charge / 4096 : pins)
				&& session.lifecycleReceipt.transaction == previous + 1
				&& bool(session.lifecycleReceipt.ticketReleaseTimeUs) == !wrapperFailure);
			REQUIRE(!sRenderQueuePriorSession && !sRenderQueuePriorStorage);
			// Expected backing offsets in the watched BO7, BO16, BO22, BO25 order.
			memset(baseline + 0x42000, 1 + 4 * round, 0x40000);
			memset(baseline + 0x142000, 2 + 4 * round, 0x40000);
			memset(baseline + 0x92000, 3 + 4 * round, 0x40000);
			memset(baseline + 0x2000, 4 + 4 * round, 0x40000);
			checkClients(false);
			++previous;
		}
		dprintf("PASS production entry, modeled completion, four client planes and guards verified\n");
		if (!wrapperFailure) {
			// A later preflight rejection must preserve the completed receipt.
			const auto receipt = session.lifecycleReceipt;
			memcpy(geometry + 128, &invalid, sizeof(invalid));
			REQUIRE(submit(0) == B_BAD_DATA && !sequence && outerStage == stage
				&& outer.operation_result == failure.operation_result && !outer.cleanup_stage
				&& !outer.cleanup_status && queue.CanBeginSubmission() && queue.LastSubmitted() == previous
				&& session.lastQueueSequence == previous && session.lastQueueHandle == 1
				&& session.lifecycleReceipt.transaction == previous
				&& session.lifecycleReceipt.ticketReleaseTimeUs == receipt.ticketReleaseTimeUs
				&& !vm.RootLeaseActive() && !storage.arena && !storage.retireContextActive
				&& !storage.ownerFaulted && !storage.drawBound && !storage.transfer.IsSet()
				&& !sRenderQueuePriorSession && !sRenderQueuePriorStorage
				&& FrameSubmitHost::sFrameExecutions == 3 && memory.pinCount - memory.unpinCount == charge / 4096);
			memcpy(geometry + 128, indices, sizeof(indices));
			checkClients(false);
			dprintf("PASS later rejection preserved last completed receipt before final close\n");
		}
		REQUIRE(FrameSubmitHost::RenderPrivateQueueCloseSession(92) == B_OK);
		REQUIRE(ObserveHostClose(92) == B_OK && !sRenderBufferSessions && !sRenderBufferSessionCount
			&& !sRenderVmPinnedBytes && !sRenderQueuePriorStorage && !sRenderQueuePriorSession
			&& frame_stores_empty() && memory.pinCount == memory.unpinCount
			&& checked_frame_stores() == 4);
		for (bool used : memory.used)
			REQUIRE(!used);
		NativeGpu::RcsRetirementStore::View oldBank, current;
		REQUIRE(sQueueRetirement.Lookup(0, oldBank) && sQueueRetirement.Lookup(1, current)
			&& (wrapperFailure ? oldBank.cookie[0] == 0x235478ba : oldBank.cookie[2] == 3)
			&& current.cookie[2] == previous
			&& sQueueRcsActiveBank == 1 && sQueueRetirementHeld);
		dprintf("PASS modeled final session reclaimed at close, retire bank remains owned\n");
		return 0;
	}
	if (destroyClients) {
		// A retired client with no outstanding root lease may explicitly
		// unbind its own objects. The active retirement resources stay bound.
		REQUIRE(session.objectCount == 14 && session.allocatedBytes == charge);
		REQUIRE(vm.AcquireRoot(root, lease));
		REQUIRE(FrameSubmitHost::RenderBufferVmUnbind(92, 110, true) == B_BUSY
			&& vm.HasBinding(110) && session.vmPinnedBytes == charge && vm.ReleaseRoot(lease, true));
		while (session.objects) {
			const auto handle = session.objects->handle;
			REQUIRE(FrameSubmitHost::RenderBufferDestroy(92, handle) == B_BUSY);
			REQUIRE(FrameSubmitHost::RenderBufferVmUnbind(92, handle, true) == B_OK);
			REQUIRE(FrameSubmitHost::RenderBufferDestroy(92, handle) == B_OK);
		}
		REQUIRE(FrameSubmitHost::RenderBufferVmUnbind(92, storage.commandHandle, false) == B_BAD_VALUE
			&& FrameSubmitHost::RenderBufferVmUnbind(92, storage.auxiliarySegments[0].handle, false) == B_BAD_VALUE
			&& FrameSubmitHost::RenderBufferVmUnbind(92, storage.auxiliarySegments[1].handle, true) == B_BAD_VALUE);
		REQUIRE(!session.objectCount && !session.allocatedBytes && !sRenderVmPinnedBytes
			&& !session.vmPinnedBytes && vm.BindingCount() == 3 && checked_frame_stores() == 4
			&& storage.retireContextActive && vm.HasBinding(storage.commandHandle));
		checkAuxiliary();
		dprintf("PASS released 14 client stores before close, retirement context still active\n");
	}
	const uint64 retainedCharge = destroyClients ? 0 : charge;
	const uint64 retainedPins = pins - (destroyClients ? charge / 4096 : 0);
	auto checkRemaining = [&]() {
		if (destroyClients) {
			REQUIRE(!session.objects && checked_frame_stores() == 4 && frame_store_count() == 2);
			checkAuxiliary();
		} else
			checkClients(false);
	};
	REQUIRE(FrameSubmitHost::RenderPrivateQueueCloseSession(92) == B_BUSY);
	REQUIRE(storage.handles.IsEmpty() && !storage.instanceCount && storage.closing);
	REQUIRE(ObserveHostClose(92) == B_OK && session.closing && sRenderBufferSessions == owner);
	// Retrying close cannot retire the previous GPU context.
	REQUIRE(ObserveHostClose(92) == B_OK && sRenderBufferSessions == owner);
	checkRemaining();
	if (!successor) {
		REQUIRE(!SimulateConfirmedResetHandoff(true, false));
		checkRemaining();
		REQUIRE(!SimulateConfirmedResetHandoff(false, true));
	}
	// A lookup can drive the reaper, but cannot retire an active context.
	RenderBufferSession* found = NULL;
	mutex_lock(&sBufferLock);
	REQUIRE(ValidateRenderBufferSessionLocked(92, 32, found) == B_BAD_VALUE
		&& found == owner && sRenderBufferSessions == owner && sRenderBufferSessionCount == 1);
	mutex_unlock(&sBufferLock);
	REQUIRE(storage.retireContextActive && session.lastQueueSequence == previous
		&& !arena.OutstandingCount() && !vm.RootLeaseActive() && vm.BindingCount() == (destroyClients ? 3u : 17u)
		&& session.vmPinnedBytes == retainedCharge && sRenderVmPinnedBytes == retainedCharge
		&& memory.pinCount - memory.unpinCount == retainedPins && storage.commandArea == slotArea
		&& storage.commandAddress == slot && frame_store_count() == (destroyClients ? 2u : 16u));
	checkAuxiliary();
	checkRemaining();
	if (destroyClients)
		dprintf("PASS client stores matched through explicit destruction before close\n");
	else
		dprintf("PASS client bytes match expected state through deferred close\n");
	if (destroyClients)
		dprintf("PASS deferred close retains only the arena and two auxiliary bindings in two stores\n");
	else
		dprintf("PASS modeled deferred close retains 17 bindings in 16 stores after frame checks\n");
	if (successor) {
		// Model a second session at the post-retirement boundary. The
		// successor owns no host mappings. Only the prior arena has backing.
		static RenderBufferSession next = {};
		static RenderQueueStorage nextStorage;
		next.id = 93;
		next.owner = 32;
		next.queues = &nextStorage;
		mutex_lock(&sBufferLock);
		next.next = owner;
		sRenderBufferSessions = &next;
		++sRenderBufferSessionCount;
		static RenderQueueTransactionContext request = {};
		request.session = &next;
		request.storage = &nextStorage;
		auto handoff = [&]() -> bool {
#include HOST_OWNER_HANDOFF
		};
		set_store_faults(false, true);
		REQUIRE(handoff() && nextStorage.retireContextActive && next.vmUsedByDevice
			&& sRenderQueuePriorStorage == &nextStorage && sRenderQueuePriorSession == &next
			&& !storage.retireContextActive && !storage.arena && !storage.commandHandle
			&& !nextStorage.ownerFaulted && !nextStorage.rcsFaulted
			&& storage.commandArea == slotArea && storage.auxiliaryBound);
		set_store_faults(false, false);
		REQUIRE(RenderQueueReleaseArenaLocked(owner, &storage)
			&& storage.commandArea < B_OK && !storage.commandAddress && frame_store_count() == 14
			&& !storage.auxiliaryBound && !storage.auxiliaryAddress && storage.auxiliaryArea < B_OK
			&& vm.BindingCount() == 14 && session.vmPinnedBytes == charge
			&& sRenderVmPinnedBytes == charge && next.next == owner && sRenderBufferSessionCount == 2);
		checkClients(false);
		dprintf("PASS modeled successor retirement released prior arena and auxiliary storage\n");
		auto postExecute = [](const RenderBufferSession* priorSession,
			RenderBufferSession* session, status_t executed) {
#include HOST_OWNER_POST_EXECUTE
		};
		// These synthetic post-execution results cannot trigger a sweep.
		postExecute(owner, &next, B_ERROR);
		postExecute(&next, &next, B_OK);
		postExecute(NULL, &next, B_OK);
		// A successful wrapper return without a new owner is insufficient.
		static RenderBufferSession unchanged = {};
		postExecute(&next, &unchanged, B_OK);
		REQUIRE(next.next == owner && sRenderBufferSessionCount == 2
			&& frame_store_count() == 14 && !checked_frame_stores());
		postExecute(owner, &next, B_OK);
		REQUIRE(!next.next && sRenderBufferSessions == &next && sRenderBufferSessionCount == 1
			&& sRenderQueuePriorStorage == &nextStorage && sRenderQueuePriorSession == &next
			&& nextStorage.retireContextActive && next.vmUsedByDevice
			&& !sRenderVmPinnedBytes && frame_stores_empty() && checked_frame_stores() == 4);
		dprintf("PASS prior session reclaimed before next lookup\n");
		REQUIRE(ValidateRenderBufferSessionLocked(93, 32, found) == B_OK && found == &next);
		// Remove the synthetic successor only. It has no real ledger or VM.
		sRenderQueuePriorSession = sRenderBufferSessions = NULL;
		sRenderQueuePriorStorage = NULL;
		--sRenderBufferSessionCount;
		mutex_unlock(&sBufferLock);
	} else
		REQUIRE(SimulateConfirmedResetHandoff(true, true));
	REQUIRE(!sRenderBufferSessions && !sRenderBufferSessionCount && !sRenderVmPinnedBytes
		&& !sRenderQueuePriorSession && !sRenderQueuePriorStorage && frame_stores_empty()
		&& memory.pinCount == memory.unpinCount && RenderBufferClose(92) == B_BAD_VALUE);
	for (bool inUse : memory.used)
		REQUIRE(!inUse);
	REQUIRE(checked_frame_stores() == 4);
	dprintf("PASS all four watched client stores match baseline immediately before free\n");
	dprintf("PASS modeled %s reclaim after outer submit\n", successor ? "successor" : "reset-assisted");
	dprintf("PASS owner frame checks, modeled submissions=%u, balanced pins\n",
		FrameSubmitHost::sFrameExecutions);
	return 0;
}
