// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include <IntelN100Gen12OwnerSnapshot.h>

using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
using Snapshot = IntelN100Gen12OwnerSnapshot;

static bool
AllowRange(void*, uint64_t, size_t)
{
	return true;
}

static bool
RejectRange(void*, uint64_t, size_t)
{
	return false;
}

static bool
CopyRange(void* context, uint64_t, size_t bytes, void* destination)
{
	memcpy(destination, context, bytes);
	return true;
}

static bool
RejectImage(void*, const Snapshot::OwnerImage&, const uint32_t*, size_t)
{
	return false;
}

static bool
Revalidate(void*, const Snapshot::OwnerImage& image, const uint32_t* words,
	size_t commandBytes)
{
	if (commandBytes != image.commandBytes)
		return false;
	Analyzer::BatchView view = {image.gpuBase, words, commandBytes};
	Analyzer::Analysis analysis = {};
	return Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::Success && analysis.setupOnly && analysis.drawCount == 0;
}

static void
SetBase(uint32_t* words, size_t offset, uint64_t address, uint32_t mocs)
{
	words[offset] = (uint32_t)(address & UINT64_C(0xfffff000))
		| (mocs << 4) | 1;
	words[offset + 1] = (uint32_t)(address >> 32);
}

static void
MakeSba(uint32_t* words, uint64_t base, uint32_t mocs)
{
	memset(words, 0, 23 * sizeof(uint32_t));
	words[0] = UINT32_C(0x61010014);
	SetBase(words, 1, base + 0x1000, mocs);
	SetBase(words, 4, base + 0x2000, mocs + 1);
	SetBase(words, 6, base + 0x3000, mocs + 2);
	SetBase(words, 8, base + 0x4000, mocs + 3);
	SetBase(words, 10, base + 0x5000, mocs + 4);
	SetBase(words, 16, base + 0x6000, mocs + 5);
	SetBase(words, 19, base + 0x7000, mocs + 6);
	words[13] = UINT32_C(0x1001); // Dynamic heap: one 4 KiB unit.
	words[3] = UINT32_C(0x55) << 16;
	words[22] = UINT32_C(0x05000000);
}

static void
TestDistinctSetupOnlyStreamsBuildReadOnlyOwnerImages()
{
	uint32_t first[23] = {};
	MakeSba(first, UINT64_C(0x120000), 0x11);
	Analyzer::BatchView view = {UINT64_C(0x800000), first, sizeof(first)};
	Analyzer::Analysis analysis = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::Success);
	assert(analysis.setupOnly && analysis.drawCount == 0
		&& !analysis.drawState.captured);

	Snapshot::SetupPlan plan = {};
	assert(Snapshot::PlanSetup(view.sourceGpuAddress, view.byteCount, 1,
		analysis, plan) == Snapshot::kSuccess);
	uint8_t imageStorage[4096] = {};
	Snapshot::OwnerImage image = {};
	assert(Snapshot::BuildSetup(first, sizeof(first), view.sourceGpuAddress, 1,
		plan, analysis, 1, UINT64_C(0x1000000), imageStorage,
		sizeof(imageStorage), CopyRange, Revalidate, first, image)
		== Snapshot::kSuccess);
	assert(image.resourceCount == 1 && !image.resources[0].gpuWrites
		&& image.resources[0].kind == Snapshot::kCommand);
	assert(Snapshot::BuildSetup(first, sizeof(first), view.sourceGpuAddress, 1,
		plan, analysis, 1, UINT64_C(0x1000000), imageStorage,
		sizeof(imageStorage), CopyRange, RejectImage, first, image)
		== Snapshot::kRevalidationFailed);
	assert(image.cpuBase == NULL && image.commandBytes == 0
		&& image.resourceCount == 0);

	uint32_t second[24] = {};
	MakeSba(second + 1, UINT64_C(0x3a0000), 0x21);
	second[0] = 0; // Legal MI_NOOP before a semantically distinct SBA update.
	Analyzer::BatchView secondView = {UINT64_C(0x900000), second,
		24 * sizeof(uint32_t)};
	assert(Analyzer::Analyze(&secondView, 1, AllowRange, NULL, analysis)
		== Analyzer::Success);
	assert(analysis.setupOnly && analysis.packetCount == 3);

}

static void
TestRejectsBadSetupAddressesAndUnapprovedRegisterWrites()
{
	uint32_t words[23] = {};
	MakeSba(words, UINT64_C(0x120000), 0x11);
	words[2] = UINT32_C(0x00010000);
	Analyzer::BatchView view = {UINT64_C(0xa00000), words, sizeof(words)};
	Analyzer::Analysis analysis = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::InvalidAddress);

	MakeSba(words, UINT64_C(0x120000), 0x11);
	words[1] = UINT32_C(0xfffff111);
	words[2] = UINT32_C(0x0000ffff);
	words[12] = UINT32_C(0x00002001);
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::InvalidAddress);

	words[0] = UINT32_C(0x11000001); // MI_LOAD_REGISTER_IMM.
	words[1] = UINT32_C(0x00002000); // Unapproved destination register.
	words[2] = UINT32_C(0x12345678);
	words[3] = UINT32_C(0x05000000);
	view.byteCount = 4 * sizeof(uint32_t);
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::UnsupportedPacket);

	words[0] = UINT32_C(0x11000001);
	words[1] = UINT32_C(0x2090);
	words[2] = UINT32_C(0x00000020); // Correct destination, wrong mask/value.
	words[3] = UINT32_C(0x05000000);
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::UnsupportedPacket);
}

static void
TestRejectsSetupLriRegistersWithoutOwnerRestore()
{
	const uint32_t registers[] = {
		UINT32_C(0x2580), UINT32_C(0x6604), UINT32_C(0x2090),
		UINT32_C(0x20d8), UINT32_C(0x7000), UINT32_C(0xb134),
		UINT32_C(0x4200), UINT32_C(0x4204), UINT32_C(0x2668),
		UINT32_C(0x266c)
	};
	for (size_t i = 0; i < sizeof(registers) / sizeof(registers[0]); ++i) {
		uint32_t words[] = {UINT32_C(0x11000001), registers[i], UINT32_C(0),
			UINT32_C(0x05000000)};
		Analyzer::BatchView view = {UINT64_C(0xb10000), words, sizeof(words)};
		Analyzer::Analysis analysis = {};
		Analyzer::Report report = {};
		assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis,
			&report) == Analyzer::UnsupportedPacket);
		assert(report.gpuAddress == registers[i]);
	}
}

static void
TestChecksCpsOffsetWithinEffectiveDynamicHeapAndOwnerMapping()
{
	uint32_t words[25] = {};
	MakeSba(words, UINT64_C(0x120000), 0x11);
	words[22] = UINT32_C(0x78220000);
	words[23] = UINT32_C(0x20);
	words[24] = UINT32_C(0x05000000);
	Analyzer::BatchView view = {UINT64_C(0xc00000), words, sizeof(words)};
	Analyzer::Analysis analysis = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::Success);
	assert(analysis.setupOnly);
	assert(Analyzer::Analyze(&view, 1, RejectRange, NULL, analysis)
		== Analyzer::OwnerRejected);

	words[23] = UINT32_C(0x1000); // CPS_STATE extends beyond the SBA size.
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::InvalidAddress);
	words[23] = 1; // Misaligned relative address.
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::MalformedPacket);
}


static void
TestCpsPointerIsCheckedAgainstFinalSbaState()
{
	uint32_t words[47] = {};
	MakeSba(words, UINT64_C(0x120000), 0x11);
	words[22] = UINT32_C(0x78220000);
	words[23] = UINT32_C(0x800);
	MakeSba(words + 24, UINT64_C(0x220000), 0x11);
	words[37] = 1; // Final dynamic heap is explicitly empty.
	words[46] = UINT32_C(0x05000000);
	Analyzer::BatchView view = {UINT64_C(0xc80000), words, sizeof(words)};
	Analyzer::Analysis analysis = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::InvalidAddress);
}

static void
TestRejectsUnrestoredBindlessRegisterPairWrites()
{
	uint32_t words[29] = {};
	MakeSba(words, UINT64_C(0x120000), 0x11);
	words[22] = UINT32_C(0x11000001);
	words[23] = UINT32_C(0x2668);
	words[24] = UINT32_C(0x126000);
	words[25] = UINT32_C(0x11000001);
	words[26] = UINT32_C(0x266c);
	words[27] = 0;
	words[28] = UINT32_C(0x05000000);
	Analyzer::BatchView view = {UINT64_C(0xd00000), words, sizeof(words)};
	Analyzer::Analysis analysis = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::UnsupportedPacket);
	words[24] += 4096;
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::UnsupportedPacket);
}


static void
TestRejectsTypedRegisterPairLriForBindlessBase()
{
	uint32_t words[28] = {};
	MakeSba(words, UINT64_C(0x120000), 0x11);
	words[22] = UINT32_C(0x11000003);
	words[23] = UINT32_C(0x2668);
	words[24] = UINT32_C(0x126000);
	words[25] = UINT32_C(0x266c);
	words[26] = 0;
	words[27] = UINT32_C(0x05000000);
	Analyzer::BatchView view = {UINT64_C(0xd40000), words, sizeof(words)};
	Analyzer::Analysis analysis = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::UnsupportedPacket);
}


static void
TestRejectsUnboundedShaderReferenceInSetupOnlyBatch()
{
	uint32_t words[10] = {
		UINT32_C(0x78100007), UINT32_C(0x00001040), UINT32_C(1), 0, 0, 0, 0,
		UINT32_C(5), 0, UINT32_C(0x05000000)
	};
	Analyzer::BatchView view = {UINT64_C(0xd80000), words, sizeof(words)};
	Analyzer::Analysis analysis = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::UnsupportedPacket);
}

static void
TestAcceptsSemanticallyValidInitStatePacketsInDifferentOrders()
{
	uint32_t words[72] = {};
	size_t count = 0;
	words[count++] = UINT32_C(0x69041310); // 3D pipeline with Gfx12 masks.
	words[count++] = UINT32_C(0x79190002); // Disabled binding-table pool.
	words[count++] = 0x11;
	words[count++] = 0;
	words[count++] = 0;
	words[count++] = UINT32_C(0x790a0001); // AA line parameters.
	words[count++] = 0;
	words[count++] = 0;
	words[count++] = UINT32_C(0x79000002); // Full drawing rectangle.
	words[count++] = 0;
	words[count++] = UINT32_MAX;
	words[count++] = 0;
	words[count++] = UINT32_C(0x784c0000); // Disabled chromakey.
	words[count++] = 0;
	words[count++] = UINT32_C(0x78500003); // DX10.1 raster mode.
	words[count++] = UINT32_C(0x00800000);
	words[count++] = 0;
	words[count++] = 0;
	words[count++] = 0;
	words[count++] = UINT32_C(0x780d0000); // Gen12 one-sample defaults.
	words[count++] = 0;
	words[count++] = UINT32_C(0x78520003); // No HiZ operation overrides.
	words[count++] = 0;
	words[count++] = 0;
	words[count++] = 0;
	words[count++] = 0;
	words[count++] = UINT32_C(0x791c0007); // Sample pattern payload is typed.
	for (unsigned i = 0; i < 8; ++i)
		words[count++] = 0;
	words[count++] = UINT32_C(0x78260000); // Disabled VS BTP.
	words[count++] = 0;
	words[count++] = UINT32_C(0x78270000); // Disabled HS BTP.
	words[count++] = 0;
	words[count++] = UINT32_C(0x78280000); // Disabled DS BTP.
	words[count++] = 0;
	words[count++] = UINT32_C(0x78290000); // Disabled GS BTP.
	words[count++] = 0;
	words[count++] = UINT32_C(0x782a0000); // Disabled PS BTP.
	words[count++] = 0;
	words[count++] = UINT32_C(0x78220000); // CPS offset zero is disabled.
	words[count++] = 0;
	words[count++] = UINT32_C(0x791f000c); // Subslice hash table layout.
	for (unsigned i = 0; i < 13; ++i)
		words[count++] = 0;
	words[count++] = UINT32_C(0x791e0000); // Enable the supplied hash table.
	words[count++] = UINT32_C(0x00200020);
	words[count++] = UINT32_C(0x05000000);
	Analyzer::BatchView view = {UINT64_C(0xe00000), words,
		count * sizeof(uint32_t)};
	Analyzer::Analysis analysis = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::Success);
	assert(analysis.setupOnly && analysis.drawCount == 0);

	words[15] |= UINT32_C(0x01000000); // Reserved raster bit.
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::MalformedPacket);
}

static void
TestRejectsUnsupportedGen12MultisampleState()
{
	uint32_t words[] = {UINT32_C(0x780d0000), 0, UINT32_C(0x05000000)};
	Analyzer::BatchView view = {UINT64_C(0xe00000), words, sizeof(uint32_t)};
	Analyzer::Analysis analysis = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::MalformedPacket);

	view.byteCount = sizeof(words);
	const uint32_t unsupported[] = {2, 0x10, 0x20, UINT32_C(1) << 31};
	for (uint32_t payload : unsupported) {
		words[1] = payload;
		assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
			== Analyzer::MalformedPacket);
	}
}

static void
TestValidatesGen12PushConstantAllocationGroup()
{
	uint32_t words[] = {
		0x79120000, 8, 0x79130000, 0, 0x79140000, 0,
		0x79150000, 0, 0x79160000, (8 << 16) | 24, 0x05000000
	};
	Analyzer::BatchView view = {UINT64_C(0xe00000), words, sizeof(words)};
	Analyzer::Analysis analysis = {};
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::Success);
	assert(analysis.setupOnly && analysis.packetCount == 6);

	const uint32_t unsupported[] = {
		(6 << 16) | 24, // Overlaps the vertex-stage allocation.
		(10 << 16) | 24, // Exceeds the Gen12 32 KiB partition.
		(8 << 16) | 23, // Violates the 2 KiB allocation granularity.
		(8 << 16) | 24 | (1 << 8) // Reserved payload bit.
	};
	for (uint32_t payload : unsupported) {
		words[9] = payload;
		assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
			== Analyzer::MalformedPacket);
	}
	words[9] = (8 << 16) | 24;
	words[4] = 0x79130000; // Duplicate stage in place of DS.
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::MalformedPacket);
	words[4] = 0x79140000;
	view.byteCount = 9 * sizeof(uint32_t);
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::MalformedPacket);

	uint32_t subsequentState[13] = {};
	memcpy(subsequentState, words, 10 * sizeof(uint32_t));
	subsequentState[10] = 0x780d0000;
	subsequentState[12] = 0x05000000;
	view.dwords = subsequentState;
	view.byteCount = sizeof(subsequentState);
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::UnsupportedPacket);
}

static void
TestGen12RenderBarriersCannotWriteOrChangeAddressSpace()
{
	uint32_t words[] = {
		0x7a000204, 0x00101000, 0, 0, 0, 0,
		0x7a000204, 0x00103001, 0, 0, 0, 0,
		0x69041310, 0x680b0000, 0x05000000
	};
	Analyzer::BatchView view = {UINT64_C(0xe00000), words, sizeof(words)};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	assert(Analyzer::Analyze(&view, 1, RejectRange, NULL, analysis, &report)
		== Analyzer::Success);
	assert(analysis.setupOnly && analysis.packetCount == 5);

	const uint32_t unsafeFlags[] = {
		1U << 8,  // Notification.
		1U << 9,  // Disable indirect state pointers.
		1U << 14, // Post-sync memory write.
		1U << 18, // TLB invalidation.
		1U << 23, // MMIO post-sync write.
		1U << 24  // GGTT destination.
	};
	for (uint32_t flag : unsafeFlags) {
		words[7] = 0x00103001 | flag;
		assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis, &report)
			== Analyzer::UnsupportedPacket);
		assert(report.dwordOffset == 6 && report.packet == 0x7a000204);
	}
	words[7] = 0x00103001;
	words[8] = 0x2000;
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::UnsupportedPacket);
	words[8] = 0;
	words[11] = 1;
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::UnsupportedPacket);
	words[11] = 0;
	view.byteCount = 11 * sizeof(uint32_t);
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::MalformedPacket);
	view.byteCount = sizeof(words);
	words[13] |= 1; // VF statistics collection is outside this path.
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis, &report)
		== Analyzer::UnsupportedPacket);
	assert(report.dwordOffset == 13 && report.packet == 0x680b0001);
}

static void
TestGen12NullDepthAndStencilPackets()
{
	uint32_t words[] = {
		0x78050006, 0xe1000000, 0, 0, 0, 4, 0, 0,
		0x78060006, 0xe0000000, 0, 0, 0, 4, 0, 0,
		0x78070003, 4 << 25, 0, 0, 0,
		0x78040001, 0, 0,
		0x05000000
	};
	Analyzer::BatchView view = {UINT64_C(0xe00000), words, sizeof(words)};
	Analyzer::Analysis analysis = {};
	Analyzer::Report report = {};
	assert(Analyzer::Analyze(&view, 1, RejectRange, NULL, analysis, &report)
		== Analyzer::UnsupportedPacket);
	assert(report.dwordOffset == 24 && report.packet == 0x05000000);
	assert(!analysis.setupOnly && analysis.scratchWrites.count == 0);

	const size_t nonZeroDisallowed[] = {2, 4, 7, 10, 12, 15, 18, 20, 22, 23};
	for (size_t index : nonZeroDisallowed) {
		words[index] = 1;
		assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
			== Analyzer::MalformedPacket);
		words[index] = 0;
	}
	words[1] |= 1U << 28; // Depth write enable.
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::MalformedPacket);
	words[1] ^= 1U << 28;
	words[9] ^= 1U << 30; // Non-null stencil surface type.
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::MalformedPacket);
	words[9] ^= 1U << 30;
	view.byteCount = 20 * sizeof(uint32_t);
	assert(Analyzer::Analyze(&view, 1, AllowRange, NULL, analysis)
		== Analyzer::MalformedPacket);
}

int
main()
{
	TestDistinctSetupOnlyStreamsBuildReadOnlyOwnerImages();
	TestRejectsBadSetupAddressesAndUnapprovedRegisterWrites();
	TestRejectsSetupLriRegistersWithoutOwnerRestore();
	TestChecksCpsOffsetWithinEffectiveDynamicHeapAndOwnerMapping();
	TestCpsPointerIsCheckedAgainstFinalSbaState();
	TestRejectsUnrestoredBindlessRegisterPairWrites();
	TestRejectsTypedRegisterPairLriForBindlessBase();
	TestRejectsUnboundedShaderReferenceInSetupOnlyBatch();
	TestAcceptsSemanticallyValidInitStatePacketsInDifferentOrders();
	TestRejectsUnsupportedGen12MultisampleState();
	TestValidatesGen12PushConstantAllocationGroup();
	TestGen12RenderBarriersCannotWriteOrChangeAddressSpace();
	TestGen12NullDepthAndStencilPackets();
	return 0;
}
