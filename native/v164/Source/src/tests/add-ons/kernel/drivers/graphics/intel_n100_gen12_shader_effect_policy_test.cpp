// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include <IntelN100Gen12ShaderEffectPolicy.h>

#include "instanced_vertex_upload_fixture.h"
#include "rm005_fragment_fixture.h"
#include "rm006_fragment_fixture.h"
#include "rm006_v81t_vertex_fixture.h"

using ShaderPolicy = IntelN100Gen12ShaderEffectPolicy;

// Captured V81 native ANV RM002 cube vertex program, SHA-256 2a1f29e3d5167208d9ef4bf1c073b23dd6c525499e4bfdbb741a5f1b1f73e51c.
static const uint8_t kV82Rm002CubeVertexShader[352] = {
	0x38, 0x40, 0x03, 0x80, 0xa0, 0x0a, 0x05, 0x00, 0x04, 0x02, 0x00, 0x6a,
	0x01, 0x00, 0x46, 0x00, 0x01, 0x30, 0x00, 0x80, 0x00, 0x00, 0x01, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x38, 0x41, 0x03, 0x80,
	0xa0, 0x0a, 0x05, 0x08, 0x04, 0x02, 0x00, 0x7a, 0x01, 0x00, 0x46, 0x00,
	0x61, 0x00, 0x03, 0x00, 0x20, 0x42, 0x05, 0x09, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x61, 0x00, 0x03, 0x00, 0x20, 0x42, 0x05, 0x0a,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x00, 0x03, 0x00,
	0x20, 0x42, 0x05, 0x0b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x61, 0x00, 0x03, 0x00, 0x20, 0x42, 0x05, 0x0c, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x61, 0x00, 0x03, 0x00, 0x20, 0x02, 0x05, 0x0f,
	0x05, 0x05, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x00, 0x03, 0x00,
	0x20, 0x42, 0x05, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x3f,
	0x61, 0x00, 0x03, 0x00, 0x20, 0x02, 0x05, 0x7b, 0x05, 0x06, 0x46, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x61, 0x00, 0x03, 0x00, 0x20, 0x02, 0x05, 0x7c,
	0x05, 0x07, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x00, 0x03, 0x80,
	0x20, 0x02, 0x05, 0x7f, 0x05, 0x01, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x01, 0x20, 0x00, 0x80, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x41, 0x00, 0x03, 0x00, 0xa0, 0x0a, 0x01, 0x21,
	0x04, 0x00, 0x00, 0x0a, 0x05, 0x04, 0x46, 0x00, 0x01, 0x21, 0x00, 0x80,
	0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x41, 0x00, 0x03, 0x00, 0xa0, 0x0a, 0x01, 0x20, 0x04, 0x08, 0x00, 0x0a,
	0x05, 0x04, 0x46, 0x00, 0x5b, 0x01, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x0d,
	0x01, 0x21, 0x0a, 0x0a, 0x05, 0x03, 0x04, 0x08, 0x48, 0x00, 0x03, 0x00,
	0xa0, 0x0a, 0x05, 0x0e, 0x05, 0x03, 0x46, 0x0a, 0x04, 0x00, 0x00, 0x02,
	0x31, 0x92, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0c, 0x01, 0x0e, 0x60,
	0x44, 0x09, 0x00, 0x02, 0x01, 0x01, 0x00, 0x80, 0x00, 0x00, 0x01, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x00, 0x04, 0x80,
	0xa0, 0x4a, 0x01, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x31, 0x01, 0x03, 0x00, 0x04, 0x00, 0x00, 0x00, 0x0c, 0x7f, 0x4e, 0x60,
	0x24, 0x7b, 0x00, 0x02,
};

// Captured from Mesa 26.3.0's native ANV BLORP slow clear on V51.
static const uint8_t kV51BlorpClearShader[80] = {
	0x61, 0x00, 0x03, 0x00, 0x60, 0x06, 0x05, 0x7f, 0x64, 0x02, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x61, 0x00, 0x03, 0x00, 0x60, 0x06, 0x05, 0x7c,
	0xe4, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x00, 0x03, 0x00,
	0x60, 0x06, 0x05, 0x7d, 0x64, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x61, 0x00, 0x03, 0x00, 0x60, 0x06, 0x05, 0x7e, 0xe4, 0x03, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x32, 0x01, 0x03, 0x00, 0x04, 0x00, 0x00, 0x00,
	0x0c, 0x7f, 0x00, 0x58, 0x1c, 0x7c, 0xc4, 0x00,
};

// Captured from the V52 native ANV application texture shader.
static const uint8_t kV52TextureShader[128] = {
	0x5b, 0x00, 0x03, 0x00, 0xa0, 0x02, 0x00, 0x21, 0x64, 0x04, 0x02, 0x02,
	0x24, 0x04, 0x05, 0x03, 0x5b, 0x00, 0x03, 0x00, 0xa0, 0x02, 0x00, 0x20,
	0xe4, 0x04, 0x02, 0x02, 0xa4, 0x04, 0x05, 0x03, 0x5b, 0x01, 0x03, 0x00,
	0xa8, 0x0a, 0x04, 0x00, 0x01, 0x21, 0x02, 0x02, 0x04, 0x04, 0x05, 0x02,
	0x48, 0x00, 0x03, 0x00, 0xa0, 0x0a, 0x05, 0x01, 0x84, 0x04, 0x00, 0x0a,
	0x05, 0x02, 0x46, 0x00, 0x31, 0x90, 0x03, 0x00, 0x00, 0x00, 0x24, 0x7c,
	0x0c, 0x00, 0x04, 0x20, 0x0c, 0x01, 0x80, 0x00, 0x01, 0x20, 0x00, 0x80,
	0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x61, 0x01, 0x04, 0x80, 0xa0, 0x4a, 0x01, 0x20, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x32, 0x01, 0x03, 0x00, 0x04, 0x00, 0x00, 0x00,
	0x24, 0x7c, 0x00, 0x58, 0x00, 0x00, 0xc4, 0x00,
};

// Captured V52 BLORP readback fragment program.
static const uint8_t kV52BlorpReadback[240] = {
	0x40, 0x00, 0x04, 0x80, 0x10, 0x81, 0x05, 0x02, 0x44, 0x01, 0x14, 0x04,
	0x10, 0x10, 0x00, 0x11, 0x61, 0x00, 0x03, 0x00, 0x60, 0x0a, 0x05, 0x08,
	0x64, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x00, 0x80,
	0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x61, 0x00, 0x03, 0x00, 0x10, 0x01, 0x05, 0x00, 0x05, 0x02, 0x44, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x61, 0x00, 0x03, 0x00, 0x10, 0x01, 0x05, 0x01,
	0x45, 0x02, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x02, 0x03, 0x00,
	0xa0, 0x01, 0x01, 0x21, 0x05, 0x00, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x61, 0x02, 0x03, 0x00, 0xa0, 0x01, 0x01, 0x20, 0x05, 0x01, 0x46, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x5b, 0x01, 0x03, 0x00, 0xa0, 0x02, 0x04, 0x03,
	0xe4, 0x04, 0x0a, 0x0a, 0x01, 0x21, 0x64, 0x04, 0x5b, 0x00, 0x03, 0x00,
	0xa0, 0x02, 0x04, 0x04, 0xe4, 0x05, 0x0a, 0x0a, 0x01, 0x20, 0x64, 0x05,
	0x61, 0x02, 0x03, 0x00, 0x60, 0x0a, 0x05, 0x05, 0x05, 0x03, 0x46, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x61, 0x02, 0x03, 0x00, 0x60, 0x0a, 0x05, 0x07,
	0x05, 0x04, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00, 0x31, 0x90, 0x03, 0x00,
	0x00, 0x00, 0x24, 0x7c, 0x0c, 0x05, 0x02, 0x20, 0x14, 0x07, 0xe8, 0x00,
	0x01, 0x20, 0x00, 0x80, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x61, 0x03, 0x04, 0x80, 0xa0, 0x4a, 0x01, 0x20,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x32, 0x01, 0x03, 0x00,
	0x04, 0x00, 0x00, 0x00, 0x24, 0x7c, 0x00, 0x58, 0x00, 0x00, 0xc4, 0x00,
};

// Captured V52 BLORP upload fragment program.
static const uint8_t kV52BlorpUpload[336] = {
	0x40, 0x00, 0x04, 0x80, 0x10, 0x81, 0x05, 0x02, 0x44, 0x01, 0x14, 0x04,
	0x10, 0x10, 0x00, 0x11, 0x61, 0x00, 0x03, 0x00, 0x60, 0x0a, 0x05, 0x11,
	0x64, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x00, 0x80,
	0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x61, 0x00, 0x03, 0x00, 0x10, 0x01, 0x05, 0x00, 0x05, 0x02, 0x44, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x61, 0x00, 0x03, 0x00, 0x10, 0x01, 0x05, 0x01,
	0x45, 0x02, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x02, 0x03, 0x00,
	0x20, 0x01, 0x05, 0x03, 0x05, 0x00, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x61, 0x02, 0x03, 0x00, 0x20, 0x01, 0x05, 0x09, 0x05, 0x01, 0x46, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x40, 0x02, 0x03, 0x00, 0x60, 0x06, 0x05, 0x08,
	0x05, 0x03, 0x46, 0x06, 0x64, 0x07, 0x00, 0x02, 0x40, 0x02, 0x03, 0x00,
	0x60, 0x06, 0x05, 0x0a, 0x05, 0x09, 0x46, 0x06, 0xe4, 0x07, 0x00, 0x02,
	0x61, 0x02, 0x03, 0x00, 0xa0, 0x06, 0x01, 0x21, 0x05, 0x08, 0x46, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x61, 0x02, 0x03, 0x00, 0xa0, 0x06, 0x01, 0x20,
	0x05, 0x0a, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5b, 0x01, 0x03, 0x00,
	0xa0, 0x02, 0x04, 0x0b, 0xe4, 0x04, 0x0a, 0x0a, 0x01, 0x21, 0x64, 0x04,
	0x5b, 0x00, 0x03, 0x00, 0xa0, 0x02, 0x04, 0x0c, 0xe4, 0x05, 0x0a, 0x0a,
	0x01, 0x20, 0x64, 0x05, 0x61, 0x02, 0x03, 0x00, 0x60, 0x0a, 0x05, 0x0d,
	0x05, 0x0b, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x02, 0x03, 0x00,
	0x60, 0x0a, 0x05, 0x0e, 0x05, 0x0c, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x40, 0x02, 0x03, 0x00, 0x60, 0x06, 0x05, 0x0f, 0x05, 0x0d, 0x46, 0x06,
	0x64, 0x06, 0x00, 0x00, 0x40, 0x02, 0x03, 0x00, 0x60, 0x06, 0x05, 0x10,
	0x05, 0x0e, 0x46, 0x06, 0xe4, 0x06, 0x00, 0x00, 0x31, 0x90, 0x03, 0x00,
	0x00, 0x00, 0x24, 0x7c, 0x0c, 0x0f, 0x02, 0x20, 0x14, 0x10, 0xe8, 0x00,
	0x01, 0x20, 0x00, 0x80, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x61, 0x05, 0x04, 0x80, 0xa0, 0x4a, 0x01, 0x20,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x32, 0x01, 0x03, 0x00,
	0x04, 0x00, 0x00, 0x00, 0x24, 0x7c, 0x00, 0x58, 0x00, 0x00, 0xc4, 0x00,
};

static void
SetBits(uint8_t* instruction, unsigned high, unsigned low, uint32_t value)
{
	assert(high >= low && high - low < 32);
	for (unsigned bit = low; bit <= high; bit++) {
		const uint8_t mask = uint8_t(1U << (bit & 7));
		uint8_t& byte = instruction[bit / 8];
		if ((value >> (bit - low)) & 1U)
			byte |= mask;
		else
			byte &= uint8_t(~mask);
	}
}

static uint32_t
SamplerDescriptor(unsigned bti, unsigned sampler, unsigned messageType,
	unsigned simdMode, bool headerPresent = false,
	unsigned messageLength = 2, unsigned responseLength = 1,
	bool returnFormat16 = false)
{
	return ((messageLength & 0xfU) << 25)
		| ((responseLength & 0x1fU) << 20)
		| (uint32_t(headerPresent) << 19)
		| ((simdMode & 3U) << 17) | (((simdMode >> 2) & 1U) << 29)
		| (uint32_t(returnFormat16) << 30)
		| ((messageType & 0x1fU) << 12) | ((sampler & 0xfU) << 8)
		| (bti & 0xffU);
}

static uint32_t
RenderTargetWriteDescriptor(unsigned bti, unsigned subtype = 0,
	bool lastRenderTarget = true)
{
	return (8U << 25) | (uint32_t(lastRenderTarget) << 12)
		| (12U << 14) | ((subtype & 7U) << 8) | (bti & 0xffU);
}

static void
SetXeDescriptor(uint8_t* instruction, uint32_t descriptor)
{
	SetBits(instruction, 123, 122, descriptor >> 30);
	SetBits(instruction, 71, 67, (descriptor >> 25) & 0x1fU);
	SetBits(instruction, 55, 51, (descriptor >> 20) & 0x1fU);
	SetBits(instruction, 121, 113, (descriptor >> 11) & 0x1ffU);
	SetBits(instruction, 91, 81, descriptor & 0x7ffU);
}

static void
SetXeExtendedDescriptor(uint8_t* instruction, uint32_t descriptor)
{
	SetBits(instruction, 127, 124, descriptor >> 28);
	SetBits(instruction, 97, 96, (descriptor >> 26) & 0x3U);
	SetBits(instruction, 65, 64, (descriptor >> 24) & 0x3U);
	SetBits(instruction, 47, 35, (descriptor >> 11) & 0x1fffU);
	SetBits(instruction, 103, 99, (descriptor >> 6) & 0x1fU);
}

static size_t
AppendAlu(uint8_t* program, size_t offset, unsigned opcode)
{
	uint8_t* instruction = program + offset;
	memset(instruction, 0, 16);
	SetBits(instruction, 6, 0, opcode);
	SetBits(instruction, 18, 16, 3); // SIMD8.
	SetBits(instruction, 50, 50, 1); // Direct GRF destination.
	SetBits(instruction, 66, 66, 1); // Direct GRF source 0.
	SetBits(instruction, 98, 98, 1); // Direct GRF source 1.
	return offset + 16;
}

static size_t
AppendTernaryAlu(uint8_t* program, size_t offset, unsigned opcode)
{
	uint8_t* instruction = program + offset;
	memset(instruction, 0, 16);
	SetBits(instruction, 6, 0, opcode);
	SetBits(instruction, 18, 16, 3); // SIMD8.
	SetBits(instruction, 50, 50, 1); // Direct GRF destination.
	SetBits(instruction, 66, 66, 1); // Direct GRF source 0.
	SetBits(instruction, 80, 80, 1); // THREE_SRC2_TYPE low bit, not an address.
	SetBits(instruction, 98, 98, 1); // Direct GRF source 1.
	SetBits(instruction, 114, 114, 1); // Direct GRF source 2.
	return offset + 16;
}

static size_t
AppendSamplerSend(uint8_t* program, size_t offset, unsigned bti,
	unsigned sampler, unsigned messageType = 0, uint32_t extendedDescriptor = 0,
	unsigned simdMode = 1, bool returnFormat16 = false,
	unsigned responseLength = 1)
{
	uint8_t* instruction = program + offset;
	memset(instruction, 0, 16);
	SetBits(instruction, 6, 0, 49); // GFX12 SEND.
	SetBits(instruction, 18, 16,
		simdMode == 2 || simdMode == 6 ? 4 : 3); // SIMD8/SIMD16 execution.
	SetBits(instruction, 50, 50, 1); // Sampler response destination: direct GRF.
	SetBits(instruction, 66, 66, 1); // Direct GRF payload.
	SetBits(instruction, 95, 92, 2); // GEN_SFID_SAMPLER.
	SetXeDescriptor(instruction,
		SamplerDescriptor(bti, sampler, messageType, simdMode, false, 2,
			responseLength, returnFormat16));
	SetXeExtendedDescriptor(instruction, extendedDescriptor);
	return offset + 16;
}

static size_t
AppendRenderTargetWrite(uint8_t* program, size_t offset, unsigned target,
	unsigned subtype = 0, uint32_t extendedDescriptor = 0,
	unsigned sourceRegister = 112)
{
	if (extendedDescriptor == 0)
		extendedDescriptor = target << 12;
	uint8_t* instruction = program + offset;
	memset(instruction, 0, 16);
	SetBits(instruction, 6, 0, 50); // Mesa lowers check-TDR RT writes to SENDC.
	SetBits(instruction, 18, 16, 4); // SIMD16 execution.
	// Mesa's GFX12 RT_WRITE uses null destination (DST_OPERAND file = 0).
	SetBits(instruction, 66, 66, 1); // Direct GRF payload.
	SetBits(instruction, 79, 72, sourceRegister);
	SetBits(instruction, 95, 92, 5); // GEN_SFID_RENDER_CACHE.
	SetXeDescriptor(instruction,
		RenderTargetWriteDescriptor(target, subtype));
	SetXeExtendedDescriptor(instruction, extendedDescriptor);
	return offset + 16;
}

static size_t
AppendVertexUrbWrite(uint8_t* program, size_t offset, uint32_t descriptor,
	bool eot = true, uint32_t extendedDescriptor = 0,
	unsigned sourceRegister = 112)
{
	uint8_t* instruction = program + offset;
	memset(instruction, 0, 16);
	SetBits(instruction, 6, 0, 49); // GFX12 SEND.
	SetBits(instruction, 18, 16, 3); // SIMD8 URB write.
	SetBits(instruction, 34, 34, eot);
	SetBits(instruction, 66, 66, 1); // Direct GRF payload.
	SetBits(instruction, 79, 72, sourceRegister);
	SetBits(instruction, 95, 92, 6); // GEN_SFID_URB.
	SetXeDescriptor(instruction, descriptor);
	SetXeExtendedDescriptor(instruction, extendedDescriptor);
	return offset + 16;
}

static uint32_t
VertexUrbWriteDescriptor(unsigned messageLength = 5,
	bool headerPresent = true, bool perSlot = true,
	bool channelMask = true, unsigned offset = 12)
{
	return ((messageLength & 0xfU) << 25)
		| (uint32_t(headerPresent) << 19)
		| (uint32_t(perSlot) << 17)
		| (uint32_t(channelMask) << 15)
		| ((offset & 0x7ffU) << 4) | 7U; // SIMD8_WRITE.
}

static bool
IsZero(const ShaderPolicy::Analysis& analysis)
{
	if (analysis.stage != ShaderPolicy::kVertexStage
		|| analysis.samplerIndexMask != 0 || analysis.instructionCount != 0
		|| analysis.samplerSendCount != 0 || analysis.uniquePairCount != 0
		|| analysis.vertexRawReadSendCount != 0
		|| analysis.vertexRawReadBtiMask != 0
		|| analysis.urbWriteCount != 0 || analysis.urbEotWriteCount != 0
		|| analysis.bindingTableCount != 0
		|| analysis.renderTargetWriteCount != 0
		|| analysis.renderTargetBindingMask != 0)
		return false;
	for (unsigned i = 0; i < ShaderPolicy::kBindingTableEntryCount; i++) {
		if (analysis.samplerIndexMaskByBindingTable[i] != 0)
			return false;
	}
	return true;
}

static void
ExpectFailure(const void* program, size_t byteCount, ShaderPolicy::Result result)
{
	ShaderPolicy::Analysis analysis;
	memset(&analysis, 0xa5, sizeof(analysis));
	assert(ShaderPolicy::Analyze(program, byteCount, analysis) == result);
	assert(IsZero(analysis));
}

static void
TestAlphaDiscard()
{
	using P = ShaderPolicy;
	// Minimal control skeleton without interpolation or color computation.
	uint32_t words[][4] = {
		{0x80000061, 0x31010110, 0x1e4, 0},
		{0x34031, 0x240000, 0x20040c0c, 0x800d0c},
		{0x32070, 0x05058aa0, 0x5a460305, 0x3f000000},
		{0x01830170, 0x18660, 0x16460505, 0},
		{0x1683002a, 0xc000, 32, 32},
		{0x3002a, 0xc000, 16, 16},
		{0x30001, 0x10000, 0x30000000, 0},
		{0x01830132, 4, 0x58007c24, 0xc40000}
	};
	auto bytes = reinterpret_cast<const uint8_t*>(words);
	P::AlphaDiscard path;
	auto inspect = [&]() {
		return P::InspectAlphaDiscard(bytes, sizeof(words), 1, 6, path);
	};
	assert(inspect() == P::Success && path.reference == 0x3f000000
		&& path.sample.binding == 2 && path.color.source == 124);
	P::Analysis analysis;
	assert(P::Analyze(bytes, sizeof(words), analysis) != P::Success && IsZero(analysis));
	assert(P::InspectAlphaDiscard(NULL, sizeof(words), 1, 6, path) == P::InvalidArgument);
	for (size_t size = 0; size < sizeof(words); ++size)
		assert(P::InspectAlphaDiscard(bytes, size, 1, 6, path) == P::InvalidArgument);
	assert(P::InspectAlphaDiscard(bytes, sizeof(words), SIZE_MAX, 6, path) == P::InvalidArgument);
	assert(P::InspectAlphaDiscard(bytes, sizeof(words), 1, SIZE_MAX, path) == P::InvalidArgument);
	for (unsigned i = 4; i <= 5; ++i) {
		for (unsigned j = 2; j <= 3; ++j) {
			for (unsigned bit = 0; bit < 32; ++bit) {
				words[i][j] ^= 1u << bit;
				assert(inspect() == P::ControlFlow);
				assert(!path.reference && !path.sample.binding && !path.color.source);
				words[i][j] ^= 1u << bit;
			}
		}
	}
	assert(inspect() == P::Success);
}


static void
TestMaskedColorWrite()
{
	using P = ShaderPolicy;
	uint8_t ins[16] = {0x32, 1, 0x83, 1, 4, 0, 0, 0,
		0x24, 0x7c, 0, 0x58, 0, 0, 0xc4, 0};
	P::MaskedColorWrite write;
	assert(P::DecodeMaskedColorWrite(NULL, 16, write) == P::InvalidArgument);
	for (size_t size = 0; size <= 32; ++size)
		assert((P::DecodeMaskedColorWrite(ins, size, write) == P::Success) == (size == 16));
	for (unsigned bit = 0; bit < 128; ++bit) {
		ins[bit / 8] ^= 1u << (bit & 7);
		const bool valid = bit >= 72 && bit < 80 && ins[9] >= 112 && ins[9] <= 124;
		assert((P::DecodeMaskedColorWrite(ins, 16, write) == P::Success) == valid);
		ins[bit / 8] ^= 1u << (bit & 7);
	}
	for (unsigned bti = 0; bti < 256; ++bti) {
		SetXeDescriptor(ins, 0x08031400 | bti);
		SetXeExtendedDescriptor(ins, bti << 12);
		for (unsigned reg = 0; reg < 256; ++reg) {
			ins[9] = reg;
			const bool valid = bti < 8 && reg >= 112 && reg <= 124;
			assert((P::DecodeMaskedColorWrite(ins, 16, write) == P::Success) == valid);
			if (valid) {
				assert(write.source == reg && write.binding == bti);
				P::Analysis a;
				assert(P::Analyze(ins, 16, a) == P::ControlFlow);
			} else
				assert(!write.source && !write.binding);
		}
	}
}


static void
TestProgramEndIsOnlyABoundary()
{
	using P = ShaderPolicy;
	uint8_t program[32] = {};
	const size_t last = sizeof(kV51BlorpClearShader) - 16;
	memcpy(program + 16, kV51BlorpClearShader + last, 16);
	size_t end = 123;
	assert(P::LocateProgramEnd(NULL, 32, P::kFragmentStage, end) == P::InvalidArgument && !end);
	assert(P::LocateProgramEnd(program, 31, P::kFragmentStage, end) == P::InvalidProgramSize && !end);
	assert(P::LocateProgramEnd(program, SIZE_MAX, P::kFragmentStage, end) == P::ProgramTooLarge && !end);
	assert(P::LocateProgramEnd(program, 16, P::kFragmentStage, end) == P::ExternalSideEffect && !end);
	assert(P::LocateProgramEnd(program, 32, P::kFragmentStage, end) == P::Success && end == 32);
	P::Analysis analysis;
	assert(P::FindProgramSpan(program, 32, P::kFragmentStage, analysis, end) != P::Success
		&& !end && !analysis.instructionCount);
	memcpy(program, program + 16, 16);
	assert(P::LocateProgramEnd(program, 32, P::kFragmentStage, end) == P::Success && end == 16);
	SetBits(program, 95, 92, 6);
	assert(P::LocateProgramEnd(program, 32, P::kFragmentStage, end) == P::ExternalSideEffect && !end);
}


static void
TestBroadcastFloatAddOperands()
{
	uint8_t ins[16] = {0x40, 0, 3, 0x80, 0xa0, 0x8a, 5, 0,
		4, 2, 0, 0x0a, 0, 0, 0x80, 0xbf};
	ShaderPolicy::Analysis analysis;
	for (unsigned reg = 0; reg < 128; ++reg) {
		ins[7] = 127 - reg;
		ins[9] = reg;
		for (unsigned channel = 0; channel < 8; ++channel) {
			ins[8] = 4 + channel * 32;
			for (unsigned modifier = 0; modifier < 4; ++modifier) {
				SetBits(ins, 45, 44, modifier);
				assert((ShaderPolicy::Analyze(ins, sizeof(ins), analysis)
					== ShaderPolicy::Success) == !(modifier & 1));
				assert(ShaderPolicy::Analyze(ins, sizeof(ins), ShaderPolicy::kVertexStage,
					analysis) == (modifier || ins[7] == 1 || reg == 1
						? ShaderPolicy::UnsupportedAddressing
						: ShaderPolicy::ExternalSideEffect));
			}
		}
	}
}


static void
TestExtractsSampledBindingAndSamplerReachability()
{
	uint8_t program[64] = {};
	size_t byteCount = AppendAlu(program, 0, 64); // GFX12 ADD.
	byteCount = AppendSamplerSend(program, byteCount, 9, 3);
	byteCount = AppendSamplerSend(program, byteCount, 9, 4);
	byteCount = AppendSamplerSend(program, byteCount, 12, 3);

	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(program, byteCount, analysis)
		== ShaderPolicy::Success);
	assert(analysis.instructionCount == 4);
	assert(analysis.samplerSendCount == 3);
	assert(analysis.uniquePairCount == 3);
	assert(analysis.bindingTableCount == 2);
	assert(analysis.samplerIndexMask == ((1U << 3) | (1U << 4)));
	assert(analysis.samplerIndexMaskByBindingTable[9]
		== ((1U << 3) | (1U << 4)));
	assert(analysis.samplerIndexMaskByBindingTable[12] == (1U << 3));
}

static void
TestAllowsSupportedThreeSourceAluBeforeSampleSend()
{
	uint8_t program[32] = {};
	size_t byteCount = AppendTernaryAlu(program, 0, 91); // GFX12 MAD.
	byteCount = AppendSamplerSend(program, byteCount, 7, 2);

	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(program, byteCount, analysis)
		== ShaderPolicy::Success);
	assert(analysis.instructionCount == 2);
	assert(analysis.samplerSendCount == 1);
	assert(analysis.samplerIndexMaskByBindingTable[7] == (1U << 2));
}

static void
TestAppliesPerBindingSamplerPolicy()
{
	ShaderPolicy::Analysis emptyAnalysis = {};
	ShaderPolicy::Policy emptyPolicy = {};
	assert(!ShaderPolicy::IsAllowed(emptyAnalysis, emptyPolicy));

	uint8_t program[48] = {};
	size_t byteCount = AppendSamplerSend(program, 0, 9, 3);
	byteCount = AppendSamplerSend(program, byteCount, 9, 4);
	byteCount = AppendSamplerSend(program, byteCount, 12, 3);

	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(program, byteCount, analysis)
		== ShaderPolicy::Success);

	ShaderPolicy::Policy policy = {};
	policy.allowedSamplerIndexMaskByBindingTable[9] = (1U << 3) | (1U << 4);
	policy.allowedSamplerIndexMaskByBindingTable[12] = 1U << 3;
	assert(ShaderPolicy::IsAllowed(analysis, policy));

	policy.allowedSamplerIndexMaskByBindingTable[9] &= ~(1U << 4);
	assert(!ShaderPolicy::IsAllowed(analysis, policy));
}

static void
TestRequiresAuthorizationForSupportedRenderTargetWrite()
{
	uint8_t program[32] = {};
	size_t byteCount = AppendSamplerSend(program, 0, 9, 3);
	byteCount = AppendRenderTargetWrite(program, byteCount, 5);

	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(program, byteCount, analysis)
		== ShaderPolicy::Success);
	assert(analysis.renderTargetWriteCount == 1);
	assert(analysis.renderTargetBindingMask == (1U << 5));

	ShaderPolicy::Policy policy = {};
	policy.allowedSamplerIndexMaskByBindingTable[9] = 1U << 3;
	assert(!ShaderPolicy::IsAllowed(analysis, policy));
	policy.allowRenderTargetWrite = true;
	policy.authorizedRenderTargetBindingTableIndex = 5;
	assert(ShaderPolicy::IsAllowed(analysis, policy));
	policy.authorizedRenderTargetBindingTableIndex = 4;
	assert(!ShaderPolicy::IsAllowed(analysis, policy));
	policy.authorizedRenderTargetBindingTableIndex = 5;
	policy.allowRenderTargetWrite = false;
	assert(!ShaderPolicy::IsAllowed(analysis, policy));
}

static void
TestRequiresMessageSpecificSendDestinations()
{
	uint8_t instruction[16] = {};
	size_t byteCount = AppendSamplerSend(instruction, 0, 9, 3);
	// Sampler SEND responses require a direct GRF destination.
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(instruction, byteCount, analysis)
		== ShaderPolicy::Success);

	SetBits(instruction, 50, 50, 0);
	ExpectFailure(instruction, byteCount, ShaderPolicy::ExternalSideEffect);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendRenderTargetWrite(instruction, 0, 5);
	analysis = {};
	assert(ShaderPolicy::Analyze(instruction, byteCount, analysis)
		== ShaderPolicy::Success);

	// RT_WRITE's response-less Mesa form has a null destination; a GRF
	// destination is an unsupported message variant for this policy.
	SetBits(instruction, 50, 50, 1);
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedAddressing);
}

static void
TestAllowsEotOnlyOnFinalLastTargetWrite()
{
	uint8_t program[16] = {};
	const size_t byteCount = AppendRenderTargetWrite(program, 0, 5, 0, 0,
		112);
	SetBits(program, 34, 34, 1); // Xe SEND_EOT.

	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(program, byteCount, analysis)
		== ShaderPolicy::Success);
	assert(analysis.renderTargetWriteCount == 1);
	assert(analysis.renderTargetBindingMask == (1U << 5));

	ShaderPolicy::Policy policy = {};
	policy.allowRenderTargetWrite = true;
	policy.authorizedRenderTargetBindingTableIndex = 5;
	assert(ShaderPolicy::IsAllowed(analysis, policy));
}

static void
TestRejectsEotSendPayloadOutsideReservedRegisters()
{
	const unsigned registers[] = {0, 111, 128, 255};
	for (size_t i = 0; i < sizeof(registers) / sizeof(registers[0]); ++i) {
		uint8_t instruction[16] = {};
		const size_t byteCount = AppendRenderTargetWrite(instruction, 0, 5,
			0, 0, registers[i]);
		SetBits(instruction, 34, 34, 1);
		ExpectFailure(instruction, byteCount,
			ShaderPolicy::UnsupportedAddressing);
	}
}

static void
TestAcceptsBothEotPayloadRegisterBoundaries()
{
	ShaderPolicy::Analysis analysis = {};
	const unsigned renderRegisters[] = {112, 120};
	for (size_t i = 0; i < sizeof(renderRegisters) / sizeof(renderRegisters[0]); ++i) {
		uint8_t renderInstruction[16] = {};
	const size_t renderBytes = AppendRenderTargetWrite(renderInstruction,
			0, 5, 0, 0, renderRegisters[i]);
		SetBits(renderInstruction, 34, 34, 1);
		assert(ShaderPolicy::Analyze(renderInstruction, renderBytes, analysis)
			== ShaderPolicy::Success);
	}

	const unsigned vertexRegisters[] = {112, 123};
	for (size_t i = 0; i < sizeof(vertexRegisters) / sizeof(vertexRegisters[0]); ++i) {
		uint8_t vertexInstruction[16] = {};
		const size_t vertexBytes = AppendVertexUrbWrite(vertexInstruction, 0,
			VertexUrbWriteDescriptor(), true, 0, vertexRegisters[i]);
		assert(ShaderPolicy::AnalyzeVertex(vertexInstruction, vertexBytes,
			analysis) == ShaderPolicy::Success);
	}
}

static void
TestRejectsEotPayloadThatCrossesReservedRegisterWindow()
{
	uint8_t renderInstruction[16] = {};
	const size_t renderBytes = AppendRenderTargetWrite(renderInstruction, 0,
		5, 0, 0, 121);
	SetBits(renderInstruction, 34, 34, 1);
	ExpectFailure(renderInstruction, renderBytes,
		ShaderPolicy::UnsupportedAddressing);

	uint8_t vertexInstruction[16] = {};
	const size_t vertexBytes = AppendVertexUrbWrite(vertexInstruction, 0,
		VertexUrbWriteDescriptor(), true, 0, 124);
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::AnalyzeVertex(vertexInstruction, vertexBytes, analysis)
		== ShaderPolicy::UnsupportedAddressing);
	assert(IsZero(analysis));
}

static void
TestAcceptsMesaVertexUrbWriteAsTerminalEot()
{
	uint8_t program[32] = {};
	size_t byteCount = AppendAlu(program, 0, 64);
	byteCount = AppendVertexUrbWrite(program, byteCount,
		VertexUrbWriteDescriptor());

	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::AnalyzeVertex(program, byteCount, analysis)
		== ShaderPolicy::Success);
	assert(analysis.stage == ShaderPolicy::kVertexStage);
	assert(analysis.instructionCount == 2);
	assert(analysis.urbWriteCount == 1);
	assert(analysis.renderTargetWriteCount == 0);
	assert(analysis.samplerSendCount == 0);
}

static void
TestRecognizesOnlyCapturedRm006VertexRawRead()
{
	static const uint8_t captured[16] = {
		0x31, 0x90, 0x03, 0x00, 0x00, 0x00, 0x24, 0x14,
		0x0c, 0x13, 0x06, 0xc0, 0x00, 0x00, 0x18, 0x00
	};
	uint8_t program[32] = {};
	memcpy(program, captured, sizeof(captured));
	const size_t bytes = AppendVertexUrbWrite(program, 16,
		VertexUrbWriteDescriptor());
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::AnalyzeVertex(program, bytes, analysis)
		== ShaderPolicy::Success);
	assert(analysis.vertexRawReadSendCount == 1);
	assert(analysis.vertexRawReadBtiMask == (UINT16_C(1) << 3));

	static const unsigned fields[][3] = {
		{95, 92, 9}, // HDC read-only SFID has different message semantics.
		{91, 81, 4}, // BTI 4 is not the captured transform view.
		{55, 51, 3}, // Alter response length.
		{34, 34, 1}, // Data read cannot terminate a thread.
		{18, 16, 4}, // Captured message is SIMD8 only.
		{50, 50, 0}, // Response destination must be direct.
	};
	for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
		memcpy(program, captured, sizeof(captured));
		SetBits(program, fields[i][0], fields[i][1], fields[i][2]);
		const size_t malformedBytes = AppendVertexUrbWrite(program, 16,
			VertexUrbWriteDescriptor());
		analysis = {};
		assert(ShaderPolicy::AnalyzeVertex(program, malformedBytes, analysis)
			!= ShaderPolicy::Success);
		assert(IsZero(analysis));
	}
	memcpy(program, captured, sizeof(captured));
	const size_t fragmentBytes = AppendVertexUrbWrite(program, 16,
		VertexUrbWriteDescriptor());
	analysis = {};
	assert(ShaderPolicy::Analyze(program, fragmentBytes,
		ShaderPolicy::kFragmentStage, analysis) != ShaderPolicy::Success);
	assert(IsZero(analysis));

	static const uint8_t reads[3][16] = {
		{0x31, 0x90, 0x03, 0x00, 0x00, 0x00, 0x24, 0x14,
			0x0c, 0x13, 0x06, 0xc0, 0x00, 0x00, 0x18, 0x00},
		{0x31, 0xa1, 0x03, 0x00, 0x00, 0x00, 0x24, 0x1a,
			0x0c, 0x19, 0x06, 0xc0, 0x00, 0x00, 0x18, 0x00},
		{0x31, 0x92, 0x03, 0x00, 0x00, 0x00, 0x24, 0x20,
			0x0c, 0x1f, 0x06, 0xc0, 0x00, 0x00, 0x18, 0x00}
	};
	uint8_t capturedVertex[64] = {};
	for (size_t i = 0; i < 3; ++i)
		memcpy(capturedVertex + i * 16, reads[i], 16);
	const size_t capturedBytes = AppendVertexUrbWrite(capturedVertex, 48,
		VertexUrbWriteDescriptor());
	analysis = {};
	assert(ShaderPolicy::AnalyzeVertex(capturedVertex, capturedBytes, analysis)
		== ShaderPolicy::Success);
	assert(analysis.vertexRawReadSendCount == 3);
	ShaderPolicy::Policy allowCapturedRead = {};
	assert(ShaderPolicy::IsAllowed(analysis, allowCapturedRead));
	memcpy(capturedVertex + 32, capturedVertex + 48, 16);
	analysis = {};
	assert(ShaderPolicy::AnalyzeVertex(capturedVertex, 48,
		analysis) == ShaderPolicy::Success);
	assert(!ShaderPolicy::IsAllowed(analysis, allowCapturedRead));
}

static void
TestFindsFirstOwnerValidatedTerminalShaderSpan()
{
	uint8_t program[64] = {};
	size_t byteCount = AppendAlu(program, 0, 64);
	byteCount = AppendVertexUrbWrite(program, byteCount,
		VertexUrbWriteDescriptor());
	memset(program + byteCount, 0xff, sizeof(program) - byteCount);

	ShaderPolicy::Analysis analysis = {};
	size_t exactBytes = 0;
	assert(ShaderPolicy::FindProgramSpan(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, exactBytes)
		== ShaderPolicy::Success);
	assert(exactBytes == byteCount);
	assert(analysis.stage == ShaderPolicy::kVertexStage);
	assert(analysis.instructionCount == 2);
	assert(analysis.urbEotWriteCount == 1);
}


static void
TestSpanDiagnosticIdentifiesRejectedInstruction()
{
	uint8_t program[32] = {};
	SetBits(program, 6, 0, 3); // Unsupported GFX12 instruction opcode.
	const size_t byteCount = AppendRenderTargetWrite(program, 16, 5);
	SetBits(program + 16, 34, 34, 1); // The terminal RT_WRITE must carry EOT.
	ShaderPolicy::Analysis analysis = {};
	size_t exactBytes = 0;
	ShaderPolicy::FailureTrace trace = {};
	assert(ShaderPolicy::FindProgramSpan(program, byteCount,
		ShaderPolicy::kFragmentStage, analysis, exactBytes, &trace)
		== ShaderPolicy::UnsupportedOpcode);
	assert(exactBytes == 0);
	assert(trace.valid);
	assert(trace.result == ShaderPolicy::UnsupportedOpcode);
	assert(trace.instructionOffset == 0);
	assert(trace.opcode == 3);
	assert(trace.instruction[0] == 3);
}


static void
TestAcceptsCapturedGfx12CompareAluWithKnownConditionModifier()
{
	uint8_t program[32] = {};
	const uint8_t capturedCompare[16] = {
		0x70, 0x00, 0x43, 0x80, 0xa0, 0x8a, 0x05, 0x00,
		0x04, 0x04, 0x00, 0x3a, 0x00, 0x00, 0x00, 0x00
	};
	// Exact fragment instruction captured at KSP offset 0x290 on the N100.
	memcpy(program, capturedCompare, sizeof(capturedCompare));
	size_t byteCount = AppendRenderTargetWrite(program, 16, 5);
	SetBits(program + byteCount - 16, 34, 34, 1);
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(program, byteCount,
		ShaderPolicy::kFragmentStage, analysis) == ShaderPolicy::Success);
	assert(analysis.instructionCount == 2);
	assert(analysis.renderTargetWriteCount == 1);
}


static void
TestAcceptsCapturedGfx12CompareAluWithNullDestination()
{
	uint8_t program[32] = {};
	const uint8_t capturedCompare[16] = {
		0x70, 0x00, 0x03, 0x00, 0x60, 0x86, 0x01, 0x00,
		0x04, 0x00, 0x00, 0x26, 0x00, 0x00, 0x00, 0x00
	};
	// Exact CMP with a null destination captured at KSP offset 0x2e0.
	memcpy(program, capturedCompare, sizeof(capturedCompare));
	size_t byteCount = AppendRenderTargetWrite(program, 16, 5);
	SetBits(program + byteCount - 16, 34, 34, 1);
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(program, byteCount,
		ShaderPolicy::kFragmentStage, analysis) == ShaderPolicy::Success);
	assert(analysis.instructionCount == 2);
	assert(analysis.renderTargetWriteCount == 1);
	SetBits(program, 96, 96, 1); // Nonzero immediate may not use ARF_NULL.
	assert(ShaderPolicy::Analyze(program, byteCount,
		ShaderPolicy::kFragmentStage, analysis)
		== ShaderPolicy::UnsupportedAddressing);
}


static void
TestVertexUnsignedImmediateSelect()
{
	// The instanced draws use an unsigned SIMD8 minimum with a dword literal.
	const uint8_t select[16] = {
		0x62, 0x02, 0x03, 0x00, 0x20, 0x82, 0x05, 0x17,
		0x05, 0x16, 0x46, 0x52, 0x28, 0x00, 0x00, 0x00
	};
	uint8_t program[48] = {};
	memcpy(program, select, 16);
	const size_t bytes = AppendVertexUrbWrite(program, 16, VertexUrbWriteDescriptor());
	ShaderPolicy::Analysis analysis = {};
	size_t span = 0;
	assert(ShaderPolicy::FindProgramSpan(program, bytes, ShaderPolicy::kVertexStage,
		analysis, span) == ShaderPolicy::Success);
	assert(span == bytes && analysis.urbEotWriteCount == 1);
	assert(ShaderPolicy::AnalyzeVertex(program, 16, analysis) != ShaderPolicy::Success);
	program[7] = program[9] = 127;
	SetBits(program, 95, 92, 4);
	memset(program + 12, 0xff, 4);
	assert(ShaderPolicy::AnalyzeVertex(program, bytes, analysis) == ShaderPolicy::Success);
	const unsigned invalidBits[] = {7, 11, 16, 19, 22, 24, 28, 30, 31, 32,
		35, 36, 40, 44, 46, 48, 50, 51, 63, 64, 66, 67, 79, 80, 81, 88, 93, 94, 95};
	for (unsigned bit : invalidBits) {
		memcpy(program, select, 16);
		program[bit / 8] ^= 1u << (bit % 8);
		ShaderPolicy::FailureTrace trace = {};
		assert(ShaderPolicy::Analyze(program, bytes, ShaderPolicy::kVertexStage,
			analysis, &trace) != ShaderPolicy::Success);
		assert(trace.valid && trace.instructionOffset == 0);
	}
	// Combine the V148 CMP and the V149 SEL from the instanced draw.
	const uint8_t compare[16] = {
		0x70, 0x07, 0x03, 0x00, 0x60, 0x06, 0x01, 0x00,
		0x05, 0x1b, 0x46, 0x16, 0x05, 0x0a, 0x46, 0x00
	};
	memcpy(program, compare, 16);
	memcpy(program + 16, select, 16);
	const size_t pairedBytes = AppendVertexUrbWrite(program, 32, VertexUrbWriteDescriptor());
	assert(ShaderPolicy::AnalyzeVertex(program, pairedBytes, analysis) == ShaderPolicy::Success);
	// An inline comparison does not define a predicate for the next SEL.
	memcpy(program, select, 16);
	memcpy(program + 16, select, 16);
	SetBits(program + 16, 95, 92, 0);
	SetBits(program + 16, 27, 24, 1);
	assert(ShaderPolicy::AnalyzeVertex(program, pairedBytes, analysis)
		== ShaderPolicy::ControlFlow);
}


static void
TestVertexRegisterCompareToNull()
{
	// V148 simple and instanced draws read r0 or r27 and r10.
	const uint8_t compare[16] = {
		0x70, 0x07, 0x03, 0x00, 0x60, 0x06, 0x01, 0x00,
		0x05, 0x00, 0x46, 0x16, 0x05, 0x0a, 0x46, 0x00
	};
	uint8_t program[48] = {};
	memcpy(program, compare, 16);
	const size_t bytes = AppendVertexUrbWrite(program, 16, VertexUrbWriteDescriptor());
	ShaderPolicy::Analysis analysis = {};
	const unsigned registers[] = {0, 27, 127};
	for (unsigned reg : registers) {
		program[9] = reg;
		size_t span = 0;
		assert(ShaderPolicy::FindProgramSpan(program, sizeof(program),
			ShaderPolicy::kVertexStage, analysis, span) == ShaderPolicy::Success);
		assert(span == bytes && analysis.instructionCount == 2 && analysis.urbEotWriteCount == 1);
	}
	program[13] = 127;
	SetBits(program, 95, 92, 2);
	assert(ShaderPolicy::AnalyzeVertex(program, bytes, analysis) == ShaderPolicy::Success);
	assert(ShaderPolicy::AnalyzeVertex(program, 16, analysis) != ShaderPolicy::Success);
	// Reject invalid execution controls, types, ARF writes, subregisters,
	// indirect mode, out-of-range registers and noncontiguous regions.
	const unsigned invalidBits[] = {7, 11, 16, 24, 28, 30, 31, 32, 35, 36, 40, 44,
		48, 51, 56, 64, 66, 67, 79, 80, 81, 88, 92, 96, 98, 99, 111, 112, 113, 127};
	for (unsigned bit : invalidBits) {
		memcpy(program, compare, 16);
		program[bit / 8] ^= 1u << (bit % 8);
		ShaderPolicy::FailureTrace trace = {};
		assert(ShaderPolicy::Analyze(program, bytes, ShaderPolicy::kVertexStage,
			analysis, &trace) != ShaderPolicy::Success);
		assert(trace.valid && trace.instructionOffset == 0);
	}
	// Only the flag defined by the CMP may control the following SEL.
	memcpy(program, compare, 16);
	const uint8_t select[16] = {
		0x62, 0x01, 0x03, 0x01, 0xa0, 0x0a, 0x05, 0x07,
		0x05, 0x21, 0x46, 0x0a, 0x05, 0x04, 0x46, 0x00
	};
	memcpy(program + 16, select, 16);
	const size_t selected = AppendVertexUrbWrite(program, 32, VertexUrbWriteDescriptor());
	assert(ShaderPolicy::AnalyzeVertex(program, selected, analysis) == ShaderPolicy::Success);
	SetBits(program + 16, 23, 22, 1);
	assert(ShaderPolicy::AnalyzeVertex(program, selected, analysis) == ShaderPolicy::ControlFlow);
	const size_t fragmentBytes = AppendRenderTargetWrite(program, 16, 5);
	SetBits(program + 16, 34, 34, 1);
	assert(ShaderPolicy::Analyze(program, fragmentBytes, analysis)
		== ShaderPolicy::ExternalSideEffect);
}


static void
TestRejectsGfx12CompareAluWithReservedConditionModifier()
{
	uint8_t program[32] = {};
	const uint8_t capturedCompare[16] = {
		0x70, 0x00, 0x43, 0x80, 0xa0, 0x8a, 0x05, 0x00,
		0x04, 0x04, 0x00, 0x3a, 0x00, 0x00, 0x00, 0x00
	};
	memcpy(program, capturedCompare, sizeof(capturedCompare));
	SetBits(program, 95, 92, 7); // Reserved condition modifier.
	size_t byteCount = AppendRenderTargetWrite(program, 16, 5);
	SetBits(program + byteCount - 16, 34, 34, 1);
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(program, byteCount,
		ShaderPolicy::kFragmentStage, analysis)
		== ShaderPolicy::ExternalSideEffect);
	memcpy(program, capturedCompare, sizeof(capturedCompare));
	byteCount = AppendRenderTargetWrite(program, 16, 5);
	SetBits(program + byteCount - 16, 34, 34, 1);
	SetBits(program, 96, 96, 1); // Only the captured immediate zero is admitted.
	assert(ShaderPolicy::Analyze(program, byteCount,
		ShaderPolicy::kFragmentStage, analysis)
		== ShaderPolicy::UnsupportedAddressing);
}


static void
TestRejectsFlagRegisterSelectionOnOtherAluOpcodes()
{
	uint8_t instruction[16] = {};
	const size_t byteCount = AppendAlu(instruction, 0, 64);
	SetBits(instruction, 22, 22, 1);
	ExpectFailure(instruction, byteCount, ShaderPolicy::ControlFlow);
}


static void
TestAcceptsCapturedFragmentAddUsingMatchingAccumulator()
{
	uint8_t program[32] = {};
	const uint8_t capturedAdd[16] = {
		0x40, 0x03, 0x03, 0x00, 0xa0, 0x0a, 0x01, 0x20,
		0x01, 0x20, 0x46, 0x0a, 0x24, 0x04, 0x00, 0x00
	};
	// Exact SIMD8 ADD acc0, acc0, r4 from the captured ANV fragment shader.
	memcpy(program, capturedAdd, sizeof(capturedAdd));
	size_t byteCount = AppendRenderTargetWrite(program, 16, 5);
	SetBits(program + byteCount - 16, 34, 34, 1);
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(program, byteCount,
		ShaderPolicy::kFragmentStage, analysis) == ShaderPolicy::Success);
	assert(analysis.instructionCount == 2);
	assert(analysis.renderTargetWriteCount == 1);

	SetBits(program, 63, 50, 0); // Arbitrary ARF destination is not admitted.
	assert(ShaderPolicy::Analyze(program, byteCount,
		ShaderPolicy::kFragmentStage, analysis)
		== ShaderPolicy::ExternalSideEffect);
}


static void
TestAcceptsCapturedPredicatedSelAfterCompareFlagWrite()
{
	uint8_t program[64] = {};
	const uint8_t compare[16] = {
		0x70, 0x00, 0x03, 0x00, 0x60, 0x86, 0x01, 0x00,
		0x04, 0x00, 0x00, 0x26, 0x00, 0x00, 0x00, 0x00
	};
	const uint8_t add[16] = {
		0x40, 0x03, 0x03, 0x00, 0xa0, 0x0a, 0x01, 0x20,
		0x01, 0x20, 0x46, 0x0a, 0x24, 0x04, 0x00, 0x00
	};
	const uint8_t select[16] = {
		0x62, 0x01, 0x03, 0x11, 0xa0, 0x0a, 0x05, 0x7f,
		0x01, 0x21, 0x46, 0x0a, 0x04, 0x04, 0x00, 0x00
	};
	memcpy(program, compare, sizeof(compare));
	memcpy(program + 16, add, sizeof(add));
	memcpy(program + 32, select, sizeof(select));
	size_t byteCount = AppendRenderTargetWrite(program, 48, 5);
	SetBits(program + byteCount - 16, 34, 34, 1);
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(program, byteCount,
		ShaderPolicy::kFragmentStage, analysis) == ShaderPolicy::Success);
	assert(analysis.instructionCount == 4);
	assert(analysis.renderTargetWriteCount == 1);

	// A conditional SEL reads its two operands and chooses a value.
	// Its LT modifier cannot supply the predicate for a later SEL.
	const uint8_t conditionalSelect[16] = {
		0x62, 0x00, 0x03, 0x00, 0xa0, 0x8a, 0x05, 0x7c,
		0x01, 0x20, 0x46, 0x5a, 0x00, 0x00, 0x80, 0x3f
	};
	memcpy(program + 16, conditionalSelect, 16);
	assert(ShaderPolicy::Analyze(program, byteCount,
		ShaderPolicy::kFragmentStage, analysis) == ShaderPolicy::Success);
	memcpy(program, conditionalSelect, 16);
	ShaderPolicy::FailureTrace trace = {};
	assert(ShaderPolicy::Analyze(program, byteCount, ShaderPolicy::kFragmentStage,
		analysis, &trace) == ShaderPolicy::ControlFlow);
	assert(trace.valid && trace.instructionOffset == 32 && trace.opcode == 98);
}


static void
TestRm003PredicatedImmediateSelect()
{
	const uint8_t compare[] = {
		0x70, 0x00, 0x03, 0x80, 0xa0, 0x8a, 0x01, 0x00,
		0x04, 0x04, 0x00, 0x3a, 0x00, 0x00, 0x00, 0x00
	};
	const uint8_t select[] = {
		0x62, 0x00, 0x03, 0x81, 0x20, 0x82, 0x05, 0x7f,
		0x04, 0x04, 0x00, 0x02, 0x00, 0x00, 0x80, 0x3f
	};
	uint8_t program[48] = {};
	memcpy(program, compare, sizeof(compare));
	memcpy(program + 16, select, sizeof(select));
	const size_t byteCount = AppendRenderTargetWrite(program, 32, 0);
	SetBits(program + byteCount - 16, 34, 34, 1);
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(program, byteCount, ShaderPolicy::kFragmentStage, analysis)
		== ShaderPolicy::Success);
	assert(analysis.instructionCount == 3 && analysis.renderTargetWriteCount == 1
		&& analysis.renderTargetBindingMask == 1 && analysis.samplerSendCount == 0);
	struct Mutation {
		unsigned bit;
		ShaderPolicy::Result result;
	};
	const Mutation mutations[] = {
		{22, ShaderPolicy::ControlFlow}, {28, ShaderPolicy::UnsupportedAddressing},
		{35, ShaderPolicy::UnsupportedAddressing}, {48, ShaderPolicy::UnsupportedAddressing},
		{50, ShaderPolicy::UnsupportedAddressing}, {51, ShaderPolicy::UnsupportedAddressing},
		{63, ShaderPolicy::UnsupportedAddressing}, {64, ShaderPolicy::UnsupportedAddressing},
		{66, ShaderPolicy::UnsupportedAddressing}, {67, ShaderPolicy::UnsupportedAddressing},
		{79, ShaderPolicy::UnsupportedAddressing}, {80, ShaderPolicy::UnsupportedAddressing},
		{81, ShaderPolicy::UnsupportedAddressing}, {84, ShaderPolicy::UnsupportedAddressing},
		{92, ShaderPolicy::UnsupportedAddressing}, {96, ShaderPolicy::UnsupportedAddressing}
	};
	for (const auto& mutation : mutations) {
		memcpy(program + 16, select, sizeof(select));
		program[16 + mutation.bit / 8] ^= 1u << (mutation.bit % 8);
		assert(ShaderPolicy::Analyze(program, byteCount, ShaderPolicy::kFragmentStage, analysis)
			== mutation.result);
	}
}


static void
TestRejectsPredicatedSelWithoutValidatedCompareFlag()
{
	uint8_t program[32] = {};
	const uint8_t select[16] = {
		0x62, 0x01, 0x03, 0x11, 0xa0, 0x0a, 0x05, 0x7f,
		0x01, 0x21, 0x46, 0x0a, 0x04, 0x04, 0x00, 0x00
	};
	memcpy(program, select, sizeof(select));
	size_t byteCount = AppendRenderTargetWrite(program, 16, 5);
	SetBits(program + byteCount - 16, 34, 34, 1);
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(program, byteCount,
		ShaderPolicy::kFragmentStage, analysis) == ShaderPolicy::ControlFlow);
}


static void
TestRejectsPredicatedSelUsingDifferentCompareFlag()
{
	uint8_t program[48] = {};
	const uint8_t compare[16] = {
		0x70, 0x00, 0x03, 0x00, 0x60, 0x86, 0x01, 0x00,
		0x04, 0x00, 0x00, 0x26, 0x00, 0x00, 0x00, 0x00
	};
	const uint8_t select[16] = {
		0x62, 0x01, 0x03, 0x11, 0xa0, 0x0a, 0x05, 0x7f,
		0x01, 0x21, 0x46, 0x0a, 0x04, 0x04, 0x00, 0x00
	};
	memcpy(program, compare, sizeof(compare)); // CMP writes f0.0.
	memcpy(program + 16, select, sizeof(select));
	SetBits(program + 16, 23, 22, 1); // SEL requests unproven f0.1.
	size_t byteCount = AppendRenderTargetWrite(program, 32, 5);
	SetBits(program + byteCount - 16, 34, 34, 1);
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(program, byteCount,
		ShaderPolicy::kFragmentStage, analysis) == ShaderPolicy::ControlFlow);
}


static void
TestRejectsUnpredicatedSelReadingAccumulator()
{
	uint8_t program[32] = {};
	const uint8_t select[16] = {
		0x62, 0x01, 0x03, 0x11, 0xa0, 0x0a, 0x05, 0x7f,
		0x01, 0x21, 0x46, 0x0a, 0x04, 0x04, 0x00, 0x00
	};
	memcpy(program, select, sizeof(select));
	SetBits(program, 27, 24, 0);
	SetBits(program, 28, 28, 0);
	size_t byteCount = AppendRenderTargetWrite(program, 16, 5);
	SetBits(program + byteCount - 16, 34, 34, 1);
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(program, byteCount,
		ShaderPolicy::kFragmentStage, analysis)
		== ShaderPolicy::ExternalSideEffect);
}


static void
TestAcceptsCapturedFragmentSelWithLessThanOneImmediate()
{
	uint8_t program[32] = {};
	const uint8_t capturedSelect[16] = {
		0x62, 0x00, 0x03, 0x00, 0xa0, 0x8a, 0x05, 0x7c,
		0x01, 0x20, 0x46, 0x5a, 0x00, 0x00, 0x80, 0x3f
	};
	// Exact SIMD8 SEL with LT flags and a 1.0 source immediate from N100 v11.
	memcpy(program, capturedSelect, sizeof(capturedSelect));
	size_t byteCount = AppendRenderTargetWrite(program, 16, 5);
	SetBits(program + byteCount - 16, 34, 34, 1);
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(program, byteCount,
		ShaderPolicy::kFragmentStage, analysis) == ShaderPolicy::Success);
	assert(analysis.instructionCount == 2);
	assert(analysis.renderTargetWriteCount == 1);
}


static void
TestRejectsDifferentAccumulatorOnCapturedImmediateSel()
{
	uint8_t program[32] = {};
	const uint8_t capturedSelect[16] = {
		0x62, 0x00, 0x03, 0x00, 0xa0, 0x8a, 0x05, 0x7c,
		0x01, 0x20, 0x46, 0x5a, 0x00, 0x00, 0x80, 0x3f
	};
	memcpy(program, capturedSelect, sizeof(capturedSelect));
	SetBits(program, 79, 66, 0x840); // ACC1 is outside the captured form.
	size_t byteCount = AppendRenderTargetWrite(program, 16, 5);
	SetBits(program + byteCount - 16, 34, 34, 1);
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(program, byteCount,
		ShaderPolicy::kFragmentStage, analysis)
		== ShaderPolicy::UnsupportedAddressing);
}

static void
TestSpanFinderRejectsProgramsWithoutTerminalEot()
{
	uint8_t program[32] = {};
	AppendAlu(program, 0, 64);
	ShaderPolicy::Analysis analysis;
	memset(&analysis, 0xa5, sizeof(analysis));
	size_t exactBytes = 99;
	assert(ShaderPolicy::FindProgramSpan(program, 16,
		ShaderPolicy::kVertexStage, analysis, exactBytes)
		== ShaderPolicy::ExternalSideEffect);
	assert(exactBytes == 0);
	assert(analysis.instructionCount == 0);
	assert(analysis.urbEotWriteCount == 0);
}

static void
TestSpanFinderRequiresFragmentRenderTargetEot()
{
	uint8_t program[32] = {};
	size_t byteCount = AppendRenderTargetWrite(program, 0, 0);
	SetBits(program, 34, 34, 1);
	memset(program + byteCount, 0xff, sizeof(program) - byteCount);

	ShaderPolicy::Analysis analysis = {};
	size_t exactBytes = 0;
	assert(ShaderPolicy::FindProgramSpan(program, sizeof(program),
		ShaderPolicy::kFragmentStage, analysis, exactBytes)
		== ShaderPolicy::Success);
	assert(exactBytes == 16);
	assert(analysis.stage == ShaderPolicy::kFragmentStage);
	assert(analysis.renderTargetWriteCount == 1);

	memset(program, 0, sizeof(program));
	AppendAlu(program, 0, 64);
	analysis = {};
	exactBytes = 0;
	assert(ShaderPolicy::Analyze(program, 16,
		ShaderPolicy::kFragmentStage, analysis) == ShaderPolicy::Success);
	assert(ShaderPolicy::FindProgramSpan(program, 16,
		ShaderPolicy::kFragmentStage, analysis, exactBytes)
		== ShaderPolicy::ExternalSideEffect);
	assert(exactBytes == 0);
	assert(analysis.instructionCount == 0);
}

static void
TestVertexUrbWriteCanFollowSamplerSend()
{
	uint8_t program[32] = {};
	size_t byteCount = AppendSamplerSend(program, 0, 9, 3);
	byteCount = AppendVertexUrbWrite(program, byteCount,
		VertexUrbWriteDescriptor(4, true, false, true, 0));

	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::AnalyzeVertex(program, byteCount, analysis)
		== ShaderPolicy::Success);
	assert(analysis.samplerIndexMaskByBindingTable[9] == (1U << 3));
	assert(analysis.samplerSendCount == 1);
	assert(analysis.urbWriteCount == 1);
}

static void
TestAcceptsMultipleVertexUrbWritesWithOneTerminalEot()
{
	uint8_t program[64] = {};
	size_t byteCount = AppendAlu(program, 0, 64);
	byteCount = AppendVertexUrbWrite(program, byteCount,
		VertexUrbWriteDescriptor(3, true, false, false, 0), false);
	byteCount = AppendSamplerSend(program, byteCount, 9, 3);
	byteCount = AppendVertexUrbWrite(program, byteCount,
		VertexUrbWriteDescriptor(5, true, true, true, 12));

	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::AnalyzeVertex(program, byteCount, analysis)
		== ShaderPolicy::Success);
	assert(analysis.instructionCount == 4);
	assert(analysis.urbWriteCount == 2);
	assert(analysis.urbEotWriteCount == 1);
	assert(analysis.samplerSendCount == 1);
	ShaderPolicy::Policy policy = {};
	policy.allowedSamplerIndexMaskByBindingTable[9] = 1U << 3;
	assert(ShaderPolicy::IsAllowed(analysis, policy));
}

static void
TestBoundsVertexUrbWritesByTheImmediateOffsetAndFullPayload()
{
	uint8_t instruction[16] = {};
	ShaderPolicy::Analysis analysis = {};
	size_t bytes = AppendVertexUrbWrite(instruction, 0,
		VertexUrbWriteDescriptor(6, true, false, true, 3));
	assert(ShaderPolicy::AnalyzeVertex(instruction, bytes, analysis) == ShaderPolicy::Success);
	assert(analysis.urbWriteEndBytes == 64 && !analysis.urbDynamicSlotOffset);
	assert(ShaderPolicy::FitsVertexUrbEntry(analysis, 64));
	assert(!ShaderPolicy::FitsVertexUrbEntry(analysis, 63));

	bytes = AppendVertexUrbWrite(instruction, 0,
		VertexUrbWriteDescriptor(6, true, true, false, 0));
	assert(ShaderPolicy::AnalyzeVertex(instruction, bytes, analysis) == ShaderPolicy::Success);
	assert(analysis.urbDynamicSlotOffset);
	assert(!ShaderPolicy::FitsVertexUrbEntry(analysis, 64));
}

static void
TestAcceptsSplitUrbWriteWithProvenHandleAndCheckedPayload()
{
	uint8_t program[64] = {};
	// mov(8) r127:ud, r1<8,8,1>:ud, with all lanes enabled.
	uint8_t* move = program;
	SetBits(move, 6, 0, 97);
	SetBits(move, 18, 16, 3);
	SetBits(move, 31, 31, 1);
	SetBits(move, 39, 36, 2);
	SetBits(move, 43, 40, 2);
	SetBits(move, 49, 48, 1);
	SetBits(move, 50, 50, 1);
	SetBits(move, 63, 56, 127);
	SetBits(move, 65, 64, 1);
	SetBits(move, 66, 66, 1);
	SetBits(move, 79, 72, 1);
	SetBits(move, 87, 80, 0x46);
	// sync.nop with a bounded register-distance dependency.
	uint8_t* sync = program + 16;
	SetBits(sync, 6, 0, 1);
	SetBits(sync, 15, 8, 1);
	SetBits(sync, 31, 31, 1);
	SetBits(sync, 49, 48, 1);

	const size_t bytes = AppendVertexUrbWrite(program, 32,
		VertexUrbWriteDescriptor(1, true, false, false, 2), true, 4U << 6, 127);
	uint8_t* send = program + 32;
	SetBits(send, 98, 98, 1);
	SetBits(send, 111, 104, 123);
	ShaderPolicy::Analysis analysis = {};
	size_t exact = 0;
	auto findSpan = [&] {
		return ShaderPolicy::FindProgramSpan(program, bytes, ShaderPolicy::kVertexStage,
			analysis, exact);
	};
	assert(findSpan() == ShaderPolicy::Success);
	assert(exact == 48 && analysis.urbWriteEndBytes == 48);

	uint8_t sampled[64] = {};
	AppendSamplerSend(sampled, 0, 9, 3);
	SetBits(sampled, 63, 56, 1); // A response overwrites the incoming handle.
	memcpy(sampled + 16, program, bytes);
	assert(ShaderPolicy::FindProgramSpan(sampled, sizeof(sampled),
		ShaderPolicy::kVertexStage, analysis, exact) == ShaderPolicy::UnsupportedMessage);

	SetBits(move, 79, 72, 2); // An unrelated incoming GRF is not a URB handle.
	assert(findSpan() == ShaderPolicy::UnsupportedMessage && exact == 0);
	SetBits(move, 79, 72, 1);
	SetBits(send, 111, 104, 126); // The split data extends past the last GRF.
	assert(findSpan() == ShaderPolicy::UnsupportedMessage);
	SetBits(send, 111, 104, 123);
	SetBits(sync, 15, 8, 8); // An out-of-policy scoreboard control.
	assert(findSpan() == ShaderPolicy::UnsupportedOpcode);
}

static void
TestAcceptsSimd8SingleSourceRenderTargetWrite()
{
	uint8_t program[32] = {};
	const size_t bytes = AppendRenderTargetWrite(program, 0, 0);
	SetBits(program, 18, 16, 3);
	SetBits(program, 34, 34, 1);
	const uint32_t simd8Descriptor = (4U << 25) | (12U << 14) | (0x14U << 8);
	SetXeDescriptor(program, simd8Descriptor);

	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(program, bytes, ShaderPolicy::kFragmentStage,
		analysis) == ShaderPolicy::Success);
	assert(analysis.renderTargetBindingMask == 1);
	SetXeDescriptor(program, simd8Descriptor ^ (4U << 8)); // Width/subtype mismatch.
	// A second terminal must not conceal the first program's rejection.
	AppendRenderTargetWrite(program, bytes, 0);
	SetBits(program + bytes, 34, 34, 1);
	size_t exact = 0;
	assert(ShaderPolicy::FindProgramSpan(program, sizeof(program),
		ShaderPolicy::kFragmentStage, analysis, exact) == ShaderPolicy::UnsupportedMessage);
	assert(exact == 0);
}

static void
TestV52BlorpCopyProgramsRequireTexelLoadAuthorization()
{
	const uint8_t* const programs[] = {kV52BlorpReadback, kV52BlorpUpload};
	const size_t sizes[] = {sizeof(kV52BlorpReadback), sizeof(kV52BlorpUpload)};
	for (size_t i = 0; i < 2; ++i) {
		ShaderPolicy::Analysis analysis = {};
		size_t bytes = 0;
		assert(ShaderPolicy::FindProgramSpan(programs[i], sizes[i],
			ShaderPolicy::kFragmentStage, analysis, bytes)
			== ShaderPolicy::Success);
		assert(bytes == sizes[i]);
		assert(analysis.samplerSendCount == 1);
		assert(analysis.usesSamplerLoadLz);
		assert(analysis.samplerIndexMaskByBindingTable[1] == 1);
		assert(analysis.renderTargetBindingMask == 1);

		ShaderPolicy::Policy policy = {};
		policy.allowedSamplerIndexMaskByBindingTable[1] = 1;
		policy.allowRenderTargetWrite = true;
		assert(!ShaderPolicy::IsAllowed(analysis, policy));
		policy.allowSamplerLoadLz = true;
		assert(ShaderPolicy::IsAllowed(analysis, policy));
		policy.allowedSamplerIndexMaskByBindingTable[1] = 0;
		assert(!ShaderPolicy::IsAllowed(analysis, policy));
	}
}


static void
TestAcceptsV52BlorpCopyPackedCoordinateAdd()
{
	// First instruction in both captured V52 BLORP copy programs.
	const uint8_t captured[16] = {
		0x40, 0x00, 0x04, 0x80, 0x10, 0x81, 0x05, 0x02,
		0x44, 0x01, 0x14, 0x04, 0x10, 0x10, 0x00, 0x11,
	};
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(captured, sizeof(captured), analysis)
		== ShaderPolicy::Success);
	assert(analysis.instructionCount == 1 && analysis.samplerSendCount == 0
		&& analysis.renderTargetWriteCount == 0);

	uint8_t instruction[sizeof(captured)];
	memcpy(instruction, captured, sizeof(instruction));
	SetBits(instruction, 71, 67, 26);
	assert(ShaderPolicy::Analyze(instruction, sizeof(instruction), analysis)
		== ShaderPolicy::UnsupportedAddressing);

	memcpy(instruction, captured, sizeof(instruction));
	SetBits(instruction, 55, 51, 2);
	assert(ShaderPolicy::Analyze(instruction, sizeof(instruction), analysis)
		== ShaderPolicy::UnsupportedAddressing);

	memcpy(instruction, captured, sizeof(instruction));
	SetBits(instruction, 79, 72, 128);
	assert(ShaderPolicy::Analyze(instruction, sizeof(instruction), analysis)
		== ShaderPolicy::UnsupportedAddressing);

	memcpy(instruction, captured, sizeof(instruction));
	SetBits(instruction, 91, 88, 0);
	assert(ShaderPolicy::Analyze(instruction, sizeof(instruction), analysis)
		== ShaderPolicy::UnsupportedAddressing);
}


static void
TestAcceptsV52BlorpCopyMadWithLocalAccumulator()
{
	// Instruction at byte 112 of the captured V52 BLORP readback shader.
	const uint8_t captured[16] = {
		0x5b, 0x01, 0x03, 0x00, 0xa0, 0x02, 0x04, 0x03,
		0xe4, 0x04, 0x0a, 0x0a, 0x01, 0x21, 0x64, 0x04,
	};
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(captured, sizeof(captured), analysis)
		== ShaderPolicy::Success);
	assert(analysis.instructionCount == 1 && analysis.samplerSendCount == 0
		&& analysis.renderTargetWriteCount == 0);

	uint8_t instruction[sizeof(captured)];
	memcpy(instruction, captured, sizeof(instruction));
	SetBits(instruction, 111, 104, 0x22);
	assert(ShaderPolicy::Analyze(instruction, sizeof(instruction), analysis)
		== ShaderPolicy::ExternalSideEffect);

	memcpy(instruction, captured, sizeof(instruction));
	SetBits(instruction, 79, 72, 128);
	assert(ShaderPolicy::Analyze(instruction, sizeof(instruction), analysis)
		== ShaderPolicy::ExternalSideEffect);

	memcpy(instruction, captured, sizeof(instruction));
	SetBits(instruction, 119, 115, 30);
	assert(ShaderPolicy::Analyze(instruction, sizeof(instruction), analysis)
		== ShaderPolicy::ExternalSideEffect);
}


static void
TestAcceptsCapturedV52SplitTextureSample()
{
	ShaderPolicy::Analysis analysis = {};
	size_t bytes = 0;
	assert(ShaderPolicy::FindProgramSpan(kV52TextureShader,
		sizeof(kV52TextureShader), ShaderPolicy::kFragmentStage, analysis, bytes)
		== ShaderPolicy::Success);
	assert(bytes == sizeof(kV52TextureShader));
	assert(analysis.samplerSendCount == 1);
	assert(!analysis.usesSamplerLoadLz);
	assert(analysis.samplerIndexMaskByBindingTable[2] == 1);
	assert(analysis.renderTargetBindingMask == 1);

	ShaderPolicy::Policy policy = {};
	policy.allowRenderTargetWrite = true;
	policy.allowedSamplerIndexMaskByBindingTable[2] = 1;
	assert(ShaderPolicy::IsAllowed(analysis, policy));
	policy.allowedSamplerIndexMaskByBindingTable[2] = 0;
	policy.allowedSamplerIndexMaskByBindingTable[1] = 1;
	assert(!ShaderPolicy::IsAllowed(analysis, policy));
}


static void
TestRejectsMalformedV52SplitTextureSample()
{
	const size_t sampler = 64;
	uint8_t program[sizeof(kV52TextureShader)];
	ShaderPolicy::Analysis analysis = {};

	memcpy(program, kV52TextureShader, sizeof(program));
	SetXeExtendedDescriptor(program + sampler, UINT32_C(2) << 6);
	assert(ShaderPolicy::Analyze(program, sizeof(program), analysis)
		== ShaderPolicy::UnsupportedAddressing);

	memcpy(program, kV52TextureShader, sizeof(program));
	SetBits(program + sampler, 98, 98, 0);
	assert(ShaderPolicy::Analyze(program, sizeof(program), analysis)
		== ShaderPolicy::UnsupportedAddressing);

	memcpy(program, kV52TextureShader, sizeof(program));
	SetBits(program + sampler, 111, 104, 0);
	assert(ShaderPolicy::Analyze(program, sizeof(program), analysis)
		== ShaderPolicy::UnsupportedAddressing);

	memcpy(program, kV52TextureShader, sizeof(program));
	SetBits(program + sampler, 63, 56, 125);
	assert(ShaderPolicy::Analyze(program, sizeof(program), analysis)
		== ShaderPolicy::UnsupportedAddressing);

	memcpy(program, kV52TextureShader, sizeof(program));
	SetBits(program + sampler, 111, 104, 127);
	assert(ShaderPolicy::Analyze(program, sizeof(program), analysis)
		== ShaderPolicy::UnsupportedAddressing);
}


static void
TestRejectsUnmatchedSamplerCompletionWait()
{
	const size_t sampler = 64;
	const size_t sync = 80;
	uint8_t program[sizeof(kV52TextureShader) + 16];
	ShaderPolicy::Analysis analysis = {};

	memcpy(program, kV52TextureShader, sizeof(kV52TextureShader));
	SetBits(program + sync, 15, 8, 0x21);
	assert(ShaderPolicy::Analyze(program, sizeof(kV52TextureShader), analysis)
		== ShaderPolicy::UnsupportedOpcode);

	memcpy(program, kV52TextureShader, sizeof(kV52TextureShader));
	SetBits(program + sampler, 15, 8, 0x00);
	assert(ShaderPolicy::Analyze(program, sizeof(kV52TextureShader), analysis)
		== ShaderPolicy::UnsupportedOpcode);

	memcpy(program, kV52TextureShader, sync);
	memset(program + sync, 0, 16);
	program[sync] = 96;
	memcpy(program + sync + 16, kV52TextureShader + sync,
		sizeof(kV52TextureShader) - sync);
	assert(ShaderPolicy::Analyze(program, sizeof(program), analysis)
		== ShaderPolicy::UnsupportedOpcode);
}


static void
TestAcceptsCapturedV51Simd8SplitRenderTargetWrite()
{
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(kV51BlorpClearShader,
		sizeof(kV51BlorpClearShader), ShaderPolicy::kFragmentStage, analysis)
		== ShaderPolicy::Success);
	assert(analysis.instructionCount == 5);
	assert(analysis.renderTargetWriteCount == 1);
	assert(analysis.renderTargetBindingMask == 1);
	assert(analysis.samplerSendCount == 0);

	ShaderPolicy::Policy policy = {};
	policy.allowRenderTargetWrite = true;
	policy.authorizedRenderTargetBindingTableIndex = 0;
	assert(ShaderPolicy::IsAllowed(analysis, policy));
	policy.authorizedRenderTargetBindingTableIndex = 1;
	assert(!ShaderPolicy::IsAllowed(analysis, policy));

	size_t exact = 0;
	assert(ShaderPolicy::FindProgramSpan(kV51BlorpClearShader,
		sizeof(kV51BlorpClearShader), ShaderPolicy::kFragmentStage,
		analysis, exact) == ShaderPolicy::Success);
	assert(exact == sizeof(kV51BlorpClearShader));
}

static void
TestRejectsMalformedCapturedV51SplitRenderTargetPayloads()
{
	uint8_t program[sizeof(kV51BlorpClearShader)];
	ShaderPolicy::Analysis analysis = {};
	const size_t send = sizeof(program) - 16;
	memcpy(program, kV51BlorpClearShader, sizeof(program));
	SetXeExtendedDescriptor(program + send, UINT32_C(4) << 6);
	assert(ShaderPolicy::Analyze(program, sizeof(program), analysis)
		== ShaderPolicy::UnsupportedMessage);

	memcpy(program, kV51BlorpClearShader, sizeof(program));
	SetXeExtendedDescriptor(program + send, (UINT32_C(1) << 12)
		| (UINT32_C(3) << 6));
	assert(ShaderPolicy::Analyze(program, sizeof(program), analysis)
		== ShaderPolicy::UnsupportedMessage);

	memcpy(program, kV51BlorpClearShader, sizeof(program));
	SetBits(program + send, 111, 104, 111);
	assert(ShaderPolicy::Analyze(program, sizeof(program), analysis)
		== ShaderPolicy::UnsupportedMessage);

	memcpy(program, kV51BlorpClearShader, sizeof(program));
	SetBits(program + send, 111, 104, 125);
	assert(ShaderPolicy::Analyze(program, sizeof(program), analysis)
		== ShaderPolicy::UnsupportedMessage);

	memcpy(program, kV51BlorpClearShader, sizeof(program));
	SetBits(program + send, 111, 104, 126);
	assert(ShaderPolicy::Analyze(program, sizeof(program), analysis)
		== ShaderPolicy::UnsupportedMessage);

	memcpy(program, kV51BlorpClearShader, sizeof(program));
	SetBits(program + send, 98, 98, 0);
	assert(ShaderPolicy::Analyze(program, sizeof(program), analysis)
		== ShaderPolicy::UnsupportedMessage);

	memcpy(program, kV51BlorpClearShader, sizeof(program));
	SetBits(program + send, 79, 72, 128);
	assert(ShaderPolicy::Analyze(program, sizeof(program), analysis)
		== ShaderPolicy::UnsupportedAddressing);

	memcpy(program, kV51BlorpClearShader, sizeof(program));
	SetBits(program + send, 34, 34, 0); // Split form is terminal EOT only.
	assert(ShaderPolicy::Analyze(program, sizeof(program), analysis)
		== ShaderPolicy::UnsupportedMessage);

	memcpy(program, kV51BlorpClearShader, sizeof(program));
	SetXeDescriptor(program + send, UINT32_C(0x02030400)); // Clear Last RT.
	assert(ShaderPolicy::Analyze(program, sizeof(program), analysis)
		== ShaderPolicy::ExternalSideEffect);

	memcpy(program, kV51BlorpClearShader, sizeof(program));
	SetXeDescriptor(program + send, UINT32_C(0x02131400)); // Response length 1.
	assert(ShaderPolicy::Analyze(program, sizeof(program), analysis)
		== ShaderPolicy::UnsupportedMessage);

	memcpy(program, kV51BlorpClearShader, sizeof(program));
	SetXeDescriptor(program + send, UINT32_C(0x020b1400)); // Header present.
	assert(ShaderPolicy::Analyze(program, sizeof(program), analysis)
		== ShaderPolicy::UnsupportedAddressing);

	memcpy(program, kV51BlorpClearShader, sizeof(program));
	SetBits(program + send, 18, 16, 4);
	assert(ShaderPolicy::Analyze(program, sizeof(program), analysis)
		== ShaderPolicy::UnsupportedMessage);

	memcpy(program, kV51BlorpClearShader, sizeof(program));
	SetBits(program + send, 34, 34, 0);
	size_t exact = 0;
	assert(ShaderPolicy::FindProgramSpan(program, sizeof(program),
		ShaderPolicy::kFragmentStage, analysis, exact)
		== ShaderPolicy::ExternalSideEffect);
	assert(exact == 0);

	uint8_t trailing[sizeof(kV51BlorpClearShader) + 16] = {};
	memcpy(trailing, kV51BlorpClearShader, sizeof(kV51BlorpClearShader));
	SetBits(trailing + sizeof(kV51BlorpClearShader), 6, 0, 96);
	assert(ShaderPolicy::Analyze(trailing, sizeof(trailing),
		ShaderPolicy::kFragmentStage, analysis)
		== ShaderPolicy::ExternalSideEffect);
}

static void
TestRejectsVertexUrbWriteInFragmentStageAndNonterminalForms()
{
	uint8_t program[32] = {};
	const size_t vertexBytes = AppendVertexUrbWrite(program, 0,
		VertexUrbWriteDescriptor());
	ExpectFailure(program, vertexBytes, ShaderPolicy::ExternalSideEffect);

	memset(program, 0, sizeof(program));
	const size_t nonEotBytes = AppendVertexUrbWrite(program, 0,
		VertexUrbWriteDescriptor(), false);
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::AnalyzeVertex(program, nonEotBytes, analysis)
		== ShaderPolicy::ExternalSideEffect);
	assert(IsZero(analysis));

	memset(program, 0, sizeof(program));
	size_t byteCount = AppendVertexUrbWrite(program, 0,
		VertexUrbWriteDescriptor());
	byteCount = AppendAlu(program, byteCount, 64);
	assert(ShaderPolicy::AnalyzeVertex(program, byteCount, analysis)
		== ShaderPolicy::ExternalSideEffect);
	assert(IsZero(analysis));

	memset(program, 0, sizeof(program));
	byteCount = AppendRenderTargetWrite(program, 0, 0);
	byteCount = AppendVertexUrbWrite(program, byteCount,
		VertexUrbWriteDescriptor());
	assert(ShaderPolicy::AnalyzeVertex(program, byteCount, analysis)
		== ShaderPolicy::ExternalSideEffect);
	assert(IsZero(analysis));
}

static void
TestRejectsMalformedVertexUrbTerminalDescriptors()
{
	struct Case { uint32_t descriptor; uint8_t destinationFile; };
	const Case cases[] = {
		{VertexUrbWriteDescriptor(0), 0},
		{VertexUrbWriteDescriptor(5, false), 0},
		{VertexUrbWriteDescriptor() | (1U << 20), 0},
		{VertexUrbWriteDescriptor() | (1U << 29), 0},
		{VertexUrbWriteDescriptor(), 1},
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		uint8_t instruction[16] = {};
		const size_t byteCount = AppendVertexUrbWrite(instruction, 0,
			cases[i].descriptor);
		SetBits(instruction, 50, 50, cases[i].destinationFile);
		ShaderPolicy::Analysis analysis = {};
		assert(ShaderPolicy::AnalyzeVertex(instruction, byteCount, analysis)
			== ShaderPolicy::UnsupportedMessage);
		assert(IsZero(analysis));
	}

	uint8_t instruction[16] = {};
	const size_t byteCount = AppendVertexUrbWrite(instruction, 0,
		VertexUrbWriteDescriptor(), true, UINT32_C(1) << 12);
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::AnalyzeVertex(instruction, byteCount, analysis)
		== ShaderPolicy::UnsupportedMessage);
	assert(IsZero(analysis));
}

static void
TestRejectsEotUrbPayloadOutsideReservedRegisters()
{
	const unsigned registers[] = {0, 111, 128, 255};
	for (size_t i = 0; i < sizeof(registers) / sizeof(registers[0]); ++i) {
		uint8_t instruction[16] = {};
		const size_t byteCount = AppendVertexUrbWrite(instruction, 0,
			VertexUrbWriteDescriptor(), true, 0, registers[i]);
		ShaderPolicy::Analysis analysis = {};
		assert(ShaderPolicy::AnalyzeVertex(instruction, byteCount, analysis)
			== ShaderPolicy::UnsupportedAddressing);
		assert(IsZero(analysis));
	}
}

static void
TestRejectsEotOnSampler()
{
	uint8_t instruction[16] = {};
	size_t byteCount = AppendSamplerSend(instruction, 0, 9, 3);
	SetBits(instruction, 34, 34, 1); // EOT is not allowed on sampler SEND.
	ExpectFailure(instruction, byteCount, ShaderPolicy::ExternalSideEffect);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendSamplerSend(instruction, 0, 9, 3);
	SetBits(instruction, 6, 0, 50); // SENDC sampler remains unsupported.
	SetBits(instruction, 34, 34, 1);
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedOpcode);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendSamplerSend(instruction, 0, 9, 3);
	SetBits(instruction, 6, 0, 50);
	SetBits(instruction, 95, 92, 15); // SENDC UGM also remains unsupported.
	SetBits(instruction, 34, 34, 1);
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedOpcode);
}

static void
TestRejectsEotWithoutLastTargetAndBeforeTrailingInstruction()
{
	uint8_t program[32] = {};
	size_t byteCount = AppendRenderTargetWrite(program, 0, 5);
	SetXeDescriptor(program, RenderTargetWriteDescriptor(5, 0, false));
	SetBits(program, 34, 34, 1); // EOT requires the last-RT descriptor hint.
	ExpectFailure(program, byteCount, ShaderPolicy::ExternalSideEffect);

	memset(program, 0, sizeof(program));
	byteCount = AppendRenderTargetWrite(program, 0, 5);
	SetBits(program, 6, 0, 49); // Plain SEND RT_WRITE cannot terminate the shader.
	SetBits(program, 34, 34, 1);
	ExpectFailure(program, byteCount, ShaderPolicy::ExternalSideEffect);

	memset(program, 0, sizeof(program));
	byteCount = AppendRenderTargetWrite(program, 0, 5);
	SetBits(program, 34, 34, 1);
	SetBits(program + 16, 6, 0, 96); // NOP after EOT.
	ExpectFailure(program, byteCount + 16, ShaderPolicy::ExternalSideEffect);
}

static void
TestRejectsUnsupportedRenderTargetWriteVariants()
{
	uint8_t instruction[16] = {};
	size_t byteCount = AppendRenderTargetWrite(instruction, 0, 5, 4);
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedMessage);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendRenderTargetWrite(instruction, 0, 5);
	SetBits(instruction, 6, 0, 49); // Only Mesa's checked SENDC form is in scope.
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedOpcode);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendRenderTargetWrite(instruction, 0, 5);
	SetXeDescriptor(instruction,
		RenderTargetWriteDescriptor(5) | (1U << 20)); // Nonzero response length.
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedMessage);

	const unsigned unsupportedMessageLengths[] = {7, 9};
	for (size_t i = 0; i < sizeof(unsupportedMessageLengths)
		/ sizeof(unsupportedMessageLengths[0]); i++) {
		memset(instruction, 0, sizeof(instruction));
		byteCount = AppendRenderTargetWrite(instruction, 0, 5);
		SetXeDescriptor(instruction,
			(RenderTargetWriteDescriptor(5) & ~(0xfU << 25))
				| (unsupportedMessageLengths[i] << 25));
		ExpectFailure(instruction, byteCount,
			ShaderPolicy::UnsupportedMessage);
	}

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendRenderTargetWrite(instruction, 0, 5);
	SetBits(instruction, 39, 39, 1); // SEND_EX_BSO.
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedAddressing);

	const unsigned unsupportedSendFields[] = {35, 46, 47};
	for (size_t i = 0; i < sizeof(unsupportedSendFields)
		/ sizeof(unsupportedSendFields[0]); i++) {
		memset(instruction, 0, sizeof(instruction));
		byteCount = AppendRenderTargetWrite(instruction, 0, 5);
		SetBits(instruction, unsupportedSendFields[i],
			unsupportedSendFields[i], 1);
		ExpectFailure(instruction, byteCount,
			ShaderPolicy::UnsupportedAddressing);
	}

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendRenderTargetWrite(instruction, 0, 5, 0, 6U << 12);
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedAddressing);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendRenderTargetWrite(instruction, 0, 5, 0, 4U << 12);
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedAddressing);
}

static void
TestRejectsDynamicAndBindlessResourceAddressing()
{
	uint8_t instruction[16] = {};
	size_t byteCount = AppendSamplerSend(instruction, 0, 9, 3);
	SetBits(instruction, 48, 48, 1); // Descriptor comes from a register.
	ExpectFailure(instruction, byteCount, ShaderPolicy::DynamicDescriptor);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendSamplerSend(instruction, 0, 9, 3);
	SetBits(instruction, 49, 49, 1); // Extended descriptor comes from a register.
	ExpectFailure(instruction, byteCount, ShaderPolicy::DynamicDescriptor);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendSamplerSend(instruction, 0, 252, 3);
	ExpectFailure(instruction, byteCount, ShaderPolicy::BindlessResource);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendSamplerSend(instruction, 0, 253, 3);
	ExpectFailure(instruction, byteCount, ShaderPolicy::BindlessResource);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendSamplerSend(instruction, 0, 9, 3);
	SetXeDescriptor(instruction,
		SamplerDescriptor(9, 3, 0, 1, true));
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedAddressing);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendSamplerSend(instruction, 0, 9, 3, 0, 1U << 20);
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedAddressing);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendSamplerSend(instruction, 0, 9, 3);
	SetXeDescriptor(instruction,
		SamplerDescriptor(9, 3, 0, 1) | (UINT32_C(1) << 31));
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedMessage);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendSamplerSend(instruction, 0, 9, 3);
	SetBits(instruction, 39, 39, 1); // SEND_EX_BSO must stay clear.
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedAddressing);
}

static void
TestEnforcesGfx120TypedSurfaceBindingTableLimit()
{
	uint8_t instruction[16] = {};
	size_t byteCount = AppendSamplerSend(instruction, 0, 239, 3);
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(instruction, byteCount, analysis)
		== ShaderPolicy::Success);
	assert(analysis.samplerIndexMaskByBindingTable[239] == (1U << 3));

	const unsigned unsupportedIndices[] = {240, 251};
	for (size_t i = 0; i < sizeof(unsupportedIndices)
			/ sizeof(unsupportedIndices[0]); i++) {
		memset(instruction, 0, sizeof(instruction));
		byteCount = AppendSamplerSend(instruction, 0,
			unsupportedIndices[i], 3);
		ExpectFailure(instruction, byteCount,
			ShaderPolicy::UnsupportedAddressing);
	}
}

static void
TestRejectsOversizedSamplerPayload()
{
	uint8_t instruction[16] = {};
	const size_t byteCount = AppendSamplerSend(instruction, 0, 9, 3);
	SetXeDescriptor(instruction,
		SamplerDescriptor(9, 3, 0, 1, false, 12));
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedMessage);
}

static void
TestAllowsMaximumSamplerPayload()
{
	uint8_t instruction[16] = {};
	const size_t byteCount = AppendSamplerSend(instruction, 0, 9, 3);
	SetXeDescriptor(instruction,
		SamplerDescriptor(9, 3, 0, 1, false, 11));

	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(instruction, byteCount, analysis)
		== ShaderPolicy::Success);
	assert(analysis.samplerSendCount == 1);
	assert(analysis.samplerIndexMaskByBindingTable[9] == (1U << 3));
}

static void
TestAcceptsSamplerResponseLengthComponentGroups()
{
	const unsigned simdModes[] = {1, 5, 2, 6};
	for (size_t modeIndex = 0;
		modeIndex < sizeof(simdModes) / sizeof(simdModes[0]); modeIndex++) {
		const unsigned simdMode = simdModes[modeIndex];
		const unsigned lanes = simdMode == 1 || simdMode == 5 ? 8 : 16;
		for (unsigned returnFormat16 = 0; returnFormat16 <= 1;
			returnFormat16++) {
			const unsigned bytesPerElement = returnFormat16 ? 2 : 4;
			const unsigned grfsPerComponent =
				(bytesPerElement * lanes + 31) / 32;
			for (unsigned components = 1; components <= 4; components++) {
				uint8_t instruction[16] = {};
				const size_t byteCount = AppendSamplerSend(instruction, 0, 9, 3,
					0, 0, simdMode, returnFormat16 != 0,
					components * grfsPerComponent);
				ShaderPolicy::Analysis analysis = {};
				assert(ShaderPolicy::Analyze(instruction, byteCount, analysis)
					== ShaderPolicy::Success);
				assert(analysis.samplerSendCount == 1);
			}
		}
	}
}

static void
TestRejectsInvalidSamplerResponseLengthGroups()
{
	uint8_t instruction[16] = {};
	size_t byteCount = AppendSamplerSend(instruction, 0, 9, 3,
		0, 0, 2, false, 10); // Aligned but above the four-component maximum.
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedMessage);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendSamplerSend(instruction, 0, 9, 3,
		0, 0, 2, false, 1); // Not an integral SIMD16 component group.
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedMessage);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendSamplerSend(instruction, 0, 9, 3,
		0, 0, 2, false, 0);
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedMessage);
}

static void
TestRejectsCompareSamplerMessagesAndWideDerivatives()
{
	const unsigned compareTypes[] = {3, 5, 6};
	for (size_t i = 0;
		i < sizeof(compareTypes) / sizeof(compareTypes[0]); i++) {
		uint8_t instruction[16] = {};
		const size_t byteCount = AppendSamplerSend(instruction, 0, 9, 3,
			compareTypes[i]);
		ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedMessage);
	}

	const unsigned wideModes[] = {2, 6};
	for (size_t i = 0; i < sizeof(wideModes) / sizeof(wideModes[0]); i++) {
		uint8_t instruction[16] = {};
		const size_t byteCount = AppendSamplerSend(instruction, 0, 9, 3,
			4, 0, wideModes[i]);
		ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedMessage);
	}

	const unsigned narrowModes[] = {1, 5};
	for (size_t i = 0; i < sizeof(narrowModes) / sizeof(narrowModes[0]); i++) {
		uint8_t instruction[16] = {};
		const size_t byteCount = AppendSamplerSend(instruction, 0, 9, 3,
			4, 0, narrowModes[i]);
		ShaderPolicy::Analysis analysis = {};
		assert(ShaderPolicy::Analyze(instruction, byteCount, analysis)
			== ShaderPolicy::Success);
	}
}

static void
TestRejectsSideEffectsControlFlowAndUnsupportedMessages()
{
	uint8_t instruction[16] = {};
	size_t byteCount = AppendSamplerSend(instruction, 0, 9, 3);
	SetBits(instruction, 95, 92, 15); // GEN_SFID_UGM.
	ExpectFailure(instruction, byteCount, ShaderPolicy::ExternalSideEffect);

	memset(instruction, 0, sizeof(instruction));
	SetBits(instruction, 6, 0, 50); // SENDC has check-TDR semantics.
	ExpectFailure(instruction, 16, ShaderPolicy::UnsupportedOpcode);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendSamplerSend(instruction, 0, 9, 3);
	SetBits(instruction, 6, 0, 50);
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedOpcode);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendSamplerSend(instruction, 0, 9, 3);
	SetBits(instruction, 6, 0, 50);
	SetBits(instruction, 95, 92, 15); // UGM SENDC remains outside the subset.
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedOpcode);

	memset(instruction, 0, sizeof(instruction));
	SetBits(instruction, 6, 0, 34); // IF.
	ExpectFailure(instruction, 16, ShaderPolicy::ControlFlow);

	memset(instruction, 0, sizeof(instruction));
	SetBits(instruction, 6, 0, 127);
	ExpectFailure(instruction, 16, ShaderPolicy::UnsupportedOpcode);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendSamplerSend(instruction, 0, 9, 3, 7);
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedMessage);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendSamplerSend(instruction, 0, 9, 3);
	SetBits(instruction, 34, 34, 1); // EOT is not a sampled-image effect.
	ExpectFailure(instruction, byteCount, ShaderPolicy::ExternalSideEffect);
}

static void
TestRejectsIndirectAluOperandsAndArchitecturalRegisters()
{
	uint8_t instruction[16] = {};
	size_t byteCount = AppendAlu(instruction, 0, 64);
	SetBits(instruction, 35, 35, 1); // Indirect destination.
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedAddressing);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendAlu(instruction, 0, 64);
	SetBits(instruction, 80, 80, 1); // Indirect source 0.
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedAddressing);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendAlu(instruction, 0, 64);
	SetBits(instruction, 112, 112, 1); // Indirect source 1.
	ExpectFailure(instruction, byteCount, ShaderPolicy::UnsupportedAddressing);

	memset(instruction, 0, sizeof(instruction));
	byteCount = AppendAlu(instruction, 0, 64);
	SetBits(instruction, 50, 50, 0); // ARF destination.
	ExpectFailure(instruction, byteCount, ShaderPolicy::ExternalSideEffect);
}

static void
TestRejectsMalformedAndOverBoundSpans()
{
	uint8_t instruction[16] = {};
	ExpectFailure(NULL, sizeof(instruction), ShaderPolicy::InvalidArgument);
	ExpectFailure(instruction, 0, ShaderPolicy::InvalidProgramSize);
	ExpectFailure(instruction, 7, ShaderPolicy::InvalidProgramSize);
	SetBits(instruction, 6, 0, 96); // Full-size encoding truncated at eight bytes.
	ExpectFailure(instruction, 8, ShaderPolicy::TruncatedInstruction);
	ExpectFailure(instruction, ShaderPolicy::kMaxProgramBytes + 8,
		ShaderPolicy::ProgramTooLarge);

	SetBits(instruction, 29, 29, 1); // Compact encodings are not in this subset.
	ExpectFailure(instruction, 8, ShaderPolicy::UnsupportedEncoding);

	memset(instruction, 0, sizeof(instruction));
	SetBits(instruction, 6, 0, 96); // Uncompacted NOP, only eight bytes supplied.
	ExpectFailure(instruction, 8, ShaderPolicy::TruncatedInstruction);

	uint8_t tooMany[257 * 16] = {};
	for (unsigned i = 0; i < 257; i++)
		SetBits(tooMany + i * 16, 6, 0, 96);
	ExpectFailure(tooMany, sizeof(tooMany), ShaderPolicy::TooManyInstructions);
}

static void
TestRejectsNopWithReservedBits()
{
	const unsigned reservedBits[] = {7, 40, 127};
	for (size_t i = 0; i < sizeof(reservedBits) / sizeof(reservedBits[0]); i++) {
		uint8_t instruction[16] = {};
		SetBits(instruction, 6, 0, 96); // GFX12 NOP.
		SetBits(instruction, reservedBits[i], reservedBits[i], 1);
		ExpectFailure(instruction, sizeof(instruction),
			ShaderPolicy::UnsupportedOpcode);
	}
}

static void
TestRm006SignedWordBroadcastShift()
{
	// V81T RM006 fragment at PC 208: asr (8) r110<2>:w r1.2<0>:w 15:d.
	const uint8_t capture[] = {0x6c,0,3,0,0x50,0x85,6,0x6e,0x24,1,0,6,0xf,0,0,0};
	uint8_t program[32] = {};
	memcpy(program, capture, sizeof(capture));
	AppendRenderTargetWrite(program, 16, 0);
	SetBits(program + 16, 34, 34, 1);
	ShaderPolicy::Analysis effects = {};
	auto analyze = [&]() {
		return ShaderPolicy::Analyze(program, sizeof(program), ShaderPolicy::kFragmentStage, effects);
	};
	assert(analyze() == ShaderPolicy::Success);
	const unsigned invalid[] = {8, 19, 24, 30, 31, 32, 35, 36, 40, 44, 46, 48,
		50, 51, 63, 64, 66, 67, 79, 80, 84, 88, 92, 96, 127};
	for (unsigned bit : invalid) {
		program[bit / 8] ^= 1u << (bit % 8);
		assert(analyze() != ShaderPolicy::Success && IsZero(effects));
		program[bit / 8] ^= 1u << (bit % 8);
	}
	SetBits(program, 71, 67, 30);
	SetBits(program, 79, 72, 127);
	SetBits(program, 63, 56, 127);
	assert(analyze() == ShaderPolicy::Success);
}

static void
TestFragmentMathWaits()
{
	using Lighting = IntelN100Gen12FragmentLightingPolicy;
	for (unsigned id = 0; id < 16; ++id) {
		Lighting::MathState state = {};
		uint8_t ins[16] = {0x38, uint8_t(0x40 | id), 3, 0x80, 0xa0, 10, 5, 7,
			0x64, 4, 0, 0x1a, 1, 0, 0x46, 0};
		Lighting::UnaryMath op;
		assert(Lighting::DecodeUnary(ins, 16, op));
		assert(state.Issue(op) && state.liveCount == 1);
		assert(state.CanAccess(4, false) && !state.CanAccess(4, true));
		assert(!state.CanAccess(7, false) && !state.CanAccess(7, true));
		assert(!state.Wait(0x40 | id) && !state.Wait(0x20 | (id ^ 1)));
		auto other = op;
		other.token ^= 1;
		other.destination = 8;
		other.source = 7;
		assert(!state.Issue(other)); // dependent read
		other.source = 5;
		other.destination = 4;
		assert(!state.Issue(other)); // overwrite pending source
		other.destination = 7;
		assert(!state.Issue(other)); // overwrite pending destination
		other.source = 4;
		other.destination = 8;
		assert(state.Issue(other) && state.liveCount == 2);
		assert(state.Wait(0x30 | id) && !state.Wait(0x30 | id));
		assert(!state.Issue(op) && !state.CanAccess(7, false));
		assert(!state.CanAccess(4, true)); // second token still consumes r4
		assert(state.Wait(0x30 | other.token) && state.CanAccess(4, true));
		assert(state.Wait(0x20 | id) && state.liveCount == 1);
		assert(!state.Wait(0x20 | id) && state.CanAccess(7, true));
		assert(!state.CanAccess(8, false) && state.Issue(op));
		assert(!state.CanAccess(4, true)); // no stale source wait on reuse
		assert(state.Wait(0x20 | other.token) && state.Wait(0x20 | id));
		assert(!state.liveCount && !state.sourcesReleased && !state.Wait(0x30 | id));
		assert(!state.CanAccess(128, false));
	}
}


static void
TestFragmentUnaryMath()
{
	using Lighting = IntelN100Gen12FragmentLightingPolicy;
	Lighting::UnaryMath op = {};
	uint8_t ins[16] = {0x38, 0x40, 3, 0x80, 0xa0, 10, 5, 127,
		4, 0, 0, 0x1a, 1, 0, 0x46, 0};
	assert(!Lighting::DecodeUnary(NULL, 16, op));
	for (size_t bytes = 0; bytes <= 32; ++bytes) {
		assert(Lighting::DecodeUnary(ins, bytes, op) == (bytes == 16));
		if (bytes != 16)
			assert(!op.broadcast && !op.destination && !op.source && !op.token);
	}
	for (unsigned control = 0; control < 256; ++control) {
		ins[1] = control;
		for (unsigned dword = 0; dword < 8; ++dword) {
			ins[8] = 4 + 32 * dword;
			const bool valid = (control >> 4) == 4;
			assert(Lighting::DecodeUnary(ins, 16, op) == valid);
			if (valid)
				assert(op.broadcast && op.function == Lighting::kInv && op.channel == dword
					&& op.source == 0 && op.destination == 127 && op.token == (control & 15)
					&& op.distance == 0);
			Lighting::MathState state = {};
			bool waited = true;
			assert(!Lighting::TrackMath(ins, state, waited) && !waited && !state.liveCount);
		}
	}
	ins[3] = 0;
	ins[8] = 5;
	ins[10] = 0x46;
	for (unsigned control = 0; control < 256; ++control) {
		ins[1] = control;
		for (unsigned function = 0; function < 16; ++function) {
			ins[11] = (function << 4) | 10;
			const bool ordinary = control >= 0x90 && (function == 1 || function == 5);
			const bool valid = ordinary || (control >= 0x90 && (function == 3 || function == 6))
				|| (control >> 4 == 4 && function == 2);
			assert(Lighting::DecodeUnary(ins, 16, op) == valid);
			if (valid)
				assert(!op.broadcast && unsigned(op.function) == function && !op.channel
					&& op.token == (control & 15) && op.distance == (function == 2 ? 0 : ((control >> 4) & 7)));
			Lighting::MathState state = {};
			bool waited = true;
			assert(Lighting::TrackMath(ins, state, waited) == ordinary);
			assert(!waited && state.liveCount == unsigned(ordinary) && state.used == ordinary);
		}
	}
}


static void
TestRm006LightingFragment()
{
	ShaderPolicy::Analysis effects = {};
	size_t span = 0;
	assert(ShaderPolicy::FindProgramSpan(kV81TRm006Fragment,
		sizeof(kV81TRm006Fragment), ShaderPolicy::kFragmentStage, effects, span)
		== ShaderPolicy::Success);
	assert(span == sizeof(kV81TRm006Fragment) && effects.instructionCount == 133);
	assert(effects.renderTargetWriteCount == 1 && effects.renderTargetBindingMask == 1
		&& effects.samplerSendCount == 0 && effects.urbWriteCount == 0);
	ShaderPolicy::Policy policy = {};
	policy.allowRenderTargetWrite = true;
	policy.authorizedRenderTargetBindingTableIndex = 0;
	assert(ShaderPolicy::IsAllowed(effects, policy));

	struct Invalid {
		unsigned pc;
		unsigned byte;
		unsigned value;
	};
	const Invalid bad[] = {
		{352, 8, 0x0c}, // Unaligned F32 scalar.
		{368, 7, 0x10}, // Sign flag writes only architectural null.
		{400, 7, 0x22}, // Destination beyond the two local accumulators.
		{432, 9, 0x22}, // Invalid accumulator source.
		{464, 15, 128}, // Invalid register for ternary SRC2.
		{640, 12, 0x0c}, // Unaligned broadcast in half-literal MAD.
		{656, 0, 0xb8}, {656, 11, 0x2a}, {656, 12, 5}, // Form, function, null SRC1.
		{656, 6, 0x0d}, {656, 9, 128}, {656, 1, 0x80}, // Region, source, distance.
		{672, 1, 0xb0}, // Token zero remains live.
		{672, 9, 17}, {672, 7, 47}, // Pending result read or source overwrite.
		{688, 1, 0x22}, {688, 1, 0}, {688, 13, 18}, // Wrong, absent, unrelated wait.
		{704, 7, 31}, // Second request still owns its source register.
		{1040, 9, 0x22}, {1056, 12, 0}, // Clamp ARF and literal.
		{1072, 9, 40}, {1120, 13, 40}, // Binary/ternary read before token 2.
		{1216, 7, 0x30}, {1248, 7, 0x22}, // Immediate/vector MUL destination.
		{1360, 8, 4}, {1360, 4, 0xa4}, // INV vector source and execution flags.
		{1392, 7, 0x22}, {1408, 1, 0x22}, // Clamp destination and INV wait.
		{1440, 9, 0x22}, {1520, 12, 0x0d}, // Saturated ADD and vector MAD.
		{1664, 2, 4}, {1760, 7, 0x22}, {1776, 1, 0}, // SIMD width and last wait.
		{1968, 13, 0x22}, // Invalid MAD accumulator.
	};
	for (const Invalid& change : bad) {
		uint8_t program[sizeof(kV81TRm006Fragment)];
		memcpy(program, kV81TRm006Fragment, sizeof(program));
		program[change.pc + change.byte] = change.value;
		ShaderPolicy::FailureTrace trace = {};
		assert(ShaderPolicy::Analyze(program, sizeof(program), ShaderPolicy::kFragmentStage,
			effects, &trace) != ShaderPolicy::Success);
		assert(trace.valid && trace.instructionOffset == change.pc && IsZero(effects));
	}
	uint8_t missingFlag[sizeof(kV81TRm006Fragment)];
	memcpy(missingFlag, kV81TRm006Fragment, sizeof(missingFlag));
	memset(missingFlag + 368, 0, 16);
	missingFlag[368] = 96; // NOP instead of the flag-writing MOV.
	ShaderPolicy::FailureTrace trace = {};
	assert(ShaderPolicy::Analyze(missingFlag, sizeof(missingFlag), ShaderPolicy::kFragmentStage,
		effects, &trace) == ShaderPolicy::ControlFlow);
	assert(trace.valid && trace.instructionOffset == 784 && IsZero(effects));
}


static void
TestFindsCompleteReconstructedV81tRm006VertexSpan()
{
	// The fixture reconstructs the complete 848-byte V81T VS, including the
	// EOT SEND after the byte752 arithmetic tail. Keep the whole-program proof
	// separate from instruction-local tests so a partial accepted prefix cannot
	// stand in for the executable shader.
	ShaderPolicy::Analysis effects = {};
	ShaderPolicy::FailureTrace failure = {};
	size_t exactBytes = 0;
	assert(ShaderPolicy::FindProgramSpan(kRm006V81tVertexProgram,
		sizeof(kRm006V81tVertexProgram), ShaderPolicy::kVertexStage, effects,
		exactBytes, &failure) == ShaderPolicy::Success);
	assert(exactBytes == 848 && exactBytes == sizeof(kRm006V81tVertexProgram));
	assert(effects.stage == ShaderPolicy::kVertexStage
		&& effects.instructionCount == 53
		&& effects.vertexRawReadSendCount == 3
		&& effects.vertexRawReadBtiMask == (UINT16_C(1) << 3)
		&& effects.urbEotWriteCount == 1 && !failure.valid);
	ShaderPolicy::Policy policy = {};
	assert(ShaderPolicy::IsAllowed(effects, policy));

	// A copied shader must retain the original RAW declaration independently
	// of its instruction count, URB writes and render target effects.
	ShaderPolicy::Analysis changed = effects;
	assert(ShaderPolicy::SameVertexRawReadBindings(effects, changed));
	changed.vertexRawReadSendCount = 0;
	assert(!ShaderPolicy::SameVertexRawReadBindings(effects, changed));
	changed = effects;
	changed.vertexRawReadBtiMask = UINT16_C(1) << 2;
	assert(!ShaderPolicy::SameVertexRawReadBindings(effects, changed));

	// Without the terminal EOT SEND, the full available span is not a complete
	// executable program and may not produce a trusted byte count.
	effects = {};
	failure = {};
	exactBytes = 0;
	assert(ShaderPolicy::FindProgramSpan(kRm006V81tVertexProgram,
		sizeof(kRm006V81tVertexProgram) - 16, ShaderPolicy::kVertexStage,
		effects, exactBytes, &failure) == ShaderPolicy::ExternalSideEffect);
	assert(exactBytes == 0 && effects.instructionCount == 0 && !failure.valid);

	// Bytes after a valid EOT are not part of the shader identity. The span
	// finder must still return the complete executable prefix, not the caller's
	// larger mapped instruction-heap window.
	uint8_t withTrailingBytes[sizeof(kRm006V81tVertexProgram) + 16];
	memcpy(withTrailingBytes, kRm006V81tVertexProgram,
		sizeof(kRm006V81tVertexProgram));
	memset(withTrailingBytes + sizeof(kRm006V81tVertexProgram), 0xff, 16);
	effects = {};
	failure = {};
	exactBytes = 0;
	assert(ShaderPolicy::FindProgramSpan(withTrailingBytes,
		sizeof(withTrailingBytes), ShaderPolicy::kVertexStage, effects,
		exactBytes, &failure) == ShaderPolicy::Success);
	assert(exactBytes == sizeof(kRm006V81tVertexProgram)
		&& effects.instructionCount == 53 && !failure.valid);
}

static void
TestRm006ImmediateAlu()
{
	// Physical V81T VS +96 and PS +96. Only the math instruction comes
	// from the lighting program. A supported terminal write isolates it.
	const uint8_t mul[16] = {0x41,0x06,0x03,0x00,0x60,0x86,0x05,0x13,
		0x05,0x12,0x46,0x05,0x30,0x00,0x30,0x00};
	const uint8_t add[16] = {0x40,0x00,0x03,0x80,0xa0,0x8a,0x05,0x10,
		0x04,0x04,0x00,0x0a,0x0a,0xd7,0x23,0xbd};
	for (unsigned stage = 0; stage < 2; ++stage) {
		const bool vertex = stage == 0;
		uint8_t program[32];
		memcpy(program, vertex ? mul : add, 16);
		if (vertex)
			AppendVertexUrbWrite(program, 16, VertexUrbWriteDescriptor());
		else {
			AppendRenderTargetWrite(program, 16, 0);
			SetBits(program + 16, 34, 34, 1);
		}
		ShaderPolicy::Analysis effects = {};
		auto analyze = [&]() {
			return ShaderPolicy::Analyze(program, sizeof(program),
				vertex ? ShaderPolicy::kVertexStage : ShaderPolicy::kFragmentStage, effects);
		};
		assert(analyze() == ShaderPolicy::Success);
		const unsigned invalidBits[] = {35, 48, 50, 63, 66, 79, 80};
		for (unsigned bit : invalidBits) {
			program[bit/8] ^= 1u << (bit%8);
			assert(analyze() != ShaderPolicy::Success && IsZero(effects));
			program[bit/8] ^= 1u << (bit%8);
		}
		if (vertex) {
			program[14] ^= 1; // Upper and lower immediate words must match.
			assert(analyze() != ShaderPolicy::Success);
		} else {
			SetBits(program, 71, 67, 28); // Last aligned scalar in the GRF.
			assert(analyze() == ShaderPolicy::Success);
			SetBits(program, 71, 67, 30);
			assert(analyze() != ShaderPolicy::Success);
		}
	}
}

static void
TestRm005DualOutputFragment()
{
	ShaderPolicy::Analysis analysis = {};
	size_t exactBytes = 0;
	assert(ShaderPolicy::FindProgramSpan(kV81WRm005Fragment,
		sizeof(kV81WRm005Fragment), ShaderPolicy::kFragmentStage, analysis,
		exactBytes) == ShaderPolicy::Success);
	assert(exactBytes == sizeof(kV81WRm005Fragment));
	assert(analysis.renderTargetWriteCount == 2
		&& analysis.renderTargetBindingMask == 3 && analysis.samplerSendCount == 0);
	ShaderPolicy::Policy singleTarget = {};
	singleTarget.allowRenderTargetWrite = true;
	assert(!ShaderPolicy::IsAllowed(analysis, singleTarget));
	singleTarget.authorizedRenderTargetBindingTableIndex = 1;
	assert(!ShaderPolicy::IsAllowed(analysis, singleTarget));

	struct BadOperand {
		unsigned high;
		unsigned low;
		uint32_t value;
	};
	const BadOperand invalid[] = {
		{18, 16, 4}, {31, 31, 1}, {35, 35, 1}, {39, 36, 2}, {43, 40, 6},
		{45, 44, 1}, {50, 50, 0}, {55, 51, 1}, {63, 56, 128},
		{66, 66, 0}, {71, 67, 4}, {79, 72, 128}, {80, 80, 1},
		{83, 81, 4}, {87, 84, 5}, {91, 88, 2}, {127, 96, 0}
	};
	for (const BadOperand& bad : invalid) {
		uint8_t mutated[sizeof(kV81WRm005Fragment)];
		memcpy(mutated, kV81WRm005Fragment, sizeof(mutated));
		SetBits(mutated + 208, bad.high, bad.low, bad.value);
		ShaderPolicy::FailureTrace failure = {};
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kFragmentStage, analysis, &failure) != ShaderPolicy::Success);
		assert(failure.valid && failure.instructionOffset == 208
			&& analysis.renderTargetBindingMask == 0);
	}
}


static void
TestAcceptsCapturedV81Rm002CubeVertexShader()
{
	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::Analyze(kV82Rm002CubeVertexShader,
		sizeof(kV82Rm002CubeVertexShader), ShaderPolicy::kVertexStage,
		analysis) == ShaderPolicy::Success);
	assert(analysis.instructionCount == 22);
	assert(analysis.urbWriteCount == 2);
	assert(analysis.urbEotWriteCount == 1);

	uint8_t mutated[sizeof(kV82Rm002CubeVertexShader)];
	memcpy(mutated, kV82Rm002CubeVertexShader, sizeof(mutated));
	SetBits(mutated, 95, 92, 5); // Unmodeled MATH function.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis) != ShaderPolicy::Success);

	memcpy(mutated, kV82Rm002CubeVertexShader, sizeof(mutated));
	SetBits(mutated, 80, 80, 1); // Indirect SIN source.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis) != ShaderPolicy::Success);

	memcpy(mutated, kV82Rm002CubeVertexShader, sizeof(mutated));
	SetBits(mutated, 18, 16, 2); // Unsupported MATH execution width.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis) != ShaderPolicy::Success);

	memcpy(mutated, kV82Rm002CubeVertexShader, sizeof(mutated));
	SetBits(mutated + 0x10, 15, 8, 0x31); // SYNC.SRC waits for the wrong SBID.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis) != ShaderPolicy::Success);

	memcpy(mutated, kV82Rm002CubeVertexShader, sizeof(mutated));
	SetBits(mutated, 15, 8, 0x41); // SIN changes its token without its wait.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis) != ShaderPolicy::Success);

	memcpy(mutated, kV82Rm002CubeVertexShader, sizeof(mutated));
	SetBits(mutated + 0x10, 6, 0, 96); // Remove the SIN source wait.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis) != ShaderPolicy::Success);

	memcpy(mutated, kV82Rm002CubeVertexShader, sizeof(mutated));
	SetBits(mutated + 0xc0, 6, 0, 96); // Remove the SIN destination wait.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis) != ShaderPolicy::Success);
}

static void
TestV81tRm006RawAddressAddsAreNarrowAndFailClosed()
{
	ShaderPolicy::Analysis analysis = {};
	ShaderPolicy::FailureTrace failure = {};
	uint8_t mutated[sizeof(kRm006V81tVertexProgram)];
	const auto result = ShaderPolicy::Analyze(kRm006V81tVertexProgram,
		sizeof(kRm006V81tVertexProgram), ShaderPolicy::kVertexStage,
		analysis, &failure);
	// The captured first two transform MADs consume the completed token 0/1
	// BTI3 responses. The distinct byte-256 MAD has a low scheduling annotation
	// and exact direct-GRF operands; it is accepted only byte-for-byte. The
	// analyzer accepts byte 272 only as the token-2 response-consuming
	// accumulator MAD and a token-complete accumulator MUL, then advances to
	// bytes 304, 320, 336, and 352 as token-complete transform MADs, then
	// accepts transform MADs at 400/416/432 and the accumulator-source MAD at
	// 464 (with the intervening MAC already supported), acc0 MUL at 480, and
	// bounded scalar/vector subregister MADs at 496/512/528/544, then reaches
	// byte 560, accepts the bounded r2 subregister read at 576, then reaches
	// byte592/624/640 scalar-broadcast MADs, then accepts the exact captured
	// SIMD8 RSQ at byte656 and the exact post-RSQ MAD at byte672, then stops
	// exact captured byte688/704/720 MADs, then stops at byte736.
	// This is shader-policy progress only, not owner-image proof.
	static const uint8_t kCapturedFirstTransformMad[16] = {
		0x5b, 0x20, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x18,
		0x05, 0x17, 0x0a, 0x0a, 0x05, 0x06, 0x05, 0x16};
	assert(memcmp(kRm006V81tVertexProgram + 192,
		kCapturedFirstTransformMad, sizeof(kCapturedFirstTransformMad)) == 0);
	static const uint8_t kCapturedThirdTransformMad[16] = {
		0x5b, 0x03, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x2e,
		0x05, 0x2c, 0x0a, 0x0a, 0x05, 0x08, 0x05, 0x15};
	assert(memcmp(kRm006V81tVertexProgram + 256,
		kCapturedThirdTransformMad, sizeof(kCapturedThirdTransformMad)) == 0);
	static const uint8_t kCapturedRawAccumulatorMad[16] = {
		0x5b, 0x22, 0x03, 0x00, 0xa8, 0x0a, 0x00, 0x21,
		0x05, 0x23, 0x0a, 0x0a, 0x05, 0x06, 0x05, 0x22};
	assert(memcmp(kRm006V81tVertexProgram + 272,
		kCapturedRawAccumulatorMad, sizeof(kCapturedRawAccumulatorMad)) == 0);
	static const uint8_t kCapturedRawAccumulatorMul[16] = {
		0x41, 0x00, 0x03, 0x00, 0xa0, 0x0a, 0x01, 0x20,
		0x05, 0x22, 0x46, 0x0a, 0x05, 0x09, 0x46, 0x00};
	assert(memcmp(kRm006V81tVertexProgram + 288,
		kCapturedRawAccumulatorMul, sizeof(kCapturedRawAccumulatorMul)) == 0);
	static const uint8_t kCapturedTransformMad304[16] = {
		0x5b, 0x07, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x24,
		0x05, 0x18, 0x0a, 0x0a, 0x05, 0x05, 0x05, 0x15};
	assert(memcmp(kRm006V81tVertexProgram + 304,
		kCapturedTransformMad304, sizeof(kCapturedTransformMad304)) == 0);
	static const uint8_t kCapturedTransformMad320[16] = {
		0x5b, 0x05, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x2f,
		0x05, 0x2d, 0x0a, 0x0a, 0x05, 0x08, 0x05, 0x1b};
	assert(memcmp(kRm006V81tVertexProgram + 320,
		kCapturedTransformMad320, sizeof(kCapturedTransformMad320)) == 0);
	static const uint8_t kCapturedTransformMad336[16] = {
		0x5b, 0x07, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x25,
		0x05, 0x1e, 0x0a, 0x0a, 0x05, 0x05, 0x05, 0x1b};
	assert(memcmp(kRm006V81tVertexProgram + 336,
		kCapturedTransformMad336, sizeof(kCapturedTransformMad336)) == 0);
	static const uint8_t kCapturedTransformMad352[16] = {
		0x5b, 0x06, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x30,
		0x05, 0x2e, 0x0a, 0x0a, 0x05, 0x07, 0x05, 0x14};
	assert(memcmp(kRm006V81tVertexProgram + 352,
		kCapturedTransformMad352, sizeof(kCapturedTransformMad352)) == 0);
	static const uint8_t kCapturedAccumulatorMac368[16] = {
		0x48, 0x00, 0x03, 0x00, 0xa0, 0x0a, 0x01, 0x20,
		0x05, 0x08, 0x46, 0x0a, 0x05, 0x21, 0x46, 0x00};
	assert(memcmp(kRm006V81tVertexProgram + 368,
		kCapturedAccumulatorMac368, sizeof(kCapturedAccumulatorMac368)) == 0);
	static const uint8_t kCapturedAccumulatorMad384[16] = {
		0x5b, 0x01, 0x03, 0x00, 0xa8, 0x0a, 0x00, 0x21,
		0x01, 0x21, 0x0a, 0x0a, 0x05, 0x05, 0x05, 0x21};
	assert(memcmp(kRm006V81tVertexProgram + 384,
		kCapturedAccumulatorMad384, sizeof(kCapturedAccumulatorMad384)) == 0);
	static const uint8_t kCapturedTransformMad400[16] = {
		0x5b, 0x06, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x77,
		0x05, 0x24, 0x0a, 0x0a, 0x05, 0x04, 0x05, 0x14};
	assert(memcmp(kRm006V81tVertexProgram + 400,
		kCapturedTransformMad400, sizeof(kCapturedTransformMad400)) == 0);
	static const uint8_t kCapturedTransformMad416[16] = {
		0x5b, 0x06, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x31,
		0x05, 0x2f, 0x0a, 0x0a, 0x05, 0x07, 0x05, 0x1a};
	assert(memcmp(kRm006V81tVertexProgram + 416,
		kCapturedTransformMad416, sizeof(kCapturedTransformMad416)) == 0);
	static const uint8_t kCapturedTransformMad432[16] = {
		0x5b, 0x06, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x78,
		0x05, 0x25, 0x0a, 0x0a, 0x05, 0x04, 0x05, 0x1a};
	assert(memcmp(kRm006V81tVertexProgram + 432,
		kCapturedTransformMad432, sizeof(kCapturedTransformMad432)) == 0);
	static const uint8_t kCapturedAccumulatorSourceMad464[16] = {
		0x5b, 0x00, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x79,
		0x01, 0x21, 0x0a, 0x0a, 0x05, 0x04, 0x05, 0x20};
	assert(memcmp(kRm006V81tVertexProgram + 464,
		kCapturedAccumulatorSourceMad464,
		sizeof(kCapturedAccumulatorSourceMad464)) == 0);
	static const uint8_t kCapturedAccumulatorMul480[16] = {
		0x41, 0x02, 0x03, 0x00, 0xa0, 0x0a, 0x01, 0x20,
		0x05, 0x32, 0x46, 0x0a, 0x05, 0x32, 0x46, 0x00};
	assert(memcmp(kRm006V81tVertexProgram + 480,
		kCapturedAccumulatorMul480, sizeof(kCapturedAccumulatorMul480)) == 0);
	static const uint8_t kCapturedSubregisterBroadcastMad496[16] = {
		0x5b, 0x02, 0x03, 0x00, 0xa0, 0x02, 0x04, 0x26,
		0x84, 0x03, 0x0a, 0x0a, 0x05, 0x79, 0x04, 0x03};
	assert(memcmp(kRm006V81tVertexProgram + 496,
		kCapturedSubregisterBroadcastMad496,
		sizeof(kCapturedSubregisterBroadcastMad496)) == 0);
	static const uint8_t kCapturedSubregisterBroadcastMad512[16] = {
		0x5b, 0x00, 0x03, 0x00, 0xa0, 0x02, 0x04, 0x27,
		0xa4, 0x03, 0x0a, 0x0a, 0x05, 0x79, 0x24, 0x03};
	static const uint8_t kCapturedSubregisterBroadcastMad528[16] = {
		0x5b, 0x00, 0x03, 0x00, 0xa0, 0x02, 0x04, 0x28,
		0xc4, 0x03, 0x0a, 0x0a, 0x05, 0x79, 0x44, 0x03};
	static const uint8_t kCapturedSubregisterBroadcastMad544[16] = {
		0x5b, 0x00, 0x03, 0x00, 0xa0, 0x02, 0x00, 0x21,
		0xe4, 0x03, 0x0a, 0x0a, 0x05, 0x79, 0x64, 0x03};
	assert(memcmp(kRm006V81tVertexProgram + 512,
		kCapturedSubregisterBroadcastMad512, 16) == 0);
	assert(memcmp(kRm006V81tVertexProgram + 528,
		kCapturedSubregisterBroadcastMad528, 16) == 0);
	assert(memcmp(kRm006V81tVertexProgram + 544,
		kCapturedSubregisterBroadcastMad544, 16) == 0);
	static const uint8_t kCapturedAccumulatorMac560[16] = {
		0x48, 0x07, 0x03, 0x00, 0xa0, 0x0a, 0x01, 0x20,
		0x05, 0x31, 0x46, 0x0a, 0x05, 0x31, 0x46, 0x00};
	assert(memcmp(kRm006V81tVertexProgram + 560,
		kCapturedAccumulatorMac560, sizeof(kCapturedAccumulatorMac560)) == 0);
	static const uint8_t kCapturedTransformMad576[16] = {
		0x5b, 0x05, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x29,
		0x05, 0x26, 0x0a, 0x0a, 0x05, 0x78, 0x84, 0x02};
	assert(memcmp(kRm006V81tVertexProgram + 576,
		kCapturedTransformMad576, sizeof(kCapturedTransformMad576)) == 0);
	static const uint8_t kCapturedTransformMad592[16] = {
		0x5b, 0x05, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x2a,
		0x05, 0x27, 0x0a, 0x0a, 0x05, 0x78, 0xa4, 0x02};
	static const uint8_t kCapturedTransformMad624[16] = {
		0x5b, 0x06, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x2b,
		0x05, 0x28, 0x0a, 0x0a, 0x05, 0x78, 0xc4, 0x02};
	static const uint8_t kCapturedAccumulatorMad640[16] = {
		0x5b, 0x00, 0x03, 0x00, 0xa8, 0x0a, 0x00, 0x21,
		0x01, 0x21, 0x0a, 0x0a, 0x05, 0x78, 0xe4, 0x02};
	assert(memcmp(kRm006V81tVertexProgram + 592,
		kCapturedTransformMad592, 16) == 0);
	assert(memcmp(kRm006V81tVertexProgram + 624,
		kCapturedTransformMad624, 16) == 0);
	assert(memcmp(kRm006V81tVertexProgram + 640,
		kCapturedAccumulatorMad640, 16) == 0);
	static const uint8_t kCapturedRm006Rsq[16] = {
		0x38, 0xb3, 0x03, 0x00, 0xa0, 0x0a, 0x05, 0x34,
		0x05, 0x33, 0x46, 0x5a, 0x01, 0x00, 0x46, 0x00};
	assert(memcmp(kRm006V81tVertexProgram + 656, kCapturedRm006Rsq,
		sizeof(kCapturedRm006Rsq)) == 0);
	static const uint8_t kCapturedPostRsqMad672[16] = {
		0x5b, 0x05, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x0e,
		0x05, 0x29, 0x0a, 0x0a, 0x05, 0x77, 0x04, 0x02};
	assert(memcmp(kRm006V81tVertexProgram + 672, kCapturedPostRsqMad672,
		sizeof(kCapturedPostRsqMad672)) == 0);
	static const uint8_t kCapturedPostRsqMad688[16] = {
		0x5b, 0x05, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x0f,
		0x05, 0x2a, 0x0a, 0x0a, 0x05, 0x77, 0x24, 0x02};
	assert(memcmp(kRm006V81tVertexProgram + 688, kCapturedPostRsqMad688,
		sizeof(kCapturedPostRsqMad688)) == 0);
	static const uint8_t kCapturedPostRsqMad704[16] = {
		0x5b, 0x04, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x10,
		0x05, 0x2b, 0x0a, 0x0a, 0x05, 0x77, 0x44, 0x02};
	assert(memcmp(kRm006V81tVertexProgram + 704, kCapturedPostRsqMad704,
		sizeof(kCapturedPostRsqMad704)) == 0);
	static const uint8_t kCapturedPostRsqMad720[16] = {
		0x5b, 0x04, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x11,
		0x01, 0x21, 0x0a, 0x0a, 0x05, 0x77, 0x64, 0x02};
	assert(memcmp(kRm006V81tVertexProgram + 720, kCapturedPostRsqMad720,
		sizeof(kCapturedPostRsqMad720)) == 0);
	assert(result == ShaderPolicy::Success && !failure.valid);
	static const size_t kRejectedRsqMutations[] = {656, 657, 660, 663,
		665, 667, 668, 671};
	for (size_t offset : kRejectedRsqMutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[offset] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			!= ShaderPolicy::Success);
		assert(failure.valid && failure.instructionOffset == 656
			&& failure.opcode == (mutated[656] & 0x7f));
	}
	static const size_t kRejectedR2BroadcastMutations[][2] = {
		{601, 592}, {633, 624}, {648, 640}};
	for (const auto& mutation : kRejectedR2BroadcastMutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[mutation[0]] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::UnsupportedAddressing);
		assert(failure.valid && failure.instructionOffset == mutation[1]
			&& failure.opcode == 91);
	}
	static const size_t kRejectedByte576Mutations[] = {577, 583, 589, 590};
	for (size_t offset : kRejectedByte576Mutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[offset] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::UnsupportedAddressing);
		assert(failure.valid && failure.instructionOffset == 576
			&& failure.opcode == 91);
	}
	memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
	SetBits(mutated + 576, 119, 115, 29); // F32 src2 crosses the 32-byte r2 end.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedAddressing);
	assert(failure.valid && failure.instructionOffset == 576
		&& failure.opcode == 91);
	static const size_t kRejectedByte560Mutations[] = {561, 567, 569, 573};
	for (size_t offset : kRejectedByte560Mutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[offset] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::ExternalSideEffect);
		assert(failure.valid && failure.instructionOffset == 560
			&& failure.opcode == 72);
	}
	static const size_t kRejectedSubregisterMutations[][2] = {
		{520, 512}, {537, 528}, {552, 544}};
	for (const auto& mutation : kRejectedSubregisterMutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[mutation[0]] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::UnsupportedAddressing);
		assert(failure.valid && failure.instructionOffset == mutation[1]
			&& failure.opcode == 91);
	}
	static const size_t kRejectedByte496Mutations[] = {497, 503, 504, 509, 511};
	for (size_t offset : kRejectedByte496Mutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[offset] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::UnsupportedAddressing);
		assert(failure.valid && failure.instructionOffset == 496
			&& failure.opcode == 91);
	}
	memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
	SetBits(mutated + 496, 71, 67, 29); // F32 source would cross r3's 32-byte end.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedAddressing);
	assert(failure.valid && failure.instructionOffset == 496
		&& failure.opcode == 91);
	static const size_t kRejectedByte480Mutations[] = {481, 487, 489, 493};
	for (size_t offset : kRejectedByte480Mutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[offset] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::ExternalSideEffect);
		assert(failure.valid && failure.instructionOffset == 480
			&& failure.opcode == 65);
	}
	static const size_t kRejectedByte464Mutations[] = {465, 471, 473, 479};
	for (size_t offset : kRejectedByte464Mutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[offset] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::UnsupportedAddressing);
		assert(failure.valid && failure.instructionOffset == 464
			&& failure.opcode == 91);
	}
	static const size_t kRejectedByte432Mutations[] = {433, 439, 441, 447};
	for (size_t offset : kRejectedByte432Mutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[offset] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::UnsupportedAddressing);
		assert(failure.valid && failure.instructionOffset == 432
			&& failure.opcode == 91);
	}
	static const size_t kRejectedByte416Mutations[] = {417, 423, 425, 431};
	for (size_t offset : kRejectedByte416Mutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[offset] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::UnsupportedAddressing);
		assert(failure.valid && failure.instructionOffset == 416
			&& failure.opcode == 91);
	}
	static const size_t kRejectedByte400Mutations[] = {401, 407, 409, 415};
	for (size_t offset : kRejectedByte400Mutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[offset] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::UnsupportedAddressing);
		assert(failure.valid && failure.instructionOffset == 400
			&& failure.opcode == 91);
	}
	static const size_t kRejectedByte384Mutations[] = {385, 391, 393, 399};
	for (size_t offset : kRejectedByte384Mutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[offset] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::UnsupportedAddressing);
		assert(failure.valid && failure.instructionOffset == 384
			&& failure.opcode == 91);
	}
	static const size_t kRejectedByte368Mutations[] = {369, 375, 377, 381};
	for (size_t offset : kRejectedByte368Mutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[offset] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::ExternalSideEffect);
		assert(failure.valid && failure.instructionOffset == 368
			&& failure.opcode == 72);
	}
	static const size_t kRejectedByte352Mutations[] = {353, 359, 361, 367};
	for (size_t offset : kRejectedByte352Mutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[offset] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::UnsupportedAddressing);
		assert(failure.valid && failure.instructionOffset == 352
			&& failure.opcode == 91);
	}
	static const size_t kRejectedByte336Mutations[] = {337, 343, 345, 351};
	for (size_t offset : kRejectedByte336Mutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[offset] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::UnsupportedAddressing);
		assert(failure.valid && failure.instructionOffset == 336
			&& failure.opcode == 91);
	}
	static const size_t kRejectedByte320Mutations[] = {321, 327, 329, 335};
	for (size_t offset : kRejectedByte320Mutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[offset] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::UnsupportedAddressing);
		assert(failure.valid && failure.instructionOffset == 320
			&& failure.opcode == 91);
	}
	static const size_t kRejectedByte304Mutations[] = {305, 311, 313, 319};
	for (size_t offset : kRejectedByte304Mutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[offset] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::UnsupportedAddressing);
		assert(failure.valid && failure.instructionOffset == 304
			&& failure.opcode == 91);
	}
	static const size_t kRejectedByte288Mutations[] = {295, 297, 301};
	for (size_t offset : kRejectedByte288Mutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[offset] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::ExternalSideEffect);
		assert(failure.valid && failure.instructionOffset == 288
			&& failure.opcode == 65);
	}

	// The byte-272 accumulator form consumes token 2 and must read registers
	// inside its r32..r35 response. Bad wait, response register, and region
	// variants fail at that instruction.
	static const size_t kRejectedByte272Mutations[] = {273, 281, 285};
	for (size_t offset : kRejectedByte272Mutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[offset] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::UnsupportedOpcode);
		assert(failure.valid && failure.instructionOffset == 272
			&& failure.opcode == 91);
	}
	memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
	mutated[273] = 0x03; // Drop $2.dst; unretired r32..r35 remain live.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 272
		&& failure.opcode == 91);

	// Exact form only: changes to scheduling, operands, region, execution size,
	// or predicate must fail at the byte-256 instruction, before the later
	// still-unsupported opcode.
	static const size_t kRejectedByte256Mutations[] = {257, 263, 265, 271};
	for (size_t offset : kRejectedByte256Mutations) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		mutated[offset] ^= 1;
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::UnsupportedAddressing);
		assert(failure.valid && failure.instructionOffset == 256
			&& failure.opcode == 91);
	}

	memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
	mutated[193] = 0; // Drop the captured $0.dst completion wait.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 192
		&& failure.opcode == 91);

	memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
	SetBits(mutated + 192, 79, 72, 26); // Reads token 1 while waiting token 0.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 192
		&& failure.opcode == 91);

	memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
	SetBits(mutated + 256, 111, 104, 32); // MAD src1 aliases pending token 2.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 256
		&& failure.opcode == 91);

	memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
	SetBits(mutated + 192, 63, 56, 26); // Would clobber pending token 1 r26..r29.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 192
		&& failure.opcode == 91);

	memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
	mutated[193] = 0x21; // Token 1 is live but covers r26..r29, not r22/r23.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 192
		&& failure.opcode == 91);

	memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
	SetBits(mutated + 144, 63, 56, 23); // Clobber token 0 response r20..r23.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 144
		&& failure.opcode == 64);

	memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
	SetBits(mutated + 192, 79, 72, 25); // src0 outside token 0 response span.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 192
		&& failure.opcode == 91);

	memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
	SetBits(mutated + 192, 83, 81, 4); // Alter the captured source region.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 192
		&& failure.opcode == 91);

	memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
	SetBits(mutated + 112, 63, 56, 21); // Mismatched response span r21..r24.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedMessage);
	assert(failure.valid && failure.instructionOffset == 112
		&& failure.opcode == 49);

	memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
	SetBits(mutated + 112, 79, 72, 18); // Wrong BTI3 address-vector source.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedMessage);
	assert(failure.valid && failure.instructionOffset == 112
		&& failure.opcode == 49);

	memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
	SetBits(mutated + 128, 79, 72, 18); // Wrong address-vector source.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 128
		&& failure.opcode == 64);

	memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
	SetBits(mutated + 144, 79, 72, 18); // Wrong source for third vector.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedAddressing);
	assert(failure.valid && failure.instructionOffset == 144
		&& failure.opcode == 64);

	// Signed-negative and noncaptured high immediates cannot enter the
	// supported address derivation. Runtime vector values remain range-checked
	// by the owner.
	static const uint32_t invalidImmediates[] = {
		UINT32_C(0xfffffff0), UINT32_C(0x80000000)};
	for (uint32_t immediate : invalidImmediates) {
		memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
		SetBits(mutated + 128, 127, 96, immediate);
		assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::UnsupportedOpcode);
		assert(failure.valid && failure.instructionOffset == 128
			&& failure.opcode == 64);
	}

	memcpy(mutated, kRm006V81tVertexProgram, sizeof(mutated));
	SetBits(mutated + 128, 83, 81, 2); // Unsupported source region.
	assert(ShaderPolicy::Analyze(mutated, sizeof(mutated),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 128
		&& failure.opcode == 64);
}

static void
TestV81tRm006PostRsqMadRemainsBoundedByScoreboards()
{
	ShaderPolicy::Analysis analysis = {};
	ShaderPolicy::FailureTrace failure = {};
	uint8_t program[sizeof(kRm006V81tVertexProgram)];

	// The exact candidate uses only r41/r119/r2 and writes r14. Mutating its
	// source or destination to the still-pending RSQ result must fail before
	// exact-form admission.
	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	SetBits(program + 672, 79, 72, 52);
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 672
		&& failure.opcode == 91);

	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	SetBits(program + 672, 63, 56, 52);
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 672
		&& failure.opcode == 91);

	// Reuse the captured first HDC1 read so token 0's r20..r23 response is
	// outstanding. A source or destination overlap must fail the RAW response
	// scoreboard before the exact captured form can be considered.
	static const uint8_t kCapturedPostRsqMad672[16] = {
		0x5b, 0x05, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x0e,
		0x05, 0x29, 0x0a, 0x0a, 0x05, 0x77, 0x04, 0x02};
	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	memcpy(program + 128, kCapturedPostRsqMad672,
		sizeof(kCapturedPostRsqMad672));
	SetBits(program + 128, 79, 72, 20);
	assert(ShaderPolicy::Analyze(program, 144,
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 128
		&& failure.opcode == 91);

	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	memcpy(program + 128, kCapturedPostRsqMad672,
		sizeof(kCapturedPostRsqMad672));
	SetBits(program + 128, 63, 56, 20);
	assert(ShaderPolicy::Analyze(program, 144,
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 128
		&& failure.opcode == 91);

	// Mutate control, region, and direct-register fields: none may inherit the
	// exact candidate's support.
	static const size_t kMutations[] = {673, 677, 679, 681, 685, 687};
	for (size_t offset : kMutations) {
		memcpy(program, kRm006V81tVertexProgram, sizeof(program));
		program[offset] ^= 1;
		assert(ShaderPolicy::Analyze(program, sizeof(program),
			ShaderPolicy::kVertexStage, analysis, &failure)
			!= ShaderPolicy::Success);
		assert(failure.valid && failure.instructionOffset == 672
			&& failure.opcode == 91);
	}

	static const size_t kSecondMadMutations[] = {689, 693, 695, 697, 701, 703};
	for (size_t offset : kSecondMadMutations) {
		memcpy(program, kRm006V81tVertexProgram, sizeof(program));
		program[offset] ^= 1;
		assert(ShaderPolicy::Analyze(program, sizeof(program),
			ShaderPolicy::kVertexStage, analysis, &failure)
			!= ShaderPolicy::Success);
		assert(failure.valid && failure.instructionOffset == 688
			&& failure.opcode == 91);
	}

	// The byte688 vector source and destination must also wait for RSQ token3.
	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	SetBits(program + 688, 79, 72, 52);
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 688
		&& failure.opcode == 91);

	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	SetBits(program + 688, 63, 56, 52);
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 688
		&& failure.opcode == 91);

	// The same candidate must fail while a captured BTI3 response occupies
	// r20..r23, for both a read and a write overlap.
	static const uint8_t kCapturedPostRsqMad688[16] = {
		0x5b, 0x05, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x0f,
		0x05, 0x2a, 0x0a, 0x0a, 0x05, 0x77, 0x24, 0x02};
	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	memcpy(program + 128, kCapturedPostRsqMad688,
		sizeof(kCapturedPostRsqMad688));
	SetBits(program + 128, 79, 72, 20);
	assert(ShaderPolicy::Analyze(program, 144,
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 128
		&& failure.opcode == 91);

	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	memcpy(program + 128, kCapturedPostRsqMad688,
		sizeof(kCapturedPostRsqMad688));
	SetBits(program + 128, 63, 56, 20);
	assert(ShaderPolicy::Analyze(program, 144,
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 128
		&& failure.opcode == 91);
}

static void
TestV81tRm006RsqDestinationScoreboardIsEnforced()
{
	ShaderPolicy::Analysis analysis = {};
	ShaderPolicy::FailureTrace failure = {};
	uint8_t program[sizeof(kRm006V81tVertexProgram)];
	static const uint8_t kWaitToken3Destination[16] = {
		0x01, 0x23, 0x00, 0x80, 0x00, 0x00, 0x01, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

	// An otherwise accepted direct-GRF MOV that reads r52 before the matching
	// math destination wait must be rejected by the pending token scoreboard.
	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	memcpy(program + 672, program + 48, 16); // Captured plain MOV form.
	SetBits(program + 672, 79, 72, 52);
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 672
		&& failure.opcode == 97);

	// A write to the pending destination is likewise rejected before the wait.
	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	memcpy(program + 672, program + 48, 16);
	SetBits(program + 672, 63, 56, 52);
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 672
		&& failure.opcode == 97);

	// Token slot 3 cannot be assigned again while the captured RSQ result is
	// pending, even when the duplicate instruction bytes are otherwise exact.
	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	memcpy(program + 672, program + 656, 16);
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 672
		&& failure.opcode == 56);

	// The same read becomes valid after the matching SBID.dst wait. The next
	// original unsupported MAD is still rejected, proving analysis advanced
	// through the wait and the r52 read without relaxing the shader gate.
	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	memcpy(program + 672, kWaitToken3Destination,
		sizeof(kWaitToken3Destination));
	memcpy(program + 688, program + 48, 16);
	SetBits(program + 688, 79, 72, 52);
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 736
		&& failure.opcode == 65);
}

static void
TestV81tRm006PostRsqMad720RemainsBoundedByScoreboards()
{
	ShaderPolicy::Analysis analysis = {};
	ShaderPolicy::FailureTrace failure = {};
	uint8_t program[sizeof(kRm006V81tVertexProgram)];

	// The captured source0 is acc1, not a GRF; if mutated into pending r52 the
	// common math scoreboard must reject it before the exact-form matcher.
	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	SetBits(program + 720, 79, 66, (52U << 6) | 1U);
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 720
		&& failure.opcode == 91);

	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	SetBits(program + 720, 111, 104, 52);
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 720
		&& failure.opcode == 91);

	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	SetBits(program + 720, 127, 120, 52);
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 720
		&& failure.opcode == 91);

	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	SetBits(program + 720, 63, 56, 52);
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 720
		&& failure.opcode == 91);

	// Verify RAW response overlap for both the ordinary vector source and write.
	static const uint8_t kCapturedPostRsqMad720[16] = {
		0x5b, 0x04, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x11,
		0x01, 0x21, 0x0a, 0x0a, 0x05, 0x77, 0x64, 0x02};
	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	memcpy(program + 128, kCapturedPostRsqMad720,
		sizeof(kCapturedPostRsqMad720));
	SetBits(program + 128, 111, 104, 20);
	assert(ShaderPolicy::Analyze(program, 144,
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 128
		&& failure.opcode == 91);

	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	memcpy(program + 128, kCapturedPostRsqMad720,
		sizeof(kCapturedPostRsqMad720));
	SetBits(program + 128, 63, 56, 20);
	assert(ShaderPolicy::Analyze(program, 144,
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 128
		&& failure.opcode == 91);

	// In the ternary schema bit47 makes source2 immediate but src1 remains the
	// independent direct operand in bits111:98. Token0's pending r20 response
	// alias in src1 must still reject before the exact form is considered.
	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	memcpy(program + 128, kCapturedPostRsqMad720,
		sizeof(kCapturedPostRsqMad720));
	SetBits(program + 128, 111, 104, 20);
	SetBits(program + 128, 47, 47, 1);
	assert(ShaderPolicy::Analyze(program, 144,
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 128
		&& failure.opcode == 91);

	// Token1's captured explicit destination-wait consumer may run while
	// token0 remains outstanding. Without an alias it advances to byte208;
	// changing src1 to token0's r20 response must reject at byte192.
	static const uint8_t kCapturedToken1Consumer[16] = {
		0x5b, 0x21, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x1e,
		0x05, 0x1d, 0x0a, 0x0a, 0x05, 0x06, 0x05, 0x1c};
	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	memcpy(program + 192, kCapturedToken1Consumer,
		sizeof(kCapturedToken1Consumer));
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 208
		&& failure.opcode == 65);

	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	memcpy(program + 192, kCapturedToken1Consumer,
		sizeof(kCapturedToken1Consumer));
	SetBits(program + 192, 111, 104, 20);
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 192
		&& failure.opcode == 91);

	static const size_t kMutations[] = {721, 725, 727, 729, 733, 735};
	for (size_t offset : kMutations) {
		memcpy(program, kRm006V81tVertexProgram, sizeof(program));
		program[offset] ^= 1;
		assert(ShaderPolicy::Analyze(program, sizeof(program),
			ShaderPolicy::kVertexStage, analysis, &failure)
			!= ShaderPolicy::Success);
		assert(failure.valid && failure.instructionOffset == 720
			&& failure.opcode == 91);
	}
}

static void
TestV81tRm006RsqWaitMul736RemainsBoundedByScoreboards()
{
	ShaderPolicy::Analysis analysis = {};
	ShaderPolicy::FailureTrace failure = {};
	uint8_t program[sizeof(kRm006V81tVertexProgram)];
	static const uint8_t kCapturedRsqWaitMul736[16] = {
		0x41, 0x23, 0x03, 0x00, 0xa0, 0x0a, 0x05, 0x7b,
		0x05, 0x30, 0x46, 0x0a, 0x05, 0x34, 0x46, 0x00};

	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	memcpy(program + 736, kCapturedRsqWaitMul736,
		sizeof(kCapturedRsqWaitMul736));
	// The typed wait consumes token3 only after all checks. This exact
	// reconstructed V81T vertex fixture then completes its accepted path.
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::Success);
	assert(!failure.valid);

	// Missing wait, wrong token, and wrong wait mode may not consume the RSQ
	// destination. All reject at the candidate instruction itself.
	static const uint8_t kBadScoreboards[] = {0x03, 0x22, 0x33};
	for (uint8_t scoreboard : kBadScoreboards) {
		memcpy(program, kRm006V81tVertexProgram, sizeof(program));
		memcpy(program + 736, kCapturedRsqWaitMul736,
			sizeof(kCapturedRsqWaitMul736));
		program[737] = scoreboard;
		assert(ShaderPolicy::Analyze(program, sizeof(program),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::UnsupportedOpcode);
		assert(failure.valid && failure.instructionOffset == 736
			&& failure.opcode == 65);
	}

	// The wait does not authorize writing the pending r52 destination or an
	// alias through source0. Neither mutation matches the exact captured form.
	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	memcpy(program + 736, kCapturedRsqWaitMul736,
		sizeof(kCapturedRsqWaitMul736));
	SetBits(program + 736, 63, 56, 52);
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 736
		&& failure.opcode == 65);

	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	memcpy(program + 736, kCapturedRsqWaitMul736,
		sizeof(kCapturedRsqWaitMul736));
	SetBits(program + 736, 79, 72, 52);
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 736
		&& failure.opcode == 65);

	// The candidate must also reject aliases with any still-pending RAW
	// response. r20 is the captured token0 destination; these mutations target
	// source0 and the destination independently while keeping SBID3 exact.
	for (unsigned mutateDestination = 0; mutateDestination < 2;
			mutateDestination++) {
		memcpy(program, kRm006V81tVertexProgram, sizeof(program));
		memcpy(program + 736, kCapturedRsqWaitMul736,
			sizeof(kCapturedRsqWaitMul736));
		if (mutateDestination != 0)
			SetBits(program + 736, 63, 56, 20);
		else
			SetBits(program + 736, 79, 72, 20);
		assert(ShaderPolicy::Analyze(program, sizeof(program),
			ShaderPolicy::kVertexStage, analysis, &failure)
			== ShaderPolicy::UnsupportedOpcode);
		assert(failure.valid && failure.instructionOffset == 736
			&& failure.opcode == 65);
	}

	// Every encoded byte is part of the exact instruction identity. Mutations
	// of ALU controls, regions, register operands, type, or scheduling bytes do
	// not fall through to a generic MUL allowance.
	for (size_t byte = 736; byte < 752; byte++) {
		memcpy(program, kRm006V81tVertexProgram, sizeof(program));
		memcpy(program + 736, kCapturedRsqWaitMul736,
			sizeof(kCapturedRsqWaitMul736));
		program[byte] ^= 1;
		assert(ShaderPolicy::Analyze(program, sizeof(program),
			ShaderPolicy::kVertexStage, analysis, &failure)
			!= ShaderPolicy::Success);
		assert(failure.valid && failure.instructionOffset == 736
			&& failure.opcode == (program[736] & 0x7f));
	}
}

static void
TestV81tRm006PostRsqMad704RemainsBoundedByScoreboards()
{
	ShaderPolicy::Analysis analysis = {};
	ShaderPolicy::FailureTrace failure = {};
	uint8_t program[sizeof(kRm006V81tVertexProgram)];

	// The captured read r52 and write r52 forms must remain blocked until the
	// math destination's matching token3 wait.
	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	SetBits(program + 704, 79, 72, 52);
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 704
		&& failure.opcode == 91);

	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	SetBits(program + 704, 63, 56, 52);
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 704
		&& failure.opcode == 91);

	// With the first captured HDC1 request outstanding, token 0 protects
	// response GRFs r20..r23 against both operand reads and destination writes.
	static const uint8_t kCapturedPostRsqMad704[16] = {
		0x5b, 0x04, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x10,
		0x05, 0x2b, 0x0a, 0x0a, 0x05, 0x77, 0x44, 0x02};
	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	memcpy(program + 128, kCapturedPostRsqMad704,
		sizeof(kCapturedPostRsqMad704));
	SetBits(program + 128, 79, 72, 20);
	assert(ShaderPolicy::Analyze(program, 144,
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 128
		&& failure.opcode == 91);

	memcpy(program, kRm006V81tVertexProgram, sizeof(program));
	memcpy(program + 128, kCapturedPostRsqMad704,
		sizeof(kCapturedPostRsqMad704));
	SetBits(program + 128, 63, 56, 20);
	assert(ShaderPolicy::Analyze(program, 144,
		ShaderPolicy::kVertexStage, analysis, &failure)
		== ShaderPolicy::UnsupportedOpcode);
	assert(failure.valid && failure.instructionOffset == 128
		&& failure.opcode == 91);

	static const size_t kMutations[] = {705, 709, 711, 713, 717, 719};
	for (size_t offset : kMutations) {
		memcpy(program, kRm006V81tVertexProgram, sizeof(program));
		program[offset] ^= 1;
		assert(ShaderPolicy::Analyze(program, sizeof(program),
			ShaderPolicy::kVertexStage, analysis, &failure)
			!= ShaderPolicy::Success);
		assert(failure.valid && failure.instructionOffset == 704
			&& failure.opcode == 91);
	}
}

static void
TestMathWriteCannotRestoreVertexHandleProvenance()
{
	uint8_t program[128] = {};
	// Use the captured SIN encoding, but write over the incoming r1 handle.
	memcpy(program, kV82Rm002CubeVertexShader, 16);
	SetBits(program, 63, 56, 1);
	memcpy(program + 16, kV82Rm002CubeVertexShader + 16, 16); // wait $0.src
	memcpy(program + 32, kV82Rm002CubeVertexShader + 32, 16); // COS, writes r8
	memcpy(program + 48, kV82Rm002CubeVertexShader + 0xc0, 16); // wait $0.dst
	memcpy(program + 64, kV82Rm002CubeVertexShader + 0xe0, 16); // wait $1.dst

	// A complete SIMD8 dword MOV would ordinarily preserve an incoming handle.
	uint8_t* move = program + 80;
	SetBits(move, 6, 0, 97);
	SetBits(move, 18, 16, 3);
	SetBits(move, 31, 31, 1);
	SetBits(move, 39, 36, 2);
	SetBits(move, 43, 40, 2);
	SetBits(move, 49, 48, 1);
	SetBits(move, 50, 50, 1);
	SetBits(move, 63, 56, 127);
	SetBits(move, 65, 64, 1);
	SetBits(move, 66, 66, 1);
	SetBits(move, 79, 72, 1);
	SetBits(move, 87, 80, 0x46);

	const size_t bytes = AppendVertexUrbWrite(program, 96,
		VertexUrbWriteDescriptor(1, true, false, false, 2), true,
		4U << 6, 127);
	SetBits(program + 96, 98, 98, 1);
	SetBits(program + 96, 111, 104, 123);

	ShaderPolicy::Analysis analysis = {};
	assert(ShaderPolicy::AnalyzeVertex(program, bytes, analysis)
		== ShaderPolicy::UnsupportedMessage);
}

static void
TestInterpolatedSample()
{
	using P = ShaderPolicy;
	const uint8_t original[] = {0x31, 0x40, 3, 0, 0, 0, 0x24, 0,
		0x0c, 12, 4, 0x20, 0x0c, 13, 0x80, 0};
	P::PixelSample s;
	assert(P::DecodePixelSample(original, 16, s) != P::Success);
	assert(P::DecodeInterpolatedSample(NULL, 16, s) == P::InvalidArgument);
	for (size_t n = 0; n < 16; ++n)
		assert(P::DecodeInterpolatedSample(original, n, s) == P::InvalidArgument);
	assert(P::DecodeInterpolatedSample(original, 16, s) == P::Success);
	assert(s.u == 12 && s.v == 13 && !s.response && s.binding == 2
		&& !s.sampler && !s.token && !s.distance);
	uint8_t ins[16];
	memcpy(ins, original, sizeof(ins));
	for (unsigned b = 0; b < 256; ++b) {
		for (unsigned i = 0; i < 16; ++i) {
			SetBits(ins, 88, 81, b);
			SetBits(ins, 91, 89, i & 7);
			SetBits(ins, 113, 113, i >> 3);
			SetBits(ins, 11, 8, 15 - i);
			const auto status = P::DecodeInterpolatedSample(ins, 16, s);
			if (b < P::kTypedSurfaceTableEntryCount)
				assert(status == P::Success && s.binding == b && s.sampler == i
					&& s.token == 15 - i && !s.distance);
			else {
				assert(status == (b >= 252 ? P::BindlessResource : P::UnsupportedAddressing));
				assert(!s.binding && !s.u && !s.v && !s.token);
			}
		}
	}
	const unsigned bad[][3] = {
		{34, 34, 1}, {48, 48, 1}, {49, 49, 1}, {55, 51, 3},
		{103, 99, 0}, {103, 99, 2}, {118, 114, 24}, {118, 114, 26},
		{79, 72, 13}, {79, 72, 2}, {111, 104, 3}, {63, 56, 125},
		{66, 66, 0}, {98, 98, 0}, {50, 50, 0}, {18, 16, 4}, {15, 8, 0x20}
	};
	for (const auto& change : bad) {
		memcpy(ins, original, sizeof(ins));
		SetBits(ins, change[0], change[1], change[2]);
		assert(P::DecodeInterpolatedSample(ins, 16, s) != P::Success);
		assert(!s.binding && !s.u && !s.v && !s.response);
	}
}


static void
TestPixelSampleLz()
{
	// Split U,V with four F32 result registers. This inspection alone
	// must not enable either ordinary sampling or transfer admission.
	const uint8_t original[] = {0x31, 0x95, 3, 0, 0, 0, 0x24, 124,
		0x0c, 24, 4, 0x20, 0x0c, 25, 0xe0, 0};
	ShaderPolicy::PixelSample sample;
	ShaderPolicy::Analysis a;
	assert(ShaderPolicy::DecodePixelSample(NULL, 16, sample) == ShaderPolicy::InvalidArgument);
	assert(ShaderPolicy::DecodePixelSample(original, 15, sample) == ShaderPolicy::InvalidArgument);
	assert(ShaderPolicy::DecodePixelSample(original, 16, sample) == ShaderPolicy::Success);
	assert(sample.binding == 2 && sample.sampler == 0 && sample.response == 124
		&& sample.u == 24 && sample.v == 25 && sample.token == 5 && sample.distance == 1);
	assert(ShaderPolicy::Analyze(original, 16, a) == ShaderPolicy::UnsupportedAddressing);
	assert(ShaderPolicy::InspectTransferFragment(original, 16, a) == ShaderPolicy::UnsupportedAddressing);
	assert(!a.instructionCount && !a.usesFilteredSampleLz);

	uint8_t ins[16];
	memcpy(ins, original, sizeof(ins));
	for (unsigned binding = 0; binding < 256; ++binding) {
		for (unsigned index = 0; index < 16; ++index) {
			SetBits(ins, 88, 81, binding);
			SetBits(ins, 91, 89, index & 7);
			SetBits(ins, 113, 113, index >> 3);
			auto result = ShaderPolicy::DecodePixelSample(ins, 16, sample);
			if (binding < ShaderPolicy::kTypedSurfaceTableEntryCount) {
				assert(result == ShaderPolicy::Success);
				assert(sample.binding == binding && sample.sampler == index);
			} else {
				assert(result == (binding >= 252 ? ShaderPolicy::BindlessResource
					: ShaderPolicy::UnsupportedAddressing));
				assert(!sample.binding && !sample.sampler && !sample.response);
			}
		}
	}
	const unsigned bad[][3] = {
		{34, 34, 1}, {48, 48, 1}, {49, 49, 1}, {55, 51, 3},
		{103, 99, 0}, {103, 99, 2}, {118, 114, 26}, {118, 114, 0},
		{79, 72, 25}, {79, 72, 124}, {111, 104, 127}, {63, 56, 125},
		{66, 66, 0}, {98, 98, 0}, {50, 50, 0}, {18, 16, 4}, {15, 8, 0x85}
	};
	for (const auto& change : bad) {
		memcpy(ins, original, sizeof(ins));
		SetBits(ins, change[0], change[1], change[2]);
		assert(ShaderPolicy::DecodePixelSample(ins, 16, sample) != ShaderPolicy::Success);
		assert(!sample.binding && !sample.u && !sample.v && !sample.response);
	}
}


static void
TestFilteredTransferInspection()
{
	// N100 Q2-009-I BLORP mip fragment, SHA-256 cb71c1ffd2bb1f50e45fd16c0b5dedc8d4f86a625a188fdbdc7c3d929c721082
	const uint8_t program[] = {
		0x40, 0x00, 0x04, 0x80, 0x10, 0x81, 0x05, 0x02, 0x44, 0x01, 0x14, 0x04,
		0x10, 0x10, 0x00, 0x11, 0x61, 0x00, 0x03, 0x00, 0x20, 0x02, 0x05, 0x08,
		0x64, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x00, 0x80,
		0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x61, 0x00, 0x03, 0x00, 0x10, 0x01, 0x05, 0x00, 0x05, 0x02, 0x44, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x61, 0x00, 0x03, 0x00, 0x10, 0x01, 0x05, 0x01,
		0x45, 0x02, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x02, 0x03, 0x00,
		0xa0, 0x01, 0x01, 0x21, 0x05, 0x00, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x61, 0x02, 0x03, 0x00, 0xa0, 0x01, 0x01, 0x20, 0x05, 0x01, 0x46, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x5b, 0x01, 0x03, 0x00, 0xa0, 0x02, 0x04, 0x03,
		0xe4, 0x04, 0x0a, 0x0a, 0x01, 0x21, 0x64, 0x04, 0x5b, 0x00, 0x03, 0x00,
		0xa0, 0x02, 0x04, 0x07, 0xe4, 0x05, 0x0a, 0x0a, 0x01, 0x20, 0x64, 0x05,
		0x31, 0x90, 0x03, 0x00, 0x00, 0x00, 0x24, 0x7c, 0x0c, 0x03, 0x02, 0x20,
		0x14, 0x07, 0xe0, 0x00, 0x01, 0x20, 0x00, 0x80, 0x00, 0x00, 0x01, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x01, 0x04, 0x80,
		0xa0, 0x4a, 0x01, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x32, 0x01, 0x03, 0x00, 0x04, 0x00, 0x00, 0x00, 0x24, 0x7c, 0x00, 0x58,
		0x00, 0x00, 0xc4, 0x00,
	};
	ShaderPolicy::Analysis a = {};
	ShaderPolicy::FailureTrace trace = {};
	assert(ShaderPolicy::Analyze(program, sizeof(program),
		ShaderPolicy::kFragmentStage, a, &trace) == ShaderPolicy::UnsupportedAddressing);
	assert(trace.valid && trace.instructionOffset == 144);
	assert(ShaderPolicy::InspectTransferFragment(program, sizeof(program), a)
		== ShaderPolicy::Success);
	assert(a.usesFilteredSampleLz && !a.usesSamplerLoadLz);
	assert(a.samplerSendCount == 1 && a.samplerIndexMaskByBindingTable[1] == 1);
	assert(a.renderTargetBindingMask == 1 && a.instructionCount == 13);
	uint8_t withTrailingBytes[sizeof(program) + 16] = {};
	memcpy(withTrailingBytes, program, sizeof(program));
	size_t exactBytes = 0;
	assert(ShaderPolicy::FindTransferFragmentSpan(withTrailingBytes,
		sizeof(withTrailingBytes), a, exactBytes, &trace)
		== ShaderPolicy::Success);
	assert(exactBytes == sizeof(program) && a.instructionCount == 13);
	assert(ShaderPolicy::FindProgramSpan(program, sizeof(program),
		ShaderPolicy::kFragmentStage, a, exactBytes)
		== ShaderPolicy::UnsupportedAddressing);
	assert(exactBytes == 0);

	uint8_t missingTerminal[sizeof(program)];
	memcpy(missingTerminal, program, sizeof(program));
	SetBits(missingTerminal + 192, 34, 34, 0);
	assert(ShaderPolicy::FindTransferFragmentSpan(missingTerminal,
		sizeof(missingTerminal), a, exactBytes, &trace)
		== ShaderPolicy::ExternalSideEffect);
	assert(exactBytes == 0);
	uint8_t wrongTerminal[sizeof(program)];
	memcpy(wrongTerminal, program, sizeof(program));
	SetBits(wrongTerminal + 192, 95, 92, 6);
	assert(ShaderPolicy::FindTransferFragmentSpan(wrongTerminal,
		sizeof(wrongTerminal), a, exactBytes, &trace)
		== ShaderPolicy::ExternalSideEffect);
	assert(exactBytes == 0);
	ShaderPolicy::Policy policy = {};
	policy.allowedSamplerIndexMaskByBindingTable[1] = 1;
	policy.allowRenderTargetWrite = true;
	policy.allowSamplerLoadLz = true;
	assert(!ShaderPolicy::IsAllowed(a, policy));

	const unsigned bad[][3] = {
		{103, 99, 0}, {103, 99, 1}, {103, 99, 3}, {98, 98, 0},
		{111, 104, 127}, {111, 104, 3}, {111, 104, 123},
		{79, 72, 124}, {63, 56, 125}, {18, 16, 4}, {55, 51, 3},
		{71, 67, 2}, {48, 48, 1}, {49, 49, 1}, {121, 121, 1},
		{122, 122, 1}, {118, 114, 25}, {66, 66, 0}, {50, 50, 0}
	};
	for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
		uint8_t mutated[sizeof(program)];
		memcpy(mutated, program, sizeof(program));
		SetBits(mutated + 144, bad[i][0], bad[i][1], bad[i][2]);
		assert(ShaderPolicy::InspectTransferFragment(mutated, sizeof(mutated),
			a, &trace) != ShaderPolicy::Success);
		assert(trace.valid && trace.instructionOffset == 144);
		assert(!a.usesFilteredSampleLz && a.instructionCount == 0);
	}
}


static void
CheckVertexBroadcastHazards(const uint8_t (&op)[16])
{
	uint8_t program[16 + sizeof(kV82Rm002CubeVertexShader)];
	ShaderPolicy::Analysis a = {};
	const struct { unsigned offset, dst, src; } hazards[] = {
		{0x10, 2, 7}, // pending SIN source
		{0x10, 7, 0}, // pending SIN result
		{0x10, 0, 2}, // overwrite pending SIN result
		{0xc0, 127, 2}, // overwrite copied handle
		{0x130, 9, 2}, // first URB payload has no source wait
	};
	for (const auto& h : hazards) {
		memcpy(program, kV82Rm002CubeVertexShader, h.offset);
		memcpy(program + h.offset, op, 16);
		program[h.offset + 7] = h.dst;
		program[h.offset + 9] = h.src;
		if (op[0] == 91)
			program[h.offset + 13] = 6;
		memcpy(program + h.offset + 16, kV82Rm002CubeVertexShader + h.offset,
			sizeof(kV82Rm002CubeVertexShader) - h.offset);
		assert(ShaderPolicy::AnalyzeVertex(program, sizeof(program), a) != ShaderPolicy::Success);
		assert(!a.instructionCount);
	}
	memcpy(program, op, 16);
	program[7] = 112;
	size_t bytes = AppendVertexUrbWrite(program, 16, VertexUrbWriteDescriptor());
	assert(ShaderPolicy::AnalyzeVertex(program, bytes, a) != ShaderPolicy::Success);
	assert(!a.instructionCount);
	// Both orders must stop at the second instruction, before
	// the missing terminal URB write could cause a separate failure.
	for (unsigned first = 0; first < 2; ++first) {
		ShaderPolicy::FailureTrace trace = {};
		memcpy(program + 16 * first, op, 16);
		AppendSamplerSend(program, 16 * (1 - first), 9, 3);
		assert(ShaderPolicy::Analyze(program, 32, ShaderPolicy::kVertexStage, a, &trace)
			!= ShaderPolicy::Success);
		assert(trace.valid && trace.instructionOffset == 16 && !a.instructionCount);
	}
	uint8_t mixed[16 + sizeof(kRm006V81tVertexProgram)];
	for (size_t i = 0; i <= sizeof(kRm006V81tVertexProgram) - 16; i += 16) {
		memcpy(mixed, kRm006V81tVertexProgram, i);
		memcpy(mixed + i, op, 16);
		memcpy(mixed + i + 16, kRm006V81tVertexProgram + i, sizeof(kRm006V81tVertexProgram) - i);
		assert(ShaderPolicy::AnalyzeVertex(mixed, sizeof(mixed), a) != ShaderPolicy::Success);
		assert(!a.instructionCount);
	}
}


static void
TestVertexFloatBroadcastMad()
{
	const uint8_t mad[] = {
		0x5b, 0, 3, 0, 0xa0, 2, 4, 123, 0x84, 2, 2, 2, 0xc4, 2, 5, 5
	};
	uint8_t program[16 + sizeof(kV82Rm002CubeVertexShader)];
	memcpy(program, mad, 16);
	memcpy(program + 16, kV82Rm002CubeVertexShader, sizeof(kV82Rm002CubeVertexShader));
	ShaderPolicy::Analysis a = {};
	for (unsigned i = 0; i < 64; ++i) {
		program[8] = 4 + 32 * (i % 8);
		program[12] = 4 + 32 * (i / 8);
		assert(ShaderPolicy::AnalyzeVertex(program, sizeof(program), a) == ShaderPolicy::Success);
		assert(!a.vertexRawReadSendCount && a.urbEotWriteCount == 1);
	}
	const struct { unsigned byte, value; } invalid[] = {
		{1, 1}, {2, 4}, {3, 0x80}, {4, 0xa2}, {5, 0x0a}, {6, 0}, {6, 12},
		{7, 128}, {7, 1}, {7, 2}, {7, 5}, {8, 12}, {9, 128}, {9, 1},
		{10, 10}, {11, 10}, {12, 12}, {13, 128}, {13, 1}, {14, 4}, {15, 128}, {15, 1}
	};
	for (const auto& change : invalid) {
		memcpy(program, mad, 16);
		program[change.byte] = change.value;
		assert(ShaderPolicy::AnalyzeVertex(program, sizeof(program), a) != ShaderPolicy::Success);
		assert(!a.instructionCount);
	}
	// After SIN and before its destination wait, vary one source
	// at a time. A distinct destination leaves all three independent.
	memcpy(program, kV82Rm002CubeVertexShader, 16);
	memcpy(program + 32, kV82Rm002CubeVertexShader + 16, sizeof(kV82Rm002CubeVertexShader) - 16);
	const unsigned sources[] = {9, 13, 15};
	for (unsigned src : sources) {
		memcpy(program + 16, mad, 16);
		assert(ShaderPolicy::AnalyzeVertex(program, sizeof(program), a) == ShaderPolicy::Success);
		program[16 + src] = 0;
		ShaderPolicy::FailureTrace trace = {};
		assert(ShaderPolicy::Analyze(program, sizeof(program), ShaderPolicy::kVertexStage, a, &trace)
			== ShaderPolicy::UnsupportedOpcode);
		assert(trace.valid && trace.instructionOffset == 16 && !a.instructionCount);
	}
	// Insert a split write before the COS result in r8 is ready.
	// The original payload r9..r16 is disjoint. Shift the base so
	// r8 is in the data block without overlapping the r1 header.
	memcpy(program, kV82Rm002CubeVertexShader, 0x30);
	memcpy(program + 0x30, kV82Rm002CubeVertexShader + 0x120, 16);
	memcpy(program + 0x40, kV82Rm002CubeVertexShader + 0x30, sizeof(kV82Rm002CubeVertexShader) - 0x30);
	assert(ShaderPolicy::AnalyzeVertex(program, sizeof(program), a) == ShaderPolicy::Success);
	for (unsigned base = 2; base <= 8; ++base) {
		program[0x30 + 13] = base;
		ShaderPolicy::FailureTrace trace = {};
		assert(ShaderPolicy::Analyze(program, sizeof(program), ShaderPolicy::kVertexStage, a, &trace)
			== ShaderPolicy::UnsupportedOpcode);
		assert(trace.valid && trace.instructionOffset == 0x30 && !a.instructionCount);
	}
	// The contiguous form also reads beyond the header.
	AppendVertexUrbWrite(program, 0x30, VertexUrbWriteDescriptor(), false, 0, 4);
	ShaderPolicy::FailureTrace contiguous = {};
	assert(ShaderPolicy::Analyze(program, sizeof(program), ShaderPolicy::kVertexStage, a, &contiguous)
		== ShaderPolicy::UnsupportedOpcode);
	assert(contiguous.valid && contiguous.instructionOffset == 0x30 && !a.instructionCount);
	CheckVertexBroadcastHazards(mad);
}


static void
TestVertexFloatBroadcastAdd()
{
	const uint8_t add[] = {
		0x40, 0, 3, 0x80, 0xa0, 0x8a, 5, 0, 0x44, 2, 0, 0x0a, 0, 0, 0x80, 0xbf
	};
	uint8_t program[16 + sizeof(kV82Rm002CubeVertexShader)];
	memcpy(program, add, 16);
	memcpy(program + 16, kV82Rm002CubeVertexShader, sizeof(kV82Rm002CubeVertexShader));
	ShaderPolicy::Analysis a = {};
	for (unsigned channel = 0; channel < 8; ++channel) {
		program[8] = 4 + 32 * channel;
		program[7] = channel ? 16 : 0;
		program[12] = channel;
		assert(ShaderPolicy::AnalyzeVertex(program, sizeof(program), a) == ShaderPolicy::Success);
		assert(!a.vertexRawReadSendCount && a.urbEotWriteCount == 1);
	}
	const struct { unsigned byte, value; } invalid[] = {
		{1, 1}, {2, 4}, {3, 0}, {4, 0xa2}, {5, 0xaa}, {6, 1}, {7, 128},
		{7, 1}, {7, 2}, {8, 12}, {9, 1}, {9, 128}, {10, 1}, {11, 0x1a}
	};
	for (const auto& change : invalid) {
		memcpy(program, add, 16);
		program[change.byte] = change.value;
		assert(ShaderPolicy::AnalyzeVertex(program, sizeof(program), a) != ShaderPolicy::Success);
		assert(!a.instructionCount);
	}
	CheckVertexBroadcastHazards(add);
}


static void
TestVertexAccumulatorSelect()
{
	// SIMD8 CMP, predicated SEL from a broadcast GRF, inverted SEL
	// from the same accumulator, and ADD to a direct GRF.
	const uint8_t chain[] = {
		0x70, 0, 3, 0, 0x60, 0x86, 5, 12, 5, 5, 0x46, 0x16, 4, 0, 0, 0,
		0x62, 0, 3, 1, 0xa0, 0x8a, 1, 33, 4, 23, 0, 10, 0x33, 0x33, 0x33, 0x3f,
		0x62, 2, 3, 0x11, 0xa0, 0x8a, 1, 33, 1, 33, 0x46, 10, 0, 0, 0x40, 0xbf,
		0x40, 1, 3, 0, 0xa0, 10, 5, 19, 1, 33, 0x46, 10, 5, 2, 0x46, 0
	};
	uint8_t p[sizeof(chain) + 16] = {};
	memcpy(p, chain, sizeof(chain));
	const size_t size = AppendVertexUrbWrite(p, sizeof(chain), VertexUrbWriteDescriptor());
	ShaderPolicy::Analysis a = {};
	auto accepted = [&]() {
		return ShaderPolicy::AnalyzeVertex(p, size, a) == ShaderPolicy::Success;
	};
	assert(accepted());
	p[23] = p[39] = p[41] = p[57] = 32;
	p[25] = 127;
	p[28] = 0xff;
	assert(accepted());
	auto reject = [&](unsigned offset, uint8_t value) {
		memcpy(p, chain, sizeof(chain));
		p[offset] = value;
		assert(!accepted());
	};
	reject(19, 2); // unsupported predicate
	reject(18, 0x43); // unwritten flag
	reject(18, 4); // SIMD16
	reject(22, 9); // accumulator subregister
	reject(23, 34); // different ARF
	reject(25, 128); // broadcast beyond GRFs
	reject(25, 1); // URB handle
	reject(26, 1); // indirect source
	reject(41, 32); // wrong accumulator
	reject(42, 0); // scalar feedback
	reject(55, 1); // clobber handle
	reject(55, 128); // destination beyond GRFs
	reject(57, 32); // consume undefined accumulator
	reject(61, 128); // second source beyond GRFs
	reject(62, 0); // invalid ADD region
	memcpy(p, chain, sizeof(chain));
	memmove(p + 16, p + 32, size - 32);
	assert(ShaderPolicy::AnalyzeVertex(p, size - 16, a) != ShaderPolicy::Success);
	memcpy(p, chain, sizeof(chain));
	AppendVertexUrbWrite(p, 48, VertexUrbWriteDescriptor());
	assert(ShaderPolicy::AnalyzeVertex(p, size - 16, a) != ShaderPolicy::Success);
}

static void
TestInstancedVertexUpload()
{
	uint8_t upload[sizeof(kInstancedVertexUpload)];
	memcpy(upload, kInstancedVertexUpload, sizeof(upload));
	ShaderPolicy::Analysis analysis = {};
	ShaderPolicy::FailureTrace failure = {};
	size_t span = 0;
	auto scan = [&](size_t bytes) {
		return ShaderPolicy::FindProgramSpan(upload, bytes, ShaderPolicy::kVertexStage,
			analysis, span, &failure);
	};
	assert(scan(sizeof(upload)) == ShaderPolicy::Success);
	assert(span == 896);
	assert(analysis.urbWriteCount == 2);
	assert(analysis.urbEotWriteCount == 1);
	assert(analysis.vertexRawReadSendCount == 0);
	assert(analysis.samplerSendCount == 0);
	assert(ShaderPolicy::IsAllowed(analysis, ShaderPolicy::Policy{}));

	// An invalid instruction in the table lies outside the executable span.
	memset(upload + span, 0xff, sizeof(upload) - span);
	assert(scan(sizeof(upload)) == ShaderPolicy::Success);
	assert(span == 896);
	assert(scan(880) != ShaderPolicy::Success);
	assert(span == 0);

	auto reject = [&](size_t offset, uint8_t value, size_t failureOffset) {
		memcpy(upload, kInstancedVertexUpload, sizeof(upload));
		upload[offset] = value;
		assert(scan(sizeof(upload)) != ShaderPolicy::Success);
		assert(span == 0);
		assert(failure.valid);
		assert(failure.instructionOffset == failureOffset);
	};
	reject(224 + 3, 0x81, 224); // Mask-disabled selection.
	reject(288 + 7, 0x21, 288); // Reseed acc1 while its value is live.
	reject(720 + 3, 0x80, 720); // Mask-disabled consumption.
	reject(736 + 9, 0x21, 736); // Consume acc1 a second time.
	reject(736 + 8, 0x05, 736); // Ordinary ADD leaves acc0 live.
}


int
main()
{
	TestInstancedVertexUpload();
	TestVertexAccumulatorSelect();
	TestVertexFloatBroadcastAdd();
	TestVertexFloatBroadcastMad();
	TestInterpolatedSample();
	TestPixelSampleLz();
	TestFilteredTransferInspection();
	TestRm006SignedWordBroadcastShift();
	TestFragmentMathWaits();
	TestFragmentUnaryMath();
	TestRm006LightingFragment();
	TestFindsCompleteReconstructedV81tRm006VertexSpan();
	TestRm006ImmediateAlu();
	TestRm005DualOutputFragment();
	TestAcceptsCapturedV81Rm002CubeVertexShader();
	TestV81tRm006RawAddressAddsAreNarrowAndFailClosed();
	TestRecognizesOnlyCapturedRm006VertexRawRead();
	TestV81tRm006RsqDestinationScoreboardIsEnforced();
	TestV81tRm006PostRsqMadRemainsBoundedByScoreboards();
	TestV81tRm006PostRsqMad704RemainsBoundedByScoreboards();
	TestV81tRm006PostRsqMad720RemainsBoundedByScoreboards();
	TestV81tRm006RsqWaitMul736RemainsBoundedByScoreboards();
	TestMathWriteCannotRestoreVertexHandleProvenance();
	TestAlphaDiscard();
	TestMaskedColorWrite();
	TestProgramEndIsOnlyABoundary();
	TestBroadcastFloatAddOperands();
	TestExtractsSampledBindingAndSamplerReachability();
	TestAllowsSupportedThreeSourceAluBeforeSampleSend();
	TestAppliesPerBindingSamplerPolicy();
	TestRequiresAuthorizationForSupportedRenderTargetWrite();
	TestAcceptsMesaVertexUrbWriteAsTerminalEot();
	TestFindsFirstOwnerValidatedTerminalShaderSpan();
	TestSpanDiagnosticIdentifiesRejectedInstruction();
	TestAcceptsCapturedGfx12CompareAluWithKnownConditionModifier();
	TestAcceptsCapturedGfx12CompareAluWithNullDestination();
	TestVertexRegisterCompareToNull();
	TestVertexUnsignedImmediateSelect();
	TestRejectsGfx12CompareAluWithReservedConditionModifier();
	TestRejectsFlagRegisterSelectionOnOtherAluOpcodes();
	TestAcceptsCapturedFragmentAddUsingMatchingAccumulator();
	TestAcceptsCapturedPredicatedSelAfterCompareFlagWrite();
	TestRm003PredicatedImmediateSelect();
	TestRejectsPredicatedSelWithoutValidatedCompareFlag();
	TestRejectsPredicatedSelUsingDifferentCompareFlag();
	TestRejectsUnpredicatedSelReadingAccumulator();
	TestAcceptsCapturedFragmentSelWithLessThanOneImmediate();
	TestRejectsDifferentAccumulatorOnCapturedImmediateSel();
	TestSpanFinderRejectsProgramsWithoutTerminalEot();
	TestSpanFinderRequiresFragmentRenderTargetEot();
	TestVertexUrbWriteCanFollowSamplerSend();
	TestAcceptsMultipleVertexUrbWritesWithOneTerminalEot();
	TestBoundsVertexUrbWritesByTheImmediateOffsetAndFullPayload();
	TestAcceptsSplitUrbWriteWithProvenHandleAndCheckedPayload();
	TestAcceptsSimd8SingleSourceRenderTargetWrite();
	TestV52BlorpCopyProgramsRequireTexelLoadAuthorization();
	TestAcceptsV52BlorpCopyPackedCoordinateAdd();
	TestAcceptsV52BlorpCopyMadWithLocalAccumulator();
	TestAcceptsCapturedV52SplitTextureSample();
	TestRejectsMalformedV52SplitTextureSample();
	TestRejectsUnmatchedSamplerCompletionWait();
	TestAcceptsCapturedV51Simd8SplitRenderTargetWrite();
	TestRejectsMalformedCapturedV51SplitRenderTargetPayloads();
	TestRejectsVertexUrbWriteInFragmentStageAndNonterminalForms();
	TestRejectsMalformedVertexUrbTerminalDescriptors();
	TestRejectsEotUrbPayloadOutsideReservedRegisters();
	TestAcceptsBothEotPayloadRegisterBoundaries();
	TestRejectsEotPayloadThatCrossesReservedRegisterWindow();
	TestRequiresMessageSpecificSendDestinations();
	TestAllowsEotOnlyOnFinalLastTargetWrite();
	TestRejectsEotSendPayloadOutsideReservedRegisters();
	TestRejectsEotOnSampler();
	TestRejectsEotWithoutLastTargetAndBeforeTrailingInstruction();
	TestRejectsUnsupportedRenderTargetWriteVariants();
	TestRejectsDynamicAndBindlessResourceAddressing();
	TestEnforcesGfx120TypedSurfaceBindingTableLimit();
	TestRejectsOversizedSamplerPayload();
	TestAllowsMaximumSamplerPayload();
	TestAcceptsSamplerResponseLengthComponentGroups();
	TestRejectsInvalidSamplerResponseLengthGroups();
	TestRejectsCompareSamplerMessagesAndWideDerivatives();
	TestRejectsSideEffectsControlFlowAndUnsupportedMessages();
	TestRejectsIndirectAluOperandsAndArchitecturalRegisters();
	TestRejectsMalformedAndOverBoundSpans();
	TestRejectsNopWithReservedBits();
	return 0;
}
