// SPDX-License-Identifier: MIT
#include "IntelN100Gen12MeshRaster.h"
#include <cassert>
#include <cstdio>
#include <vector>

using History = IntelN100Gen12FrameHistory;
using Raster = IntelN100Gen12MeshRaster;
constexpr uint64_t kScratch = 0xeffeffffe100;
constexpr size_t kFlush = 7273;

bool Inspect(const std::vector<uint32_t>& words, size_t flush = kFlush, uint64_t scratch = kScratch)
{
    History::Composite result{};
    History::Run::Record records[History::Run::MaxRecords]{};
    if (!History::EndDepthMesh(words.data(), words.size(), scratch, flush, records, History::Run::MaxRecords, result)) {
        assert(result.quads == 0);
        return false;
    }
    assert(result.quads == 7 && result.ui.rebind == 8147);
    assert(result.ui.attachments.dwords == 36 || result.ui.attachments.dwords == 37);
    assert(result.ui.attachments.packets == result.ui.attachments.dwords - 30);
    return true;
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    auto* f = fopen(argv[1], "rb");
    assert(f);
    std::vector<uint32_t> original(8776);
    assert(fread(original.data(), 4, original.size(), f) == original.size());
    fclose(f);
    assert(Inspect(original));
    Raster::Report mesh{};
    assert(Raster::Inspect(original.data(), original.size(), kScratch, kFlush, mesh));
    assert(mesh.indexed == 323 && !mesh.direct && !mesh.blended);
    assert(!Inspect(original, kFlush, kScratch + 4096));
    for (size_t i : {8148, 8157, 8171, 8172, 8173, 8174, 8176, 8178, 8179, 8183}) {
        auto invalid = original;
        invalid[i] ^= 1;
        assert(!Inspect(invalid));
    }
    for (size_t end = 8171; end <= 8183; ++end)
        assert(!Inspect({original.begin(), original.begin() + end}));
    auto words = original;
    words.insert(words.begin() + 8171, 0);
    assert(!Inspect(words));
    words = original;
    words.erase(words.begin() + 8171);
    assert(Inspect(words));
    words.insert(words.begin() + 8177, 0);
    assert(Inspect(words));
    words.insert(words.begin() + 8171, 0);
    assert(!Inspect(words));
}
