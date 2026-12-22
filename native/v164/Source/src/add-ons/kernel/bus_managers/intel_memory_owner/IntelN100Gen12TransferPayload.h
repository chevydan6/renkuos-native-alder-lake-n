// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_TRANSFER_PAYLOAD_H
#define INTEL_N100_GEN12_TRANSFER_PAYLOAD_H

#include <string.h>
#include "IntelN100Gen12TransferLayout.h"

// Hold the VM owner lock throughout planning and capture. The caller owns
// private backing and must discard the whole image on any failed capture.
template<size_t Capacity>
class IntelN100Gen12TransferPayload {
public:
	using Layout = IntelN100Gen12TransferLayout<Capacity>;
	using Ranges = typename Layout::Ranges;
	using Range = typename Layout::OwnerRange;

	template<class Vm>
	bool Plan(const Vm& vm, uint64_t lease, const Ranges& ranges)
	{
		ResetCapture();
		fLayout.Reset();
		if (vm.RootStateFor(lease) != Vm::RootLeaseAcquired
			|| !fLayout.Build(ranges))
			return false;
		for (size_t i = 0; i < ranges.Count(); i++) {
			const auto& image = *ranges.At(i);
			if (!Check(vm, lease, image.source, false)
				|| !Check(vm, lease, image.target, true)) {
				fLayout.Reset();
				return false;
			}
		}
		return true;
	}

	template<class Vm>
	bool Capture(const Vm& vm, uint64_t lease, const Ranges& ranges,
		void* privateStorage, size_t capacity)
	{
		// Keep one exact backing identity for consumers that derive later
		// writeback ranges from this captured layout.
		if (!Plan(vm, lease, ranges) || privateStorage == NULL
			|| fLayout.StorageRequired() != capacity)
			return false;

		// Never import unrelated bytes from the first or last staging
		// page. Seed targets to preserve tile padding and unmodified texels.
		uint8_t* base = static_cast<uint8_t*>(privateStorage);
		memset(base, 0, fLayout.StorageRequired());
		for (size_t i = 0; i < ranges.Count(); i++) {
			const auto& image = *ranges.At(i);
			const auto& offsets = *fLayout.ImageAt(i);
			if ((image.sourceKind == Ranges::ClientSource
					&& !Copy(vm, lease, image.source, base + offsets.sourceStorageOffset))
				|| (image.targetImage == i
					&& !Copy(vm, lease, image.target, base + offsets.targetStorageOffset))) {
				ResetCapture();
				return false;
			}
		}
		if (vm.RootStateFor(lease) != Vm::RootLeaseAcquired) {
			ResetCapture();
			return false;
		}
		fCapturedVm = &vm;
		fCapturedLease = lease;
		fCapturedStorage = privateStorage;
		fCapturedStorageBytes = capacity;
		fCaptured = true;
		return fCaptured;
	}

	template<class Vm>
	bool MatchesCapture(const Vm& vm, uint64_t lease,
		const void* privateStorage, size_t storageBytes) const
	{
		return fCaptured && fCapturedVm == &vm && fCapturedLease == lease
			&& fCapturedStorage == privateStorage
			&& fCapturedStorageBytes == storageBytes
			&& storageBytes == fLayout.StorageRequired()
			&& vm.RootStateFor(lease) == Vm::RootLeaseAcquired;
	}

	// Uploads read staging. Dependencies and mip levels read relocated targets.
	struct Binding {
		uint64_t sampled;
		uint64_t target;
		size_t level;
	};

	bool BindDraw(size_t draw, uint64_t gpuBase, Binding& binding) const
	{
		binding = {};
		const uint64_t limit = UINT64_C(1) << 48;
		if (!fCaptured || gpuBase == 0 || (gpuBase & 4095) != 0
			|| gpuBase >= limit || fLayout.StorageRequired() > limit - gpuBase)
			return false;
		for (size_t i = 0; i < fLayout.ImageCount(); i++) {
			const auto& image = *fLayout.ImageAt(i);
			if (draw < image.firstDraw || draw - image.firstDraw > image.lastLevel)
				continue;
			const auto* target = fLayout.TargetAt(image.targetIndex);
			if (!target || (target->ys && ((gpuBase + image.targetStorageOffset) & 65535)))
				return false;
			binding.level = draw - image.firstDraw;
			binding.target = gpuBase + image.targetStorageOffset;
			binding.sampled = binding.level == 0
				? gpuBase + image.sourceStorageOffset : binding.target;
			return true;
		}
		return false;
	}

	void DiscardCapture() { ResetCapture(); }

	const Layout& Planned() const { return fLayout; }
	const Layout* Captured() const { return fCaptured ? &fLayout : NULL; }

private:
	void ResetCapture()
	{
		fCaptured = false;
		fCapturedVm = NULL;
		fCapturedLease = 0;
		fCapturedStorage = NULL;
		fCapturedStorageBytes = 0;
	}

	template<class ClientRange>
	static bool Matches(const ClientRange& actual, const Range& expected)
	{
		return actual.handle == expected.handle && actual.allocationBase == expected.base
			&& actual.allocationBytes == expected.size && actual.offset == expected.offset
			&& actual.requestedAddress == expected.base + expected.offset
			&& actual.requestedBytes == expected.bytes;
	}

	template<class Vm>
	static bool Check(const Vm& vm, uint64_t lease, const Range& r, bool write)
	{
		typename Vm::ClientRange actual = {};
		return vm.ResolveClientRangeForSnapshot(lease, r.base + r.offset,
			r.bytes, write, actual) && Matches(actual, r);
	}

	template<class Vm>
	static bool Copy(const Vm& vm, uint64_t lease, const Range& r, void* storage)
	{
		typename Vm::ClientRange actual = {};
		return vm.CopyClientBufferRangeForSnapshot(lease, r.handle, r.offset,
			r.bytes, storage, actual) && Matches(actual, r);
	}

	Layout fLayout;
	bool fCaptured = false;
	const void* fCapturedVm = NULL;
	uint64_t fCapturedLease = 0;
	const void* fCapturedStorage = NULL;
	size_t fCapturedStorageBytes = 0;
};

#endif
