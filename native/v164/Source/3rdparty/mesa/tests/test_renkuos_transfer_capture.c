/* SPDX-License-Identifier: MIT */
#include "renkuos_transfer_capture.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct model {
	unsigned calls;
	unsigned fail_call;
	uint64_t surface_base;
	uint64_t expected_surface[2];
};

static uint32_t
read_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
		| ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}


static void
write_le32(uint8_t *p, uint32_t value)
{
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)(value >> 8);
	p[2] = (uint8_t)(value >> 16);
	p[3] = (uint8_t)(value >> 24);
}


static void
append(uint32_t *words, size_t *count, uint32_t value)
{
	words[(*count)++] = value;
}


static uint32_t *
make_stream(unsigned draws, size_t *bytes)
{
	const size_t capacity = 128 * 1024 / sizeof(uint32_t);
	uint32_t *words = calloc(capacity, sizeof(uint32_t));
	size_t count = 0;
	assert(words != NULL);

	append(words, &count, UINT32_C(0x61010014));
	for (unsigned i = 1; i < 22; ++i)
		append(words, &count, 0);
	words[4] = UINT32_C(0xc0020041);
	words[6] = UINT32_C(0xc0000041);
	words[7] = 3;

	for (unsigned d = 0; d < draws; ++d) {
		const uint32_t v0 = UINT32_C(0xc0058000) + d * UINT32_C(0x80);
		const uint32_t v1 = v0 + UINT32_C(0x40);
		append(words, &count, UINT32_C(0x78080007));
		append(words, &count, UINT32_C(0x0204400c));
		append(words, &count, v0);
		append(words, &count, 3);
		append(words, &count, 36);
		append(words, &count, UINT32_C(0x06044000));
		append(words, &count, v1);
		append(words, &count, 3);
		append(words, &count, d % 2 == 0 ? 64 : 48);

		append(words, &count, UINT32_C(0x782a0000));
		append(words, &count, d * 32);
		append(words, &count, UINT32_C(0x782f0000));
		append(words, &count, UINT32_C(0x000440c0));
		append(words, &count, UINT32_C(0x7b000005));
		for (unsigned i = 0; i < 6; ++i)
			append(words, &count, 0);
	}
	append(words, &count, UINT32_C(0x05000000));
	*bytes = count * sizeof(uint32_t);
	return words;
}


static bool
model_read(void *context, unsigned kind, unsigned draw, uint64_t address,
	uint32_t length, void *out)
{
	struct model *model = context;
	const unsigned expected_kind = model->calls % 6;
	const unsigned expected_draw = model->calls / 6 + 1;
	++model->calls;
	if (model->fail_call != 0 && model->calls == model->fail_call)
		return false;
	assert(kind == expected_kind);
	assert(draw == expected_draw);
	assert(address != 0 && address < (UINT64_C(1) << 48));
	assert(length != 0 && length <= 128);
	memset(out, 0, length);
	switch (kind) {
		case 0:
			assert(length == 36);
			break;
		case 1:
			assert(length == 48 || length == 64);
			break;
		case 2: {
			assert(length == 8);
			assert(address >= model->surface_base);
			const uint32_t offset = UINT32_C(0x4000) + (draw - 1) * 128;
			write_le32(out, offset);
			write_le32((uint8_t *)out + 4, offset + 64);
			model->expected_surface[0] = model->surface_base + offset;
			model->expected_surface[1] = model->surface_base + offset + 64;
			break;
		}
		case 3:
			assert(length == 16);
			break;
		case 4:
		case 5:
			assert(length == 64);
			assert(address == model->expected_surface[kind - 4]);
			break;
		default:
			assert(0);
	}
	return true;
}


static uint32_t *
load_stream(const char *path, size_t *bytes)
{
	FILE *file = fopen(path, "rb");
	assert(file != NULL);
	assert(fseek(file, 0, SEEK_END) == 0);
	long length = ftell(file);
	assert(length > 0 && (size_t)length <= 128 * 1024
		&& ((size_t)length & 3) == 0);
	assert(fseek(file, 0, SEEK_SET) == 0);
	uint8_t *raw = malloc((size_t)length);
	uint32_t *words = malloc((size_t)length);
	assert(raw != NULL && words != NULL);
	assert(fread(raw, 1, (size_t)length, file) == (size_t)length);
	assert(fclose(file) == 0);
	for (size_t i = 0; i < (size_t)length / 4; ++i)
		words[i] = read_le32(raw + i * 4);
	free(raw);
	*bytes = (size_t)length;
	return words;
}


static void
run_positive(uint32_t *words, size_t bytes, unsigned draws)
{
	struct model model = {0};
	model.surface_base = UINT64_C(0xc0020000);
	assert(renkuos_capture_transfers(words, bytes, model_read, &model));
	assert(model.calls == draws * 6);
}


static void
run_negative(uint32_t *words, size_t bytes, unsigned mutation)
{
	uint32_t *copy = malloc(bytes);
	assert(copy != NULL);
	memcpy(copy, words, bytes);
	const size_t count = bytes / 4;
	for (size_t i = 0; i < count; ++i) {
		if (mutation == 0) {
			copy[0] = UINT32_C(0xdeadbeef);
			break;
		}
		if (mutation == 1 && copy[i] == UINT32_C(0x61010014)) {
			copy[i + 4] &= ~UINT32_C(1);
			break;
		}
		if (mutation == 2 && copy[i] == UINT32_C(0x61010014)) {
			copy[i + 5] = UINT32_C(0xffff0000);
			break;
		}
		if (mutation == 3 && copy[i] == UINT32_C(0x78080007)) {
			copy[i] = UINT32_C(0x78080008);
			break;
		}
		if (mutation == 4 && copy[i] == UINT32_C(0x782a0000)) {
			copy[i + 1] |= 1;
			break;
		}
		if (mutation == 5 && copy[i] == UINT32_C(0x7b000005)) {
			copy[i] = UINT32_C(0x7b000006);
			break;
		}
		if (mutation == 6 && copy[i] == UINT32_C(0x61010014)) {
			copy[i + 6] &= ~UINT32_C(1);
			break;
		}
		if (mutation == 7 && copy[i] == UINT32_C(0x61010014)) {
			copy[i + 5] = UINT32_C(0x00010000);
			break;
		}
	}
	struct model model = {0};
	model.surface_base = UINT64_C(0xc0020000);
	assert(!renkuos_capture_transfers(copy, bytes, model_read, &model));
	assert(model.calls == 0);
	free(copy);
}


static void
test_stream(uint32_t *words, size_t bytes, unsigned draws)
{
	run_positive(words, bytes, draws);
	for (unsigned mutation = 0; mutation < 8; ++mutation)
		run_negative(words, bytes, mutation);
	if (draws >= 1) {
		struct model model = {0};
		model.surface_base = UINT64_C(0xc0020000);
		model.fail_call = 4;
		assert(!renkuos_capture_transfers(words, bytes, model_read, &model));
		assert(model.calls == 4);
	}
}


int
main(int argc, char **argv)
{
	size_t bytes = 0;
	uint32_t *words;
	unsigned draws;
	if (argc == 2) {
		words = load_stream(argv[1], &bytes);
		draws = 104;
		test_stream(words, bytes, draws);
		free(words);
	} else {
		words = make_stream(2, &bytes);
		test_stream(words, bytes, 2);
		free(words);
		words = make_stream(1, &bytes);
		test_stream(words, bytes, 1);
		free(words);
		words = make_stream(0, &bytes);
		struct model model = {0};
		model.surface_base = UINT64_C(0xc0020000);
		assert(!renkuos_capture_transfers(words, bytes, model_read, &model));
		assert(model.calls == 0);
		free(words);
		words = make_stream(128, &bytes);
		test_stream(words, bytes, 128);
		free(words);
		words = make_stream(129, &bytes);
		model = (struct model){0};
		model.surface_base = UINT64_C(0xc0020000);
		assert(!renkuos_capture_transfers(words, bytes, model_read, &model));
		assert(model.calls == 0);
		free(words);
	}
	return 0;
}
