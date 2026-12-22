// SPDX-License-Identifier: MIT
#include <assert.h>
#include <initializer_list>
#include "IntelN100Gen12TransferImage.h"
#include "intel_n100_rm001_v62_shader_fixture.h"

using Payload = IntelN100Gen12TransferPayload<4>;

struct Vm {
	enum { RootLeaseAcquired = 1 };
	struct ClientRange {
		uint64_t handle, allocationBase, allocationBytes;
		uint64_t requestedAddress, requestedBytes, offset;
		bool clientOwned;
	};

	ClientRange source = {1, 4096, 4096, 4104, 256, 8, true};
	ClientRange target = {2, 8192, 4096, 8192, 4096, 0, true};
	ClientRange intermediate = {3, 12288, 4096, 12288, 4096, 0, true};
	ClientRange output = {4, 16384, 4096, 16400, 64, 16, true};
	bool allowWrite = true;
	mutable size_t copies = 0;
	bool substitute = false;

	int RootStateFor(uint64_t token) const { return token == 9; }

	bool ResolveClientRangeForSnapshot(uint64_t, uint64_t gpu, size_t bytes,
		bool write, ClientRange& r) const
	{
		for (const auto* known : {&source, &target, &intermediate, &output}) {
			if (gpu == known->requestedAddress && bytes == known->requestedBytes) {
				r = *known;
				return !write || allowWrite;
			}
		}
		return false;
	}

	bool CopyClientBufferRangeForSnapshot(uint64_t, uint64_t handle,
		uint64_t, size_t bytes, void* out, ClientRange& r) const
	{
		for (const auto* known : {&source, &target, &intermediate, &output}) {
			if (handle == known->handle && bytes == known->requestedBytes) {
				r = *known;
				if (substitute && handle == 2)
					r.handle++;
				++copies;
				memset(out, int(handle), bytes);
				return true;
			}
		}
		return false;
	}
};

static void
CheckChain()
{
	Vm vm;
	Payload::Ranges ranges = {};
	assert(!ranges.AppendDependentCopy(0, vm.target, vm.intermediate));
	assert(ranges.Append(0, 0, vm.source, vm.target));
	assert(!ranges.AppendDependentCopy(1, vm.target, vm.source));
	assert(!ranges.AppendDependentCopy(1, vm.intermediate, vm.output));
	auto wrong = vm.target;
	wrong.requestedBytes--;
	assert(!ranges.AppendDependentCopy(1, wrong, vm.intermediate));
	wrong = vm.target;
	wrong.allocationBase += 65536;
	wrong.requestedAddress += 65536;
	assert(!ranges.AppendDependentCopy(1, wrong, vm.intermediate));
	assert(!ranges.AppendDependentCopy(1, vm.target, vm.target));
	assert(ranges.AppendDependentCopy(1, vm.target, vm.intermediate));
	assert(ranges.AppendDependentCopy(2, vm.intermediate, vm.output));

	Payload payload;
	uint8_t storage[4 * 4096] = {};
	assert(payload.Capture(vm, 9, ranges, storage, sizeof(storage)));
	assert(vm.copies == 4);
	assert(payload.Planned().SourceCount() == 1);
	assert(payload.Planned().TargetCount() == 3);
	assert(storage[8] == 1 && storage[4096] == 2 && storage[8192] == 3 && storage[12288 + 16] == 4);
	assert(storage[12288 + 15] == 0 && storage[12288 + 80] == 0);
	Payload::Binding upload, copy, readback;
	const uint64_t gpu = 0x100000;
	assert(payload.BindDraw(0, gpu, upload) && upload.target == gpu + 4096 && upload.sampled == gpu + 8);
	assert(payload.BindDraw(1, gpu, copy) && copy.sampled == upload.target
		&& copy.target == gpu + 8192);
	assert(payload.BindDraw(2, gpu, readback) && readback.sampled == copy.target
		&& readback.target == gpu + 12288 + 16);

	// Emulate the producer's write to check that the consumer uses the
	// same backing and that the readback target retains untouched bytes.
	storage[upload.target - gpu + 32] = 0x9b;
	storage[copy.target - gpu + 32] = storage[copy.sampled - gpu + 32];
	storage[readback.target - gpu] = storage[readback.sampled - gpu + 32];
	assert(storage[12288 + 16] == 0x9b && storage[12288 + 17] == 4);
}
static void
CheckChainImagePlan()
{
	using Image = IntelN100Gen12TransferImage;
	Vm vm;
	static Image::Payload::Ranges ranges;
	static Image::Payload payload;
	static Image::State state;
	IntelN100Gen12TransferVertices vertices = {};
	struct {
		uint8_t viewport[8], color[24], blend[68];
	} indirect = {};

	// Only exercise the private mapping plan here. Descriptor and shader
	// proofs for upload and dependent copies are separate from range planning.
	assert(ranges.Append(0, 0, vm.source, vm.target));
	assert(ranges.AppendDependentCopy(1, vm.target, vm.intermediate));
	assert(ranges.AppendDependentCopy(2, vm.intermediate, vm.output));
	for (size_t i = 0; i < ranges.Draws(); ++i) {
		assert(state.Append(i, vertices, indirect, kN100V62CopyFragment,
			sizeof(kN100V62CopyFragment), false));
	}
	assert(payload.Plan(vm, 9, ranges));
	Image image = {};
	assert(image.Plan(4096, state, payload, 128 * 1024));
	assert(image.spanCount == Image::Count);
	const auto& output = image.spans[Image::Target];
	assert(output.kind == Image::Snapshot::kRenderTarget && output.gpuWrites
		&& output.mappingBytes == 3 * 4096);
	const auto& input = image.spans[Image::Source];
	assert(input.kind == Image::Snapshot::kSampledImage && !input.gpuWrites
		&& input.mappingBytes == 4096);
}


int
main()
{
	Vm vm;
	Payload::Ranges ranges = {};
	assert(ranges.Append(0, 0, vm.source, vm.target));
	assert(ranges.Append(1, 1, vm.source, vm.target));
	uint8_t storage[8192] = {};
	Payload payload;
	Payload::Binding b;
	assert(payload.Plan(vm, 9, ranges));
	assert(!payload.BindDraw(0, 4096, b));
	assert(!payload.Capture(vm, 9, ranges, storage, 8191));
	assert(!payload.Capture(vm, 9, ranges, storage, sizeof(storage) + 1));
	assert(payload.Capture(vm, 9, ranges, storage, sizeof(storage)));
	assert(payload.MatchesCapture(vm, 9, storage, sizeof(storage)));
	assert(!payload.MatchesCapture(vm, 9, storage + 1, sizeof(storage)));
	assert(!payload.MatchesCapture(vm, 9, storage, sizeof(storage) - 1));
	assert(!payload.MatchesCapture(vm, 10, storage, sizeof(storage)));
	assert(!storage[7] && storage[8] == 1 && !storage[264] && storage[8191] == 2);
	assert(payload.BindDraw(0, 4096, b) && b.sampled == 4104 && b.target == 8192);
	assert(payload.BindDraw(1, 4096, b) && b.sampled == b.target && b.level == 1);
	assert(!payload.BindDraw(2, 4096, b));
	assert(!payload.BindDraw(0, (UINT64_C(1) << 48) - 4096, b));
	vm.substitute = true;
	assert(!payload.Capture(vm, 9, ranges, storage, sizeof(storage)));
	assert(!payload.MatchesCapture(vm, 9, storage, sizeof(storage)));
	assert(!payload.BindDraw(0, 4096, b));
	vm.allowWrite = false;
	assert(!payload.Plan(vm, 9, ranges));
	assert(!payload.Plan(vm, 10, ranges));
	CheckChain();
	CheckChainImagePlan();
	return 0;
}
