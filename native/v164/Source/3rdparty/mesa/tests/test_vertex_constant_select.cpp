// SPDX-License-Identifier: MIT
// Evaluate the patch's NIR builder operations on concrete lane values.
// This checks the selection semantics, not BRW instruction scheduling.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct nir_def {
	unsigned bit_size, num_components;
	uint32_t words[2];
};

struct Intrinsic {
	nir_def def;
	unsigned base, align;
};

struct Shader {
	struct {
		unsigned stage;
	} info;
	const uint8_t* constant_data;
	unsigned constant_data_size;
};

struct Builder {
	Shader* shader;
	nir_def pairs[15];
	unsigned count;
};

#define MESA_SHADER_VERTEX 0
#define ANV_DEBUG(name) false
#define ANV_USE_RENKUOS_DISCOVERY 1

static unsigned nir_intrinsic_align(Intrinsic* i) { return i->align; }
static unsigned nir_intrinsic_base(Intrinsic* i) { return i->base; }
static bool nir_ieq_imm(Builder*, nir_def* x, unsigned y) { return x->words[0] == y; }
static nir_def* nir_bcsel(Builder*, bool c, nir_def* x, nir_def* y) { return c ? x : y; }
static void nir_def_replace(nir_def* dst, const nir_def* src) { *dst = *src; }

static nir_def*
nir_imm_uvec2_intN(Builder* b, unsigned x, unsigned y, unsigned bits)
{
	assert(b->count < 15);
	nir_def* pair = &b->pairs[b->count++];
	*pair = {bits, 2, {x, y}};
	return pair;
}

static bool
Lower(Builder* b, Intrinsic* intrin, uint32_t dynamicOffset)
{
	const unsigned load_size = intrin->def.num_components * intrin->def.bit_size / 8;
	const unsigned max_offset = b->shader->constant_data_size - load_size;
	uint32_t address = dynamicOffset + intrin->base;
	nir_def clamped = {32, 1, {address < max_offset ? address : max_offset, 0}};
	nir_def* offset = &clamped;
#include "vertex_constant_select.inc"
	return false;
}

int
main(int argc, char** argv)
{
	uint8_t raw[81];
	for (unsigned i = 0; i < sizeof(raw); ++i)
		raw[i] = uint8_t(23 * i + 19);
	if (argc == 2) {
		FILE* table = fopen(argv[1], "rb");
		assert(table && fread(raw + 1, 1, 48, table) == 48);
		assert(fgetc(table) == EOF && !ferror(table));
		fclose(table);
	}
	Shader shader = {{MESA_SHADER_VERTEX}, raw + 1, 0};
	Builder builder = {&shader, {}, 0};
	for (unsigned size = 0; size <= 80; ++size) {
		shader.constant_data_size = size;
		for (unsigned align = 4; align <= 16; align *= 2) {
			for (unsigned base = 0; base <= 64; base += 4) {
				for (uint32_t d = 0; d <= 128; d += align) {
					Intrinsic i = {{32, 2, {}}, base, align};
					builder.count = 0;
					bool valid = size > 8 && size <= 64 && size % 4 == 0;
					assert(Lower(&builder, &i, d) == valid);
					if (valid) {
						unsigned start = base + d < size - 8 ? base + d : size - 8;
						assert(memcmp(i.def.words, raw + 1 + start, 8) == 0);
						unsigned stride = align >= 8 && !(base % 8) && !(size % 8) ? 8 : 4;
						assert(builder.count == (size - 8) / stride + 1);
					} else {
						assert(builder.count == 0);
					}
				}
			}
		}
	}
	shader.constant_data_size = 48;
	Intrinsic i = {{32, 2, {}}, 8, 8};
	builder.count = 0;
	assert(Lower(&builder, &i, UINT32_MAX - 7));
	assert(memcmp(i.def.words, raw + 1, 8) == 0);
	builder.count = 0;
	i.align = 2;
	assert(!Lower(&builder, &i, 4));
	i.align = 8;
	i.base = 2;
	assert(!Lower(&builder, &i, 0));
	i.base = 0;
	i.def.num_components = 1;
	assert(!Lower(&builder, &i, 0));
	i.def.num_components = 2;
	i.def.bit_size = 16;
	assert(!Lower(&builder, &i, 0));
	i.def.bit_size = 32;
	shader.info.stage = 1;
	assert(!Lower(&builder, &i, 0));
	shader.info.stage = MESA_SHADER_VERTEX;
	shader.constant_data = NULL;
	assert(!Lower(&builder, &i, 0));
	assert(builder.count == 0);
	puts("PASS vertex constant selection and fallback cases");
}
