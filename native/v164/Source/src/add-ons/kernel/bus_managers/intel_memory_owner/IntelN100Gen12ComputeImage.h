// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_COMPUTE_IMAGE_H
#define INTEL_N100_GEN12_COMPUTE_IMAGE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>


// Retains the payload of a dispatch after the shader policy has independently
// proven every access. The queue owner serializes all calls and keeps the VM,
// its root lease, and private backing alive until transaction retirement.
template<class Vm, size_t Capacity>
class IntelN100Gen12ComputeImage {
public:
	static_assert(Capacity != 0, "compute requires payload capacity");
	static const size_t kPageBytes = 4096;
	static const size_t kMaxPayloadPages = 64;

	struct Access {
		uint64_t address;
		size_t bytes;
		// Writable intervals need exclusive access for the transaction.
		bool writes;
	};

	struct Span {
		size_t pageOffset;
		size_t mappingBytes;
		size_t dataOffset;
		size_t dataBytes;
		bool writes;
	};

	struct Identity {
		Vm* vm;
		uint64_t lease;
		uint64_t queue;
		uint64_t ticket;
		uint64_t queueSequence;
		uint32_t sequence;
		uint32_t nonce;
	};

	struct Evidence {
		uint32_t sequence;
		bool clientSwitchedAway;
		bool retireCookieMatched;
		bool engineIdleAndErrorClear;
	};

	IntelN100Gen12ComputeImage() = default;
	IntelN100Gen12ComputeImage(const IntelN100Gen12ComputeImage&) = delete;
	IntelN100Gen12ComputeImage& operator=(const IntelN100Gen12ComputeImage&) = delete;

	bool Plan(Vm& vm, uint64_t lease, const Access* accesses, size_t count,
		size_t byteBudget)
	{
		if (fStage != Empty || accesses == NULL || count == 0 || count > Capacity
			|| vm.RootStateFor(lease) != Vm::RootLeaseAcquired)
			return false;

		if (byteBudget > kMaxPayloadPages * kPageBytes)
			byteBudget = kMaxPayloadPages * kPageBytes;

		size_t total = 0;
		size_t outputs = 0;
		for (size_t i = 0; i < count; i++) {
			const Access& access = accesses[i];
			if (!ValidAccess(access)
				|| !vm.ResolveClientRangeForSnapshot(lease, access.address, access.bytes,
					access.writes, fRanges[i]))
				return false;

			for (size_t j = 0; j < i; j++) {
				if (Overlaps(access, accesses[j]))
					return false;
			}

			const size_t leading = access.address % kPageBytes;
			if (access.bytes > SIZE_MAX - leading - (kPageBytes - 1))
				return false;
			const size_t mapping = RoundToPage(leading + access.bytes);
			if (mapping > byteBudget - total)
				return false;
			fSpans[i] = {total, mapping, total + leading, access.bytes, access.writes};
			total += mapping;

			if (access.writes && ++outputs > Vm::kMaxCompletionOutputs)
				return false;
		}
		if (!DistinctBackingPages(vm, accesses, count))
			return false;
		fVm = &vm;
		fLease = lease;
		fCount = count;
		fMappingBytes = total;
		fStage = Planned;
		return true;
	}

	size_t MappingBytes() const { return fMappingBytes; }
	size_t SpanCount() const { return fCount; }
	const Span* SpanAt(size_t index) const { return index < fCount ? &fSpans[index] : NULL; }

	// Seed even writable regions so bytes in the retained range that a shader
	// leaves untouched survive the eventual writeback. Padding is private zero.
	bool Capture(void* storage, size_t capacity)
	{
		if (fStage != Planned || storage == NULL || capacity != fMappingBytes
			|| (uintptr_t)storage % kPageBytes != 0
			|| capacity - 1 > UINTPTR_MAX - (uintptr_t)storage
			|| fVm->RootStateFor(fLease) != Vm::RootLeaseAcquired)
			return false;

		uint8_t* base = static_cast<uint8_t*>(storage);
		memset(base, 0, capacity);
		for (size_t i = 0; i < fCount; i++) {
			const Span& span = fSpans[i];
			const auto& range = fRanges[i];
			typename Vm::ClientRange actual = {};
			if (!fVm->ResolveClientRangeForSnapshot(fLease, range.requestedAddress,
					span.dataBytes, span.writes, actual) || !SameRange(range, actual)
				|| !fVm->CopyClientBufferRangeForSnapshot(fLease, range.handle,
					range.offset, span.dataBytes, base + span.dataOffset, actual)
				|| !SameRange(range, actual)) {
				fStage = Faulted;
				return false;
			}
		}

		fBacking = base;
		fStage = Captured;
		return true;
	}

	bool RelocatedAddress(size_t index, uint64_t gpuBase, uint64_t& address) const
	{
		address = 0;
		if (fStage != Captured || index >= fCount || gpuBase == 0
			|| gpuBase % kPageBytes != 0 || gpuBase >= kGpuLimit
			|| fMappingBytes > kGpuLimit - gpuBase)
			return false;
		address = gpuBase + fSpans[index].dataOffset;
		return true;
	}

	bool CapturedWrite(const Vm& vm, uint64_t lease, typename Vm::ClientRange& range,
		const uint8_t*& data) const
	{
		if (fStage != Captured || &vm != fVm || lease != fLease || fCount != 2
			|| fSpans[0].writes || !fSpans[1].writes)
			return false;
		range = fRanges[1];
		data = fBacking + fSpans[1].dataOffset;
		return true;
	}

	// The owner calls Arm only after verifying its image mappings, and calls
	// WriteBack only from the RCS transaction's completion-evidence callback.
	bool Arm(const Identity& identity)
	{
		if (fStage != Captured || identity.vm != fVm || identity.lease != fLease
			|| identity.queue == 0 || identity.ticket == 0 || identity.queueSequence == 0
			|| identity.sequence == 0 || identity.nonce == 0
			|| !fVm->ClaimTransferCompletion(fLease))
			return false;
		fIdentity = identity;
		fStage = Armed;
		return true;
	}

	bool WriteBack(const Identity& identity, const Evidence& evidence)
	{
		if (fStage != Armed || !Matches(identity) || evidence.sequence != identity.sequence
			|| !evidence.clientSwitchedAway || !evidence.retireCookieMatched
			|| !evidence.engineIdleAndErrorClear
			|| fVm->RootStateFor(fLease) != Vm::RootPublished)
			return false;

		typename Vm::CompletionOutput outputs[Vm::kMaxCompletionOutputs] = {};
		size_t count = 0;
		for (size_t i = 0; i < fCount; i++) {
			const Span& span = fSpans[i];
			const auto& range = fRanges[i];
			if (!span.writes)
				continue;
			typename Vm::ClientRange actual = {};
			if (!fVm->ResolveClientRangeForSnapshot(fLease, range.requestedAddress,
					span.dataBytes, true, actual) || !SameRange(range, actual)) {
				fStage = Faulted;
				return false;
			}
			outputs[count++] = {range.handle, range.requestedAddress,
				fBacking + span.dataOffset, span.dataBytes};
		}

		fStage = Faulted;
		if (count != 0 && !fVm->WriteClientOutputsForCompletion(fLease, outputs, count))
			return false;
		fStage = Written;
		return true;
	}

	bool ConfirmRetired(const Identity& identity, bool tlbInvalidated)
	{
		if (fStage != Written || !Matches(identity) || !tlbInvalidated
			|| fVm->RootStateFor(fLease) != Vm::RootRetired)
			return false;
		fStage = Retired;
		return true;
	}

	// Successful accounting follows release of the retired root. For an
	// aborted transaction the caller must separately prove rollback and
	// release the root before destroying this record or its backing.
	bool AccountTerminal(const Identity& identity)
	{
		if (fStage != Retired || !Matches(identity) || fVm->HasRootLease(fLease))
			return false;
		fStage = Terminal;
		return true;
	}

private:
	using ClientRange = typename Vm::ClientRange;
	static const uint64_t kGpuLimit = UINT64_C(1) << 48;
	enum Stage { Empty, Planned, Captured, Armed, Written, Retired, Terminal, Faulted };

	// Disjoint GPU VAs can still point at the same pinned physical page.
	// Such an alias cannot be represented by disjoint private staging pages.
	bool DistinctBackingPages(const Vm& vm, const Access* accesses, size_t count) const
	{
		struct Page {
			uint64_t gpu;
			uint64_t physical;
		};
		Page seen[kMaxPayloadPages];
		size_t used = 0;
		for (size_t i = 0; i < count; i++) {
			const uint64_t aligned = accesses[i].address & ~(uint64_t)(kPageBytes - 1);
			for (size_t offset = 0; offset < fSpans[i].mappingBytes; offset += kPageBytes) {
				const uint64_t gpu = aligned + offset;
				uint64_t physical;
				bool writable;
				if (!vm.Translate(gpu, physical, writable) || (accesses[i].writes && !writable))
					return false;
				for (size_t j = 0; j < used; j++) {
					if (seen[j].physical == physical && seen[j].gpu != gpu)
						return false;
				}
				seen[used++] = {gpu, physical};
			}
		}
		return true;
	}

	static bool ValidAccess(const Access& access)
	{
		return access.address != 0 && access.address < kGpuLimit
			&& access.bytes != 0 && access.bytes <= kGpuLimit - access.address;
	}

	static bool Overlaps(const Access& left, const Access& right)
	{
		return left.address < right.address + right.bytes
			&& right.address < left.address + left.bytes;
	}

	static size_t RoundToPage(size_t bytes)
	{
		return (bytes + kPageBytes - 1) & ~(kPageBytes - 1);
	}

	static bool SameRange(const ClientRange& left, const ClientRange& right)
	{
		return left.handle == right.handle && left.allocationBase == right.allocationBase
			&& left.allocationBytes == right.allocationBytes && left.offset == right.offset
			&& left.requestedAddress == right.requestedAddress
			&& left.requestedBytes == right.requestedBytes;
	}

	bool Matches(const Identity& identity) const
	{
		return identity.vm == fVm && identity.lease == fLease
			&& identity.queue == fIdentity.queue && identity.ticket == fIdentity.ticket
			&& identity.queueSequence == fIdentity.queueSequence
			&& identity.sequence == fIdentity.sequence && identity.nonce == fIdentity.nonce;
	}

	Vm* fVm = NULL;
	uint64_t fLease = 0;
	Identity fIdentity = {};
	const uint8_t* fBacking = NULL;
	ClientRange fRanges[Capacity] = {};
	Span fSpans[Capacity] = {};
	size_t fCount = 0;
	size_t fMappingBytes = 0;
	Stage fStage = Empty;
};

#endif
