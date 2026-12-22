// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_SHADER_EFFECT_POLICY_H
#define INTEL_N100_GEN12_SHADER_EFFECT_POLICY_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "IntelN100Gen12FragmentLightingPolicy.h"

// A deliberately narrow GFX12 Xe instruction scanner for sampled-image,
// vertex-output, and render-target effects. The encoding is derived from Mesa
// 26.3.0's src/intel/compiler/gen/xe.json and gen_encoding.cpp. Sampler and
// render-cache descriptor meanings follow brw_eu.h, brw_eu_defines.h,
// brw_shader.cpp, and brw_lower_logical_sends.cpp. Compact instructions and
// every opcode outside the explicit pure-ALU/SEND subset fails closed. SENDC
// is accepted only for Mesa's exact static render-target-write descriptor form.
// Vertex analysis also accepts bounded SIMD8 URB writes and requires one
// final EOT.
class IntelN100Gen12ShaderEffectPolicy {
	friend class IntelN100Gen12VertexArithmetic;
	friend class IntelN100Gen12FullscreenVertex;
public:
	static const size_t kBindingTableEntryCount = 256;
	static const size_t kTypedSurfaceTableEntryCount = 240;
	static const size_t kMaxProgramBytes = 8192;
	static const size_t kMaxInstructionCount = 256;
	static const unsigned kMaxSupportedRenderTargetIndex = 7;
	static const unsigned kMaxSamplerMessageLengthGrfs = 11;

	enum Stage {
		kVertexStage = 0,
		kFragmentStage = 1
	};

	enum Result {
		Success,
		InvalidArgument,
		InvalidProgramSize,
		ProgramTooLarge,
		TooManyInstructions,
		TruncatedInstruction,
		UnsupportedEncoding,
		ControlFlow,
		UnsupportedOpcode,
		UnsupportedMessage,
		DynamicDescriptor,
		BindlessResource,
		UnsupportedAddressing,
		ExternalSideEffect
	};

	struct Analysis {
		Stage stage;
		uint16_t samplerIndexMask;
		size_t instructionCount;
		size_t samplerSendCount;
		size_t urbWriteCount;
		size_t urbEotWriteCount;
		size_t urbWriteEndBytes;
		bool urbDynamicSlotOffset;
		size_t uniquePairCount;
		size_t bindingTableCount;
		uint16_t samplerIndexMaskByBindingTable[kBindingTableEntryCount];
		size_t renderTargetWriteCount;
		uint32_t renderTargetBindingMask;
		bool usesSamplerLoadLz;
		bool usesFilteredSampleLz;
		size_t vertexRawReadSendCount;
		uint16_t vertexRawReadBtiMask;
	};

	struct FailureTrace {
		Result result;
		size_t instructionOffset;
		unsigned opcode;
		uint8_t instruction[16];
		bool valid;
	};

	struct Policy {
		uint16_t allowedSamplerIndexMaskByBindingTable[kBindingTableEntryCount];
		bool allowRenderTargetWrite;
		uint8_t authorizedRenderTargetBindingTableIndex;
		bool allowSamplerLoadLz;
	};

	static bool SameVertexRawReadBindings(const Analysis& left, const Analysis& right)
	{
		return left.vertexRawReadSendCount == right.vertexRawReadSendCount
			&& left.vertexRawReadBtiMask == right.vertexRawReadBtiMask;
	}

	static Result Analyze(const void* program, size_t byteCount,
		Analysis& analysis)
	{
		return Analyze(program, byteCount, kFragmentStage, analysis);
	}

	static Result AnalyzeVertex(const void* program, size_t byteCount,
		Analysis& analysis)
	{
		return Analyze(program, byteCount, kVertexStage, analysis);
	}

	static Result Analyze(const void* program, size_t byteCount, Stage stage,
		Analysis& analysis, FailureTrace* failureTrace = NULL)
	{
		return Scan(program, byteCount, stage, analysis, failureTrace, false);
	}

	// Inspect transfer effects without granting access to samplers or views.
	static Result InspectTransferFragment(const void* program, size_t byteCount,
		Analysis& analysis, FailureTrace* failureTrace = NULL)
	{
		return Scan(program, byteCount, kFragmentStage, analysis, failureTrace,
			true);
	}

	// Inspect a terminal SIMD8 SENDC predicated on f1.0. The caller
	// proves the dispatch mask, discard path, four source definitions
	// and bound color target. Ordinary SEND validation stays unpredicated.
	struct MaskedColorWrite {
		unsigned binding, source;
	};

	static Result DecodeMaskedColorWrite(const uint8_t* ins, size_t bytes, MaskedColorWrite& out)
	{
		out = {};
		if (!ins || bytes != 16)
			return InvalidArgument;
		// Normal (non-inverted) f1.0 predicate, group zero and distance one.
		if (GetBits(ins, 31, 0) != 0x01830132 || GetBits(ins, 34, 32) != 4
			|| GetBits(ins, 95, 92) != 5)
			return UnsupportedEncoding;
		if (GetBits(ins, 63, 48) || !GetBits(ins, 66, 66) || GetBits(ins, 80, 80)
			|| GetBits(ins, 98, 98) || GetBits(ins, 112, 104))
			return UnsupportedAddressing;
		const uint32_t descriptor = DecodeDescriptor(ins);
		if (((descriptor >> 25) & 15) != 4 || !IsValidEotPayload(ins, descriptor))
			return UnsupportedAddressing;
		Analysis effects = {};
		effects.stage = kFragmentStage;
		const Result status = AnalyzeRenderTargetWrite(ins, descriptor,
			DecodeExtendedDescriptor(ins), true, true, effects);
		if (status != Success)
			return status;
		out = {descriptor & 255, ins[9]};
		return Success;
	}

	// Inspect one direct SIMD8 F32 SAMPLE_LZ with split U,V payload.
	// The caller must prove register definitions, response waits, a
	// single-level 2D view, sampler state and all surrounding instructions.
	// This record cannot be passed to IsAllowed or to transfer validation.
	struct PixelSample {
		unsigned binding, sampler, u, v, response, token, distance;
	};

	static Result DecodePixelSample(const uint8_t* ins, size_t bytes, PixelSample& sample)
	{
		return DecodeSplitSample(ins, bytes, PixelCoordinates, sample);
	}

	// Inspect an ordinary SIMD8 SAMPLE with implicit derivatives. The
	// caller proves the interpolated U,V definitions, normalized sampler,
	// bound view and completion of the four-register response.
	static Result DecodeInterpolatedSample(const uint8_t* ins, size_t bytes,
		PixelSample& sample)
	{
		return DecodeSplitSample(ins, bytes, Ordinary, sample);
	}

	// Inspect only the SIMD8 discard path. The caller proves dispatch
	// payload layout, coordinate and color definitions, binding state,
	// and every intervening instruction (including preservation of f1.0).
	// No general branch or flag-write permission is granted by this record.
	struct AlphaDiscard {
		PixelSample sample;
		MaskedColorWrite color;
		uint32_t reference;
	};

	static Result InspectAlphaDiscard(const uint8_t* program, size_t bytes,
		size_t sampleIndex, size_t joinIndex, AlphaDiscard& out)
	{
		out = {};
		const size_t count = bytes / 16;
		if (!program || bytes % 16 || !sampleIndex || joinIndex >= count
			|| count - joinIndex < 2 || sampleIndex >= joinIndex
			|| joinIndex - sampleIndex < 5 || bytes > INT32_MAX)
			return InvalidArgument;
		auto form = [&](size_t index, uint32_t op, uint32_t dst,
			uint32_t a, uint32_t b) {
			const uint8_t* ins = program + 16 * index;
			return GetBits(ins, 31, 0) == op && GetBits(ins, 63, 32) == dst
				&& GetBits(ins, 95, 64) == a && GetBits(ins, 127, 96) == b;
		};
		// MOV(1) f1.0:uw, r1.14:uw with write-enable-all.
		if (!form(0, 0x80000061, 0x31010110, 0x000001e4, 0))
			return UnsupportedEncoding;
		AlphaDiscard effect = {};
		Result status = DecodeInterpolatedSample(program + 16 * sampleIndex,
			16, effect.sample);
		if (status != Success)
			return status;
		// Wait for the RGBA response in r0..3, compare alpha into r5,
		// then keep only previously enabled lanes with a false comparison.
		effect.reference = GetBits(program + 16 * (sampleIndex + 1), 127, 96);
		if (effect.sample.response != 0
			|| !form(sampleIndex + 1, 0x32070 | (effect.sample.token << 8),
				0x05058aa0, 0x5a460305, effect.reference)
			|| !form(sampleIndex + 2, 0x01830170, 0x18660, 0x16460505, 0))
			return UnsupportedEncoding;
		// Both JIP and UIP are relative to the HALT itself. Require a
		// common forward join at SYNC.ALLWR on both paths.
		const uint32_t delta = uint32_t((joinIndex - sampleIndex - 3) * 16);
		if (!form(sampleIndex + 3, 0x1683002a, 0xc000, delta, delta)
			|| !form(joinIndex - 1, 0x3002a, 0xc000, 16, 16)
			|| !form(joinIndex, 0x30001, 0x10000, 0x30000000, 0))
			return ControlFlow;
		status = DecodeMaskedColorWrite(program + bytes - 16, 16, effect.color);
		if (status != Success)
			return status;
		out = effect;
		return Success;
	}

private:
	enum SamplerPath { Ordinary, Transfer, PixelCoordinates };

	static Result DecodeSplitSample(const uint8_t* ins, size_t bytes, SamplerPath path,
		PixelSample& sample)
	{
		sample = {};
		if (ins == NULL || bytes != 16)
			return InvalidArgument;
		const bool zeroLod = path == PixelCoordinates;
		// Explicit zero uses a token with distance. Implicit sampling
		// here uses a plain SBID allocation and no distance.
		if (ins[0] != 49 || (zeroLod ? ins[1] < 0x90 : (ins[1] & 0xf0) != 0x40)
			|| ins[2] != 3 || ins[3] != 0
			|| GetBits(ins, 95, 92) != 2)
			return UnsupportedEncoding;
		if (GetBits(ins, 49, 48))
			return DynamicDescriptor;
		Result status = ValidateSendControl(ins);
		if (status != Success)
			return status;
		const uint32_t descriptor = DecodeDescriptor(ins);
		const uint32_t extended = DecodeExtendedDescriptor(ins);
		// One U register, no header, four 32-bit result channels, one
		// V register in the split payload. BTI and sampler remain variable.
		const uint32_t required = zeroLod ? 0x02438000u : 0x02420000u;
		if (GetBits(ins, 34, 34) || (descriptor & ~UINT32_C(0xfff)) != required
			|| extended != (UINT32_C(1) << 6))
			return UnsupportedMessage;
		Analysis effects = {};
		effects.stage = kFragmentStage;
		status = AnalyzeSamplerSend(ins, descriptor, extended, effects, path);
		if (status != Success)
			return status;
		sample = {descriptor & 255, (descriptor >> 8) & 15, GetBits(ins, 79, 72),
			GetBits(ins, 111, 104), GetBits(ins, 63, 56), unsigned(ins[1] & 15),
			zeroLod ? unsigned((ins[1] >> 4) & 7) : 0u};
		return Success;
	}

	static Result Scan(const void* program, size_t byteCount, Stage stage,
		Analysis& analysis, FailureTrace* failureTrace, bool inspectTransfer)
	{
		analysis = Analysis();
		if (failureTrace != NULL)
			*failureTrace = {};
		if (program == NULL || (stage != kVertexStage
				&& stage != kFragmentStage))
			return InvalidArgument;
		if (byteCount > kMaxProgramBytes)
			return ProgramTooLarge;
		if (byteCount == 0 || (byteCount & 7) != 0)
			return InvalidProgramSize;

		const uint8_t* bytes = static_cast<const uint8_t*>(program);
		VertexHandles vertexHandles = {};
		vertexHandles.live[1] = stage == kVertexStage;
		VertexMathState vertexMath = {};
		unsigned liveAccumulators = 0;
		VertexRawReadState vertexRawReads = {};
		IntelN100Gen12FragmentLightingPolicy::MathState fragmentMath = {};
		bool compareFlagWritten[4] = {};
		Analysis candidate = {};
		candidate.stage = stage;
		size_t offset = 0;
		while (offset < byteCount) {
			if (candidate.instructionCount >= kMaxInstructionCount)
				return TooManyInstructions;
			const size_t remaining = byteCount - offset;
			if (remaining < 8)
				return TruncatedInstruction;
			if (GetBits(bytes + offset, 29, 29) != 0)
				return UnsupportedEncoding;
			if (remaining < 16)
				return TruncatedInstruction;

			const bool finalInstruction = remaining == 16;
			const uint8_t* instruction = bytes + offset;
			const uint8_t* previous = offset == 0 ? NULL : instruction - 16;
			const Result result = AnalyzeInstruction(instruction, previous, stage,
				finalInstruction, candidate, vertexHandles, compareFlagWritten,
				vertexMath, vertexRawReads, fragmentMath, liveAccumulators,
				inspectTransfer);
			if (result != Success) {
				if (failureTrace != NULL) {
					failureTrace->result = result;
					failureTrace->instructionOffset = offset;
					failureTrace->opcode = GetBits(instruction, 6, 0);
					for (size_t i = 0; i < sizeof(failureTrace->instruction); ++i)
						failureTrace->instruction[i] = instruction[i];
					failureTrace->valid = true;
				}
				return result;
			}
			// SEL compares its inputs without writing the predicate flag.
			// Keep an earlier definition, but never infer one from SEL.
			if ((GetBits(instruction, 6, 0) == 112
				|| (stage == kVertexStage && GetBits(instruction, 6, 0) == 101)
				|| (stage == kFragmentStage
					&& IntelN100Gen12FragmentLightingPolicy::SignFlag(instruction)))
				&& IsGfx12CompareModifier(GetBits(instruction, 95, 92))) {
				const unsigned flag = GetBits(instruction, 23, 22);
				compareFlagWritten[flag] = true;
			}
			// An accumulator SEL has no GRF destination.
			if (stage == kVertexStage && !(GetBits(instruction, 6, 0) == 98
					&& IsDirectAccumulator(GetBits(instruction, 63, 50))))
				TrackVertexHandleWrite(instruction, vertexHandles);
			candidate.instructionCount++;
			offset += 16;
		}
		if (stage == kVertexStage && (candidate.urbWriteCount == 0
				|| candidate.urbEotWriteCount != 1))
			return ExternalSideEffect;
		if (stage == kVertexStage && vertexMath.count != 0
			&& (vertexMath.count != 2 || vertexMath.tokens[0].destinationPending
				|| vertexMath.tokens[1].destinationPending))
			return UnsupportedOpcode;
		if (stage == kVertexStage && vertexMath.tokens[3].destinationPending)
			return UnsupportedOpcode;
		if (fragmentMath.liveCount != 0)
			return UnsupportedOpcode;
		if (stage == kFragmentStage && (candidate.urbWriteCount != 0
				|| candidate.urbEotWriteCount != 0))
			return ExternalSideEffect;
		FinalizeSamplerCounts(candidate);

		analysis = candidate;
		return Success;
	}

public:
	// Find the executed transfer-fragment prefix ending at its terminal RT
	// SEND. This is inspection only: callers must still apply their separate
	// transfer-resource and ordinary policy checks before use.
	static Result FindTransferFragmentSpan(const void* program,
		size_t availableBytes, Analysis& analysis, size_t& exactByteCount,
		FailureTrace* failureTrace = NULL)
	{
		return FindSpan(program, availableBytes, kFragmentStage, analysis,
			exactByteCount, failureTrace, true);
	}

	// Locate a candidate native-width boundary in an owner-bounded
	// snapshot. This checks the first EOT opcode and message target only.
	// No instruction or descriptor is authorized by this operation.
	static Result LocateProgramEnd(const void* program, size_t availableBytes,
		Stage stage, size_t& endBytes)
	{
		endBytes = 0;
		if (program == NULL || (stage != kVertexStage
				&& stage != kFragmentStage))
			return InvalidArgument;
		if (availableBytes > kMaxProgramBytes)
			return ProgramTooLarge;
		if (availableBytes == 0 || (availableBytes & 15) != 0)
			return InvalidProgramSize;

		const uint8_t* bytes = static_cast<const uint8_t*>(program);
		for (size_t byteCount = 16; byteCount <= availableBytes;
			byteCount += 16) {
			const uint8_t* terminal = bytes + byteCount - 16;
			const unsigned opcode = GetBits(terminal, 6, 0);
			const unsigned sfid = GetBits(terminal, 95, 92);
			const bool eot = GetBits(terminal, 34, 34) != 0;
			const bool terminalSend = stage == kVertexStage
				? opcode == 49 && sfid == 6
				: opcode == 50 && sfid == 5;
			if ((opcode != 49 && opcode != 50) || !eot)
				continue;
			if (!terminalSend)
				return ExternalSideEffect;

			endBytes = byteCount;
			return Success;
		}
		return ExternalSideEffect;
	}

	// Validate the executable prefix ending at the first EOT SEND.
	// The command's KSP and
	// owner-validated instruction-heap range bound the bytes supplied here; a
	// client-provided shader length is not used. GFX12 EOT ends the thread, so
	// bytes after that instruction are not part of the executed program.
	static Result FindProgramSpan(const void* program, size_t availableBytes,
		Stage stage, Analysis& analysis, size_t& exactByteCount,
		FailureTrace* failureTrace = NULL)
	{
		return FindSpan(program, availableBytes, stage, analysis,
			exactByteCount, failureTrace, false);
	}

	// This bounds the immediate URB SEND footprint within the programmed
	// vertex entry. Per-lane offset payloads require separate proof.
	static bool FitsVertexUrbEntry(const Analysis& analysis, size_t entryBytes)
	{
		return entryBytes == 0 || (analysis.stage == kVertexStage
			&& analysis.urbWriteCount != 0 && !analysis.urbDynamicSlotOffset
			&& analysis.urbWriteEndBytes <= entryBytes);
	}

	static bool IsAllowed(const Analysis& analysis, const Policy& policy,
		bool dualColorTargets = false)
	{
		if ((analysis.stage != kVertexStage
				&& analysis.stage != kFragmentStage)
			|| analysis.instructionCount == 0
			|| analysis.instructionCount > kMaxInstructionCount
			|| analysis.samplerSendCount > analysis.instructionCount
			|| analysis.renderTargetWriteCount > analysis.instructionCount
			|| analysis.urbWriteCount > analysis.instructionCount
			|| analysis.urbEotWriteCount > analysis.urbWriteCount
			|| (analysis.stage == kVertexStage
				&& (analysis.urbWriteCount == 0
					|| analysis.urbEotWriteCount != 1
					|| analysis.renderTargetWriteCount != 0
					|| analysis.renderTargetBindingMask != 0))
			|| (analysis.stage == kFragmentStage
				&& (analysis.urbWriteCount != 0
					|| analysis.urbEotWriteCount != 0)))
			return false;

		uint16_t samplerMask = 0;
		size_t pairCount = 0;
		size_t bindingCount = 0;
		if (analysis.usesFilteredSampleLz)
			return false;
		if (analysis.usesSamplerLoadLz && (!policy.allowSamplerLoadLz
				|| analysis.stage != kFragmentStage || analysis.samplerSendCount != 1))
			return false;
		if ((analysis.vertexRawReadSendCount == 0
				&& analysis.vertexRawReadBtiMask != 0)
			|| (analysis.vertexRawReadSendCount != 0
				&& (analysis.stage != kVertexStage
					|| analysis.vertexRawReadSendCount != 3
					|| analysis.vertexRawReadBtiMask != (UINT16_C(1) << 3))))
			return false;
		for (size_t bti = 0; bti < kBindingTableEntryCount; bti++) {
			const uint16_t reached =
				analysis.samplerIndexMaskByBindingTable[bti];
			if (reached == 0)
				continue;
			bindingCount++;
			samplerMask |= reached;
			pairCount += BitCount(reached);
			if ((reached & ~policy.allowedSamplerIndexMaskByBindingTable[bti])
				!= 0)
				return false;
		}
		if (samplerMask != analysis.samplerIndexMask
			|| pairCount != analysis.uniquePairCount
			|| bindingCount != analysis.bindingTableCount
			|| (pairCount == 0 && analysis.samplerSendCount != 0)
			|| (pairCount != 0 && analysis.samplerSendCount < pairCount))
			return false;

		if (dualColorTargets)
			return policy.allowRenderTargetWrite
				&& policy.authorizedRenderTargetBindingTableIndex == 0
				&& analysis.stage == kFragmentStage
				&& analysis.renderTargetBindingMask == 3
				&& analysis.renderTargetWriteCount == 2 && pairCount == 0;
		if (analysis.renderTargetBindingMask == 0) {
			return analysis.renderTargetWriteCount == 0;
		}
		if (analysis.renderTargetWriteCount == 0
			|| !policy.allowRenderTargetWrite
			|| policy.authorizedRenderTargetBindingTableIndex
			> kMaxSupportedRenderTargetIndex
			|| analysis.renderTargetBindingMask
			!= (UINT32_C(1)
				<< policy.authorizedRenderTargetBindingTableIndex))
			return false;
		return true;
	}

private:
	static Result FindSpan(const void* program, size_t availableBytes,
		Stage stage, Analysis& analysis, size_t& exactByteCount,
		FailureTrace* failureTrace, bool inspectTransfer)
	{
		analysis = Analysis();
		exactByteCount = 0;
		if (failureTrace != NULL)
			*failureTrace = {};
		size_t byteCount;
		const Result boundary = LocateProgramEnd(program, availableBytes, stage, byteCount);
		if (boundary != Success)
			return boundary;
		const Result result = inspectTransfer
			? Scan(program, byteCount, stage, analysis, failureTrace, true)
			: Analyze(program, byteCount, stage, analysis, failureTrace);
		if (result == Success)
			exactByteCount = byteCount;
		return result;
	}

	static uint32_t GetBits(const uint8_t* bytes, unsigned high, unsigned low)
	{
		uint32_t value = 0;
		for (unsigned bit = low; bit <= high; bit++) {
			if ((bytes[bit / 8] & uint8_t(1U << (bit & 7))) != 0)
				value |= UINT32_C(1) << (bit - low);
		}
		return value;
	}

	static size_t BitCount(uint16_t value)
	{
		size_t count = 0;
		while (value != 0) {
			count += value & 1U;
			value = uint16_t(value >> 1);
		}
		return count;
	}

	static void FinalizeSamplerCounts(Analysis& analysis)
	{
		for (size_t bti = 0; bti < kBindingTableEntryCount; bti++) {
			const uint16_t reached =
				analysis.samplerIndexMaskByBindingTable[bti];
			if (reached == 0)
				continue;
			analysis.bindingTableCount++;
			analysis.uniquePairCount += BitCount(reached);
		}
	}

	static uint32_t DecodeDescriptor(const uint8_t* instruction)
	{
		return (GetBits(instruction, 123, 122) << 30)
			| (GetBits(instruction, 71, 67) << 25)
			| (GetBits(instruction, 55, 51) << 20)
			| (GetBits(instruction, 121, 113) << 11)
			| GetBits(instruction, 91, 81);
	}

	static uint32_t DecodeExtendedDescriptor(const uint8_t* instruction)
	{
		return (GetBits(instruction, 127, 124) << 28)
			| (GetBits(instruction, 97, 96) << 26)
			| (GetBits(instruction, 65, 64) << 24)
			| (GetBits(instruction, 47, 35) << 11)
			| (GetBits(instruction, 103, 99) << 6);
	}

	static bool IsUnaryAlu(unsigned opcode)
	{
		switch (opcode) {
			case 67:  // FRC
			case 68:  // RNDU
			case 69:  // RNDD
			case 70:  // RNDE
			case 71:  // RNDZ
			case 74:  // LZD
			case 75:  // FBH
			case 76:  // FBL
			case 77:  // CBIT
			case 97:  // MOV
			case 100: // NOT
			case 119: // BFREV
				return true;
			default:
				return false;
		}
	}

	static bool IsBinaryAlu(unsigned opcode)
	{
		switch (opcode) {
			case 64:  // ADD
			case 65:  // MUL
			case 66:  // AVG
			case 72:  // MAC
			case 98:  // SEL
			case 101: // AND
			case 102: // OR
			case 103: // XOR
			case 104: // SHR
			case 105: // SHL
			case 108: // ASR
			case 110: // ROR
			case 111: // ROL
			case 112: // CMP
			case 121: // BFI1
				return true;
			default:
				return false;
		}
	}

	static bool IsTernaryAlu(unsigned opcode)
	{
		switch (opcode) {
			case 88:  // DP4A
			case 91:  // MAD
			case 93:  // MADM
			case 114: // CSEL
			case 120: // BFE
			case 122: // BFI2
				return true;
			default:
				return false;
		}
	}

	static bool IsGfx12CompareModifier(unsigned modifier)
	{
		// Mesa 26.3 Gen12 encodes ZE/NZ/GT/GE/LT/LE/OV/UN as 1..6, 8, 9;
		// 7 is reserved. These modifiers only set shader-local condition flags.
		return (modifier >= 1 && modifier <= 6) || modifier == 8 || modifier == 9;
	}

	static Result ValidatePureAluControl(const uint8_t* instruction,
		unsigned opcode, Stage stage, bool allowPredicatedSelect)
	{
		// CMP may select its shader-local flag destination; predication and
		// control flow remain rejected except for a select proven from that flag.
		if (GetBits(instruction, 21, 19) != 0
			|| (opcode != 112 && !allowPredicatedSelect
				&& GetBits(instruction, 23, 22) != 0)
			|| (!allowPredicatedSelect
				&& (GetBits(instruction, 27, 24) != 0
					|| GetBits(instruction, 28, 28) != 0)))
			return ControlFlow;
		if (GetBits(instruction, 30, 30) != 0
			|| GetBits(instruction, 32, 32) != 0
			|| GetBits(instruction, 33, 33) != 0
			|| GetBits(instruction, 34, 34) != 0)
			return ExternalSideEffect;
		const unsigned condition = GetBits(instruction, 95, 92);
		if (condition != 0
			&& ((opcode != 112 && opcode != 98
				&& !(stage == kVertexStage && opcode == 101 && condition == 2))
				|| !IsGfx12CompareModifier(condition)))
			return ExternalSideEffect;
		return Success;
	}

	struct VertexHandles {
		bool live[128];
		bool samplerWrite[128];
	};

	struct VertexMathToken {
		bool active;
		bool sourcePending;
		bool destinationPending;
		uint8_t sourceRegister;
		uint8_t destinationRegister;
	};

	struct VertexMathState {
		unsigned count;
		VertexMathToken tokens[16];
		bool rm006RsqSeen;
	};

	struct VertexRawReadToken {
		bool active;
		bool sourcePending;
		bool destinationPending;
		uint8_t sourceRegister;
		uint8_t destinationRegister;
		uint8_t responseGrfs;
	};

	struct VertexRawReadState {
		unsigned count;
		VertexRawReadToken tokens[16];
		bool floatBroadcastAlu;
	};

	static bool IsDirectAccumulator(uint32_t operand)
	{
		const uint32_t number = operand >> 6;
		return (operand & 63) == 0 && (number == 0x20 || number == 0x21);
	}

	static bool IsDwordType(unsigned type)
	{
		return type == 2 || type == 6 || type == 10;
	}

	struct FloatBroadcast {
		unsigned source;
		unsigned channel;
		bool negate;
	};

	// SIMD8 F32 op with a direct aligned scalar, an immediate and a
	// full GRF destination. Callers check opcode, mask and provenance.
	static bool DecodeFloatBroadcast(const uint8_t* ins, FloatBroadcast& operand)
	{
		const unsigned modifier = GetBits(ins, 45, 44);
		const unsigned offset = GetBits(ins, 71, 67);
		if (GetBits(ins, 18, 16) != 3 || GetBits(ins, 15, 8) != 0
			|| GetBits(ins, 35, 35) || GetBits(ins, 39, 36) != 10
			|| GetBits(ins, 43, 40) != 10 || (modifier != 0 && modifier != 2)
			|| GetBits(ins, 47, 46) != 2 || GetBits(ins, 55, 48) != 5
			|| ins[7] >= 128 || GetBits(ins, 66, 64) != 4 || (offset & 3)
			|| ins[9] >= 128 || ins[10] || GetBits(ins, 91, 88) != 10)
			return false;
		operand = {ins[9], offset / 4, modifier == 2};
		return true;
	}

	// SIMD8 F32 MAD with two aligned scalar broadcasts and one
	// contiguous vector. The caller validates the destination file.
	static bool VertexBroadcastMadSources(const uint8_t* p)
	{
		return GetBits(p, 31, 0) == 0x0003005b && GetBits(p, 47, 32) == 0x02a0
			&& (GetBits(p, 95, 64) & 0xffff001f) == 0x02020004
			&& (GetBits(p, 127, 96) & 0x00ff001f) == 0x00050004
			&& p[9] < 128 && p[13] < 128 && p[15] < 128;
	}

	static Result ValidateRm006RawAddressAdd(const uint8_t* instruction)
	{
		// V81T's captured RM006 vertex shader derives the second and third
		// vec4 addresses from the SIMD8 byte-stride vector in r19. Admit only
		// the two observed direct-GRF dword forms: r25 = r19 + 16 and
		// r31 = r19 + 32. Dynamic arithmetic, alternate regions, and other
		// immediates remain unsupported. The resulting addresses still require
		// the owner RAW resolver's descriptor, lease, and allocation checks.
		const unsigned destination = GetBits(instruction, 63, 56);
		const unsigned source = GetBits(instruction, 79, 72);
		const uint32_t immediate = GetBits(instruction, 127, 96);
		const bool secondVector = destination == 25 && immediate == 16;
		const bool thirdVector = destination == 31 && immediate == 32;
		if (GetBits(instruction, 18, 16) != 3
			|| GetBits(instruction, 21, 19) != 0
			|| GetBits(instruction, 23, 22) != 0
			|| GetBits(instruction, 27, 24) != 0
			|| GetBits(instruction, 28, 28) != 0
			|| GetBits(instruction, 30, 30) != 0
			|| GetBits(instruction, 31, 31) != 0
			|| GetBits(instruction, 32, 32) != 0
			|| GetBits(instruction, 34, 34) != 0
			|| GetBits(instruction, 35, 35) != 0
			|| GetBits(instruction, 39, 36) != 6
			|| GetBits(instruction, 43, 40) != 6
			|| GetBits(instruction, 45, 44) != 0
			|| GetBits(instruction, 46, 46) != 0
			|| GetBits(instruction, 47, 47) != 1
			|| GetBits(instruction, 49, 48) != 1
			|| GetBits(instruction, 50, 50) != 1
			|| GetBits(instruction, 55, 51) != 0
			|| destination >= 128
			|| GetBits(instruction, 65, 64) != 1
			|| GetBits(instruction, 66, 66) != 1
			|| GetBits(instruction, 71, 67) != 0
			|| source != 19 || GetBits(instruction, 80, 80) != 0
			|| GetBits(instruction, 83, 81) != 3
			|| GetBits(instruction, 87, 84) != 4
			|| GetBits(instruction, 91, 88) != 6
			|| GetBits(instruction, 95, 92) != 0
			|| GetBits(instruction, 15, 8) != (secondVector ? 0x30 : 0)
			|| (!secondVector && !thirdVector))
			return UnsupportedAddressing;
		return Success;
	}

	static bool IsRm006RawTransformMad(const uint8_t* instruction)
	{
		// This is the captured SIMD8 F32 MAD form. Operand register numbers are
		// variable, but all type, region, access, execution, and control fields
		// must match V81T's direct-GRF form. SWSB token matching and response
		// span validation are performed separately by the RAW scoreboard.
		static const uint8_t kEncoding[16] = {
			0x5b, 0x20, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x18,
			0x05, 0x17, 0x0a, 0x0a, 0x05, 0x06, 0x05, 0x16};
		for (size_t i = 0; i < sizeof(kEncoding); i++) {
			if (i == 1 || i == 7 || i == 9 || i == 15)
				continue;
			if (instruction[i] != kEncoding[i])
				return false;
		}
		const unsigned token = GetBits(instruction, 11, 8);
		return (instruction[1] & 0xf0) == 0x20 && token < 3
			&& GetBits(instruction, 63, 56) < 128
			&& GetBits(instruction, 79, 72) < 128
			&& GetBits(instruction, 127, 120) < 128;
	}

	static bool IsCapturedRm006PostTransformMad(const uint8_t* instruction)
	{
		// V81T's third transform MAD is a distinct compiler form from the two
		// RAW-response MADs above. Accept only its exact 16-byte captured
		// instruction. The decode is `mad (8) r46:f, r44:f, r8:f, r21:f`;
		// byte 1 carries the low scoreboard annotation `@3`, not a RAW token
		// wait. Its operands do not overlap the still-pending BTI3 response
		// span r32..r35, which is checked by ValidateVertexRawReadWait.
		static const uint8_t kEncoding[16] = {
			0x5b, 0x03, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x2e,
			0x05, 0x2c, 0x0a, 0x0a, 0x05, 0x08, 0x05, 0x15};
		for (size_t i = 0; i < sizeof(kEncoding); i++) {
			if (instruction[i] != kEncoding[i])
				return false;
		}
		return true;
	}

	static bool IsCapturedRm006RawAccumulatorMad(const uint8_t* instruction)
	{
		// V81T's byte-272 form waits for BTI3 token 2 and reads r34/r35 from
		// that four-GRF response while accumulating into acc1. This form has a
		// different accumulator destination encoding from the GRF transform
		// MADs; accept only the exact captured SIMD8 F32 instruction.
		static const uint8_t kEncoding[16] = {
			0x5b, 0x22, 0x03, 0x00, 0xa8, 0x0a, 0x00, 0x21,
			0x05, 0x23, 0x0a, 0x0a, 0x05, 0x06, 0x05, 0x22};
		for (size_t i = 0; i < sizeof(kEncoding); i++) {
			if (instruction[i] != kEncoding[i])
				return false;
		}
		return true;
	}

	static bool IsCapturedRm006RawAccumulatorMul(const uint8_t* instruction)
	{
		// V81T byte 288 multiplies the completed BTI3 response value r34 by
		// the captured coefficient r9 into thread-local acc0. The matching
		// token-2 destination wait was consumed at byte 272. Keep this distinct
		// from general vertex accumulator writes: only this exact SIMD8 F32
		// direct-GRF form is accepted.
		static const uint8_t kEncoding[16] = {
			0x41, 0x00, 0x03, 0x00, 0xa0, 0x0a, 0x01, 0x20,
			0x05, 0x22, 0x46, 0x0a, 0x05, 0x09, 0x46, 0x00};
		for (size_t i = 0; i < sizeof(kEncoding); i++) {
			if (instruction[i] != kEncoding[i])
				return false;
		}
		return true;
	}

	static bool IsCapturedRm006TransformMad304(const uint8_t* instruction)
	{
		// V81T byte 304 combines the completed token-0 result in r24 with
		// direct coefficient/input GRFs r5 and r21, producing r36. The token-0
		// destination wait was consumed at byte 192. Preserve the narrow
		// SIMD8 F32, direct-GRF shape exactly as captured.
		static const uint8_t kEncoding[16] = {
			0x5b, 0x07, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x24,
			0x05, 0x18, 0x0a, 0x0a, 0x05, 0x05, 0x05, 0x15};
		for (size_t i = 0; i < sizeof(kEncoding); i++) {
			if (instruction[i] != kEncoding[i])
				return false;
		}
		return true;
	}

	static bool IsCapturedRm006TransformMad320(const uint8_t* instruction)
	{
		// V81T byte 320 combines the completed token-1 result in r45 with
		// direct coefficient/input GRFs r8 and r27, producing r47. Token 1's
		// completion wait was consumed at byte 224. This is an exact captured
		// SIMD8 F32 form, not a general MAD operand policy.
		static const uint8_t kEncoding[16] = {
			0x5b, 0x05, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x2f,
			0x05, 0x2d, 0x0a, 0x0a, 0x05, 0x08, 0x05, 0x1b};
		for (size_t i = 0; i < sizeof(kEncoding); i++) {
			if (instruction[i] != kEncoding[i])
				return false;
		}
		return true;
	}

	static bool IsCapturedRm006TransformMad336(const uint8_t* instruction)
	{
		// V81T byte 336 applies the second completed response's result in r30
		// with the captured direct-GRF operands r5/r27 and writes r37. Keep the
		// captured SIMD8 F32 bytes exact; no arbitrary region or GRF form is
		// admitted.
		static const uint8_t kEncoding[16] = {
			0x5b, 0x07, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x25,
			0x05, 0x1e, 0x0a, 0x0a, 0x05, 0x05, 0x05, 0x1b};
		for (size_t i = 0; i < sizeof(kEncoding); i++) {
			if (instruction[i] != kEncoding[i])
				return false;
		}
		return true;
	}

	static bool IsCapturedRm006TransformMad352(const uint8_t* instruction)
	{
		// V81T byte 352 combines the byte-256 result r46 with captured GRFs
		// r7/r20 and writes r48. The source values are direct, bounded GRFs;
		// accept only the exact SIMD8 F32 compiler encoding.
		static const uint8_t kEncoding[16] = {
			0x5b, 0x06, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x30,
			0x05, 0x2e, 0x0a, 0x0a, 0x05, 0x07, 0x05, 0x14};
		for (size_t i = 0; i < sizeof(kEncoding); i++) {
			if (instruction[i] != kEncoding[i])
				return false;
		}
		return true;
	}

	static bool IsCapturedRm006AccumulatorMac368(const uint8_t* instruction)
	{
		// V81T byte 368 accumulates the product of captured GRFs r8 and r33
		// into acc0. r33 belongs to the token-2 BTI3 response, whose destination
		// wait completed at byte 272. Permit only this exact SIMD8 F32 MAC.
		static const uint8_t kEncoding[16] = {
			0x48, 0x00, 0x03, 0x00, 0xa0, 0x0a, 0x01, 0x20,
			0x05, 0x08, 0x46, 0x0a, 0x05, 0x21, 0x46, 0x00};
		for (size_t i = 0; i < sizeof(kEncoding); i++) {
			if (instruction[i] != kEncoding[i])
				return false;
		}
		return true;
	}

	static bool IsCapturedRm006AccumulatorMad384(const uint8_t* instruction)
	{
		// V81T byte 384 accumulates into acc1 using its established acc1 value,
		// coefficient r5, and completed BTI3 response r33. Keep this accumulator
		// read/write chain limited to the exact captured SIMD8 F32 encoding.
		static const uint8_t kEncoding[16] = {
			0x5b, 0x01, 0x03, 0x00, 0xa8, 0x0a, 0x00, 0x21,
			0x01, 0x21, 0x0a, 0x0a, 0x05, 0x05, 0x05, 0x21};
		for (size_t i = 0; i < sizeof(kEncoding); i++) {
			if (instruction[i] != kEncoding[i])
				return false;
		}
		return true;
	}

	static bool IsCapturedRm006TransformMad400(const uint8_t* instruction)
	{
		// V81T byte 400 combines r36 with captured direct GRFs r4/r20. The
		// token-0 response containing r20 completed at byte 192. Limit this
		// SIMD8 F32 operation to its exact captured encoding.
		static const uint8_t kEncoding[16] = {
			0x5b, 0x06, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x77,
			0x05, 0x24, 0x0a, 0x0a, 0x05, 0x04, 0x05, 0x14};
		for (size_t i = 0; i < sizeof(kEncoding); i++) {
			if (instruction[i] != kEncoding[i])
				return false;
		}
		return true;
	}

	static bool IsCapturedRm006TransformMad416(const uint8_t* instruction)
	{
		// V81T byte 416 combines r47 with captured coefficient/input GRFs
		// r7/r26, producing r49. The token-1 response containing r26 completed
		// at byte 224. Accept only this exact direct-register SIMD8 F32 MAD.
		static const uint8_t kEncoding[16] = {
			0x5b, 0x06, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x31,
			0x05, 0x2f, 0x0a, 0x0a, 0x05, 0x07, 0x05, 0x1a};
		for (size_t i = 0; i < sizeof(kEncoding); i++) {
			if (instruction[i] != kEncoding[i])
				return false;
		}
		return true;
	}

	static bool IsCapturedRm006TransformMad432(const uint8_t* instruction)
	{
		// V81T byte 432 combines r37 with captured direct GRFs r4/r26 and
		// writes r120. r26 is from the token-1 response completed at byte 224.
		static const uint8_t kEncoding[16] = {
			0x5b, 0x06, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x78,
			0x05, 0x25, 0x0a, 0x0a, 0x05, 0x04, 0x05, 0x1a};
		for (size_t i = 0; i < sizeof(kEncoding); i++) {
			if (instruction[i] != kEncoding[i])
				return false;
		}
		return true;
	}

	static bool IsCapturedRm006AccumulatorSourceMad464(const uint8_t* instruction)
	{
		// V81T byte 464 reads acc1 established by the byte-272 response MAD,
		// combines it with r4 and completed token-2 response r32, and writes
		// r121. Permit only this exact SIMD8 F32 accumulator-source form.
		static const uint8_t kEncoding[16] = {
			0x5b, 0x00, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x79,
			0x01, 0x21, 0x0a, 0x0a, 0x05, 0x04, 0x05, 0x20};
		for (size_t i = 0; i < sizeof(kEncoding); i++) {
			if (instruction[i] != kEncoding[i])
				return false;
		}
		return true;
	}

	static bool IsCapturedRm006AccumulatorMul480(const uint8_t* instruction)
	{
		// V81T byte 480 multiplies captured GRF r50 by itself into the local
		// acc0 register. There are no pending RAW responses at this point; allow
		// only this exact SIMD8 F32 accumulator write.
		static const uint8_t kEncoding[16] = {
			0x41, 0x02, 0x03, 0x00, 0xa0, 0x0a, 0x01, 0x20,
			0x05, 0x32, 0x46, 0x0a, 0x05, 0x32, 0x46, 0x00};
		for (size_t i = 0; i < sizeof(kEncoding); i++) {
			if (instruction[i] != kEncoding[i])
				return false;
		}
		return true;
	}

	static bool IsCapturedRm006SubregisterBroadcastMad496(
		const uint8_t* instruction)
	{
		// V81T byte 496 decodes as `mad (8) r38:f, r3.4<0>:f, r121:f,
		// r3<0>:f`. In Mesa 26.3's Xe ternary layout, src0 subnr is bits 5:1
		// of THREE_SRC0_OPERAND and is measured in bytes: 16 bytes selects the
		// F32 at r3 byte 16. Its vstride and hstride are both zero, so the
		// implied width is one and it broadcasts that single dword. Src2 uses
		// the same scalar/broadcast region at r3 byte 0. Src1's decoded region
		// is <4,4,1>: SIMD8 lanes cover eight F32 values, one 32-byte GRF at
		// r121. The destination r38 is one SIMD8 F32 GRF. Keep all these fields
		// exact; do not admit general subregister or indirect forms.
		static const uint8_t kEncoding[16] = {
			0x5b, 0x02, 0x03, 0x00, 0xa0, 0x02, 0x04, 0x26,
			0x84, 0x03, 0x0a, 0x0a, 0x05, 0x79, 0x04, 0x03};
		for (size_t i = 0; i < sizeof(kEncoding); i++) {
			if (instruction[i] != kEncoding[i])
				return false;
		}
		return true;
	}

	static bool IsCapturedRm006SubregisterBroadcastMad512To544(
		const uint8_t* instruction)
	{
		// Mesa's Xe ternary decode gives the same scalar source0/source2 region
		// as byte 496. The three following captured instructions step through
		// r3 subregisters in four-byte increments: src0 byte offsets 20, 24, 28
		// and src2 offsets 4, 8, 12. Their SIMD8 source1 is r121, one full GRF;
		// destinations are r39, r40, and acc1 respectively. Each exact encoding
		// preserves those bounded footprints; no arbitrary subregister is used.
		static const uint8_t kEncodings[3][16] = {
			{0x5b, 0x00, 0x03, 0x00, 0xa0, 0x02, 0x04, 0x27,
				0xa4, 0x03, 0x0a, 0x0a, 0x05, 0x79, 0x24, 0x03},
			{0x5b, 0x00, 0x03, 0x00, 0xa0, 0x02, 0x04, 0x28,
				0xc4, 0x03, 0x0a, 0x0a, 0x05, 0x79, 0x44, 0x03},
			{0x5b, 0x00, 0x03, 0x00, 0xa0, 0x02, 0x00, 0x21,
				0xe4, 0x03, 0x0a, 0x0a, 0x05, 0x79, 0x64, 0x03}};
		for (size_t pattern = 0; pattern < 3; pattern++) {
			bool matches = true;
			for (size_t i = 0; i < 16; i++) {
				if (instruction[i] != kEncodings[pattern][i]) {
					matches = false;
					break;
				}
			}
			if (matches)
				return true;
		}
		return false;
	}

	static bool IsCapturedRm006AccumulatorMac560(const uint8_t* instruction)
	{
		// V81T byte 560 accumulates r49*r49 into the thread-local acc0. All
		// RAW responses are complete here. Restrict this vertex accumulator MAC
		// to the exact captured SIMD8 F32 encoding.
		static const uint8_t kEncoding[16] = {
			0x48, 0x07, 0x03, 0x00, 0xa0, 0x0a, 0x01, 0x20,
			0x05, 0x31, 0x46, 0x0a, 0x05, 0x31, 0x46, 0x00};
		for (size_t i = 0; i < sizeof(kEncoding); i++) {
			if (instruction[i] != kEncoding[i])
				return false;
		}
		return true;
	}

	static bool IsCapturedRm006TransformMad576(const uint8_t* instruction)
	{
		// V81T byte 576 decodes as `mad (8) r41:f, r38:f, r120:f,
		// r2.4<0>:f`. The src2 operand is direct GRF r2, byte subregister
	// offset 16, with zero stride so it broadcasts one F32 dword; the value
	// occupies r2[16..19]. SIMD8 src0/src1 and destination each span one GRF.
	// Only the exact captured SIMD8 F32 encoding is admitted.
		static const uint8_t kEncoding[16] = {
			0x5b, 0x05, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x29,
			0x05, 0x26, 0x0a, 0x0a, 0x05, 0x78, 0x84, 0x02};
		for (size_t i = 0; i < sizeof(kEncoding); i++) {
			if (instruction[i] != kEncoding[i])
				return false;
		}
		return true;
	}

	static bool IsCapturedRm006PostRsqMad672(const uint8_t* instruction)
	{
		// Exact V81T byte-672 form: SIMD8 F32 mad r14, r41, r119, r2<0>.
		// All operands are direct GRFs. src0/src1 and the destination span one
		// 32-byte GRF each; src2 is one scalar F32 broadcast from r2. The
		// captured SWSB value is regdist 5 only. Call this only after the common
		// math-token, RAW-response, and pure-ALU control checks have succeeded.
		static const uint8_t kEncoding[16] = {
			0x5b, 0x05, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x0e,
			0x05, 0x29, 0x0a, 0x0a, 0x05, 0x77, 0x04, 0x02};
		return memcmp(instruction, kEncoding, sizeof(kEncoding)) == 0;
	}

	static bool IsCapturedRm006PostRsqMad688(const uint8_t* instruction)
	{
		// Exact V81T byte-688 form: SIMD8 F32 mad r15, r42, r119,
		// r2.1<0>. As at byte672, this is direct-GRF arithmetic with two
		// full SIMD8 vector operands, one scalar F32 broadcast, and a one-GRF
		// destination. It carries only the captured regdist-5 annotation.
		static const uint8_t kEncoding[16] = {
			0x5b, 0x05, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x0f,
			0x05, 0x2a, 0x0a, 0x0a, 0x05, 0x77, 0x24, 0x02};
		return memcmp(instruction, kEncoding, sizeof(kEncoding)) == 0;
	}

	static bool IsCapturedRm006PostRsqMad704(const uint8_t* instruction)
	{
		// Exact V81T byte-704 form: SIMD8 F32 mad r16, r43, r119,
		// r2.2<0>. It has direct-GRF vector inputs spanning one 32-byte GRF
		// each, a one-dword scalar broadcast from r2, a one-GRF destination,
		// and only the captured regdist-4 scheduling annotation.
		static const uint8_t kEncoding[16] = {
			0x5b, 0x04, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x10,
			0x05, 0x2b, 0x0a, 0x0a, 0x05, 0x77, 0x44, 0x02};
		return memcmp(instruction, kEncoding, sizeof(kEncoding)) == 0;
	}

	static bool IsCapturedRm006PostRsqMad720(const uint8_t* instruction)
	{
		// Exact V81T byte-720 form: SIMD8 F32 mad r17, acc1, r119,
		// r2.3<0>. acc1 is a thread-local accumulator source; src1 spans one
		// 32-byte GRF, src2 broadcasts the F32 at r2 byte offset 12, and the
		// destination spans one GRF. The only SWSB annotation is regdist 4.
		static const uint8_t kEncoding[16] = {
			0x5b, 0x04, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x11,
			0x01, 0x21, 0x0a, 0x0a, 0x05, 0x77, 0x64, 0x02};
		return memcmp(instruction, kEncoding, sizeof(kEncoding)) == 0;
	}

	static bool IsCapturedRm006RsqWaitMul736(const uint8_t* instruction)
	{
		// Exact V81T byte-736 SIMD8 F32 MUL: r123 = r48 * r52, with
		// SBID 3 destination wait. r52 is the pending result of the exact RSQ
		// at byte 656; this consumer is the only admitted ordinary-ALU wait for
		// that result.
		static const uint8_t kEncoding[16] = {
			0x41, 0x23, 0x03, 0x00, 0xa0, 0x0a, 0x05, 0x7b,
			0x05, 0x30, 0x46, 0x0a, 0x05, 0x34, 0x46, 0x00};
		return memcmp(instruction, kEncoding, sizeof(kEncoding)) == 0;
	}

	static bool IsCapturedRm006R2BroadcastMad592To640(
		const uint8_t* instruction)
	{
		// The captured bytes592/624/640 use the same Mesa-decoded scalar
		// source2 shape as byte576: one F32 broadcast from direct GRF r2 at byte
		// offsets20/24/28. Source0 is r39/r40/acc1, source1 is r120, and the
		// destinations are r42/r43/acc1. Every read stays within one GRF; the
		// final byte-28 scalar ends exactly at r2's 32-byte boundary. Match only
		// these three complete SIMD8 F32 instructions.
		static const uint8_t kEncodings[3][16] = {
			{0x5b, 0x05, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x2a,
				0x05, 0x27, 0x0a, 0x0a, 0x05, 0x78, 0xa4, 0x02},
			{0x5b, 0x06, 0x03, 0x00, 0xa8, 0x0a, 0x04, 0x2b,
				0x05, 0x28, 0x0a, 0x0a, 0x05, 0x78, 0xc4, 0x02},
			{0x5b, 0x00, 0x03, 0x00, 0xa8, 0x0a, 0x00, 0x21,
				0x01, 0x21, 0x0a, 0x0a, 0x05, 0x78, 0xe4, 0x02}};
		for (size_t pattern = 0; pattern < 3; pattern++) {
			bool matches = true;
			for (size_t i = 0; i < 16; i++) {
				if (instruction[i] != kEncodings[pattern][i]) {
					matches = false;
					break;
				}
			}
			if (matches)
				return true;
		}
		return false;
	}

	static bool RawReadTokenCovers(const VertexRawReadToken& token,
		unsigned registerNumber)
	{
		return token.active && token.destinationPending
			&& registerNumber >= token.destinationRegister
			&& registerNumber - token.destinationRegister < token.responseGrfs;
	}

	static bool Rm006RawTransformMadReadsToken(const uint8_t* instruction,
		const VertexRawReadToken& token)
	{
		// In the captured transform MAD, src0 and src2 are the two vec4
		// components read from one transform response; src1 is the shared
		// coefficient in r6. Require both data operands to fit the same result.
		return RawReadTokenCovers(token, GetBits(instruction, 79, 72))
			&& RawReadTokenCovers(token, GetBits(instruction, 127, 120));
	}

	static bool RawReadInstructionConflictsWithPendingToken(
		const uint8_t* instruction, unsigned opcode,
		const VertexRawReadToken& token)
	{
		if (!token.active || !token.destinationPending)
			return false;
		if (GetBits(instruction, 50, 50) != 0
			&& RawReadTokenCovers(token, GetBits(instruction, 63, 56)))
			return true;
		if (GetBits(instruction, 66, 66) != 0
			&& GetBits(instruction, 46, 46) == 0
			&& RawReadTokenCovers(token, GetBits(instruction, 79, 72)))
			return true;
		if (((IsBinaryAlu(opcode) && GetBits(instruction, 47, 47) == 0)
				|| IsTernaryAlu(opcode))
			&& GetBits(instruction, 98, 98) != 0
			&& RawReadTokenCovers(token, GetBits(instruction, 111, 104)))
			return true;
		return IsTernaryAlu(opcode) && GetBits(instruction, 114, 114) != 0
			&& GetBits(instruction, 47, 47) == 0
			&& RawReadTokenCovers(token, GetBits(instruction, 127, 120));
	}

	static bool RawReadInstructionWritesPendingToken(
		const uint8_t* instruction, const VertexRawReadToken& token)
	{
		return token.active && token.destinationPending
			&& GetBits(instruction, 50, 50) != 0
			&& RawReadTokenCovers(token, GetBits(instruction, 63, 56));
	}

	static Result ValidateVertexRawReadAluAgainstAllPending(
		const uint8_t* instruction, unsigned opcode,
		const VertexRawReadState& state)
	{
		for (unsigned i = 0; i < 16; i++) {
			if (RawReadInstructionWritesPendingToken(instruction,
					state.tokens[i])
				|| RawReadInstructionConflictsWithPendingToken(instruction,
					opcode, state.tokens[i]))
				return UnsupportedOpcode;
		}
		return Success;
	}

	static Result AnalyzeCapturedRm006RsqWaitMul736(const uint8_t* instruction,
		Stage stage, VertexMathState& mathState,
		const VertexRawReadState& rawState)
	{
		if (stage != kVertexStage || !mathState.rm006RsqSeen
			|| !mathState.tokens[3].active
			|| !mathState.tokens[3].destinationPending
			|| rawState.tokens[3].active
			|| !IsCapturedRm006RsqWaitMul736(instruction))
			return UnsupportedOpcode;

		// The math destination wait consumes only the RSQ's r52 response.
		// All RAW response hazards are checked against the unchanged live RAW
		// state first; another token cannot be hidden by the SBID3 wait.
		if (ValidateVertexRawReadAluAgainstAllPending(instruction, 65,
				rawState) != Success)
			return UnsupportedOpcode;

		VertexMathState completed = mathState;
		completed.tokens[3].destinationPending = false;
		if (ValidateVertexMathRegisterHazards(instruction, 65, false, true,
				false, completed) != Success
			|| ValidatePureAluControl(instruction, 65, stage, false) != Success)
			return UnsupportedOpcode;

		// The exact 16-byte matcher above proves the remaining operand, type,
		// execution-size, region, and SWSB fields. Commit the wait only after all
		// cross-token and instruction checks have succeeded.
		mathState.tokens[3].destinationPending = false;
		return Success;
	}

	static Result ValidateVertexRawReadWait(const uint8_t* instruction,
		unsigned opcode, VertexRawReadState& state)
	{
		const unsigned scoreboard = GetBits(instruction, 15, 8);
		// Low scoreboard values carry scheduling annotations without an
		// explicit src/dst wait. They are acceptable only when this instruction
		// does not read or overwrite an outstanding RAW response span.
		if (scoreboard <= 7) {
			for (unsigned token = 0; token < 16; token++) {
				const bool writesPendingResponse = GetBits(instruction, 50, 50) != 0
					&& RawReadTokenCovers(state.tokens[token],
						GetBits(instruction, 63, 56));
				const bool readsSource0 = GetBits(instruction, 66, 66) != 0
					&& GetBits(instruction, 46, 46) == 0
					&& RawReadTokenCovers(state.tokens[token],
						GetBits(instruction, 79, 72));
				const bool readsSource1 = ((IsBinaryAlu(opcode)
						&& GetBits(instruction, 47, 47) == 0)
						|| IsTernaryAlu(opcode))
					&& GetBits(instruction, 98, 98) != 0
					&& RawReadTokenCovers(state.tokens[token],
						GetBits(instruction, 111, 104));
				const bool readsSource2 = IsTernaryAlu(opcode)
					&& GetBits(instruction, 114, 114) != 0
					&& GetBits(instruction, 47, 47) == 0
					&& RawReadTokenCovers(state.tokens[token],
						GetBits(instruction, 127, 120));
				if (writesPendingResponse || readsSource0 || readsSource1
					|| readsSource2)
					return UnsupportedOpcode;
			}
			return Success;
		}
		const unsigned mode = scoreboard & 0xf0;
		const unsigned tokenIndex = scoreboard & 0x0f;
		if (tokenIndex >= 16 || !state.tokens[tokenIndex].active)
			return UnsupportedOpcode;
		VertexRawReadToken& token = state.tokens[tokenIndex];
		if (mode == 0x30 && opcode == 64
			&& token.sourcePending
			&& GetBits(instruction, 79, 72) == token.sourceRegister
			&& ValidateRm006RawAddressAdd(instruction) == Success) {
			token.sourcePending = false;
			return Success;
		}
		const bool capturedRawResponseMad = IsRm006RawTransformMad(instruction)
			|| IsCapturedRm006RawAccumulatorMad(instruction);
		if (mode == 0x20 && opcode == 91 && token.destinationPending
			&& capturedRawResponseMad
			&& Rm006RawTransformMadReadsToken(instruction, token)) {
			// A destination wait completes one response, but this instruction
			// still executes while other sends may be outstanding. Reject any
			// read or write that aliases another pending response, and any write
			// that clobbers the response being consumed, before releasing token.
			for (unsigned i = 0; i < 16; i++) {
				if (RawReadInstructionWritesPendingToken(instruction,
					state.tokens[i]))
					return UnsupportedOpcode;
			}
			for (unsigned i = 0; i < 16; i++) {
				if (i != tokenIndex
					&& RawReadInstructionConflictsWithPendingToken(instruction,
						opcode, state.tokens[i]))
					return UnsupportedOpcode;
			}
			token.destinationPending = false;
			return Success;
		}
		return UnsupportedOpcode;
	}

	static Result ValidateAluOperands(const uint8_t* instruction, unsigned opcode,
		Stage stage, bool binary, bool ternary, bool allowPredicatedSelect)
	{
		// Gen12 ternary MAD has its own operand layout. The RM001 vertex form
		// reads a 16-bit immediate and two direct GRFs, then writes one GRF.
		// SIMD8 dword destination and source1 each touch one 32-byte GRF;
		// source2 broadcasts one dword. Subregisters are zero.
		if (stage == kVertexStage && opcode == 91) {
			if (GetBits(instruction, 18, 16) != 3
				|| GetBits(instruction, 38, 36) != 2
				|| GetBits(instruction, 42, 40) != 1
				|| GetBits(instruction, 90, 88) != 2
				|| GetBits(instruction, 82, 80) != 2
				|| GetBits(instruction, 39, 39) != 1
				|| GetBits(instruction, 50, 50) != 1
				|| GetBits(instruction, 63, 56) >= 128
				|| GetBits(instruction, 55, 51) != 0
				|| GetBits(instruction, 48, 48) != 0
				|| GetBits(instruction, 46, 46) != 1
				|| GetBits(instruction, 98, 98) != 1
				|| GetBits(instruction, 111, 104) >= 128
				|| GetBits(instruction, 103, 99) != 0
				|| GetBits(instruction, 97, 96) != 1
				|| GetBits(instruction, 91, 91) != 1
				|| GetBits(instruction, 83, 83) != 1
				|| GetBits(instruction, 47, 47) != 0
				|| GetBits(instruction, 114, 114) != 1
				|| GetBits(instruction, 127, 120) >= 128
				|| GetBits(instruction, 119, 115) != 0
				|| GetBits(instruction, 113, 112) != 0)
				return UnsupportedAddressing;
			return Success;
		}
		const bool src0Immediate = GetBits(instruction, 46, 46) != 0;
		const bool src1Immediate = GetBits(instruction, 47, 47) != 0;
		if (stage == kFragmentStage && opcode == 108 && src1Immediate
			&& GetBits(instruction, 39, 36) == 5 && GetBits(instruction, 18, 16) == 3) {
			// RM006 extracts a sign mask by shifting a broadcast signed word by 15.
			// Eight stride-two signed words, starting at byte zero, fit in one GRF.
			if (GetBits(instruction, 15, 8) != 0 || GetBits(instruction, 31, 31) != 0
				|| GetBits(instruction, 35, 35) != 0 || GetBits(instruction, 43, 40) != 5
				|| GetBits(instruction, 46, 44) != 0 || GetBits(instruction, 55, 48) != 6
				|| GetBits(instruction, 63, 56) >= 128 || GetBits(instruction, 66, 64) != 4
				|| (GetBits(instruction, 71, 67) & 1) != 0 || GetBits(instruction, 79, 72) >= 128
				|| GetBits(instruction, 87, 80) != 0 || GetBits(instruction, 91, 88) != 6
				|| GetBits(instruction, 127, 96) != 15)
				return UnsupportedAddressing;
			return Success;
		}
		bool allowNullCompareDestination = false;
		bool allowImmediateSelectAccumulator = false;
		if (stage == kVertexStage && opcode == 97 && !src0Immediate
			&& GetBits(instruction, 79, 66) == 0) {
			// RM002 clears four SIMD8 dword GRFs with a direct ARF_NULL move.
			// The source is the architectural null register, not a handle or
			// indirect address; only this exact zero-fill shape is accepted.
			if (GetBits(instruction, 18, 16) != 3
				|| GetBits(instruction, 35, 35) != 0
				|| GetBits(instruction, 39, 36) != 2
				|| GetBits(instruction, 43, 40) != 2
				|| GetBits(instruction, 46, 46) != 0
				|| GetBits(instruction, 47, 47) != 0
				|| GetBits(instruction, 49, 48) != 1
				|| GetBits(instruction, 50, 50) != 1
				|| GetBits(instruction, 55, 51) != 0
				|| GetBits(instruction, 63, 56) >= 128
				|| GetBits(instruction, 65, 64) != 0
				|| GetBits(instruction, 80, 80) != 0
				|| GetBits(instruction, 87, 81) != 0)
				return UnsupportedAddressing;
			return Success;
		}
		if (stage == kVertexStage && opcode == 112 && !src0Immediate
			&& !src1Immediate && GetBits(instruction, 63, 50) == 0) {
			// SIMD8 signed dword CMP to direct ARF_NULL changes only the
			// condition flag. Both <8,8,1> regions start at byte zero and
			// cover exactly one GRF. Keep the normal control and hazard checks.
			const unsigned condition = GetBits(instruction, 95, 92);
			allowNullCompareDestination = GetBits(instruction, 7, 7) == 0
				&& GetBits(instruction, 15, 8) <= 7
				&& GetBits(instruction, 18, 16) == 3
				&& GetBits(instruction, 31, 31) == 0
				&& GetBits(instruction, 39, 36) == 6
				&& GetBits(instruction, 43, 40) == 6
				&& GetBits(instruction, 45, 44) == 0
				&& GetBits(instruction, 49, 48) == 1
				&& GetBits(instruction, 71, 64) == 5
				&& GetBits(instruction, 79, 72) < 128
				&& GetBits(instruction, 87, 80) == 0x46
				&& GetBits(instruction, 91, 88) == 6
				&& condition >= 1 && condition <= 6
				&& GetBits(instruction, 103, 96) == 5
				&& GetBits(instruction, 111, 104) < 128
				&& GetBits(instruction, 127, 112) == 0x46;
		} else if (src1Immediate && opcode == 112) {
			// A dword immediate compare writes only a GRF and shader-local flags.
			// The fragment form remains limited to its captured zero immediate.
			if (src0Immediate || GetBits(instruction, 18, 16) != 3
				|| !IsDwordType(GetBits(instruction, 39, 36))
				|| !IsDwordType(GetBits(instruction, 43, 40))
				|| !IsDwordType(GetBits(instruction, 91, 88))
				|| (stage == kFragmentStage
					? GetBits(instruction, 127, 96) != 0
					: stage != kVertexStage))
				return UnsupportedAddressing;
			allowNullCompareDestination = GetBits(instruction, 63, 50) == 0;
		} else if (src1Immediate && stage == kFragmentStage && opcode == 98) {
			if (allowPredicatedSelect && GetBits(instruction, 95, 92) == 0) {
				// RM003 selects one broadcast dword or the bit pattern for
				// +1.0 after a proved CMP. The SIMD8 result stays in one GRF.
				if (GetBits(instruction, 15, 8) != 0
					|| GetBits(instruction, 18, 16) != 3
					|| GetBits(instruction, 28, 28) != 0
					|| GetBits(instruction, 31, 31) != 1
					|| GetBits(instruction, 43, 35) != UINT32_C(0x44)
					|| GetBits(instruction, 46, 44) != 0
					|| GetBits(instruction, 55, 48) != UINT32_C(0x05)
					|| GetBits(instruction, 63, 56) >= 128
					|| GetBits(instruction, 71, 64) != UINT32_C(0x04)
					|| GetBits(instruction, 79, 72) >= 128
					|| GetBits(instruction, 91, 80) != UINT32_C(0x200)
					|| GetBits(instruction, 127, 96) != UINT32_C(0x3f800000))
					return UnsupportedAddressing;
				return Success;
			}
			// Mesa's bounded presentation shader uses SIMD8 float SEL with the
			// exact 1.0 immediate. Other immediate SEL forms remain unsupported.
			if (src0Immediate || GetBits(instruction, 18, 16) != 3
				|| GetBits(instruction, 39, 36) != 10
				|| GetBits(instruction, 43, 40) != 10
				|| GetBits(instruction, 91, 88) != 10
				|| GetBits(instruction, 127, 96) != UINT32_C(0x3f800000)
				|| GetBits(instruction, 79, 66) != UINT32_C(0x800)
				|| !IsGfx12CompareModifier(GetBits(instruction, 95, 92)))
				return UnsupportedAddressing;
			allowImmediateSelectAccumulator = true;
		} else if (src1Immediate && stage == kVertexStage && opcode == 98
			&& !allowPredicatedSelect) {
			// Unpredicated SEL.L / SEL.GE computes an unsigned minimum or
			// maximum without reading or defining a flag. Both SIMD8 dword
			// regions cover exactly one direct GRF. The literal is unrestricted.
			const unsigned condition = GetBits(instruction, 95, 92);
			if ((condition != 5 && condition != 4)
				|| GetBits(instruction, 7, 7) != 0
				|| GetBits(instruction, 15, 8) > 7
				|| GetBits(instruction, 18, 16) != 3
				|| GetBits(instruction, 31, 31) != 0
				|| GetBits(instruction, 39, 36) != 2
				|| GetBits(instruction, 43, 40) != 2
				|| GetBits(instruction, 46, 44) != 0
				|| GetBits(instruction, 55, 48) != 5
				|| GetBits(instruction, 63, 56) >= 128
				|| GetBits(instruction, 71, 64) != 5
				|| GetBits(instruction, 79, 72) >= 128
				|| GetBits(instruction, 87, 80) != 0x46
				|| GetBits(instruction, 91, 88) != 2)
				return UnsupportedAddressing;
		} else if (src1Immediate && stage == kVertexStage && opcode == 98) {
			const unsigned type = GetBits(instruction, 39, 36);
			if (!allowPredicatedSelect || src0Immediate
				|| GetBits(instruction, 18, 16) != 3
				|| (type != 2 && type != 10)
				|| GetBits(instruction, 43, 40) != type
				|| GetBits(instruction, 91, 88) != type
				|| (GetBits(instruction, 79, 66) & 1) == 0
				|| GetBits(instruction, 79, 72) >= 128)
				return UnsupportedAddressing;
		} else if (src1Immediate && stage == kVertexStage
			&& (opcode == 101 || opcode == 105)) {
			// Captured SIMD8 integer AND/SHL reads and writes one dword GRF:
			// subregister zero, stride one, eight lanes. The immediate has no
			// register region. Reject every other width or region encoding.
			const unsigned dstType = GetBits(instruction, 39, 36);
			const unsigned srcType = GetBits(instruction, 43, 40);
			if (src0Immediate || GetBits(instruction, 18, 16) != 3
				|| (opcode == 101 ? dstType != 2 || (srcType != 2 && srcType != 6)
					: dstType != 6 || srcType != 6)
				|| GetBits(instruction, 91, 88) != 2
				|| GetBits(instruction, 49, 48) != 1
				|| GetBits(instruction, 55, 51) != 0
				|| GetBits(instruction, 63, 56) >= 128
				|| GetBits(instruction, 65, 64) != 1
				|| GetBits(instruction, 71, 67) != 0
				|| GetBits(instruction, 79, 72) >= 128
				|| GetBits(instruction, 83, 81) != 3
				|| GetBits(instruction, 87, 84) != 4)
				return UnsupportedAddressing;
		} else if (src1Immediate && stage == kFragmentStage && opcode == 101) {
			// RM001 masks a broadcast dword in one direct GRF and writes one
			// SIMD8 dword GRF. NoMask changes only lane execution, not effects.
			if (src0Immediate || GetBits(instruction, 18, 16) != 3
				|| GetBits(instruction, 31, 31) != 1
				|| GetBits(instruction, 39, 36) != 2
				|| GetBits(instruction, 43, 40) != 2
				|| GetBits(instruction, 91, 88) != 2
				|| GetBits(instruction, 49, 48) != 1
				|| GetBits(instruction, 55, 51) != 0
				|| GetBits(instruction, 63, 56) >= 128
				|| GetBits(instruction, 65, 64) != 0
				|| GetBits(instruction, 71, 67) != 0
				|| GetBits(instruction, 79, 72) >= 128
				|| GetBits(instruction, 83, 81) != 0
				|| GetBits(instruction, 87, 84) != 0)
				return UnsupportedAddressing;
		} else if (src1Immediate && stage == kVertexStage && opcode == 65) {
			// SIMD8 signed dword vector times a replicated signed word.
			// Both vectors start at byte zero and fit one direct GRF.
			if (src0Immediate || GetBits(instruction, 18, 16) != 3
				|| GetBits(instruction, 31, 31) != 0 || GetBits(instruction, 35, 35) != 0
				|| GetBits(instruction, 39, 36) != 6 || GetBits(instruction, 43, 40) != 6
				|| GetBits(instruction, 45, 44) != 0 || GetBits(instruction, 91, 88) != 5
				|| GetBits(instruction, 55, 48) != 5 || GetBits(instruction, 63, 56) >= 128
				|| GetBits(instruction, 71, 64) != 5 || GetBits(instruction, 79, 72) >= 128
				|| GetBits(instruction, 87, 80) != 0x46
				|| GetBits(instruction, 111, 96) != GetBits(instruction, 127, 112)
				|| GetBits(instruction, 15, 8) != 6)
				return UnsupportedAddressing;
			return Success;
		} else if (src1Immediate && stage == kVertexStage && opcode == 64) {
			return ValidateRm006RawAddressAdd(instruction);
		} else if (src1Immediate && stage == kFragmentStage && opcode == 64
			&& GetBits(instruction, 18, 16) == 3 && GetBits(instruction, 31, 31) == 1) {
			FloatBroadcast operand;
			return DecodeFloatBroadcast(instruction, operand) ? Success : UnsupportedAddressing;
		} else if (src1Immediate && stage == kFragmentStage && opcode == 64
			&& GetBits(instruction, 18, 16) == 3) {
			// The MRT fragment inverts red with 1.0f + (-src). SIMD8 float
			// lanes occupy one aligned GRF at either end of the operation.
			if (GetBits(instruction, 31, 31) != 0
				|| GetBits(instruction, 35, 35) != 0
				|| GetBits(instruction, 39, 36) != 10
				|| GetBits(instruction, 43, 40) != 10
				|| GetBits(instruction, 45, 44) != 2 || src0Immediate
				|| GetBits(instruction, 55, 48) != 5
				|| GetBits(instruction, 63, 56) >= 128
				|| GetBits(instruction, 71, 64) != 5
				|| GetBits(instruction, 79, 72) >= 128
				|| GetBits(instruction, 80, 80) != 0
				|| GetBits(instruction, 83, 81) != 3
				|| GetBits(instruction, 87, 84) != 4
				|| GetBits(instruction, 91, 88) != 10
				|| GetBits(instruction, 127, 96) != UINT32_C(0x3f800000))
				return UnsupportedAddressing;
			return Success;
		} else if (src1Immediate) {
			// BLORP forms packed pixel coordinates with a SIMD16 UW add and
			// a signed four-bit vector immediate (V). The destination writes
			// one GRF, and <1;4,0> reads four broadcast words in one GRF.
			const unsigned sourceSubregister = GetBits(instruction, 71, 67);
			if (stage != kFragmentStage || opcode != 64 || src0Immediate
				|| GetBits(instruction, 18, 16) != 4
				|| GetBits(instruction, 35, 35) != 0
				|| GetBits(instruction, 39, 36) != 1
				|| GetBits(instruction, 43, 40) != 1
				|| GetBits(instruction, 45, 44) != 0
				|| GetBits(instruction, 49, 48) != 1
				|| GetBits(instruction, 50, 50) == 0
				|| GetBits(instruction, 55, 51) != 0
				|| GetBits(instruction, 63, 56) >= 128
				|| GetBits(instruction, 66, 64) != 4
				|| sourceSubregister > 24 || (sourceSubregister & 1) != 0
				|| GetBits(instruction, 79, 72) >= 128
				|| GetBits(instruction, 80, 80) != 0
				|| GetBits(instruction, 83, 81) != 2
				|| GetBits(instruction, 87, 84) != 1
				|| GetBits(instruction, 91, 88) != 4)
				return UnsupportedAddressing;
			return Success;
		}
		if (!ternary && (GetBits(instruction, 35, 35) != 0
			|| (!src0Immediate && GetBits(instruction, 80, 80) != 0)
			|| (binary && !src1Immediate
				&& GetBits(instruction, 112, 112) != 0)))
			return UnsupportedAddressing;
		if (ternary && src0Immediate)
			return UnsupportedAddressing;

		const uint32_t dst = GetBits(instruction, 63, 50);
		const uint32_t src0 = GetBits(instruction, 79, 66);
		// Xe MAD/MAC may use the thread-local accumulator, a typed MOV may
		// load a dword immediate, and the captured SIMD8 ADD may read/write the
		// same accumulator. No other ARF access is admitted.
		const bool allowAccumulatorDestination = stage == kFragmentStage
			&& (opcode == 91 || opcode == 72 || opcode == 97
				|| (opcode == 64 && dst == src0 && IsDirectAccumulator(dst)));
		const bool allowAccumulatorSource0 = allowAccumulatorDestination
			|| (stage == kFragmentStage && opcode == 98
				&& (allowPredicatedSelect || allowImmediateSelectAccumulator));
		// CMP to ARF_NULL writes only the local condition flags; predicate and
		// control-flow encodings remain disallowed by ValidatePureAluControl.
		if ((dst & 1) == 0
			&& !(allowAccumulatorDestination && IsDirectAccumulator(dst))
			&& !allowNullCompareDestination)
			return ExternalSideEffect;
		if (src0Immediate) {
			if (opcode != 97 || !IsDwordType(GetBits(instruction, 39, 36))
				|| !IsDwordType(GetBits(instruction, 43, 40)))
				return UnsupportedAddressing;
		} else if ((src0 & 1) == 0
			&& !(allowAccumulatorSource0 && IsDirectAccumulator(src0))) {
			return ExternalSideEffect;
		}
		if ((binary || ternary) && !src1Immediate
			&& GetBits(instruction, 98, 98) == 0) {
			// SIMD8 float MAD may read a thread-local accumulator as src1.
			// Accept the BLORP form with broadcast GRFs and a full GRF write.
			const unsigned source0Subregister = GetBits(instruction, 71, 67);
			const unsigned source2Subregister = GetBits(instruction, 119, 115);
			if (!ternary || opcode != 91 || stage != kFragmentStage
				|| !IsDirectAccumulator(GetBits(instruction, 111, 98))
				|| GetBits(instruction, 18, 16) != 3
				|| GetBits(instruction, 39, 35) != 0x14
				|| GetBits(instruction, 46, 40) != 2
				|| GetBits(instruction, 48, 48) != 0
				|| (dst & 1) == 0 || GetBits(instruction, 55, 51) != 0
				|| GetBits(instruction, 63, 56) >= 128
				|| (src0 & 1) == 0 || GetBits(instruction, 65, 64) != 0
				|| GetBits(instruction, 79, 72) >= 128
				|| (source0Subregister & 3) != 0 || source0Subregister > 28
				|| GetBits(instruction, 91, 80) != 0x0a0a
				|| GetBits(instruction, 97, 96) != 1
				|| GetBits(instruction, 114, 112) != 4
				|| (source2Subregister & 3) != 0 || source2Subregister > 28
				|| GetBits(instruction, 127, 120) >= 128)
				return ExternalSideEffect;
			return Success;
		}
		if (ternary && GetBits(instruction, 114, 114) == 0)
			return ExternalSideEffect;
		if (!ternary && !binary && !src0Immediate
			&& GetBits(instruction, 112, 112) != 0)
			return UnsupportedAddressing;
		return Success;
	}

	static void TrackVertexHandleWrite(const uint8_t* instruction, VertexHandles& handles)
	{
		const unsigned opcode = GetBits(instruction, 6, 0);
		const unsigned dst = GetBits(instruction, 63, 56);
		if (opcode == 49 && GetBits(instruction, 95, 92) == 2) {
			const unsigned response = (DecodeDescriptor(instruction) >> 20) & 31;
			// A sampler may complete asynchronously. Its destination cannot
			// regain handle provenance in this program without a wait proof.
			for (unsigned i = dst; i < dst + response && i < 128; ++i) {
				handles.live[i] = false;
				handles.samplerWrite[i] = true;
			}
			return;
		}
		const bool ternary = IsTernaryAlu(opcode);
		if (opcode != 56 && !ternary && !IsUnaryAlu(opcode)
			&& !IsBinaryAlu(opcode))
			return;

		const unsigned src = GetBits(instruction, 79, 72);
		const unsigned type = GetBits(instruction, 38, 36);
		const unsigned exec = GetBits(instruction, 18, 16);
		const unsigned strideBits = GetBits(instruction, ternary ? 48 : 49, 48);
		const unsigned stride = ternary ? strideBits + 1
			: strideBits != 0 ? 1U << (strideBits - 1) : 0;
		const unsigned byteSize = 1U << (type & 3U);
		const unsigned subregister = GetBits(instruction, 55, 51);

		// Mark all touched GRFs. A handle can be copied only as one complete,
		// unpredicated SIMD8 dword vector, without negation or lane masking.
		const bool copiesHandle = opcode == 97 && src < 128 && handles.live[src]
			&& exec == 3 && stride == 1 && byteSize == 4 && subregister == 0
			&& GetBits(instruction, 31, 31) != 0
			&& GetBits(instruction, 43, 40) == GetBits(instruction, 39, 36)
			&& GetBits(instruction, 46, 44) == 0
			&& GetBits(instruction, 71, 66) == 1
			&& GetBits(instruction, 65, 64) == 1
			&& GetBits(instruction, 87, 80) == 0x46;
		const unsigned end = dst + (subregister
			+ (((1U << exec) - 1) * stride + 1) * byteSize - 1) / 32;
		for (unsigned i = dst; i <= end && i < 128; ++i)
			handles.live[i] = false;
		if (copiesHandle && dst < 128 && !handles.samplerWrite[dst])
			handles.live[dst] = true;
	}

	static Result ValidateSendControl(const uint8_t* instruction)
	{
		if (GetBits(instruction, 21, 19) != 0
			|| GetBits(instruction, 23, 22) != 0
			|| GetBits(instruction, 27, 24) != 0
			|| GetBits(instruction, 28, 28) != 0)
			return ControlFlow;
		if (GetBits(instruction, 30, 30) != 0
			|| GetBits(instruction, 31, 31) != 0
			|| GetBits(instruction, 32, 32) != 0
			|| GetBits(instruction, 33, 33) != 0)
			return ExternalSideEffect;
		if (GetBits(instruction, 66, 66) == 0)
			return ExternalSideEffect;
		if (GetBits(instruction, 80, 80) != 0
			|| GetBits(instruction, 112, 112) != 0)
			return UnsupportedAddressing;
		return Success;
	}

	static bool VertexMathRegisterPending(const VertexMathState& state,
		unsigned registerNumber, bool destination)
	{
		for (unsigned i = 0; i < 16; i++) {
			const VertexMathToken& token = state.tokens[i];
			if (!token.active)
				continue;
			if (destination && token.destinationPending
				&& token.destinationRegister == registerNumber)
				return true;
			if (!destination && token.sourcePending
				&& token.sourceRegister == registerNumber)
				return true;
		}
		return false;
	}

	static Result ValidateVertexMathRegisterHazards(const uint8_t* instruction,
		unsigned opcode, bool unary, bool binary, bool ternary,
		const VertexMathState& state)
	{
		if (opcode == 49 || opcode == 50) {
			const unsigned source = GetBits(instruction, 79, 72);
			if (VertexMathRegisterPending(state, source, true))
				return UnsupportedOpcode;
			if (GetBits(instruction, 95, 92) == 6) {
				// URB reads the entire payload, including the separate
				// data block of a split write. Validate the descriptor
				// and handle independently in AnalyzeVertexUrbWrite.
				const unsigned length = (DecodeDescriptor(instruction) >> 25) & 15;
				const unsigned data = GetBits(instruction, 111, 104);
				const unsigned split = (DecodeExtendedDescriptor(instruction) >> 6) & 31;
				for (unsigned i = 1; i < length; ++i) {
					if (VertexMathRegisterPending(state, source + i, true))
						return UnsupportedOpcode;
				}
				for (unsigned i = 0; i < split; ++i) {
					if (VertexMathRegisterPending(state, data + i, true))
						return UnsupportedOpcode;
				}
			}
			return Success;
		}

		if (unary || binary || ternary) {
			if (GetBits(instruction, 66, 66) != 0
				&& !GetBits(instruction, 46, 46)
				&& VertexMathRegisterPending(state,
					GetBits(instruction, 79, 72), true))
				return UnsupportedOpcode;
			if (((binary && !GetBits(instruction, 47, 47))
					|| ternary)
				&& GetBits(instruction, 98, 98) != 0
				&& VertexMathRegisterPending(state,
					GetBits(instruction, 111, 104), true))
				return UnsupportedOpcode;
			if (ternary && GetBits(instruction, 114, 114) != 0
				&& !GetBits(instruction, 47, 47)
				&& VertexMathRegisterPending(state,
					GetBits(instruction, 127, 120), true))
				return UnsupportedOpcode;
		}

		if (GetBits(instruction, 50, 50) != 0) {
			const unsigned destination = GetBits(instruction, 63, 56);
			if (VertexMathRegisterPending(state, destination, false)
				|| VertexMathRegisterPending(state, destination, true))
				return UnsupportedOpcode;
		}
		return Success;
	}

	static Result AnalyzeVertexMath(const uint8_t* instruction, Stage stage,
		VertexMathState& state)
	{
		if (stage != kVertexStage || state.count >= 2)
			return UnsupportedOpcode;

		const unsigned function = GetBits(instruction, 95, 92);
		const unsigned expectedFunction = state.count == 0 ? 6 : 7;
		const unsigned scoreboard = GetBits(instruction, 15, 8);
		const unsigned expectedScoreboard = 0x40U + state.count;
		if (function != expectedFunction || scoreboard != expectedScoreboard)
			return UnsupportedOpcode;
		if (state.count == 1 && state.tokens[0].sourcePending)
			return UnsupportedOpcode;

		// This bounded form is the SIMD8 scalar-input f32 SIN/COS emitted for
		// RM002. Source 1 is the encoded null GRF operand; no other MATH form is
		// admitted. The SWSB token is paired below with explicit source/dest
		// waits before conflicting accesses.
		if (GetBits(instruction, 18, 16) != 3
			|| GetBits(instruction, 21, 19) != 0
			|| GetBits(instruction, 23, 22) != 0
			|| GetBits(instruction, 27, 24) != 0
			|| GetBits(instruction, 28, 28) != 0
			|| GetBits(instruction, 30, 30) != 0
			|| GetBits(instruction, 31, 31) != 1
			|| GetBits(instruction, 32, 32) != 0
			|| GetBits(instruction, 34, 34) != 0
			|| GetBits(instruction, 35, 35) != 0
			|| GetBits(instruction, 39, 36) != 10
			|| GetBits(instruction, 49, 48) != 1
			|| GetBits(instruction, 50, 50) != 1
			|| GetBits(instruction, 55, 51) != 0
			|| GetBits(instruction, 43, 40) != 10
			|| GetBits(instruction, 45, 44) != 0
			|| GetBits(instruction, 46, 46) != 0
			|| GetBits(instruction, 65, 64) != 0
			|| GetBits(instruction, 66, 66) != 1
			|| GetBits(instruction, 80, 80) != 0
			|| GetBits(instruction, 83, 81) != 0
			|| GetBits(instruction, 87, 84) != 0
			|| GetBits(instruction, 47, 47) != 0
			|| GetBits(instruction, 91, 88) != 10
			|| GetBits(instruction, 97, 96) != 1
			|| GetBits(instruction, 111, 98) != 0
			|| GetBits(instruction, 112, 112) != 0
			|| GetBits(instruction, 115, 113) != 3
			|| GetBits(instruction, 119, 116) != 4
			|| GetBits(instruction, 121, 120) != 0
			|| GetBits(instruction, 127, 122) != 0)
			return UnsupportedAddressing;

		const unsigned source = GetBits(instruction, 79, 72);
		const unsigned destination = GetBits(instruction, 63, 56);
		if (source >= 128 || destination >= 128
			|| VertexMathRegisterPending(state, source, true)
			|| VertexMathRegisterPending(state, destination, false)
			|| VertexMathRegisterPending(state, destination, true))
			return UnsupportedOpcode;

		VertexMathToken& token = state.tokens[state.count];
		token.active = true;
		token.sourcePending = true;
		token.destinationPending = true;
		token.sourceRegister = source;
		token.destinationRegister = destination;
		state.count++;
		return Success;
	}

	static Result AnalyzeCapturedRm006Rsq(const uint8_t* instruction,
		Stage stage, VertexMathState& state,
		const VertexRawReadState& rawReads)
	{
		// Exact instruction reconstructed from the V81T RM006 disassembly at
		// vertex byte 656: SIMD8 F32 math.rsq r52, r51, null, with the captured
		// regdist-3/SBID-set-3 annotation. On Gen12.5 Mesa decodes 0xb3 as
		// regdist 3 plus SBID.set 3 for the MATH opcode. The operation reads one
		// 32-byte source GRF and asynchronously writes one 32-byte destination
		// GRF; the matching destination wait is required before r52 is consumed.
		static const uint8_t kEncoding[16] = {
			0x38, 0xb3, 0x03, 0x00, 0xa0, 0x0a, 0x05, 0x34,
			0x05, 0x33, 0x46, 0x5a, 0x01, 0x00, 0x46, 0x00};
		if (stage != kVertexStage || state.count != 0 || state.rm006RsqSeen)
			return UnsupportedOpcode;
		if (memcmp(instruction, kEncoding, sizeof(kEncoding)) != 0)
			return UnsupportedAddressing;
		for (unsigned i = 0; i < 16; i++) {
			const VertexRawReadToken& raw = rawReads.tokens[i];
			if (RawReadTokenCovers(raw, 51) || RawReadTokenCovers(raw, 52))
				return UnsupportedOpcode;
		}

		VertexMathToken& token = state.tokens[3];
		token.active = true;
		token.sourcePending = false;
		token.destinationPending = true;
		token.sourceRegister = 51;
		token.destinationRegister = 52;
		state.rm006RsqSeen = true;
		return Success;
	}

	static Result ValidateVertexCubeMul(const uint8_t* instruction,
		const VertexMathState& state)
	{
		const unsigned source0Register = GetBits(instruction, 79, 72);
		bool isMathResult = false;
		for (unsigned i = 0; i < state.count; i++) {
			if (state.tokens[i].destinationRegister == source0Register)
				isMathResult = true;
		}
		const uint32_t destination = GetBits(instruction, 63, 50);
		const uint32_t expectedAccumulator = source0Register
			== state.tokens[0].destinationRegister ? UINT32_C(0x840)
			: source0Register == state.tokens[1].destinationRegister
				? UINT32_C(0x800) : 0;
		if (state.count != 2 || !isMathResult || expectedAccumulator == 0
			|| GetBits(instruction, 18, 16) != 3
			|| GetBits(instruction, 21, 19) != 0
			|| GetBits(instruction, 23, 22) != 0
			|| GetBits(instruction, 27, 24) != 0
			|| GetBits(instruction, 28, 28) != 0
			|| GetBits(instruction, 30, 30) != 0
			|| GetBits(instruction, 32, 32) != 0
			|| GetBits(instruction, 34, 34) != 0
			|| GetBits(instruction, 35, 35) != 0
			|| GetBits(instruction, 39, 36) != 10
			|| !IsDirectAccumulator(destination)
			|| destination != expectedAccumulator
			|| GetBits(instruction, 55, 51) != 0
			|| GetBits(instruction, 49, 48) != 1
			|| GetBits(instruction, 43, 40) != 10
			|| GetBits(instruction, 45, 44) != 0
			|| GetBits(instruction, 46, 46) != 0
			|| GetBits(instruction, 65, 64) != 0
			|| GetBits(instruction, 71, 67) != 0
			|| GetBits(instruction, 66, 66) != 1
			|| GetBits(instruction, 80, 80) != 0
			|| GetBits(instruction, 83, 81) != 0
			|| GetBits(instruction, 87, 84) != 0
			|| GetBits(instruction, 91, 88) != 10
			|| GetBits(instruction, 97, 96) != 1
			|| GetBits(instruction, 103, 99) != 0
			|| GetBits(instruction, 98, 98) != 1
			|| GetBits(instruction, 112, 112) != 0
			|| GetBits(instruction, 115, 113) != 3
			|| GetBits(instruction, 119, 116) != 4
			|| GetBits(instruction, 121, 120) != 0)
			return UnsupportedAddressing;
		return Success;
	}

	static Result ValidateVertexCubeMad(const uint8_t* instruction,
		const VertexMathState& state)
	{
		const uint32_t accumulator = GetBits(instruction, 79, 66);
		const unsigned source2 = GetBits(instruction, 127, 120);
		if (state.count != 2 || accumulator != UINT32_C(0x840)
			|| source2 != state.tokens[1].destinationRegister
			|| GetBits(instruction, 18, 16) != 3
			|| GetBits(instruction, 21, 19) != 0
			|| GetBits(instruction, 23, 22) != 0
			|| GetBits(instruction, 27, 24) != 0
			|| GetBits(instruction, 28, 28) != 0
			|| GetBits(instruction, 30, 30) != 0
			|| GetBits(instruction, 32, 32) != 0
			|| GetBits(instruction, 34, 34) != 0
			|| GetBits(instruction, 39, 39) != 1
			|| GetBits(instruction, 38, 36) != 2
			|| GetBits(instruction, 42, 40) != 2
			|| GetBits(instruction, 50, 50) != 1
			|| GetBits(instruction, 55, 51) != 0
			|| GetBits(instruction, 48, 48) != 0
			|| GetBits(instruction, 63, 56) >= 128
			|| GetBits(instruction, 98, 98) != 1
			|| GetBits(instruction, 111, 104) >= 128
			|| GetBits(instruction, 103, 99) != 0
			|| GetBits(instruction, 97, 96) != 1
			|| GetBits(instruction, 91, 91) != 1
			|| GetBits(instruction, 83, 83) != 1
			|| GetBits(instruction, 87, 84) != 0
			|| GetBits(instruction, 47, 47) != 0
			|| GetBits(instruction, 114, 114) != 1
			|| GetBits(instruction, 119, 115) != 0
			|| GetBits(instruction, 113, 112) != 0
			|| GetBits(instruction, 15, 8) != 1)
			return UnsupportedAddressing;
		return Success;
	}

	static Result ValidateVertexCubeAccumulatorZero(const uint8_t* instruction)
	{
		if (GetBits(instruction, 18, 16) != 4
			|| GetBits(instruction, 21, 19) != 0
			|| GetBits(instruction, 23, 22) != 0
			|| GetBits(instruction, 27, 24) != 0
			|| GetBits(instruction, 28, 28) != 0
			|| GetBits(instruction, 30, 30) != 0
			|| GetBits(instruction, 32, 32) != 0
			|| GetBits(instruction, 34, 34) != 0
			|| GetBits(instruction, 35, 35) != 0
			|| GetBits(instruction, 39, 36) != 10
			|| GetBits(instruction, 63, 50) != UINT32_C(0x800)
			|| GetBits(instruction, 43, 40) != 10
			|| GetBits(instruction, 46, 46) != 1
			|| GetBits(instruction, 47, 47) != 0
			|| GetBits(instruction, 127, 96) != 0)
			return UnsupportedAddressing;
		return Success;
	}

	// Before any messages or math, a vertex shader can build a float
	// vector in each thread-local accumulator using predicated selects.
	// SEL writes every active lane from one of its operands. A broadcast
	// GRF seeds the vector, same-accumulator feedback updates it, and a
	// full-width ADD consumes it. Only CMP may interleave with this chain.
	static Result VertexAccumulatorAlu(const uint8_t* ins, unsigned opcode,
		const VertexHandles& handles, unsigned& live)
	{
		if (ins[0] != opcode || GetBits(ins, 15, 8) > 7
			|| GetBits(ins, 21, 16) != 3 || GetBits(ins, 35, 29) != 0
			|| GetBits(ins, 45, 36) != 0xaa || GetBits(ins, 49, 48) != 1
			|| GetBits(ins, 95, 88) != 10)
			return UnsupportedAddressing;

		const uint32_t dst = GetBits(ins, 63, 50);
		const uint32_t src = GetBits(ins, 79, 66);
		auto direct = [&](uint32_t operand) {
			const unsigned reg = operand >> 6;
			return (operand & 63) == 1 && reg < 128 && !handles.live[reg];
		};
		const bool vector = GetBits(ins, 65, 64) == 1 && GetBits(ins, 87, 80) == 0x46;
		if (opcode == 98) {
			if (!IsDirectAccumulator(dst) || GetBits(ins, 47, 46) != 2
				|| GetBits(ins, 27, 24) != 1)
				return UnsupportedAddressing;
			const unsigned bit = 1u << ((dst >> 6) & 1);
			if (src == dst) {
				if (!vector || !(live & bit))
					return UnsupportedAddressing;
			} else if (!direct(src) || GetBits(ins, 65, 64) != 0
				|| GetBits(ins, 87, 80) != 0 || (live & bit))
				return UnsupportedAddressing;
			live |= bit;
			return Success;
		}

		if (opcode != 64 || !IsDirectAccumulator(src) || !vector || !direct(dst)
			|| GetBits(ins, 28, 22) != 0 || GetBits(ins, 47, 46) != 0
			|| GetBits(ins, 97, 96) != 1 || !direct(GetBits(ins, 111, 98))
			|| GetBits(ins, 127, 112) != 0x46)
			return UnsupportedAddressing;
		const unsigned bit = 1u << ((src >> 6) & 1);
		if (!(live & bit))
			return UnsupportedAddressing;
		live &= ~bit;
		return Success;
	}

	static Result AnalyzeInstruction(const uint8_t* instruction,
		const uint8_t* previous, Stage stage, bool finalInstruction,
		Analysis& analysis, const VertexHandles& vertexHandles,
		const bool compareFlagWritten[4], VertexMathState& vertexMath,
		VertexRawReadState& vertexRawReads,
		IntelN100Gen12FragmentLightingPolicy::MathState& fragmentMath,
		unsigned& liveAccumulators, bool inspectTransfer)
	{
		bool waited = false;
		if (stage == kFragmentStage
			&& !IntelN100Gen12FragmentLightingPolicy::TrackMath(instruction, fragmentMath, waited))
			return UnsupportedOpcode;
		const unsigned opcode = GetBits(instruction, 6, 0);
		const bool accumulatorAlu = stage == kVertexStage
			&& ((opcode == 98 && IsDirectAccumulator(GetBits(instruction, 63, 50)))
				|| (opcode == 64 && IsDirectAccumulator(GetBits(instruction, 79, 66))
					&& !GetBits(instruction, 46, 46)));
		if (liveAccumulators != 0 && !accumulatorAlu && opcode != 112)
			return UnsupportedOpcode;
		if (opcode == 49) {
			if (stage == kVertexStage
				&& ValidateVertexMathRegisterHazards(instruction, opcode,
					false, false, false, vertexMath) != Success)
				return UnsupportedOpcode;
			return AnalyzeSend(instruction, false, stage, finalInstruction,
				analysis, vertexHandles, vertexRawReads, inspectTransfer);
		}
		if (opcode == 50) {
			if (stage == kVertexStage
				&& ValidateVertexMathRegisterHazards(instruction, opcode,
					false, false, false, vertexMath) != Success)
				return UnsupportedOpcode;
			return AnalyzeSend(instruction, true, stage, finalInstruction,
				analysis, vertexHandles, vertexRawReads, inspectTransfer);
		}
		if (opcode == 1) {
			if (GetBits(instruction, 7, 0) != 1
				|| GetBits(instruction, 31, 16) != 0x8000
				|| GetBits(instruction, 63, 32) != 0x10000
				|| GetBits(instruction, 95, 64) != 0
				|| GetBits(instruction, 127, 96) != 0)
				return UnsupportedOpcode;
			const unsigned scoreboard = GetBits(instruction, 15, 8);
			if (scoreboard <= 7)
				return Success;
			if (stage == kVertexStage && (vertexMath.count != 0
					|| vertexMath.rm006RsqSeen)) {
				const unsigned mode = scoreboard & 0xf0U;
				const unsigned tokenIndex = scoreboard & 0x0fU;
				if ((mode != 0x20U && mode != 0x30U)
					|| !vertexMath.tokens[tokenIndex].active)
					return UnsupportedOpcode;
				VertexMathToken& token = vertexMath.tokens[tokenIndex];
				if (mode == 0x30U && token.sourcePending) {
					token.sourcePending = false;
					return Success;
				}
				if (mode == 0x20U && token.destinationPending) {
					token.destinationPending = false;
					return Success;
				}
				return UnsupportedOpcode;
			}
			// The immediately preceding split sampler SEND has already passed
			// validation. A destination wait can consume its matching SBID.
			if (stage != kFragmentStage || (scoreboard & 0xf0U) != 0x20U
				|| previous == NULL || GetBits(previous, 6, 0) != 49
				|| GetBits(previous, 95, 92) != 2)
				return UnsupportedOpcode;
			const uint32_t split = DecodeExtendedDescriptor(previous);
			if (split != (UINT32_C(1) << 6) && split != (UINT32_C(2) << 6))
				return UnsupportedOpcode;
			const unsigned producer = GetBits(previous, 15, 8);
			const bool setsToken = (producer & 0x80U) != 0
				|| (producer & 0xf0U) == 0x40U;
			return setsToken && (scoreboard & 0xfU) == (producer & 0xfU)
				? Success : UnsupportedOpcode;
		}
		if (opcode >= 32 && opcode <= 47)
			return ControlFlow;
		if (opcode == 96) {
			if ((instruction[0] & 0x80U) != 0)
				return UnsupportedOpcode;
			for (size_t byte = 1; byte < 16; byte++) {
				if (instruction[byte] != 0)
					return UnsupportedOpcode;
			}
			return Success;
		}
		if (opcode == 56) {
			if (stage == kFragmentStage)
				return instruction[0] == 56 ? Success : UnsupportedOpcode;
			if (GetBits(instruction, 95, 92) == 5)
				return AnalyzeCapturedRm006Rsq(instruction, stage, vertexMath,
					vertexRawReads);
			return AnalyzeVertexMath(instruction, stage, vertexMath);
		}

		const bool unary = IsUnaryAlu(opcode);
		const bool binary = IsBinaryAlu(opcode);
		const bool ternary = IsTernaryAlu(opcode);
		if (!unary && !binary && !ternary)
			return UnsupportedOpcode;
		if (stage == kVertexStage && opcode == 65
			&& GetBits(instruction, 15, 8) == 0x23)
			return AnalyzeCapturedRm006RsqWaitMul736(instruction, stage,
				vertexMath, vertexRawReads);
		if (stage == kVertexStage
			&& ValidateVertexMathRegisterHazards(instruction, opcode,
				unary, binary, ternary, vertexMath) != Success)
			return UnsupportedOpcode;
		if (stage == kVertexStage && vertexRawReads.count != 0
			&& ValidateVertexRawReadWait(instruction, opcode,
				vertexRawReads) != Success)
			return UnsupportedOpcode;
		if (GetBits(instruction, 18, 16) > 5)
			return UnsupportedOpcode;

		const unsigned predicateControl = GetBits(instruction, 27, 24);
		const bool predicateInverse = GetBits(instruction, 28, 28) != 0;
		bool allowPredicatedSelect = false;
		if (predicateControl != 0 || predicateInverse) {
			const unsigned flag = GetBits(instruction, 23, 22);
			allowPredicatedSelect = (stage == kFragmentStage || stage == kVertexStage)
				&& opcode == 98
				&& predicateControl == 1 && compareFlagWritten[flag];
			if (!allowPredicatedSelect)
				return ControlFlow;
		}

		if (stage == kFragmentStage
			&& (IntelN100Gen12FragmentLightingPolicy::SignFlag(instruction)
				|| IntelN100Gen12FragmentLightingPolicy::FloatAlu(instruction, waited)))
			return Success;

		Result result = ValidatePureAluControl(instruction, opcode, stage,
			allowPredicatedSelect);
		if (result != Success)
			return result;
		if (accumulatorAlu) {
			if (analysis.vertexRawReadSendCount || analysis.samplerSendCount
				|| analysis.urbWriteCount || vertexMath.count || vertexMath.rm006RsqSeen)
				return UnsupportedOpcode;
			return VertexAccumulatorAlu(instruction, opcode, vertexHandles, liveAccumulators);
		}
		// A direct broadcast ADD or MAD writes one entire GRF.
		// Exclude mixtures with memory reads and any output reuse
		// after the first URB send. Handle tracking runs after each ALU.
		const bool broadcastAdd = stage == kVertexStage && GetBits(instruction, 31, 0) == 0x80030040;
		const bool broadcastMad = stage == kVertexStage && opcode == 91 && instruction[6] == 4
			&& VertexBroadcastMadSources(instruction);
		if (broadcastAdd || broadcastMad) {
			const unsigned dst = instruction[7];
			if (analysis.vertexRawReadSendCount || analysis.samplerSendCount
				|| analysis.urbWriteCount || dst == 1 || dst >= 128)
				return UnsupportedAddressing;
			auto allowed = [&](unsigned reg) {
				return reg < 128 && !vertexHandles.live[reg] && dst != reg;
			};
			if (broadcastAdd) {
				FloatBroadcast operand;
				if ((instruction[4] & 7) || (instruction[11] & 0xf0)
					|| !DecodeFloatBroadcast(instruction, operand) || operand.negate
					|| !allowed(operand.source))
					return UnsupportedAddressing;
			} else if (!allowed(instruction[9]) || !allowed(instruction[13])
				|| !allowed(instruction[15]))
				return UnsupportedAddressing;
			vertexRawReads.floatBroadcastAlu = true;
			return Success;
		}
		if (stage == kVertexStage && opcode == 65 && vertexMath.count == 2)
			return ValidateVertexCubeMul(instruction, vertexMath);
		if (stage == kVertexStage && opcode == 91 && vertexMath.count == 2
			&& IsDirectAccumulator(GetBits(instruction, 79, 66)))
			return ValidateVertexCubeMad(instruction, vertexMath);
		if (stage == kVertexStage && opcode == 91
			&& IsRm006RawTransformMad(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 91
			&& IsCapturedRm006PostTransformMad(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 91
			&& IsCapturedRm006RawAccumulatorMad(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 65
			&& IsCapturedRm006RawAccumulatorMul(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 91
			&& IsCapturedRm006TransformMad304(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 91
			&& IsCapturedRm006TransformMad320(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 91
			&& IsCapturedRm006TransformMad336(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 91
			&& IsCapturedRm006TransformMad352(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 72
			&& IsCapturedRm006AccumulatorMac368(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 91
			&& IsCapturedRm006AccumulatorMad384(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 91
			&& IsCapturedRm006TransformMad400(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 91
			&& IsCapturedRm006TransformMad416(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 91
			&& IsCapturedRm006TransformMad432(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 91
			&& IsCapturedRm006AccumulatorSourceMad464(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 65
			&& IsCapturedRm006AccumulatorMul480(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 91
			&& IsCapturedRm006SubregisterBroadcastMad496(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 91
			&& IsCapturedRm006SubregisterBroadcastMad512To544(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 72
			&& IsCapturedRm006AccumulatorMac560(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 91
			&& IsCapturedRm006TransformMad576(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 91
			&& IsCapturedRm006R2BroadcastMad592To640(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 91
			&& IsCapturedRm006PostRsqMad672(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 91
			&& IsCapturedRm006PostRsqMad688(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 91
			&& IsCapturedRm006PostRsqMad704(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 91
			&& IsCapturedRm006PostRsqMad720(instruction))
			return Success;
		if (stage == kVertexStage && opcode == 97
			&& GetBits(instruction, 46, 46) != 0
			&& GetBits(instruction, 63, 50) == UINT32_C(0x800))
			return ValidateVertexCubeAccumulatorZero(instruction);
	return ValidateAluOperands(instruction, opcode, stage, binary, ternary,
		allowPredicatedSelect);
	}

	static Result AnalyzeSend(const uint8_t* instruction, bool checked,
		Stage stage, bool finalInstruction, Analysis& analysis,
		const VertexHandles& vertexHandles,
		VertexRawReadState& vertexRawReads,
		bool inspectTransfer)
	{
		const unsigned sfid = GetBits(instruction, 95, 92);
		if (checked && sfid != 5)
			return UnsupportedOpcode;
		const bool eot = GetBits(instruction, 34, 34) != 0;
		if (eot && !finalInstruction)
			return ExternalSideEffect;
		if (GetBits(instruction, 39, 39) != 0)
			return UnsupportedAddressing;
		Result result = ValidateSendControl(instruction);
		if (result != Success)
			return result;
		// These Xe fields overlap the immediate extended descriptor in SEND
		// format. The supported sampler form requires exdesc zero, and the
		// supported RT_WRITE target selector uses only bits 14:12.
		if (GetBits(instruction, 35, 35) != 0
			|| GetBits(instruction, 46, 46) != 0
			|| GetBits(instruction, 47, 47) != 0)
			return UnsupportedAddressing;

		if (GetBits(instruction, 48, 48) != 0
			|| GetBits(instruction, 49, 49) != 0)
			return DynamicDescriptor;

		const uint32_t descriptor = DecodeDescriptor(instruction);
		const uint32_t extendedDescriptor =
			DecodeExtendedDescriptor(instruction);
		if (sfid == 6) {
			if (stage != kVertexStage || checked)
				return ExternalSideEffect;
			if (eot && !IsValidEotPayload(instruction, descriptor))
				return UnsupportedAddressing;
			// Only split writes prove a live handle independently of
			// their data payload. Do not mix the new ALU form with
			// an untracked contiguous header.
			if (vertexRawReads.floatBroadcastAlu && !((extendedDescriptor >> 6) & 31))
				return UnsupportedMessage;
			return AnalyzeVertexUrbWrite(instruction, descriptor,
				extendedDescriptor, checked, stage, eot, analysis, vertexHandles);
		}
		if (sfid == 5) {
			if (stage != kFragmentStage || (eot && !checked))
				return ExternalSideEffect;
			if (eot && !IsValidEotPayload(instruction, descriptor))
				return UnsupportedAddressing;
			return AnalyzeRenderTargetWrite(instruction, descriptor,
				extendedDescriptor, checked, eot, analysis);
		}
		if (eot)
			return ExternalSideEffect;
		if (sfid == 2) {
			if (checked || vertexRawReads.floatBroadcastAlu)
				return UnsupportedOpcode;
			return AnalyzeSamplerSend(instruction, descriptor,
				extendedDescriptor, analysis, inspectTransfer ? Transfer : Ordinary);
		}
		if (sfid == 12)
			return AnalyzeVertexRawRead(instruction, checked, stage, eot,
				descriptor, extendedDescriptor, analysis, vertexRawReads);
		return ExternalSideEffect;
	}

	static Result AnalyzeVertexRawRead(const uint8_t* instruction,
		bool checked, Stage stage, bool eot, uint32_t descriptor,
		uint32_t extendedDescriptor, Analysis& analysis,
		VertexRawReadState& rawReads)
	{
		// The captured RM006 HDC1 untyped SIMD8 RGBA read only identifies an
		// effect. Owner preflight must still resolve BTI 3 under the active
		// ticket and lease, copy its descriptor and complete 48-byte payload,
		// and include those bytes in the immutable execution image.
		const unsigned destination = GetBits(instruction, 63, 56);
		const unsigned source = GetBits(instruction, 79, 72);
		if (checked || stage != kVertexStage || eot
			|| descriptor != UINT32_C(0x02406003) || extendedDescriptor != 0
			|| GetBits(instruction, 18, 16) != 3
			|| GetBits(instruction, 50, 50) != 1
			|| GetBits(instruction, 66, 66) != 1
			|| destination >= 128 || 4 > 128 - destination
			|| source >= 128 || source == destination
			|| (source >= destination && source - destination < 4)
			|| (destination >= source && destination - source < 1))
			return UnsupportedMessage;
		if (rawReads.floatBroadcastAlu || analysis.vertexRawReadSendCount == 3)
			return UnsupportedMessage;
		static const uint8_t kExpectedScoreboards[] = {0x90, 0xa1, 0x92};
		static const uint8_t kExpectedDestinations[] = {20, 26, 32};
		static const uint8_t kExpectedSources[] = {19, 25, 31};
		const unsigned draw = analysis.vertexRawReadSendCount;
		const unsigned scoreboard = GetBits(instruction, 15, 8);
		const unsigned token = scoreboard & 0x0f;
		if (scoreboard != kExpectedScoreboards[draw]
			|| destination != kExpectedDestinations[draw]
			|| source != kExpectedSources[draw]
			|| token >= 16 || rawReads.tokens[token].active)
			return UnsupportedMessage;
		rawReads.tokens[token] = {true, true, true, uint8_t(source),
			uint8_t(destination), 4};
		rawReads.count++;
		analysis.vertexRawReadSendCount++;
		analysis.vertexRawReadBtiMask |= UINT16_C(1) << 3;
		return Success;
	}

	static bool IsValidEotPayload(const uint8_t* instruction,
		uint32_t descriptor)
	{
		const unsigned sourceRegister = GetBits(instruction, 79, 72);
		const unsigned messageLength = (descriptor >> 25) & 0xfU;
		return sourceRegister >= 112 && sourceRegister < 128
			&& messageLength <= 128 - sourceRegister;
	}

	static Result AnalyzeVertexUrbWrite(const uint8_t* instruction,
		uint32_t descriptor, uint32_t extendedDescriptor, bool checked,
		Stage stage, bool eot, Analysis& analysis, const VertexHandles& vertexHandles)
	{
		if (stage != kVertexStage || checked)
			return ExternalSideEffect;
		const uint32_t splitLengthMask = UINT32_C(31) << 6;
		if (GetBits(instruction, 50, 50) != 0
			|| GetBits(instruction, 18, 16) != 3
			|| (extendedDescriptor & ~splitLengthMask) != 0)
			return UnsupportedMessage;

		const unsigned messageLength = (descriptor >> 25) & 0xfU;
		const unsigned responseLength = (descriptor >> 20) & 0x1fU;
		const bool headerPresent = ((descriptor >> 19) & 1U) != 0;
		const uint32_t reservedMask = (UINT32_C(1) << 31)
			| (UINT32_C(1) << 30) | (UINT32_C(1) << 29)
			| (UINT32_C(1) << 18) | (UINT32_C(1) << 16);
		if ((descriptor & 0xfU) != 7U || messageLength == 0
			|| responseLength != 0 || !headerPresent
			|| (descriptor & reservedMask) != 0)
			return UnsupportedMessage;

		const bool perSlotOffset = (descriptor & (UINT32_C(1) << 17)) != 0;
		const bool channelMask = (descriptor & (UINT32_C(1) << 15)) != 0;
		const unsigned headerLength = 1 + perSlotOffset + channelMask;
		if (messageLength < headerLength)
			return UnsupportedMessage;
		const unsigned splitLength = (extendedDescriptor & splitLengthMask) >> 6;
		if (splitLength != 0) {
			const unsigned handle = GetBits(instruction, 79, 72);
			const unsigned data = GetBits(instruction, 111, 104);
			if (messageLength != headerLength || headerLength != 1
				|| (splitLength != 4 && splitLength != 8)
				|| handle >= 128 || !vertexHandles.live[handle]
				|| GetBits(instruction, 98, 98) == 0
				|| data >= 128 || splitLength > 128 - data
				|| (eot && data < 112)
				|| (handle >= data && handle - data < splitLength))
				return UnsupportedMessage;
		}
		// Gen12 URB SIMD8 writes encode a vec4 offset. Each data GRF
		// contributes one dword per lane. The full payload is a bound
		// even when a channel mask suppresses some of the dwords.
		const size_t writeEnd = 16 * ((descriptor >> 4) & 2047)
			+ 4 * (messageLength - headerLength + splitLength);
		if (writeEnd > analysis.urbWriteEndBytes)
			analysis.urbWriteEndBytes = writeEnd;
		analysis.urbDynamicSlotOffset |= perSlotOffset;
		analysis.urbWriteCount++;
		if (eot)
			analysis.urbEotWriteCount++;
		return Success;
	}

	static Result AnalyzeSamplerSend(const uint8_t* instruction,
		uint32_t descriptor, uint32_t extendedDescriptor, Analysis& analysis,
		SamplerPath path)
	{
		const unsigned bti = descriptor & 0xffU;
		const unsigned sampler = (descriptor >> 8) & 0xfU;
		const unsigned messageType = (descriptor >> 12) & 0x1fU;
		const unsigned simdMode = ((descriptor >> 17) & 3U)
			| (((descriptor >> 29) & 1U) << 2);
		const unsigned execSize = GetBits(instruction, 18, 16);
		const unsigned messageLength = (descriptor >> 25) & 0xfU;
		const unsigned responseLength = (descriptor >> 20) & 0x1fU;
		const bool returnFormat16 = ((descriptor >> 30) & 1U) != 0;
		const bool loadLz = messageType == 26;
		// Filtered SAMPLE_LZ cannot use LD_LZ authorization.
		const bool sampleLz = path != Ordinary && messageType == 24;
		if (path == PixelCoordinates && !sampleLz)
			return UnsupportedMessage;
		const bool explicitZero = loadLz || sampleLz;
		const unsigned splitLength = explicitZero && path != PixelCoordinates ? 2 : 1;
		if (explicitZero && (analysis.stage != kFragmentStage
				|| extendedDescriptor != (uint32_t(splitLength) << 6)))
			return UnsupportedAddressing;
		if (extendedDescriptor != 0) {
			// BLORP LZ transfers require three GRFs. A pixel sample has U and V.
			// Require the immediate split length and the full RGBA response.
			const unsigned source0 = GetBits(instruction, 79, 72);
			const unsigned source1 = GetBits(instruction, 111, 104);
			const unsigned destination = GetBits(instruction, 63, 56);
			if (extendedDescriptor != (uint32_t(splitLength) << 6)
				|| (!explicitZero && messageType != 0) || simdMode != 1 || execSize != 3
				|| messageLength != 1 || responseLength != 4 || returnFormat16
				|| GetBits(instruction, 98, 98) == 0
				|| source0 >= 128 || source1 >= 128 || splitLength > 128 - source1
				|| (source0 >= source1 && source0 - source1 < splitLength)
				|| destination >= 128 || responseLength > 128 - destination
				|| (source0 >= destination && source0 - destination < responseLength)
				|| (source1 < destination + responseLength
					&& destination < source1 + splitLength))
				return UnsupportedAddressing;
		}

		if (bti >= 252)
			return BindlessResource;
		if (bti >= kTypedSurfaceTableEntryCount)
			return UnsupportedAddressing;
		if (GetBits(instruction, 50, 50) == 0)
			return ExternalSideEffect;
		if ((descriptor & (UINT32_C(1) << 31)) != 0)
			return UnsupportedMessage;
		if (((descriptor >> 19) & 1U) != 0)
			return UnsupportedAddressing;
		// The owner-approved sampler state has no shadow compare function.
		// Compare message variants therefore cannot be reached under policy.
		if (messageType != 0 && messageType != 1 && messageType != 2
			&& messageType != 4 && !explicitZero)
			return UnsupportedMessage;
		// GFX12 TXD/sample-derivative sends are only lowered at SIMD8 width.
		if (messageType == 4 && simdMode != 1 && simdMode != 5)
			return UnsupportedMessage;
		if (messageLength == 0
			|| messageLength > kMaxSamplerMessageLengthGrfs)
			return UnsupportedMessage;
		if ((simdMode == 1 || simdMode == 5) && execSize > 3)
			return UnsupportedMessage;
		if ((simdMode == 2 || simdMode == 6) && execSize != 4)
			return UnsupportedMessage;
		if (simdMode != 1 && simdMode != 2 && simdMode != 5
			&& simdMode != 6)
			return UnsupportedMessage;

		const unsigned lanes = simdMode == 1 || simdMode == 5 ? 8 : 16;
		const unsigned bytesPerElement = returnFormat16 ? 2 : 4;
		const unsigned grfsPerComponent =
			(bytesPerElement * lanes + 31) / 32;
		// Mesa derives rlen from the non-sparse destination's written size.
		// This accepts one through four output components, not every value the
		// hardware's five-bit response-length field can encode.
		if (responseLength == 0
			|| responseLength % grfsPerComponent != 0
			|| responseLength > 4 * grfsPerComponent)
			return UnsupportedMessage;

		const uint16_t pairBit = uint16_t(1U << sampler);
		analysis.samplerIndexMask |= pairBit;
		analysis.samplerIndexMaskByBindingTable[bti] |= pairBit;
		analysis.samplerSendCount++;
		analysis.usesSamplerLoadLz |= loadLz;
		analysis.usesFilteredSampleLz |= sampleLz;
		return Success;
	}

	static Result AnalyzeRenderTargetWrite(const uint8_t* instruction,
		uint32_t descriptor, uint32_t extendedDescriptor, bool checked, bool eot,
		Analysis& analysis)
	{
		if (!checked)
			return UnsupportedOpcode;
		// Mesa's response-less FB_WRITE uses brw_reg() as the SEND
		// destination, encoded with the destination operand file bit clear.
		if (GetBits(instruction, 50, 50) != 0)
			return UnsupportedAddressing;
		const unsigned bti = descriptor & 0xffU;
		const unsigned messageType = (descriptor >> 14) & 0xfU;
		const unsigned messageControl = (descriptor >> 8) & 0x3fU;
		const unsigned messageLength = (descriptor >> 25) & 0xfU;
		const unsigned responseLength = (descriptor >> 20) & 0x1fU;
		if (messageType != 12)
			return UnsupportedMessage;
		if (bti >= 252)
			return BindlessResource;
		if (bti > kMaxSupportedRenderTargetIndex)
			return UnsupportedAddressing;
		if (((descriptor >> 19) & 1U) != 0
			|| ((descriptor >> 29) & 7U) != 0
			|| ((descriptor >> 18) & 1U) != 0)
			return UnsupportedAddressing;
		// Gen12 RT writes use subtype 0 for SIMD16 and subtype 4 for
		// SIMD8. BLORP's captured headerless SIMD8 form splits the color
		// source across src0 and a three-GRF src1 payload.
		const unsigned width = GetBits(instruction, 18, 16);
		const unsigned subtype = messageControl & ~0x10U;
		const bool simd16 = width == 4 && subtype == 0 && messageLength == 8;
		const bool simd8 = width == 3 && subtype == 4 && messageLength == 4;
		const bool simd8Split = width == 3 && subtype == 4
			&& messageLength == 1;
		if (responseLength != 0 || (!simd16 && !simd8 && !simd8Split))
			return UnsupportedMessage;
		if (eot && (messageControl & 0x10U) == 0)
			return ExternalSideEffect;

		const uint32_t splitLengthMask = UINT32_C(31) << 6;
		if (!simd8Split) {
			if (extendedDescriptor != (uint32_t(bti) << 12))
				return UnsupportedAddressing;
		} else {
			// This split payload is admitted only as the final EOT send.
			if (!eot)
				return UnsupportedMessage;
			const unsigned splitLength =
				(extendedDescriptor & splitLengthMask) >> 6;
			const uint32_t baseExtendedDescriptor = extendedDescriptor
				& ~splitLengthMask;
			const unsigned source0Register = GetBits(instruction, 79, 72);
			const unsigned source1Register = GetBits(instruction, 111, 104);
			const unsigned source0End = source0Register + messageLength;
			const unsigned source1End = source1Register + splitLength;
			const bool disjoint = source0End <= source1Register
				|| source1End <= source0Register;
			if (baseExtendedDescriptor != (uint32_t(bti) << 12)
				|| splitLength != 3 || GetBits(instruction, 98, 98) == 0
				|| source0Register >= 128 || messageLength > 128 - source0Register
				|| source1Register >= 128 || splitLength > 128 - source1Register
				|| source1Register < 112 || !disjoint)
				return UnsupportedMessage;
		}

		analysis.renderTargetBindingMask |= UINT32_C(1) << bti;
		analysis.renderTargetWriteCount++;
		return Success;
	}
};

#endif // INTEL_N100_GEN12_SHADER_EFFECT_POLICY_H
