// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include <IntelN100Gen12DepthAttachment.h>

using Depth = IntelN100Gen12DepthAttachment;

static const uint64_t kAllocation = UINT64_C(0xeffefbe00000);
static const size_t kFootprint = 512 * 384 * 4;

struct Binding {
	Depth::OwnerRange range;
	bool writable;
	unsigned resolveCount;
};

static bool
Resolve(void* context, uint64_t address, size_t bytes, Depth::OwnerRange& range)
{
	Binding& binding = *static_cast<Binding*>(context);
	++binding.resolveCount;
	assert(address >= kAllocation);
	assert(bytes == kFootprint);
	range = binding.range;
	return binding.writable;
}

static void
Exercise(const char* batch, size_t accessDword, uint64_t address,
	Depth::Compare comparison)
{
	FILE* stream = fopen(batch, "rb");
	assert(stream != NULL);
	uint32_t words[1300];
	const size_t count = fread(words, sizeof(uint32_t), 1300, stream);
	assert(ferror(stream) == 0 && feof(stream));
	assert(fclose(stream) == 0);
	assert(count > accessDword + 4);

	using Analyzer = IntelN100Gen12RenderStreamAnalyzer;
	static Analyzer::Workspace workspace;
	static Analyzer::StagedDrawAnalysis temporary;
	Analyzer::DepthClearPrefix prefix;
	Analyzer::BatchView view = {0x100000, words, count * 4};
	const auto check = [](void*, uint64_t base, size_t size) {
		return base && size && base < (1ull << 48) && size <= (1ull << 48) - base;
	};
	assert(Analyzer::InspectDepthClearPrefix(view, check, nullptr, workspace, temporary,
		nullptr, Analyzer::RenderStageState::kBtpAlignment32Byte, 0xeffeffffe100ull, prefix)
			== Analyzer::Success);
	assert(prefix.setup == 211 && prefix.primitive == 241 && prefix.flush == 248
		&& prefix.next == 254 && prefix.transition.pair.depth.base == address
		&& prefix.transition.pair.depth.bytes == kFootprint
		&& !prefix.transition.pair.stencil.bytes && !temporary.count);

	Depth::Access access;
	assert(Depth::DecodeAccess(words + 95, count - 95, access));
	assert(access.write && !access.test && access.compare == Depth::kAlways);
	assert(Depth::DecodeAccess(words + accessDword, count - accessDword,
		access));
	assert(access.write && access.test && access.compare == comparison);
	assert(!Depth::DecodeAccess(words + accessDword, 3, access));
	assert(!access.write && !access.test);
	uint32_t control[4];
	memcpy(control, words + accessDword, sizeof(control));
	control[0] |= 1u << 12;
	assert(!Depth::DecodeAccess(control, 4, access));
	control[0] = words[accessDword];
	control[1] |= 1u << 3;
	assert(!Depth::DecodeAccess(control, 4, access));

	const size_t packets[] = {211, 464};
	for (size_t packet : packets) {
		Depth::Attachment attachment;
		assert(Depth::DecodeSetup(words + packet, count - packet, attachment));
		assert(attachment.width == 512 && attachment.height == 384);
		assert(attachment.rowPitch == 2048 && attachment.base == address);
		assert(attachment.bytes == kFootprint);
		assert(!Depth::DecodeSetup(words + packet, Depth::kSetupDwords - 1,
			attachment));
		assert(attachment.bytes == 0);

		Binding binding = {{26, true, kAllocation, 64 * 1024 * 1024,
			address, kFootprint, address - kAllocation}, true, 0};
		Depth::Attachment proof;
		assert(Depth::Capture(words + packet, count - packet, Resolve, &binding, proof));
		assert(binding.resolveCount == 1 && proof.owner.handle == 26);
		assert(proof.owner.offset == address - kAllocation);

		const Depth::OwnerRange adjacent = {26, true, kAllocation,
			64 * 1024 * 1024, address + kFootprint, 4096,
			address + kFootprint - kAllocation};
		assert(!Depth::Overlaps(proof.owner, adjacent));
		Depth::OwnerRange alias = adjacent;
		alias.requestedAddress = address + kFootprint - 4096;
		alias.offset -= 4096;
		assert(Depth::Overlaps(proof.owner, alias));

		uint32_t patched[Depth::kSetupDwords];
		memcpy(patched, words + packet, sizeof(patched));
		const uint64_t ownerGpu = UINT64_C(0x123400000);
		assert(!Depth::Relocate(patched, Depth::kSetupDwords, proof,
			ownerGpu + 4096, kFootprint));
		assert(!Depth::Relocate(patched, Depth::kSetupDwords, proof,
			ownerGpu, kFootprint - 4096));
		assert(!Depth::Relocate(patched, Depth::kSetupDwords, proof,
			(UINT64_C(1) << 48) - 65536, kFootprint));
		assert(memcmp(patched, words + packet, sizeof(patched)) == 0);
		assert(Depth::Relocate(patched, Depth::kSetupDwords, proof,
			ownerGpu, kFootprint));
		assert(Depth::DecodeSetup(patched, Depth::kSetupDwords, attachment));
		assert(attachment.base == ownerGpu && attachment.bytes == kFootprint);
		for (size_t i = 0; i < Depth::kSetupDwords; ++i) {
			if (i != 2 && i != 3)
				assert(patched[i] == words[packet + i]);
		}
		assert(!Depth::Relocate(patched, Depth::kSetupDwords, proof,
			ownerGpu, kFootprint));

		binding.writable = false;
		assert(!Depth::Capture(words + packet, count - packet, Resolve, &binding, proof));
		assert(proof.owner.handle == 0);
		binding.writable = true;
		binding.range.clientOwned = false;
		assert(!Depth::Capture(words + packet, count - packet, Resolve, &binding, proof));
		binding.range.clientOwned = true;
		binding.range.allocationBytes = binding.range.offset + kFootprint - 4096;
		assert(!Depth::Capture(words + packet, count - packet, Resolve, &binding, proof));

		struct Mutation {
			size_t dword;
			uint32_t flags;
		};
		const Mutation mutations[] = {
			{1, 1u << 19}, {1, 1u << 21}, {1, 1u << 22}, {1, 1u << 28},
			{2, 4096}, {3, 1u << 20}, {4, 2}, {5, 1u << 8}, {6, 1u << 30},
			{7, 1}, {9, 1u << 28}, {10, 65536}, {17, 1u << 20},
			{18, 65536}, {22, 0x3f800000}, {23, 1}
		};
		for (const auto& mutation : mutations) {
			memcpy(patched, words + packet, sizeof(patched));
			patched[mutation.dword] ^= mutation.flags;
			assert(!Depth::DecodeSetup(patched, Depth::kSetupDwords, attachment));
			assert(attachment.bytes == 0);
		}
	}
}

int
main(int argc, char** argv)
{
	assert(argc == 3);
	Exercise(argv[1], 646, UINT64_C(0xeffefbec0000), Depth::kLess);
	Exercise(argv[2], 655, UINT64_C(0xeffefbee0000), Depth::kGreaterOrEqual);
	puts("RM003/RM006 depth capture and relocation controls passed");
	return 0;
}
