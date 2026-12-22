// SPDX-License-Identifier: MIT
// Host-only device signals for successive warm queue submits in FrameSubmitHost.
// The production callbacks own image construction, evidence checks, VM
// publication, client writeback and retirement.
static bool sFinalCheckFails;
static unsigned sFrameExecutions, sFrameWrites;
static unsigned sPlanes = 4;
static uint64 sExpectedQueue;
static uint32 sExpectedImage;
static Fixture sBanks[2];
static TestRcs::FakeOwnerIo sIo;
static bool sOaWritten;
static RenderQueueTransactionContext* sRequest;


static void
EnableHardware(uint64 expectedQueueSequence, uint32 expectedImageSequence)
{
	REQUIRE(!sExpectedQueue && !sFrameExecutions && expectedQueueSequence && expectedImageSequence);
	alignas(4096) static uint64_t pages[12][512];
	static unsigned allocated;
	auto allocate = [](void*, IntelN100PpgttTree::Page& page) {
		if (allocated == 12)
			return false;
		const unsigned i = allocated++;
		page = {i + 1, pages[i], UINT64_C(0x7000000) + i * 4096};
		return true;
	};
	auto release = [](void*, uint64_t) { return false; };
	NativeGpu::RcsRetirementStore::View a, b;
	REQUIRE(!sQueueRetirement.Lookup(0, a)
		&& sQueueRetirement.Initialize({NULL, NativeRetirementHold, NativeRetirementDrop,
			allocate, release})
		&& allocated == 12 && !sQueueRetirement.Lookup(2, a)
		&& sQueueRetirement.Lookup(0, a) && sQueueRetirement.Lookup(1, b)
		&& a.root == b.root && a.root == UINT64_C(0x7000000)
		&& a.batch != b.batch && a.cookie != b.cookie && a.cookieGpu < b.batchGpu);
	a.cookie[0] = 0x235478ba;
	sExpectedQueue = expectedQueueSequence;
	sExpectedImage = sRenderQueueSubmissionSequence = expectedImageSequence;
	sRenderQueuePriorActiveTag = 0x7ff;
	sRenderCursor = 0;
	sQueueRcsActiveBank = 0;
	const auto input = MakeInput();
	sRenderAnvQueueProfile = *input.contextRestoreProfile;
	sRenderAnvQueueProfileValid = true;

	// Model a previously published diagnostic context on the other bank.
	// Only this initial publication has no client VM.
	sIo.safe = sIo.visible = true;
	sIo.registers[0x209c / 4] = 0x200;
	auto write = [](void* context, uint32 offset, uint32 value) {
		auto& io = *static_cast<TestRcs::FakeOwnerIo*>(context);
		if (offset % 4 || offset >= sizeof(io.registers))
			return false;
		io.registers[offset / 4] = value;
		return true;
	};
	NativeGpu::RcsEngine::IO io = {&sIo, TestRcs::Now, TestRcs::Safe,
		TestRcs::EngineRead, write, TestRcs::Visible};
	uint64 descriptor = 0;
	REQUIRE(sRenderEngine.Initialize(io, input.identity, input.revision,
		input.hwspGgtt, 100000, 0)
		&& intel_n100_rcs_descriptor(input.identity, input.revision, 0x20000, 17, &descriptor)
		&& sRenderEngine.Publish(io, descriptor));
	sRenderDefaultValid = sRenderRetired = true;
}


static const auto NativeRenderEnsureQueueBacking = [](NativeRenderQueueBacking& backing,
	NativeRenderQueueBackingFailure&) -> status_t {
	REQUIRE(sExpectedQueue && sFrameExecutions < 3);
	const unsigned bank = NativeGpu::RcsQueueBank::Inactive(sQueueRcsActiveBank);
	auto& sBacking = sBanks[bank];
	auto input = MakeInput();
	if (!bank) {
		input.clientContextGgtt += 0x40000;
		input.retireContextGgtt += 0x40000;
		input.clientRingGgtt += 0x40000;
		input.retireRingGgtt += 0x40000;
	}
	backing = {NativeGpu::RcsQueueBank::Inactive(sQueueRcsActiveBank),
		sBacking.clientContext, sBacking.retireContext, sBacking.clientRing, sBacking.retireRing,
		input.clientContextGgtt, input.retireContextGgtt, input.clientRingGgtt,
		input.retireRingGgtt, input.hwspGgtt};
	return B_OK;
};


static uint64 HandshakeTime(void*) { return TestRcs::Now(&sIo); }
static bool NativeRenderSafe(void*) { return TestRcs::Safe(&sIo); }
static bool NativeVisible(void*) { return TestRcs::Visible(&sIo); }
static void HandshakePause(void*) { TestRcs::Relax(&sIo); }
static const auto ResetClock = [](GroupContext& group) { return group.resetDeadline > sIo.clock; };


static bool
NativeRenderRawRead(void*, uint32 offset, uint32& value)
{
	return offset == IntelN100Gen12TlbInvalidate::kRenderRegister
		? sOaWritten && TestRcs::TlbRead(&sIo, offset, value) : TestRcs::EngineRead(&sIo, offset, value);
}


static bool
NativeRenderRawWrite(void*, uint32 offset, uint32 value)
{
	// This owner submits with Wa_2207587034 enabled. The OA write
	// must follow the render invalidate and precede its first poll.
	if (offset == IntelN100Gen12TlbInvalidate::kOaRegister) {
		REQUIRE(!sOaWritten && value == 1 && sIo.timelineCount
			&& sIo.timeline[sIo.timelineCount - 1] == TestRcs::kTlb
			&& sIo.vm->RootStateFor(sIo.lease) == IntelN100ClientVm::RootPublished);
		sOaWritten = true;
		return true;
	}
	return offset == IntelN100Gen12TlbInvalidate::kRenderRegister
		? TestRcs::TlbWrite(&sIo, offset, value) : TestRcs::EngineWrite(&sIo, offset, value);
}


static bool
ReadFrameEvent(void* context, uint32 offset, uint64& event)
{
	if (!TestRcs::ReadEvent(context, offset, event))
		return false;
	auto& request = *sRequest;
	auto& storage = *request.storage;
	const uint32 start = kN100CsbBuffer + sRenderCursor * 8;
	if (sRenderCursor && offset == start + 8)
		TestRcs::Record(sIo, TestRcs::kActivation);
	if (offset == start + 2 * 8) {
		if (sRenderCursor)
			TestRcs::Record(sIo, TestRcs::kRetire);
		REQUIRE(!sFrameWrites && RenderQueueTransferBound(request)
			&& storage.drawSegmentCount == (sPlanes < 4 ? 7u : sPlanes == 5 ? 15u : 16u)
			&& storage.transfer->OutputCount() == sPlanes
			&& storage.transfer->CurrentStage() == RenderQueueTransferCompletion::Armed);
		if (sPlanes == 5) {
			using Prep = RenderQueueFramePreparation;
			const size_t retained = storage.drawBytes + sizeof(Prep::Image::Completion);
			const size_t peak = sizeof(Prep::Workspace) + sizeof(Prep::Mesh::Workspace)
				+ retained + storage.drawBytes;
			REQUIRE(storage.frameCharge == retained && storage.drawBytes == storage.drawMappingBytes
				&& request.session->vmPinnedBytes >= retained && sRenderVmPinnedBytes >= retained);
			REQUIRE(IntelN100PinnedVmBudget::CanReserve(request.session->vmPinnedBytes - retained,
				sRenderVmPinnedBytes - retained, peak, RenderBufferPhysicalBytes()));
			dprintf("HOST mesh peak=%zu retained=%zu image=%zu workspace=%zu\n",
				peak, retained, size_t(storage.drawBytes), sizeof(Prep::Mesh::Workspace));
		}
		const auto& scratch = storage.drawSegments[sPlanes < 4 ? 4 : 3];
		REQUIRE(scratch.cpuAddress && scratch.gpuWrites && scratch.logicalBytes == sizeof(uint64));
		if (sPlanes < 4) {
			// Model device stores only, leaving publication and retirement
			// to the actual owner transaction.
			const auto& source = storage.drawSegments[5];
			const auto& targets = storage.drawSegments[6];
			REQUIRE(!source.gpuWrites && targets.gpuWrites && source.logicalBytes == 4096
				&& targets.logicalBytes == sPlanes * 4096);
			const auto* src = static_cast<const uint32*>(source.cpuAddress);
			auto* dst = static_cast<uint32*>(targets.cpuAddress);
			if (sPlanes == 3) {
				for (unsigned i = 0; i < 1024; ++i)
					REQUIRE(src[i] == i + 1);
				// One Y tile. Each successive column holds 32 rows of 16 bytes.
				memcpy(dst, src, 4096);
				for (unsigned i = 0; i < 1024; ++i) {
					const unsigned tile = i / 32 * 4 + i / 4 % 8 * 128 + i % 4;
					dst[1024 + tile] = dst[i];
					dst[2048 + i] = dst[1024 + tile];
				}
			} else {
				REQUIRE(sPlanes == 1);
				for (unsigned i = 0; i < 1024; i += 4)
					dst[i] = ~src[i];
			}
			sFrameWrites = sPlanes;
		} else {
			// Distinguishable synthetic planes. The owner must perform
			// the only copies back into the original client ranges.
			const unsigned sites[] = {7, 11, 9, 12, 13};
			for (unsigned i = 0; i < sPlanes; ++i) {
				const unsigned site = sites[i];
				const auto& part = storage.drawSegments[site];
				REQUIRE(part.cpuAddress && part.gpuWrites && part.logicalBytes == 0x40000);
				memset(part.cpuAddress, ++sFrameWrites + sPlanes * (sFrameExecutions - 1), part.logicalBytes);
			}
		}
	} else if (offset == start + 3 * 8) {
		NativeGpu::RcsRetirementStore::View view;
		REQUIRE(sFrameWrites == sPlanes && request.independentRetirement
			&& RenderQueueRetirementView(request, view)
			&& request.image.cookieGpu == view.cookieGpu
			&& view.batch != storage.auxiliaryAddress && !view.cookie[0]);
		const auto* batch = view.batch;
		auto* cookie = view.cookie;
		using Retire = NativeGpu::RcsRetireBatch;
		REQUIRE(batch[12] == Retire::kMiBatchBufferEnd);
		for (unsigned i = 0; i < 3; ++i) {
			const uint32* store = batch + i * 4;
			REQUIRE(store[0] == Retire::kMiStoreDataImmediate
				&& (uint64(store[2]) << 32 | store[1]) == request.image.cookieGpu + i * 4);
			cookie[i] = store[3];
		}
	}
	return true;
}


static const auto RenderQueueCsbIo = [](RenderQueueTransactionContext& request) {
	REQUIRE(&request == sRequest && request.imageInput.initializeDepthState == (sPlanes >= 4)
		&& request.imageInput.allocatePushConstants == (sPlanes >= 4));
	auto& sBacking = sBanks[request.backing.bank];
	const uint64 gpu = request.storage->drawImage.gpuBase;
	const uint32 startup[] = {
		0x78500003, 0x00800000, 0, 0, 0, 0x780d0000, 0, 0x78520003, 0, 0, 0, 0,
		0x79120000, 6, 0x79130000, 0x60006, 0x79140000, 0xc0006,
		0x79150000, 0x120006, 0x79160000, 0x180008, 0x786d1f00, 4,
		0x18800101, uint32(gpu), uint32(gpu >> 32), 0x04000001, 0x02800000
	};
	const uint32 copyRing[] = {0x04000001, 0x18800101, uint32(gpu), uint32(gpu >> 32),
		0x04000001, 0x02800000};
	if (sPlanes < 4)
		REQUIRE(sBacking.clientContext[1024 + 7] == sizeof(copyRing)
			&& !memcmp(sBacking.clientRing, copyRing, sizeof(copyRing)));
	else
		REQUIRE(sBacking.clientContext[1024 + 7] == 176 && sBacking.clientRing[14] == 0x69041310
			&& !memcmp(sBacking.clientRing + 15, startup, sizeof(startup)));
	REQUIRE(sBacking.retireContext[1024 + 7] == 24 && sBacking.retireRing[1] == 0x18800101
		&& (uint64(sBacking.retireRing[3]) << 32 | sBacking.retireRing[2])
			== request.imageInput.retireBatchGpu);
	auto root = [](const uint32* ctx) {
		return uint64(ctx[1024 + 0x31]) << 32 | ctx[1024 + 0x33];
	};
	REQUIRE(root(sBacking.retireContext) == UINT64_C(0x7000000)
		&& root(sBacking.clientContext) == request.imageInput.pml4Dma
		&& root(sBacking.clientContext) != root(sBacking.retireContext));
	REQUIRE(sRenderCursor == 3 * (sFrameExecutions - 1));
	sIo.tail = sRenderCursor + 3;
	sIo.events[sRenderCursor + 1] = TestRcs::Event(request.clientTag, 0x7ff, true);
	sIo.events[sRenderCursor + 2] = TestRcs::Event(request.retireTag, request.clientTag, false);
	sIo.events[sRenderCursor + 3] = TestRcs::Event(0x7ff, request.retireTag, false);
	return IntelN100CsbReader::Io{&sIo, TestRcs::CsbNow, TestRcs::Safe, TestRcs::ReadTail,
		ReadFrameEvent, TestRcs::Acquire, TestRcs::Relax, NULL, NULL};
};


static const auto RenderQueueEngineIdleAndClear = [](void*) {
	return TestRcs::EngineIdleAndErrorClear(&sIo);
};
static bool RenderQueueBootstrapOwner(void*) { return false; }
static NativeGpu::RcsPrivateQueueBootstrap::State
RenderQueueBootstrapState(void* request)
{
	using Bootstrap = NativeGpu::RcsPrivateQueueBootstrap;
	return request == sRequest && !sRequest->coldBootstrap && sRenderDefaultValid
		&& sRenderRetired && sRenderEngine.LastReport().stage == NativeGpu::RcsEngine::Published
		? Bootstrap::Ready : Bootstrap::Reject;
}


static const auto NativeRenderPrivateQueueBootstrapState = [](bool&, uint32&, uint32&,
	NativeRenderQueueBootstrapFailure&) { return false; };
static const auto RenderQueueLogStalledDraw = [](RenderQueueTransactionContext&) { REQUIRE(false); };
static const auto RenderQueueObserveAfterDeadline = RenderQueueLogStalledDraw;


static const auto NativeRenderExecutePrivateQueue = [](NativeRenderQueueWork& work,
	uint64 deadline) -> status_t {
	REQUIRE(sExpectedQueue && sFrameExecutions < 3 && !work.coldBootstrap && deadline && work.run);
	sRequest = static_cast<RenderQueueTransactionContext*>(work.context);
	REQUIRE(sRequest && sRequest->queueSequence == sExpectedQueue + sFrameExecutions
		&& sRequest->sequence == sExpectedImage + sFrameExecutions);
	if (!sFrameExecutions && sPlanes >= 4)
		REQUIRE(sRenderQueuePriorSession == sRequest->session && sRenderQueuePriorStorage == sRequest->storage);
	else
		REQUIRE(!sRenderQueuePriorSession && !sRenderQueuePriorStorage);
	sIo.timelineCount = 0;
	sFrameWrites = 0;
	sOaWritten = false;
	sIo.vm = sRequest->session->vm;
	sIo.lease = sRequest->lease;
	HandshakeContext handshake = {};
	handshake.original.identity = 0x46d18086;
	GroupContext group = {};
	group.handshake = &handshake;
	++sFrameExecutions;
	const bool ok = work.run(work.context, &group, sIo.clock + 100000);
	sRequest = NULL;
	const unsigned timeline[] = {TestRcs::kPublished, TestRcs::kActivation, TestRcs::kRetire,
		TestRcs::kIdle, TestRcs::kTlb};
	REQUIRE(sIo.timelineCount == sizeof(timeline) / sizeof(timeline[0])
		&& !memcmp(sIo.timeline, timeline, sizeof(timeline)));
	const auto& report = sRenderQueueTransaction.LastReport();
	REQUIRE(ok && report.stage == NativeGpu::RcsOwnerTransaction::Complete
		&& report.cookieMatched && report.engineIdleAndErrorClear && report.outputWritten
		&& report.tlbInvalidated && report.rootRetired && report.rootReleased
		&& !report.resourcesRetained && sFrameWrites == sPlanes && sQueueRcsActiveBank == int(sFrameExecutions % 2));
	return sFinalCheckFails ? B_IO_ERROR : B_OK;
};
