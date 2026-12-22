// SPDX-License-Identifier: MIT
// Bounded SHA-256 for owner-side shader evidence. This is diagnostic metadata;
// it does not authorize shader use or replace the existing copied-image checks.
#ifndef INTEL_N100_SHADER_DIGEST_H
#define INTEL_N100_SHADER_DIGEST_H

#include <stddef.h>
#include <stdint.h>

namespace IntelN100ShaderDigest {

static const size_t kMaximumInputBytes = 64 * 1024;

static inline uint32_t
RotateRight(uint32_t value, unsigned bits)
{
	return (value >> bits) | (value << (32 - bits));
}

static inline bool
Sha256(const void* data, size_t size, uint8_t digest[32])
{
	static const uint32_t k[64] = {
		0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
		0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
		0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
		0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
		0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
		0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
		0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
		0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
	};
	if (digest == NULL || size > kMaximumInputBytes || (data == NULL && size != 0))
		return false;
	uint32_t h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
		0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
	const uint8_t* input = static_cast<const uint8_t*>(data);
	const size_t fullBlocks = size / 64;
	const size_t finalBytes = size % 64;
	const size_t finalBlocks = finalBytes < 56 ? 1 : 2;
	for (size_t blockIndex = 0; blockIndex < fullBlocks + finalBlocks; ++blockIndex) {
		uint8_t block[64] = {};
		if (blockIndex < fullBlocks) {
			for (size_t i = 0; i < 64; ++i)
				block[i] = input[blockIndex * 64 + i];
		} else {
			const size_t offset = fullBlocks * 64;
			if (blockIndex == fullBlocks) {
				for (size_t i = 0; i < finalBytes; ++i)
					block[i] = input != NULL ? input[offset + i] : 0;
				block[finalBytes] = 0x80;
			}
			if (blockIndex == fullBlocks + finalBlocks - 1) {
				const uint64_t bitLength = uint64_t(size) * 8;
				for (unsigned i = 0; i < 8; ++i)
					block[56 + i] = uint8_t(bitLength >> (56 - i * 8));
			}
		}
		uint32_t w[64];
		for (unsigned i = 0; i < 16; ++i)
			w[i] = (uint32_t(block[i * 4]) << 24)
				| (uint32_t(block[i * 4 + 1]) << 16)
				| (uint32_t(block[i * 4 + 2]) << 8)
				| uint32_t(block[i * 4 + 3]);
		for (unsigned i = 16; i < 64; ++i) {
			const uint32_t s0 = RotateRight(w[i - 15], 7)
				^ RotateRight(w[i - 15], 18) ^ (w[i - 15] >> 3);
			const uint32_t s1 = RotateRight(w[i - 2], 17)
				^ RotateRight(w[i - 2], 19) ^ (w[i - 2] >> 10);
			w[i] = w[i - 16] + s0 + w[i - 7] + s1;
		}
		uint32_t a=h[0], b=h[1], c=h[2], d=h[3], e=h[4], f=h[5], g=h[6], x=h[7];
		for (unsigned i = 0; i < 64; ++i) {
			const uint32_t s1 = RotateRight(e, 6) ^ RotateRight(e, 11) ^ RotateRight(e, 25);
			const uint32_t ch = (e & f) ^ (~e & g);
			const uint32_t t1 = x + s1 + ch + k[i] + w[i];
			const uint32_t s0 = RotateRight(a, 2) ^ RotateRight(a, 13) ^ RotateRight(a, 22);
			const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
			const uint32_t t2 = s0 + maj;
			x=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
		}
		h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d;
		h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=x;
	}
	for (unsigned i = 0; i < 8; ++i) {
		digest[i * 4] = uint8_t(h[i] >> 24);
		digest[i * 4 + 1] = uint8_t(h[i] >> 16);
		digest[i * 4 + 2] = uint8_t(h[i] >> 8);
		digest[i * 4 + 3] = uint8_t(h[i]);
	}
	return true;
}

} // namespace IntelN100ShaderDigest

#endif
