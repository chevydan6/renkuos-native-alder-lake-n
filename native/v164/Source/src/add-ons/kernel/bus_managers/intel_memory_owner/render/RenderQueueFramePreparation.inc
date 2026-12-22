// SPDX-License-Identifier: MIT
#pragma once
#include "IntelN100PinnedVmBudget.h"
#include "IntelN100Gen12FrameImage.h"
#include "IntelN100Gen12MeshImage.h"

// Prepublication preparation only. The caller holds the VM and arena lock,
// serializes transient allocations under the submit lock, and owns the lease and staged ticket.
// Success describes a bound image and retained outputs. It grants no queue
// reservation, shader approval or permission to publish a context.
class RenderQueueFramePreparation {
public:
	using VM = IntelN100ClientVm;
	using Image = IntelN100Gen12FrameImage<VM>;
	using Mesh = IntelN100Gen12MeshFetch<VM>;
	struct Workspace {
		Image::State::Workspace state;
		Image::Output packed;
		Image::Inspection proof;
		IntelN100Gen12MeshImage<VM> mesh;
	};
	enum Result {
		InvalidStorage, InvalidSnapshot, AllocationFailed, BuildFailed, BindFailed,
		RetentionFailed, ReleasePending, RollbackRetained, Prepared, BudgetExceeded, ShaderRejected,
		UnsupportedMeshPipeline, InvalidMeshMaterials, InvalidMeshTextures, InvalidMeshPrograms, InvalidMeshImage
	};

	// As for frozen staged sources, check transient memory against
	// both ceilings under the submit lock. The exact page store size
	// becomes available only after parsing the immutable command copy.
	static Result Prepare(RenderBufferSession& session, RenderQueueStorage& storage,
		uint64 lease, uint64 ticket, const VM::ClientRange& selection, uint64 scratch)
	{
		if (!Fits(session, 0))
			return BudgetExceeded;
		auto* work = new(std::nothrow) Workspace();
		if (!work)
			return AllocationFailed;
		const Result result = PrepareWithWorkspace(session, storage, lease, ticket, selection,
			scratch, *work);
		delete work;
		return result;
	}

	static Result PrepareWithWorkspace(RenderBufferSession& session, RenderQueueStorage& storage,
		uint64 lease, uint64 ticket, const VM::ClientRange& selection, uint64 scratch,
		Workspace& work)
	{
		if (!session.vm || !storage.arena || storage.ownerFaulted || storage.rcsFaulted
			|| storage.closing || storage.drawArea >= B_OK || storage.drawAddress
			|| storage.drawGpu || storage.drawBytes || storage.drawMappingBytes
			|| storage.frameCharge || storage.drawBound || storage.drawSegmentCount || storage.transfer.IsSet())
			return InvalidStorage;
		auto& vm = *session.vm;
		Image::Layout plan;
		if (!Image::PlanSnapshot(vm, lease, *storage.arena, ticket, selection, scratch,
				work.proof.records, Image::Data::Max, plan)) {
			// The UI planner expects an intervening color clear. Check a
			// direct depth-tested mesh pass under the same lease instead.
			// Fetch analysis cannot authorize pipeline execution.
			const void* commands = NULL;
			size_t bytes = 0;
			if (selection.offset % sizeof(uint32_t)) {
				dprintf("intel_memory_owner: depth mesh snapshot rejected"
					" phase=selection-alignment offset=%" B_PRIu64 "\n", selection.offset);
				return InvalidSnapshot;
			}
			if (!storage.arena->GetSnapshot(vm, lease, ticket, selection, &commands, &bytes)) {
				dprintf("intel_memory_owner: depth mesh snapshot rejected"
					" phase=ticket-snapshot\n");
				return InvalidSnapshot;
			}
			if (bytes == 0 || bytes % sizeof(uint32_t)) {
				dprintf("intel_memory_owner: depth mesh snapshot rejected"
					" phase=snapshot-size bytes=%" B_PRIuSIZE "\n", bytes);
				return InvalidSnapshot;
			}
			if (!Fits(session, sizeof(Mesh::Workspace)))
				return BudgetExceeded;
			auto* inputs = new(std::nothrow) Mesh::Workspace();
			if (!inputs)
				return AllocationFailed;
			Mesh::Result mesh;
			Mesh::CheckDiagnostic diagnostic = {};
			const bool valid = Mesh::Check(vm, lease, static_cast<const uint32_t*>(commands),
				bytes / sizeof(uint32_t), scratch, selection, *inputs, mesh,
				work.proof.records, Image::Data::Max, &diagnostic);
			if (!valid) {
				dprintf("intel_memory_owner: depth mesh rejected phase=%u location=%s dword=%" B_PRIuSIZE
					" packet=%08" B_PRIx32 " subcheck=%s\n", (unsigned)diagnostic.phase,
					Mesh::CheckLocationName(diagnostic.location), diagnostic.dwordOffset,
					diagnostic.packet, Mesh::CheckDetailName(diagnostic.phase, diagnostic.detail));
			}
			const bool materials = valid && Mesh::CheckMaterials(vm, lease,
				static_cast<const uint32_t*>(commands), bytes / sizeof(uint32_t), *inputs);
			const auto result = !valid ? InvalidSnapshot : !materials ? InvalidMeshMaterials
				: !Mesh::CheckPrograms(vm, lease, static_cast<const uint32_t*>(commands),
					bytes / sizeof(uint32_t), *inputs) ? InvalidMeshPrograms
				: PrepareMesh(session, storage, vm, lease, *inputs, work.mesh,
					static_cast<const uint32_t*>(commands), bytes / sizeof(uint32_t));
			delete inputs;
			return result;
		}
		if (plan.bytes > INTEL_RENDER_MAX_BUFFER_SIZE) {
			dprintf("intel_memory_owner: frame snapshot rejected phase=plan-size"
				" bytes=%" B_PRIuSIZE " limit=%" B_PRIuSIZE "\n", plan.bytes,
				size_t(INTEL_RENDER_MAX_BUFFER_SIZE));
			return InvalidSnapshot;
		}

		if (plan.temporaryBytes > SIZE_MAX - plan.bytes
			|| !Fits(session, plan.bytes + plan.temporaryBytes))
			return BudgetExceeded;
		void* address = NULL;
		const auto area = renku_vm_page_store_create(plan.bytes, &address);
		if (area < B_OK)
			return AllocationFailed;
		// Fits covered the entire peak under the same lock. Charge
		// retained allocations immediately, even before address checks.
		storage.frameCharge = plan.bytes;
		session.vmPinnedBytes += plan.bytes;
		sRenderVmPinnedBytes += plan.bytes;
		storage.drawArea = area;
		storage.drawAddress = address;
		storage.drawImage = {};
		auto discard = [&](Result reason) {
			return RenderQueueReleaseDrawImageLocked(&session, &storage, lease, false)
				? reason : ReleasePending;
		};
		if (!address || (reinterpret_cast<uintptr_t>(address) & (Image::Page - 1)))
			return discard(AllocationFailed);
		auto& packed = work.packed;
		if (!Image::Build(vm, lease, *storage.arena, ticket, selection, scratch,
				plan.arena.base, static_cast<uint8_t*>(address), plan.bytes, work.state, packed)
			|| packed.bytes != plan.bytes || packed.committed != Image::Count)
			return discard(BuildFailed);

		static_assert(Image::Count <= VM::kMaximumOwnerImageSegments, "frame segment capacity");
		const auto binding = vm.BindPlannedOwnerImageForLease(lease, address, packed.bytes,
			packed.bytes, packed.segments, Image::Count, 3, plan.arena.base);
		if (binding != VM::OwnerImageBindSuccess && binding != VM::OwnerImageBindRollbackFailedRetained)
			return discard(BindFailed);

		// Storage must retain the only live release records on every return,
		// including incomplete rollback. Never delete ambiguous backing.
		storage.drawGpu = plan.arena.base;
		storage.drawBytes = storage.drawMappingBytes = packed.bytes;
		storage.drawSegmentCount = Image::Count;
		storage.drawBound = true;
		for (size_t i = 0; i < Image::Count; ++i)
			storage.drawSegments[i] = packed.segments[i];
		if (binding == VM::OwnerImageBindRollbackFailedRetained) {
			packed = {};
			if (vm.CanRetryOwnerUnpins(lease, storage.drawSegments, storage.drawSegmentCount))
				return ReleasePending;
			storage.ownerFaulted = true;
			return RollbackRetained;
		}

		// Validate the linked programs against the exact private bindings
		// while the lease still pins the image, before retaining outputs.
		if (!Image::ValidateBoundShaders(vm, lease, work.state, packed, work.proof)) {
			packed = {};
			return discard(ShaderRejected);
		}
		auto* record = new(std::nothrow) Image::Completion;
		const bool prepared = record && Image::PrepareCompletion(vm, lease, work.state,
			packed, work.proof, *record, storage.drawImage);
		packed = {};
		if (!prepared) {
			delete record;
			return discard(RetentionFailed);
		}
		storage.frameCharge += sizeof(*record);
		session.vmPinnedBytes += sizeof(*record);
		sRenderVmPinnedBytes += sizeof(*record);
		storage.transfer.SetTo(record);
		return Prepared;
	}

private:
	// Charge the peak while the private copy and its comparison buffer
	// coexist. Only the bound backing and completion survive preparation.
	static Result PrepareMesh(RenderBufferSession& session, RenderQueueStorage& storage, VM& vm,
		uint64_t lease, Mesh::Workspace& inputs, IntelN100Gen12MeshImage<VM>& image,
		const uint32_t* words, size_t count)
	{
		if (!inputs.textures.Plan(inputs.bindings, inputs.materials, INTEL_RENDER_MAX_BUFFER_SIZE))
			return InvalidMeshTextures;
		if (!image.Layout(vm, lease, count, inputs, words, INTEL_RENDER_MAX_BUFFER_SIZE))
			return InvalidMeshImage;
		const size_t bytes = image.plan.bytes;
		if (bytes > (SIZE_MAX - sizeof(inputs)) / 2 || !Fits(session, sizeof(inputs) + 2 * bytes))
			return BudgetExceeded;
		auto* buffer = new(std::nothrow) uint8_t[bytes];
		if (!buffer)
			return AllocationFailed;
		const Result result = image.Assemble(vm, lease, words, count, inputs, buffer, bytes)
			? BindMesh(session, storage, vm, lease, inputs, image, buffer) : InvalidMeshImage;
		delete[] buffer;
		return result;
	}

	static Result BindMesh(RenderBufferSession& session, RenderQueueStorage& storage, VM& vm,
		uint64_t lease, const Mesh::Workspace& inputs, Image::Mesh& image, const uint8_t* buffer)
	{
		const auto count = Image::Mesh::Count;
		static_assert(size_t(Image::Mesh::Count) <= VM::kMaximumOwnerImageSegments, "mesh capacity");
		auto& plan = image.plan;
		void* address = NULL;
		const auto area = renku_vm_page_store_create(plan.bytes, &address);
		if (area < B_OK)
			return AllocationFailed;
		storage.drawArea = area;
		storage.drawAddress = address;
		storage.drawImage = {};
		storage.frameCharge = plan.bytes;
		session.vmPinnedBytes += plan.bytes;
		sRenderVmPinnedBytes += plan.bytes;
		auto discard = [&](Result reason) {
			return RenderQueueReleaseDrawImageLocked(&session, &storage, lease, false)
				? reason : ReleasePending;
		};
		if (!address || (reinterpret_cast<uintptr_t>(address) & (Image::Page - 1)))
			return discard(AllocationFailed);
		memcpy(address, buffer, plan.bytes);
		const auto binding = vm.BindPlannedOwnerImageForLease(lease, address, plan.bytes,
			plan.bytes, plan.parts, count, 3, plan.base);
		if (binding != VM::OwnerImageBindSuccess && binding != VM::OwnerImageBindRollbackFailedRetained)
			return discard(BindFailed);
		storage.drawGpu = plan.base;
		storage.drawBytes = storage.drawMappingBytes = plan.bytes;
		storage.drawSegmentCount = count;
		storage.drawBound = true;
		for (size_t i = 0; i < count; ++i)
			storage.drawSegments[i] = plan.parts[i];
		if (binding == VM::OwnerImageBindRollbackFailedRetained) {
			if (vm.CanRetryOwnerUnpins(lease, storage.drawSegments, count))
				return ReleasePending;
			storage.ownerFaulted = true;
			return RollbackRetained;
		}
		auto* record = new(std::nothrow) Image::Completion;
		if (!record)
			return discard(AllocationFailed);
		if (!Image::RetainMesh(vm, lease, image, inputs, buffer, *record, storage.drawImage)) {
			delete record;
			return discard(RetentionFailed);
		}
		// Record the first retained layout once per queue storage, without
		// exposing addresses or reading the client's mutable surface heap.
		// Report the first retained frame beyond the former source budget.
		if (!storage.loggedLargeMesh && inputs.sources.bytes > 384 * 1024) {
			storage.loggedLargeMesh = true;
			dprintf("intel_memory_owner: retained mesh source bytes=%" B_PRIuSIZE
				" spans=%" B_PRIuSIZE "\n", inputs.sources.bytes, inputs.sources.used);
		}
		if (!storage.loggedMeshLayout) {
			storage.loggedMeshLayout = true;
			const auto& a = image.colors[0];
			const auto& b = image.colors[1];
			dprintf("intel_memory_owner: mesh retained outputs=%" B_PRIuSIZE
				" color_bytes=%" B_PRIuSIZE " adjacent_colors=%u\n",
				record->OutputCount(), size_t(a.requestedBytes),
				unsigned(a.handle == b.handle && a.offset + a.requestedBytes == b.offset));
		}
		storage.frameCharge += sizeof(*record);
		session.vmPinnedBytes += sizeof(*record);
		sRenderVmPinnedBytes += sizeof(*record);
		storage.transfer.SetTo(record);
		return Prepared;
	}

	static bool Fits(const RenderBufferSession& session, size_t imageBytes)
	{
		const size_t fixed = sizeof(Workspace) + sizeof(Image::Completion);
		return imageBytes <= SIZE_MAX - fixed
			&& IntelN100PinnedVmBudget::CanReserve(session.vmPinnedBytes, sRenderVmPinnedBytes,
				fixed + imageBytes, RenderBufferPhysicalBytes());
	}
};
