// SPDX-License-Identifier: MIT

#include "IntelN100Gen12ComputeShaderMessages.h"

#include <assert.h>
#include <string.h>


using Decoder = IntelN100Gen12ComputeShaderMessages;

// The four memory SENDs and the terminating TS SEND from V153D case 2.
static const uint8_t kMessages[][16] = {
	{0x31, 0x40, 0x03, 0x00, 0x00, 0x00, 0x1c, 0x05, 0x14, 0x1c, 0xfa, 0xc1, 0x00, 0x00, 0x1a, 0x01},
	{0x31, 0xf1, 0x03, 0x80, 0x00, 0x00, 0x0c, 0x08, 0x0c, 0x1d, 0x00, 0x90, 0x00, 0x00, 0x10, 0x02},
	{0x31, 0x94, 0x03, 0x00, 0x00, 0x00, 0x0c, 0x15, 0x0c, 0x14, 0x02, 0xcc, 0x00, 0x00, 0x1a, 0x00},
	{0x31, 0x93, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0c, 0x14, 0x04, 0xcc, 0x0c, 0x1e, 0x9a, 0x00},
	{0x31, 0x01, 0x03, 0x80, 0x04, 0x00, 0x00, 0x00, 0x0c, 0x7f, 0x00, 0x70, 0x00, 0x00, 0x00, 0x00},
};


int
main()
{
	const Decoder::Kind kinds[] = {Decoder::FlatThreeDwordRead,
		Decoder::MetadataBlockRead, Decoder::BufferDwordRead,
		Decoder::BufferDwordWrite, Decoder::ThreadEnd};
	const unsigned payload[] = {28, 29, 20, 20, 127};
	for (size_t i = 0; i < 5; i++) {
		Decoder::Message message;
		assert(Decoder::Decode(kMessages[i], 16, message));
		assert(message.kind == kinds[i] && message.addressGrf == payload[i]);
		assert(!Decoder::Decode(kMessages[i], 15, message));
	}
	uint8_t message[16];
	memcpy(message, kMessages[3], sizeof(message));
	Decoder::Message decoded;
	assert(Decoder::Decode(message, sizeof(message), decoded));
	assert(decoded.bindingIndex == 2 && decoded.valueGrf == 30);
	message[10] ^= 4; // Direct BTI field, not an opcode or addressing mode.
	assert(Decoder::Decode(message, sizeof(message), decoded));
	assert(decoded.bindingIndex == 0);

	const struct {
		size_t byte;
		uint8_t mask;
	} invalid[] = {
		{3, 1}, {3, 0x20}, {4, 4}, {6, 1}, {8, 4},
		{10, 1}, {11, 0x10}, {12, 4}, {14, 0x20}
	};
	for (const auto& mutation : invalid) {
		memcpy(message, kMessages[3], sizeof(message));
		message[mutation.byte] ^= mutation.mask;
		assert(!Decoder::Decode(message, sizeof(message), decoded));
	}
}
