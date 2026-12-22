// SPDX-License-Identifier: MIT
// Captured from generated/n100-v61-baseline-v62-physical-20261210/v62-acceptance.log
// on 2026-12-10. Capture log SHA-256:
// 03487378c6384b2a0951b69561d404a59b7ccfaee587569503b9621ba65c77fc
// Source command SHA-256:
// 4b882a1300bb36470b94641c4eb4dec84d6950cb1558bc4aebe07bdc8d408357
// These are the EU instruction bytes printed for the six referenced programs.
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <IntelN100Gen12ShaderEffectPolicy.h>
using Policy = IntelN100Gen12ShaderEffectPolicy;
#include "intel_n100_rm001_v62_shader_fixture.h"
#include "intel_n100_rm001_r7_shader_fixture.h"

int main()
{
	{
		// V68 guest syslog: first 3928-byte RM001 draw rejected this
		// fragment AND at shader VA 0x300000480 + 32. Prefix a retained
		// render-target fragment program to exercise the complete scanner.
		static const uint8_t kV68FragmentAnd[16] = {
			0x65, 0x00, 0x03, 0x80, 0x20, 0x82, 0x05, 0x00,
			0x04, 0x04, 0x00, 0x02, 0xff, 0xff, 0x0f, 0x00};
		uint8_t program[sizeof(kV68FragmentAnd) + sizeof(kN100R7SceneFragment)];
		memcpy(program, kV68FragmentAnd, sizeof(kV68FragmentAnd));
		memcpy(program + sizeof(kV68FragmentAnd), kN100R7SceneFragment,
			sizeof(kN100R7SceneFragment));
		const auto check = [&]() {
			Policy::Analysis effects = {};
			return Policy::Analyze(program, sizeof(program), effects);
		};
		assert(check() == Policy::Success);
		program[12] ^= 1; // an immediate mask changes only local values
		assert(check() == Policy::Success);
		memcpy(program, kV68FragmentAnd, sizeof(kV68FragmentAnd));
		program[7] = 0x80; // destination outside GRF 0..127
		assert(check() != Policy::Success);
		memcpy(program, kV68FragmentAnd, sizeof(kV68FragmentAnd));
		program[9] = 0x80; // broadcast source outside GRF 0..127
		assert(check() != Policy::Success);
		memcpy(program, kV68FragmentAnd, sizeof(kV68FragmentAnd));
		program[6] |= 0xf8; // destination subregister extends region
		assert(check() != Policy::Success);
		memcpy(program, kV68FragmentAnd, sizeof(kV68FragmentAnd));
		program[8] |= 0xf8; // broadcast source subregister changes
		assert(check() != Policy::Success);
		memcpy(program, kV68FragmentAnd, sizeof(kV68FragmentAnd));
		program[6] |= 2; // destination stride widens
		assert(check() != Policy::Success);
		memcpy(program, kV68FragmentAnd, sizeof(kV68FragmentAnd));
		program[8] |= 1; // source ceases to broadcast
		assert(check() != Policy::Success);
		memcpy(program, kV68FragmentAnd, sizeof(kV68FragmentAnd));
		program[3] &= ~uint8_t(0x80); // unproven execution mask
		assert(check() != Policy::Success);
		memcpy(program, kV68FragmentAnd, sizeof(kV68FragmentAnd));
		program[10] |= 1; // indirect source address
		assert(check() != Policy::Success);
	}
	{
		// R7 used the same ANV binary and RM001 SPIR-V as R8. Its retained
		// presentation VS exercises SIMD8 integer SHL/AND and vertex MAD.
		// V67's first rejected vertex instruction at 0x300000340 + 144
		// matches byte-for-byte; the rest of V67's shader was not retained.
		static const uint8_t kV67RejectedShl[16] = {
			0x69, 0x07, 0x03, 0x00, 0x60, 0x86, 0x05, 0x02,
			0x05, 0x00, 0x46, 0x02, 0x01, 0x00, 0x00, 0x00};
		assert(memcmp(kN100R7PresentVertex + 144, kV67RejectedShl,
			sizeof(kV67RejectedShl)) == 0);
		Policy::Analysis effects = {};
		assert(Policy::AnalyzeVertex(kN100R7PresentVertex,
			sizeof(kN100R7PresentVertex), effects) == Policy::Success);
		assert(effects.urbWriteCount == 2 && effects.urbEotWriteCount == 1);
		uint8_t changedR7[sizeof(kN100R7PresentVertex)];
		const auto checkR7 = [&]() {
			Policy::Analysis changedEffects = {};
			return Policy::AnalyzeVertex(changedR7, sizeof(changedR7), changedEffects);
		};
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[144 + 12] = 2; // integer SHL immediate remains local
		assert(checkR7() == Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[240 + 8] ^= 1; // ternary source0 immediate varies
		changedR7[240 + 7] = 11; // ternary destination remains a GRF
		assert(checkR7() == Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[144 + 10] |= 1; // indirect operand
		assert(checkR7() != Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[144 + 7] = 0x80; // SHL destination outside GRF 0..127
		assert(checkR7() != Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[144 + 9] = 0x80; // SHL source outside GRF 0..127
		assert(checkR7() != Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[144 + 6] |= 0xf8; // nonzero destination subregister
		assert(checkR7() != Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[144 + 8] |= 0xf8; // source region crosses the GRF
		assert(checkR7() != Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[144 + 6] |= 2; // destination stride is not one
		assert(checkR7() != Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[144 + 10] |= 0x10; // source vertical stride changes
		assert(checkR7() != Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[160 + 4] = (changedR7[160 + 4] & 0x0f) | 0xa0; // float AND
		assert(checkR7() != Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[160 + 9] = 0x80; // AND source outside GRF 0..127
		assert(checkR7() != Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[240 + 14] &= ~uint8_t(4); // ternary source2 is no longer GRF
		assert(checkR7() != Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[240 + 12] &= ~uint8_t(4); // source1 becomes an ARF
		assert(checkR7() != Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[240 + 6] &= ~uint8_t(4); // destination becomes an ARF
		assert(checkR7() != Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[240 + 7] = 0x80; // destination register exceeds GRF 127
		assert(checkR7() != Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[240 + 15] = 0x80; // source2 register exceeds GRF 127
		assert(checkR7() != Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[240 + 13] = 0x80; // source1 register exceeds GRF 127
		assert(checkR7() != Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[240 + 6] |= 1; // MAD destination stride widens
		assert(checkR7() != Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[240 + 11] &= ~uint8_t(8); // MAD source1 vertical stride changes
		assert(checkR7() != Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[240 + 14] |= 1; // MAD source2 no longer broadcasts
		assert(checkR7() != Policy::Success);
		memcpy(changedR7, kN100R7PresentVertex, sizeof(changedR7));
		changedR7[240 + 14] |= 8; // MAD source2 subregister changes
		assert(checkR7() != Policy::Success);
	}
	{
		Policy::Analysis effects = {};
		assert(Policy::AnalyzeVertex(kN100V62SceneVertex, sizeof(kN100V62SceneVertex), effects)
			== Policy::Success);
	}
	{
		Policy::Analysis effects = {};
		assert(Policy::AnalyzeVertex(kN100V62PresentVertex, sizeof(kN100V62PresentVertex), effects)
			== Policy::Success);
		assert(effects.urbWriteCount == 2 && effects.urbEotWriteCount == 1);
	}
	{
		Policy::Analysis effects = {};
		assert(Policy::Analyze(kN100V62SceneFragment, sizeof(kN100V62SceneFragment), effects)
			== Policy::Success);
	}
	{
		Policy::Analysis effects = {};
		assert(Policy::Analyze(kN100V62PresentFragment, sizeof(kN100V62PresentFragment), effects)
			== Policy::Success);
	}
	{
		Policy::Analysis effects = {};
		assert(Policy::Analyze(kN100V62ClearFragment, sizeof(kN100V62ClearFragment), effects)
			== Policy::Success);
	}
	{
		Policy::Analysis effects = {};
		assert(Policy::Analyze(kN100V62CopyFragment, sizeof(kN100V62CopyFragment), effects)
			== Policy::Success);
	}
	uint8_t changed[sizeof(kN100V62PresentVertex)];
	const auto analyzeChanged = [&]() {
		Policy::Analysis effects = {};
		return Policy::AnalyzeVertex(changed, sizeof(changed), effects);
	};
	// Pure ALU immediates may vary across applications without changing effects.
	memcpy(changed, kN100V62PresentVertex, sizeof(changed));
	changed[144 + 12] = 3;
	assert(analyzeChanged() == Policy::Success);
	memcpy(changed, kN100V62PresentVertex, sizeof(changed));
	changed[208 + 12] ^= 1;
	assert(analyzeChanged() == Policy::Success);
	memcpy(changed, kN100V62PresentVertex, sizeof(changed));
	changed[240 + 12] ^= 1;
	assert(analyzeChanged() == Policy::Success);
	// The predicate must be local and proven, with direct register operands.
	memcpy(changed, kN100V62PresentVertex, sizeof(changed));
	changed[208 + 3] &= ~uint8_t(1);
	assert(analyzeChanged() != Policy::Success);
	memcpy(changed, kN100V62PresentVertex, sizeof(changed));
	changed[208 + 2] = (changed[208 + 2] & ~uint8_t(0xc0)) | 0x80;
	assert(analyzeChanged() != Policy::Success);
	memcpy(changed, kN100V62PresentVertex, sizeof(changed));
	changed[208 + 10] |= 1;
	assert(analyzeChanged() != Policy::Success);
	memcpy(changed, kN100V62PresentVertex, sizeof(changed));
	changed[176 + 11] = (changed[176 + 11] & 0x0f) | 0x70;
	assert(analyzeChanged() != Policy::Success);
	memcpy(changed, kN100V62PresentVertex, sizeof(changed));
	changed[144 + 10] |= 1;
	assert(analyzeChanged() != Policy::Success);
	return 0;
}
