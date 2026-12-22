// SPDX-License-Identifier: MIT
#include "IntelN100Gen12MeshRaster.h"
#include <cassert>
#include <cstdio>
#include <vector>

using History = IntelN100Gen12FrameHistory;
using Raster = IntelN100Gen12MeshRaster;
constexpr uint64_t kScratch = 0xeffeffffe100;
constexpr size_t kFlush = 16150;

bool Inspect(const std::vector<uint32_t>& words, size_t flush = kFlush, uint64_t scratch = kScratch)
{
    History::Composite result{};
    History::Run::Record records[History::Run::MaxRecords]{};
    if (!History::EndDepthMesh(words.data(), words.size(), scratch, flush, records, History::Run::MaxRecords, result)) {
        assert(result.quads == 0);
        return false;
    }
    assert(result.quads == 110 && words[result.warpClear] == 0x7b000005);
    assert(words[result.ui.depthClear] == 0x7b000005 && words[result.ui.colorClear] == 0x7b000005);
    return true;
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    auto* f = fopen(argv[1], "rb");
    assert(f);
    std::vector<uint32_t> original(21568);
    assert(fread(original.data(), 4, original.size(), f) == original.size());
    fclose(f);
    assert(Inspect(original));
    Raster::Report mesh{};
    assert(Raster::Inspect(original.data(), original.size(), kScratch, kFlush, mesh));
    assert(mesh.indexed == 658 && mesh.direct == 1 && mesh.blended == 4);
    assert(!Inspect(original, kFlush, kScratch + 4096));
    for (size_t i = 16359; i < 16373; ++i) {
        auto invalid = original;
        invalid[i] ^= 1;
        assert(!Inspect(invalid));
    }
    auto words = original;
    words.insert(words.begin() + 16365, 0);
    assert(!Inspect(words));
    words = original;
    words.erase(words.begin() + 16365);
    assert(Inspect(words));

    History::Pass initial{};
    assert(History::BeginDepthMesh(words.data(), words.size(), kScratch, initial));
    assert(initial.depthClear == 241);
    words.insert(words.begin() + initial.depthClear, 0);
    assert(History::BeginDepthMesh(words.data(), words.size(), kScratch, initial)
        && initial.depthClear == 242 && initial.rebind == 249);
    words[241] = 1;
    assert(!History::BeginDepthMesh(words.data(), words.size(), kScratch, initial));

    words = original;
    words.erase(words.begin() + 16365);
    // Both UI rectangle offsets become odd after removing the warp join.
    for (size_t primitive : {16801, 17017}) {
        auto adjusted = words;
        assert(adjusted[primitive] == 0x7b000005);
        adjusted.insert(adjusted.begin() + primitive, 0);
        assert(Inspect(adjusted));
        adjusted[primitive] = 1;
        assert(!Inspect(adjusted));
    }
    puts("PASS AZ clear joins, mutations, scratch identity and physical primitive offsets");
}
