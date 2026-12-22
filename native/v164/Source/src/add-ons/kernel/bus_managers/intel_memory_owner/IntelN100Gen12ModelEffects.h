// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12ShaderEffectPolicy.h"

// Diagnostic only. Caller must prove SIMD8 dispatch, perspective barycentrics
// in r2:r3, planes starting at r4, flat integer at r8.3, the normalized
// sampler/view and color attachment. No authorization for arbitrary IF.
class IntelN100Gen12ModelEffects {
	using Policy = IntelN100Gen12ShaderEffectPolicy;
public:
	struct Report {
		Policy::PixelSample conditional;
		unsigned colorBinding;
	};

	static bool Inspect(const uint8_t* code, size_t bytes, Report& out)
	{
		out = {};
		// One scheduled, uncompressed SIMD8 interpolation block, a
		// forward-only conditional and a common two-instruction epilogue.
		if (!code || bytes != 26 * 16)
			return false;
		auto at = [&](unsigned i) { return code + 16 * i; };
		// Both paths start with raw color in the four EOT registers.
		// MADs produce r0,r1,acc1,acc0. MAC consumes acc0 implicitly.
		for (unsigned i = 0; i < 4; ++i) {
			const unsigned tmp = i < 2 ? i : 35 - i;
			if (!StartPlane(at(i), i, tmp, i >= 2)
				|| !FinishPlane(at(5 + i), i, tmp, i >= 2, 124 + i, i < 2 ? 5 : 4))
				return false;
		}
		// cmp.ne.d f0.0, flat textured, 0. No intervening flag writes.
		if (!Fields(at(4), 0x00030070, 0x00018660, 0x26000864, 0))
			return false;
		const unsigned distance = unsigned(at(23) - at(9));
		if (!Fields(at(9), 0x01030022, 0xc000, distance, distance)
			|| !Fields(at(23), 0x00030025, 0x4000, 0, 16))
			return false;

		// U,V reuse only dead planes. Both are live until the sample wait.
		const uint8_t* send = at(18);
		const unsigned u = send[9], v = send[13], response = send[7];
		if (u != 5 || v < 9 || v >= 124 || response < 6 || response > 120
			|| (v >= response && v < response + 4)
			|| !StartPlane(at(10), 4, 4, false)
			|| !StartPlane(at(11), 5, 32, true)
			|| !FinishPlane(at(16), 4, 4, false, u, 6)
			|| !FinishPlane(at(17), 5, 32, true, v, 0))
			return false;

		// Ordinary, headerless SIMD8 SAMPLE with distance 1 and SBID.
		// Constrain the split length, payload files, response width and
		// descriptor in addition to the common scanner's resource checks.
		const unsigned token = send[1] & 15;
		Policy::Analysis sample;
		if (Policy::Analyze(send, 16, sample) != Policy::Success
			|| sample.samplerSendCount != 1 || sample.samplerIndexMaskByBindingTable[2] != 1
			|| !Fields(send, 0x00039031 | token << 8, 0x00240000 | response << 24,
				0x2004000c | u << 8, 0x0080000c | v << 8))
			return false;

		// All four saturates precede SAMPLE. Keep their values distinct
		// and disjoint from both payloads, response and the EOT registers.
		// The first MUL waits for the entire response with distance 6.
		bool used[128] = {};
		for (unsigned i = 0; i < 4; ++i) {
			const bool acc = i == 3;
			const unsigned reg = at(12 + i)[7];
			if (acc ? reg != 33 : (reg < 9 || reg >= 124 || used[reg]
					|| reg == v || (reg >= response && reg < response + 4)))
				return false;
			if (!acc)
				used[reg] = true;
			const unsigned color = 124 + i;
			const unsigned value = (reg << 8) | (acc ? 1u : 5u);
			if (!Fields(at(12 + i), 0x00030761, 0x0aa4 | value << 16,
					0x00460005 | color << 8, 0))
				return false;
			const unsigned wait = i == 0 ? 0xe0 | token : i == 3 ? 0 : 6;
			const unsigned texel = 5 | ((response + i) << 8);
			if (!Fields(at(19 + i), 0x00030041 | wait << 8, 0x00050aa0 | color << 24,
					0x0a460000 | (acc ? value : texel), 0x00460000 | (acc ? texel : value)))
				return false;
		}
		Policy::Analysis color;
		if (!Fields(at(24), 0x80040261, 0x20014aa0, 0, 0)
			|| !Fields(at(25), 0x00030132, 4, 0x58007c24, 0x00c40000)
			|| Policy::Analyze(at(25), 16, color) != Policy::Success
			|| color.renderTargetWriteCount != 1 || color.renderTargetBindingMask != 1)
			return false;
		out = {{2, 0, u, v, response, token, 1}, 0};
		return true;
	}

private:
	static bool Fields(const uint8_t* p, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
	{
		uint32_t words[4];
		memcpy(words, p, sizeof(words));
		return words[0] == a && words[1] == b && words[2] == c && words[3] == d;
	}

	// Each plane occupies four scalar slots. Evaluate origin + dy*r3
	// followed by dx*r2. The fourth slot of each group is the origin.
	static unsigned Plane(unsigned channel)
	{
		return 0x404 + channel * 0x80;
	}

	static bool StartPlane(const uint8_t* p, unsigned channel, unsigned tmp, bool acc)
	{
		const unsigned dst = (tmp << 8) | (acc ? 0u : 4u);
		return Fields(p, 0x0003005b, 0x02a0 | dst << 16,
			0x02020000 | (Plane(channel) + 0x60), 0x03050000 | (Plane(channel) + 0x20));
	}

	static bool FinishPlane(const uint8_t* p, unsigned channel, unsigned tmp,
		bool acc, unsigned dst, unsigned distance)
	{
		if (acc && tmp == 32)
			return Fields(p, 0x00030048, 0x00050aa0 | dst << 24,
				0x0a000000 | Plane(channel), 0x00460205);
		const unsigned src = (tmp << 8) | (acc ? 1u : 5u);
		return Fields(p, 0x0003005b | distance << 8, 0x00040aa8 | dst << 24,
			0x02020000 | src, 0x02050000 | Plane(channel));
	}
};
