// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_COMPUTE_SHADER_H
#define INTEL_N100_GEN12_COMPUTE_SHADER_H

#include "IntelN100Gen12ComputeDispatch.h"
#include "IntelN100Gen12ComputeShaderMessages.h"


// The GFX120 ANV lowering of a strided, word-wise buffer inversion. Verify
// its control flow and scheduling before reasoning about the SEND offsets.
// The owner must resolve and freeze all referenced state and buffer views.
class IntelN100Gen12ComputeShader {
public:
	static const size_t kBindingCapacity = 31;
	struct Resources {
		const uint8_t* constants;
		size_t constantBytes;
		// Frozen BTI metadata bytes [12,28).
		const uint8_t* lengthRead;
		size_t lengthReadBytes;
		uint64_t bindingBytes[kBindingCapacity];
	};

	struct Proof {
		unsigned metadataBinding;
		unsigned inputBinding;
		unsigned outputBinding;
		uint32_t iterations;
		uint32_t accessBytes;
	};

	struct Bindings {
		unsigned metadata;
		unsigned input;
		unsigned output;
	};

	// Discover the three BTIs before reading any descriptor or metadata.
	// This does not prove reachability or authorize buffer access.
	static bool InspectBindings(const uint8_t* program, size_t size, Bindings& bindings)
	{
		bindings = {};
		if (program == NULL || size != 64 * 16)
			return false;
		const unsigned firstTemporary = program[7];
		if (firstTemporary < 22 || firstTemporary > 96 || (firstTemporary & 1) != 0)
			return false;
		const unsigned bank = firstTemporary - 22;
		if (!MatchesInstructions(program, bank))
			return false;

		unsigned unused, metadata, input, output;
		if (!MessageAt(program, 13, 0x40, Messages::FlatThreeDwordRead,
				28, 0, 5, bank, unused)
			|| !MessageAt(program, 39, 0xf1, Messages::MetadataBlockRead,
				29, 0, 8, bank, metadata)
			|| !MessageAt(program, 58, 0x94, Messages::BufferDwordRead,
				20, 0, 21, bank, input)
			|| !MessageAt(program, 60, 0x93, Messages::BufferDwordWrite,
				20, 30, 0, bank, output)
			|| !MessageAt(program, 63, 0x01, Messages::ThreadEnd,
				127, 0, 0, bank, unused)
			|| metadata >= kBindingCapacity || input >= kBindingCapacity
			|| output >= kBindingCapacity || input == output || metadata == input
			|| metadata == output)
			return false;

		bindings = {metadata, input, output};
		return true;
	}

	static bool Validate(const uint8_t* program, size_t size,
		const IntelN100Gen12ComputeDispatch::Walker& walker,
		const Resources& resources, uint32_t maxIterations, Proof& proof)
	{
		proof = {};
		if (walker.groups[0] != 1 || walker.groups[1] != 1 || walker.groups[2] != 1
			|| walker.threads != 1 || walker.simdWidth != 8 || walker.lastThreadMask != 1
			|| resources.constants == NULL || resources.constantBytes < 32
			|| resources.lengthRead == NULL || resources.lengthReadBytes != 16
			|| program == NULL || size != 64 * 16)
			return false;

		// Freeze the direct path and make the computed invocation index zero.
		for (unsigned axis = 0; axis < 3; axis++) {
			if (Word(resources.constants + 8 + axis * 4) != 1
				|| Word(resources.constants + 20 + axis * 4) != 0)
				return false;
		}
		Bindings bindings;
		if (!InspectBindings(program, size, bindings)
			|| resources.bindingBytes[bindings.metadata] < 28)
			return false;

		// The pre-tested loop loads and stores four bytes at 16*i. BTI
		// metadata returns the output length and the quotient divisor is one.
		const uint32_t outputBytes = Word(resources.lengthRead + 12);
		const uint32_t iterations = outputBytes / 16;
		if (iterations == 0 || iterations > maxIterations
			|| outputBytes != resources.bindingBytes[bindings.output])
			return false;
		const uint32_t lastAccessEnd = (iterations - 1) * 16 + 4;
		if (lastAccessEnd > resources.bindingBytes[bindings.input])
			return false;

		proof = {bindings.metadata, bindings.input, bindings.output, iterations, lastAccessEnd};
		return true;
	}

private:
	using Messages = IntelN100Gen12ComputeShaderMessages;
	enum Opcode : uint8_t {
		Sync = 0x01, If = 0x22, Else = 0x24, EndIf = 0x25,
		While = 0x27, Break = 0x28, Math = 0x38, Add = 0x40,
		Multiply = 0x41, Move = 0x61, Complement = 0x64,
		ShiftRight = 0x68, ShiftLeft = 0x69, Compare = 0x70
	};
	struct Instruction {
		uint8_t index;
		Opcode opcode;
		uint8_t scoreboard;
		uint16_t control;
		uint16_t types;
		uint8_t destinationRegion;
		uint8_t destination;
		uint16_t source0Region;
		uint8_t source0Subregister;
		uint8_t source0;
		uint32_t source1;
		bool registerSource1;
	};

	static uint32_t Word(const uint8_t* bytes)
	{
		return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8
			| (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
	}

	static unsigned Register(unsigned reg, unsigned bank)
	{
		return reg >= 2 && reg < 127 ? reg + bank : reg;
	}

	static bool Matches(const uint8_t* bytes, const Instruction& instruction, unsigned bank)
	{
		uint32_t source1 = instruction.source1;
		if (instruction.registerSource1)
			source1 = (source1 & 0xffff00ff) | Register((source1 >> 8) & 0xff, bank) << 8;
		const uint32_t source0 = (uint32_t)instruction.source0Region << 16
			| Register(instruction.source0, bank) << 8 | instruction.source0Subregister;
		return Word(bytes) == ((uint32_t)instruction.control << 16
				| (uint32_t)instruction.scoreboard << 8 | instruction.opcode)
			&& Word(bytes + 4) == (Register(instruction.destination, bank) << 24
				| (uint32_t)instruction.destinationRegion << 16 | instruction.types)
			&& Word(bytes + 8) == source0 && Word(bytes + 12) == source1;
	}

	static bool MessageAt(const uint8_t* program, unsigned index, uint8_t scoreboard,
		Messages::Kind kind, unsigned address, unsigned value, unsigned response,
		unsigned bank, unsigned& binding)
	{
		const uint8_t* bytes = program + index * 16;
		Messages::Message message;
		if (bytes[1] != scoreboard || !Messages::Decode(bytes, 16, message)
			|| message.kind != kind || message.addressGrf != Register(address, bank)
			|| message.valueGrf != Register(value, bank)
			|| message.responseGrf != Register(response, bank))
			return false;
		binding = message.bindingIndex;
		return true;
	}

	// The known operand regions and dependency distances are part of the
	// proof: changing a wait can cause an otherwise bounded SEND to use a
	// stale address. Send operands and direct BTIs are checked separately.
	static bool MatchesInstructions(const uint8_t* program, unsigned bank)
	{
		static const Instruction instructions[] = {
			// Load r0 group IDs and select direct or indirect dimensions.
			{0, Move, 0x00, 0x8003, 0x0220, 0x05, 22,
				0x0000, 0x24, 0, 0x00000000, false},
			{1, Move, 0x00, 0x8003, 0x0220, 0x05, 23,
				0x0000, 0xc4, 0, 0x00000000, false},
			{2, Move, 0x00, 0x8003, 0x0220, 0x05, 2,
				0x0000, 0xe4, 0, 0x00000000, false},
			{3, Compare, 0x00, 0x8043, 0x8660, 0x05, 3,
				0x1600, 0x84, 1, 0xffffffff, false},
			{4, Sync, 0x01, 0x8000, 0x0000, 0x01, 0,
				0x0000, 0x00, 0, 0x00000000, false},
			{5, Move, 0x00, 0x0003, 0x0660, 0x01, 0,
				0x2000, 0x04, 3, 0x00000000, false},
			{6, If, 0x00, 0x0103, 0xc000, 0x00, 0,
				0x0000, 0xf0, 0, 0x000000c0, false},
			// Inactive indirect arm for the validated direct CURBE.
			{7, Move, 0x00, 0x8003, 0x0220, 0x06, 4,
				0x0000, 0x44, 1, 0x00000000, false},
			{8, Move, 0x01, 0x8003, 0x0220, 0x26, 4,
				0x0000, 0x64, 1, 0x00000000, false},
			{9, Sync, 0x01, 0x8000, 0x0000, 0x01, 0,
				0x0000, 0x00, 0, 0x00000000, false},
			{10, Move, 0x00, 0x0003, 0x0660, 0x26, 28,
				0x0000, 0x24, 4, 0x00000000, false},
			{11, Move, 0x01, 0x0003, 0x0660, 0x06, 28,
				0x0000, 0x04, 4, 0x00000000, false},
			{12, Sync, 0x01, 0x8000, 0x0000, 0x01, 0,
				0x0000, 0x00, 0, 0x00000000, false},
			// Wait on A64 read and collect XYZ dimensions.
			{14, Move, 0x20, 0x0003, 0x0220, 0x05, 26,
				0x0046, 0x05, 7, 0x00000000, false},
			{15, Move, 0x00, 0x0003, 0x0220, 0x05, 24,
				0x0046, 0x05, 5, 0x00000000, false},
			{16, Move, 0x00, 0x0003, 0x0220, 0x05, 25,
				0x0046, 0x05, 6, 0x00000000, false},
			{17, Else, 0x00, 0x0003, 0xc000, 0x00, 0,
				0x0000, 0x40, 0, 0x00000040, false},
			// Load direct XYZ dimensions and reconverge.
			{18, Move, 0x04, 0x0003, 0x0220, 0x05, 26,
				0x0000, 0x84, 1, 0x00000000, false},
			{19, Move, 0x04, 0x0003, 0x0220, 0x05, 24,
				0x0000, 0x44, 1, 0x00000000, false},
			{20, Move, 0x04, 0x0003, 0x0220, 0x05, 25,
				0x0000, 0x64, 1, 0x00000000, false},
			{21, EndIf, 0x00, 0x0003, 0x4000, 0x00, 0,
				0x0000, 0x00, 0, 0x00000010, false},
			// Calculate group products, base-adjusted coordinates and metadata header.
			{22, Multiply, 0x02, 0x0003, 0x0660, 0x05, 6,
				0x0146, 0x05, 24, 0x00561906, true},
			{23, Multiply, 0x00, 0x0003, 0x0660, 0x05, 31,
				0x0146, 0x05, 24, 0x00561916, true},
			{24, Move, 0x30, 0x8003, 0x4220, 0x05, 29,
				0x0000, 0x00, 0, 0x00000000, false},
			{25, Add, 0x00, 0x8003, 0x0660, 0x05, 11,
				0x0600, 0x04, 22, 0x000001a4, true},
			{26, Add, 0x00, 0x8003, 0x0660, 0x05, 12,
				0x0600, 0x04, 23, 0x000001c4, true},
			{27, Add, 0x00, 0x8003, 0x0660, 0x05, 13,
				0x0600, 0x04, 2, 0x000001e4, true},
			{28, Move, 0x00, 0x0003, 0x4220, 0x05, 27,
				0x0000, 0x00, 0, 0x00000000, false},
			{29, Add, 0x06, 0x0003, 0x0110, 0x16, 6,
				0x0156, 0x16, 6, 0x00561f06, true},
			{30, Move, 0x06, 0x8000, 0x4620, 0x45, 29,
				0x0000, 0x00, 0, 0x0000000c, false},
			{31, Sync, 0x05, 0x8000, 0x0000, 0x01, 0,
				0x0000, 0x00, 0, 0x00000000, false},
			{32, Multiply, 0x00, 0x0003, 0x0660, 0x05, 15,
				0x0146, 0x05, 24, 0x00000c04, true},
			{33, Multiply, 0x00, 0x0003, 0x0660, 0x05, 34,
				0x0146, 0x05, 24, 0x00000c14, true},
			{34, Multiply, 0x04, 0x0003, 0x0660, 0x05, 7,
				0x0146, 0x05, 6, 0x00561a06, true},
			{35, Multiply, 0x00, 0x0003, 0x0660, 0x05, 32,
				0x0146, 0x05, 6, 0x00561a16, true},
			{36, Sync, 0x07, 0x8000, 0x0000, 0x01, 0,
				0x0000, 0x00, 0, 0x00000000, false},
			{37, Multiply, 0x00, 0x0003, 0x0660, 0x05, 14,
				0x0146, 0x05, 6, 0x00000d04, true},
			{38, Multiply, 0x00, 0x0003, 0x0660, 0x05, 33,
				0x0146, 0x05, 6, 0x00000d14, true},
			// Finish coordinate arithmetic, then extract descriptor length.
			{40, Add, 0x05, 0x0003, 0x0110, 0x16, 15,
				0x0156, 0x16, 15, 0x00562206, true},
			{41, Add, 0x04, 0x0003, 0x0110, 0x16, 7,
				0x0156, 0x16, 7, 0x00562006, true},
			{42, Add, 0x03, 0x0003, 0x0110, 0x16, 14,
				0x0156, 0x16, 14, 0x00562106, true},
			{43, Add, 0x01, 0x0003, 0x0660, 0x05, 16,
				0x0646, 0x05, 14, 0x00460f05, true},
			{44, Sync, 0x01, 0x8000, 0x0000, 0x01, 0,
				0x0000, 0x00, 0, 0x00000000, false},
			{45, Add, 0x00, 0x0003, 0x0660, 0x05, 17,
				0x0646, 0x05, 16, 0x00000b04, true},
			{46, ShiftRight, 0x21, 0x8003, 0x8220, 0x05, 9,
				0x0200, 0x64, 8, 0x00000004, false},
			{47, Sync, 0x01, 0x8000, 0x0000, 0x01, 0,
				0x0000, 0x00, 0, 0x00000000, false},
			// Divide by invocation count and calculate first index.
			{48, Math, 0x42, 0x0003, 0x0220, 0x05, 10,
				0xc200, 0x04, 9, 0x00460705, true},
			{49, Multiply, 0xa2, 0x0003, 0x0660, 0x05, 18,
				0x0146, 0x05, 10, 0x00561106, true},
			{50, Multiply, 0x00, 0x0003, 0x0660, 0x05, 35,
				0x0146, 0x05, 10, 0x00561116, true},
			{51, Add, 0x01, 0x0003, 0x0110, 0x16, 18,
				0x0156, 0x16, 18, 0x00562306, true},
			// Pre-test the unsigned induction variable.
			{52, Compare, 0x02, 0x0003, 0x0220, 0x01, 0,
				0x4246, 0x05, 27, 0x00460a05, true},
			{53, Break, 0x00, 0x0103, 0xc000, 0x00, 0,
				0x0000, 0x80, 0, 0x00000080, false},
			// Use i*16 for both SENDs, invert input, and increment i.
			{54, Add, 0x03, 0x0003, 0x0660, 0x05, 19,
				0x0646, 0x05, 18, 0x00461b05, true},
			{55, Add, 0x00, 0x0003, 0x8660, 0x05, 27,
				0x0646, 0x05, 27, 0x00000001, false},
			{56, Sync, 0x33, 0x8000, 0x0000, 0x01, 0,
				0x0000, 0x00, 0, 0x00000000, false},
			{57, ShiftLeft, 0x02, 0x0003, 0x8660, 0x05, 20,
				0x0246, 0x05, 19, 0x00000004, false},
			{59, Complement, 0x24, 0x0003, 0x0660, 0x05, 30,
				0x0046, 0x05, 21, 0x00000000, false},
			// Branch to compare or pass the preserved thread header to TS.
			{61, While, 0x00, 0x0003, 0x4000, 0x00, 0,
				0x0000, 0x00, 0, 0xffffff70, false},
			{62, Move, 0x00, 0x8003, 0x0220, 0x05, 127,
				0x0046, 0x05, 0, 0x00000000, false},
		};
		for (const auto& instruction : instructions) {
			if (!Matches(program + instruction.index * 16, instruction, bank))
				return false;
		}
		return true;
	}
};

#endif
