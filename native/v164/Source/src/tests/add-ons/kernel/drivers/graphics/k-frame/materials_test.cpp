// SPDX-License-Identifier: MIT
#include <algorithm>
#include "../intel_n100_fake_vm_backend.h"
#include "../intel_n100_fake_rcs_owner.h"
#include "../intel_n100_rcs_queue_fixture.h"
#include "render/RenderQueueStartup.h"
#include "IntelN100Gen12FrameImage.h"
#include "IntelN100RenderQueue.h"
#include "IntelN100Gen12IndexedStream.h"
#include "IntelN100Gen12FrameMaterials.h"
#include "IntelN100Gen12FramePassTables.h"
#include "IntelN100Gen12FramePrograms.h"
#include "IntelN100Gen12VertexArithmetic.h"
#include "IntelN100Gen12FrameInterpolation.h"
#include "IntelN100Gen12FullscreenVertex.h"
#include "../rm006_v81t_vertex_fixture.h"
#include "IntelN100Gen12FullscreenEffects.h"
using FullscreenEffects = IntelN100Gen12FullscreenEffects;
#include <assert.h>
#include <stdio.h>
#include <memory>
#include <utility>
#include <vector>

#include "IntelN100Gen12OwnerSnapshot.h"

// Only the native OS storage wrappers are modeled here. Use the actual
// owner callbacks, queue, bound VM image, and production completion capacity.
using RenderQueueTransferCompletion = IntelN100Gen12TransferCompletion<
	IntelN100Gen12RenderStreamAnalyzer::kMaxTransfers,
	IntelN100Gen12RenderStreamAnalyzer::kMaxTransfers>;
struct RenderQueueTransactionContext {
	struct Session { IntelN100ClientVm* vm; uint64_t vmPinnedBytes = 0; };
	struct Storage {
		struct Transfer {
			std::unique_ptr<RenderQueueTransferCompletion>& record;
			bool IsSet() const { return record != nullptr; }
			RenderQueueTransferCompletion* operator->() const { return record.get(); }
			void SetTo(RenderQueueTransferCompletion* next) { assert(!record); record.reset(next); }
			void Unset() { record.reset(); }
		} transfer;
		void* drawAddress;
		uint64_t drawGpu;
		size_t drawBytes, drawMappingBytes;
		IntelN100ClientVm::OwnerImageSegment* drawSegments;
		size_t drawSegmentCount;
		bool drawBound, ownerFaulted;
		int drawArea;
		IntelN100Gen12OwnerSnapshot::OwnerImage drawImage;
		IntelN100SubmissionArena* arena = nullptr;
		bool closing = false, rcsFaulted = false;
		uint64_t frameCharge = 0;
		bool loggedMeshLayout = false;
		bool loggedLargeMesh = false;
	};
	Session* session;
	Storage* storage;
	IntelN100RenderQueue* queue;
	uint64_t queueHandle, lease, ticket, queueSequence;
	uint32_t sequence, clientTag, nonce;
	bool setupOnly, transferSubmission;
};
#include "render/RenderQueueTransferCallbacks.inc"
using RenderBufferSession = RenderQueueTransactionContext::Session;
using RenderQueueStorage = RenderQueueTransactionContext::Storage;
using uint32 = uint32_t;
using uint64 = uint64_t;
static constexpr int B_OK = 0;
static constexpr uint64_t INTEL_RENDER_MAX_BUFFER_SIZE = UINT64_C(1073741824);
static struct {
	void* address;
	size_t bytes;
	bool failCreate, failDelete, allocated, changeOnPin;
	unsigned creates, deletes;
} store;
static int renku_vm_page_store_create(size_t bytes, void** address)
{
	assert(!store.allocated && bytes == store.bytes);
	++store.creates;
	if (store.failCreate)
		return -1;
	store.allocated = true;
	*address = store.address;
	return 18;
}
static int delete_area(int area)
{
	assert(area == 18 && store.allocated);
	++store.deletes;
	if (store.failDelete)
		return -1;
	store.allocated = false;
	return B_OK;
}
static uint64_t sRenderVmPinnedBytes;
static uint64_t RenderBufferPhysicalBytes() { return UINT64_C(4) << 30; }
#include "IntelN100PinnedVmBudget.h"
#include "render/RenderQueueDrawRelease.inc"
// Map Haiku kernel diagnostics to the host stdio interface for this include.
#include <inttypes.h>
#define B_PRIu64 PRIu64
#define B_PRIuSIZE "zu"
#define B_PRIx32 PRIx32
#define dprintf(...) fprintf(stderr, __VA_ARGS__)
#include "render/RenderQueueFramePreparation.inc"
#undef dprintf
#undef B_PRIx32
#undef B_PRIuSIZE
#undef B_PRIu64
#include "render/RenderQueueStreamAnalysis.inc"

struct FrameVM : IntelN100ClientVm {
	uint64_t failAddress = 0;
	bool mismatch = false;
	bool CopyClientRangeForSnapshot(uint64_t lease, uint64_t address, size_t bytes,
		void* data, ClientRange& range) const
	{
		if (!IntelN100ClientVm::CopyClientRangeForSnapshot(lease, address, bytes, data, range))
			return false;
		if (address != failAddress)
			return true;
		if (!mismatch)
			return false;
		++range.offset;
		return true;
	}
};

// Host arithmetic model for a single active lane of the inspected
// fullscreen vertex program. The dispatch places XP0 in r2 and VertexID
// in r4. Evaluate the integer prefix and the final bounded A64 offset.
static uint32_t
LiteralOffset(const uint8_t* code, uint32_t xp0, uint32_t vertexId)
{
	uint32_t r[128] = {};
	r[2] = xp0;
	r[4] = vertexId;
	bool flag = false;
	for (size_t i = 0; i < 19; ++i) {
		uint32_t w[4];
		memcpy(w, code + i * 16, sizeof(w));
		const auto op = w[0] & 127;
		const auto dst = w[1] >> 24;
		const auto a = r[(w[2] >> 8) & 127];
		const auto b = w[3];
		const auto rhs = r[(b >> 8) & 127];
		switch (op) {
			case 0x61: // Ignore the copied URB handle.
				if (dst != 127)
					r[dst] = b;
				break;
			case 0x40:
				if (w[2] >> 24 == 0x16) {
					r[dst] = a - rhs;
					flag = r[dst] == 0;
				} else
					r[dst] = a + (w[0] == 0x30240 ? b : rhs);
				break;
			case 0x41:
				if (w[1] == 0x20018660) {
					using Vertex = IntelN100Gen12FullscreenVertex;
					Vertex::SignedMulHigh pair;
					if (!Vertex::DecodeSignedMulHigh(code + i * 16, (19 - i) * 16, pair))
						return UINT32_MAX;
					const int64_t product = int64_t(int32_t(r[pair.source])) * pair.multiplier;
					r[pair.destination] = uint64_t(product) >> 32;
					++i;
				} else
					r[dst] = a * uint32_t(int16_t(b));
				break;
			case 0x49:
				return UINT32_MAX; // No preceding accumulator product.
			case 0x68: r[dst] = a >> b; break;
			case 0x70:
				if (!flag)
					flag = int32_t(a) >= int32_t(b);
				break;
			case 0x62:
				r[dst] = i == 18 ? (a < b ? a : b) : (flag ? a : rhs);
				break;
			case 0x69: r[dst] = a << b; break;
			default: assert(false);
		}
	}
	return r[11];
}

using Plan = IntelN100Gen12FrameMaterials<FrameVM>;
using Pass = IntelN100Gen12FramePassTables;

int main(int argc, char** argv)
{
	const bool compiled = argc == 3 && !strcmp(argv[2], "compiler-vs");
	assert(argc == 1 || argc == 2 || compiled);
	const bool tlbFault = argc >= 2 && !strcmp(argv[1], "tlb-fault");
	const bool badCookie = argc >= 2 && !strcmp(argv[1], "bad-cookie");
	const bool busy = argc >= 2 && !strcmp(argv[1], "busy");
	const bool ambiguous = argc >= 2 && !strcmp(argv[1], "ambiguous");
	const bool fault = tlbFault || badCookie || busy || ambiguous;
	const bool definedControl = argc >= 2 && !strcmp(argv[1], "defined-vs");
	const bool definedVs = compiled || definedControl;
	const bool deferredRollback = argc >= 2 && !strcmp(argv[1], "deferred-rollback");
	const bool retainedRollback = deferredRollback || (argc >= 2 && !strcmp(argv[1], "retained-rollback"));
	assert(argc == 1 || fault || definedControl || retainedRollback);
	const bool copied = !badCookie && !busy && !ambiguous;
	uint32_t words[24046];
	Pass::Mapping maps[13];
	assert(fread(words, sizeof(words), 1, stdin) == 1);
	assert(fread(maps, sizeof(maps), 1, stdin) == 1);
	constexpr size_t pages = 3074 + 512 + 64 + 79 + 256 + 256;
	constexpr size_t capacity = 0x263000 + Plan::FirstMapping - Plan::FirstBytes;
	constexpr size_t slotPages = 24, slotBytes = slotPages * 4096;
	constexpr size_t pinned = pages + 2 * slotPages;
	using Backend = SizedFakeVmBackend<pinned + capacity / 4096>;
	auto backend = std::make_unique<Backend>();
	auto io = backend->Backend();
	io.pin = [](void* context, void* address, uint64_t& physical) {
		if (!Backend::Pin(context, address, physical))
			return false;
		if (store.changeOnPin && store.address == address) {
			static_cast<uint8_t*>(address)[0] ^= 1;
			store.changeOnPin = false;
		}
		return true;
	};
	FrameVM vm;
	assert(vm.Initialize(io, IntelN100DirectoryUncached));
	size_t start[109] = {}, size[109] = {};
	uint64_t base[109] = {};
	size_t used = 0;
	for (auto& b : maps) {
		const auto h = b.handle;
		assert(h < 109 && !size[h] && b.bytes && b.bytes % 4096 == 0);
		assert(b.bytes / 4096 <= pages - used);
		size[h] = b.bytes;
		start[h] = used;
		base[h] = b.address;
		assert(vm.Bind(h, backend->backingPages[used], b.address, b.bytes, 3,
			h == 7 || h == 22 || h == 16 || h == 25));
		used += b.bytes / 4096;
	}
	assert(used == pages);
	// Synthetic command placement, independent of the captured resource addresses.
	constexpr uint64_t commandBase = 0x560000000ULL;
	auto* commands = backend->backingPages[pages];
	IntelN100SubmissionArena staging;
	IntelN100SubmissionArena::SlotConfig slot = {
		111, commandBase + slotBytes, backend->backingPages[pages + slotPages], slotBytes
	};
	assert(vm.Bind(110, commands, commandBase, slotBytes, 3, false));
	assert(vm.BindKernelOwned(slot.bindingHandle, slot.cpuAddress, slot.gpuAddress, slotBytes, 3, false));
	assert(staging.Initialize(vm, &slot, 1));
	// VM-only mapping deliberately absent from the captured BO list.
	const uint64_t nullBase = UINT64_C(64) << 30;
	const uint64_t nullBytes = UINT64_C(8) << 30;
	assert(vm.BindNullRange(nullBase, nullBytes));
	auto at = [&](uint64_t h, uint64_t offset, uint64_t n = 1) {
		assert(h < 109 && offset < size[h] && n <= size[h] - offset);
		assert(n <= 4096 - offset % 4096);
		return backend->backingPages[start[h] + offset / 4096] + offset % 4096;
	};
	Pass::Record early[13], fixed[19];
	size_t fixedCount = 0;
	size_t count = 0;
	for (size_t i = 0; i < 1830; ++i) {
		Pass::Record r;
		assert(fread(&r, sizeof(r), 1, stdin) == 1);
		assert(r.handle < 109 && r.bytes <= sizeof(r.data));
		memcpy(at(r.handle, r.address - base[r.handle], r.bytes), r.data, r.bytes);
		if (r.kind == 1) {
			assert(fixedCount < 19);
			fixed[fixedCount++] = r;
		}
		if (r.word < 1361 && r.kind != 1) {
			assert(count < 13);
			early[count++] = r;
		}
	}
	using Programs = IntelN100Gen12FramePrograms<FrameVM>;
	Programs::Upload reference[Programs::Count];
	for (auto& u : reference) {
		assert(fread(&u, sizeof(u), 1, stdin) == 1);
		assert(u.offset < size[18] && u.length <= size[18] - u.offset);
		for (size_t i = 0; i < u.length; ++i)
			assert(fread(at(18, u.offset + i), 1, 1, stdin) == 1);
	}
	std::vector<uint8_t> originalBinary(336), definedBinary(368);
	if (compiled) {
		for (auto* binary : {&originalBinary, &definedBinary})
			assert(fread(binary->data(), 1, binary->size(), stdin) == binary->size());
	}
	assert(fgetc(stdin) == EOF && !ferror(stdin));
	// Source-derived test inputs from Q2-050 vk_common.c. The L
	// command capture records their ranges but not their contents.
	const float vertices[] = {
		-1, -1, 0, 0, 1, 1, 1, 1, -1, 1, 0, 1, 1, -1, 1, 0
	};
	const uint32_t indices[] = {0, 1, 2, 0, 3, 1};
	static_assert(sizeof(vertices) == 64 && sizeof(indices) == 24);
	memcpy(at(29, 0, sizeof(vertices)), vertices, sizeof(vertices));
	memcpy(at(29, 128, sizeof(indices)), indices, sizeof(indices));
	*at(108, 0x38000) = 11;
	*at(108, 0x38000 + Plan::FirstBytes - 1) = 22;
	*at(108, 0x3000) = 33;
	*at(108, 0x3000 + Plan::SecondBytes - 1) = 44;
	*at(16, 0) = 55;
	uint64_t root = 0, lease = 0;
	assert(vm.AcquireRoot(root, lease));
	auto programs = std::make_unique<Programs::Output>();
	auto relocate = [&](uint64_t address, size_t available = 24046) {
		bool ok = Programs::Capture(vm, lease, words, available, 0xeffeffffe100, reference, address, *programs);
		assert(programs->committed == (ok ? 5 : 0));
		return ok;
	};
	auto checkLiteral = [](const uint8_t* code, uint64_t base) {
		assert(IntelN100Gen12FullscreenVertex::Inspect(code, 432, base, 48));
		assert(!IntelN100Gen12FullscreenVertex::Inspect(code, 431, base, 48));
		assert(!IntelN100Gen12FullscreenVertex::Inspect(code, 432, base, 47));
		assert(!IntelN100Gen12FullscreenVertex::Inspect(code, 432, base + 16, 48));
	};
	// Q2-050 world_warp.vert reads positions[gl_VertexIndex % 3].
	// These expected values are test data only.
	const float clip[3][4] = {{-1, -1, 0, 1}, {3, -1, 0, 1}, {-1, 3, 0, 1}};
	IntelN100Gen12FrameFetch::Plan fetchPlan;
	assert(IntelN100Gen12FrameFetch::Describe(words, 24046, 0xeffeffffe100, programs->work,
		Programs::History::Run::MaxRecords, fetchPlan));
	const auto* primitive = words + fetchPlan.history.nonIndexed;
	assert(primitive[0] == 0x7b000808 && primitive[2] == 3 && !primitive[3] && !primitive[7]);
	auto checkPositions = [&](const uint8_t* vertex) {
		for (uint32_t lane = 0; lane < primitive[2]; ++lane) {
			const auto offset = LiteralOffset(vertex, primitive[7], lane);
			assert(offset == lane * 16);
			assert(!memcmp(vertex + Programs::CodeBytes + 16 + offset, clip[lane], 16));
		}
	};
	checkLiteral(at(18, Programs::Vertex), 0x300005000ULL);
	checkPositions(at(18, Programs::Vertex));
	using FullVS = IntelN100Gen12FullscreenVertex;
	assert(fetchPlan.history.fullscreenEntryBytes == 64);
	// Give the fullscreen draw a different allocation from the indexed run.
	// Round half the original count down to a multiple of eight.
	assert(words[536] == 0x78580001 && words[537] == 0x801000 && words[538] == 0x0df80df8);
	words[537] = 0x801001;
	words[538] = 0x06f806f8;
	Programs::History::Result changedHistory;
	assert(Programs::History::Parse(words, 24046, 0xeffeffffe100, programs->work,
		Programs::History::Run::MaxRecords, changedHistory));
	assert(changedHistory.fullscreenEntryBytes == 128 && changedHistory.indexedEntryBytes == 64);
	words[537] = 0x801000;
	words[538] = 0x0df80df8;
	FullVS::Effects fullEffects;
	for (size_t entry : {64, 31, 32, 0}) {
		const bool ok = FullVS::InspectLinked(at(18, Programs::Vertex), 432,
			0x300005000ULL, 48, entry, fullEffects);
		assert(ok == (entry >= 32));
		assert(fullEffects.urbEnd == (ok ? 32u : 0u)
			&& fullEffects.literalBase == (ok ? 0x300005000ULL : 0)
			&& fullEffects.literalBytes == (ok ? 48u : 0u));
	}
	for (uint64_t addr : {0x100000ull, 0xffffa000ull, 0xffffb000ull, 0x740000000ull, 0x7fffffffa000ull}) {
		assert(relocate(addr));
		uint32_t lo, hi;
		auto* vertex = programs->heap + Programs::Vertex;
		checkLiteral(vertex, addr + Programs::Positions);
		checkPositions(vertex);
		assert(FullVS::InspectLinked(vertex, 432, addr + Programs::Positions, 48,
			fetchPlan.history.fullscreenEntryBytes, fullEffects));
		assert(fullEffects.literalBase == addr + Programs::Positions
			&& fullEffects.literalBytes == 48 && fullEffects.urbEnd == 32);
		memcpy(&hi, vertex + 28, 4);
		memcpy(&lo, vertex + 44, 4);
		assert((uint64_t(hi) << 32 | lo) == addr + Programs::Positions);
		for (size_t i = 0; i < Programs::HeapBytes; ++i) {
			if ((i >= 0x4e5c && i < 0x4e60) || (i >= 0x4e6c && i < 0x4e70))
				continue;
			assert(programs->heap[i] == *at(18, i));
		}
	}
	assert(!relocate(0) && !relocate(1) && !relocate(0x7fffffffb000ull));
	assert(!relocate(0x100000, 21));
	// Test both active vertex stages. A different starting GRF can
	// still fit the URB allocation while changing every shader input.
	for (size_t vsWord : {561, 1217}) {
		auto& input = words[vsWord + 6];
		const uint32_t original = input;
		for (unsigned start = 0; start < 32; ++start) {
			input = (original & ~(31u << 20)) | (start << 20);
			assert(relocate(0x100000) == (start == 2));
		}
		input = original;
		for (unsigned bit : {4, 11, 12}) {
			input ^= 1u << bit;
			assert(!relocate(0x100000));
			input = original;
		}
		// Capacity alone cannot authorize a different payload layout.
		const size_t allocation = vsWord == 561 ? 536 : 1195;
		words[allocation + 1] ^= 1;
		input ^= 2u << 11;
		assert(!relocate(0x100000));
		input = original;
		assert(relocate(0x100000));
		words[allocation + 1] ^= 1;
		for (unsigned bit : {0, 8, 16, 21}) {
			words[vsWord + 8] ^= 1u << bit;
			assert(!relocate(0x100000));
			words[vsWord + 8] ^= 1u << bit;
		}
	}
	assert(relocate(0x100000));
	puts("PASS both VS dispatch register sweeps and URB input, clip, cull and output controls");
	// Disabled pointers must not retain unrelated addresses after rebasing.
	size_t unused = 0;
	for (size_t dw : {202, 454, 892, 1108}) {
		words[dw] = 32;
		assert(!relocate(0x100000));
		words[dw] = 0;
	}
	puts("PASS four nonzero unused VS table offsets rejected");
	for (size_t dw : {108, 360, 798, 1014, 178, 868, 204, 206, 208, 456, 458, 460,
			894, 896, 898, 1110, 1112, 1114, 185, 187, 437, 439, 616, 618,
			875, 877, 1091, 1093, 1272, 1274}) {
		words[dw] ^= 0x10000;
		assert(!relocate(0x100000));
		words[dw] ^= 0x10000;
		++unused;
	}
	printf("PASS %zu disabled stage and alternate kernel pointer mutations rejected\n", unused);
	for (size_t dw : {108, 360, 798, 1014, 178, 868, 185, 187, 437, 439, 616, 618,
			875, 877, 1091, 1093, 1272, 1274}) {
		words[dw + 1] ^= 1;
		assert(!relocate(0x100000));
		words[dw + 1] ^= 1;
	}
	for (size_t dw : {437, 439, 616, 618, 1091, 1093, 1272, 1274}) {
		uint32_t saved = words[dw];
		words[dw] = 0;
		assert(relocate(0x100000));
		words[dw] = saved;
	}
	puts("PASS 18 high-word changes rejected, eight zero alternate pointers accepted");
	for (size_t dw : {430, 562, 609, 1084, 1218, 1265}) {
		words[dw] ^= 64;
		assert(!relocate(0x100000));
		words[dw] ^= 64;
	}
	for (const auto& u : reference) {
		auto& last = *at(18, u.offset + u.length - 1);
		last ^= 1;
		assert(!relocate(0x100000));
		last ^= 1;
	}
	assert(relocate(0x100000));
	// Recompute identity for each wrong terminal message. A digest
	// match alone cannot establish a stage-appropriate endpoint.
	for (auto& u : reference) {
		const auto original = u;
		auto* code = at(18, u.offset);
		const size_t length = u.offset == Programs::Vertex ? size_t(Programs::CodeBytes) : u.length;
		auto* terminal = code + length - 16;
		for (unsigned function = 0; function < 16; ++function) {
			if (function == unsigned(terminal[11] >> 4))
				continue;
			const auto saved = terminal[11];
			terminal[11] = (saved & 15) | (function << 4);
			assert(IntelN100ShaderDigest::Sha256(code, u.length, u.digest));
			assert(!relocate(0x100000));
			terminal[11] = saved;
		}
		terminal[0] ^= 3; // SEND versus SENDC
		assert(IntelN100ShaderDigest::Sha256(code, u.length, u.digest));
		assert(!relocate(0x100000));
		terminal[0] ^= 3;
		u = original;
	}
	assert(relocate(0x100000));
	puts("PASS 75 wrong terminal functions and five swapped SEND opcodes rejected");
	// Keep reference digests in sync so rejection comes from the
	// instruction and dataflow checks after capture.
	const auto vertexReference = reference[2];
	const struct { unsigned offset; uint8_t byte; } invalid[] = {
		{9, 77}, {0x37, 120}, {0x4c, 1}, {0x79, 2}, {0x89, 77}, {0x99, 78},
		{0x99, 2}, {0x8c, 0}, {0x8e, 0}, {0x9c, 0}, {0xce, 0},
		{0xd9, 79}, {0x107, 6}, {0x12c, 48}, {0x191, 0}
	};
	for (const auto& change : invalid) {
		auto* code = at(18, Programs::Vertex);
		const auto saved = code[change.offset];
		code[change.offset] = change.byte;
		assert(IntelN100ShaderDigest::Sha256(code, vertexReference.length, reference[2].digest));
		assert(!relocate(0x100000));
		code[change.offset] = saved;
		reference[2] = vertexReference;
	}
	assert(relocate(0x100000));
	puts("PASS fullscreen vertex defined inputs, zero header, preserved handle, clamp and A64 wait");
	auto* fullscreen = programs->heap + Programs::Vertex;
	for (unsigned byte = 17 * 16; byte < 432; ++byte) {
		for (unsigned bit = 1; bit <= 128; bit <<= 1) {
			fullscreen[byte] ^= bit;
			assert(!IntelN100Gen12FullscreenVertex::Inspect(fullscreen, 432, 0x105000, 48));
			fullscreen[byte] ^= bit;
		}
	}
	for (uint8_t reg : {8, 9}) {
		uint8_t& dst = fullscreen[16 * 5 + 7];
		const auto saved = dst;
		dst = reg;
		assert(!IntelN100Gen12FullscreenVertex::Inspect(fullscreen, 432, 0x105000, 48));
		dst = saved;
	}
	uint8_t copy[432];
	// The same values reach the same registers, but moving the first ADD
	// past the broadcasts leaves too little distance for the MUL's @7.
	for (unsigned slot : {3, 4, 5, 6}) {
		memcpy(copy, fullscreen, sizeof(copy));
		memcpy(copy, fullscreen + 16 * slot, 16);
		memcpy(copy + 16 * slot, fullscreen, 16);
		assert(!IntelN100Gen12FullscreenVertex::Inspect(copy, 432, 0x105000, 48));
	}
	// Both ADDs require their immediately preceding result.
	for (unsigned slot : {11, 13}) {
		memcpy(copy, fullscreen, sizeof(copy));
		copy[slot * 16 + 1] = 0;
		assert(!IntelN100Gen12FullscreenVertex::Inspect(copy, 432, 0x105000, 48));
	}
	// Rename r0 to r15 throughout. The timing requirement follows the
	// producer and consumers even when the register number changes.
	memcpy(copy, fullscreen, sizeof(copy));
	for (unsigned byte : {7, 0x89, 0x99, 0xd9, 0xe9})
		copy[byte] = 15;
	assert(IntelN100Gen12FullscreenVertex::Inspect(copy, 432, 0x105000, 48));
	memcpy(copy + 48, copy, 16);
	memcpy(copy, fullscreen + 48, 16);
	assert(!IntelN100Gen12FullscreenVertex::Inspect(copy, 432, 0x105000, 48));
	puts("PASS fullscreen vertex rejects seven insufficient ordered waits and accepts r15 rename");
	memcpy(copy, fullscreen, sizeof(copy));
	for (uint32_t x = 0; x < 65536; ++x) {
		assert(LiteralOffset(copy, x, 0) == 16 * (x % 3));
		assert(LiteralOffset(copy, 0, x) == 16 * (x % 3));
	}
	for (uint32_t x : {0x7fffffffu, 0x80000000u, 0xffffffffu, 0xfffffffeu}) {
		const auto mod = (int64_t(int32_t(x)) % 3 + 3) % 3;
		assert(LiteralOffset(copy, 0, x) == 16 * mod);
	}
	FullVS::SignedMulHigh pair;
	auto decode = [&](size_t bytes) {
		return FullVS::DecodeSignedMulHigh(copy + 0x80, bytes, pair);
	};
	assert(decode(32) && !pair.source && pair.destination == 1 && pair.multiplier == 1431655766);
	for (unsigned n = 0; n < 32; ++n)
		assert(!decode(n) && !pair.source && !pair.destination && !pair.multiplier);
	assert(!FullVS::DecodeSignedMulHigh(nullptr, 32, pair));
	for (unsigned i = 0; i < 32; ++i) {
		for (unsigned bit = 1; bit < 256; bit <<= 1) {
			copy[0x80 + i] ^= bit;
			// The destination and high half of the multiplier can vary
			// independently. The caller separately checks the destination.
			assert(decode(32) == ((i == 23 && bit < 128) || i >= 30));
			copy[0x80 + i] ^= bit;
		}
	}
	for (unsigned offset : {0x89, 0x8c, 0x8e, 0x99, 0x9c}) {
		copy[offset] ^= 1;
		assert(!decode(32) && LiteralOffset(copy, 0, 2) == UINT32_MAX
			&& !FullVS::Inspect(copy, 432, 0x105000, 48));
		copy[offset] ^= 1;
	}
	for (uint32_t value : {0u, 0x7fffffffu, 0x80000000u, 0xffffffffu}) {
		const uint32_t low = uint16_t(value) * 0x10001u;
		memcpy(copy + 0x8c, &low, 4);
		memcpy(copy + 0x9c, &value, 4);
		assert(decode(32) && pair.multiplier == int32_t(value));
	}
	memcpy(copy, fullscreen, sizeof(copy));
	puts("PASS paired signed MUL/MACH decoding, 32 truncations and 256 single-bit variants");
	// Changing the low operand together with its matching full operand
	// preserves the pairing. The arithmetic model is a separate check.
	copy[0x8c] ^= 1;
	copy[0x8e] ^= 1;
	copy[0x9c] ^= 1;
	assert(IntelN100Gen12FullscreenVertex::Inspect(copy, 432, 0x105000, 48));
	assert(decode(32) && pair.multiplier == 0x55555557);
	// A matched pair is bounded but need not compute the same index.
	// These three captured lanes agree. A synthetic large index differs.
	for (unsigned lane = 0; lane < 3; ++lane)
		assert(LiteralOffset(copy, 0, lane) == 16 * lane);
	assert(LiteralOffset(fullscreen, 0, 0x7fffffffu) == 16);
	assert(LiteralOffset(copy, 0, 0x7fffffffu) == 32);
	puts("PASS matched multiplier change preserves three lanes but changes a synthetic offset");
	memcpy(copy, fullscreen, sizeof(copy));
	puts("PASS fullscreen MUL/MACH pair, 131076 modeled indices and three clip positions before and after relocation");
	for (uint32_t low : {0xffffffd0u, 0xffffffe0u, 0xfffffff0u, 0x105001u}) {
		memcpy(copy + 44, &low, sizeof(low));
		assert(IntelN100Gen12FullscreenVertex::Inspect(copy, 432, low, 48) == (low == 0xffffffd0u));
	}
	puts("PASS fullscreen A64 host bounds, five relocations, 1280 suffix bit changes rejected");
	using Arithmetic = IntelN100Gen12VertexArithmetic;
	Arithmetic::Effects effects = {};
	auto vs = programs->heap + reference[0].offset;
	const size_t length = reference[0].length;
	auto inspect = [&]() { return Arithmetic::Inspect(vs, length, effects); };
	assert(inspect() && effects.instructions == 21 && effects.writes == 2
		&& effects.endBytes == 48 && effects.pushedDwords == 255 && effects.vertexChannels == 15
		&& effects.missingPayload == 0xc00);
	size_t exactBytes = 0;
	auto span = [&](const uint8_t* code, size_t available, size_t entry) {
		bool ok = Arithmetic::FindSpan(code, available, entry, effects, exactBytes);
		if (!ok)
			assert(!exactBytes && !effects.instructions && !effects.writes
				&& !effects.endBytes && !effects.missingPayload);
		return ok;
	};
	assert(span(vs, length, 48) && exactBytes == length && effects.endBytes == 48);
	for (size_t n = 0; n < length; ++n)
		assert(!span(vs, n, 64));
	assert(!span(vs, length, 0) && !span(vs, length, 47));
	assert(!span(nullptr, length, 64) && !span(vs, SIZE_MAX, 64));
	std::vector<uint8_t> concatenated(vs, vs + length);
	concatenated.insert(concatenated.end(), vs, vs + length);
	assert(span(concatenated.data(), concatenated.size(), 64) && exactBytes == length);
	assert(!Arithmetic::Inspect(concatenated.data(), concatenated.size(), effects));
	concatenated[length - 5] ^= 0x10;
	assert(!span(concatenated.data(), concatenated.size(), 64));
	// A valid raw read in an unrelated vertex program cannot be
	// spliced into this register proof, even before the first ADD.
	const auto* raw = kRm006V81tVertexProgram;
	while (raw < kRm006V81tVertexProgram + sizeof(kRm006V81tVertexProgram)
		&& !(raw[0] == 49 && (raw[11] >> 4) == 12))
		raw += 16;
	assert(raw < kRm006V81tVertexProgram + sizeof(kRm006V81tVertexProgram));
	for (size_t pos : {0, 16, 0x110}) {
		std::vector<uint8_t> mixed(vs, vs + length);
		mixed.insert(mixed.begin() + pos, raw, raw + 16);
		assert(!span(mixed.data(), mixed.size(), 64));
	}
	puts("PASS indexed vertex prefix, 48-byte URB footprint, trailing bytes and three RAW mixtures");
	// Accumulator dependencies and the split write tail must survive
	// deletion and reordering tests independently of payload coverage.
	for (size_t offset : {0xe0, 0x120, 0x130}) {
		std::vector<uint8_t> edited(vs, vs + length);
		edited.erase(edited.begin() + offset, edited.begin() + offset + 16);
		assert(!Arithmetic::Inspect(edited.data(), edited.size(), effects)
			&& !effects.instructions && !effects.writes);
		for (size_t at : {offset - 16, offset + 16}) {
			edited.assign(vs, vs + length);
			for (size_t j = 0; j < 16; ++j)
				std::swap(edited[offset + j], edited[at + j]);
			assert(!Arithmetic::Inspect(edited.data(), edited.size(), effects)
				&& !effects.instructions && !effects.writes);
		}
	}
	puts("PASS indexed VS dependency waits and accumulator clear, three deletions and six swaps rejected");
	// Once a wait has made a value ready, neither a replacement
	// producer with another wait nor a duplicate consumer is admitted.
	for (unsigned lane : {0u, 1u}) {
		const unsigned producer = lane ? 0xc0 : 0xd0;
		const unsigned consumer = lane ? 0xf0 : 0x100;
		std::vector<uint8_t> edited(vs, vs + 0xf0);
		edited.insert(edited.end(), vs + producer, vs + producer + 16);
		edited.insert(edited.end(), vs + 0xe0, vs + length);
		assert(!Arithmetic::Inspect(edited.data(), edited.size(), effects));
		edited.assign(vs, vs + length);
		edited.insert(edited.begin() + consumer, vs + consumer, vs + consumer + 16);
		assert(!Arithmetic::Inspect(edited.data(), edited.size(), effects));
		edited.assign(vs, vs + length);
		edited.erase(edited.begin() + consumer, edited.begin() + consumer + 16);
		assert(!Arithmetic::Inspect(edited.data(), edited.size(), effects));
	}
	puts("PASS accumulator producer replacement, duplicate consumption and missing consumption rejected");
	// Separate synthetic control. Define the final two GRFs with two
	// SIMD8 zero moves before the first URB write.
	std::vector<uint8_t> initialized(vs, vs + 0x110);
	for (unsigned dst : {125, 126}) {
		initialized.insert(initialized.end(), vs + 0x50, vs + 0x60);
		initialized[initialized.size()-9] = dst;
	}
	initialized.insert(initialized.end(), vs + 0x110, vs + length);
	assert(Arithmetic::Inspect(initialized.data(), initialized.size(), effects)
		&& !effects.missingPayload && effects.instructions == 23);
	// Separate compiler control. The Gen12.0 lowering experiment
	// emits signed zero MOVs ahead of the accumulator producers.
	std::vector<uint8_t> defined(vs, vs + 0xc0);
	for (unsigned dst : {125, 126}) {
		defined.insert(defined.end(), vs + 0x50, vs + 0x60);
		defined[defined.size() - 12] = 0x60;
		defined[defined.size() - 11] = 0x46;
		defined[defined.size() - 9] = dst;
	}
	defined.insert(defined.end(), vs + 0xc0, vs + length);
	assert(Arithmetic::Inspect(defined.data(), defined.size(), effects)
		&& !effects.missingPayload && effects.instructions == 23);
	for (size_t byte : {0xc0, 0xd0}) {
		for (size_t field : {1, 2, 3, 4, 5, 6, 8, 9, 10, 11}) {
			defined[byte + field] ^= 1;
			assert(!Arithmetic::Inspect(defined.data(), defined.size(), effects));
			defined[byte + field] ^= 1;
		}
	}
	// Even with all twelve channels written, the ordinary entry
	// point cannot establish the input window and push layout.
	using EffectPolicy = IntelN100Gen12ShaderEffectPolicy;
	EffectPolicy::Analysis ordinary = {};
	assert(EffectPolicy::AnalyzeVertex(initialized.data(), initialized.size(), ordinary)
		!= EffectPolicy::Success && !ordinary.instructionCount);
	// An unmasked scalar producer feeds the first accumulator MAD.
	// Probe both sides of the Gfx12 RegDist window without changing
	// the payload, including a second write to the same register.
	for (unsigned distance = 1; distance <= 12; ++distance) {
		std::vector<uint8_t> moved(vs, vs + length);
		std::rotate(moved.begin(), moved.begin() + 16, moved.begin() + (13-distance)*16);
		assert(Arithmetic::Inspect(moved.data(), length, effects) == (distance > 10));
		std::vector<uint8_t> repeated(vs, vs + length);
		repeated.insert(repeated.begin(), vs, vs+16);
		repeated.insert(repeated.begin() + distance*16, vs, vs+16);
		repeated[7] = repeated[distance*16 + 7] = 17;
		assert(Arithmetic::Inspect(repeated.data(), repeated.size(), effects) == (distance > 10));
	}
	// Moving the scalar MOV next to the consumer is valid only
	// when the unconditional @1 still falls between them.
	for (size_t end : {0xe0, 0xf0}) {
		std::vector<uint8_t> moved(vs, vs + length);
		std::rotate(moved.begin()+0x20, moved.begin()+0x30, moved.begin()+end);
		assert(Arithmetic::Inspect(moved.data(), length, effects) == (end == 0xe0));
	}
	puts("PASS indexed VS scalar read and rewrite distances 1..10 rejected, 11..12 accepted");
	// A previously defined scalar temporary cannot simultaneously
	// serve as the vector destination of a broadcast MAD.
	for (unsigned src : {9, 13}) {
		std::vector<uint8_t> alias(vs, vs + length);
		alias[0x30 + src] = 0;
		alias[0xc9] = 16; // later accumulator input stays defined
		alias[0x30 + src - 1] = 4;
		// Move the reader beyond the ten preceding ordered operations.
		assert(!Arithmetic::Inspect(alias.data(), length, effects));
		std::rotate(alias.begin() + 0x30, alias.begin() + 0x40, alias.begin() + 0xc0);
		assert(Arithmetic::Inspect(alias.data(), length, effects));
		alias[0xb7] = 0;
		assert(!Arithmetic::Inspect(alias.data(), length, effects));
	}
	auto rejectByte = [&](size_t index, uint8_t value) {
		const auto original = vs[index];
		vs[index] = value;
		assert(!inspect() && !effects.instructions && !effects.writes);
		vs[index] = original;
	};
	rejectByte(3, 0xa0); // compact
	rejectByte(0xe1, 0x20); // token wait cannot order an accumulator producer
	rejectByte(0x111, 0x40); // missing distance on the first SEND
	rejectByte(0x121, 0x30); // source wait cannot replace RegDist
	rejectByte(0x13f, 1); // nonzero accumulator clear
	rejectByte(0x141, 0); // missing EOT distance
	rejectByte(1, 0x30); // integer address source wait
	rejectByte(5, 0xaa); // negation outside the vertex subset
	rejectByte(8, 0x4c); // unaligned dword
	rejectByte(9, 17); // undefined scalar
	rejectByte(0xc9, 8); // lane zero of a masked vector
	rejectByte(0x105, 0xaa); // MAC negation
	rejectByte(7, 1); // handle overwrite
	rejectByte(9, 128); // unbound GRF
	rejectByte(0x30 + 15, 7); // missing vertex channel
	rejectByte(0xb0 + 9, 2); // handle copied from constant data
	rejectByte(0xc0 + 7, 32); // missing accumulator 1
	rejectByte(0x110 + 9, 7); // unproven handle
	vs[0x110 + 13] = 10;
	assert(inspect() && effects.missingPayload == 0xc80);
	vs[0x110 + 13] = 8;
	rejectByte(0x110 + 11, 0x20); // sampler
	rejectByte(0x140 + 4, 0); // missing EOT
	rejectByte(0x140 + 10, 0x2e); // overlap URB
	assert(!Arithmetic::Inspect(vs, length - 16, effects));
	vs[12] ^= 1;
	vs[7] = vs[0xc0+9] = 17;
	assert(inspect());
	vs[12] ^= 1;
	vs[7] = vs[0xc0+9] = 0;
	assert(inspect());
	using Interpolation = IntelN100Gen12FrameInterpolation;
	Interpolation::Report interpolation;
	auto fs = programs->heap + reference[1].offset;
	auto join = [&]() {
		return Interpolation::Inspect(words, 24046, 0xeffeffffe100, programs->work,
			Programs::History::Run::MaxRecords, vs, length, fs, reference[1].length, interpolation);
	};
	assert(join() && interpolation.indexedDraws == 596 && interpolation.enabled == 0xf00
		&& interpolation.consumed == 0x300 && interpolation.missing == 0xc00
		&& interpolation.coefficients[0] == 0xbb && !interpolation.coefficients[1]
		&& !interpolation.missingConsumed && interpolation.vertexPushMask == 0xff
		&& interpolation.pixelPushMask == 2 && interpolation.alphaReferenceBits == 0x3f2a7efa);
	// Clip X/Y use the accumulator paths. Texture U/V use direct MADs.
	// All 24 channel permutations leave both aggregate masks unchanged.
	const unsigned vertexOutputs[] = {4, 5, 8, 9};
	const unsigned operands[] = {0xcf, 0xdf, 0x3f, 0x4f};
	const uint8_t pushes[] = {0x05, 0x0a, 0x50, 0xa0};
	uint8_t channels[] = {3, 4, 5, 6};
	unsigned routes = 0;
	do {
		for (unsigned i = 0; i < 4; ++i) {
			assert(vs[operands[i]] == i + 3);
			vs[operands[i]] = channels[i];
		}
		assert(join() && interpolation.vertexChannels == 15
			&& interpolation.vertexPushMask == 255 && interpolation.missing == 0xc00);
		for (unsigned i = 0; i < 4; ++i) {
			const auto& input = interpolation.payload[vertexOutputs[i]];
			assert(input.vertexChannels == (1u << (channels[i] - 3))
				&& input.pushedDwords == pushes[i]);
			vs[operands[i]] = i + 3;
		}
		for (unsigned i : {0, 1, 2, 3, 6, 7, 10, 11})
			assert(!interpolation.payload[i].vertexChannels && !interpolation.payload[i].pushedDwords);
		++routes;
	} while (std::next_permutation(channels, channels + 4));
	// Exchange the two scalar ADD inputs only. Each accumulator must now
	// carry both scale terms into the final clip coordinate.
	std::swap(vs[8], vs[0x18]);
	assert(join() && interpolation.vertexPushMask == 255
		&& interpolation.payload[4].pushedDwords == 0x0d
		&& interpolation.payload[5].pushedDwords == 0x0e);
	std::swap(vs[8], vs[0x18]);
	assert(routes == 24 && join());
	puts("PASS 24 indexed vertex channel routes and swapped clip scalar inputs");
	// Sample U and V each consume origin + delta1*r2 + delta2*r3.
	// Every permutation has identical aggregate masks. Only one keeps
	// the captured XY assignment, and one more exchanges both planes.
	const size_t source[] = {0x18, 0x3c, 0x1c, 0x28, 0x48, 0x2c};
	uint8_t savedSources[6];
	unsigned permutation[] = {0, 1, 2, 3, 4, 5};
	for (unsigned i = 0; i < 6; ++i)
		savedSources[i] = fs[source[i]];
	unsigned variants = 0, xy = 0, yx = 0;
	do {
		for (unsigned i = 0; i < 6; ++i)
			fs[source[i]] = savedSources[permutation[i]];
		assert(join() && interpolation.consumed == 0x300
			&& interpolation.coefficients[0] == 0xbb && !interpolation.coefficients[1]);
		const auto& u = interpolation.u;
		const auto& v = interpolation.v;
		const uint8_t actual[] = {u.origin, u.delta1, u.delta2, v.origin, v.delta1, v.delta2};
		const uint8_t expected[] = {3, 0, 1, 7, 4, 5};
		for (unsigned i = 0; i < 6; ++i)
			assert(actual[i] == expected[permutation[i]]);
		xy += u.UsesComponent(0) && v.UsesComponent(1);
		yx += u.UsesComponent(1) && v.UsesComponent(0);
		++variants;
	} while (std::next_permutation(permutation, permutation + 6));
	for (unsigned i = 0; i < 6; ++i)
		fs[source[i]] = savedSources[i];
	assert(variants == 720 && xy == 1 && yx == 1 && join()
		&& interpolation.u.UsesComponent(0) && interpolation.v.UsesComponent(1));
	puts("PASS 720 coefficient permutations: one XY, one YX, 718 other term orders");
	auto linkedInput = [&]() {
		return Interpolation::InspectLinked(words, 24046, 0xeffeffffe100, programs->work,
			Programs::History::Run::MaxRecords, initialized.data(), initialized.size(),
			fs, reference[1].length, interpolation);
	};
	assert(linkedInput() && interpolation.vertexChannels == 15
		&& interpolation.vertexPushMask == 255 && !interpolation.missing);
	for (auto field : {1223, 1294, 1295, 1363}) {
		const auto saved = words[field];
		words[field] ^= field == 1223 ? 1u << 20 : field == 1294 ? 4u : 1u << 16;
		assert(!linkedInput() && !interpolation.indexedDraws && !interpolation.vertexChannels);
		words[field] = saved;
	}
	assert(linkedInput());
	puts("PASS defined VS payload still requires dispatch, vertex elements and push constants");
	// The alpha threshold is shader data. Its captured value is not
	// an admission requirement.
	fs[124] ^= 1;
	assert(join() && interpolation.alphaReferenceBits == 0x3f2a7efb);
	fs[124] ^= 1;
	assert(join() && interpolation.alphaReferenceBits == 0x3f2a7efa);
	// Interpolation must derive its input proof from the same command
	// snapshot, including when called on a relocated image.
	for (const auto& change : std::initializer_list<std::pair<size_t, uint32_t>>{
			{1223, 1u << 20}, {1223, 1u << 11}, {1225, 1}, {1294, 4},
			{1295, 1u << 16}, {1296, 8}, {1297, 1u << 16}, {1213, 1}}) {
		words[change.first] ^= change.second;
		assert(!join() && !interpolation.indexedDraws);
		words[change.first] ^= change.second;
	}
	assert(join());
	// The sampler token is free after the destination wait on alpha.
	for (unsigned issue = 0; issue < 16; ++issue) {
		fs[6*16+1] = 0x40 | issue;
		for (unsigned wait = 0; wait < 16; ++wait) {
			fs[7*16+1] = 0x20 | wait;
			assert(join() == (issue == wait));
			if (issue == wait)
				assert(interpolation.sample.token == issue);
			else
				assert(!interpolation.indexedDraws);
		}
	}
	fs[6*16+1] = 0x40;
	fs[7*16+1] = 0x20;
	assert(join());
	puts("PASS 256 sampler token and alpha wait combinations");
	// Rename each token together with its consumer. A live duplicate
	// or an unmatched destination wait must still fail.
	for (size_t producer : {10, 11, 12, 17, 18, 19}) {
		const size_t consumer = producer + (producer < 13 ? 4 : 5);
		auto& issue = fs[producer * 16 + 1];
		auto& wait = fs[consumer * 16 + 1];
		const uint8_t original = issue, saved = wait;
		const unsigned first = producer < 13 ? 1 : 4;
		for (unsigned token = 0; token < 16; ++token) {
			issue = (original & 0xf0) | token;
			const bool collides = token >= first && token < first + 3
				&& token != (original & 15u);
			for (unsigned consumerToken = 0; consumerToken < 16; ++consumerToken) {
				wait = 0x20 | consumerToken;
				assert(join() == (!collides && token == consumerToken));
			}
		}
		issue = original;
		wait = saved;
	}
	assert(join());
	puts("PASS 1536 LOG and EXP token pairs, unmatched waits and live duplicates");
	// Redirect one coefficient to Z and then W. Both must expose a gap.
	for (size_t i : {1, 2}) {
		fs[i*16+9] = 6;
		assert(join() && interpolation.missingConsumed == (i == 1 ? 0x400 : 0x800));
		assert(!Interpolation::InspectLinked(words, 24046, 0xeffeffffe100, programs->work,
			Programs::History::Run::MaxRecords, vs, length, fs, reference[1].length, interpolation));
		assert(!interpolation.indexedDraws && !interpolation.vertexChannels);
		assert(linkedInput() && !interpolation.missingConsumed);
		assert((i == 1 ? interpolation.u : interpolation.v).origin == (i == 1 ? 11 : 15));
		fs[i*16+9] = 5;
	}
	for (size_t i : {1, 2}) {
		const unsigned last = i == 1 ? 0x3d : 0x49;
		fs[i*16+9] = fs[i*16+13] = fs[last] = 6;
		assert(linkedInput() && (i == 1 ? interpolation.u : interpolation.v).UsesComponent(i + 1));
		fs[i*16+9] = fs[i*16+13] = fs[last] = 5;
	}
	assert(join() && interpolation.u.UsesComponent(0) && interpolation.v.UsesComponent(1));
	for (size_t dw : {1228, 1241, 1242, 1248, 1254, 1271, 1277, 1316, 1356, 1374}) {
		words[dw] ^= 1;
		assert(!join() && !interpolation.indexedDraws);
		words[dw] ^= 1;
	}
	words[1228] ^= 0x80000000u;
	assert(!join() && !interpolation.indexedDraws);
	words[1228] ^= 0x80000000u;
	// Every accepted one-bit change must be confined to an interpolation
	// source or the floating-point alpha comparison immediate.
	unsigned accepted = 0, gaps = 0;
	for (size_t i = 0; i < reference[1].length; ++i) {
		for (unsigned bit = 1; bit < 256; bit <<= 1) {
			fs[i] ^= bit;
			if (join()) {
				const bool immediate = i >= 124 && i < 128;
				const bool coefficient = i/16 >= 1 && i/16 <= 4
					&& (i%16 == 8 || i%16 == 9 || i%16 == 12 || i%16 == 13);
				assert(immediate || coefficient);
				++accepted;
				gaps += interpolation.missingConsumed != 0;
			} else
				assert(!interpolation.indexedDraws);
			fs[i] ^= bit;
		}
	}
	assert(accepted > 32 && !gaps); // r5 to r6 requires two changed bits.
	printf("PASS 3456 single-bit fragment variants, %u recognized\n", accepted);
	assert(join());
	puts("PASS indexed interpolation: XY consumed, ZW enabled without a fragment read");
	puts("PASS indexed VS host effects, 21 instructions, two URB writes, 48-byte bound, dwords 10/11 unproven");
	puts("PASS five uploads, 432-byte fullscreen VS and relocated 48-byte literal range");
	auto* warp = programs->heap + 0x5040;
	FullscreenEffects::Report warpEffects;
	auto trace = [&]() { return FullscreenEffects::Inspect(warp, 1040, warpEffects); };
	assert(trace());
	assert(warpEffects.push == 0xffe && warpEffects.reciprocal == 3 && warpEffects.sine == 2
		&& warpEffects.sourceWaits == 3 && warpEffects.destinationWaits == 6);
	assert(!FullscreenEffects::Inspect(warp, 1024, warpEffects) && !warpEffects.push);
	auto rejectEffect = [&](unsigned off, uint8_t value) {
		const auto old = warp[off];
		warp[off] = value;
		assert(!trace() && !warpEffects.push && !warpEffects.destinationWaits);
		warp[off] = old;
	};
	// A greater RegDist waits for an older producer. Check the
	// coordinate, arithmetic, conditional and reconverged paths.
	// Wa_1407528679: a masked MAD cannot replace the unmasked
	// wait on the preceding unmasked r3.1 immediate.
	warp[0x211] = 0;
	rejectEffect(0x221, 1);
	warp[0x211] = 1;
	assert(trace());
	puts("PASS masked MAD wait cannot replace NoMask sync for r3.1");
	rejectEffect(0x61, 4);
	rejectEffect(0x91, 3);
	rejectEffect(0x111, 3);
	rejectEffect(0x1b1, 0);
	rejectEffect(0x2c1, 3);
	rejectEffect(0x331, 6);
	rejectEffect(0x391, 2);
	assert(trace());
	// Write r20 immediately before IF. Only the skipped path still
	// has this writer pending at the next r20 write after ENDIF.
	std::vector<uint8_t> skip(warp, warp + 0x190);
	skip.insert(skip.end(), warp + 0x40, warp + 0x50);
	skip[0x197] = 20;
	skip.insert(skip.end(), warp + 0x190, warp + 1040);
	assert(!FullscreenEffects::Inspect(skip.data(), skip.size(), warpEffects));
	// A wait inside IF cannot order the skipped path. Place it outside.
	skip.insert(skip.begin() + 0x1a0, warp + 0x210, warp + 0x220);
	assert(FullscreenEffects::Inspect(skip.data(), skip.size(), warpEffects));
	// Keep all operand forms valid while varying the distance to a
	// second write. A compare or wait cannot turn into a GRF producer.
	for (unsigned distance : {1u, 10u, 11u}) {
		std::vector<uint8_t> spaced;
		for (unsigned i = 0; i <= distance; ++i) {
			spaced.insert(spaced.end(), warp + 0x40, warp + 0x50);
			spaced[spaced.size() - 9] = i == distance ? 19 : 19 + i;
		}
		spaced.insert(spaced.end(), warp, warp + 1040);
		assert(FullscreenEffects::Inspect(spaced.data(), spaced.size(), warpEffects)
			== (distance == 11));
	}
	puts("PASS fullscreen fragment rejects seven insufficient waits and checks rewrite distances 1/10/11");
	rejectEffect(0x31, 0x40); // reuse token after source wait
	rejectEffect(0x47, 7); // overwrite a pending reciprocal
	rejectEffect(0x49, 7); // read a pending reciprocal
	rejectEffect(0x101, 1); // remove destination wait
	rejectEffect(0x163, 0x81); // unmasked comparison on a varying register
	uint8_t compare[16];
	memcpy(compare, warp + 0x120, 16);
	memcpy(warp + 0x120, warp + 0x370, 16);
	assert(!trace()); // SEL cannot establish f0 for the predicated CMP
	memcpy(warp + 0x120, compare, 16);
	rejectEffect(0x198, 0x40); // inconsistent branch targets
	rejectEffect(0x279, 31); // missing sine input
	rejectEffect(0x291, 0xd2); // duplicate sine token
	rejectEffect(0x2a1, 0x23); // swapped destination wait
	rejectEffect(0x2e0, 0x24); // change reconvergence
	rejectEffect(0x339, 16); // defined only inside optional block
	rejectEffect(0x3da, 5); // sample another binding
	rejectEffect(0x3e1, 0x35); // source wait cannot release response
	assert(trace());
	uint8_t shortened[1024];
	memcpy(shortened, warp, 0x3f0);
	memcpy(shortened + 0x3f0, warp + 0x400, 16);
	assert(!FullscreenEffects::Inspect(shortened, sizeof(shortened), warpEffects));
	// Keep a live flag across SAMPLE, then try to skip the reset.
	uint8_t conditional[1040 + 48];
	memcpy(conditional, warp, 0x3d0);
	memcpy(conditional + 0x3d0, warp + 0x120, 16);
	memcpy(conditional + 0x3e0, warp + 0x3d0, 64);
	assert(FullscreenEffects::Inspect(conditional, 1056, warpEffects));
	const uint32_t branch[] = {0x01030022, 0xc000, 32, 32};
	memcpy(conditional + 0x400, branch, 16);
	memcpy(conditional + 0x410, warp + 0x3f0, 16);
	memcpy(conditional + 0x420, warp + 0x2e0, 16);
	memcpy(conditional + 0x430, warp + 0x400, 16);
	assert(!FullscreenEffects::Inspect(conditional, sizeof(conditional), warpEffects));
	unsigned recognized = 0;
	for (unsigned i = 0; i < 1040; ++i) {
		for (unsigned bit = 1; bit <= 128; bit <<= 1) {
			warp[i] ^= bit;
			if (trace()) {
				++recognized;
				// Immediate, operand and distance changes can preserve
				// the dataflow check. Never permit a different message.
				assert(i < 0x3d0 && warpEffects.reciprocal == 3 && warpEffects.sine == 2
					&& warpEffects.destinationWaits == 6 && warpEffects.sourceWaits == 3);
			} else
				assert(!warpEffects.push && !warpEffects.destinationWaits);
			warp[i] ^= bit;
		}
	}
	assert(recognized && trace());
	printf("PASS 8320 fullscreen fragment single-bit mutations, %u recognized\n", recognized);
	puts("PASS host SIMD8 optional block, push mask 0xffe, 3 reciprocal, 2 sine, 6 destination waits");
	auto out = std::make_unique<Plan::Output>();
	auto run = [&](uint64_t token) {
		const bool ok = Plan::Capture(vm, token, words, 24046, 0xeffeffffe100, early, maps, 13, *out);
		assert(out->committed == (ok ? 596 : 0));
		return ok;
	};
	assert(count == 13);
	assert(run(lease));
	assert(fixedCount == 19);
	using State = IntelN100Gen12FrameState<FrameVM>;
	auto state = std::make_unique<State::Workspace>();
	State::Surface::Data::Images::Layout layout = {{{0x100000, 327680}, {0x150000, 327680}},
		{{0x1a0000, 262144}, {0x1e0000, 262144}},
		{{0x220000, 262144}, {0x260000, 475136}, {0x2d8000, 94208}}};
	auto assemble = [&](uint64_t address, uint64_t bytes, uint64_t token) {
		bool ok = State::Assemble(vm, token, words, 24046, 0xeffeffffe100,
			layout, {address + bytes, 0x30000}, {address, bytes}, *state);
		assert(state->committed == (ok ? 24046 : 0));
		return ok;
	};
	const uint64_t arena = 0x1fffe0000;
	uint64_t anotherRoot, anotherLease;
	assert(vm.AcquireRoot(anotherRoot, anotherLease));
	assert(!assemble(arena, 0x44000, lease));
	assert(vm.ReleaseRoot(anotherLease, true));
	// No gap and no partial final page in the dynamic heap.
	assert(!State::Assemble(vm, lease, words, 24046, 0xeffeffffe100,
		layout, {arena + 0x45000, 0x30000}, {arena, 0x44000}, *state));
	assert(!State::Assemble(vm, lease, words, 24046, 0xeffeffffe100,
		layout, {arena + 0x44000, 0x2afff}, {arena, 0x44000}, *state));
	assert(assemble(arena, 0x44000, lease));
	{
		auto* source = at(18, reference[0].offset, defined.size());
		std::vector<uint8_t> original(source, source + defined.size());
		assert(defined.size() <= reference[1].offset - reference[0].offset);
		memcpy(source, defined.data(), defined.size());
		assert(assemble(arena, 0x44000, lease));
		assert(state->programs.uploads[0].length == defined.size()
			&& !memcmp(state->programs.heap + reference[0].offset, defined.data(), defined.size()));
		memcpy(source, original.data(), original.size());
		assert(assemble(arena, 0x44000, lease) && state->programs.uploads[0].length == length);
	}
	puts("PASS 368-byte VS assembly, both signed zero writers and original 336-byte restoration");
	for (size_t i = 0; i < Pass::RecordCount; ++i) {
		const auto& a = state->early[i];
		const auto& b = early[i];
		assert(a.word == b.word && a.kind == b.kind && a.address == b.address
			&& a.handle == b.handle && a.bytes == b.bytes && !memcmp(a.data, b.data, a.bytes));
	}
	for (const auto& r : early) {
		vm.failAddress = r.address;
		for (bool mismatch : {false, true}) {
			vm.mismatch = mismatch;
			assert(!assemble(arena, 0x44000, lease) && !state->lease && !state->commandAddress);
		}
	}
	vm.failAddress = 0;
	vm.mismatch = false;
	assert(assemble(arena, 0x44000, lease));
	assert(state->mapCount == 8);
	for (size_t i = 0; i < state->mapCount; ++i) {
		const auto& found = state->maps[i];
		size_t hits = 0;
		for (const auto& m : maps) {
			if (m.handle == found.handle && m.address == found.address
				&& m.bytes == found.bytes && m.pool == found.pool)
				++hits;
		}
		assert(hits == 1);
	}
	// Put a byte-identical null descriptor inside its own table
	// allocation. A valid descriptor does not make the roles compatible.
	auto* tableEntry = at(early[0].handle, early[0].address - base[early[0].handle], 4);
	uint32_t savedEntry;
	memcpy(&savedEntry, tableEntry, 4);
	const uint32_t mixedOffset = 0x10000;
	auto* mixed = at(early[0].handle, mixedOffset, 64);
	uint8_t savedMixed[64];
	memcpy(savedMixed, mixed, 64);
	memcpy(mixed, early[1].data, 64);
	memcpy(tableEntry, &mixedOffset, 4);
	assert(!assemble(arena, 0x44000, lease) && !state->mapCount);
	memcpy(tableEntry, &savedEntry, 4);
	memcpy(mixed, savedMixed, 64);
	assert(assemble(arena, 0x44000, lease));
	// Keep the separate diagnostic decoder's negative controls.
	for (auto& mapping : maps) {
		if (mapping.pool != Pass::Dynamic && mapping.pool != Pass::Binding
			&& mapping.pool != Pass::Internal && mapping.pool != Pass::Bindless)
			continue;
		const auto saved = mapping;
		mapping.bytes = 1;
		assert(!run(lease));
		mapping = saved;
		mapping.handle += 1000;
		assert(!run(lease));
		mapping = saved;
	}
	assert(run(lease));
	puts("PASS eight early VM allocations match captured roles without a supplied mapping list");
	puts("PASS 13 VM-derived early records match diagnostic capture, copy and range denials rejected");
	for (size_t i = 0; i < Programs::Count; ++i) {
		const auto& found = state->programs.uploads[i];
		assert(found.offset == reference[i].offset && found.length == reference[i].length
			&& !memcmp(found.digest, reference[i].digest, 32));
	}
	const auto& resources = state->surface.data.images.capture;
	const auto& directInputs = resources.uniforms.tables.direct;
	const FrameVM::ClientRange* conflicts[] = {&resources.firstTarget, &resources.target,
		&directInputs.scratch, &directInputs.attachments[0], &directInputs.attachments[1],
		&directInputs.attachments[2], &directInputs.attachments[3]};
	for (auto& program : state->programs.original) {
		const auto original = program;
		for (const auto* range : conflicts) {
			program.handle = range->handle;
			program.offset = range->offset + range->requestedBytes - 1;
			assert(!State::DisjointProgramSources(*state));
		}
		program = original;
		assert(State::DisjointProgramSources(*state));
	}
	puts("PASS 35 shader source collisions and conditional post-sample accumulator clear rejected");
	// Place the same indexed pair at two other valid starts. There
	// must be no dependency on the original offsets or upload log.
	const size_t vsNew = 0x1000, fsNew = 0x1400;
	memcpy(at(18, vsNew), at(18, reference[0].offset), reference[0].length);
	memcpy(at(18, fsNew), at(18, reference[1].offset), reference[1].length);
	words[1218] = vsNew;
	words[1265] = words[1272] = words[1274] = fsNew;
	assert(assemble(arena, 0x44000, lease));
	assert(state->programs.uploads[0].offset == vsNew && state->programs.uploads[1].offset == fsNew
		&& !memcmp(state->programs.uploads[0].digest, reference[0].digest, 32)
		&& !memcmp(state->programs.uploads[1].digest, reference[1].digest, 32));
	assert(!relocate(0x100000)); // Original provenance check still distinguishes this placement.
	for (unsigned bad : {0x1000, 0x1040, 0x6000}) {
		words[1265] = words[1272] = words[1274] = bad;
		assert(!assemble(arena, 0x44000, lease));
	}
	words[1218] = reference[0].offset;
	words[1265] = words[1272] = words[1274] = reference[1].offset;
	memset(at(18, vsNew), 0, reference[0].length);
	memset(at(18, fsNew), 0, reference[1].length);
	assert(assemble(arena, 0x44000, lease));
	// Shift the entire instruction pool inside the same VM allocation.
	const uint32_t shift = 0x10000;
	for (const auto& ref : reference)
		memcpy(at(18, shift + ref.offset), at(18, ref.offset), ref.length);
	words[23] += shift;
	assert(!assemble(arena, 0x44000, lease)); // stale absolute literal
	const uint32_t shiftedLiteral = shift + Programs::Positions;
	memcpy(at(18, shift + Programs::Vertex + 44), &shiftedLiteral, 4);
	assert(assemble(arena, 0x44000, lease));
	for (const auto& ref : reference) {
		vm.failAddress = base[18] + shift + ref.offset + 16;
		for (bool mismatch : {false, true}) {
			vm.mismatch = mismatch;
			assert(!assemble(arena, 0x44000, lease) && !state->programs.committed);
		}
	}
	vm.failAddress = 0;
	vm.mismatch = false;
	words[23] -= shift;
	for (const auto& ref : reference)
		memset(at(18, shift + ref.offset), 0, ref.length);
	assert(assemble(arena, 0x44000, lease));
	puts("PASS shifted instruction pool, stale absolute literal and ten shader copy failure controls");
	puts("PASS VM discovery of five programs, shifted indexed pair and bounded kernel intervals");
	// Discovery has no fixture digest input. These source mutations
	// must be rejected by the effects and binding checks themselves.
	const auto originalVs = reference[0];
	// Shift the first URB payload, then move each header and position
	// writer and both used varying writers to a different GRF.
	const struct { size_t byte; uint8_t reg; unsigned slot; } mutations[] = {
		{0x11d, 10, 7},
		{0x57, 17, 0}, {0x67, 17, 1}, {0x77, 17, 2}, {0x87, 17, 3},
		{0xf7, 17, 4}, {0x107, 17, 5}, {0x97, 17, 6}, {0xa7, 17, 7},
		{0x37, 17, 8}, {0x47, 17, 9}
	};
	for (const auto& mutation : mutations) {
		auto* code = at(18, originalVs.offset);
		const auto saved = code[mutation.byte];
		code[mutation.byte] = mutation.reg;
		Arithmetic::Effects changed;
		assert(Arithmetic::Inspect(code, originalVs.length, changed)
			&& changed.missingPayload == (0xc00u | (1u << mutation.slot)));
		state->programs.committed = 0;
		assert(!assemble(arena, 0x44000, lease) && state->programs.committed == 5);
		assert(!state->lease && !state->commandAddress && !state->committed);
		code[mutation.byte] = saved;
	}
	const auto originalWarp = reference[3];
	for (size_t byte : {0x101, 0x3da, 0x3e1, 0x3f5}) {
		auto* code = at(18, originalWarp.offset);
		state->programs.committed = 0;
		code[byte] ^= 1;
		assert(!assemble(arena, 0x44000, lease) && state->programs.committed == 5);
		assert(!state->lease && !state->commandAddress && !state->committed);
		code[byte] ^= 1;
	}
	puts("PASS fullscreen assembly rejected altered math wait, binding, response wait and accumulator reset");
	const auto originalFs = reference[1];
	for (size_t byte : {25, 41, 106, 113}) {
		auto* code = at(18, originalFs.offset);
		state->programs.committed = 0;
		code[byte] ^= byte < 64 ? 3 : byte == 106 ? 2 : 1;
		assert(!assemble(arena, 0x44000, lease) && state->programs.committed == 5);
		assert(!state->lease && !state->commandAddress && !state->committed);
		code[byte] ^= byte < 64 ? 3 : byte == 106 ? 2 : 1;
	}
	assert(assemble(arena, 0x44000, lease));
	puts("PASS VM-derived programs rejected for missing header, position, channels, wrong binding and unmatched wait");
	assert(!assemble(nullBase - 0x43000, 0x44000, lease));
	assert(!assemble(nullBase + nullBytes - 4096, 0x44000, lease));
	assert(assemble(nullBase - 0x74000, 0x44000, lease));
	assert(assemble(nullBase + nullBytes, 0x44000, lease));
	const auto saved = layout.sampled[0];
	layout.sampled[0].base = nullBase;
	assert(!assemble(arena, 0x44000, lease));
	layout.sampled[0] = saved;
	assert(!vm.OwnerRangeAvailableForLease(0, arena, 4096));
	assert(!vm.OwnerRangeAvailableForLease(lease, arena, UINT64_MAX));
	assert(!vm.OwnerRangeAvailableForLease(lease, arena + 1, 4096));
	assert(!vm.OwnerRangeAvailableForLease(lease, arena, 0));
	puts("PASS VM-only null heap collisions, adjacent spans and invalid owner ranges");
	assert(!assemble(0xffff8000, 0x44000, lease)); // overlaps the handle 3 mapping
	assert(!assemble(0x300000000, 0x44000, lease)); // shader pool
	for (unsigned pos : {564, 1220, 1267}) {
		words[pos] ^= 1u << 27;
		assert(!assemble(arena, 0x44000, lease));
		words[pos] ^= 1u << 27;
	}
	for (unsigned pos : {111, 117, 126, 131, 142, 147, 181, 565, 566, 612, 613,
			1221, 1222, 1268, 1269}) {
		words[pos] ^= 0x1000;
		assert(!assemble(arena, 0x44000, lease));
		words[pos] ^= 0x1000;
	}
	assert(assemble(arena, 0x44000, lease));
	auto* assembled = state->surface.data.images.words;
	using Data = State::Surface::Data;
	auto& inputs = state->surface.data;
	State::SBA::State pushBases;
	size_t pushWords;
	assert(State::SBA::Decode(assembled + 13, 22, pushBases, pushWords) == State::SBA::Success);
	const auto fullscreenWord = inputs.images.capture.uniforms.tables.direct.plan.history.nonIndexed;
	auto strictPush = [&]() {
		return State::CheckPushPackets(assembled, 24046, pushBases, fullscreenWord,
			state->programs.work, 596);
	};
	assert(strictPush());
	auto constantsMatch = [&](size_t bytes) {
		return Data::CheckConstants(inputs, {arena + 0x44000, bytes}, state->programs.work, 596);
	};
	assert(constantsMatch(inputs.committed) && !constantsMatch(inputs.committed - 1));
	for (size_t i = 0; i < 596; ++i) {
		auto& r = state->programs.work[i];
		for (auto* pointer : {&r.vs, &r.ps}) {
			const auto saved = *pointer;
			auto& other = state->programs.work[(i + 1) % 596];
			const auto word = pointer == &r.vs ? r.vsAddressWord : r.psAddressWord;
			const auto redirect = pointer == &r.vs ? other.vs : other.ps;
			memcpy(assembled + word, &redirect, 8);
			assert(!strictPush());
			memcpy(assembled + word, &saved, 8);
			*pointer = redirect;
			assert(!constantsMatch(inputs.committed));
			*pointer = saved;
			auto& byte = inputs.bytes[saved - (arena + 0x44000) + 4];
			byte ^= 1;
			assert(!constantsMatch(inputs.committed));
			byte ^= 1;
		}
	}
	assert(constantsMatch(inputs.committed));
	assert(strictPush());
	puts("PASS 1193 strict owner push packets and 1192 in-heap command redirects rejected");
	puts("PASS 1192 redirected constants and 1192 changed push dwords rejected");
	// Tie the test-only register assumptions to the assembled fullscreen
	// stage. FrameState has already checked the inactive shader stages.
	auto payload = [&]() {
		if (assembled[608] != 0x7820000a || assembled[609] != 0x5040
			|| assembled[610] || assembled[611] != 0x400c0000
			|| assembled[614] != 0x1f800801 || assembled[615] != 0x40000
			|| assembled[621] != 0x81800000 || assembled[689] != 0x80000040
			|| assembled[694] != 0x78170409 || assembled[696] != 0x20000
			|| (assembled[703] | (uint64_t(assembled[704]) << 32)) != arena + 0x43000 + State::FullscreenPush
			|| assembled[708] != 2560 || assembled[710] != 64)
			return false;
		const auto& data = state->surface.data;
		if (memcmp(state->dynamic + State::FullscreenPush,
				data.images.capture.uniforms.tables.direct.fullscreen.data, 64))
			return false;
		using Policy = IntelN100Gen12ShaderEffectPolicy;
		Policy::PixelSample request;
		if (Policy::DecodePixelSample(state->programs.heap + assembled[609] + 0x3d0,
				16, request) != Policy::Success || request.binding >= 3 || request.sampler)
			return false;
		uint32_t descriptor;
		memcpy(&descriptor, state->surface.heap + assembled[710] + request.binding * 4, 4);
		Pass::View::Range sampled;
		Pass::Sampler::SamplerState samplerState;
		if (descriptor < State::Surface::TableBytes || descriptor % 64
			|| descriptor > state->surface.committed - 64
			|| !Pass::View::Decode(state->surface.heap + descriptor, 64,
				Pass::View::Sampled, sampled, true)
			|| sampled.address != layout.sampled[0].base || sampled.bytes != layout.sampled[0].bytes
			|| !Pass::Sampler::InspectPixelNearest(state->dynamic + assembled[708],
				16, State::Page, samplerState) || samplerState.borderColorOffset != State::Border)
			return false;
		return FullscreenEffects::Inspect(state->programs.heap + assembled[609],
			reference[3].length, warpEffects) && warpEffects.push == 0xffe;
	};
	assert(payload());
	for (unsigned dw : {609, 611, 614, 615, 621, 689, 696, 703, 704, 708, 710}) {
		assembled[dw] ^= 1;
		assert(!payload());
		assembled[dw] ^= 1;
	}
	assert(payload());
	uint32_t originalEntry;
	memcpy(&originalEntry, state->surface.heap + 72, 4);
	memcpy(state->surface.heap + 72, state->surface.heap + 64, 4);
	assert(!payload()); // valid single-level view, but the draw's own color target
	memcpy(state->surface.heap + 72, &originalEntry, 4);
	state->dynamic[2560 + 13] ^= 4;
	assert(!payload());
	state->dynamic[2560 + 13] ^= 4;
	assert(payload());
	puts("PASS split U,V SAMPLE_LZ joined to private binding 2, sampler 0 and single-level image");
	assert(assembled[17] == 0x41 && assembled[18] == 2);
	assert(assembled[19] == 0x23041 && assembled[20] == 2 && assembled[26] == 0x2c001);
	assert(assembled[23] == 0xffff9041 && assembled[24] == 1 && assembled[28] == 0x6001);
	const uint32_t expectedSba[22] = {0x61010014, 0x41, 0, 0x40000,
		0x41, 2, 0x23041, 2, 0x41, 0, 0xffff9041, 1, 1, 0x2c001, 1, 0x6001,
		0xffff8041, 1, 0, 0x41, 0, 0};
	assert(!memcmp(assembled + 13, expectedSba, sizeof(expectedSba)));
	assert(!memcmp(state->nullPage, early[1].data, 64));
	for (size_t i = 64; i < 4096; ++i)
		assert(!state->nullPage[i]);
	puts("PASS all 22 SBA words, mapped arena, prefetch, scratch and inactive stage rejections");
	for (size_t i = 0; i < 19; ++i) {
		const auto& f = out->fixed[i];
		auto desc = State::Dynamic::Describe(State::Dynamic::Identify(words[f.word]));
		assert(assembled[f.word + 1] == i * 128 + desc.flags);
		assert(!memcmp(state->dynamic + i * 128, f.data, desc.bytes));
	}
	assert(assembled[708] == 2560 && assembled[1386] == 2624 && assembled[1428] == 2688);
	const auto& indexed = out->uniforms.tables.materials;
	for (unsigned i = 0; i < 3; ++i) {
		uint8_t expected[16];
		memcpy(expected, i ? indexed[i - 1].sampler.data : early[4].data, sizeof(expected));
		const uint32_t border = 2816;
		memcpy(expected + 8, &border, 4);
		assert(!memcmp(expected, state->dynamic + 2560 + i * 64, 16));
	}
	*at(2, 0x482c0 + 15) ^= 0x35;
	assert(assemble(arena, 0x44000, lease));
	assert(!memcmp(state->dynamic + 2816, at(2, 0x482c0, 16), 16));
	*at(2, 0x482c0 + 15) ^= 0x35;
	for (unsigned pos : {43,237,274,280,489,526,727,927,940,1143,1180,24023})
		assert(assembled[pos] == 0xfffff000 && assembled[pos + 1] == 1 && words[pos] == 0xffffe100);
	assert(!assemble(arena, 0x43000, lease));
	assert(!assemble(arena, 0x43fff, lease));
	assert(!assemble(0x2c0000, 0x44000, lease));
	assert(!assemble(arena, 0x44000, lease + 1));
	*at(18, 0x380) ^= 1;
	assert(!assemble(arena, 0x44000, lease));
	*at(18, 0x380) ^= 1;
	assert(assemble(arena, 0x44000, lease));
	puts("PASS offline state assembly, 19 fixed, three samplers, five uploads, 12 scratch writes");
	for (size_t i = 0; i < fixedCount; ++i) {
		const auto& f = out->fixed[i];
		assert(f.word == fixed[i].word && f.range.requestedAddress == fixed[i].address);
		assert(f.range.handle == fixed[i].handle && f.range.requestedBytes >= fixed[i].bytes);
		assert(!memcmp(f.data, fixed[i].data, fixed[i].bytes));
	}
	auto& tail = *at(2, 0x5c200 + 15 * 4 + 3);
	tail = 0x80;
	assert(!run(lease));
	tail = 0;
	words[636] |= 1;
	assert(!run(lease));
	words[636] &= ~1u;
	assert(run(lease));
	puts("PASS 19 dynamic records, full blend reads with modeled tails");
	assert(out->firstTarget.handle == 25 && out->fullscreenImage.handle == 22);
	assert(out->fullscreenImage.offset == 0xa0000);
	// A caller observation is insufficient if the live VM disagrees.
	auto& sampler = *at(2, early[4].address - base[2]);
	sampler ^= 1;
	assert(!run(lease));
	sampler ^= 1;
	assert(run(lease));
	assert(out->target.handle == 16 && out->target.requestedBytes == 262144);
	assert(out->images[0].handle == 108 && out->images[1].handle == 108);
	assert(out->uniforms.tables.materialsUsed == 2);
	for (size_t i = 0; i < 3; ++i)
		assert(out->indirect[i].range.handle == 27 && out->indirect[i].range.requestedBytes == 64);
	*at(108, 0x38000) = 0;
	assert(out->sampled[0] == 11 && out->sampled[Plan::FirstBytes-1] == 22);
	assert(out->sampled[Plan::FirstBytes] == 33 && out->sampled[Plan::FirstBytes + Plan::SecondBytes-1] == 44);
	assert(!run(lease + 1));
	auto reject = [&](unsigned h, size_t offset, uint64_t address) {
		auto p = at(h, offset + 32, 8);
		uint64_t original;
		memcpy(&original, p, 8);
		memcpy(p, &address, 8);
		assert(!run(lease));
		memcpy(p, &original, 8);
	};
	reject(4, 0x2c0, 0xffffeffefcc38000);
	reject(4, 0xac0, 0xffffeffefccff000);
	reject(3, 0x61c0, 0xffffeffeffc00000);
	reject(3, 0x61c0, 0xffffeffeffc40000);
	reject(3, 0x25c0, 0x2bfffff80);
	assert(run(lease) && out->sampled[0] == 0 && *at(16, 0) == 55);
	const auto& sourcePlanes = out->uniforms.tables.direct.attachments;
	const FrameVM::ClientRange* sources[] = {&sourcePlanes[0], &sourcePlanes[1],
		&out->firstTarget, &sourcePlanes[2], &sourcePlanes[3], &out->target};
	for (const auto* r : sources) {
		for (unsigned mismatch = 0; mismatch < 2; ++mismatch) {
			vm.failAddress = r->requestedAddress;
			vm.mismatch = mismatch;
			assert(!assemble(arena, 0x44000, lease));
			assert(!state->lease && !state->commandAddress && state->surface.committed);
			vm.failAddress = 0;
			assert(assemble(arena, 0x44000, lease));
		}
	}
	puts("PASS six backing copy failures and six range mismatches, each followed by retry");
	// Retain this exact assembled workspace through modeled completion.
	// Use markers on both sides of the two S8 boundaries and in the
	// adjacent texture. No physical queue or GPU activity is involved.
	*at(22, 0x40000) = 0xa1;
	*at(22, 0x9ffff) = 0xb2;
	*at(22, 0xa0000) = 0xc3;
	// Assemble one contiguous owner image in the fake VM. The first
	// depth plane starts on a 64 KiB boundary after state and input data.
	const uint64_t testBase = 0x1000c000;
	using Image = IntelN100Gen12FrameImage<FrameVM>;
	Image::Output packed;
	Image::Layout placement;
	// Derive placement from the tile hulls even when the largest
	// image occurs between two smaller ones. The VM still has two
	// immutable indexed-image segments.
	{
		auto pools = std::make_unique<Plan::Output>();
		pools->uniforms.tables.materialsUsed = 3;
		const size_t sizes[] = {28672, Plan::FirstBytes, Plan::SecondBytes};
		unsigned order[] = {0, 1, 2};
		do {
			assert(Image::Plan(testBase, 12690, 295, placement, 3, true));
			assert(placement.tables == 104512 && placement.inputs == 87008);
			for (size_t i = 0; i < 3; ++i)
				pools->images[i].requestedBytes = sizes[order[i]];
			size_t cursor = 0;
			for (size_t i = 0; i < 3; ++i) {
				Image::Slot slot;
				assert(Image::Images::SampleSlot(*pools, placement.images, i, slot));
				const bool large = order[i] == 1;
				assert(slot.bytes == sizes[order[i]]);
				assert(slot.base == placement.images.sampled[large ? 1 : 2].base
					+ (large ? 0 : cursor));
				if (!large)
					cursor += slot.bytes;
			}
		} while (std::next_permutation(order, order + 3));
		size_t offset, size;
		pools->images[0].requestedBytes = Plan::FirstBytes;
		pools->images[1].requestedBytes = 28672;
		pools->images[2].requestedBytes = 65536;
		pools->ys[2] = true;
		Image::Slot ys;
		assert(Image::Images::SampleSlot(*pools, placement.images, 2, ys)
			&& ys.base == placement.images.sampled[2].base + 65536
			&& ys.base % 65536 == 0 && ys.bytes == 65536);
		pools->images[1].requestedBytes = 200704;
		assert(!Plan::Span(*pools, 2, offset, size));
		pools->ys[2] = false;
		assert(!Plan::Span(*pools, 3, offset, size));
		pools->images[0].requestedBytes = Plan::FirstBytes + 4096;
		assert(!Plan::Span(*pools, 0, offset, size));
		pools->images[0].requestedBytes = 4097;
		assert(!Plan::Span(*pools, 0, offset, size));
		for (auto& image : pools->images)
			image.requestedBytes = Plan::SharedBytes;
		assert(!Plan::Span(*pools, 0, offset, size));
		assert(!Image::Plan(testBase, 12690, 295, placement, 4, true));
		assert(!Image::Plan(testBase, 12690, 2, placement, 3, true));
		puts("PASS six image orders and shared tile storage bounds");
	}
	for (unsigned page = 0; page < 16; ++page) {
		for (unsigned draws : {2u, 595u, 596u, 597u}) {
			const auto baseAddress = testBase + page * 4096;
			assert(Image::Plan(baseAddress, 24046, draws, placement));
			assert(placement.images.depthStencil[0].base % 65536 == 0
				&& placement.data.bytes >= placement.inputs && placement.data.bytes - placement.inputs < 65536
				&& placement.images.sampled[2].base + Plan::SecondBytes == baseAddress + placement.bytes);
		}
	}
	assert(!Image::Plan((1ull << 47) - 4096, 24046, 596, placement) && !placement.bytes);
	auto* image = backend->backingPages[pinned];
	uint64_t ticket = 0;
	FrameVM::ClientRange selection = {};
	assert(vm.ResolveClientBufferRangeForSnapshot(lease, 110, 64, sizeof(words), false, selection));
	memcpy(commands + 64, words, sizeof(words));
	assert(staging.Acquire(ticket));
	auto pack = [&](uint64_t address, size_t bytes) {
		return Image::Build(vm, lease, staging, ticket, selection, 0xeffeffffe100, address, image, bytes, *state, packed);
	};
	assert(!pack(testBase, capacity) && !packed.committed);
	assert(staging.Snapshot(ticket, lease, selection.requestedAddress, sizeof(words)));
	const uint64_t stale = ticket;
	for (unsigned i : {0u, 1u}) {
		assert(staging.Cancel(ticket) && staging.Acquire(ticket));
		FrameVM::ClientRange odd = {};
		assert(vm.ResolveClientBufferRangeForSnapshot(lease, 110, 64 + i, sizeof(words) - !i, false, odd));
		assert(staging.Snapshot(ticket, lease, odd.requestedAddress, odd.requestedBytes));
		assert(!Image::Build(vm, lease, staging, ticket, odd, 0xeffeffffe100, testBase,
			image, capacity, *state, packed) && !packed.committed);
	}
	assert(staging.Cancel(ticket) && staging.Acquire(ticket) && ticket != stale);
	assert(staging.Snapshot(ticket, lease, selection.requestedAddress, sizeof(words)));
	memset(commands + 64, 0, sizeof(words));
	{
		using A = IntelN100Gen12RenderStreamAnalyzer;
		auto workspace = std::make_unique<A::Workspace>();
		auto staged = std::make_unique<A::StagedDrawAnalysis>();
		auto analysis = std::make_unique<A::Analysis>();
		const IntelN100SubmissionArena::ChainEntry entry = {ticket, selection.requestedAddress,
			sizeof(words)};
		A::Report report = {};
		const auto result = RenderQueueAnalyzeDrawStream(staging, lease, entry, *workspace,
			*analysis, report, 0xeffeffffe100, *staged);
		assert(result == A::UnsupportedPacket && report.depthRebind && report.dwordOffset == 248
			&& report.packet == words[248] && report.packet == 0x78050006);
		printf("production draw analysis result %u DW%zu packet %#x\n",
			unsigned(result), size_t(report.dwordOffset), unsigned(report.packet));
		auto transfers = std::make_unique<A::Transfer[]>(A::kMaxTransfers);
		A::TransferRun run = {transfers.get(), A::kMaxTransfers, 0, {}};
		A::Report transfer = {};
		const auto parsed = staging.AnalyzeRenderStream(lease, &entry, 1, *workspace,
			*analysis, &transfer, A::RenderStageState::kBtpAlignment32Byte, 0xeffeffffe100,
			nullptr, false, false, 0, false, false, false, &run);
		assert(parsed == A::UnsupportedPacket && transfer.dwordOffset == 41 && !run.count);
		printf("production transfer analysis result %u DW%zu count %zu\n",
			unsigned(parsed), size_t(transfer.dwordOffset), size_t(run.count));
		assert(staging.StateFor(ticket) == IntelN100SubmissionArena::Staged);
	}

	assert(!Image::Build(vm, lease, staging, stale, selection, 0xeffeffffe100, testBase,
		image, capacity, *state, packed) && !packed.committed);
	assert(!Image::Build(vm, lease + 1, staging, ticket, selection, 0xeffeffffe100, testBase,
		image, capacity, *state, packed) && !packed.committed);
	for (unsigned field = 0; field < 4; ++field) {
		auto changed = selection;
		switch (field) {
			case 0: ++changed.handle; break;
			case 1: changed.offset += 4; break;
			case 2: changed.requestedAddress += 4; break;
			case 3: changed.requestedBytes -= 4; break;
		}
		assert(!Image::PlanSnapshot(vm, lease, staging, ticket, changed, 0xeffeffffe100,
			state->programs.work, Image::Data::Max, placement) && !placement.bytes);
		assert(!Image::Build(vm, lease, staging, ticket, changed, 0xeffeffffe100, testBase,
			image, capacity, *state, packed) && !packed.committed);
	}
	auto locate = [&](uint64_t key, size_t records) {
		return Image::PlanSnapshot(vm, lease, staging, key, selection, 0xeffeffffe100,
			state->programs.work, records, placement);
	};
	assert(!Image::PlanSnapshot(vm, lease + 1, staging, ticket, selection, 0xeffeffffe100,
		state->programs.work, Image::Data::Max, placement) && !placement.bytes);
	assert(!locate(stale, Image::Data::Max) && !placement.bytes);
	assert(!locate(ticket, 595) && !placement.bytes);
	assert(locate(ticket, Image::Data::Max));
	const uint64_t planned = placement.arena.base;
	const size_t imageBytes = placement.bytes;
	assert(planned && imageBytes <= capacity && placement.data.bytes - placement.inputs < 4096);
	assert(placement.images.depthStencil[0].base == planned + placement.arena.bytes + placement.data.bytes);
	layout = placement.images;
	printf("PASS staged placement base %#llx, %zu pages, first plane offset %#llx\n",
		(unsigned long long)planned, imageBytes / 4096,
		(unsigned long long)(layout.depthStencil[0].base - planned));
	// Simulate another owner allocation before Build. Replanning must
	// preserve the layout sizes and move below the occupied depth plane.
	assert(imageBytes + 4096 <= capacity);
	assert(vm.BindKernelOwnedForLease(lease, 120, image + imageBytes,
		layout.depthStencil[0].base, 4096, 3, false));
	assert(!pack(planned, imageBytes) && !packed.committed);
	assert(locate(ticket, Image::Data::Max) && placement.bytes == imageBytes
		&& placement.arena.base + imageBytes <= layout.depthStencil[0].base);
	assert(vm.UnbindKernelOwnedForLease(lease, 120, false));
	assert(locate(ticket, Image::Data::Max) && placement.arena.base == planned);
	assert(!pack(planned, imageBytes - 1) && !packed.committed);
	assert(!pack(nullBase, imageBytes) && !packed.committed);
	// Keep every indexed draw and move only the second sampler/table pair.
	// A later material switch must preserve both runs through assembly.
	{
		using History = Image::History;
		auto records = std::make_unique<History::Run::Record[]>(History::Run::MaxRecords);
		History::Result history;
		assert(History::Parse(words, 24046, 0xeffeffffe100, records.get(),
			History::Run::MaxRecords, history) && history.indexedCount == 596);
		const size_t from = records[1].drawWord - 8;
		assert(words[from] == 0x782f0000 && words[from + 2] == 0x782a0000);
		auto stage = [&](const uint32_t* input) {
			assert(staging.Cancel(ticket) && staging.Acquire(ticket));
			memcpy(commands + 64, input, sizeof(words));
			assert(staging.Snapshot(ticket, lease, selection.requestedAddress, sizeof(words)));
			memset(commands + 64, 0, sizeof(words));
		};
		for (size_t split : {1u, 2u, 3u, 291u, 575u, 595u}) {
			std::vector<uint32_t> batch(words, words + 24046);
			const size_t end = records[split].drawWord - 4;
			assert(batch[end] == 0x79000002);
			std::rotate(batch.begin() + from, batch.begin() + from + 4, batch.begin() + end);
			stage(batch.data());
			assert(pack(planned, imageBytes) && packed.committed == Image::Count);
			auto& tables = state->surface.data.images.capture.uniforms.tables;
			assert(tables.materialsUsed == 2 && tables.committed == 596);
			for (size_t i = 0; i < tables.committed; ++i)
				assert(tables.materialIndex[i] == (i < split ? 0 : 1));
		}
		auto& tables = state->surface.data.images.capture.uniforms.tables;
		auto* source = tables.direct.records;
		assert(Plan::CheckMaterialRuns(tables));
		// The last test switches on the final draw. Restore each mutation
		// before checking the next independent disagreement.
		const auto last = source[595];
		source[595] = source[594];
		assert(!Plan::CheckMaterialRuns(tables));
		source[595] = last;
		source[594].sampler ^= 64;
		assert(!Plan::CheckMaterialRuns(tables));
		source[594].sampler ^= 64;
		tables.materialIndex[594] = 1;
		assert(!Plan::CheckMaterialRuns(tables));
		tables.materialIndex[594] = 0;
		assert(Plan::CheckMaterialRuns(tables));
		auto proof = std::make_unique<Image::Inspection>();
		assert(Image::InspectAssembly(vm, lease, *state, *proof));
		const unsigned bindings = vm.BindingCount();
		assert(vm.BindPlannedOwnerImageForLease(lease, image, imageBytes, imageBytes,
			packed.segments, Image::Count, 3, planned) == FrameVM::OwnerImageBindSuccess);
		assert(Image::CheckBound(vm, lease, *state, packed, *proof));
		assert(proof->run.committed == 596 && proof->records[594].sampler == State::Samplers + 64
			&& proof->records[595].sampler == State::Samplers + 128);
		assert(vm.UnbindKernelOwnedImageForLease(lease, packed.segments, Image::Count, false));
		assert(vm.BindingCount() == bindings && backend->PinnedCount() == pinned);
		stage(words);
		puts("PASS six material switch positions and final-draw switch through modeled binding");
	}
	if (compiled) {
		assert(length == originalBinary.size()
			&& !memcmp(at(18, reference[0].offset, length), originalBinary.data(), length));
		assert(definedBinary == defined);
		memcpy(at(18, reference[0].offset, definedBinary.size()), definedBinary.data(), definedBinary.size());
		puts("PASS compiler pair matched captured original and defined control at VM input");
	} else if (definedVs)
		memcpy(at(18, reference[0].offset, defined.size()), defined.data(), defined.size());
	// Prepare directly from the staged ticket through owner storage.
	// The workspace must be disposable before the release callback.
	{
		using Prep = RenderQueueFramePreparation;
		auto work = std::make_unique<Prep::Workspace>();
		std::unique_ptr<RenderQueueTransferCompletion> record;
		IntelN100ClientVm::OwnerImageSegment parts[Image::Count] = {};
		RenderBufferSession session = {&vm};
		RenderQueueStorage storage = {{record}, nullptr, 0, 0, 0, parts, 0, false, false, -1, {}, &staging};
		auto prepare = [&](uint64_t key) {
			return Prep::PrepareWithWorkspace(session, storage, lease, key, selection, 0xeffeffffe100, *work);
		};
		auto release = [&]() { return RenderQueueReleaseDrawImageLocked(&session, &storage, lease, false); };
		store.bytes = imageBytes;
		storage.closing = true;
		assert(prepare(ticket) == Prep::InvalidStorage);
		storage.closing = false;
		assert(prepare(stale) == Prep::InvalidSnapshot && !store.creates);
		const size_t fixed = sizeof(Prep::Workspace) + sizeof(Image::Completion);
		const auto physical = RenderBufferPhysicalBytes();
		const auto perSession = IntelN100PinnedVmBudget::PerSessionLimit(physical);
		const auto total = IntelN100PinnedVmBudget::TotalLimit(physical);
		assert(fixed + imageBytes < perSession && perSession < total);
		auto budgeted = [&](uint64_t key) {
			return Prep::Prepare(session, storage, lease, key, selection, 0xeffeffffe100);
		};
		// Insufficient space for the workspace must stop before parsing.
		session.vmPinnedBytes = sRenderVmPinnedBytes = perSession - fixed + 1;
		assert(budgeted(stale) == Prep::BudgetExceeded);
		--session.vmPinnedBytes;
		--sRenderVmPinnedBytes;
		assert(budgeted(stale) == Prep::InvalidSnapshot);
		const size_t peak = imageBytes + 5 * 262144 + 2 * 65536;
		session.vmPinnedBytes = sRenderVmPinnedBytes = perSession - fixed - peak + 1;
		assert(budgeted(ticket) == Prep::BudgetExceeded);
		--session.vmPinnedBytes;
		sRenderVmPinnedBytes = total - fixed - peak + 1;
		assert(budgeted(ticket) == Prep::BudgetExceeded && !store.creates && !record
			&& !storage.drawBound && staging.StateFor(ticket) == IntelN100SubmissionArena::Staged);
		--sRenderVmPinnedBytes;
		store.failCreate = true;
		assert(budgeted(ticket) == Prep::AllocationFailed && !store.allocated && store.creates == 1);
		assert(session.vmPinnedBytes + fixed + peak == perSession
			&& sRenderVmPinnedBytes + fixed + peak == total);
		printf("PASS frame transient limits, workspace %zu completion %zu image %zu bytes\n",
			sizeof(Prep::Workspace), sizeof(Image::Completion), imageBytes);
		session.vmPinnedBytes = sRenderVmPinnedBytes = 0;
		store.failCreate = false;
		store.failDelete = true;
		assert(prepare(ticket) == Prep::ReleasePending && store.allocated && !storage.drawBound);
		assert(storage.frameCharge == imageBytes && !storage.drawBytes
			&& session.vmPinnedBytes == imageBytes && sRenderVmPinnedBytes == imageBytes);
		assert(prepare(ticket) == Prep::InvalidStorage && store.creates == 2);
		store.failDelete = false;
		assert(release() && !store.allocated && !record);
		assert(!storage.frameCharge && !session.vmPinnedBytes && !sRenderVmPinnedBytes);
		store.address = image;
		if (retainedRollback) {
			// Fail the next binding after the command and retain one command
			// page on rollback. Only teardown is allowed on this VM.
			backend->failPinAt = backend->pinCalls + placement.command / 4096 + 1;
			backend->failUnpinAt = backend->unpinCalls + 1;
			assert(prepare(ticket) == Prep::ReleasePending);
			assert(vm.CurrentState() == IntelN100ClientVm::Retained && !storage.ownerFaulted
				&& storage.drawBound && store.allocated && storage.drawSegmentCount == Image::Count
				&& parts[0].bound && vm.HasBinding(parts[0].handle) && !record
				&& !storage.drawImage.lifetimeToken && backend->PinnedCount() == pinned + 1);
			assert(prepare(ticket) == Prep::InvalidStorage && store.allocated);
			assert(!vm.CanRetryOwnerUnpins(lease + 1, parts, Image::Count));
			assert(vm.CanRetryOwnerUnpins(lease, parts, Image::Count));
			parts[0].gpuAddress += 4096;
			assert(!vm.CanRetryOwnerUnpins(lease, parts, Image::Count) && !release());
			parts[0].gpuAddress -= 4096;
			backend->failUnpinAt = backend->unpinCalls + 1;
			assert(!release() && parts[0].bound && store.allocated && backend->PinnedCount() == pinned + 1);
			work.reset();
			assert(session.vmPinnedBytes == imageBytes && sRenderVmPinnedBytes == imageBytes);
			if (deferredRollback) {
				assert(staging.Cancel(ticket) && staging.Uninitialize() && vm.ReleaseRoot(lease, true));
				assert(!vm.CanRetryOwnerUnpins(lease, parts, Image::Count));
				assert(RenderQueueReleaseDrawImageLocked(&session, &storage, 0, false));
			} else
				assert(release());
			assert(!storage.frameCharge && !session.vmPinnedBytes && !sRenderVmPinnedBytes);
			assert(!store.allocated && !storage.drawBound && !storage.drawSegmentCount
				&& backend->PinnedCount() == pinned && !record);
			assert(vm.CurrentState() == IntelN100ClientVm::Retained);
			uint64_t address;
			assert(!vm.FindOwnerRangeForLease(lease, 4096, 4096, 0, address));
			printf("PASS %s one unmapped pin released, VM remains closed\n", argv[1]);
			// Fixture teardown only. No submission or device publication.
			if (!deferredRollback)
				assert(staging.Cancel(ticket) && staging.Uninitialize() && vm.ReleaseRoot(lease, true));
			assert(vm.Unbind(slot.bindingHandle, false) && vm.Unbind(110, false));
			for (const auto& map : maps)
				assert(vm.Unbind(map.handle, false));
			assert(vm.Release() && !backend->PinnedCount()
				&& backend->tableAllocations == backend->tableFrees);
			return 0;
		}
		backend->failPinAt = backend->pinCalls + 3;
		assert(prepare(ticket) == Prep::BindFailed && !store.allocated && !record
			&& !storage.drawBound && !storage.drawSegmentCount && backend->PinnedCount() == pinned);
		backend->failPinAt = 0;
		store.changeOnPin = true;
		assert(prepare(ticket) == Prep::ShaderRejected && !store.changeOnPin && !record
			&& !store.allocated && !storage.drawBound && backend->PinnedCount() == pinned);
		store.changeOnPin = true;
		backend->failUnpinAt = backend->unpinCalls + 2;
		assert(prepare(ticket) == Prep::ReleasePending && !store.changeOnPin && !record
			&& store.allocated && storage.drawBound && !storage.drawImage.lifetimeToken);
		assert(prepare(ticket) == Prep::InvalidStorage && release() && !store.allocated
			&& backend->PinnedCount() == pinned);
		backend->failUnpinAt = 0;
		assert(prepare(ticket) == Prep::Prepared && record && record->OutputCount() == 4
			&& storage.drawBound && storage.drawSegmentCount == Image::Count
			&& storage.drawImage.resourceCount == 15 && storage.drawImage.lifetimeToken == lease
			&& storage.drawGpu == planned && storage.drawAddress == image);
		assert(prepare(ticket) == Prep::InvalidStorage && store.creates == 6);
		for (const auto& part : work->packed.segments)
			assert(!part.bound && !part.handle);
		work.reset();
		assert(vm.KernelOwnedImageMatches(image, planned, imageBytes, imageBytes, parts, Image::Count));
		assert(record->CancelBeforeSubmit() && release() && !record && !store.allocated);
		assert(store.deletes == 6 && backend->PinnedCount() == pinned
			&& staging.StateFor(ticket) == IntelN100SubmissionArena::Staged);
		puts("PASS staged owner preparation, allocation and bind failures, workspace disposal, cancellation");
	}
	memset(image, 0xa5, imageBytes);
	assert(pack(planned, imageBytes) && packed.bytes == imageBytes && packed.committed == 16);
	auto proof = std::make_unique<Image::Inspection>();
	auto inspectAssembly = [&](uint64_t token) {
		const bool ok = Image::InspectAssembly(vm, token, *state, *proof);
		for (const auto& v : proof->views)
			assert(!v.cpuAddress && !v.gpuAddress && !v.logicalBytes);
		if (!ok)
			assert(!proof->run.committed && !proof->link.indexedDraws);
		return ok;
	};
	assert(inspectAssembly(lease) && proof->run.committed == 596 && proof->run.writes.count == 12
		&& proof->link.indexedDraws == 596 && proof->run.setup.clears.first.clears.depth.flush == 278);
	assert(!Image::CheckBound(vm, lease, *state, packed, *proof));
	assert(!inspectAssembly(lease + 1));
	// Keep the packed image intact. The unbound check must parse the
	// assembly itself, including the rebind, setup sync and both barriers.
	for (unsigned word : {248, 256, 273, 279, 285, 939, 1154, 1162, 1179, 1185}) {
		assembled[word] ^= 1;
		assert(!inspectAssembly(lease));
		assembled[word] ^= 1;
	}
	assert(inspectAssembly(lease) && backend->PinnedCount() == pinned);
	puts("PASS CPU inspection before binding, ten broken depth transitions rejected, no pins added");
	// The production wrapper retains the staged ticket until final
	// accounting on success, or until a confirmed reset on failure.
	assert(staging.StateFor(ticket) == IntelN100SubmissionArena::Staged);
	puts("PASS frozen arena copy after client mutation, stale ticket, lease and selection rejections");
	puts("PASS derived contiguous image, 64 alignment/count cases, short buffer and VM collision rejected");
	assert(state->lease == lease && state->commandAddress == planned);
	const auto& captured = state->surface.data.images.capture;
	auto& backing = state->backing;
	assert(backing.depthStencil[0].Data()[0x40000] == 0xa1
		&& backing.depthStencil[1].Data()[0x4ffff] == 0xb2
		&& captured.fullscreenBytes.Data()[0] == 0xc3 && backing.color[1].Data()[0] == 55);
	for (const auto value : backing.scratch)
		assert(value == 0);
	using VM = FrameVM;
	auto& segments = packed.segments;
	const void* originals[16];
	size_t logical[16];
	size_t n = 0, cursor = 0;
	auto add = [&](uint64_t address, const void* data, size_t length, size_t span, bool writes) {
		assert(address == planned + cursor && n < 16 && length <= span && span <= imageBytes - cursor);
		originals[n] = data;
		logical[n] = length;
		const auto& part = segments[n++];
		assert(part.command == (cursor == 0) && part.gpuWrites == writes
			&& part.imageOffset == cursor && part.logicalBytes == length && part.mappingBytes == span);
		assert(!memcmp(image + cursor, data, length));
		for (size_t i = length; i < span; ++i)
			assert(!image[cursor + i]);
		cursor += span;
	};
	const auto& surface = state->surface;
	add(state->commandAddress, assembled, state->committed * 4, 0x18000, false);
	const uint64_t arenaState = planned + 0x18000;
	add(arenaState, state->nullPage, State::Page, State::Page, false);
	add(arenaState + State::Code, state->programs.heap, sizeof(state->programs.heap), 0x6000, false);
	add(arenaState + State::Scratch, backing.scratch, sizeof(uint64_t), State::Page, true);
	add(arenaState + State::Tables, surface.heap, surface.committed, 0x23000, false);
	add(planned + 0x43000, state->dynamic, State::Page, State::Page, false);
	add(planned + 0x44000, surface.data.bytes, surface.data.committed, placement.data.bytes, false);
	for (size_t i = 0; i < 2; ++i) {
		add(layout.depthStencil[i].base, backing.depthStencil[i].Data(), 0x40000, 0x40000, true);
		add(layout.depthStencil[i].base + 0x40000, backing.depthStencil[i].Data() + 0x40000,
			0x10000, 0x10000, false);
	}
	for (size_t i = 0; i < 2; ++i)
		add(layout.color[i].base, backing.color[i].Data(), 0x40000, 0x40000, true);
	add(layout.sampled[0].base, captured.fullscreenBytes.Data(), 0x40000, 0x40000, false);
	add(layout.sampled[1].base, captured.sampled, Plan::FirstBytes, Plan::FirstMapping, false);
	add(layout.sampled[2].base, captured.sampled + Plan::FirstBytes,
		Plan::SecondBytes, Plan::SecondBytes, false);
	assert(cursor == imageBytes && n == 16);
	auto bind = [&](uint64_t token, uint64_t base) {
		return vm.BindPlannedOwnerImageForLease(token, image, imageBytes, imageBytes,
			segments, n, 3, base);
	};
	auto matches = [&]() {
		return vm.KernelOwnedImageMatches(image, planned, imageBytes, imageBytes, segments, n);
	};
	assert(bind(lease + 1, planned) == VM::OwnerImageBindInvalid);
	assert(bind(lease, nullBase) == VM::OwnerImageBindInvalid);
	assert(bind(lease, base[3] - 4096) == VM::OwnerImageBindInvalid);
	assert(bind(lease, planned + 1) == VM::OwnerImageBindInvalid);
	const unsigned clientBindings = vm.BindingCount();
	const unsigned beforeRollback = backend->unpinCalls;
	backend->failPinAt = backend->pinCalls + imageBytes / 4096;
	assert(bind(lease, planned) == VM::OwnerImageBindFailedRolledBack);
	assert(backend->pinCalls == backend->failPinAt && backend->PinnedCount() == pinned);
	assert(backend->unpinCalls - beforeRollback == imageBytes / 4096 - 1);
	assert(vm.BindingCount() == clientBindings && vm.OwnerRangeAvailableForLease(lease,
		planned, imageBytes));
	for (const auto& part : segments)
		assert(!part.bound && !part.handle && !part.cpuAddress && !part.gpuAddress);
	backend->failPinAt = 0;
	assert(bind(lease, planned) == VM::OwnerImageBindSuccess && matches());
	assert(!pack(planned, imageBytes) && matches() && packed.committed == n
		&& state->commandAddress == planned && state->lease == lease);
	printf("PASS last-page pin failure, %zu pins rolled back and same-lease retry\n", imageBytes / 4096 - 1);
	assert(!vm.OwnerRangeAvailableForLease(lease, planned, imageBytes));
	assert(bind(lease, planned) == VM::OwnerImageBindInvalid && matches());
	for (auto& segment : segments) {
		segment.gpuWrites = !segment.gpuWrites;
		assert(!matches());
		segment.gpuWrites = !segment.gpuWrites;
	}
	assert(matches() && !memcmp(image, assembled, state->committed * 4));
	const auto bound = [&]() {
		if (!Image::ValidateBoundShaders(vm, lease, *state, packed, *proof)
			|| proof->run.committed != 596 || proof->run.writes.count != 12
			|| proof->link.indexedDraws != 596 || proof->link.vertexChannels != 15
			|| proof->link.missing != (definedVs ? 0 : 0xc00)
			|| proof->link.consumed != 0x300 || proof->link.vertexPushMask != 0xff
			|| proof->link.payload[4].vertexChannels != 1 || proof->link.payload[4].pushedDwords != 5
			|| proof->link.payload[5].vertexChannels != 2 || proof->link.payload[5].pushedDwords != 10
			|| proof->link.payload[8].vertexChannels != 4 || proof->link.payload[8].pushedDwords != 80
			|| proof->link.payload[9].vertexChannels != 8 || proof->link.payload[9].pushedDwords != 160
			|| !proof->link.u.UsesComponent(0) || !proof->link.v.UsesComponent(1))
			return false;
		if (!matches() || state->lease != lease || state->commandAddress != segments[0].gpuAddress
			|| vm.RootStateFor(lease) != VM::RootLeaseAcquired)
			return false;
		unsigned writable = 0;
		for (size_t i = 0; i < n; ++i) {
			const auto& part = segments[i];
			if (part.gpuWrites)
				writable |= 1u << i;
			const auto* data = static_cast<const uint8_t*>(part.cpuAddress);
			if (part.logicalBytes != logical[i] || memcmp(data, originals[i], logical[i]))
				return false;
			for (size_t j = logical[i]; j < part.mappingBytes; ++j) {
				if (data[j])
					return false;
			}
		}
		if (writable != 0x1a88)
			return false;
		auto copy = std::make_unique<uint32_t[]>(24046);
		memcpy(copy.get(), image, 96184);
		const auto* w = copy.get();
		State::SBA::State bases;
		size_t consumed;
		if (State::SBA::Decode(w + 13, 22, bases, consumed) != State::SBA::Success
			|| consumed != 22 || bases.dynamicState.address != segments[5].gpuAddress
			|| bases.instruction.address != segments[2].gpuAddress
			|| bases.surfaceState.address != segments[4].gpuAddress
			|| bases.bindlessSurface.address != segments[1].gpuAddress)
			return false;
		for (unsigned pos : {43,237,274,280,489,526,727,927,940,1143,1180,24023}) {
			if ((w[pos] | (uint64_t(w[pos + 1]) << 32)) != segments[3].gpuAddress)
				return false;
		}
		using Fetch = IntelN100Gen12FrameFetch;
		using Run = Fetch::History::Run;
		auto records = std::make_unique<Run::Record[]>(Run::MaxRecords);
		Fetch::Plan plan;
		if (!Fetch::Describe(w, 24046, segments[3].gpuAddress, records.get(), Run::MaxRecords,
				plan) || plan.history.indexedCount != 596)
			return false;
		for (unsigned i = 0; i < 2; ++i) {
			const auto& a = plan.history.passes[i].attachments;
			const auto& d = segments[7 + 2 * i];
			const auto& s = segments[8 + 2 * i];
			if (a.depth.base != d.gpuAddress || a.depth.bytes != d.logicalBytes
				|| a.stencil.base != s.gpuAddress || a.stencil.bytes != s.logicalBytes)
				return false;
		}
		// Recheck the driver prefix on the final bound bytes, restricting
		// its range callback to the logical bytes of the expected segments.
		using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
		auto work = std::make_unique<Analyzer::Workspace>();
		auto temporary = std::make_unique<Analyzer::StagedDrawAnalysis>();
		struct Lookup {
			const VM::OwnerImageSegment* segments;
			unsigned seen, deny;
			uint64_t denyAddress = 0;
		} lookup = {segments, 0, 0};
		auto resolve = [](void* context, uint64_t address, size_t bytes) {
			auto& maps = *static_cast<Lookup*>(context);
			for (unsigned i : {5, 3, 6, 7, 8, 9, 10}) {
				const auto& segment = maps.segments[i];
				if (IntelN100Gen12FrameView::Fits({address, bytes}, segment.gpuAddress,
						segment.logicalBytes)) {
					maps.seen |= 1u << i;
					return i != maps.deny && address != maps.denyAddress;
				}
			}
			return false;
		};
		Analyzer::DepthClearPrefix prefix;
		Analyzer::Report report;
		const Analyzer::BatchView batch = {segments[0].gpuAddress, w, segments[0].logicalBytes};
		if (Analyzer::InspectDepthClearPrefix(batch, resolve, &lookup, *work, *temporary,
				&report, Analyzer::RenderStageState::kBtpAlignment32Byte, segments[3].gpuAddress,
				prefix) != Analyzer::Success) {
			fprintf(stderr, "prefix result %d at %zu address %llx\n", report.result,
				report.dwordOffset, (unsigned long long)report.gpuAddress);
			return false;
		}
		const auto& first = plan.history.passes[0];
		if (lookup.seen != 0x1e8 || prefix.setup != first.depthSetup
			|| prefix.primitive != first.depthClear || prefix.flush != first.attachments.clearFlush
			|| prefix.next != first.rebind + first.attachments.dwords
			|| prefix.transition.pair.depth.base != segments[7].gpuAddress
			|| prefix.transition.pair.depth.bytes != segments[7].logicalBytes
			|| prefix.transition.pair.stencil.base != segments[8].gpuAddress
			|| prefix.transition.pair.stencil.bytes != segments[8].logicalBytes)
			return false;
		Analyzer::ClearPairPrefix pair;
		lookup.seen = 0;
		if (Analyzer::InspectClearPair(batch, resolve, &lookup, *work, *temporary, &report,
				Analyzer::RenderStageState::kBtpAlignment32Byte, segments[3].gpuAddress,
				pair) != Analyzer::Success || lookup.seen != 0x1e8
			|| pair.color != first.colorClear || pair.restore != plan.history.nullRestore
			|| pair.next != pair.restore + 36 || pair.writes.count != 6
			|| pair.writes.address != segments[3].gpuAddress)
			return false;
		const size_t expectedWrites[] = {43, 237, 274, 280, 489, 526};
		for (size_t j = 0; j < 6; ++j) {
			const auto& loc = pair.writes.destinations[j];
			if (!loc.valid || loc.segmentIndex || loc.dwordOffset != expectedWrites[j])
				return false;
		}
		Analyzer::FirstPassPrefix pass;
		lookup.seen = 0;
		if (Analyzer::InspectFirstPass(batch, resolve, &lookup, *work, *temporary, &report,
				Analyzer::RenderStageState::kBtpAlignment32Byte, segments[3].gpuAddress,
				pass) != Analyzer::Success) {
			fprintf(stderr, "first pass result %d at %zu packet %x\n", report.result,
				report.dwordOffset, report.packet);
			return false;
		}
		if (lookup.seen != 0x1e8 || pass.primitive != plan.history.nonIndexed
			|| pass.flush != 725 || pass.next != 737 || pass.writes.count != 7
			|| pass.writes.destinations[6].dwordOffset != 727 || pass.pixelInputs != 620
			|| pass.vertexKernel != 0x4e40 || pass.pixelKernel != 0x5040
			|| pass.table != 64 || pass.sampler != State::Samplers
			|| pass.constants != segments[5].gpuAddress + State::FullscreenPush
			|| memcmp(static_cast<const uint8_t*>(segments[5].cpuAddress) + State::FullscreenPush,
				surface.data.images.capture.uniforms.tables.direct.fullscreen.data, 64))
			return false;
		// The old pointer now falls inside the dynamic heap. Only an
		// exact binding check distinguishes it from the intended range.
		auto pushMatches = [&]() {
			return State::CheckPushPackets(w, 24046, bases, plan.history.nonIndexed,
				records.get(), plan.history.indexedCount);
		};
		if (!pushMatches())
			return false;
		const uint64_t oldPush = segments[6].gpuAddress + Data::Fullscreen;
		const auto savedPush = pass.constants;
		memcpy(copy.get() + 703, &oldPush, 8);
		if (pushMatches())
			return false;
		memcpy(copy.get() + 703, &savedPush, 8);
		--bases.dynamicStateSizeUnits;
		if (pushMatches())
			return false;
		++bases.dynamicStateSizeUnits;
		if (!pushMatches())
			return false;
		Analyzer::SecondClearPrefix both;
		auto inspectBoth = [&](unsigned deny) {
			lookup = {segments, 0, deny};
			return Analyzer::InspectSecondClears(batch, resolve, &lookup, *work, *temporary,
				&report, Analyzer::RenderStageState::kBtpAlignment32Byte, segments[3].gpuAddress, both);
		};
		const auto& second = plan.history.passes[1];
		const auto& b = both.second;
		if (inspectBoth(0) != Analyzer::Success || lookup.seen != 0x7e8
			|| both.first.next != 737 || b.depth.setup != second.depthSetup
			|| b.depth.primitive != second.depthClear || b.depth.flush != second.attachments.clearFlush
			|| b.color != second.colorClear || b.restore != second.rebind
			|| b.next != second.rebind + second.attachments.dwords || b.writes.count != 11
			|| both.attachments.depth.base != segments[9].gpuAddress
			|| both.attachments.depth.bytes != segments[9].logicalBytes
			|| both.attachments.stencil.base != segments[10].gpuAddress
			|| both.attachments.stencil.bytes != segments[10].logicalBytes)
			return false;
		for (unsigned denied : {5, 3, 6, 7, 8, 9, 10}) {
			if (inspectBoth(denied) == Analyzer::Success || !(lookup.seen & (1u << denied))
				|| both.first.next || b.next || temporary->count)
				return false;
		}
		for (unsigned denied : {5, 3, 6, 7, 8}) {
			lookup = {segments, 0, denied};
			const auto status = Analyzer::InspectDepthClearPrefix(batch, resolve, &lookup,
				*work, *temporary, &report, Analyzer::RenderStageState::kBtpAlignment32Byte,
				segments[3].gpuAddress, prefix);
			if (status == Analyzer::Success || !(lookup.seen & (1u << denied))
				|| prefix.next || prefix.transition.dwords || temporary->count)
				return false;
		}
		const auto& input = segments[6];
		using View = IntelN100Gen12FrameView;
		auto fits = [&](uint64_t addr, size_t bytes) {
			return View::Fits({addr, bytes}, input.gpuAddress, input.logicalBytes);
		};
		Analyzer::IndexedSetup setup;
		auto inspectSetup = [&]() {
			lookup = {segments, 0, 0};
			return Analyzer::InspectIndexedSetup(batch, resolve, &lookup, *work, *temporary,
				&report, Analyzer::RenderStageState::kBtpAlignment32Byte, segments[3].gpuAddress, setup);
		};
		const auto& slot = plan.stages[5].slots[0];
		if (inspectSetup() != Analyzer::Success || setup.next != plan.history.indexedBegin
			|| setup.vertex.gpuAddress != slot.binding.gpuAddress
			|| setup.vertex.pointerLocation.dwordOffset != slot.addressWord
			|| setup.index.buffer.gpuAddress != plan.required.gpuAddress
			|| setup.index.addressLocation.dwordOffset != plan.indexAddressWord
			|| lookup.seen != 0x7e8)
			return false;
		const auto savedIndex = setup.index.buffer.gpuAddress;
		if (plan.required.byteSize != 24 || !fits(savedIndex, 24))
			return false;
		const auto outside = input.gpuAddress + input.logicalBytes;
		memcpy(copy.get() + plan.indexAddressWord, &outside, 8);
		if (inspectSetup() != Analyzer::OwnerRejected || setup.next)
			return false;
		memcpy(copy.get() + plan.indexAddressWord, &savedIndex, 8);
		using Stream = IntelN100Gen12IndexedStream;
		Stream::Output full;
		struct Snapshot {
			uint64_t address;
			uint8_t bytes[24];
			size_t length, calls;
		} snap = {savedIndex, {}, 24, 0};
		memcpy(snap.bytes, static_cast<const uint8_t*>(input.cpuAddress)
			+ (savedIndex - input.gpuAddress), 24);
		auto read = [](void* ctx, uint64_t addr, size_t bytes, const uint8_t*& copy, size_t& length) {
			auto& s = *static_cast<Snapshot*>(ctx);
			++s.calls;
			copy = s.bytes;
			length = s.length;
			return addr == s.address && bytes == sizeof(s.bytes);
		};
		Stream::Expected expected = {state->programs.work, captured.uniforms.tables.committed};
		auto parsed = std::make_unique<Run::Record[]>(Run::MaxRecords);
		auto inspectStream = [&](size_t capacity) {
			snap.calls = 0;
			const auto status = Stream::Inspect(batch, resolve, &lookup, *work, *temporary,
				segments[3].gpuAddress, read, &snap, expected, parsed.get(), capacity, full);
			assert(!temporary->count && snap.calls <= 1);
			if (status != Analyzer::Success)
				assert(!full.committed && !full.setup.next && !full.writes.count && !full.vertices.byteSize);
			return status;
		};
		if (inspectStream(596) != Analyzer::Success || snap.calls != 1 || full.committed != 596
			|| full.writes.count != 12 || full.writes.destinations[11].dwordOffset != 24023
			|| !fits(full.vertices.gpuAddress, full.vertices.byteSize))
			return false;
		const auto last = parsed[595];
		const auto firstDraw = parsed[0];
		for (size_t j = 0; j < 2; ++j)
			std::swap(copy[firstDraw.psAddressWord + j], copy[last.psAddressWord + j]);
		if (inspectStream(596) != Analyzer::SnapshotMismatch || snap.calls)
			return false;
		for (size_t j = 0; j < 2; ++j)
			std::swap(copy[firstDraw.psAddressWord + j], copy[last.psAddressWord + j]);
		--expected.count;
		if (inspectStream(596) != Analyzer::SnapshotMismatch || snap.calls)
			return false;
		++expected.count;
		expected.records = parsed.get() + 1;
		if (inspectStream(596) != Analyzer::InvalidArgument || snap.calls)
			return false;
		expected.records = state->programs.work;
		for (auto address : {last.vs, last.ps}) {
			lookup.denyAddress = address;
			if (inspectStream(596) != Analyzer::OwnerRejected || snap.calls != 1)
				return false;
		}
		lookup.denyAddress = 0;
		const auto heapEnd = bases.dynamicState.address + uint64_t(bases.dynamicStateSizeUnits) * 4096;
		memcpy(copy.get() + last.psAddressWord, &heapEnd, 8);
		if (inspectStream(596) != Analyzer::SnapshotMismatch || snap.calls)
			return false;
		memcpy(copy.get() + last.psAddressWord, &last.ps, 8);
		const uint32_t sparse[6] = {1, 3, 1, 1, 3, 3};
		memcpy(snap.bytes, sparse, sizeof(sparse));
		if (inspectStream(596) != Analyzer::Success || full.vertices.byteSize != 48
			|| full.vertices.gpuAddress != slot.binding.gpuAddress + 16)
			return false;
		lookup.denyAddress = full.vertices.gpuAddress;
		if (inspectStream(596) != Analyzer::OwnerRejected || snap.calls != 1)
			return false;
		lookup.denyAddress = 0;
		memcpy(snap.bytes, static_cast<const uint8_t*>(input.cpuAddress)
			+ (savedIndex - input.gpuAddress), 24);
		if (inspectStream(595) == Analyzer::Success || snap.calls)
			return false;
		snap.length = 23;
		if (inspectStream(596) != Analyzer::IndexSnapshotUnavailable)
			return false;
		snap.length = 24;
		const auto original = snap.bytes[0];
		snap.bytes[0] = 4;
		if (inspectStream(596) != Analyzer::InvalidGeometry)
			return false;
		snap.bytes[0] = original;
		for (size_t pos = 24021; pos < 24046; ++pos) {
			copy[pos] ^= 1;
			if (inspectStream(596) == Analyzer::Success || snap.calls)
				return false;
			copy[pos] ^= 1;
		}
		if (inspectStream(596) != Analyzer::Success)
			return false;
		for (const auto& stage : plan.stages) {
			for (size_t i = 0; i < stage.activeSlots; ++i) {
				const auto& b = stage.slots[i].binding;
				if (!fits(b.gpuAddress, b.byteSize))
					return false;
			}
		}
		const auto* heap = static_cast<const uint8_t*>(segments[4].cpuAddress);
		auto view = [&](uint32_t table, unsigned slot, View::Role role, unsigned segment,
			size_t offset = 0) {
			if (table >= 65536 || table % 32 || slot >= 3)
				return false;
			uint32_t entry;
			memcpy(&entry, heap + table + slot * 4, 4);
			View::Range r;
			if (entry < 65536 || entry % 64 || entry > segments[4].logicalBytes - 64
				|| !View::Decode(heap + entry, 64, role, r, segment == 13))
				return false;
			const auto& p = segments[segment];
			return role == View::Null || (View::Fits(r, p.gpuAddress, p.logicalBytes)
				&& r.address == p.gpuAddress + offset && (segment == 6 || r.bytes == p.logicalBytes));
		};
		auto passTables = [&]() {
			const size_t sites[] = {210, 462, 710, 900, 1116};
			for (auto a : sites) {
				if (w[a - 1] != 0x782a0000)
					return false;
				for (auto b : sites) {
					if (a != b && w[a] == w[b])
						return false;
				}
			}
			return view(w[210], 0, View::Null, 1) && view(w[462], 0, View::Color, 11)
				&& view(w[710], 0, View::Color, 11) && view(w[710], 1, View::Indirect, 6, 704)
				&& view(w[710], 2, View::Sampled, 13) && view(w[900], 0, View::Null, 1)
				&& view(w[1116], 0, View::Color, 12);
		};
		if (!passTables())
			return false;
		for (auto site : {900, 1116}) {
			const auto saved = w[site];
			copy[site] = w[site == 900 ? 210 : 462];
			if (passTables())
				return false;
			copy[site] = saved;
		}
		std::swap(copy[900], copy[1116]);
		if (passTables())
			return false;
		std::swap(copy[900], copy[1116]);
		if (!passTables())
			return false;
		const auto* code = static_cast<const uint8_t*>(segments[2].cpuAddress);
		const auto* dynamicState = static_cast<const uint8_t*>(segments[5].cpuAddress);
		Interpolation::Report linked;
		if (!Interpolation::InspectLinked(w, 24046, segments[3].gpuAddress, records.get(),
				Run::MaxRecords, code + reference[0].offset, definedVs ? defined.size() : length,
				code + reference[1].offset, reference[1].length, linked)
			|| linked.indexedDraws != 596 || (linked.missing & 0xff) || linked.missingConsumed
			|| linked.sample.binding != 2 || linked.sample.sampler != 0
			|| linked.color.source != 124 || linked.color.binding != 0
			|| linked.vertexPushMask != 0xff || linked.pixelPushMask != 2
			|| linked.alphaReferenceBits != 0x3f2a7efa)
			return false;
		for (size_t i = 0; i < 596; ++i) {
			const auto& r = records[i];
			const unsigned m = i ? 1 : 0;
			const size_t sampler = r.sampler + linked.sample.sampler * 16;
			State::Sampler::SamplerState controls;
			if (sampler != State::Samplers + (m + 1) * 64
				|| sampler + 16 > segments[5].logicalBytes
				|| !State::Sampler::Decode(dynamicState + sampler, 16, segments[5].logicalBytes, controls)
				|| controls.unnormalizedCoordinates || controls.borderColorOffset != State::Border
				|| !fits(r.vs, 32) || !fits(r.ps, 32)
				|| r.vs != input.gpuAddress + 1024 + 256 * i
				|| r.ps != input.gpuAddress + 1024 + 153344 + 32 * i
				|| !view(r.vsTable, 0, View::Indirect, 6, 768)
				|| !view(r.vsTable, 1, View::Uniform, 6, 1024 + 256 * i)
				|| !view(r.psTable, linked.color.binding, View::Color, 12)
				|| !view(r.psTable, 1, View::Indirect, 6, 832 + m * 64)
				|| !view(r.psTable, linked.sample.binding, View::Sampled, 14 + m))
				return false;
		}
		return true;
	};
	assert(bound());
	// Recompute the digest after editing both copies. Require the
	// structural decoder to succeed first, isolating the linked checks.
	{
		auto rejects = [&]() {
			assert(Image::CheckBound(vm, lease, *state, packed, *proof));
			assert(!Image::ValidateBoundShaders(vm, lease, *state, packed, *proof));
			assert(!proof->link.indexedDraws && !proof->run.committed);
			for (const auto& view : proof->views)
				assert(!view.cpuAddress);
		};
		auto change = [&](unsigned stage, size_t off, unsigned mask, bool valid = false) {
			auto& u = state->programs.uploads[stage];
			assert(off < u.length);
			const auto saved = u;
			auto* mapped = static_cast<uint8_t*>(segments[2].cpuAddress) + u.offset;
			auto* source = state->programs.heap + u.offset;
			source[off] ^= mask;
			mapped[off] ^= mask;
			std::vector<uint8_t> original(source, source + u.length);
			if (stage == 2) {
				const uint64_t address = state->programs.original[stage].requestedAddress
					+ Programs::CodeBytes + 16;
				const uint32_t hi = address >> 32, lo = address;
				memcpy(original.data() + 28, &hi, 4);
				memcpy(original.data() + 44, &lo, 4);
			}
			assert(IntelN100ShaderDigest::Sha256(original.data(), u.length, u.digest));
			if (valid)
				assert(Image::ValidateBoundShaders(vm, lease, *state, packed, *proof));
			else
				rejects();
			source[off] ^= mask;
			mapped[off] ^= mask;
			u = saved;
		};
		change(0, 0x3f, 3); // U takes V's vertex channel
		change(0, 0x5c, 1); // nonzero VUE header
		change(0, 0xac, 1); // clip W differs from one
		change(0, 0x2f, 1); // wrong clip multiplier
		change(1, 0x18, 0x40); // U origin uses its derivative
		change(2, 0xac, 1); // valid SHR, wrong sign bit for modulo
		change(3, 0x35c, 0xe0); // pixel X uses height, not width
		change(4, 8, 128); // red uses green's flat coefficient
		change(1, 124, 1, true); // alpha reference is a shader parameter
		auto* mapped = static_cast<uint8_t*>(segments[4].cpuAddress);
		auto* heap = state->surface.heap;
		for (unsigned i = 0; i < 2; ++i) {
			const auto slot = state->programs.clearTable[i];
			const auto other = state->programs.clearTable[1 - i];
			uint8_t saved[4];
			memcpy(saved, heap + slot, 4);
			memcpy(heap + slot, heap + other, 4);
			memcpy(mapped + slot, heap + other, 4);
			rejects();
			memcpy(heap + slot, saved, 4);
			memcpy(mapped + slot, saved, 4);
		}
		assert(bound());
		puts("PASS five linked shader rejections with fresh digests and both swapped clear targets");
	}
	// The retained metadata must agree with commands and all five
	// bounded programs, even when the packed bytes are unchanged.
	auto rejectsLink = [&]() {
		assert(matches() && !Image::CheckBound(vm, lease, *state, packed, *proof));
		assert(!proof->run.committed && !proof->link.indexedDraws && !proof->link.vertexChannels);
	};
	// The clears use no barycentric or push data and start at r2.
	// Substitute each corresponding fullscreen field in both copies.
	{
		auto* commands = static_cast<uint32_t*>(segments[0].cpuAddress);
		auto rejectField = [&](unsigned dw, unsigned source) {
			const auto saved = assembled[dw];
			assert(commands[dw] == saved && assembled[source] != saved);
			commands[dw] = assembled[dw] = assembled[source];
			assert(!inspectAssembly(lease));
			rejectsLink();
			commands[dw] = assembled[dw] = saved;
			assert(inspectAssembly(lease) && bound());
		};
		for (unsigned ps : {429u, 1083u}) {
			rejectField(ps - 1, 689); // WM
			rejectField(ps + 6, 614); // push enable
			rejectField(ps + 7, 615); // first register
		}
	}
	puts("PASS both clear dispatches reject fullscreen controls in CPU and bound inspections");
	// Both indexed samplers are valid alone. Swapping them changes the
	// background and glyph filtering even with matching image copies.
	{
		auto* dynamicCopy = static_cast<uint8_t*>(segments[5].cpuAddress);
		auto* commands = static_cast<uint32_t*>(segments[0].cpuAddress);
		auto& capture = inputs.images.capture;
		auto& tables = capture.uniforms.tables;
		auto rejectsSampler = [&]() {
			assert(!inspectAssembly(lease));
			rejectsLink();
		};
		auto swapFilters = [&]() {
			for (auto* bytes : {state->dynamic + 0, dynamicCopy}) {
				for (unsigned i = 0; i < 16; ++i)
					std::swap(bytes[State::Samplers + 64 + i], bytes[State::Samplers + 128 + i]);
			}
		};
		swapFilters();
		rejectsSampler();
		swapFilters();
		assert(inspectAssembly(lease) && bound());
		for (unsigned offset : {1386u, 1428u}) {
			const auto saved = assembled[offset];
			assert(saved == State::Samplers + (offset == 1386 ? 64 : 128));
			commands[offset] = assembled[offset] = assembled[offset == 1386 ? 1428 : 1386];
			rejectsSampler();
			commands[offset] = assembled[offset] = saved;
		}
		auto changeBoth = [&](size_t offset, uint8_t mask) {
			dynamicCopy[offset] ^= mask;
			state->dynamic[offset] ^= mask;
			rejectsSampler();
			dynamicCopy[offset] ^= mask;
			state->dynamic[offset] ^= mask;
		};
		changeBoth(State::Border + 15, 1);
		for (unsigned i = 0; i < 3; ++i) {
			changeBoth(State::Samplers + 64 * i + 8, 64);
			auto& source = i ? tables.materials[i - 1].sampler : capture.records[4];
			auto& border = i ? tables.materials[i - 1].border : capture.border;
			for (auto* byte : {&source.data[0], &source.data[8], &border.data[15]}) {
				*byte ^= 64;
				rejectsSampler();
				*byte ^= 64;
			}
		}
		// A uniform offset change within one run preserves its boundary.
		// The source addresses must still match the retained descriptors.
		for (auto field : {&Image::History::Run::Record::sampler,
				&Image::History::Run::Record::psTable}) {
			for (size_t i = 1; i < tables.committed; ++i)
				tables.direct.records[i].*field ^= 64;
			rejectsSampler();
			for (size_t i = 1; i < tables.committed; ++i)
				tables.direct.records[i].*field ^= 64;
		}
		tables.materialIndex[595] ^= 1;
		rejectsSampler();
		tables.materialIndex[595] ^= 1;
		assert(inspectAssembly(lease) && bound());
	}
	puts("PASS sampler swap, draw redirection, border and source changes rejected in both inspections");
	// Preserve the end offset while moving the rebind boundary. Both
	// inspections must check the retained start and length independently.
	for (auto& pass : inputs.images.capture.uniforms.tables.direct.plan.history.passes) {
		++pass.rebind;
		--pass.attachments.dwords;
		assert(!inspectAssembly(lease));
		rejectsLink();
		--pass.rebind;
		++pass.attachments.dwords;
		assert(inspectAssembly(lease) && bound());
	}
	puts("PASS both compensated rebind changes rejected in CPU and bound inspections");
	auto& fullEntry = inputs.images.capture.uniforms.tables.direct.plan.history.fullscreenEntryBytes;
	assert(fullEntry == 64);
	for (unsigned changed : {0, 31, 128}) {
		fullEntry = changed;
		rejectsLink();
	}
	fullEntry = 64;
	assert(bound());
	puts("PASS fullscreen 48-byte literal, 32-byte URB write, 64-byte entry and bound allocation mismatch");
	for (unsigned stage = 0; stage < Programs::Count; ++stage) {
		auto& u = state->programs.uploads[stage];
		const auto keep = u;
		for (uint32_t size : {0u, keep.length - 16, keep.length + 16, UINT32_MAX}) {
			u.length = size;
			rejectsLink();
		}
		u = keep;
		u.offset += 64;
		rejectsLink();
		u = keep;
	}
	// A bounded literal read can still return the wrong position. Flip
	// each component sign in both copies without changing the pointer.
	{
		const auto& vertex = state->programs.uploads[2];
		const size_t offset = vertex.offset + Programs::CodeBytes + 16;
		auto* mapped = static_cast<uint8_t*>(segments[2].cpuAddress);
		for (size_t i = offset + 3; i < offset + Programs::PositionBytes; i += 4) {
			state->programs.heap[i] ^= 128;
			mapped[i] ^= 128;
			assert(!inspectAssembly(lease));
			rejectsLink();
			state->programs.heap[i] ^= 128;
			mapped[i] ^= 128;
		}
		for (auto& u : state->programs.uploads) {
			u.digest[31] ^= 1;
			assert(!inspectAssembly(lease));
			rejectsLink();
			u.digest[31] ^= 1;
		}
		assert(inspectAssembly(lease) && bound());
	}
	puts("PASS twelve changed clip components and five stale shader digests rejected in both views");
	// Check effects independently so a stale digest cannot mask a
	// regression in instruction, padding or relocated pointer checks.
	auto passPrograms = [&]() {
		return State::CheckPassPrograms(static_cast<const uint8_t*>(segments[2].cpuAddress),
			segments[2].logicalBytes, segments[2].gpuAddress, layout, *state);
	};
	assert(passPrograms());
	auto rejectBoth = [&](unsigned stage, size_t offset, uint8_t mask) {
		const auto& u = state->programs.uploads[stage];
		assert(offset < u.length);
		auto& retainedByte = state->programs.heap[u.offset + offset];
		auto& boundByte = static_cast<uint8_t*>(segments[2].cpuAddress)[u.offset + offset];
		assert(&retainedByte != &boundByte && retainedByte == boundByte);
		retainedByte ^= mask;
		boundByte ^= mask;
		assert(!passPrograms());
		rejectsLink();
		retainedByte ^= mask;
		boundByte ^= mask;
	};
	rejectBoth(2, 44, 16); // position literal
	rejectBoth(2, Programs::CodeBytes, 1); // alignment padding
	rejectBoth(3, 0x101, 1); // math wait
	rejectBoth(4, 0x44, 4); // terminal write EOT
	// A non-split SIMD8 render write can occur before EOT. Counting
	// its effects alone cannot establish a complete pixel program.
	{
		const auto& clear = state->programs.uploads[4];
		assert(clear.length == 80);
		auto* original = state->programs.heap + clear.offset;
		auto* copy = static_cast<uint8_t*>(segments[2].cpuAddress) + clear.offset;
		uint8_t saved[16];
		memcpy(saved, original + 64, 16);
		const uint8_t write[] = {0x32,1,3,0, 0,0,0,0, 0x24,124,0,0x58, 0,0,0xc4,0};
		memcpy(original + 64, write, 16);
		memcpy(copy + 64, write, 16);
		EffectPolicy::Analysis partial = {};
		assert(EffectPolicy::Analyze(original, clear.length, partial) == EffectPolicy::Success
			&& partial.renderTargetWriteCount == 1 && partial.renderTargetBindingMask == 1);
		assert(!passPrograms());
		rejectsLink();
		memcpy(original + 64, saved, 16);
		memcpy(copy + 64, saved, 16);
		puts("PASS unterminated non-split clear rejected despite one recognized color write");
	}
	for (unsigned stage = 1; stage < Programs::Count; ++stage) {
		auto& u = state->programs.uploads[stage];
		const auto saved = u.offset;
		u.offset = state->programs.uploads[0].offset;
		rejectsLink();
		u.offset = saved;
	}
	for (auto& count : state->programs.draws) {
		++count;
		rejectsLink();
		--count;
	}
	for (auto* pointer : {&state->programs.fullscreenSampler, &state->programs.fullscreenTable}) {
		*pointer ^= 32;
		rejectsLink();
		*pointer ^= 32;
	}
	assert(bound());
	puts("PASS five bound program spans, dispatch counts and fullscreen pointers rechecked");
	auto& directCopy = state->surface.data.images.capture.uniforms.tables.direct;
	const auto* geometry = static_cast<const uint8_t*>(segments[6].cpuAddress);
	assert(!memcmp(geometry + Image::Data::Index - sizeof(vertices), vertices, sizeof(vertices))
		&& !memcmp(geometry + Image::Data::Index, indices, sizeof(indices)));
	// Overwrite the modeled client geometry after staging. This must
	// leave the owner copy, its input checks and fetch window intact.
	memset(at(29, 0, sizeof(vertices)), 0, sizeof(vertices));
	memset(at(29, 128, sizeof(indices)), 0xff, sizeof(indices));
	assert(bound() && proof->run.vertices.byteSize == sizeof(vertices));
	memcpy(at(29, 0, sizeof(vertices)), vertices, sizeof(vertices));
	memcpy(at(29, 128, sizeof(indices)), indices, sizeof(indices));
	puts("PASS modeled source rectangle and six indices preserved after client overwrite");
	for (auto* data : {directCopy.fullscreen.data, directCopy.vertices[8].data, directCopy.index.data,
			directCopy.constants[0].data, directCopy.constants[1191].data}) {
		data[0] ^= 1;
		rejectsLink();
		data[0] ^= 1;
	}
	printf("PASS bound indexed stage link, %u VS bytes, program spans and independent input copies\n",
		state->programs.uploads[0].length);
	assert(bound());
	for (const auto& part : segments) {
		auto* bytes = static_cast<uint8_t*>(part.cpuAddress);
		bytes[part.logicalBytes - 1] ^= 1;
		assert(matches() && !Image::CheckBound(vm, lease, *state, packed, *proof)
			&& !proof->run.committed && !proof->run.writes.count);
		bytes[part.logicalBytes - 1] ^= 1;
		if (part.mappingBytes > part.logicalBytes) {
			bytes[part.logicalBytes] = 1;
			assert(!Image::CheckBound(vm, lease, *state, packed, *proof)
				&& !proof->run.committed && !proof->run.writes.count);
			bytes[part.logicalBytes] = 0;
		}
	}
	assert(bound());
	puts("PASS bound owner bytes, padding and stream verified before retention of frame outputs");
	puts("PASS bounded indexed run, 596 draws, one modeled index snapshot, 12 stores and terminal barriers");
	puts("PASS bound indexed setup through DW1360 and index address beyond logical bytes rejected");
	puts("PASS bound second clears through DW1189, both D32/S8 pairs and seven range denials");
	puts("PASS bound first pass through DW736, stale fullscreen constant pointer rejected by exact binding check");
	puts("PASS driver depth prefix matched bound dynamic, scratch, input, depth and stencil segments");
	puts("PASS indexed implicit SAMPLE, 596 bound views, two normalized samplers");
	puts("PASS packed SBA, 12 scratch writes, planes, 2987 table lookups, permissions and padding");
	puts("PASS exact owner image in modeled VM, 16 segments, permissions and collision checks");
	const auto& planes = captured.uniforms.tables.direct.attachments;
	const VM::ClientRange* dest[] = {&planes[0], &captured.firstTarget, &planes[2], &captured.target};
	VM::CompletionOutput outputs[4];
	for (size_t i = 0; i < 4; ++i) {
		const auto& r = *dest[i];
		assert(r.requestedBytes == 262144);
		auto& part = segments[i % 2 ? 11 + i / 2 : 7 + i];
		assert(part.gpuWrites && part.logicalBytes == r.requestedBytes);
		auto* output = static_cast<uint8_t*>(part.cpuAddress);
		outputs[i] = {r.handle, r.requestedAddress, output, r.requestedBytes};
	}
	assert(planes[0].handle == 22 && planes[0].offset == 0);
	assert(planes[2].handle == 22 && planes[2].offset == 0x50000);
	auto write = [&]() { return vm.WriteClientOutputsForCompletion(state->lease, outputs, 4); };
	assert(!write() && bound());
	using Tx = NativeGpu::RcsOwnerTransaction;
	TestRcs::Model model{};
	model.Initialize(vm, lease, ambiguous ? TestRcs::AmbiguousPublish : tlbFault ? TestRcs::TlbNeverCompletes
		: badCookie ? TestRcs::WrongCookie : busy ? TestRcs::EngineNotIdle : TestRcs::NoFailure);
	using Completion = Image::Completion;
	auto trial = std::make_unique<Completion>();
	std::unique_ptr<Completion> retained;
	using Context = RenderQueueTransactionContext;
	Context::Session session = {&vm};
	Context::Storage storage = {{retained}, nullptr, 0, 0, 0, segments, 0, false, false, -1, {}, &staging};
	auto& snapshot = storage.drawImage;
	assert(!Image::PrepareCompletion(vm, lease + 1, *state, packed, *proof, *trial, snapshot));
	for (unsigned site : {7, 9, 11, 12}) {
		--segments[site].logicalBytes;
		assert(!Image::PrepareCompletion(vm, lease, *state, packed, *proof, *trial, snapshot));
		++segments[site].logicalBytes;
	}
	assert(!snapshot.resourceCount && !snapshot.cpuBase && !snapshot.lifetimeToken);
	snapshot.lifetimeToken = lease + 1;
	assert(!Image::PrepareCompletion(vm, lease, *state, packed, *proof, *trial, snapshot));
	assert(snapshot.lifetimeToken == lease + 1 && trial->CurrentStage() == Completion::Empty);
	snapshot.lifetimeToken = 0;
	assert(Image::PrepareCompletion(vm, lease, *state, packed, *proof, *trial, snapshot));
	assert(!Image::PrepareCompletion(vm, lease, *state, packed, *proof, *trial, snapshot));
	assert(trial->HasPreparedFrame() && trial->CancelBeforeSubmit() && !trial->HasPreparedFrame());
	RenderQueueStartup startup = {true, true};
	assert(!RenderQueueStartup::SelectRetained(*trial, true, startup));
	assert(!startup.depth && !startup.push);
	assert(!RenderQueueStartup::SelectRetained(*trial, false, startup));
	trial.reset();
	snapshot = {};
	assert(vm.UnbindKernelOwnedImageForLease(lease, segments, n, false));
	assert(!matches() && backend->PinnedCount() == pinned);
	// From here on, all metadata and completion state must come from the
	// owner preparation routine. Discard its workspace before queue use.
	using Prep = RenderQueueFramePreparation;
	assert(!sRenderVmPinnedBytes);
	session.vmPinnedBytes = 4096;
	sRenderVmPinnedBytes = 12288;
	assert(Prep::Prepare(session, storage, lease, ticket, selection, 0xeffeffffe100)
		== Prep::Prepared);
	assert(retained && matches() && storage.drawArea == 18 && storage.drawBound);
	auto charged = [&]() {
		return storage.frameCharge == imageBytes + sizeof(Image::Completion)
			&& session.vmPinnedBytes == 4096 + storage.frameCharge
			&& sRenderVmPinnedBytes == 12288 + storage.frameCharge;
	};
	assert(charged());
	if (compiled) {
		const auto& shader = segments[2];
		assert(reference[0].offset <= shader.logicalBytes
			&& definedBinary.size() <= shader.logicalBytes - reference[0].offset);
		const auto* code = static_cast<const uint8_t*>(shader.cpuAddress);
		assert(!memcmp(code + reference[0].offset, definedBinary.data(), definedBinary.size()));
		printf("PASS compiler VS retained after workspace disposal, %s\n", argv[1]);
	}
	auto& completion = *retained;
	{
		auto input = MakeInput();
		input.pml4Dma = root;
		input.clientBatchGpu = snapshot.gpuBase;
		input.clientBatchMappingBytes = snapshot.commandMappingBytes;
		assert(!RenderQueueStartup::SelectRetained(completion, false, startup));
		assert(!startup.depth && !startup.push);
		assert(RenderQueueStartup::SelectRetained(completion, true, startup));
		startup.Apply(input);
		assert(input.initializeDepthState && input.allocatePushConstants);
		auto fixture = std::make_unique<Fixture>();
		QueueImage::Output output = {};
		assert(QueueImage::Build(input, fixture->clientContext, sizeof(fixture->clientContext),
			fixture->retireContext, sizeof(fixture->retireContext), fixture->clientRing,
			sizeof(fixture->clientRing), fixture->retireRing, sizeof(fixture->retireRing),
			fixture->retireBatch, sizeof(fixture->retireBatch), output));
		const auto* ring = fixture->clientRing;
		assert(fixture->clientContext[1024 + 7] == 176 && fixture->retireContext[1024 + 7] == 24);
		assert(ring[22] == 0x78520003 && !ring[23] && !ring[24] && !ring[25] && !ring[26]);
		for (unsigned stage = 0; stage < 5; ++stage)
			assert(ring[27 + 2*stage] == 0x79120000u + (stage << 16));
		assert(ring[37] == 0x786d1f00 && ring[38] == 4 && ring[39] == 0x18800101
			&& (ring[40] | uint64_t(ring[41]) << 32) == snapshot.gpuBase);
		assert(ring[42] == 0x04000001 && ring[43] == 0x02800000);
		const auto* batch = static_cast<const uint32_t*>(snapshot.cpuBase);
		assert(snapshot.commandBytes == sizeof(words)
			&& snapshot.commandMappingBytes == ((sizeof(words) + 4095) & ~size_t(4095))
			&& batch[snapshot.commandBytes / 4 - 1] == 0x05000000);
		// Decode the retained command body from the ring destination. The
		// planning workspace used by Prepare has already been destroyed.
		using History = Image::History;
		auto records = std::make_unique<History::Run::Record[]>(History::Run::MaxRecords);
		History::Result parsed;
		const auto scratch = snapshot.resources[2].ownerGpu;
		assert(History::Parse(batch, snapshot.commandBytes / 4, scratch, records.get(),
			History::Run::MaxRecords, parsed) && parsed.indexedCount == 596);
		for (size_t i = 0; i < 2; ++i) {
			const auto& pair = parsed.passes[i].attachments;
			assert(pair.depth.base == snapshot.resources[6 + 2 * i].ownerGpu
				&& pair.stencil.base == snapshot.resources[7 + 2 * i].ownerGpu);
		}
		assert(!History::Parse(batch, snapshot.commandBytes / 4, scratch + 8,
			records.get(), History::Run::MaxRecords, parsed));
		assert(!History::Parse(batch, snapshot.commandMappingBytes / 4, scratch,
			records.get(), History::Run::MaxRecords, parsed));
		puts("PASS retained frame queue image, depth startup and five push allocations, tails 176/24");
	}

	puts("PASS owner prepared the frozen frame and retained it independently of planning storage");
	assert(snapshot.cpuBase == image && snapshot.gpuBase == planned && snapshot.lifetimeToken == lease
		&& snapshot.commandBytes == sizeof(words) && snapshot.commandMappingBytes == segments[0].mappingBytes
		&& snapshot.imageBytes == imageBytes && snapshot.imageMappingBytes == imageBytes
		&& snapshot.resourceCount == n - 1);
	using Snapshot = Image::Snapshot;
	for (size_t i = 1; i < n; ++i) {
		const auto& r = snapshot.resources[i - 1];
		const auto& part = segments[i];
		assert(r.ownerCpu == part.cpuAddress && r.ownerGpu == part.gpuAddress
			&& r.byteSize == part.logicalBytes && r.mappingBytes == part.mappingBytes
			&& r.gpuWrites == part.gpuWrites);
		assert((r.kind == Snapshot::kPostSyncScratch) == (i == 3));
		assert((r.kind == Snapshot::kDepthAttachment) == (i == 7 || i == 9));
		assert((r.kind == Snapshot::kStencilAttachment) == (i == 8 || i == 10));
		assert((r.kind == Snapshot::kRenderTarget) == (i == 11 || i == 12));
		assert((r.kind == Snapshot::kSampledImage) == (i >= 13));
	}
	assert(snapshot.resources[2].byteSize == 8 && snapshot.resources[2].mappingBytes == 4096);
	puts("PASS 15 retained owner descriptors, 8-byte scratch in a dedicated page");
	assert(completion.OutputCount() == 4 && completion.ImageCount() == 4);
	for (const auto& output : outputs) {
		unsigned found = 0;
		for (size_t i = 0; i < completion.OutputCount(); ++i) {
			const auto& actual = completion.Outputs()[i];
			if (actual.handle == output.handle && actual.gpuAddress == output.gpuAddress
				&& actual.ownerBytes == output.ownerBytes && actual.length == output.length)
				++found;
		}
		assert(found == 1);
	}
	auto queue = std::make_unique<IntelN100RenderQueue>();
	uint64_t generation = 0;
	assert(queue->Initialize() && queue->Begin(lease, &ticket, 1, generation));
	model.request.generation = generation;
	IntelN100RenderQueue::Reservation reservation;
	assert(queue->GetReservation(generation, reservation) && reservation.ticketCount == 1
		&& reservation.tickets[0] == ticket && reservation.rootLease == lease);
	Context request = {&session, &storage, queue.get(), 1, lease, ticket, generation,
		model.request.sequence, model.request.clientTag, model.request.nonce, false, true};
	const auto id = RenderQueueTransferIdentity(request);
	++request.ticket;
	assert(!RenderQueueArmTransfer(request));
	--request.ticket;
	++snapshot.lifetimeToken;
	assert(!RenderQueueArmTransfer(request));
	--snapshot.lifetimeToken;
	assert(RenderQueueArmTransfer(request) && !RenderQueueArmTransfer(request));
	assert(!completion.WriteBack(id, {id.sequence, true, true, true}));
	unsigned callbacks = 0;
	auto complete = [&]() {
		const auto& current = model.transaction.LastReport();
		assert(++callbacks == 1 && current.clientActivated && current.clientSwitchedAway
			&& current.cookieMatched && current.engineIdleAndErrorClear && !current.tlbInvalidated);
		assert(vm.RootStateFor(lease) == VM::RootPublished);
		assert(!vm.OwnerRangeAvailableForLease(lease, arena, 4096));
		assert(!vm.ReleaseRoot(lease, true));
		assert(!vm.UnbindKernelOwnedImageForLease(lease, segments, n, true) && matches());
		// Model device writes only after publication. No GPU runs here.
		for (size_t i = 0; i < 4; ++i) {
			const auto& part = segments[i % 2 ? 11 + i / 2 : 7 + i];
			memset(part.cpuAddress, int(i + 1), part.logicalBytes);
		}
		// Change the host copy of each read-only S8 tail to detect unintended writeback.
		static_cast<uint8_t*>(segments[8].cpuAddress)[0] = 0;
		static_cast<uint8_t*>(segments[10].cpuAddress)[0xffff] = 0;
		outputs[3].handle = 25;
		assert(!write() && *at(22, 0) == 0 && *at(25, 0) == 0 && *at(16, 0) == 55);
		outputs[3].handle = 16;
		Completion::WritebackEvidence evidence = {model.request.sequence,
			current.clientSwitchedAway, current.cookieMatched, current.engineIdleAndErrorClear};
		auto wrong = id;
		++wrong.ticket;
		assert(!completion.CancelBeforeSubmit() && !completion.WriteBack(wrong, evidence));
		assert(!completion.WriteBack(id, {id.sequence, true, true, false}));
		++request.clientTag;
		assert(!RenderQueueWriteTransfer(request, current));
		--request.clientTag;
		assert(RenderQueueWriteTransfer(request, current) && !RenderQueueWriteTransfer(request, current));
		return true;
	};
	struct Callbacks {
		decltype(complete)* write;
		Context* request;
	} hooks = {&complete, &request};
	model.fake.outputContext = &hooks;
	model.fake.outputCallback = [](void* context) {
		return (*static_cast<Callbacks*>(context)->write)();
	};
	auto retired = [](void* context, const Tx::Report& report) {
		auto& io = *static_cast<TestRcs::FakeOwnerIo*>(context);
		auto& callback = *static_cast<Callbacks*>(io.outputContext);
		auto& owner = *callback.request;
		owner.storage->ownerFaulted = true;
		assert(!RenderQueueRetireTransfer(&owner, report));
		owner.storage->ownerFaulted = false;
		return RenderQueueRetireTransfer(&owner, report)
			&& !owner.storage->transfer->CanAccountTerminal(RenderQueueTransferIdentity(owner));
	};
	auto submit = [&]() {
		return model.transaction.Run(vm, lease, model.engine, model.engineIo, model.csbIo,
			model.evidenceIo, model.tlbIo, model.request, retired);
	};
	assert(queue->BeginPublicationAttempt(generation));
	assert(submit() == !fault);
	const auto& report = model.transaction.LastReport();
	assert(report.cookieMatched == (!badCookie && !ambiguous) && report.engineIdleAndErrorClear == copied);
	assert(report.outputWritten == copied && callbacks == unsigned(copied) && matches());
	assert(!submit() && callbacks == unsigned(copied));
	if (ambiguous) {
		assert(!report.published && queue->MarkPublicationAmbiguous(generation));
	} else {
		assert(report.published && report.csb.events.generation == generation);
		assert(queue->ConfirmPublished(generation));
	}
	IntelN100RenderQueue::RetiredSubmission receipt = {};
	assert(!queue->PeekReclaimable(receipt));
	const auto sameReceipt = [&]() {
		return receipt.sequence == generation && receipt.rootLease == lease
			&& receipt.ticketCount == 1 && receipt.tickets[0] == ticket;
	};
	if (fault) {
		const auto error = ambiguous ? Tx::PublishAmbiguous : tlbFault ? Tx::TlbInvalidationFailed
			: badCookie ? Tx::CookieMismatch : Tx::EngineNotIdleAndErrorClear;
		assert(report.error == error && report.outcome == Tx::RetainedFault
			&& report.resourcesRetained && model.fake.faultMarked && !report.tlbInvalidated
			&& !report.rootRetired && !report.rootReleased);
		assert(vm.RootStateFor(lease) == (ambiguous ? VM::RootPublicationAttempted : VM::RootPublished)
			&& !vm.ReleaseRoot(lease, true));
		assert(!vm.Unbind(segments[0].handle, false) && matches());
		assert(completion.CurrentStage() == (tlbFault ? Completion::WritebackComplete : Completion::Armed)
			&& !completion.CanAccountTerminal(id) && completion.OutputCount() == 4);
		// Mirror the owner reset drain. Only the external quiescence
		// signals are simulated. Preserve the ledger and root on failure.
		assert(model.fake.faultPublicationAccepted == !ambiguous && model.fake.faultSequence == id.sequence);
		if (!ambiguous)
			assert(queue->MarkDeviceLost());
		assert(queue->IsFaulted() && !queue->ObserveCompletion(generation));
		assert(!queue->ConfirmReset(false, true) && !queue->ConfirmReset(true, false)
			&& !queue->PeekReclaimable(receipt) && !queue->CanDestroy());
		assert(!model.transaction.RecoverAfterReset(false) && vm.HasRootLease(lease)
			&& staging.StateFor(ticket) == IntelN100SubmissionArena::Staged);
		assert(queue->ConfirmReset(true, true) && queue->PeekReclaimable(receipt)
			&& sameReceipt() && receipt.abortedByReset && !queue->IsComplete(generation));
		assert(!RenderQueueReclaimSubmission(request) && queue->PeekReclaimable(receipt));
		assert(staging.Cancel(ticket) && !staging.OutstandingCount());
		assert(queue->TakeReclaimable(receipt) && sameReceipt() && receipt.abortedByReset
			&& !queue->IsComplete(generation) && !queue->TakeReclaimable(receipt));
		assert(vm.HasRootLease(lease) && completion.OutputCount() == 4 && matches());
		assert(model.transaction.RecoverAfterReset(true));
		assert(model.transaction.LastReport().outcome == Tx::ResetRecovered
			&& !vm.HasRootLease(lease) && !completion.AccountTerminal(id)
			&& completion.OutputCount() == 4 && !completion.CancelBeforeSubmit());
		assert(!completion.WriteBack(id, {id.sequence, true, true, true}));
		printf("PASS modeled RCS %s, writeback count %u, retained until simulated reset\n",
			argv[1], callbacks);
	} else {
		assert(report.stage == Tx::Complete && report.tlbInvalidated && report.rootRetired
			&& report.rootReleased && !report.resourcesRetained && !model.fake.faultMarked);
		assert(queue->ObserveCompletion(generation) && queue->IsComplete(generation)
			&& !queue->PeekReclaimable(receipt));
		assert(queue->ConfirmRetirement(generation, true, true)
			&& queue->PeekReclaimable(receipt) && sameReceipt() && !receipt.abortedByReset);
		++request.nonce;
		assert(!RenderQueueReclaimSubmission(request) && queue->PeekReclaimable(receipt));
		--request.nonce;
		assert(completion.CanAccountTerminal(id) && RenderQueueReclaimSubmission(request)
			&& !RenderQueueReclaimSubmission(request) && !queue->TakeReclaimable(receipt));
		queue->CloseAdmission();
		assert(!completion.AccountTerminal(id) && !completion.OutputCount());
		puts("PASS owner callbacks checked reservation, bound storage, client tag and final receipt");
		assert(staging.StateFor(ticket) == IntelN100SubmissionArena::Staged
			&& staging.Cancel(ticket) && !staging.OutstandingCount());
		puts("PASS four retained frame outputs accounted once after invalidation, retirement and release");
		puts("PASS modeled RCS activation, switch away, cookie, idle, writeback, TLB and root release");
	}
	for (size_t off = 0; off < size[22]; ++off) {
		unsigned depth = off < 0x40000 ? 1 : off >= 0x50000 && off < 0x90000 ? 3 : 0;
		if (!copied) depth = 0;
		if (off == 0x40000) depth = 0xa1;
		if (off == 0x9ffff) depth = 0xb2;
		if (off == 0xa0000) depth = 0xc3;
		assert(*at(22, off) == depth);
		assert(*at(25, off) == (copied && off < 0x40000 ? 2 : 0));
		if (off < size[16])
			assert(*at(16, off) == (copied ? 4 : off ? 0 : 55));
	}
	assert(!vm.HasRootLease(lease) && !write() && matches());
	puts("PASS modeled D0/C0/D1/C1 contents, both stencil planes and adjacent texture preserved");
	assert(queue->CanDestroy() && !staging.OutstandingCount());
	assert(retained->OutputCount() == (fault ? 4u : 0u));
	// Fail on the first page of the penultimate segment after the final
	// segment was fully released. Keep backing and record until deletion.
	backend->failUnpinAt = backend->unpinCalls + segments[n-1].mappingBytes / 4096 + 1;
	const auto previousDeletes = store.deletes;
	store.failDelete = true;
	auto release = [&]() { return RenderQueueReleaseDrawImageLocked(&session, &storage, 0, true); };
	assert(!release() && storage.drawBound && !segments[n-1].bound && segments[n-2].bound
		&& retained && store.deletes == previousDeletes && !matches() && !RenderQueueTransferBound(request));
	assert(charged());
	assert(!release() && !storage.drawBound && backend->PinnedCount() == pinned
		&& storage.drawArea == 18 && storage.drawAddress == image && store.deletes == previousDeletes + 1
		&& retained && retained->OutputCount() == (fault ? 4u : 0u));
	assert(charged());
	store.failDelete = false;
	const auto totalBefore = sRenderVmPinnedBytes;
	sRenderVmPinnedBytes = storage.frameCharge - 1;
	assert(!release() && retained && store.allocated && store.deletes == previousDeletes + 1);
	sRenderVmPinnedBytes = totalBefore;
	assert(charged());
	assert(release() && !retained && storage.drawArea == -1 && !storage.drawAddress
		&& !storage.drawSegmentCount && !snapshot.lifetimeToken && !RenderQueueTransferBound(request));
	assert(release() && !store.allocated && store.deletes == previousDeletes + 2 && callbacks == unsigned(copied));
	assert(!storage.frameCharge && session.vmPinnedBytes == 4096 && sRenderVmPinnedBytes == 12288);
	puts("PASS frame charges survived unpin, delete and accounting failure, released exactly once");
	puts("PASS owner release retried partial unpin and area deletion before transfer disposal");
	if (fault)
		puts("PASS reset-aborted queue receipt consumed once, retained record discarded after unbind");
	assert(!run(lease));
	assert(staging.Uninitialize());
	assert(vm.Unbind(slot.bindingHandle, false) && vm.Unbind(110, false));
	for (auto& b : maps)
		assert(vm.Unbind(b.handle, false));
	assert(vm.UnbindNullRange(nullBase, nullBytes));
	assert(vm.Release() && backend->PinnedCount() == 0);
	assert(backend->pinCalls == backend->unpinCalls); // two failed pins and two failed unpins
	assert(backend->tableAllocations == backend->tableFrees);
	printf("PASS 596 draws, %zu modeled sample bytes, %u pins released, %u tables freed\n",
		Plan::FirstBytes + Plan::SecondBytes + size_t(out->fullscreenImage.requestedBytes), backend->unpinCalls - 2, backend->tableFrees);
}
