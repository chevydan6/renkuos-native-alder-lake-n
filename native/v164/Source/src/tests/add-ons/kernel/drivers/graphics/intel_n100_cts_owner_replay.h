// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_CTS_OWNER_REPLAY_H
#define INTEL_N100_CTS_OWNER_REPLAY_H

// Include after owner_classification_test.inc. The stream consists of native
// little-endian uint64_t fields and raw bytes. The producer must establish
// capture provenance and resolve duplicate or unbound VM_BIND records.
static int
CheckCtsOwnerReplay()
{
	struct Replay {
		uint64 version;
		uint64 mappingCount;
		uint64 commandHandle, commandOffset, commandBytes;
		uint64 scratchHandle, scratchOffset;
		uint64 state; // 0: command only; 1: transfer model; 2: compute model
		uint64 inputHandle, outputHandle;
		uint64 expectedStage, expectedResult, expectedDetailKind, expectedDetail;
	};
	struct Mapping {
		uint64 handle, address, bytes, writable, chunks;
	};
	struct Chunk {
		uint64 offset, bytes;
	};
	static_assert(sizeof(Replay) == 14 * sizeof(uint64)
		&& sizeof(Mapping) == 5 * sizeof(uint64) && sizeof(Chunk) == 2 * sizeof(uint64),
		"fixed host replay layout");

	Replay input = {};
	REQUIRE(read_frame_fixture(&input, sizeof(input)) && input.version == 2);
	REQUIRE(input.mappingCount && input.mappingCount <= 30
		&& input.commandHandle != input.scratchHandle && input.state <= 2
		&& input.commandBytes && input.commandBytes <= INTEL_RENDER_MAX_LINEAR_PRIMARY_SIZE);
	REQUIRE(frame_stores_empty() && !sRenderBufferSessions && !sRenderBufferSessionCount
		&& !sRenderVmPinnedBytes);

	static Memory memory;
	auto* vm = new(std::nothrow) Vm;
	auto* session = static_cast<RenderBufferSession*>(calloc(1, sizeof(RenderBufferSession)));
	REQUIRE(vm && session);
	session->vm = vm;
	const Vm::Backend backend = {&memory, Memory::Retain, Memory::Release,
		Memory::Table, Memory::FreeTable, Memory::Pin, Memory::Unpin, &memory, Memory::Valid};
	REQUIRE(vm->Initialize(backend, IntelN100DirectoryUncached));
	uint64 nextHandle = 1;
	bool commandLoaded = false;
	for (size_t i = 0; i < input.mappingCount; ++i) {
		Mapping map = {};
		REQUIRE(read_frame_fixture(&map, sizeof(map)));
		constexpr uint64 kLimit = UINT64_C(48) * 1024 * 1024;
		REQUIRE(map.handle && map.handle < UINT64_MAX - 16 && map.writable <= 1
			&& map.bytes && map.bytes % 4096 == 0 && map.address % 4096 == 0
			&& map.bytes <= kLimit - session->allocatedBytes && map.chunks <= 1024);
		auto* object = static_cast<RenderBufferObject*>(calloc(1, sizeof(RenderBufferObject)));
		REQUIRE(object);
		object->handle = map.handle;
		object->logicalSize = object->allocationSize = map.bytes;
		object->mappingArea = -1;
		object->backingArea = renku_vm_page_store_create(map.bytes, &object->backingAddress);
		REQUIRE(object->backingArea >= B_OK && object->backingAddress);
		uint64 previousEnd = 0;
		for (size_t j = 0; j < map.chunks; ++j) {
			Chunk chunk = {};
			REQUIRE(read_frame_fixture(&chunk, sizeof(chunk)));
			REQUIRE(chunk.offset >= previousEnd && chunk.offset <= map.bytes
				&& chunk.bytes && chunk.bytes <= map.bytes - chunk.offset);
			REQUIRE(input.state || (map.handle == input.commandHandle
				&& chunk.offset == input.commandOffset && chunk.bytes == input.commandBytes));
			auto* destination = static_cast<uint8*>(object->backingAddress) + chunk.offset;
			REQUIRE(read_frame_fixture(destination, chunk.bytes));
			previousEnd = chunk.offset + chunk.bytes;
			if (map.handle == input.commandHandle && chunk.offset <= input.commandOffset
				&& input.commandOffset <= previousEnd
				&& input.commandBytes <= previousEnd - input.commandOffset)
				commandLoaded = true;
		}
		if (input.state == 2 && (map.handle == input.inputHandle || map.handle == input.outputHandle)) {
			REQUIRE(!map.chunks && map.bytes == 4096);
			auto* data = static_cast<uint32*>(object->backingAddress);
			for (unsigned j = 0; j < 1024; ++j)
				data[j] = map.handle == input.inputHandle ? 0x32540000u + j : 0xa5310000u + j;
		}
		REQUIRE(vm->Bind(map.handle, object->backingAddress, map.address, map.bytes, 3,
			map.writable != 0));
		object->next = session->objects;
		session->objects = object;
		++session->objectCount;
		session->allocatedBytes += map.bytes;
		if (map.handle >= nextHandle)
			nextHandle = map.handle + 1;
	}
	uint8 extra;
	REQUIRE(commandLoaded && !read_frame_fixture(&extra, sizeof(extra))
		&& vm->HasBinding(input.commandHandle) && vm->HasBinding(input.scratchHandle));

	const size_t slotBytes = (input.commandBytes + 4095) & ~size_t(4095);
	void* slot = NULL;
	const area_id slotArea = renku_vm_page_store_create(slotBytes, &slot);
	REQUIRE(slotArea >= B_OK && slot);
	const Arena::SlotConfig config = {nextHandle, 0x2000000, slot, slotBytes};
	REQUIRE(vm->BindKernelOwned(nextHandle, slot, config.gpuAddress, slotBytes, 3, false));
	auto* storage = new(std::nothrow) RenderQueueStorage;
	auto* arena = new(std::nothrow) Arena;
	auto* instance = new(std::nothrow) RenderQueueInstance;
	REQUIRE(storage && arena && instance && arena->Initialize(*vm, &config, 1));
	storage->arena = arena;
	storage->arenaInitialized = true;
	storage->commandHandle = nextHandle;
	storage->commandArea = slotArea;
	storage->commandAddress = slot;
	storage->commandGpuAddress = config.gpuAddress;
	uint32 queueSlot = 0;
	REQUIRE(instance->queue.Initialize() && storage->handles.Insert(1, &instance->queue, &queueSlot));
	storage->instances[queueSlot] = instance;
	storage->instanceCount = 1;
	session->queues = storage;
	session->id = 92;
	session->owner = 32;
	session->vmPinnedBytes = sRenderVmPinnedBytes = session->allocatedBytes;
	sRenderBufferNextHandle = nextHandle + 1;
	sRenderBufferSessions = session;
	sRenderBufferSessionCount = 1;

	uint64 sequence = 0;
	uint32 stage = 0;
	intel_render_queue_failure_info failure = {};
	FrameSubmitHost::sPlanes = input.state == 1 ? 3 : 1;
	FrameSubmitHost::EnableHardware(1, 1);
	const status_t result = FrameSubmitHost::RenderPrivateQueueSubmit(92, 1,
		input.commandHandle, input.commandOffset, input.commandBytes,
		input.scratchHandle, input.scratchOffset, &sequence, &stage, &failure);
	dprintf("CTS owner replay state=%s status=%d stage=%u result=%d kind=%u"
		" detail=%016" B_PRIx64 " operand=%016" B_PRIx64 " sequence=%" B_PRIu64 "\n",
		input.state ? "capture plus modeled resources" : "command only, other bytes zero",
		int(result), unsigned(stage), int(failure.operation_result), unsigned(failure.detail_kind),
		failure.detail0, failure.detail1, sequence);
	if (input.state && !input.expectedStage) {
		REQUIRE(result == B_OK && sequence == 1 && FrameSubmitHost::sFrameExecutions == 1
			&& !vm->RootLeaseActive() && !storage->drawBound && !storage->transfer.IsSet()
			&& !storage->frameCharge && !storage->ownerFaulted && instance->queue.LastSubmitted() == 1);
		bool checked = false;
		for (auto* obj = session->objects; obj; obj = obj->next) {
			if (obj->handle != input.outputHandle)
				continue;
			REQUIRE(obj->logicalSize == 4096);
			const uint32* dst = static_cast<const uint32*>(obj->backingAddress);
			for (unsigned i = 0; i < 1024; ++i)
				REQUIRE(dst[i] == (FrameSubmitHost::sPlanes == 3 ? i + 1
					: i % 4 ? 0xa5310000u + i : ~(0x32540000u + i)));
			checked = true;
		}
		REQUIRE(checked);
	} else {
		REQUIRE(result == B_BAD_DATA && !sequence && !FrameSubmitHost::sFrameExecutions
			&& !vm->RootLeaseActive() && !storage->arena && !storage->drawBound
			&& !storage->transfer.IsSet() && !session->vmUsedByDevice
			&& !instance->queue.LastSubmitted() && !failure.cleanup_stage && !failure.cleanup_status);
		REQUIRE(stage == INTEL_RENDER_QUEUE_FAILURE_STREAM_ANALYSIS
			|| stage == INTEL_RENDER_QUEUE_FAILURE_DRAW_PREFLIGHT);
		if (input.expectedStage) {
			REQUIRE(stage == input.expectedStage && uint32(failure.operation_result) == input.expectedResult
				&& failure.detail_kind == input.expectedDetailKind && failure.detail0 == input.expectedDetail);
		}
	}
	REQUIRE(FrameSubmitHost::RenderPrivateQueueCloseSession(92) == B_OK);
	REQUIRE(ObserveHostClose(92) == B_OK && !sRenderBufferSessions && !sRenderBufferSessionCount
		&& !sRenderVmPinnedBytes && frame_stores_empty() && memory.pinCount == memory.unpinCount);
	return 0;
}

#endif
