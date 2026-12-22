// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_PUSH_CONSTANT_POLICY_H
#define INTEL_N100_GEN12_PUSH_CONSTANT_POLICY_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Bounded proof for the captured Gen12 VS/PS shared 32-byte push-constant
// input. It authorizes no command publication or GPU execution by itself.
class IntelN100Gen12PushConstantPolicy {
public:
	static const size_t kPacketDwords = 11;
	static const size_t kBytes = 32;
	static const size_t kStageLimitUnits = 64;
	static const size_t kMaxBytes = 2 * kStageLimitUnits * kBytes;
	static const size_t kSlotCount = 4;
	static const uint8_t kMocs = 4;
	enum Stage { Vertex, Pixel };
	struct Range {
		uint64_t address;
		size_t bytes;
	};
	struct Packet {
		Stage stage;
		Range ranges[kSlotCount];
		uint64_t externalHandles[kSlotCount];
	};
	struct Snapshot {
		size_t size;
		uint8_t bytes[kMaxBytes];
		size_t offsets[2][kSlotCount];
		Range source[2][kSlotCount];
	};
	typedef bool (*CopyOwnedRange)(void*, uint64_t, size_t, void*);
	// The private two-pass arena may resolve a full constant interval against
	// its live client VM. Re-analysis of relocated owner commands always uses
	// the strict dynamic-heap form.
	struct ExternalSourceResolver {
		uint64_t (*resolve)(void*, uint64_t, size_t);
		void* context;
	};

	static bool IsInside(uint64_t base, uint64_t capacity, uint64_t address, size_t bytes)
	{
		return address >= base && address - base <= capacity
			&& bytes <= capacity - (address - base);
	}

	// Relocated slot 3 packets must decode without an external resolver.
	static bool MatchSlot3(const uint32_t* words, size_t count, size_t addressWord,
		uint64_t base, uint64_t bytes, Stage stage, uint64_t address, size_t size)
	{
		if (!words || addressWord < 9 || addressWord >= count || count - addressWord < 2)
			return false;
		Packet packet;
		return Decode(words + addressWord - 9, count - addressWord + 9, kMocs, base, bytes, packet)
			&& packet.stage == stage && !packet.ranges[0].bytes
			&& !packet.ranges[1].bytes && !packet.ranges[2].bytes
			&& packet.ranges[3].address == address && packet.ranges[3].bytes == size;
	}

	static bool Decode(const uint32_t* words, size_t available,
		uint8_t permittedMocs, uint64_t stateBase, uint64_t stateBytes,
		Packet& output, const ExternalSourceResolver* external = NULL)
	{
		output = {};
		if (words == NULL || available < kPacketDwords
			|| !ValidRange(stateBase, stateBytes))
			return false;
		const uint32_t header = words[0] & ~UINT32_C(0x7f00);
		if ((header != UINT32_C(0x78150009)
			&& header != UINT32_C(0x78170009))
			|| permittedMocs != kMocs
			|| ((words[0] >> 8) & 0x7f) != kMocs)
			return false;

		Packet candidate = {};
		candidate.stage = header == UINT32_C(0x78150009) ? Vertex : Pixel;
		size_t totalUnits = 0;
		for (size_t slot = 0; slot < kSlotCount; ++slot) {
			const uint32_t length = (words[1 + slot / 2]
				>> (16 * (slot % 2))) & 0xffff;
			const uint64_t encoded = uint64_t(words[3 + 2 * slot])
				| (uint64_t(words[4 + 2 * slot]) << 32);
			if (length == 0) {
				if (encoded != 0)
					return false;
				continue;
			}
			if (length > kStageLimitUnits - totalUnits)
				return false;
			totalUnits += length;
			const uint64_t address = encoded & (GpuLimit() - 1);
			const size_t bytes = (size_t)length * kBytes;
			if ((encoded != address && (encoded >> 47) != UINT64_C(0x1ffff))
				|| !ValidRange(address, bytes))
				return false;
			if (!IsInside(stateBase, stateBytes, address, bytes)) {
				if ((address < stateBase + stateBytes && stateBase < address + bytes)
					|| external == NULL || external->resolve == NULL)
					return false;
				candidate.externalHandles[slot] = external->resolve(
					external->context, address, bytes);
				if (candidate.externalHandles[slot] == 0)
					return false;
			}
			candidate.ranges[slot] = {address, bytes};
		}
		if (totalUnits == 0)
			return false;
		output = candidate;
		return true;
	}

	static bool Capture(const Packet* const (&packets)[2], CopyOwnedRange copy,
		void* lease, Snapshot& output)
	{
		output = {};
		if (packets[0] == NULL || packets[1] == NULL || copy == NULL || lease == NULL)
			return false;
		Snapshot candidate = {};
		Range copied[2 * kSlotCount] = {};
		size_t offsets[2 * kSlotCount] = {};
		size_t unique = 0;
		for (size_t stage = 0; stage < 2; ++stage) {
			const Packet& packet = *packets[stage];
			if (packet.stage != Stage(stage))
				return false;
			size_t totalUnits = 0;
			for (size_t slot = 0; slot < kSlotCount; ++slot) {
				const Range source = packet.ranges[slot];
				if (source.bytes == 0) {
					if (source.address != 0)
						return false;
					continue;
				}
				if (!ValidRange(source.address, source.bytes)
					|| (source.bytes % kBytes) != 0
					|| source.bytes / kBytes > kStageLimitUnits - totalUnits)
					return false;
				totalUnits += source.bytes / kBytes;
				size_t existing = 0;
				for (; existing < unique; ++existing) {
					const Range other = copied[existing];
					if (source.address == other.address && source.bytes == other.bytes)
						break;
					if (source.address < other.address + other.bytes
						&& other.address < source.address + source.bytes)
						return false;
				}
				if (existing == unique) {
					if (source.bytes > kMaxBytes - candidate.size
						|| !copy(lease, source.address, source.bytes,
							candidate.bytes + candidate.size))
						return false;
					copied[unique] = source;
					offsets[unique++] = candidate.size;
					candidate.size += source.bytes;
				}
				candidate.offsets[stage][slot] = offsets[existing];
				candidate.source[stage][slot] = source;
			}
			if (totalUnits == 0)
				return false;
		}
		if (candidate.size == 0)
			return false;
		output = candidate;
		return true;
	}

	static bool Relocate(uint32_t* words, size_t available,
		const Packet& original, uint8_t permittedMocs, uint64_t sourceBase, uint64_t sourceBytes,
		const Snapshot& snapshot, uint64_t ownerBase, uint64_t ownerBytes)
	{
		Packet current = {};
		if (words == NULL || original.stage > Pixel
			|| !Decode(words, available, permittedMocs, sourceBase, sourceBytes, current)
			|| current.stage != original.stage || !ValidRange(ownerBase, ownerBytes)
			|| snapshot.size == 0 || snapshot.size > kMaxBytes
			|| snapshot.size > ownerBytes)
			return false;
		for (size_t slot = 0; slot < kSlotCount; ++slot) {
			const Range source = original.ranges[slot];
			if (current.ranges[slot].address != source.address
				|| current.ranges[slot].bytes != source.bytes
				|| snapshot.source[original.stage][slot].address != source.address
				|| snapshot.source[original.stage][slot].bytes != source.bytes)
				return false;
		}
		uint32_t relocated[kPacketDwords];
		memcpy(relocated, words, sizeof(relocated));
		for (size_t slot = 0; slot < kSlotCount; ++slot) {
			const Range source = original.ranges[slot];
			if (source.bytes == 0)
				continue;
			const size_t offset = snapshot.offsets[original.stage][slot];
			if (offset > snapshot.size || source.bytes > snapshot.size - offset
				|| (offset & 31) != 0 || offset > ownerBytes
				|| source.bytes > ownerBytes - offset
				|| ownerBase > GpuLimit() - offset
				|| !ValidRange(ownerBase + offset, source.bytes))
				return false;
			const uint64_t address = ownerBase + offset;
			relocated[3 + 2 * slot] = (uint32_t)address;
			relocated[4 + 2 * slot] = (uint32_t)(address >> 32);
		}
		Packet copied = {};
		if (!Decode(relocated, kPacketDwords, permittedMocs, ownerBase, ownerBytes, copied)
			|| copied.stage != original.stage)
			return false;
		for (size_t slot = 0; slot < kSlotCount; ++slot) {
			const Range source = original.ranges[slot];
			const size_t offset = snapshot.offsets[original.stage][slot];
			const uint64_t expected = source.bytes == 0 ? 0 : ownerBase + offset;
			if (copied.ranges[slot].address != expected
				|| copied.ranges[slot].bytes != source.bytes)
				return false;
		}
		memcpy(words, relocated, sizeof(relocated));
		return true;
	}

private:
	static constexpr uint64_t GpuLimit() { return UINT64_C(1) << 48; }
	static bool ValidRange(uint64_t address, uint64_t bytes)
	{
		return address != 0 && address < GpuLimit() && (address & 31) == 0
			&& bytes != 0 && bytes <= GpuLimit() - address;
	}
};

#endif
