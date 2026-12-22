// SPDX-License-Identifier: MIT
#include "IntelN100Gen12FrameInputs.h"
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
	Bind binds[5] = {
		{2,0x3c0000000,2097152}, {7,0xeffeffffe000,8192},
		{22,0xeffeffc00000,1048576}, {29,0xeffeff600000,1048576},
		{104,0xeffefde00000,2097152}
	};
	mutable size_t reads = 0;
	size_t expire = 9999, change = 9999;
	bool writable = true, mismatch = false;
	uint32_t indices[6] = {0,1,2,0,2,3};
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
		if (addr == binds[3].base+128) {
			assert(n == sizeof(indices));
			memcpy(dst,indices,n);
		} else memset(dst,0x5a,n);
		if (++reads == change)
			++r.handle;
		return true;
	}
};

int main(int argc, char** argv)
{
	assert(argc==2);
	using Inputs = IntelN100Gen12FrameInputs<Model>;
	std::vector<Inputs::Output> out(1);
	std::vector<uint32_t> words(24046);
	FILE* f=fopen(argv[1],"rb");
	assert(f && fread(words.data(),4,words.size(),f)==words.size());
	fclose(f);
	Model vm;
	auto run = [&]() {
		vm.reads=0;
		bool ok=Inputs::Capture(vm,11,words.data(),words.size(),0xeffeffffe100,
			out.front());
		assert(out.front().committed==(ok ? 596 : 0));
		return ok;
	};
	assert(run() && vm.reads==1203);
	assert(out[0].bounds.maximum==3 && out[0].bounds.minimum==0);
	assert(out[0].constants[1191].data[31]==0x5a);
	for (auto& b:vm.binds) {
		auto old=b.size;
		b.size=0;
		assert(!run());
		b.size=old;
	}
	vm.indices[5]=4; assert(!run()); vm.indices[5]=3;
	vm.writable=false; assert(!run()); vm.writable=true;
	vm.mismatch=true; assert(!run()); vm.mismatch=false;
	for (size_t edge: {1,10,11,12,1203}) {
		vm.expire=edge; assert(!run()); vm.expire=9999;
		vm.change=edge; assert(!run()); vm.change=9999;
	}
	for (auto i:{695,696,703,704}) {
		words[i]^=1;
		assert(!run());
		words[i]^=1;
	}
	words[1370]=0xffc00000;
	assert(!run());
	words[1370]=0xfde00000;
	assert(run());
	printf("PASS 1203 modeled immutable reads, 4 planes, scratch, %zu B output workspace\n",
		sizeof(Inputs::Output));
}
