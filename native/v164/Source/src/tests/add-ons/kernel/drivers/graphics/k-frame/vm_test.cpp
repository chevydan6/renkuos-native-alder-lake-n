// SPDX-License-Identifier: MIT
#include "../intel_n100_fake_vm_backend.h"
#include "IntelN100Gen12FramePlanes.h"
#include "IntelN100Gen12FrameUniforms.h"
#include <assert.h>
#include <stdio.h>
#include <memory>
#include <vector>

using Inputs = IntelN100Gen12FrameInputs<IntelN100ClientVm>;
int main(int argc, char** argv)
{
	assert(argc==2);
	std::vector<uint32_t> commands(24046);
	FILE* f = fopen(argv[1],"rb");
	assert(f && fread(commands.data(),4,commands.size(),f)==commands.size());
	fclose(f);
	auto out = std::make_unique<Inputs::Output>();
	auto backend = std::make_unique<SizedFakeVmBackend<2562>>();
	IntelN100ClientVm vm;
	assert(vm.Initialize(backend->Backend(), IntelN100DirectoryUncached));
	// Logged K binds, synthetic contents.
	auto& pages = backend->backingPages;
	assert(vm.Bind(2,pages[0],0x3c0000000,2097152,3,false));
	assert(vm.Bind(7,pages[512],0xeffeffffe000,8192,3,true));
	assert(vm.Bind(22,pages[514],0xeffeffc00000,1048576,3,true));
	assert(vm.Bind(29,pages[770],0xeffeff600000,1048576,3,false));
	assert(vm.Bind(104,pages[1026],0xeffefde00000,2097152,3,false));
	assert(vm.Bind(5,pages[1538],0xc0000000,2097152,3,false));
	assert(vm.Bind(3,pages[2050],0x100000000,2097152,3,false));
	uint64_t root=0, lease=0;
	assert(vm.AcquireRoot(root,lease));
	auto run = [&](uint64_t token) {
		return Inputs::Capture(vm,token,commands.data(),commands.size(),
			0xeffeffffe100,*out);
	};
	uint32_t ib[]={0,1,2,0,2,3};
	memcpy(pages[770]+128,ib,sizeof(ib));
	pages[1026][0]=42;
	assert(!run(lease+1));
	assert(run(lease) && out->committed==596);
	using Planes = IntelN100Gen12FramePlanes<IntelN100ClientVm>;
	auto relocated = std::make_unique<Planes::Workspace>();
	const auto original = commands;
	auto relocate = [&](uint64_t token, Planes::Slot first, Planes::Slot second) {
		Planes::Slot slots[] = {first, second};
		bool ok = Planes::Relocate(vm, token, commands.data(), commands.size(),
			0xeffeffffe100, slots, *relocated);
		assert(relocated->committed == (ok ? commands.size() : 0));
		return ok;
	};
	const Planes::Slot first = {0xfffc0000, 0x50000}, second = {0x100010000, 0x50000};
	assert(relocate(lease, first, second));
	auto expected = original;
	for (unsigned pos : {213, 250, 258, 903, 1156, 1164}) {
		const uint64_t addr = (pos < 900 ? first : second).base
			+ (pos == 258 || pos == 1164 ? 0x40000 : 0);
		expected[pos] = uint32_t(addr);
		expected[pos + 1] = uint32_t(addr >> 32);
	}
	assert(commands == original);
	assert(!memcmp(expected.data(), relocated->words, expected.size() * 4));
	assert(!relocate(lease + 1, first, second));
	assert(!relocate(lease, first, first));
	assert(!relocate(lease, first, {second.base - 65536, second.bytes}));
	assert(!relocate(lease, {first.base, first.bytes - 1}, second));
	assert(!relocate(lease, first, {second.base, second.bytes - 1}));
	assert(!relocate(lease, first, {second.base + 4096, second.bytes}));
	assert(!relocate(lease, first, {0x7ffffffc0000, second.bytes}));
	assert(!relocate(lease, first, {second.base, UINT64_MAX}));
	assert(relocate(lease, first, {0x7ffffffb0000, second.bytes}));
	for (unsigned pos : {213, 250, 258, 903, 1156, 1164}) {
		commands[pos] ^= 65536;
		assert(!relocate(lease, first, second));
		commands[pos] ^= 65536;
	}
	puts("PASS host D32/S8 relocation, both passes, six address pairs, 4 GiB carry");
	assert(out->constants[0].data[0]==42 && out->bounds.maximum==3);
	pages[1026][0]=68;
	pages[770][128]=4;
	assert(out->constants[0].data[0]==42 && out->index.data[0]==0);
	assert(!run(lease) && !out->committed);
	pages[770][128]=0;
	assert(run(lease) && out->constants[0].data[0]==68);
	// These are artificial descriptor bytes, never a GPU submission.
	using Tables = IntelN100Gen12FrameTables<IntelN100ClientVm>;
	auto tables = std::make_unique<Tables::Output>();
	const auto store = [&](size_t base, uint32_t offset, uint32_t value) {
		memcpy(pages[base+offset/4096]+offset%4096,&value,4);
	};
	const auto capture = [&]() {
		bool ok=Tables::Capture(vm,lease,commands.data(),commands.size(),
			0xeffeffffe100,*tables);
		assert(tables->committed==(ok ? 596 : 0));
		return ok;
	};
	const uint32_t surface=0x3ffc0000;
	for (size_t i=0;i<596;++i) {
		const auto& r=out->records[i];
		for (unsigned j=0;j<2;++j)
			store(1538,0x40000+r.vsTable+j*4,surface+j*64);
		for (unsigned j=0;j<3;++j)
			store(1538,0x40000+r.psTable+j*4,surface+128+j*64);
		store(0,r.sampler,0x50100000);
		store(0,r.sampler+8,0x8000);
	}
	assert(capture());
	assert(tables->surfacesUsed==5 && tables->materialsUsed==2);
	assert(tables->materialIndex[0]==0 && tables->materialIndex[595]==1);
	assert(tables->surfaces[0].range.handle==3);
	// K's 2 MiB dynamic allocation also fits these smaller SBA extents.
	// Only the declared heap may supply the sampler and its border color.
	const size_t dynamicSizeWord = 26; // STATE_BASE_ADDRESS at DW13, field DW13.
	const uint32_t originalSize = commands[dynamicSizeWord];
	assert(originalSize == 0xfffff001);
	commands[dynamicSizeWord] = originalSize & ~1u;
	assert(!capture());
	commands[dynamicSizeWord] = 1;
	assert(!capture());
	commands[dynamicSizeWord] = 0x5c001; // Both sampler offsets exceed the extent.
	assert(!capture());
	commands[dynamicSizeWord] = 0x5d001;
	const size_t samplerWord = 1428;
	assert(commands[samplerWord] == 0x5c880);
	for (uint32_t offset : {0x5cfe0u, 0x5d000u}) {
		store(0, offset, 0x50100000);
		store(0, offset + 8, 0x8000);
		commands[samplerWord] = offset;
		assert(capture() == (offset < 0x5d000));
	}
	commands[samplerWord] = 0x5c880;
	store(0, 0x5c5e8, 0x5cfc0); // Last aligned border within the heap.
	assert(capture());
	store(0, 0x5c5e8, 0x5d000);
	assert(!capture());
	commands[dynamicSizeWord] = originalSize;
	assert(capture());
	store(0, 0x5c5e8, 0x8000);
	for (uint32_t bad: {surface+1,surface+2097152,0xffffffffu}) {
		store(1538,0x400a0,bad);
		assert(!capture());
	}
	store(1538,0x400a0,surface);
	store(0,0x5c5e8,0x200000);
	assert(!capture());
	store(0,0x5c5e8,0x8000);
	store(0,0x5c880,0);
	assert(!capture());
	store(0,0x5c880,0x50100000);
	assert(capture());
	// L's RAW descriptors each alias the first 32 bytes of a direct VS
	// constant. Preserve all overlaps in one immutable snapshot.
	using Uniforms = IntelN100Gen12FrameUniforms<IntelN100ClientVm>;
	auto uniforms = std::make_unique<Uniforms::Output>();
	auto gather = [&](uint64_t token) {
		bool ok = Uniforms::Capture(vm, token, commands.data(), commands.size(),
			0xeffeffffe100, *uniforms);
		assert(uniforms->committed == (ok ? 596 : 0));
		return ok;
	};
	assert(!gather(lease));
	for (size_t i = 0; i < 596; ++i) {
		const uint32_t offset = 4096 + i * 64;
		store(1538, 0x40004 + out->records[i].vsTable, surface + offset);
		const uint32_t raw[16] = {0x87fd4000, 0x60000000, 0x7007f,
			0, 0, 0, 0, 0, uint32_t(0xfde00000 + i * 256), 0xffffeffe, 0, 1024};
		memcpy(pages[2050 + offset / 4096] + offset % 4096, raw, 64);
	}
	const size_t end = 595 * 256 + 1024 - 1;
	auto& last = pages[1026 + end / 4096][end % 4096];
	last = 173;
	assert(gather(lease) && uniforms->range.requestedBytes == end + 1);
	last = 0;
	assert(uniforms->bytes[end] == 173 && uniforms->bytes[0] == 68);
	store(2050, 4096 + 595 * 64 + 32, 0xfde00000);
	assert(!gather(lease));
	store(2050, 4096 + 595 * 64 + 32, 0xfde00000 + 595 * 256);
	assert(gather(lease) && uniforms->bytes[end] == 0);
	assert(!gather(lease + 1));
	printf("PASS modeled overlapping RAW snapshot %zu bytes\n", end + 1);
	assert(vm.ReleaseRoot(lease,true));
	assert(vm.Unbind(3,false));
	assert(vm.AcquireRoot(root,lease));
	assert(!capture());
	assert(vm.ReleaseRoot(lease,true));
	printf("PASS modeled indirect tables for 596 draws, 2 materials, 5 surfaces, %zu B heap\n",
		sizeof(Tables::Output));
	assert(!run(lease) && !out->committed);
	for (unsigned handle: {5,104,29,22,7,2})
		assert(vm.Unbind(handle,false));
	assert(vm.Release());
	assert(!backend->PinnedCount() && backend->pinCalls==backend->unpinCalls);
	assert(backend->tableAllocations==backend->tableFrees);
	printf("PASS IntelN100ClientVm modeled backing %u pins/unpins, %u tables retired\n",
		backend->pinCalls,backend->tableFrees);
}
