// SPDX-License-Identifier: MIT
#include "IntelN100Gen12MeshSamplers.h"
#include <cassert>
#include <cstdio>
#include <string>
#include <fstream>
#include <map>
#include <array>
using M = IntelN100Gen12MeshSamplers;
using Block = std::array<uint8_t,32>;
static void check(Block b, size_t n, M::Mode mode)
{
	M::Report report;
	const unsigned count = mode == M::Lightmap ? 2 : 1;
	const unsigned source = 0x482c0 + 16;
	assert(M::Decode(b.data(), n, mode, source, report) && report.count == count);
	for (unsigned i=0; i<count; ++i)
		assert(report.states[i].borderColorOffset == source-16);
	assert(!M::Decode(b.data(), n, mode, source-1, report) && !report.count);
	assert(!M::Decode(b.data(), n, mode == M::Pixel ? M::Normalized : M::Pixel, source, report));
	assert(!M::Decode(b.data(), n, mode == M::Lightmap ? M::Normalized : M::Lightmap, source, report));
	assert(!M::Decode(b.data(), n-1, mode, source, report));
	assert(!M::Decode(nullptr, n, mode, source, report));
	uint32_t offsets[2] = {64,128};
	Block dst, sentinel;
	sentinel.fill(0x55);
	dst = sentinel;
	const unsigned limit = offsets[count-1]+16;
	assert(!M::Relocate(b.data(), n, mode, source, offsets, limit-1, dst.data(), n));
	assert(!M::Relocate(b.data(), n, mode, source-1, offsets, limit, dst.data(), n));
	assert(!M::Relocate(b.data(), n, mode, source, offsets, limit, dst.data(), n-1));
	assert(!M::Relocate(b.data(), n, mode, source, nullptr, limit, dst.data(), n));
	assert(!M::Relocate(b.data(), n, mode, source, offsets, limit, nullptr, n));
	assert(!M::Relocate(b.data(), 33, mode, source, offsets, limit, dst.data(), 33));
	for (unsigned i=0; i<count; ++i) {
		offsets[i]++;
		assert(!M::Relocate(b.data(), n, mode, source, offsets, 4096, dst.data(), n));
		offsets[i]--;
		for (unsigned bit : {31u,68u,106u,115u}) {
			auto bad = b;
			bad[i*16+bit/8] ^= 1u << (bit%8);
			assert(!M::Decode(bad.data(), n, mode, source, report) && !report.count);
			assert(!M::Relocate(bad.data(), n, mode, source, offsets, limit, dst.data(), n));
		}
	}
	assert(dst == sentinel);
	assert(M::Relocate(b.data(), n, mode, source, offsets, limit, dst.data(), dst.size()));
	assert(M::Decode(dst.data(), n, mode, limit, report));
	for (unsigned i=0; i<count; ++i) {
		assert(report.states[i].borderColorOffset == offsets[i]);
		assert(!memcmp(&b[i*16],&dst[i*16],8));
		assert(!memcmp(&b[i*16+12],&dst[i*16+12],4));
	}
	for (size_t i=n;i<dst.size();++i) assert(dst[i]==sentinel[i]);
	assert(M::Relocate(b.data(), n, mode, source, offsets, limit, b.data(), n));
	assert(!memcmp(b.data(),dst.data(),n));
}
int main(int argc,char** argv)
{
	assert(argc==3);
	uint32_t w[23868];
	auto f=fopen(argv[2],"rb");
	assert(f && fread(w,1,sizeof w,f)==sizeof w && fgetc(f)==EOF);
	fclose(f);
	std::map<unsigned,M::Mode> modes;
	unsigned fs=0;
	for (unsigned i=35;i<23868;) {
		unsigned h=w[i];
		if(h==0x7820000a) fs=w[i+1];
		if(h==0x782f0000)
			modes[i]=fs==0x3040 ? M::Lightmap : fs==0x5040 || fs==0x55c0 ? M::Pixel : M::Normalized;
		i+=!h||h==0x680b0000||h==0x05000000 ? 1 : 2+(h&255);
	}
	std::ifstream in(argv[1]);
	bool active=false,done=false;
	unsigned counts[3]={};
	std::string line;
	while(getline(in,line)) {
		if(line.find("mesh_state begin")!=line.npos) active=true;
		if(line.find("mesh_state end records=2834 complete=1")!=line.npos){done=true;break;}
		unsigned index,n;int pos;
		if(!active||sscanf(line.c_str(),"RenkuOS ANV frame_state dword=%u kind=3 handle=2 addr=%*s bytes=%u data=%n",&index,&n,&pos)!=2) continue;
		Block b={};
		assert(n<=32 && line.size()==pos+2*n);
		for(unsigned i=0;i<n;++i)b[i]=uint8_t(std::stoul(line.substr(pos+i*2,2),nullptr,16));
		auto mode=modes.at(index);
		check(b,n,mode);
		++counts[mode];
		modes.erase(index);
	}
	assert(done&&modes.empty()&&counts[M::Normalized]==13&&counts[M::Pixel]==2&&counts[M::Lightmap]==216);
	puts("X passed: 13 normalized, 2 pixel, 216 lightmap pairs, bounds and relocation checks");
}
