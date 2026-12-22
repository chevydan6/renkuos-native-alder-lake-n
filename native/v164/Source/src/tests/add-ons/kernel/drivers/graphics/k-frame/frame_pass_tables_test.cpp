// SPDX-License-Identifier: MIT
#include "IntelN100Gen12FramePassTables.h"
#include <cassert>
#include <cstdio>
#include <vector>

using Pass = IntelN100Gen12FramePassTables;
using Run = Pass::History::Run;

int main()
{
	std::vector<uint32_t> words(24046);
	std::vector<Run::Record> workspace(Run::MaxRecords);
	Pass::Record r[Pass::RecordCount];
	Pass::Mapping m[8];
	assert(fread(words.data(), 4, words.size(), stdin) == words.size());
	assert(fread(m, sizeof(m), 1, stdin) == 1);
	assert(fread(r, sizeof(r), 1, stdin) == 1);
	assert(fgetc(stdin) == EOF && !ferror(stdin));
	Pass::Output out;
	unsigned rejected = 0;
	auto run = [&](size_t count = Pass::RecordCount) {
		bool ok = Pass::Decode(words.data(), words.size(), 0xeffeffffe100,
			workspace.data(), workspace.size(), r, count, m, 8, out);
		if (!ok) {
			++rejected;
			assert(!out.committed && !out.borderAddress && !out.surfaces[1].handle);
		}
		return ok;
	};
	assert(run() && out.committed == 5);
	auto& s = out.surfaces;
	assert(!s[0].handle && !s[5].handle);
	assert(s[1].handle == 25 && s[2].handle == 25 && s[6].handle == 16);
	assert(s[3].handle == 27 && s[3].offset == 323392 && s[3].range.bytes == 64);
	assert(s[4].handle == 22 && s[4].offset == 655360 && s[4].range.bytes == 262144);
	assert(out.borderAddress == 0x3c00482c0 && out.sampler.mipFilter == 1
		&& !out.sampler.minFilter && !out.sampler.magFilter
		&& out.sampler.addressU == 2 && out.sampler.addressV == 2 && out.sampler.addressW == 2);
	assert(out.sampler.unnormalizedCoordinates);
	Pass::Sampler::SamplerState normalized = {};
	assert(!Pass::Sampler::Decode(r[4].data, 16, 2097152, normalized));
	assert(!Pass::Sampler::Validate(out.sampler, 2097152));
	auto pixel = [&](size_t length, uint64_t extent) {
		return Pass::Sampler::InspectPixelNearest(r[4].data, length, extent, normalized);
	};
	const uint64_t end = out.sampler.borderColorOffset + 16;
	assert(!pixel(15, end) && !pixel(17, end) && !pixel(16, end - 1));
	assert(pixel(16, end) && normalized.unnormalizedCoordinates);
	for (unsigned bit = 0; bit < 128; ++bit) {
		const bool pointer = bit >= 70 && bit < 96;
		r[4].data[bit / 8] ^= 1u << (bit % 8);
		assert(pixel(16, UINT64_C(1) << 32) == pointer);
		assert(Pass::Sampler::Decode(r[4].data, 16, UINT64_C(1) << 32, normalized)
			== (bit == 106));
		r[4].data[bit / 8] ^= 1u << (bit % 8);
	}
	puts("PASS 128 sampler mutations, pixel controls separated from ordinary Decode");
	puts("PASS L five tables, seven views, unnormalized nearest clamp sampler. Border bytes absent.");
	for (size_t count = 0; count < Pass::RecordCount; ++count)
		assert(!run(count));
	assert(!run(Pass::RecordCount + 1));
	for (auto& record : r) {
		record.address ^= 64;
		assert(!run());
		record.address ^= 64;
		for (auto p : {&record.handle, &record.word, &record.kind, &record.bytes}) {
			*p ^= 1;
			assert(!run());
			*p ^= 1;
		}
		if (record.kind == 3)
			continue;
		for (size_t j = 0; j < record.bytes; j += record.kind == 2 ? 4 : 64) {
			record.data[j] ^= 1;
			assert(!run());
			record.data[j] ^= 1;
		}
	}
	for (auto& mapping : m) {
		const auto saved = mapping;
		mapping.bytes = 1;
		assert(!run());
		mapping = saved;
		mapping.pool = mapping.pool == Pass::Image ? Pass::Dynamic : Pass::Image;
		assert(!run());
		mapping = saved;
	}
	const auto first = m[0];
	m[0].handle = m[1].handle;
	assert(!run());
	m[0] = first;
	m[0].address = m[1].address - 4096;
	assert(!run());
	m[0] = first;
	auto badWord = [&](size_t dw, uint32_t mask) {
		words[dw] ^= mask;
		assert(!run());
		words[dw] ^= mask;
	};
	for (unsigned dw : {210u, 462u, 708u, 710u, 900u, 1116u})
		badWord(dw, 1);
	for (unsigned dw : {180u, 432u, 611u, 870u, 1086u})
		badWord(dw, 1 << 18);
	badWord(26, words[26] ^ 0x5c001);
	for (unsigned byte : {0u, 4u, 8u, 12u, 14u}) {
		r[4].data[byte] ^= 1;
		assert(!run());
		r[4].data[byte] ^= 1;
	}
	r[4].data[13] ^= 4; // clear non-normalized coordinate enable
	assert(!run());
	r[4].data[13] ^= 4;
	r[4].data[8] |= 16;
	assert(!run());
	r[4].data[8] &= ~16;
	r[4].data[11] = 1;
	assert(!run());
	r[4].data[11] = 0;
	auto badBase = [&](size_t record, uint64_t address) {
		const auto saved = r[record];
		memcpy(r[record].data + 32, &address, 8);
		assert(!run());
		r[record] = saved;
	};
	badBase(6, 0xffffeffefff70000); // wrong clear target
	badBase(8, 0xffffeffeffa00000); // feedback into current color
	badBase(8, 0xffffeffeffc90000); // second stencil plane
	badBase(8, 0xffffeffeffc50000); // second depth plane
	badBase(8, 0xffffeffeffcd0000); // end outside allocation
	assert(run());
	printf("PASS %u record, state, range and overlap rejections\n", rejected);
}
