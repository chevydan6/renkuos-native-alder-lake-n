// SPDX-License-Identifier: MIT
#include "IntelN100Gen12MeshFetch.h"
#include "IntelN100Gen12MeshDynamic.h"
#include "IntelN100Gen12MeshInputPackets.h"
#include "IntelN100Gen12MeshRelocation.h"
#include "mesh_indices.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <vector>

struct Model {
	struct ClientRange {
		uint64_t handle, allocationBase, allocationBytes, requestedAddress;
		size_t requestedBytes;
		uint64_t offset;
	};
	struct Bind { uint64_t id, base, size; };
	Bind binds[13] = {
		{5,0xc0000000,2097152}, {3,0x100000000,2097152},
		{2,0x3c0000000,2097152}, {81,0xeffefe800000,2097152},
		{29,0xeffeff600000,1048576},
		{110,0xeffeffec2000,131072},
		{94,0xeffefe000000,1048576}, {7,0xeffeffffe000,8192},
		{22,0xeffeffc00000,1048576}, {60,0xeffefee00000,1048576},
		{71,0xeffefea00000,1048576}
	};
	mutable size_t reads = 0;
	size_t expire = 9999, change = 9999;
	bool writable = true, mismatch = false;
	uint16_t index = 0;
	uint32_t surface = 0x40000000;
	bool dense = false;
	bool mixed = false, model = false, sprites = false, translucent = false;
	ModelMeshViews views;
	uint64_t uniformAddress = 0;
	bool wrongView = false;
	mutable std::vector<ClientRange> spans;
	bool RootLeaseAllowsAccess(uint64_t lease) const { return lease == 11 && reads < expire; }
	bool ResolveClientRangeForSnapshot(uint64_t lease, uint64_t addr,
		size_t bytes, bool write, ClientRange& r) const
	{
		if (!RootLeaseAllowsAccess(lease) || (write && !writable))
			return false;
		for (auto b : binds) {
			if (addr >= b.base && addr-b.base < b.size && bytes <= b.size-(addr-b.base)) {
				r = {b.id,b.base,b.size,addr,bytes,addr-b.base};
				return true;
			}
		}
		return false;
	}
	bool ResolveClientBufferRangeForSnapshot(uint64_t lease, uint64_t id, uint64_t offset,
		size_t bytes, bool write, ClientRange& r) const
	{
		for (auto b : binds) {
			if (model && id == 60 && b.id == id)
				spans.push_back({id,b.base,b.size,b.base+offset,bytes,offset});
			if (b.id == id)
				return ResolveClientRangeForSnapshot(lease,b.base+offset+mismatch,bytes,write,r);
		}
		return false;
	}
	bool CopyClientRangeForSnapshot(uint64_t lease, uint64_t addr, size_t n,
		void* dst, ClientRange& r) const
	{
		if (!ResolveClientRangeForSnapshot(lease,addr,n,false,r))
			return false;
		for (size_t i = 0; i < n; i += 2)
			memcpy(static_cast<uint8_t*>(dst) + i, &index, 2);
		if (mixed) {
			memset(dst, 0, n);
			memcpy(static_cast<uint8_t*>(dst) + n - 2, &index, 2);
		}
		if (model && sprites && r.handle == 94 && n == 144) {
			// Neither sprite fixture captured these index bytes. Use a bounded zero prefix.
			memset(dst, 0, n);
		} else if (model && (r.handle == 71 || r.handle == 94)) {
			if ((r.handle != 71 || n != (dense ? 66u : translucent ? 72u : 78u)) && (r.handle != 94 || n != (dense ? 84u : 114u)))
				return false;
			uint8_t prefix[114];
			ModelMeshIndices(prefix, r.handle == 94);
			memcpy(dst, prefix, n);
		}
		if (model && (r.handle == 2 || r.handle == 60 || r.handle == 81
			|| (sprites && (r.handle == 83 || r.handle == 104)))) {
			for (size_t j = 0; j < n; ++j)
				static_cast<uint8_t*>(dst)[j] = uint8_t(r.handle + ((addr + j) >> 5));
		}
		const uint64_t pool = translucent ? 0x100060000 : 0x100050000;
		if (model && r.handle == 3 && n == 64 && addr == pool)
			ModelMeshRaw(static_cast<uint8_t*>(dst), 0);
		if (model && r.handle == 3 && n == 64 && addr >= (pool + 320)) {
			const size_t slot = (addr - (pool + 320)) / 64;
			if (slot >= 2048 || !views.bases[slot])
				return false;
			ModelMeshRaw(static_cast<uint8_t*>(dst), wrongView ? 0 : views.bases[slot]);
			if (uniformAddress)
				memcpy(static_cast<uint8_t*>(dst) + 32, &uniformAddress, 8);
		}
		if (model && r.handle == 5) {
			for (size_t i = 0; i < n; i += 4) {
				const uint32_t offset = surface + (n == 8 && i == 4
					? 320 + uint32_t((addr - (sprites && !translucent ? 0xc0040000 : 0xc0050000)) / 32) * 64 : uint32_t(i * 16));
				memcpy(static_cast<uint8_t*>(dst) + i, &offset, 4);
			}
		}
		if (++reads == change)
			++r.handle;
		return true;
	}
};

static void
CheckRelocation(const IntelN100Gen12MeshSources& s)
{
	using Relocation = IntelN100Gen12MeshRelocation;
	static Relocation map;
	const uint64_t base = UINT64_C(0x560000000);
	const size_t n = Relocation::Required(s);
	assert(n >= s.bytes && n <= Relocation::MaxBytes);
	std::vector<uint8_t> slot(n + 1, 0xaa);
	uint64_t owner = 1;
	assert(!map.Lookup(81, 0xeffefe800000, 32, owner) && !owner);
	assert(!map.Pack(s, base + 1, slot.data(), n));
	assert(!map.Pack(s, (UINT64_C(1) << 47) - 4096, slot.data(), n));
	assert(!map.Pack(s, base, slot.data(), n - 1) && slot[0] == 0xaa);
	assert(map.Pack(s, base, slot.data(), n) && slot[n] == 0xaa);
	size_t cursor = 0;
	for (size_t i = 0; i < s.used; ++i) {
		const auto& a = s.spans[i];
		assert(map.Lookup(a.handle, a.address, a.bytes, owner));
		assert(owner >= base + cursor && owner <= base + n - a.bytes
			&& (owner & 255) == (a.address & 255));
		while (cursor < owner - base)
			assert(slot[cursor++] == 0);
		assert(!memcmp(slot.data() + cursor, s.data + a.offset, a.bytes));
		cursor += a.bytes;
		assert(!map.Lookup(a.handle + 1, a.address, 1, owner) && !owner);
		assert(!map.Lookup(a.handle, a.address, a.bytes + 1, owner));
		assert(!map.Lookup(a.handle, a.address, 0, owner));
	}
	assert(cursor == n);
	uint64_t first = 0;
	assert(map.Lookup(81, 0xeffefe800000, 0x19800, first) && first % 256 == 0);
	for (unsigned i = 0; i < 405; ++i) {
		const uint64_t a = 0xeffefe800000 + i * 256;
		assert(map.Lookup(81, a, 1024, owner) && owner == first + i * 256);
		assert(map.Lookup(81, a, 32, owner) && owner == first + i * 256);
	}
	printf("PASS relocated %zu frozen bytes into %zu bytes, 405 overlapping RAW views\n", s.bytes, n);

	// The X indirect descriptor is in a separate allocation. Exercise an
	// interior aligned uniform and an adjacent but unrelated allocation.
	static IntelN100Gen12MeshSources edge;
	edge.Reset();
	assert(edge.Add(27, 0x2bfffffc0, 64) && edge.Add(81, 0xeffefe800000, 1024)
		&& edge.Add(81, 0xeffefe7ffffc, 36) && edge.Add(82, 0xeffefe800400, 4));
	assert(!Relocation::Required(edge));
	assert(edge.Freeze([](const auto& a, uint8_t* dst) {
		memset(dst, int(a.handle), a.bytes);
		return true;
	}));
	assert(map.Pack(edge, base, slot.data(), n));
	edge.Reset();
	assert(map.Lookup(27, 0x2bfffffc0, 64, owner) && owner % 64 == 0);
	assert(map.Lookup(81, 0xeffefe7ffffc, 36, first));
	assert(map.Lookup(81, 0xeffefe800000, 1024, owner) && owner == first + 4 && !(owner % 256));
	assert(!map.Lookup(81, 0xeffefe800000, 1025, owner));
	assert(map.Lookup(82, 0xeffefe800400, 4, owner));
	assert(!map.Pack(edge, base, slot.data(), n));
	assert(!map.Lookup(82, 0xeffefe800400, 4, owner));
}

// AB, AC, AE and AG commands with modeled indices and bindings. The caller
// supplies the independently verified common instruction heap.
static void
CheckSprites(const char* primary, const char* programs, bool translucent, bool warp, bool dense)
{
	using Mesh = IntelN100Gen12MeshFetch<Model>;
	static Mesh::Workspace work;
	Mesh::Result out;
	Model vm;
	vm.binds[9] = {83,0xeffefe400000,1048576};
	vm.binds[11] = {104,0xeffefde00000,2097152};
	if (translucent) {
		vm.translucent = true;
		vm.binds[3] = {81,0xeffefee00000,2097152};
		vm.binds[11] = {104,0xeffefe800000,2097152};
	}
	vm.surface = 0x40010000;
	vm.dense = dense;
	vm.model = vm.sprites = true;
	std::vector<uint32_t> words(dense ? 32452 : warp ? 26662 : translucent ? 21894 : 23522);
	std::vector<uint8_t> heap(65536);
	auto read = [](const char* path, void* dst, size_t size) {
		FILE* file = fopen(path, "rb");
		assert(file && fread(dst, 1, size, file) == size && fgetc(file) == EOF);
		fclose(file);
	};
	read(primary, words.data(), words.size()*4);
	read(programs, heap.data(), heap.size());
	assert(vm.views.Build(words.data(), words.size()));
	Model::ClientRange command = {110,0xeffeffec2000,131072,0xeffeffec2000,words.size()*4,0};
	IntelN100Gen12FrameHistory::Run::Record quads[351];
	const size_t capacity = dense ? 351 : warp ? 7 : 6;
	assert(Mesh::Check(vm, 11, words.data(), words.size(), 0xeffeffffe100,
		command, work, out, quads, capacity));
	assert(work.composite.quads == capacity);
	const size_t selections = dense ? 885 : warp ? 898 : translucent ? 798 : 880;
	assert(work.bindings.committed == selections);
	if (dense)
		assert(out.end == 17866 && work.sources.bytes == 318304 && work.sources.used == 803);
	else if (warp)
		assert(out.indexed == 883 && out.direct == 2 && out.end == 25159
			&& work.raster.blended == 8 && work.sources.bytes == 328376);
	else if (translucent)
		assert(out.indexed == 784 && out.direct == 2 && out.end == 20433
			&& work.raster.blended == 23);
	else
		assert(out.indexed == 864 && out.direct == 4 && out.end == 22061);
	using Packets = IntelN100Gen12MeshInputPackets;
	static IntelN100Gen12MeshRelocation map;
	std::vector<uint8_t> dst(Packets::Required(work));
	auto packed = words;
	assert(Packets::Pack(work, packed.data(), packed.size(), 0x560000000, dst.data(), dst.size(), map)
		&& Packets::Verify(work, words.data(), packed.data(), packed.size(), 0x560000000,
			dst.data(), dst.size(), map));
	const uint64_t base = 0x300000000;
	auto inspect = [&]() {
		return work.programs.Inspect(words.data(), words.size(), work.bindings, work.composite,
			base, [&](uint64_t address, size_t n, uint8_t* target) {
				if (address < base || n > heap.size() || address - base > heap.size() - n)
					return false;
				memcpy(target, heap.data() + (address - base), n);
				return true;
			});
	};
	if (dense) {
		assert(inspect() && work.programs.committed == selections);
		Mesh::CheckDiagnostic diagnostic = {};
		assert(!Mesh::Check(vm, 11, words.data(), words.size(), 0xeffeffffe100,
			command, work, out, quads, capacity - 1, &diagnostic));
		assert(diagnostic.phase == Mesh::kCheckCompositeEnd
			&& diagnostic.location == Mesh::kCheckLocationMeshBoundary
			&& diagnostic.dwordOffset == 17866
			&& diagnostic.packet == words[diagnostic.dwordOffset]);
		puts("PASS 351 overlays, source packing and 885 selections with modeled indices");
		return;
	}
	if (warp) {
		assert(inspect() && work.programs.committed == selections);
		// A compatible output interface alone is insufficient. An ordinary
		// colored shader needs a smaller push prefix and different VF base.
		assert(words[24927] == 0x31c0);
		words[24927] = 0x2580;
		assert(!inspect() && !work.programs.committed);
		words[24927] = 0x31c0;
		assert(inspect() && work.programs.committed == selections);
		assert(words[24979] == 0x78150409 && words[24981] == 0x30002);
		// The shorter colored layout is legal at fetch, but cannot
		// supply this program. Reject before publication.
		words[24981] = 0x10002;
		assert(!inspect() && !work.programs.committed);
		for (uint32_t length : {0u, 2u, 4u}) {
			words[24981] = (length << 16) | 2;
			assert(!Mesh::Check(vm, 11, words.data(), words.size(), 0xeffeffffe100,
				command, work, out, quads, capacity));
			assert(!work.bindings.committed);
		}
		words[24981] = 0x30002;
		assert(!Mesh::Check(vm, 11, words.data(), words.size(), 0xeffeffffe100,
			command, work, out, quads, capacity - 1));
		puts("PASS coordinate transform, uniform prefix and 898 selections");
		return;
	}
	assert(inspect() && work.programs.used == 19 && work.programs.committed == selections);
	if (translucent) {
		using Depth = IntelN100Gen12DepthAttachmentState;
		using Dynamic = IntelN100Gen12DrawDynamicState;
		Depth::Access access;
		uint32_t* state = words.data() + 19782;
		assert(state[1] == 0x52 && !Depth::DecodeAccess(state, 4, access));
		for (uint32_t bits = 0; bits < 256; ++bits) {
			state[1] = bits;
			assert(Depth::DecodeMeshAccess(state, 4) == (bits == 0x52 || bits == 0x53));
		}
		state[1] = 0x52;
		assert(!Depth::DecodeMeshAccess(state, 3));
		for (unsigned count = 0; count <= 4; ++count) {
			assert(Dynamic::MeshBlendMatches(count, true) == (count == 2 || count == 3));
			assert(Dynamic::MeshBlendMatches(count, false) == (count == 1 || count == 3));
		}
		for (auto i : {19783,19784,19785,19792,20165}) {
			words[i] ^= 4;
			assert(!Mesh::Check(vm, 11, words.data(), words.size(), 0xeffeffffe100,
				command, work, out, quads, capacity));
			assert(!work.bindings.committed);
			words[i] ^= 4;
		}
		puts("PASS translucent mesh, depth masks, blend transitions and 798 selections");
		return;
	}
	for (auto i : {21474, 21500, 21518, 22376, 23020}) {
		words[i] ^= 2;
		assert(!inspect() && !work.programs.committed);
		words[i] ^= 2;
	}
	puts("PASS AB mesh, overlays, input packing and 880 program selections using modeled resources");
}


static void
CheckAvCompositeDiagnostics(const char* path)
{
	using History = IntelN100Gen12FrameHistory;
	std::vector<uint32_t> words(18038);
	FILE* f = fopen(path, "rb");
	assert(f && fread(words.data(), 4, words.size(), f) == words.size()
		&& fgetc(f) == EOF);
	fclose(f);
	History::Run::Record records[History::Run::MaxRecords];
	History::Composite result = {};
	History::CompositeDiagnostic diagnostic = {};
	auto run = [&](size_t count, size_t capacity) {
		return History::EndDepthMesh(words.data(), count, 0xeffeffffe100,
			15394, records, capacity, result, &diagnostic);
	};
	assert(run(words.size(), History::Run::MaxRecords) && result.quads == 37);
	assert(diagnostic.reason == History::kCompositeFailureNone);
	assert(words[16357] == 0 && words[16358] == 0x78510009);
	words[16357] = 1;
	assert(!run(words.size(), History::Run::MaxRecords)
		&& diagnostic.reason == History::kCompositeFailureSbeSwizHeader
		&& diagnostic.dwordOffset == 16357 && diagnostic.packet == 1);
	words[16357] = 0;
	assert(!run(16360, History::Run::MaxRecords)
		&& diagnostic.reason == History::kCompositeFailureSbeSwizTruncated
		&& diagnostic.dwordOffset == 16358 && diagnostic.packet == 0x78510009);
	assert(!run(words.size(), 36)
		&& diagnostic.reason == History::kCompositeFailureOverlayCapacity
		&& result.quads == 0);
	assert(run(words.size(), 37) && result.quads == 37
		&& diagnostic.reason == History::kCompositeFailureNone);
	puts("PASS AV composite corrupt pad, truncated SBE_SWIZ and overlay capacity");
}

static void
CheckAwMesh(const char* path)
{
	using History = IntelN100Gen12FrameHistory;
	using Raster = IntelN100Gen12MeshRaster;
	const uint64_t scratch = 0xeffeffffe100;
	const size_t flush = 4081;
	std::vector<uint32_t> words(6804);
	FILE* f = fopen(path, "rb");
	assert(f && fread(words.data(), 4, words.size(), f) == words.size()
		&& fgetc(f) == EOF);
	fclose(f);
	const auto original = words;
	assert(History::MeshRenderFlushDwords(words.data(), words.size(), flush, scratch) == 13);
	assert(History::MeshRenderFlushDwords(words.data(), words.size(), 4527, scratch) == 12);
	// A copied command retains its physical offset, including the alignment word.
	// Only the rewritten owner scratch address may match after relocation.
	const uint64_t relocated = scratch - 4096;
	memcpy(&words[flush + 2], &relocated, sizeof(relocated));
	assert(!History::MeshRenderFlushDwords(words.data(), words.size(), flush, scratch));
	assert(History::MeshRenderFlushDwords(words.data(), words.size(), flush, relocated) == 13);
	assert(!History::MeshRenderFlushDwords(words.data() + flush, 13, 0, relocated));
	words = original;
	Raster::Report raster = {};
	History::Composite result = {};
	History::Run::Record records[History::Run::MaxRecords];
	auto inspect = [&](size_t count) {
		return Raster::Inspect(words.data(), count, scratch, flush, raster);
	};
	auto composite = [&]() {
		return History::EndDepthMesh(words.data(), words.size(), scratch,
			flush, records, History::Run::MaxRecords, result);
	};
	assert(inspect(words.size()) && raster.indexed == 144 && raster.direct == 1
		&& raster.blended == 1 && raster.end == flush);
	assert(composite() && result.quads == 39 && words == original);
	History::Pass opening = {};
	assert(History::BeginDepthMesh(words.data(), words.size(), scratch, opening));
	const size_t depthSetup = opening.depthSetup;
	// These are packet boundaries of different parity in the
	// opening depth clear. Only the odd boundary can carry an alignment word.
	const size_t oddBoundary = 79;
	const size_t evenBoundary = 116;
	assert(words[oddBoundary] == 0x784b0000 && words[evenBoundary] == 0x781b0007);
	words.insert(words.begin() + oddBoundary, 0);
	assert(History::BeginDepthMesh(words.data(), words.size(), scratch, opening)
		&& opening.depthSetup == depthSetup + 1);
	words[oddBoundary] = 1;
	assert(!History::BeginDepthMesh(words.data(), words.size(), scratch, opening)
		&& opening.depthSetup == 0);
	words = original;
	words.insert(words.begin() + evenBoundary, 0);
	assert(!History::BeginDepthMesh(words.data(), words.size(), scratch, opening)
		&& opening.depthSetup == 0);
	words = original;

	assert(!History::Rebind::IsRenderFlush(words.data() + flush, words.size() - flush,
		scratch));
	for (size_t available = 0; available < 13; ++available)
		assert(!inspect(flush + available) && !raster.end);
	for (size_t i = flush; i < flush + 13; ++i) {
		words[i] ^= 1;
		assert(!inspect(words.size()) && !raster.end);
		assert(!composite() && !result.quads);
		words[i] ^= 1;
	}
	words.insert(words.begin() + flush + 6, 0);
	assert(!inspect(words.size()) && !composite());
	words = original;
	// The second flush is naturally contiguous. Test the same rule there.
	assert(words[4527] == 0x7a000204 && words[4533] == 0x7a000004);
	words.insert(words.begin() + 4533, 0);
	assert(composite() && result.quads == 39);
	words.insert(words.begin() + 4533, 0);
	assert(!composite() && !result.quads);
	words = original;
	assert(composite());
	const size_t finalDraw = records[result.quads - 1].drawWord;
	const size_t terminal = 6779;
	assert(words[terminal] == 0x7a000204 && finalDraw + 10 == terminal);
	words.insert(words.begin() + terminal, 0);
	assert(composite() && result.quads == 39 && records[38].drawWord == finalDraw);
	words[terminal] = 0x05000000;
	assert(!composite() && !result.quads);
	words[terminal] = 0;
	words.insert(words.begin() + terminal, 0);
	assert(!composite() && !result.quads);
	words = original;
	// The terminal header is valid only after the complete indexed draw.
	words[finalDraw + 8] = words[terminal];
	assert(!composite() && !result.quads);
	words = original;
	words.push_back(0);
	assert(!composite() && !result.quads);
	puts("PASS AW mesh, aligned depth and flush boundaries, 144 indexed, 1 direct, 39 overlays");
}

static void CheckAyMesh(const char* path)
{
	using History = IntelN100Gen12FrameHistory;
	using Dynamic = IntelN100Gen12MeshDynamic;
	const uint64_t scratch = 0xeffeffffe100;
	std::vector<uint32_t> words(8960);
	FILE* f = fopen(path, "rb");
	assert(f && fread(words.data(), 4, words.size(), f) == words.size() && fgetc(f) == EOF);
	fclose(f);

	const auto original = words;
	History::Run::Record records[History::Run::MaxRecords];
	History::Composite result = {};
	IntelN100Gen12MeshRaster::Report raster = {};
	assert(IntelN100Gen12MeshRaster::Inspect(words.data(), words.size(), scratch, 7456, raster)
		&& raster.indexed == 325 && raster.direct == 1 && raster.blended == 1);
	assert(History::EndDepthMesh(words.data(), words.size(), scratch, raster.end,
		records, History::Run::MaxRecords, result) && result.quads == 7);

	size_t previous = words.size(), pairs = 0;
	uint32_t control = 0;
	for (size_t i = 35; i < words.size();) {
		const uint32_t h = words[i];
		const size_t len = !h || h == 0x680b0000 || h == 0x05000000 ? 1 : 2 + (h & 255);
		assert(len <= words.size() - i);
		if (h == 0x784d0000)
			previous = i;
		if (h == 0x78240000) {
			assert(Dynamic::BlendControl(words.data(), words.size(), i, previous, control));
			++pairs;
		}
		i += len;
	}
	assert(pairs == 6 && words == original);

	const size_t pointer = 8171, end = pointer + 5;
	auto pair = [&](size_t n) {
		return Dynamic::BlendControl(words.data(), n, pointer, n, control);
	};
	assert(words[pointer + 2] == 0 && pair(end) && control == words[pointer + 4]);
	for (size_t i = pointer; i < end; ++i)
		assert(!pair(i));
	words[pointer + 2] = 1;
	assert(!pair(end));
	words[pointer + 2] = 0;
	words.insert(words.begin() + pointer + 2, 0);
	assert(!pair(end + 1));

	// Only a complete adjacent control packet may precede the pointer.
	uint32_t reverse[] = {0, 0x784d0000, 0x6398e600, 0, 0x78240000, 1};
	assert(Dynamic::BlendControl(reverse, 6, 4, 1, control) && control == reverse[2]);
	assert(!Dynamic::BlendControl(reverse + 1, 5, 3, 0, control));
	assert(!Dynamic::BlendControl(reverse, 6, 4, 6, control));
	reverse[3] = 1;
	assert(!Dynamic::BlendControl(reverse, 6, 4, 1, control));
	reverse[2] = 0x784d0000;
	assert(!Dynamic::BlendControl(reverse, 6, 4, 1, control));
	puts("PASS AY mesh, six blend pairs, 325 indexed, 1 direct, 7 overlays");
}

// BG resource contents were not retained. Model the two index prefixes,
// RAW views, sampler and descriptor tables under the recorded VM mappings.
struct LargeModel : Model {
	LargeModel()
	{
		model = sprites = true;
		surface = 0x40010000;
		binds[3] = {85,0xeffefde00000,1048576};
		binds[4] = {31,0xeffeff000000,1048576};
		binds[5] = {110,0x560000000,131072};
		binds[6] = {96,0xeffefda00000,1048576};
		binds[8] = {22,0xeffeffa00000,1048576};
		binds[9] = {23,0xeffeff800000,1048576};
		binds[10] = {73,0xeffefe400000,1048576};
		binds[11] = {106,0xeffefd800000,2097152};
	}
	bool CopyClientRangeForSnapshot(uint64_t lease, uint64_t addr, size_t n,
		void* dst, ClientRange& r) const
	{
		if (!Model::CopyClientRangeForSnapshot(lease,addr,n,dst,r))
			return false;
		if (r.handle == 73 || r.handle == 96) {
			const bool strip = r.handle == 96;
			assert(n == (strip ? 144u : 78u));
			for (unsigned t = 0; t < n / 6; ++t) {
				const unsigned a = strip ? t : 0;
				const bool reverse = strip && (t & 1);
				const uint16_t triple[] = {uint16_t(reverse ? t + 2 : a),
					uint16_t(t + 1),uint16_t(reverse ? a : t + 2)};
				memcpy(static_cast<uint8_t*>(dst) + t * 6, triple, 6);
			}
		}
		if (r.handle == 3 && addr == 0x100050000 && n == 64) {
			const uint64_t indirect = 0xffffeffefd900000;
			memcpy(static_cast<uint8_t*>(dst) + 32, &indirect, 8);
		}
		return true;
	}
};

static void CheckLarge(const char* path)
{
	using M = IntelN100Gen12MeshFetch<LargeModel>;
	static M::Workspace work;
	M::Result result;
	M::CheckDiagnostic diag;
	LargeModel vm;
	std::vector<uint32_t> words(125824 / 4);
	FILE* f = fopen(path, "rb");
	assert(f && fread(words.data(), 4, words.size(), f) == words.size() && fgetc(f) == EOF);
	fclose(f);
	assert(vm.views.Build(words.data(), words.size()));
	Model::ClientRange command = {110,0x560000000,131072,0x560000000,words.size()*4,0};
	std::vector<IntelN100Gen12IndexedRun::Record> quads(IntelN100Gen12IndexedRun::MaxRecords);
	auto check = [&] {
		return M::Check(vm, 11, words.data(), words.size(), 0xeffeffffe100,
			command, work, result, quads.data(), quads.size(), &diag);
	};
	assert(check() && work.sources.bytes == 399932 && work.sources.used == 608);
	assert(result.end == 24249);
	using Packets = IntelN100Gen12MeshInputPackets;
	static IntelN100Gen12MeshRelocation map;
	const size_t size = Packets::Required(work);
	const uint64_t base = 0x570000000;
	auto packed = words;
	std::vector<uint8_t> dst(size + 1, 0xcc);
	assert(size >= work.sources.bytes);
	assert(!Packets::Pack(work, packed.data(), words.size(), base, dst.data(), size - 1, map));
	assert(Packets::Pack(work, packed.data(), words.size(), base, dst.data(), size, map));
	assert(dst.back() == 0xcc);
	auto verify = [&] {
		return Packets::Verify(work, words.data(), packed.data(), words.size(), base,
			dst.data(), size, map);
	};
	assert(verify());
	dst[IntelN100Gen12MeshRelocation::Required(work.sources) - 1] ^= 1;
	assert(!verify());
	dst[IntelN100Gen12MeshRelocation::Required(work.sources) - 1] ^= 1;
	assert(verify());
	// Fail the final source copy identity check. No prefix may be committed.
	vm.change = vm.reads * 2;
	assert(!check() && diag.phase == M::kCheckSourceCapture && diag.detail == M::kDetailSourceFreeze);
	assert(!work.sources.bytes && !work.sources.used && !work.bindings.committed);
	vm.change = 0;
	assert(check() && work.sources.bytes == 399932);
	printf("PASS BG modeled 399932 frozen source bytes, %zu packed, identity failure and retry\n", size);
}

// BI retains the primary and guest VM mappings. Bound resource contents and
// the private command allocation are modeled for the host snapshot check.
// Use zero index prefixes, synthetic table, sampler and descriptor bytes,
// and the recorded vertex push addresses as the bases of the RAW views.
struct BiModel : Model {
	BiModel()
	{
		model = sprites = true;
		surface = 0x40010000;
		binds[3] = {22, 0xeffefee00000, 6160384};
		binds[4] = {23, 0xeffefe800000, 6160384};
		binds[5] = {1100, 0x560000000, 262144};
		binds[6] = {30, 0xeffefda00000, 6160384};
		binds[8] = {79, 0xeffefd200000, 1048576};
		binds[9] = {99, 0xeffefce00000, 2097152};
		binds[10] = {68, 0xeffefd600000, 1048576};
		binds[11] = {89, 0xeffefd000000, 1048576};
		binds[12] = {28, 0x2bffb1000, 323584};
	}

	bool CopyClientRangeForSnapshot(uint64_t lease, uint64_t addr, size_t n,
		void* dst, ClientRange& r) const
	{
		if (!Model::CopyClientRangeForSnapshot(lease, addr, n, dst, r))
			return false;
		if (r.handle == 3 && addr == 0x100050000 && n == 64) {
			const uint64_t indirect = 0x2bffb1000;
			memcpy(static_cast<uint8_t*>(dst) + 32, &indirect, 8);
		}
		return true;
	}
};

static void CheckBi(const char* path)
{
	using Mesh = IntelN100Gen12MeshFetch<BiModel>;
	static Mesh::Workspace work;
	Mesh::Result result;
	Mesh::CheckDiagnostic diagnostic;
	BiModel vm;
	std::vector<uint32_t> words(133584 / sizeof(uint32_t));
	FILE* f = fopen(path, "rb");
	assert(f && fread(words.data(), sizeof(uint32_t), words.size(), f) == words.size()
		&& fgetc(f) == EOF);
	fclose(f);
	assert(vm.views.Build(words.data(), words.size()));
	Model::ClientRange command;
	assert(vm.ResolveClientRangeForSnapshot(11, 0x560000000, words.size() * 4, false, command));
	std::vector<IntelN100Gen12IndexedRun::Record> quads(IntelN100Gen12IndexedRun::MaxRecords);
	assert(Mesh::Check(vm, 11, words.data(), words.size(), 0xeffeffffe100,
		command, work, result, quads.data(), quads.size(), &diagnostic));
	assert(diagnostic.phase == Mesh::kCheckSuccess && result.end == 23757);
	assert(work.bindings.committed == 1159 && work.sources.packets == 892);
	assert(work.sources.bytes == 234720 && work.sources.used == 1596);
	assert(work.bindings.draws[work.bindings.committed - 1].word == 33361);

	using Packets = IntelN100Gen12MeshInputPackets;
	static IntelN100Gen12MeshRelocation map;
	const size_t size = Packets::Required(work);
	const uint64_t base = 0x570000000;
	auto packed = words;
	std::vector<uint8_t> dst(size + 1, 0xcc);
	assert(size >= work.sources.bytes);
	assert(Packets::Pack(work, packed.data(), packed.size(), base, dst.data(), size, map));
	assert(dst.back() == 0xcc);
	assert(Packets::Verify(work, words.data(), packed.data(), words.size(), base,
		dst.data(), size, map));
	// The last draw is beyond the old command limit and must still be verified.
	packed[33363] ^= 1;
	assert(!Packets::Verify(work, words.data(), packed.data(), words.size(), base,
		dst.data(), size, map));
	printf("PASS BI modeled %zu frozen source bytes, %zu packed, %zu bindings\n",
		work.sources.bytes, size, work.bindings.committed);
}

int main(int argc, char** argv)
{
	if (argc == 3 && !strcmp(argv[1], "--bi")) {
		CheckBi(argv[2]);
		return 0;
	}
	if (argc == 3 && !strcmp(argv[1], "--large")) {
		CheckLarge(argv[2]);
		return 0;
	}
	if (argc == 3 && !strcmp(argv[1], "--ay-mesh")) {
		CheckAyMesh(argv[2]);
		return 0;
	}
	if (argc == 3 && !strcmp(argv[1], "--aw-mesh")) {
		CheckAwMesh(argv[2]);
		return 0;
	}
	if (argc == 3 && !strcmp(argv[1], "--av-composite")) {
		CheckAvCompositeDiagnostics(argv[2]);
		return 0;
	}
	const bool dense = argc == 4 && !strcmp(argv[1], "--dense");
	const bool warp = dense || (argc == 4 && !strcmp(argv[1], "--warp"));
	if (argc == 4 && (warp || !strcmp(argv[1], "--points") || !strcmp(argv[1], "--translucent"))) {
		CheckSprites(argv[2], argv[3], warp || !strcmp(argv[1], "--translucent"), warp, dense);
		return 0;
	}
	assert(argc == 2 || argc == 3);
	FILE* f = fopen(argv[1], "rb");
	std::vector<uint32_t> words(23868);
	assert(f && fread(words.data(), 4, words.size(), f) == words.size());
	assert(fgetc(f) == EOF);
	fclose(f);
	using Mesh = IntelN100Gen12MeshFetch<Model>;
	Mesh::Workspace work;
	Mesh::Result out;
	Model vm;
	assert(vm.views.Build(words.data(), words.size()));
	auto run = [&](size_t count = 23868, Mesh::CheckDiagnostic* diagnostic = NULL) {
		vm.reads = 0;
		Model::ClientRange cmd = {110,0xeffeffec2000,131072,0xeffeffec2000,count*4,0};
		bool ok = Mesh::Check(vm, 11, words.data(), count, 0xeffeffffe100, cmd, work, out,
			NULL, 0, diagnostic);
		if (!ok)
			assert(!out.indexed && !out.direct && !out.indexBytes && !out.end);
		return ok;
	};
	Mesh::CheckDiagnostic diagnostic = {};
	assert(run(23868, &diagnostic) && diagnostic.phase == Mesh::kCheckSuccess
		&& diagnostic.location == Mesh::kCheckLocationNone
		&& out.indexed == 895 && out.direct == 3 && out.end == 22407);
	assert(vm.reads == 2 && out.frozenBytes == 192);
	assert(out.indexBytes == (2778 * 3 - 18) * 2);
	// Walk both the live and frozen model with a join immediately after
	// the scratch write. Preserve the original mesh end and source bounds.
	words.insert(words.begin() + 22413, 0);
	assert(run(words.size()) && out.end == 22407 && out.indexed == 895 && out.direct == 3);
	assert(vm.reads == 2 && out.frozenBytes == 192);
	for (uint32_t bad : {1u, 0x680b0000u, 0x05000000u}) {
		words[22413] = bad;
		assert(!run(words.size(), &diagnostic) && vm.reads == 0
			&& diagnostic.dwordOffset == 22407 && diagnostic.phase == Mesh::kCheckInitialWalk);
	}
	words.erase(words.begin() + 22413);
	assert(run());
	printf("PASS %zu indexed + %zu direct, %zu modeled index bytes, flush DW%zu\n",
		out.indexed, out.direct, out.indexBytes, out.end);
	// A batch boundary can leave MI_NOOPs between the rectangle and
	// its primitive. They must preserve pending state in both walks.
	assert(words[481] == 0x79000002 && words[485] == 0x7b000808);
	words.insert(words.begin() + 485, 2, 0);
	IntelN100Gen12MeshRaster::Report raster;
	auto inspect = [&]() {
		return IntelN100Gen12MeshRaster::Inspect(words.data(), words.size(),
			0xeffeffffe100, 22409, raster);
	};
	assert(run(words.size()) && out.end == 22409 && out.indexed == 895 && out.direct == 3);
	assert(inspect() && raster.indexed == 895 && raster.direct == 3);
	for (auto bad : {1u, 0x680b0000u, 0x05000000u}) {
		words[486] = bad;
		diagnostic = {};
		assert(!run(words.size(), &diagnostic) && !vm.reads);
		assert(diagnostic.phase == Mesh::kCheckInitialWalk
			&& diagnostic.location == Mesh::kCheckLocationPacket
			&& diagnostic.dwordOffset == 486 && diagnostic.packet == bad
			&& diagnostic.detail == Mesh::kDetailPendingRectangle);
		assert(!inspect() && !raster.end);
	}
	words.erase(words.begin() + 485, words.begin() + 487);
	assert(run(22419));
	diagnostic = {};
	assert(!run(22418, &diagnostic)
		&& diagnostic.phase == Mesh::kCheckInitialWalk
		&& diagnostic.location == Mesh::kCheckLocationPacket
		&& diagnostic.dwordOffset < 22418
		&& diagnostic.packet == words[diagnostic.dwordOffset]);
	bool sawEnd = false;
	for (size_t limit = 22407; limit >= 22400 && !sawEnd; --limit) {
		diagnostic = {};
		if (!run(limit, &diagnostic) && diagnostic.phase == Mesh::kCheckInitialWalk
				&& diagnostic.location == Mesh::kCheckLocationEnd) {
			assert(diagnostic.dwordOffset == limit && diagnostic.packet == 0);
			sawEnd = true;
		}
	}
	assert(sawEnd);
	vm.index = 1;
	assert(run());
	vm.index = 65534;
	assert(!run());
	vm.index = 65535;
	assert(!run());
	vm.index = 0;
	vm.mismatch = true;
	assert(!run());
	vm.mismatch = false;
	vm.mixed = true;
	vm.index = 65534;
	assert(!run());
	vm.index = 65535;
	assert(run());
	vm.index = 0;
	vm.mixed = false;
	const auto lo = words[286];
	words[286] = 0xffec2000;
	assert(!run());
	words[286] = lo;
	words[491] = words[492] = 0xffffffff;
	assert(!run());
	words[491] = words[492] = 0;
	vm.change = 2;
	assert(!run(words.size(), &diagnostic)
		&& diagnostic.phase == Mesh::kCheckIndexFreeze
		&& diagnostic.detail == Mesh::kDetailIndexIdentity);
	vm.change = 9999;
	vm.expire = 2;
	assert(!run());
	vm.expire = 9999;
	vm.writable = false;
	assert(!run(words.size(), &diagnostic)
		&& diagnostic.phase == Mesh::kCheckScratchRange);
	vm.writable = true;
	for (auto& b : vm.binds) {
		if (!b.id || b.id == 29 || b.id == 2 || b.id == 81 || b.id == 3 || b.id == 5)
			continue;
		const auto size = b.size;
		b.size = 0;
		assert(!run());
		b.size = size;
	}
	// Suppress writes while retaining LESS. Disabling the depth test
	// instead must still fail, with either depth-write mask.
	assert(words[436] == 0x53);
	words[436] = 0x52;
	assert(run());
	words[436] = 0x50;
	assert(!run());
	words[436] = 0x51;
	assert(!run());
	words[436] = 0x53;
	for (unsigned i : {278, 285, 301, 307, 315, 362, 366, 390, 398, 457, 486, 489,
		13860, 14044, 14134, 21411, 21953, 22408}) {
		words[i] ^= 1;
		assert(!run());
		words[i] ^= 1;
	}
	assert(run());
	vm.model = true;
	assert(run() && vm.spans.size() == 898 && vm.reads == 2);
	size_t end = 0;
	for (const auto& span : vm.spans) {
		assert(span.offset == end);
		end += span.requestedBytes;
	}
	assert(end == 149280);
	puts("PASS modeled fan and strip prefixes, 898 contiguous spans covering 149280 bytes");
	using History = IntelN100Gen12FrameHistory;
	History::Run::Record quads[6];
	History::Composite c;
	auto suffix = [&](size_t n, size_t capacity = 6) {
		bool ok = History::EndDepthMesh(words.data(), n, 0xeffeffffe100, out.end,
			quads, capacity, c);
		assert(ok || (!c.quads && !c.warp && !c.post));
		return ok;
	};
	assert(suffix(words.size()) && c.warp == 22842 && c.post == 23486 && c.quads == 6);
	assert(c.ui.depthClear == 23058 && c.ui.colorClear == 23274);
	assert(c.warpClear == 22622 && c.indexBuffer == 23552);
	const unsigned draws[] = {23589, 23668, 23710, 23748, 23790, 23832};
	for (unsigned j = 0; j < 6; ++j)
		assert(quads[j].drawWord == draws[j]);
	// A batch boundary can insert a zero MI_NOOP between null setup
	// and the required scratch write. Preserve the write and its operands.
	for (size_t at : {22616, 22653}) {
		words.insert(words.begin() + at, 0);
		assert(suffix(words.size()));
		assert(c.quads == 6 && quads[5].drawWord == draws[5] + 1);
		words[at] = 1;
		assert(!suffix(words.size()));
		words[at] = 0;
		words[at + 2] ^= 1;
		assert(!suffix(words.size()));
		words[at + 2] ^= 1;
		words.insert(words.begin() + at, 0);
		assert(!suffix(words.size()));
		words.erase(words.begin() + at, words.begin() + at + 2);
	}
	assert(suffix(words.size()));
	assert(!suffix(words.size(), 5));
	for (size_t n = out.end; n < words.size(); ++n)
		assert(!suffix(n));
	for (unsigned i : {22414, 22660, 22823, 22844, 22859, 23066, 23312, 23467,
		23488, 23553, 23591, 23626, 23834, 23843, 23849, 23855, 23861, 23866, 23867}) {
		words[i] ^= 1;
		assert(!suffix(words.size()));
		words[i] ^= 1;
	}
	auto frame = [&]() {
		vm.reads = 0;
		Model::ClientRange cmd = {110,0xeffeffec2000,131072,0xeffeffec2000,words.size()*4,0};
		Mesh::Result result;
		return Mesh::Check(vm, 11, words.data(), words.size(), 0xeffeffffe100, cmd,
			work, result, quads, 6);
	};
	// An earlier join moves otherwise even packet starts to odd offsets.
	// Retain the original terminal padding and prove every flush operand.
	for (size_t site : {23496, 23501, 23552, 23842, 23848, 23854, 23860}) {
		const size_t shift = (site & 1) ? 0 : 1;
		if (shift)
			words.insert(words.begin() + 22653, 0);
		const size_t at = site + shift;
		words.insert(words.begin() + at, 0);
		assert(suffix(words.size()) && c.quads == 6);
		assert(c.indexBuffer == 23552 + shift + (site <= 23552));
		assert(quads[5].drawWord == draws[5] + shift + (site < draws[5]));
		assert(frame());
		words[at] = 1;
		assert(!suffix(words.size()));
		words[at] = 0;
		words[at + 2] ^= 1;
		assert(!suffix(words.size()));
		words[at + 2] ^= 1;
		words.insert(words.begin() + at, 0);
		assert(!suffix(words.size()));
		words.erase(words.begin() + at, words.begin() + at + 2);
		if (shift)
			words.erase(words.begin() + 22653);
	}
	// Keep planning and relocated-image checks on the same boundaries.
	for (size_t at : {22439, 22445, 22451, 23599}) {
		words.insert(words.begin() + at, 0);
		assert(suffix(words.size()) && frame());
		words[at] = 1;
		assert(!frame() && !work.bindings.committed && !work.sources.used);
		words[at] = 0;
		words.insert(words.begin() + at, 0);
		assert(!frame());
		words.erase(words.begin() + at, words.begin() + at + 2);
	}
	// Align complete state packets in both full-screen draws. A prior
	// null-setup join can change the parity of the second boundary.
	for (size_t site : {22726, 22774, 22793, 22815, 22821, 23370, 23418, 23437, 23459, 23465}) {
		const size_t shift = (site & 1) ? 0 : 1;
		if (shift)
			words.insert(words.begin() + 22653, 0);
		const size_t at = site + shift;
		words.insert(words.begin() + at, 0);
		assert(suffix(words.size()));
		assert(c.warp == 22842 + shift + (site < 22842));
		assert(c.post == 23487 + shift && quads[5].drawWord == draws[5] + shift + 1);
		assert(frame());
		for (unsigned bit = 0; bit < 32; ++bit) {
			words[at] = 1u << bit;
			assert(!suffix(words.size()));
		}
		words[at] = 0;
		words.insert(words.begin() + at, 0);
		assert(!suffix(words.size()));
		words.erase(words.begin() + at, words.begin() + at + 2);
		if (shift)
			words.erase(words.begin() + 22653);
	}
	assert(suffix(words.size()));
	assert(frame());
	assert(work.sources.packets == 428 && work.sources.used == 420
		&& work.sources.bytes == 280400 && vm.reads == 1705);
	const auto& bindings = work.bindings;
	assert(bindings.committed == 910 && bindings.tableCount == 640
		&& bindings.samplerCount == 231 && bindings.surfaceCount == 410);
	const auto& light = bindings.draws[1];
	assert(light.word == 485 && light.vertex == 1 && light.pixel == 2);
	assert(bindings.tables[light.pixel].count == 5
		&& bindings.samplers[light.sampler].count == 2);
	const auto& sky = bindings.draws[369];
	assert(sky.word == 13913 && bindings.draws[370].vertex == sky.vertex
		&& bindings.draws[370].pixel != sky.pixel);
	assert(bindings.draws[372].word == 14113
		&& bindings.draws[372].pixel == bindings.draws[373].pixel
		&& bindings.draws[372].sampler == bindings.draws[373].sampler);
	if (argc == 3) {
		FILE* log = fopen(argv[2], "w");
		assert(log);
		for (size_t j = 0; j < bindings.committed; ++j) {
			const auto& draw = bindings.draws[j];
			fprintf(log, "%u 0x%x 0x%x\n", unsigned(draw.word),
				draw.vertex == bindings.None ? 0 : draw.vertex * 32, draw.pixel * 32);
		}
		assert(!fclose(log));
	}
	puts("PASS 910 draws, 640 binding tables, 231 sampler blocks and 410 modeled surfaces");
	puts("PASS 428 constant packets, 420 frozen vertex, constant and RAW spans, 280400 modeled bytes");
	size_t cursor = 0;
	for (size_t i = 0; i < work.sources.used; ++i) {
		const auto& a = work.sources.spans[i];
		assert(a.offset == cursor && a.bytes <= work.sources.bytes - cursor);
		for (size_t j = 0; j < a.bytes; ++j)
			assert(work.sources.data[cursor++] == uint8_t(a.handle + ((a.address + j) >> 5)));
	}
	assert(cursor == work.sources.bytes);
	CheckRelocation(work.sources);
	using Packets = IntelN100Gen12MeshInputPackets;
	static IntelN100Gen12MeshRelocation inputMap;
	const size_t inputBytes = Packets::Required(work);
	std::vector<uint8_t> data(inputBytes);
	auto primary = words;
	const uint64_t base = 0x560000000ULL;
	assert(Packets::Pack(work, primary.data(), primary.size(), base, data.data(), data.size(), inputMap));
	auto verifyInputs = [&]() {
		return Packets::Verify(work, words.data(), primary.data(), primary.size(),
			base, data.data(), data.size(), inputMap);
	};
	assert(verifyInputs());
	assert(!Packets::Verify(work, words.data(), primary.data(), primary.size(),
		base, data.data(), data.size() - 1, inputMap));
	assert(!Packets::Verify(work, words.data(), primary.data(), primary.size() - 1,
		base, data.data(), data.size(), inputMap));
	assert(!Packets::Verify(work, words.data(), primary.data(), primary.size(),
		base + 4096, data.data(), data.size(), inputMap));
	// Header, pitch, bounds, disabled push slot, alignment, draw and overlay.
	for (size_t i : {51, 52, 55, 57, 285, 288, 455, 462, 464, 465, 469, 471, 487,
			13892 + 9, 22425, 23498, 23554, 23556, 23601, 23809, 23811 + 9}) {
		primary[i] ^= 1;
		assert(!verifyInputs());
		primary[i] ^= 1;
	}
	// Another aligned VS view in the same merged span, a push that would
	// enter the overlay, and a stage with more than 64 units.
	const auto pushed = primary[471];
	primary[471] = primary[509];
	assert(primary[471] != pushed && !verifyInputs());
	primary[471] = uint32_t(base + IntelN100Gen12MeshRelocation::Required(work.sources));
	assert(!verifyInputs());
	primary[471] = pushed;
	primary[464] = 0x400002;
	assert(!verifyInputs());
	primary[464] = words[464];
	for (size_t i : {53, 57, 286, 453, 469, 471, 13892 + 9, 23498, 23554}) {
		const uint64_t ptr = primary[i] | (uint64_t(primary[i+1]) << 32);
		assert(ptr >= base && ptr - base < data.size());
		data[ptr - base] ^= 1;
		assert(!verifyInputs());
		data[ptr - base] ^= 1;
	}
	// Even bytes outside the pushed prefix remain in the RAW view.
	const uint64_t raw = primary[471] | (uint64_t(primary[472]) << 32);
	data[raw - base + 1023] ^= 1;
	assert(!verifyInputs());
	data[raw - base + 1023] ^= 1;
	assert(verifyInputs());
	puts("PASS frozen input bytes, exact owner addresses, push policy and negative controls");
	// Independently match every address and length against the frozen inputs.
	size_t references = 0;
	for (size_t i = 35; i < words.size();) {
		const auto h = words[i];
		auto verify = [&](size_t j, size_t bytes, bool bounds) {
			++references;
			const auto src = (words[j] | uint64_t(words[j + 1]) << 32) & 0xffffffffffffULL;
			const auto dst = primary[j] | uint64_t(primary[j + 1]) << 32;
			assert(dst >= base && !(dst % 4) && dst - base < inputBytes && bytes
				&& bytes <= inputBytes - (dst - base));
			if (bounds)
				assert(bytes <= words[j + 2]);
			const auto* copy = data.data() + (dst - base);
			if (i >= work.composite.vertexBuffer && bounds) {
				const bool vb = h == 0x78080003;
				assert(bytes == (vb ? 64 : 24)
					&& !memcmp(copy, vb ? work.overlayVertices : work.overlayIndices, bytes));
			} else if (h == 0x780a0003) {
				size_t k = 0;
				while (k < work.used && work.prefixes[k].address != src)
					++k;
				assert(k < work.used && bytes == work.prefixes[k].bytes
					&& !memcmp(copy, work.indices + work.prefixes[k].offset, bytes));
			} else {
				assert((src & 255) == (dst & 255));
				size_t k = 0;
				for (; k < work.sources.used; ++k) {
					const auto& a = work.sources.spans[k];
					if (src >= a.address && src - a.address < a.bytes) {
						assert(bytes <= a.bytes - (src - a.address)
							&& !memcmp(copy, work.sources.data + a.offset + (src - a.address), bytes));
						break;
					}
				}
				assert(k < work.sources.used);
			}
			primary[j] = words[j];
			primary[j + 1] = words[j + 1];
			if (bounds)
				primary[j + 2] = words[j + 2];
		};
		if (h == 0x78080003 || h == 0x780a0003 || h == 0x78080007) {
			verify(i + 2, primary[i + 4], true);
			if (h == 0x78080007)
				verify(i + 6, primary[i + 8], true);
		}
		if (h == 0x78150409 || h == 0x78170409) {
			if (words[i + 2] & 65535)
				verify(i + 7, (words[i + 2] & 65535) * 32, false);
			verify(i + 9, (words[i + 2] >> 16) * 32, false);
		}
		i += !h || h == 0x680b0000 || h == 0x05000000 ? 1 : 2 + (h & 255);
	}
	assert(primary == words && references == 1263);
	printf("PASS %zu input packet references in %zu private bytes\n", references, inputBytes);
	auto pack = [&](size_t size) {
		return Packets::Pack(work, primary.data(), primary.size(), base, data.data(), size, inputMap);
	};
	assert(!pack(inputBytes - 1));
	for (unsigned j : {53, 286, 453, 469, 23554, 23601, 23809}) {
		primary = words;
		primary[j] = primary[j + 1] = 0;
		assert(!pack(inputBytes));
	}
	const auto clear = words[53];
	words[53] = 0;
	assert(!frame() && !work.sources.bytes);
	words[53] = clear;
	assert(frame());
	// The indirect slot ends at offset 0x20040. Check the exact allocation
	// boundary and reject the very same descriptor when one byte is missing.
	for (auto& b : vm.binds) {
		if (b.id != 81)
			continue;
		const auto saved = b.size;
		b.size = 0x20040;
		assert(frame());
		--b.size;
		assert(!frame() && !bindings.committed && !work.sources.bytes);
		b.size = saved;
	}
	vm.wrongView = true;
	assert(!frame() && !bindings.committed && !work.sources.bytes);
	vm.wrongView = false;
	for (uint64_t address : {0x3c0044000ULL, 0x100050000ULL, 0xc0050000ULL,
			0xffffeffeffec2000ULL, 0xffffeffefe9fff00ULL, 0xffffeffefe801001ULL}) {
		vm.uniformAddress = address;
		assert(!frame() && !bindings.committed && !work.sources.bytes);
	}
	// Four adjacent push starts fall in this view. Each byte is copied once.
	vm.uniformAddress = 0;
	assert(frame());
	// A single aligned, readable but different view cannot substitute for slot 3.
	const auto original = vm.views.bases[1];
	vm.views.bases[1] += 256;
	assert(!frame() && !bindings.committed && !work.sources.bytes);
	vm.views.bases[1] = original;
	assert(frame());
	unsigned covering = 0;
	for (size_t k = 0; k < work.sources.used; ++k) {
		const auto& a = work.sources.spans[k];
		if (a.handle == 81 && a.address < 0xeffefe800400ULL) {
			assert(a.address == 0xeffefe800000ULL && a.bytes == 104448);
			++covering;
		}
	}
	assert(covering == 1);
	vm.uniformAddress = 0;
	puts("PASS merged VS views, descriptor alias, type, allocation bounds and alignment");
	for (auto& b : vm.binds) {
		if (b.id != 29 && b.id != 2 && b.id != 81 && b.id != 3 && b.id != 5)
			continue;
		const auto size = b.size;
		b.size = 0;
		assert(!frame());
		b.size = size;
	}
	for (unsigned i : {462, 13892}) {
		uint32_t saved[11];
		memcpy(saved, words.data() + i, sizeof(saved));
		memset(words.data() + i, 0, sizeof(saved));
		assert(!frame());
		memcpy(words.data() + i, saved, sizeof(saved));
	}
	assert(frame() && bindings.committed == 910);
	words[22859] ^= 1;
	assert(!frame() && !bindings.committed);
	words[22859] ^= 1;
	vm.expire = 1705;
	assert(!frame() && vm.reads == 1705 && !bindings.committed);
	vm.expire = 9999;
	const auto savedSampler = words[478];
	words[478] = 0xd0200;
	assert(!frame() && !bindings.committed);
	words[478] = words[13906];
	assert(!frame() && !bindings.committed);
	words[478] = savedSampler;
	vm.change = 1705;
	assert(!frame() && !bindings.committed);
	vm.change = 9999;
	for (uint32_t invalid : {0x40000001u, 0x40200000u, 0x40u}) {
		vm.surface = invalid;
		assert(!frame() && !bindings.committed);
	}
	vm.surface = 0x40000000;
	for (unsigned i : {13903, 13905, 13907}) {
		auto header = words[i], value = words[i + 1];
		words[i] = words[i + 1] = 0;
		assert(!frame());
		words[i] = header;
		words[i + 1] = value;
	}
	vm.change = 819;
	assert(!frame() && !work.sources.bytes);
	vm.change = 9999;
	for (unsigned i : {463, 469, 471, 13892 + 9, 22821 + 9, 23465 + 9}) {
		words[i] ^= 1;
		assert(!frame());
		words[i] ^= 1;
	}
	auto& plan = work.sources;
	plan.Reset();
	assert(plan.Add(3, 256, 64) && plan.Add(3, 64, 64) && plan.Add(3, 128, 128));
	assert(plan.used == 1 && plan.spans[0].address == 64 && plan.spans[0].bytes == 256);
	assert(plan.Add(4, 320, 32) && !plan.Add(3, 312, 16) && plan.used == 2);
	assert(!plan.Add(3, (UINT64_C(1) << 48) - 32, 64));
	plan.Reset();
	assert(plan.Add(1, 64, plan.MaxBytes) && plan.Add(2, 64 + plan.MaxBytes, 1));
	assert(!plan.Freeze([](const auto&, uint8_t*) { return true; }) && !plan.bytes);
	vm.index = 4;
	assert(!frame());
	vm.index = 0;
	for (unsigned i : {23030, 23283, 23291})
		words[i] -= 0x50000;
	assert(suffix(words.size()) && !frame());
	for (unsigned i : {23030, 23283, 23291})
		words[i] += 0x50000;
	words[23601] += 64;
	assert(!frame());
	words[23601] -= 64;
	assert(frame());
	puts("PASS disjoint world/UI planes, frozen overlay input, alias and changed VB controls");
	words.erase(words.end() - 2);
	assert(suffix(words.size()) && c.quads == 6);
	puts("PASS warp, postprocess, six overlay draws, barriers and batch termination");
	puts("PASS bad state, bounds, late copy mismatch, lease loss and missing bindings");
}
