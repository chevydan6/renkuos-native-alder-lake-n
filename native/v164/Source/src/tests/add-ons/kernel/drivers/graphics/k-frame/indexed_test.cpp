// SPDX-License-Identifier: MIT
#include "IntelN100Gen12IndexedRun.h"
#include <assert.h>
#include <stdio.h>
#include <vector>
using Run = IntelN100Gen12IndexedRun;
int main(int argc, char** argv) {
    assert(argc == 2);
    FILE* f = fopen(argv[1], "rb");
    assert(f);
    std::vector<uint32_t> w(24046);
    assert(fread(w.data(),4,w.size(),f)==w.size() && fgetc(f)==EOF);
    fclose(f);
    std::vector<Run::Record> records(Run::MaxRecords);
    size_t count = 0;
    auto parse = [&](size_t end, size_t cap) {
        return Run::Parse(w.data(), end, 1361, records.data(), cap, count);
    };
    assert(parse(24021,596) && count==596);
    for (size_t i=0;i<count;++i) {
        auto& r=records[i];
        assert(r.vs==UINT64_C(0xeffefde00000)+256*i);
        assert(r.ps>=UINT64_C(0x3c0000000) && r.ps<=UINT64_C(0x3c0200000)-32);
        assert(r.vsTable<0x10000 && r.psTable==(i?0x100:0xc0));
        assert(r.sampler==(i?0x5c880:0x5c5e0));
        assert(w[r.drawWord]==0x7b000808);
        assert(w[r.vsAddressWord]==uint32_t(r.vs) && w[r.psAddressWord]==uint32_t(r.ps));
    }
    assert(!parse(24021,595) && !count);
    assert(!parse(24022,596) && !count);
    for(size_t i=1361;i<1403;i++)
        assert(!parse(i,596) && !count);
    for (unsigned i: {1361,1362,1363,1370,1371,1372,1381,1384,1385,1388,1391,1393,1395,2043,24020}) {
        w[i]^=(i==1371 ? 0x10000 : 1);
        assert(!parse(24021,596) && !count);
        w[i]^=(i==1371 ? 0x10000 : 1);
    }
    assert(parse(24021,596) && count==596);
    for (unsigned i: {1384,1388}) {
        for (unsigned bit=16;bit<32;++bit) {
            w[i]^=1u<<bit;
            assert(!parse(24021,596) && !count);
            w[i]^=1u<<bit;
        }
    }
    for (unsigned i: {1385,1427}) {
        w.insert(w.begin()+i,0);
        assert(parse(24022,596) && count==596);
        assert(records[0].sampler==0x5c5e0 && records[1].sampler==0x5c880);
        w.erase(w.begin()+i);
    }
    assert(parse(24021,596) && count==596);
    printf("PASS %zu indexed draws, %zu bytes heap, first DW%u last DW%u\n",count,records.size()*sizeof(records[0]),records[0].drawWord,records[count-1].drawWord);
}
