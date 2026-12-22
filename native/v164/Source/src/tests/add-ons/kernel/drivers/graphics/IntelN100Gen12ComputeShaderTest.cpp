// SPDX-License-Identifier: MIT

#include "IntelN100Gen12ComputeShader.h"

#include <assert.h>
#include <stdio.h>
#include <initializer_list>
#include <string.h>


using Shader = IntelN100Gen12ComputeShader;
using Dispatch = IntelN100Gen12ComputeDispatch;

static void
WriteWord(uint8_t* bytes, uint32_t value)
{
	for (unsigned i = 0; i < 4; i++)
		bytes[i] = value >> (i * 8);
}

static void
MoveTemporaries(uint8_t* program, uint8_t delta)
{
	// GFX120 direct GRF operand bytes for the captured SIMD8 family.
	for (size_t offset = 0; offset < 1024; offset += 16) {
		uint8_t* bytes = program + offset;
		const unsigned opcode = bytes[0] & 0x7f;
		if ((opcode >= 0x22 && opcode <= 0x28) || opcode == 1)
			continue;
		for (unsigned byte : {7u, 9u}) {
			if (bytes[byte] >= 2 && bytes[byte] <= 35)
				bytes[byte] += delta;
		}
		if ((bytes[5] & 0xc0) == 0 && bytes[13] >= 2 && bytes[13] <= 35)
			bytes[13] += delta;
	}
}


int
main(int argc, char** argv)
{
	assert(argc == 2);
	uint8_t program[1024];
	FILE* file = fopen(argv[1], "rb");
	assert(file != NULL);
	assert(fread(program, 1, sizeof(program), file) == sizeof(program));
	assert(fgetc(file) == EOF);
	fclose(file);

	Dispatch::Walker walker = {{1, 1, 1}, 1, 8, 1};
	uint8_t curbe[32] = {};
	for (unsigned axis = 0; axis < 3; axis++)
		WriteWord(curbe + 8 + axis * 4, 1);
	uint8_t metadata[16] = {};
	WriteWord(metadata + 12, 4096);
	Shader::Resources resources = {curbe, sizeof(curbe), metadata, sizeof(metadata),
		{64, 4096, 4096}};
	Shader::Proof proof;
	assert(Shader::Validate(program, sizeof(program), walker, resources, 256, proof));
	assert(proof.metadataBinding == 0 && proof.inputBinding == 1 && proof.outputBinding == 2);
	assert(proof.iterations == 256 && proof.accessBytes == 4084);
	assert(!Shader::Validate(program, sizeof(program), walker, resources, 255, proof));
	assert(!Shader::Validate(program, sizeof(program) - 16, walker, resources, 256, proof));
	walker.groups[2] = 2;
	assert(!Shader::Validate(program, sizeof(program), walker, resources, 256, proof));
	walker.groups[2] = 1;
	WriteWord(curbe + 16, UINT32_MAX);
	assert(!Shader::Validate(program, sizeof(program), walker, resources, 256, proof));
	WriteWord(curbe + 16, 1);
	resources.bindingBytes[1] = 4083;
	assert(!Shader::Validate(program, sizeof(program), walker, resources, 256, proof));
	resources.bindingBytes[1] = 4096;
	resources.bindingBytes[2] = 16;
	assert(!Shader::Validate(program, sizeof(program), walker, resources, 256, proof));

	// Payload length and BTIs vary independently of the control loop.
	program[39 * 16 + 10] ^= 3 << 1;
	program[58 * 16 + 10] ^= (1 ^ 4) << 1;
	program[60 * 16 + 10] ^= (0x2 ^ 5) << 1;
	resources.bindingBytes[3] = 28;
	resources.bindingBytes[4] = 116;
	resources.bindingBytes[5] = 128;
	WriteWord(metadata + 12, 128);
	assert(Shader::Validate(program, sizeof(program), walker, resources, 256, proof));
	assert(proof.metadataBinding == 3 && proof.inputBinding == 4 && proof.outputBinding == 5);
	assert(proof.iterations == 8 && proof.accessBytes == 116);

	MoveTemporaries(program, 2);
	assert(Shader::Validate(program, sizeof(program), walker, resources, 256, proof));
	program[60 * 16 + 10] ^= (0x5 ^ 4) << 1;
	Shader::Bindings bindings;
	assert(!Shader::InspectBindings(program, sizeof(program), bindings));
	program[60 * 16 + 10] ^= (0x5 ^ 4) << 1;

	const size_t mutations[] = {56 * 16 + 1, 53 * 16 + 8, 55 * 16 + 12,
		57 * 16 + 12, 62 * 16 + 9};
	for (size_t byte : mutations) {
		program[byte] ^= 1;
		assert(!Shader::Validate(program, sizeof(program), walker, resources, 256, proof));
		program[byte] ^= 1;
	}
}
