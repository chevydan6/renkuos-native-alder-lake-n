// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100Gen12ComputeImage.h"
#include "IntelN100Gen12ComputeShader.h"
#include "IntelN100Gen12ComputeStream.h"
#include "IntelN100Gen12OwnerSnapshot.h"

// A single direct GFX120 walker with one register of cross-thread data,
// one metadata view, one read-only SSBO and one writable SSBO.
class IntelN100Gen12ComputePlan {
public:
	using Vm = IntelN100ClientVm;
	using Payload = IntelN100Gen12ComputeImage<Vm, 2>;
	using Shader = IntelN100Gen12ComputeShader;
	using Stream = IntelN100Gen12ComputeStream;
	using Media = Stream::Media;
	using Snapshot = IntelN100Gen12OwnerSnapshot;
	enum { Command, Surface, Dynamic, Instruction, Scratch, Input, Output, Count };
	Snapshot::PlannedSpan spans[Count] = {};
	size_t spanCount = 0, imageBytes = 0, imageMappingBytes = 0;
	size_t targetGpuAlignment = 4096;
	Payload payload;

	bool Prepare(Vm& vm, uint64_t lease, const uint32_t* words, size_t bytes,
		uint64_t scratch, uint64_t commandHandle, uint64_t scratchHandle)
	{
		if (spanCount || bytes % 4 || !Stream::Decode(words, bytes / 4, 1, fStream)
			|| fStream.postSyncAddress != scratch || fStream.constants.bytes != sizeof(fConstants))
			return false;
		const uint64_t limit = UINT64_C(1) << 48;
		auto read = [&](uint64_t addr, void* dest, size_t length) {
			Vm::ClientRange owner = {};
			return addr && addr < limit && length <= limit - addr
				&& vm.CopyClientRangeForSnapshot(lease, addr, length, dest, owner)
				&& owner.handle != commandHandle && owner.handle != scratchHandle;
		};
		Media::Descriptor id;
		const auto& state = fStream.state;
		if (!read(fStream.descriptors.address, fId, sizeof(fId))
			|| !Media::DecodeDescriptor(fId, 8, fStream.dispatch, id)
			|| id.bindingCount != 3 || id.crossThreadBytes != 32 || id.perThreadBytes != 0
			|| fId[2] != 0x100000
			|| !read(fStream.constants.address, fConstants, sizeof(fConstants))
			|| id.kernelOffset > (uint64_t(state.instructionSizeUnits) << 12) - sizeof(fCode)
			|| !read(state.instruction.address + id.kernelOffset, fCode, sizeof(fCode))
			|| !Shader::InspectBindings(fCode, sizeof(fCode), fBindings))
			return false;
		const unsigned indices[] = {fBindings.metadata, fBindings.input, fBindings.output};
		uint32_t table[3];
		if (!read(state.surfaceState.address + id.bindingOffset, table, sizeof(table)))
			return false;

		Shader::Resources resources = {};
		resources.constants = fConstants;
		resources.constantBytes = sizeof(fConstants);
		uint64_t address[3], extent[3];
		for (unsigned i = 0; i < 3; ++i) {
			const unsigned bti = indices[i];
			if (bti >= id.bindingCount || (table[bti] & 63)
				|| !read(state.surfaceState.address + table[bti], fViews[i], sizeof(fViews[i]))
				|| !Raw(fViews[i], i == 0, address[i], extent[i]))
				return false;
			resources.bindingBytes[bti] = extent[i];
		}
		if (extent[0] != sizeof(fMetadata) || !read(address[0], fMetadata, sizeof(fMetadata)))
			return false;
		resources.lengthRead = fMetadata + 12;
		resources.lengthReadBytes = 16;
		Shader::Proof proof;
		if (!Shader::Validate(fCode, sizeof(fCode), fStream.dispatch.walker,
				resources, 4096, proof))
			return false;

		const Payload::Access accesses[] = {{address[1], extent[1], false},
			{address[2], extent[2], true}};
		for (const auto& access : accesses) {
			Vm::ClientRange resolved = {};
			if (!vm.ResolveClientRangeForSnapshot(lease, access.address, access.bytes,
					access.writes, resolved)
				|| resolved.handle == commandHandle || resolved.handle == scratchHandle
				|| (access.address < address[0] + extent[0]
					&& address[0] < access.address + access.bytes))
				return false;
		}
		if (!payload.Plan(vm, lease, accesses, 2, 2 * 65536))
			return false;
		Add(Snapshot::kCommand, bytes, false);
		Add(Snapshot::kSurfaceState, 4096, false);
		Add(Snapshot::kDynamicState, 4096, false);
		// The unused bindless heap gets its own zero page.
		Add(Snapshot::kInstructionHeap, 8192, false);
		Add(Snapshot::kPostSyncScratch, 8, true);
		Add(Snapshot::kRawBufferRead, payload.SpanAt(0)->mappingBytes, false);
		Add(Snapshot::kRenderTarget, payload.SpanAt(1)->mappingBytes, true);
		return true;
	}

	bool Build(const uint32_t* words, uint8_t* base, uint64_t gpu, size_t capacity)
	{
		if (!base || spanCount != Count || capacity != imageMappingBytes
			|| !gpu || gpu >= (UINT64_C(1) << 48) || capacity > (UINT64_C(1) << 48) - gpu)
			return false;
		auto va = [&](unsigned i) { return gpu + spans[i].imageOffset; };
		auto cpu = [&](unsigned i) { return base + spans[i].imageOffset; };
		memset(base, 0, capacity);
		const Stream::Image image = {{va(Dynamic), 4096}, {va(Instruction), 4096},
			{va(Surface), 4096}, {va(Instruction) + 4096, 4096}, {va(Scratch), 4096}, 0, 64};
		if (!Stream::Relocate(words, spans[Command].logicalBytes / 4, 1, image,
				reinterpret_cast<uint32_t*>(base), spans[Command].mappingBytes / 4)
			|| !payload.Capture(cpu(Input), payload.MappingBytes()))
			return false;
		uint64_t addresses[3] = {va(Dynamic) + 128};
		if (!payload.RelocatedAddress(0, va(Input), addresses[1])
			|| !payload.RelocatedAddress(1, va(Input), addresses[2]))
			return false;
		uint32_t* table = reinterpret_cast<uint32_t*>(cpu(Surface));
		const unsigned indices[] = {fBindings.metadata, fBindings.input, fBindings.output};
		for (unsigned i = 0; i < 3; ++i) {
			table[indices[i]] = (i + 1) * 64;
			auto& view = fViews[i];
			view[8] = uint32_t(addresses[i]);
			view[9] = uint32_t(addresses[i] >> 32) | (addresses[i] >> 47 ? 0xffff0000 : 0);
			uint64_t check, length;
			if (!Raw(view, i == 0, check, length) || check != addresses[i])
				return false;
			memcpy(cpu(Surface) + table[indices[i]], view, sizeof(view));
		}
		fId[0] = fId[1] = 0;
		fId[4] &= 31;
		memcpy(cpu(Dynamic), fId, sizeof(fId));
		memcpy(cpu(Dynamic) + 64, fConstants, sizeof(fConstants));
		memcpy(cpu(Dynamic) + 128, fMetadata, sizeof(fMetadata));
		memcpy(cpu(Instruction), fCode, sizeof(fCode));
		return true;
	}

private:
	static bool Raw(const uint32_t (&v)[16], bool metadata, uint64_t& address, uint64_t& bytes)
	{
		// GFX120 RAW buffer views use 7 width bits followed by 14 height
		// bits for these bounded, single-depth ranges.
		const uint64_t raw = uint64_t(v[9]) << 32 | v[8];
		address = raw & ((UINT64_C(1) << 48) - 1);
		bytes = ((v[2] & 127) | ((v[2] >> 16) << 7)) + 1;
		return v[0] == 0x87fd4000 && v[1] == (metadata ? 0x60000000u : 0x04000000u)
			&& !(v[2] & 0xc000ff80) && !v[3] && !v[4] && !v[5] && !v[6] && !v[7]
			&& !v[10] && v[11] == bytes && !v[12] && !v[13] && !v[14] && !v[15]
			&& (raw >> 47) == (address >> 47 ? 0x1ffffu : 0u)
			&& address && !(address & 3) && bytes <= 65536
			&& bytes <= (UINT64_C(1) << 48) - address;
	}

	void Add(Snapshot::ResourceKind kind, size_t bytes, bool write)
	{
		auto& span = spans[spanCount++];
		span.imageOffset = imageMappingBytes;
		span.logicalBytes = bytes;
		span.mappingBytes = (bytes + 4095) & ~size_t(4095);
		span.gpuWrites = write;
		span.kind = kind;
		imageBytes = imageMappingBytes + bytes;
		imageMappingBytes += span.mappingBytes;
	}

	Stream::Stream fStream = {};
	Shader::Bindings fBindings = {};
	uint8_t fCode[1024], fConstants[64], fMetadata[64];
	uint32_t fId[8], fViews[3][16];
};
