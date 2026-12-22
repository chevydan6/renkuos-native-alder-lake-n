// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_RENDER_STREAM_ANALYZER_H
#define INTEL_N100_GEN12_RENDER_STREAM_ANALYZER_H

#include <new>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "IntelN100Gen12BatchValidator.h"
#include "IntelN100Gen12CpsGroup.h"
#include "IntelN100Gen12DepthAttachmentState.h"
#include "IntelN100Gen12DepthStencilRebind.h"
#include "IntelN100Gen12DrawDynamicState.h"
#include "IntelN100Gen12Geometry.h"
#include "IntelN100Gen12PrimitiveDecoder.h"
#include "IntelN100Gen12PushConstantPolicy.h"
#include "IntelN100Gen12RenderStageState.h"
#include "IntelN100Gen12StateBaseAddressDecoder.h"
#include "IntelN100Gen12VertexInputDecoder.h"
#include "IntelN100Gen12VertexInputState.h"
#include "IntelN100Gen12VfStateDecoder.h"
#include "IntelN100Gen12VfTopologyDecoder.h"


// Bounded syntax, index-buffer, and vertex-fetch analysis for an ordered
// first-level chain of immutable GFX120 command snapshots. Success is analysis
// only: it does not authorize publication, queue submission, heap dereference,
// or execution.
class IntelN100Gen12RenderStreamAnalyzer {
public:
	typedef IntelN100Gen12Geometry Geometry;
	typedef IntelN100Gen12StateBaseAddressDecoder StateBaseAddressDecoder;
	typedef IntelN100Gen12RenderStageState RenderStageState;

	static const size_t kMaxSegments = 16;
	static const size_t kLegacyDwords = 4096;
	static const size_t kSmallPrimaryDwords = 32768;
	static const size_t kMaxDwords = 1024 * 1024 / sizeof(uint32_t);
	static const size_t kMaxPackets = 1024;
	static const size_t kMaxDraws = 64;

	typedef bool (*ClientRangeCheck)(void*, uint64_t, size_t);
	// Returns a request-owned copy of exactly the selected index span. Its
	// storage must stay immutable for the remainder of this analysis and until
	// the caller releases its request ticket.
	typedef bool (*IndexSnapshotRead)(void*, uint64_t, size_t,
		const uint8_t*&, size_t&);

	enum Result {
		Success,
		InvalidArgument,
		InvalidAddress,
		OverlappingSourceRange,
		InvalidChain,
		MalformedPacket,
		UnsupportedPacket,
		IncompleteState,
		InvalidGeometry,
		OwnerRejected,
		CapacityExceeded,
		SnapshotMismatch,
		InvalidOwnerMapping,
		NotStaged,
		InvalidLease,
		IndexSnapshotUnavailable
	};

	struct BatchView {
		uint64_t sourceGpuAddress;
		const uint32_t* dwords;
		size_t byteCount;
	};

	struct Report {
		Result result;
		size_t segmentIndex;
		size_t dwordOffset;
		size_t packetCount;
		uint32_t packet;
		uint64_t gpuAddress;
		// Rejected first depth clear followed by a complete D32/S8
		// rebind and flush. Syntax only, never an admission result.
		bool depthRebind = false;
		// A second decoded RECTLIST after a copy can select transfer
		// analysis. It does not establish that the run is valid.
		bool repeatedRectangleCopy = false;
	};

	// SBA values are decoded syntax only. Known masks distinguish values that
	// were supplied by a packet from fields whose modify-enable stayed clear.
	struct StateBaseAddressState {
		static const uint32_t kGeneralStateBase = UINT32_C(1) << 0;
		static const uint32_t kSurfaceStateBase = UINT32_C(1) << 1;
		static const uint32_t kDynamicStateBase = UINT32_C(1) << 2;
		static const uint32_t kIndirectObjectBase = UINT32_C(1) << 3;
		static const uint32_t kInstructionBase = UINT32_C(1) << 4;
		static const uint32_t kBindlessSurfaceBase = UINT32_C(1) << 5;
		static const uint32_t kBindlessSamplerBase = UINT32_C(1) << 6;
		static const uint32_t kGeneralStateSize = UINT32_C(1) << 0;
		static const uint32_t kDynamicStateSize = UINT32_C(1) << 1;
		static const uint32_t kIndirectObjectSize = UINT32_C(1) << 2;
		static const uint32_t kInstructionSize = UINT32_C(1) << 3;

		StateBaseAddressDecoder::State values;
		uint32_t knownBaseMask;
		uint32_t knownSizeMask;
		bool statelessDataPortMocsKnown;
		bool bindlessSurfaceSizeKnown;
		bool bindlessSamplerSizeKnown;

		bool MatchesInstructionAddress(uint64_t kernelOffset,
			uint64_t programAddress) const
		{
			return (knownBaseMask & kInstructionBase) != 0
				&& programAddress < (UINT64_C(1) << 48)
				&& programAddress >= values.instruction.address
				&& programAddress - values.instruction.address == kernelOffset;
		}
	};

	// Source locations refer to dwords in the immutable command views supplied
	// to Analyze(). They identify only packet fields that the decoder consumed.
	struct SourceLocation {
		bool valid;
		size_t segmentIndex;
		size_t dwordOffset;
	};

	struct SourceLocations {
		SourceLocation sbaSurface;
		SourceLocation sbaDynamicState;
		SourceLocation sbaDynamicStateSize;
		SourceLocation sbaInstruction;
		SourceLocation sbaInstructionSize;
		SourceLocation vfTopology;
		SourceLocation primitivePacket;
		SourceLocation primitiveControl;
		SourceLocation primitiveVertexCount;
		SourceLocation primitiveFirstVertex;
		SourceLocation primitiveInstanceCount;
		SourceLocation primitiveFirstInstance;
		SourceLocation primitiveBaseVertex;
		SourceLocation vertexKernelPointer;
		SourceLocation pixelKernelPointer[3];
		SourceLocation vertexBindingTablePointer;
		SourceLocation pixelBindingTablePointer;
		SourceLocation vertexSamplerPointer;
		SourceLocation pixelSamplerPointer;
	};

	static const size_t kMaxScratchWrites = 16;
	struct ScratchWrites {
		uint64_t address;
		size_t count;
		SourceLocation destinations[kMaxScratchWrites];
	};

	struct VertexBufferSource {
		uint32_t binding;
		uint64_t gpuAddress;
		size_t byteSize;
		SourceLocation pointerLocation;
		SourceLocation sizeLocation;
	};

	struct IndexBufferSource {
		bool valid;
		Geometry::IndexBuffer buffer;
		SourceLocation addressLocation;
		SourceLocation sizeLocation;
		SourceLocation formatLocation;
	};

	typedef IntelN100Gen12DrawDynamicState DrawDynamicPolicy;
	typedef IntelN100Gen12PushConstantPolicy PushConstantPolicy;

	struct DrawDynamicReference {
		SourceLocation location;
		uint64_t address;
		uint32_t encodedPointer;
	};

	struct DrawDynamicState {
		size_t count;
		DrawDynamicReference references[DrawDynamicPolicy::kCount];
	};

	struct PushConstantReference {
		bool valid;
		PushConstantPolicy::Packet packet;
		SourceLocation packetLocation;
	};

	using DepthState = IntelN100Gen12DepthAttachmentState;

	struct DrawDepthState {
		DepthState::Access access;
		DepthState::Footprint footprint;
		SourceLocation control;
		SourceLocation setup;
		SourceLocation setupSync;
		bool clear;
	};

	struct DrawStateSnapshot {
		bool captured;
		// True only when the analyzed stream contains exactly one accepted
		// direct draw. This structural fact is not execution, resource, or
		// resolver readiness; consumers must validate each captured field.
		bool singleDirectDraw;
		// True only for the separately typed one-operation disabled-VS
		// RECTLIST color-clear form; never treat it as a normal direct draw.
		bool rectangleClear;
		StateBaseAddressState stateBaseAddress;
		RenderStageState::State renderStages;
		SourceLocations sourceLocations;
		size_t vertexUrbEntryBytes;
		DrawDynamicState dynamicState;
		bool psBlendKnown;
		uint32_t psBlend;
		DrawDepthState depth;
		PushConstantReference pushConstants[2];
		bool indexed;
		bool indexedCut16;
		IndexBufferSource indexBuffer;
		Geometry::Draw directDraw;
		Geometry::IndexSnapshotRange indexRange;
		SourceLocation firstIndexLocation;
		size_t vertexBufferCount;
		VertexBufferSource vertexBuffers[Geometry::kMaxVertexBindings];
		size_t fetchRangeCount;
		Geometry::FetchRange fetchRanges[Geometry::kMaxVertexBindings];
	};

	struct RectListClearMetadata {
		bool valid;
		uint32_t topology;
		Geometry::Draw geometry;
		uint32_t instanceCount;
		uint32_t firstInstance;
		size_t fetchRangeCount;
		SourceLocation topologyLocation;
		SourceLocation primitiveLocation;
	};

	// This result retains bounded packet sites and exact fetch ranges for the
	// first direct draw. It contains no publication address or per-ticket
	// readiness state; consumers must still snapshot and relocate every active
	// resource before considering the rewritten stream.
	struct Analysis {
		size_t packetCount;
		size_t drawCount;
		size_t fetchRangeCount;
		// A setup-only stream contains at least one accepted Gen12 state packet
		// and a valid terminal, with no direct draw. It is a distinct private
		// owner operation and carries no application output writeback.
		bool setupOnly;
		// True only when setup-only validation found the enabled instruction
		// heap base unowned. OwnerSnapshot must disable its modify fields before
		// this command image can be revalidated or submitted.
		bool unbackedInstructionBase;
		bool topologyKnown;
		uint32_t topology;
		RectListClearMetadata rectangleClear;
		// Primitive site for a bounded RECTLIST copy command shape.
		// Shader effects and resource ownership require separate proof.
		SourceLocation rectangleCopy;
		bool textureUpload;
		bool uploadedTextureSample;
		StateBaseAddressState stateBaseAddress;
		SourceLocations sourceLocations;
		PushConstantReference pushConstants[2];
		DrawStateSnapshot drawState;
		ScratchWrites scratchWrites;

		bool IsFragmentOnlyDraw() const
		{
			return drawState.rectangleClear || rectangleCopy.valid;
		}

		bool IsSingleTypedDraw() const
		{
			return drawCount == 1 && drawState.captured
				&& unsigned(drawState.singleDirectDraw) + unsigned(drawState.depth.clear)
					+ unsigned(drawState.rectangleClear) + unsigned(rectangleCopy.valid) == 1;
		}
	};

	// The original flat and indexed workloads record one clear, a triangle,
	// and one copy. Each operation retains its effective state and packet
	// sites for an independent resource proof against one owner image.
	struct StagedDrawAnalysis {
		static const size_t kOperationCount = 3;
		static const size_t kTextureOperationCount = 4;
		static const size_t kMaxAdditionalSceneDraws = 2;
		// Depth clear, color clear, three geometry draws, presentation clear,
		// presentation draw, and optional readback.
		static const size_t kMaxOperationCount = 8;

		size_t count;
		bool textured;
		// A clear and draw can complete directly into their shared attachment;
		// a following command submission may perform the client-visible copy.
		bool attachmentOnly;
		bool twoPass;
		bool twoPassReadback;
		bool sceneDepthClear;
		bool dualColorTargets;
		bool pairedReadback;
		struct CopySync {
			SourceLocation renderFlush;
			SourceLocation textureInvalidate;
			SourceLocation fetchSync;
		} copySync[2];
		uint8_t additionalSceneDraws;
		SourceLocation depthClearFlush;
		DrawStateSnapshot operations[kMaxOperationCount];
		ScratchWrites scratchWrites;
		SourceLocation uploadFlush;
		SourceLocation uploadInvalidate;
		SourceLocation firstSceneClearFlush;
		SourceLocation clearFlush;
		SourceLocation secondClearFlush;
		SourceLocation renderFlush;
		SourceLocation secondRenderFlush;
		SourceLocation readbackInvalidate;
		SourceLocation readbackFlush;
		SourceLocation samplerInvalidate;
		SourceLocation terminalDisable;
		SourceLocation cpsSync;
		SourceLocation cpsPointer;
		uint32_t cpsOffset;
		uint64_t cpsAddress;

		size_t ClearIndex() const { return textured || sceneDepthClear ? 1 : 0; }
		size_t SecondSceneClearIndex() const { return ClearIndex() + 1; }
		size_t TriangleIndex() const { return ClearIndex() + (dualColorTargets ? 2 : 1); }
		size_t LastSceneDrawIndex() const { return TriangleIndex() + additionalSceneDraws; }
		size_t SecondClearIndex() const { return LastSceneDrawIndex() + 1; }
		size_t SecondTriangleIndex() const { return SecondClearIndex() + 1; }
		size_t LastPresentationIndex() const { return SecondTriangleIndex() + (dualColorTargets ? 1 : 0); }
		size_t ReadbackIndex() const { return twoPass ? LastPresentationIndex() + 1 : TriangleIndex() + 1; }
		size_t ExpectedCount() const
		{
			return pairedReadback ? 2 : attachmentOnly ? ReadbackIndex()
				: ReadbackIndex() + (!twoPass || twoPassReadback ? 1 : 0);
		}

		bool HasCompletePairedReadbacks() const
		{
			if (!pairedReadback || count != 2 || twoPass || twoPassReadback || textured
				|| dualColorTargets || sceneDepthClear || additionalSceneDraws != 0
				|| !readbackFlush.valid || !terminalDisable.valid || scratchWrites.count != 4)
				return false;
			for (size_t i = 0; i < count; ++i) {
				if (!operations[i].captured || !copySync[i].renderFlush.valid
					|| !copySync[i].textureInvalidate.valid || !copySync[i].fetchSync.valid)
					return false;
			}
			return true;
		}

		bool IsColorClear(size_t index) const
		{
			if (pairedReadback)
				return false;
			return index == ClearIndex()
				|| (dualColorTargets && index == SecondSceneClearIndex())
				|| (twoPass && index == SecondClearIndex());
		}

		bool InheritsGeometryState(size_t index) const
		{
			return twoPass && ((index > TriangleIndex() && index <= LastSceneDrawIndex())
				|| (dualColorTargets && index == LastPresentationIndex()));
		}

		bool HasCompleteTwoPassSequence() const
		{
			return twoPass && !pairedReadback && !textured
				&& additionalSceneDraws <= kMaxAdditionalSceneDraws
				&& (!dualColorTargets
					|| (!sceneDepthClear && additionalSceneDraws == 0 && !twoPassReadback))
				&& count <= kMaxOperationCount && count == ExpectedCount();
		}

		bool GetOperation(size_t index, Analysis& operation) const
		{
			operation = {};
			if (count > kMaxOperationCount || count != ExpectedCount() || index >= count
				|| !operations[index].captured)
				return false;
			operation.drawCount = 1;
			operation.drawState = operations[index];
			operation.fetchRangeCount = operation.drawState.fetchRangeCount;
			operation.stateBaseAddress = operation.drawState.stateBaseAddress;
			if (sceneDepthClear && index == 0 && !operation.drawState.depth.clear)
				return false;
			if (IsColorClear(index))
				operation.rectangleClear.valid = true;
			else if (pairedReadback || index == ReadbackIndex() || (textured && index == 0))
				operation.rectangleCopy = operation.drawState.sourceLocations.primitivePacket;
			operation.textureUpload = textured && index == 0;
			operation.uploadedTextureSample = textured && index == TriangleIndex();
			return operation.IsSingleTypedDraw();
		}
	};

	// Fixed CPU-only working state. Kernel callers can supply this off-stack.
	struct Workspace {
	private:
		friend class IntelN100Gen12RenderStreamAnalyzer;
		friend class IntelN100Gen12IndexedStream;

		Analysis candidate;
		IntelN100Gen12VertexInputState vertexInput;
		RenderStageState::State renderStages;
		StateBaseAddressState stateBaseAddress;
		SourceLocations sourceLocations;
		VertexBufferSource vertexBufferSources[Geometry::kMaxVertexBindings];
		IntelN100Gen12VertexInputState::GeometryInputs geometryInputs;
		Geometry::Plan geometryPlan;
		IndexBufferSource indexBufferSource;
		DrawDynamicState drawDynamic;
		PushConstantReference pushConstants[2];
		Geometry::IndexBuffer decodedIndexBuffer;
		Geometry::IndexSnapshotRange indexRange;
		const uint8_t* indexBytes;
		size_t indexByteCount;
	};

	// rangeCheck must be a read-only ownership check. For indexed draws,
	// indexSnapshotRead copies only the selected index range into request-owned
	// memory. The caller serializes the complete analysis and keeps the same
	// live VM root lease through every callback and return. A nonzero scratch
	// address must already have been resolved to a writable qword by the caller.
	// The analyzer records each destination for owner-image relocation.
	// Client bindings use 48-bit addresses. Gen12 vertex/index packets can
	// encode the same upper-half address with a canonical sign extension.
	static bool NormalizeBufferAddress(uint64_t encoded, uint64_t& address)
	{
		if (encoded >= kAddressLimit && (encoded >> 47) != UINT64_C(0x1ffff))
			return false;
		address = encoded & (kAddressLimit - 1);
		return true;
	}

	static Result Analyze(const BatchView* views, size_t viewCount,
		ClientRangeCheck rangeCheck, void* rangeContext, Analysis& analysis,
		Report* report = NULL,
		RenderStageState::BtpAlignmentMode btpAlignmentMode =
			RenderStageState::kBtpAlignmentUnknown,
		IndexSnapshotRead indexSnapshotRead = NULL,
		void* indexSnapshotContext = NULL, uint64_t scratchAddress = 0)
	{
		Workspace workspace;
		return Analyze(views, viewCount, rangeCheck, rangeContext, workspace,
			analysis, report, btpAlignmentMode, indexSnapshotRead,
			indexSnapshotContext, scratchAddress);
	}

	static Result Analyze(const BatchView* views, size_t viewCount,
		ClientRangeCheck rangeCheck, void* rangeContext, Workspace& workspace,
		Analysis& analysis, Report* report = NULL,
		RenderStageState::BtpAlignmentMode btpAlignmentMode =
			RenderStageState::kBtpAlignmentUnknown,
		IndexSnapshotRead indexSnapshotRead = NULL,
		void* indexSnapshotContext = NULL, uint64_t scratchAddress = 0)
	{
		return AnalyzeCommands(views, viewCount, rangeCheck, rangeContext, workspace,
			&analysis, report, btpAlignmentMode, indexSnapshotRead, indexSnapshotContext,
			scratchAddress, NULL);
	}

	// Caller-owned storage keeps per-draw snapshots off the kernel stack.
	// This is a syntax and fetch proof only. Shader effects, surface bounds
	// and inter-draw dependencies must be proved before image construction.
	struct Transfer {
		DrawStateSnapshot draw;
		SourceLocation fetchSync;
		SourceLocation renderFlush;
		SourceLocation invalidate;
		uint32_t invalidateFlags;
		SourceLocation setupSync;
		bool hostFlush;
	};

	struct TransferRun {
		Transfer* transfers;
		size_t capacity;
		size_t count;
		SourceLocation terminalDisable;
	};

	// Each ordered transfer needs a distinct 32-byte binding table. The
	// payload planner coalesces owner ranges into source and target spans.
	static const size_t kMaxTransfers = 1024;

	static Result AnalyzeTransfers(const BatchView& view, ClientRangeCheck rangeCheck,
		void* rangeContext, Workspace& workspace, TransferRun& run, Report* report,
		RenderStageState::BtpAlignmentMode alignment, uint64_t scratchAddress)
	{
		run.count = 0;
		run.terminalDisable = {};
		if (run.transfers == NULL || run.capacity == 0 || run.capacity > kMaxTransfers
			|| scratchAddress == 0)
			return Finish(report, InvalidArgument, 0, 0, 0, 0, 0);
		const Result result = AnalyzeCommands(&view, 1, rangeCheck, rangeContext,
			workspace, NULL, report, alignment, NULL, NULL, scratchAddress, NULL,
			NULL, &run);
		if (result != Success) {
			run.count = 0;
			run.terminalDisable = {};
		}
		return result;
	}

	static Result AnalyzeStagedDraw(const BatchView& view, ClientRangeCheck rangeCheck,
		void* rangeContext, Workspace& workspace, StagedDrawAnalysis& staged,
		Report* report, RenderStageState::BtpAlignmentMode btpAlignmentMode,
		IndexSnapshotRead indexSnapshotRead, void* indexSnapshotContext,
		uint64_t scratchAddress, bool textured = false)
	{
		memset(&staged, 0, sizeof(staged));
		staged.textured = textured;
		const Result result = AnalyzeCommands(&view, 1, rangeCheck, rangeContext,
			workspace, NULL, report, btpAlignmentMode, indexSnapshotRead,
			indexSnapshotContext, scratchAddress, &staged);
		if (result != Success)
			memset(&staged, 0, sizeof(staged));
		return result;
	}

	// A prefix ends after the first depth clear and its visibility
	// sequence. It cannot serve as a complete staged draw analysis.
	struct DepthClearPrefix {
		IntelN100Gen12DepthStencilRebind::Transition transition;
		size_t setup, primitive, flush, next;
	};

	static Result InspectDepthClearPrefix(const BatchView& view,
		ClientRangeCheck rangeCheck, void* rangeContext, Workspace& workspace,
		StagedDrawAnalysis& temporary, Report* report,
		RenderStageState::BtpAlignmentMode btpAlignmentMode,
		uint64_t scratchAddress, DepthClearPrefix& prefix)
	{
		return InspectPrefix(view, rangeCheck, rangeContext, workspace, temporary, report,
			btpAlignmentMode, scratchAddress, {&prefix, NULL, NULL, NULL, NULL}, prefix);
	}

	struct ClearPairPrefix {
		DepthClearPrefix depth;
		size_t color, restore, next;
		ScratchWrites writes;
	};

	static Result InspectClearPair(const BatchView& view, ClientRangeCheck rangeCheck,
		void* rangeContext, Workspace& workspace, StagedDrawAnalysis& temporary,
		Report* report, RenderStageState::BtpAlignmentMode mode, uint64_t scratch,
		ClearPairPrefix& pair)
	{
		return InspectPrefix(view, rangeCheck, rangeContext, workspace, temporary, report,
			mode, scratch, {&pair.depth, &pair, NULL, NULL, NULL}, pair);
	}

	// Inspection ends before the next render pass. Shader semantics,
	// descriptors and actual completion require independent proof.
	struct FirstPassPrefix {
		ClearPairPrefix clears;
		size_t pixelInputs, primitive, flush, next;
		uint64_t vertexKernel, pixelKernel, constants;
		uint32_t table, sampler;
		ScratchWrites writes;
	};

	static Result InspectFirstPass(const BatchView& view, ClientRangeCheck rangeCheck,
		void* rangeContext, Workspace& workspace, StagedDrawAnalysis& temporary,
		Report* report, RenderStageState::BtpAlignmentMode mode, uint64_t scratch,
		FirstPassPrefix& pass)
	{
		return InspectPrefix(view, rangeCheck, rangeContext, workspace, temporary, report,
			mode, scratch, {&pass.clears.depth, &pass.clears, &pass, NULL, NULL}, pass);
	}

	struct SecondClearPrefix {
		FirstPassPrefix first;
		ClearPairPrefix second;
		DepthState::Pair attachments;
	};

	static Result InspectSecondClears(const BatchView& view, ClientRangeCheck rangeCheck,
		void* rangeContext, Workspace& workspace, StagedDrawAnalysis& temporary,
		Report* report, RenderStageState::BtpAlignmentMode mode, uint64_t scratch,
		SecondClearPrefix& result)
	{
		auto& first = result.first;
		return InspectPrefix(view, rangeCheck, rangeContext, workspace, temporary, report,
			mode, scratch, {&first.clears.depth, &first.clears, &first, &result, NULL}, result);
	}

	// Binding envelopes only. Actual vertex fetches still require frozen indices.
	struct IndexedSetup {
		SecondClearPrefix clears;
		VertexBufferSource vertex;
		IndexBufferSource index;
		size_t pixelInputs, next;
		uint64_t vertexKernel, pixelKernel;
	};

	static Result InspectIndexedSetup(const BatchView& view, ClientRangeCheck rangeCheck,
		void* rangeContext, Workspace& workspace, StagedDrawAnalysis& temporary,
		Report* report, RenderStageState::BtpAlignmentMode mode, uint64_t scratch,
		IndexedSetup& setup, const DepthState::Extent* extent = NULL)
	{
		if (extent && !extent->FitsFrame()) {
			setup = {};
			return InvalidArgument;
		}
		auto& first = setup.clears.first;
		return InspectPrefix(view, rangeCheck, rangeContext, workspace, temporary, report,
			mode, scratch, {&first.clears.depth, &first.clears, &first, &setup.clears,
				&setup, extent}, setup);
	}

	static Result AnalyzeStagedTwoPassDraw(const BatchView& view,
		ClientRangeCheck rangeCheck, void* rangeContext, Workspace& workspace,
		StagedDrawAnalysis& staged, Report* report,
		RenderStageState::BtpAlignmentMode btpAlignmentMode,
		IndexSnapshotRead indexSnapshotRead, void* indexSnapshotContext,
		uint64_t scratchAddress, uint8_t additionalSceneDraws = 0, bool sceneDepthClear = false,
		const PushConstantPolicy::ExternalSourceResolver* externalConstant = NULL,
		bool dualColorTargets = false)
	{
		memset(&staged, 0, sizeof(staged));
		if (additionalSceneDraws > StagedDrawAnalysis::kMaxAdditionalSceneDraws
			|| (dualColorTargets && (sceneDepthClear || additionalSceneDraws != 0)))
			return InvalidArgument;
		staged.twoPass = true;
		staged.dualColorTargets = dualColorTargets;
		staged.additionalSceneDraws = additionalSceneDraws;
		staged.sceneDepthClear = sceneDepthClear;
		const Result result = AnalyzeCommands(&view, 1, rangeCheck, rangeContext,
			workspace, NULL, report, btpAlignmentMode, indexSnapshotRead,
			indexSnapshotContext, scratchAddress, &staged, externalConstant);
		if (result != Success)
			memset(&staged, 0, sizeof(staged));
		return result;
	}

	static Result AnalyzePairedReadbacks(const BatchView& view, ClientRangeCheck rangeCheck,
		void* rangeContext, Workspace& workspace, StagedDrawAnalysis& staged,
		Report* report, RenderStageState::BtpAlignmentMode btpAlignmentMode,
		uint64_t scratchAddress)
	{
		memset(&staged, 0, sizeof(staged));
		staged.pairedReadback = true;
		const Result result = AnalyzeCommands(&view, 1, rangeCheck, rangeContext,
			workspace, NULL, report, btpAlignmentMode, NULL, NULL, scratchAddress, &staged);
		if (result != Success)
			memset(&staged, 0, sizeof(staged));
		return result;
	}

	// Decode one complete VS/HS/DS/GS allocation group. A later stage
	// failure must not publish a partially decoded vertex allocation.
	static Result DecodeVertexAllocation(const uint32_t* words, size_t available,
		size_t& entryBytes, size_t& consumed)
	{
		entryBytes = consumed = 0;
		if (!words)
			return InvalidArgument;
		size_t size = 0, failed = 0, groupDwords = 0;
		Result result = DecodeUrbAllocationGroup(words, available, size, failed, groupDwords);
		if (result == Success) {
			entryBytes = size;
			consumed = groupDwords;
		}
		return result;
	}

	// Call after validating a full VS packet. Both the vertex shader
	// and the setup backend address this entry in units of 32 bytes.
	struct VertexWindows {
		// 3DSTATE_VS DW6 and DW8. Retain the start and length
		// separately so consumers can prove the register layout too.
		uint8_t dispatchStart, inputOffset, inputLength, outputOffset, outputLength;
		uint8_t clipMask, cullMask;

		void Set(uint32_t input, uint32_t output)
		{
			dispatchStart = (input >> 20) & 31;
			inputOffset = (input >> 4) & 63;
			inputLength = (input >> 11) & 63;
			outputOffset = (output >> 21) & 63;
			outputLength = (output >> 16) & 31;
			clipMask = (output >> 8) & 255;
			cullMask = output & 255;
		}

		// One input block after the thread header and URB handles,
		// with no additional clip, cull or output read requirements.
		bool HasSingleInputBlock() const
		{
			return dispatchStart == 2 && !inputOffset && inputLength == 1
				&& !clipMask && !cullMask && !outputOffset && !outputLength;
		}

		bool Fits(size_t bytes, const RenderStageState::SbeState& sbe) const
		{
			const size_t readEnd = 32 * (sbe.vertexUrbEntryReadOffset
				+ sbe.vertexUrbEntryReadLength);
			const size_t inputEnd = 32 * (inputOffset + inputLength);
			const size_t outputEnd = 32 * (outputOffset + outputLength);
			return inputEnd <= bytes && outputEnd <= bytes && readEnd <= bytes;
		}
	};

	// Reuse the same payload checks for immutable single-packet views.
	// The stream walker still proves ordering and the active primitive.
	static Result ValidateFixedFunctionPacket(const uint32_t* words, size_t count,
		bool rectangleClear)
	{
		if (!words || !count)
			return InvalidArgument;
		size_t used = 0;
		const Result decoded = rectangleClear && IsRectListClearFixedStatePacket(words[0])
			? DecodeRectListClearFixedStatePacket(words, count, used)
			: DecodeDrawOnlyStatePacket(words, count, used);
		return decoded == Success && used != count ? MalformedPacket : decoded;
	}

private:
	// Validate per-copy source visibility and the common transfer-to-host tail.
	// BatchValidator has already checked the packet payload and scratch address.
	static bool RecordPairedReadbackSync(StagedDrawAnalysis& staged, const SourceLocation& site,
		const uint32_t* words, bool scratchWrite, bool terminalDisable)
	{
		const size_t count = IntelN100Gen12BatchValidator::kPipeControlDwordCount;
		const uint32_t flags = words[1];
		const size_t primitiveDwords = IntelN100Gen12PrimitiveDecoder::kRectListClearDwordCount;
		if (staged.count < 2) {
			auto& sync = staged.copySync[staged.count];
			if (scratchWrite && flags == UINT32_C(0x00105002) && words[4] == 1 && words[5] == 0
				&& !sync.renderFlush.valid && (staged.count == 0 || site.dwordOffset
					== staged.operations[0].sourceLocations.primitivePacket.dwordOffset + primitiveDwords)) {
				sync.renderFlush = site;
				return true;
			}
			if (!scratchWrite && flags == UINT32_C(0x00000400) && sync.renderFlush.valid
				&& sync.renderFlush.dwordOffset + count == site.dwordOffset && !sync.textureInvalidate.valid) {
				sync.textureInvalidate = site;
				return true;
			}
			if (scratchWrite && flags == UINT32_C(0x00004000) && words[4] == 0 && words[5] == 0
				&& sync.textureInvalidate.valid && !sync.fetchSync.valid) {
				sync.fetchSync = site;
				return true;
			}
			// The common SBA setup precedes the first copy's source flush.
			return staged.count == 0 && !sync.renderFlush.valid && !scratchWrite && !terminalDisable;
		}
		if (words[0] == UINT32_C(0x7a000204) && flags == UINT32_C(0x10103023)
			&& !staged.readbackFlush.valid && site.dwordOffset
				== staged.operations[1].sourceLocations.primitivePacket.dwordOffset + primitiveDwords) {
			staged.readbackFlush = site;
			return true;
		}
		if (!staged.readbackFlush.valid)
			return false;
		if (flags == UINT32_C(0x00100002))
			return site.dwordOffset == staged.readbackFlush.dwordOffset + count;
		if (terminalDisable && site.dwordOffset == staged.readbackFlush.dwordOffset + 2 * count) {
			staged.terminalDisable = site;
			return true;
		}
		return false;
	}

	static Result InspectBuffers(Workspace& work, IndexedSetup& out,
		const BatchView& source, ClientRangeCheck check, void* context, uint64_t& address)
	{
		auto& g = work.geometryInputs;
		const auto& vb = work.vertexBufferSources[0];
		const auto& ib = work.indexBufferSource;
		const auto& index = ib.buffer;
		address = 0;
		if (!ib.valid || index.indexSize != 4 || index.byteSize != 24
			|| !vb.pointerLocation.valid || vb.pointerLocation.dwordOffset <= out.clears.second.next
			|| !work.vertexInput.HasTwoFloat2Inputs()
			|| work.vertexInput.BuildGeometryInputs(g) != IntelN100Gen12VertexInputState::Success
			|| g.vertexBufferCount != 1 || g.vertexElementCount != 2 || g.urbInputBytes != 32
			|| g.vertexBuffers[0].binding || g.vertexBuffers[0].stride != 16
			|| vb.byteSize != 64 || !IsGpuAddressRange(vb.gpuAddress, vb.byteSize)
			|| (vb.gpuAddress & 3) || (index.gpuAddress & 3)
			|| (vb.gpuAddress < index.gpuAddress + index.byteSize
				&& index.gpuAddress < vb.gpuAddress + vb.byteSize))
			return InvalidGeometry;
		for (size_t i = 0; i < 2; ++i) {
			const auto& e = g.vertexElements[i];
			if (e.binding || e.offset != i * 8 || e.byteSize != 8 || e.alignment != 4)
				return InvalidGeometry;
		}
		auto overlaps = [&](uint64_t base, size_t bytes) {
			const auto& first = out.clears.first.clears.depth.transition.pair;
			const auto& second = out.clears.attachments;
			auto hit = [&](uint64_t a, size_t n) { return base < a + n && a < base + bytes; };
			return hit(source.sourceGpuAddress, source.byteCount)
				|| hit(out.clears.second.writes.address, 8)
				|| hit(first.depth.base, first.depth.bytes) || hit(first.stencil.base, first.stencil.bytes)
				|| hit(second.depth.base, second.depth.bytes) || hit(second.stencil.base, second.stencil.bytes);
		};
		if (overlaps(vb.gpuAddress, vb.byteSize) || overlaps(index.gpuAddress, index.byteSize))
			return OverlappingSourceRange;
		address = vb.gpuAddress;
		if (!check(context, address, vb.byteSize))
			return OwnerRejected;
		address = index.gpuAddress;
		if (!check(context, address, index.byteSize))
			return OwnerRejected;
		out.vertex = vb;
		out.index = ib;
		return Success;
	}

	struct PrefixWalk {
		DepthClearPrefix* depth;
		ClearPairPrefix* clears;
		FirstPassPrefix* first;
		SecondClearPrefix* second;
		IndexedSetup* indexed;
		const DepthState::Extent* extent = NULL;
	};

	template<class Output>
	static Result InspectPrefix(const BatchView& view, ClientRangeCheck rangeCheck,
		void* rangeContext, Workspace& workspace, StagedDrawAnalysis& temporary,
		Report* report, RenderStageState::BtpAlignmentMode mode, uint64_t scratch,
		PrefixWalk walk, Output& output)
	{
		output = {};
		memset(&temporary, 0, sizeof(temporary));
		temporary.twoPass = true;
		temporary.sceneDepthClear = true;
		const Result result = AnalyzeCommands(&view, 1, rangeCheck, rangeContext,
			workspace, NULL, report, mode, NULL, NULL, scratch, &temporary, NULL, NULL, &walk);
		memset(&temporary, 0, sizeof(temporary));
		if (result != Success)
			output = {};
		return result;
	}

	static Result AnalyzeCommands(const BatchView* views, size_t viewCount,
		ClientRangeCheck rangeCheck, void* rangeContext, Workspace& workspace,
		Analysis* analysis, Report* report,
		RenderStageState::BtpAlignmentMode btpAlignmentMode,
		IndexSnapshotRead indexSnapshotRead, void* indexSnapshotContext,
		uint64_t scratchAddress, StagedDrawAnalysis* staged,
		const PushConstantPolicy::ExternalSourceResolver* externalConstant = NULL,
		TransferRun* run = NULL, PrefixWalk* walk = NULL)
	{
		// Only the indexed owner-image walk has a separately frozen extent.
		// Legacy staged draws retain the original whole-tile policy.
		const auto* frameExtent = walk && walk->indexed ? walk->extent : NULL;
		auto* prefix = walk ? walk->depth : NULL;
		auto* pair = walk ? walk->clears : NULL;
		auto* pass = walk ? walk->first : NULL;
		bool secondPass = false;
		if (analysis != NULL)
			*analysis = {};
		InitializeReport(report);
		if (views == NULL || rangeCheck == NULL || viewCount == 0)
			return Finish(report, InvalidArgument, 0, 0, 0, 0, 0);
		if (viewCount > kMaxSegments)
			return Finish(report, CapacityExceeded, kMaxSegments, 0, 0, 0, 0);

		size_t totalDwords = 0;
		size_t dwordCounts[kMaxSegments] = {};
		for (size_t segment = 0; segment < viewCount; ++segment) {
			const BatchView& view = views[segment];
			if (view.dwords == NULL || ((uintptr_t)view.dwords & 3) != 0
				|| view.byteCount == 0 || (view.byteCount & 3) != 0)
				return Finish(report, InvalidArgument, segment, 0, 0, 0, 0);
			if (view.byteCount - 1
				> UINTPTR_MAX - (uintptr_t)view.dwords)
				return Finish(report, InvalidArgument, segment, 0, 0, 0, 0);
			if (!IsGpuAddressRange(view.sourceGpuAddress, view.byteCount)
				|| (view.sourceGpuAddress & 7) != 0)
				return Finish(report, InvalidAddress, segment, 0, 0, 0,
					view.sourceGpuAddress);

			dwordCounts[segment] = view.byteCount / sizeof(uint32_t);
			const size_t dwordsBeforeCapacity = kMaxDwords - totalDwords;
			if (dwordCounts[segment] > dwordsBeforeCapacity)
				return Finish(report, CapacityExceeded, segment,
					dwordsBeforeCapacity, view.dwords[dwordsBeforeCapacity], 0,
					view.sourceGpuAddress);
			totalDwords += dwordCounts[segment];

			const uint64_t end = view.sourceGpuAddress
				+ (uint64_t)view.byteCount;
			for (size_t previous = 0; previous < segment; ++previous) {
				const uint64_t previousEnd = views[previous].sourceGpuAddress
					+ (uint64_t)views[previous].byteCount;
				if (view.sourceGpuAddress < previousEnd
					&& views[previous].sourceGpuAddress < end)
					return Finish(report, OverlappingSourceRange, segment, 0,
						0, 0, view.sourceGpuAddress);
			}
		}

		// Reconstruct in place so repeated analysis cannot carry state and
		// resetting the workspace needs no second large temporary.
		workspace.~Workspace();
		new (&workspace) Workspace();
		IntelN100Gen12VertexInputState& vertexInput = workspace.vertexInput;
		RenderStageState::State& renderStages = workspace.renderStages;
		StateBaseAddressState& sba = workspace.stateBaseAddress;
		SourceLocations& sourceLocations = workspace.sourceLocations;
		PushConstantReference* pushConstants = workspace.pushConstants;
		VertexBufferSource* vertexBufferSources = workspace.vertexBufferSources;
		IndexBufferSource& indexBufferSource = workspace.indexBufferSource;
		DrawDynamicReference sceneScissor = {};
		size_t vertexBufferSourceCount = 0;
		bool vfComponentPackingEnabled = false;
		bool indexedCut16 = false;
		bool vfComponentPackingKnown = false;
		bool topologyKnown = false;
		bool setupStateSeen = false;
		bool setupOnlyUnsupportedState = false;
		bool depthSyncRequired = false;
		bool singleViewportKnown = false;
		bool dynamicRaster = false;
		bool singleReplica = false;
		bool streamoutDisabled = false;
		bool depthStencilDisabled = false;
		DrawDepthState depth = {};
		DepthState::Footprint clearedDepth = {};
		bool activeDepthSyncRequired = false;
		bool depthClearFlushRequired = false;
		bool paddedFrameProbe = false;
		bool singleSampleKnown = false;
		bool rectListClearClipSeen = false;
		bool rectListClearSfSeen = false;
		bool rectListClearRasterSeen = false;
		bool rectListClearReplicationSeen = false;
		uint32_t disabledConstantStages = 0;
		bool pixelExtraKnown = false;
		bool pixelExtraValid = false;
		bool rectListCopyPixel = false;
		bool psBlendKnown = false;
		uint32_t psBlend = 0;
		bool urbAllocationSeen = false;
		size_t vertexUrbEntryBytes = 0;
		VertexWindows windows = {};
		bool auxLowKnown = false;
		bool auxHighKnown = false;
		uint32_t auxLow = 0;
		uint32_t auxHigh = 0;
		bool bindlessLowKnown = false;
		bool bindlessHighKnown = false;
		uint32_t bindlessLow = 0;
		uint32_t bindlessHigh = 0;
		bool cpsPointerKnown = false;
		uint32_t cpsPointer = 0;
		uint32_t topology = 0;
		// Keep the legacy packet budget for ordinary command ranges.
		const size_t packetLimit = totalDwords <= kLegacyDwords ? kMaxPackets
			: kMaxPackets * (totalDwords <= kSmallPrimaryDwords
				? kSmallPrimaryDwords / kLegacyDwords : kMaxDwords / kLegacyDwords);
		SourceLocation transferSetupSync = {};
		SourceLocation fetchSync = {};
		SourceLocation lastInvalidate = {};
		bool finalFlush = false;
		Analysis& candidate = workspace.candidate;

		for (size_t segment = 0; segment < viewCount; ++segment) {
			const uint32_t* words = views[segment].dwords;
			const size_t dwordCount = dwordCounts[segment];
			size_t offset = 0;
			bool terminalSeen = false;
			bool precedingScoreboardStall = false;

			while (offset < dwordCount) {
				if (candidate.packetCount >= packetLimit)
					return Finish(report, CapacityExceeded, segment, offset,
						words[offset], candidate.packetCount, 0);

				const uint32_t packet = words[offset];
				const size_t remaining = dwordCount - offset;
				if (pass != NULL && staged->count == 3) {
					const auto& draw = staged->operations[2];
					const auto& ps = draw.renderStages.pixel;
					const auto& vs = draw.renderStages.vertex;
					const auto& push = draw.pushConstants[1];
					const auto& ranges = push.packet.ranges;
					if (!pass->pixelInputs || !draw.sourceLocations.pixelKernelPointer[0].valid
						|| draw.sourceLocations.pixelKernelPointer[0].dwordOffset <= pair->next
						|| !draw.captured || draw.rectangleClear || draw.indexed
						|| draw.directDraw.firstVertex || draw.directDraw.vertexCount != 3
						|| draw.fetchRangeCount || draw.depth.access.write || draw.depth.access.test
						|| !vs.enabled || !vs.simd8DispatchEnabled || vs.bindingTableEntryCount
						|| !windows.HasSingleInputBlock() || !ps.active || !ps.dispatchEnabled[0]
						|| ps.dispatchEnabled[1] || ps.dispatchEnabled[2] || ps.dualSimd8Enabled
						|| !ps.bindingTablePointerKnown || !ps.samplerPointerKnown
						|| ps.bindingTableEntryCount != 3 || draw.pushConstants[0].valid
						|| !push.valid || push.packetLocation.dwordOffset < pair->next
						|| ranges[0].bytes || ranges[1].bytes || ranges[2].bytes
						|| ranges[3].bytes != 64 || !IntelN100Gen12DepthStencilRebind::IsRenderFlush(
							words + offset, remaining, scratchAddress))
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					auto& scratch = candidate.scratchWrites;
					if (packetLimit - candidate.packetCount < 2 || scratch.count >= kMaxScratchWrites)
						return Finish(report, CapacityExceeded, segment, offset,
							packet, candidate.packetCount, 0);
					scratch.destinations[scratch.count++] = {true, segment, offset + 2};
					pass->writes = scratch;
					pass->primitive = draw.sourceLocations.primitivePacket.dwordOffset;
					pass->flush = offset;
					pass->next = offset + 12;
					pass->vertexKernel = vs.kernelStartPointer;
					pass->pixelKernel = ps.kernelStartPointer[0];
					pass->table = ps.bindingTablePointerOffset;
					pass->sampler = ps.samplerStatePointerOffset;
					pass->constants = ranges[3].address;
					if (walk->second) {
						// Start a new pair of draws. Preserve command state, range
						// accounting and the first pass scratch destinations.
						offset = pass->next;
						candidate.packetCount += 2;
						precedingScoreboardStall = false;
						staged->count = 0;
						staged->clearFlush = staged->depthClearFlush = {};
						secondPass = true;
						pass = NULL;
						pair = &walk->second->second;
						prefix = &pair->depth;
						continue;
					}
					return Finish(report, Success, segment, pass->next, 0,
						candidate.packetCount + 2, 0);
				}
				if (pair != NULL && staged->count == 2 && !pair->next) {
					const auto& color = staged->operations[1];
					using Rebind = IntelN100Gen12DepthStencilRebind;
					if (!pair->depth.next || !color.rectangleClear || offset < 37
						|| offset - 37 < pair->depth.next || remaining < 36)
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					if (secondPass) {
						Rebind::Result bound;
						if (!Rebind::Decode(words, dwordCount, pair->depth.setup, offset,
								Rebind::AfterColorClear, scratchAddress, bound, frameExtent)
							|| bound.clearFlush != pair->depth.flush)
							return Finish(report, UnsupportedPacket, segment, offset,
								packet, candidate.packetCount, 0);
						const auto& prior = walk->second->first.clears.depth.transition.pair;
						const auto& stencil = bound.stencil;
						// Decode proves the second pair contiguous. The first
						// transition permits independent plane placements.
						auto aliases = [&](const DepthState::Footprint& plane) {
							return plane.base < stencil.base + stencil.bytes
								&& bound.depth.base < plane.base + plane.bytes;
						};
						if (aliases(prior.depth) || aliases(prior.stencil))
							return Finish(report, OverlappingSourceRange, segment, offset,
								packet, candidate.packetCount, bound.depth.base);
						const auto& source = views[segment];
						if (stencil.base < source.sourceGpuAddress + source.byteCount
							&& source.sourceGpuAddress < stencil.base + stencil.bytes)
							return Finish(report, OverlappingSourceRange, segment, offset + 8,
								words[offset + 8], candidate.packetCount, stencil.base);
						if (!rangeCheck(rangeContext, stencil.base, stencil.bytes))
							return Finish(report, OwnerRejected, segment, offset + 8,
								words[offset + 8], candidate.packetCount, stencil.base);
						walk->second->attachments = {bound.depth, bound.stencil};
					} else if (!Rebind::IsNullRestore(words + offset - 37, remaining + 37,
							scratchAddress))
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					auto& scratch = candidate.scratchWrites;
					if (packetLimit - candidate.packetCount < 6 || scratch.count >= kMaxScratchWrites)
						return Finish(report, CapacityExceeded, segment, offset,
							packet, candidate.packetCount, 0);
					scratch.destinations[scratch.count++] = {true, segment, offset + 26};
					pair->writes = scratch;
					pair->color = color.sourceLocations.primitivePacket.dwordOffset;
					pair->restore = offset;
					pair->next = offset + 36;
					if (pass != NULL || (secondPass && walk->indexed)) {
						if (secondPass)
							psBlendKnown = false;
						staged->clearFlush = {true, segment, offset + 30};
						candidate.packetCount += 6;
						offset = pair->next;
						precedingScoreboardStall = false;
						continue;
					}
					return Finish(report, Success, segment, pair->next, 0,
						candidate.packetCount + 6, 0);
				}
				if (prefix != NULL && depthClearFlushRequired) {
					using Rebind = IntelN100Gen12DepthStencilRebind;
					Rebind::Transition transition;
					if (!staged || staged->count != 1 || !staged->operations[0].depth.clear
						|| !Rebind::DecodeAfterClear(words + offset, remaining,
							clearedDepth, scratchAddress, transition, false, frameExtent))
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					if (transition.packets > packetLimit - candidate.packetCount)
						return Finish(report, CapacityExceeded, segment, offset,
							packet, candidate.packetCount, 0);
					// The immutable command range includes the unparsed suffix.
					// The owner separately checks aliases through other mappings.
					const auto& source = views[segment];
					auto overlaps = [&](uint64_t base, size_t size) {
						return size && base < source.sourceGpuAddress + source.byteCount
							&& source.sourceGpuAddress < base + size;
					};
					const auto& stencil = transition.pair.stencil;
					// Only the first pass rebinds before its depth flush.
					if (walk->second && (secondPass ? stencil.bytes != 0 : !stencil.bytes))
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					if (overlaps(scratchAddress, 8) || overlaps(clearedDepth.base, clearedDepth.bytes)
						|| overlaps(stencil.base, stencil.bytes))
						return Finish(report, OverlappingSourceRange, segment, offset,
							packet, candidate.packetCount, source.sourceGpuAddress);
					if (!rangeCheck(rangeContext, scratchAddress, 8))
						return Finish(report, OwnerRejected, segment, offset,
							packet, candidate.packetCount, scratchAddress);
					if (stencil.bytes && !rangeCheck(rangeContext, stencil.base, stencil.bytes))
						return Finish(report, OwnerRejected, segment, offset + 8,
							words[offset + 8], candidate.packetCount, stencil.base);
					const auto& clear = staged->operations[0];
					*prefix = {transition, clear.depth.setup.dwordOffset,
						clear.sourceLocations.primitivePacket.dwordOffset,
						offset + transition.flushOffset, offset + transition.dwords};
					if (pair != NULL) {
						auto& scratch = candidate.scratchWrites;
						const size_t writes = stencil.bytes ? 2 : 1;
						if (scratch.count > kMaxScratchWrites - writes)
							return Finish(report, CapacityExceeded, segment, offset,
								packet, candidate.packetCount, scratchAddress);
						if (stencil.bytes)
							scratch.destinations[scratch.count++] = {true, segment, offset + 26};
						scratch.destinations[scratch.count++] = {true, segment, prefix->flush + 2};
						staged->depthClearFlush = {true, segment, prefix->flush};
						depthClearFlushRequired = false;
						precedingScoreboardStall = false;
						candidate.packetCount += transition.packets;
						offset = prefix->next;
						continue;
					}
					return Finish(report, Success, segment, prefix->next, 0,
						candidate.packetCount + transition.packets, 0);
				}
				if (paddedFrameProbe && depthClearFlushRequired && packet != kDepthBufferHeader)
					return Finish(report, UnsupportedPacket, segment, offset,
						packet, candidate.packetCount, 0);
				if ((activeDepthSyncRequired || depthClearFlushRequired)
					&& !IntelN100Gen12BatchValidator::IsPipeControl(packet)) {
					const auto rejected = Finish(report, UnsupportedPacket, segment, offset,
						packet, candidate.packetCount, 0);
					if (report && depthClearFlushRequired && packet == kDepthBufferHeader
						&& staged && staged->count == 1 && staged->operations[0].depth.clear) {
						using Rebind = IntelN100Gen12DepthStencilRebind;
						Rebind::Transition transition;
						const DepthState::Extent extent = {clearedDepth.width, clearedDepth.height};
						report->depthRebind = Rebind::DecodeAfterClear(words + offset,
							remaining, clearedDepth, scratchAddress, transition, (offset & 1) != 0,
							extent.FitsFrame() ? &extent : NULL)
							&& transition.pair.stencil.bytes != 0;
					}
					return rejected;
				}
				const uint32_t constantHeader = packet & ~UINT32_C(0x7f00);
				if (constantHeader == UINT32_C(0x78150009)
					|| constantHeader == UINT32_C(0x78170009)) {
					if ((sba.knownBaseMask
							& StateBaseAddressState::kDynamicStateBase) == 0
						|| (sba.knownSizeMask
							& StateBaseAddressState::kDynamicStateSize) == 0
						|| sba.values.dynamicStateSizeUnits == 0)
						return Finish(report, IncompleteState, segment, offset,
							packet, candidate.packetCount, 0);
					PushConstantPolicy::Packet decoded = {};
					const uint64_t dynamicBytes =
						(uint64_t)sba.values.dynamicStateSizeUnits << 12;
					if (!PushConstantPolicy::Decode(words + offset, remaining,
							PushConstantPolicy::kMocs,
							sba.values.dynamicState.address, dynamicBytes, decoded,
							externalConstant))
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					for (size_t slot = 0; slot < PushConstantPolicy::kSlotCount; ++slot) {
						const auto& range = decoded.ranges[slot];
						if (range.bytes != 0 && !rangeCheck(rangeContext,
								range.address, range.bytes))
							return Finish(report, OwnerRejected, segment, offset,
								packet, candidate.packetCount, range.address);
					}
					const size_t stage = decoded.stage == PushConstantPolicy::Vertex ? 0 : 1;
					pushConstants[stage] = {true, decoded,
						{true, segment, offset}};
					setupStateSeen = true;
					offset += PushConstantPolicy::kPacketDwords;
					++candidate.packetCount;
					continue;
				}
				if (IntelN100Gen12BatchValidator::IsPipeControl(packet)) {
					const size_t count = IntelN100Gen12BatchValidator::
						kPipeControlDwordCount;
					if (remaining < count)
						return Finish(report, MalformedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					const bool cpsSync = staged != NULL && !staged->textured
						&& !staged->cpsSync.valid
						&& staged->count == staged->TriangleIndex()
						&& remaining >= count + 2 && packet == UINT32_C(0x7a000004)
						&& words[offset + 1] == UINT32_C(0x00020000)
						&& words[offset + 2] == 0 && words[offset + 3] == 0
						&& words[offset + 4] == 0 && words[offset + 5] == 0
						&& words[offset + count] == kCpsPointersHeader
						&& words[offset + count + 1] != 0;
					using Rebind = IntelN100Gen12DepthStencilRebind;
					const bool depthSync = activeDepthSyncRequired || depthClearFlushRequired;
					const bool scratchWrite = depthSync
						? Rebind::DecodeSync(words + offset, remaining, scratchAddress)
							== (activeDepthSyncRequired ? Rebind::SetupSync : Rebind::ClearFlush)
						: IntelN100Gen12BatchValidator::IsPipeControlScratchWrite(
							words + offset, remaining, scratchAddress);
					if (depthSync) {
						if (!scratchWrite)
							return Finish(report, UnsupportedPacket, segment, offset,
								packet, candidate.packetCount, 0);
						if (activeDepthSyncRequired)
							depth.setupSync = {true, segment, offset};
						else
							staged->depthClearFlush = {true, segment, offset};
						activeDepthSyncRequired = false;
						depthClearFlushRequired = false;
					}
					// A setup-only stream may invalidate indirect state only at
					// its end. The exact paired sequence has no post-sync write.
					const bool terminalSetup = staged == NULL && viewCount == 1
						&& candidate.drawCount == 0 && setupStateSeen
						&& !setupOnlyUnsupportedState;
					const bool terminalDisable = (terminalSetup || candidate.drawCount == 1
						|| (run != NULL && run->count != 0)
						|| (staged != NULL && staged->count == staged->ExpectedCount()))
						&& segment + 1 == viewCount
						&& IntelN100Gen12BatchValidator::IsTerminalIndirectStateDisable(
							words + offset, remaining, precedingScoreboardStall);
					if (scratchWrite) {
						// The second rebind closes the setup write list.
						if (secondPass && pair->next)
							return Finish(report, UnsupportedPacket, segment, offset,
								packet, candidate.packetCount, scratchAddress);
						ScratchWrites& scratch = candidate.scratchWrites;
						if (run == NULL && scratch.count == kMaxScratchWrites)
							return Finish(report, CapacityExceeded, segment, offset,
								packet, candidate.packetCount, scratchAddress);
						scratch.address = scratchAddress;
						if (run == NULL)
							scratch.destinations[scratch.count++] = {true, segment, offset + 2};
						depthSyncRequired = false;
					} else if (depthSyncRequired
						|| (!IntelN100Gen12BatchValidator::IsPipeControlBarrier(
								words + offset, remaining) && !terminalDisable && !cpsSync)) {
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					}
					if (run != NULL) {
						const uint32_t flags = words[offset + 1];
						const SourceLocation site = {true, segment, offset};
						if (scratchWrite && packet == 0x7a000004 && flags == 0x105002
							&& words[offset + 4] == 1 && words[offset + 5] == 0
							&& run->count == 0 && !fetchSync.valid && !transferSetupSync.valid
							&& remaining >= 2 * count
							&& words[offset + count] == 0x7a000004
							&& words[offset + count + 1] == 0x400
							&& IntelN100Gen12BatchValidator::IsPipeControlBarrier(
								words + offset + count, remaining - count)) {
							transferSetupSync = site;
						} else if (scratchWrite && flags == 0x4000 && words[offset + 4] == 0
							&& words[offset + 5] == 0 && !fetchSync.valid
							&& (run->count == 0 || (lastInvalidate.valid && !finalFlush))) {
							fetchSync = site;
						} else if (run->count != 0 && !fetchSync.valid) {
							Transfer& last = run->transfers[run->count - 1];
							const size_t primitive = last.draw.sourceLocations.primitivePacket.dwordOffset;
							if (scratchWrite && packet == 0x7a000204 && flags == 0x107003
								&& words[offset + 4] == 1 && words[offset + 5] == 0
								&& offset == primitive + 7) {
								last.renderFlush = site;
							} else if (!scratchWrite && packet == 0x7a000204
								&& flags == 0x10103023 && offset == primitive + 7) {
								last.renderFlush = site;
								last.hostFlush = finalFlush = true;
							} else if (!scratchWrite && last.renderFlush.valid
								&& offset == last.renderFlush.dwordOffset + count
								&& ((packet == 0x7a000004 && (flags == 0x400 || flags == 0x408))
									|| (packet == 0x7a000404 && flags == 0x418)
									|| (last.hostFlush && packet == 0x7a000004 && flags == 0x100002))
								&& last.hostFlush == (flags == 0x100002)) {
								last.invalidate = lastInvalidate = site;
								last.invalidateFlags = flags;
								finalFlush = last.hostFlush || flags == 0x418;
							} else if (finalFlush && terminalDisable
								&& offset == lastInvalidate.dwordOffset + (last.hostFlush ? count : 2 * count)) {
								run->terminalDisable = site;
							} else if (last.hostFlush || !finalFlush || flags != 0x100002
								|| offset != lastInvalidate.dwordOffset + count) {
								return Finish(report, UnsupportedPacket, segment, offset,
									packet, candidate.packetCount, 0);
							}
						} else if (scratchWrite || fetchSync.valid || terminalDisable) {
							return Finish(report, UnsupportedPacket, segment, offset,
								packet, candidate.packetCount, 0);
						}
					}
					if (staged != NULL) {
						const uint32_t flags = words[offset + 1];
						const SourceLocation site = {true, segment, offset};
						if (staged->pairedReadback) {
							if (!RecordPairedReadbackSync(*staged, site, words + offset, scratchWrite, terminalDisable))
								return Finish(report, UnsupportedPacket, segment, offset,
									packet, candidate.packetCount, 0);
						} else if (cpsSync) {
							staged->cpsSync = site;
						} else if (staged->textured && staged->count == staged->ClearIndex()) {
							if (scratchWrite && flags == UINT32_C(0x00107003)) {
								staged->uploadFlush = site;
								staged->uploadInvalidate = {};
							} else if (staged->uploadFlush.valid && flags == UINT32_C(0x00000408)) {
								staged->uploadInvalidate = site;
							}
						} else if (staged->twoPass
							&& staged->count == staged->LastSceneDrawIndex() + 1
							&& scratchWrite && flags == UINT32_C(0x00105002)) {
							staged->renderFlush = site;
							staged->samplerInvalidate = {};
						} else if (staged->twoPass
							&& staged->count == staged->LastSceneDrawIndex() + 1
							&& staged->renderFlush.valid
							&& flags == UINT32_C(0x00000408)) {
							staged->samplerInvalidate = site;
						} else if (staged->twoPass
							&& staged->count == staged->SecondClearIndex() + 1
							&& IntelN100Gen12BatchValidator::IsColorClearToDrawBarrier(
								words + offset, remaining)) {
							staged->secondClearFlush = site;
						} else if (staged->twoPass && !staged->dualColorTargets
							&& staged->count == staged->ReadbackIndex()
							&& packet == UINT32_C(0x7a000004) && scratchWrite
							&& flags == UINT32_C(0x00105002)) {
							staged->twoPassReadback = true;
							staged->secondRenderFlush = site;
							staged->readbackInvalidate = {};
						} else if (staged->twoPassReadback && staged->count == staged->ReadbackIndex()
							&& packet == UINT32_C(0x7a000004) && flags == UINT32_C(0x00000400)) {
							staged->readbackInvalidate = site;
						} else if (staged->twoPassReadback && staged->count == staged->ExpectedCount()
							&& packet == UINT32_C(0x7a000204) && flags == UINT32_C(0x10103023)) {
							staged->readbackFlush = site;
						} else if (staged->twoPass && !staged->twoPassReadback
							&& staged->count == staged->ExpectedCount() && flags == UINT32_C(0x00103001)) {
							staged->secondRenderFlush = site;
						} else if (staged->twoPass && staged->count == staged->ExpectedCount()
							&& terminalDisable && staged->secondRenderFlush.valid
							&& (!staged->twoPassReadback || staged->readbackFlush.valid)) {
							staged->terminalDisable = site;
						} else if (staged->dualColorTargets && staged->count == staged->SecondSceneClearIndex()
							&& IntelN100Gen12BatchValidator::IsColorClearToDrawBarrier(
								words + offset, remaining)) {
							staged->firstSceneClearFlush = site;
						} else if (staged->count == staged->TriangleIndex()
							&& IntelN100Gen12BatchValidator::IsColorClearToDrawBarrier(
								words + offset, remaining)) {
							staged->clearFlush = site;
						} else if (!staged->twoPass && staged->count == staged->ReadbackIndex() && scratchWrite
							&& flags == UINT32_C(0x00105002)) {
							staged->renderFlush = site;
							staged->samplerInvalidate = {};
						} else if (!staged->twoPass && !staged->textured
							&& staged->count == staged->ReadbackIndex()
							&& staged->TriangleIndex() == 1
							&& staged->operations[staged->ClearIndex()].rectangleClear
							&& staged->operations[staged->TriangleIndex()].singleDirectDraw
							&& flags == UINT32_C(0x00103001)) {
							staged->attachmentOnly = true;
							staged->renderFlush = site;
						} else if (!staged->twoPass && staged->count == staged->ReadbackIndex() && staged->renderFlush.valid
							&& flags == UINT32_C(0x00000400)) {
							staged->samplerInvalidate = site;
						} else if (!staged->twoPass && staged->count == staged->ExpectedCount()
							&& terminalDisable
							&& (!staged->attachmentOnly || staged->renderFlush.valid)) {
							staged->terminalDisable = site;
						}
					}
					precedingScoreboardStall =
						IntelN100Gen12BatchValidator::IsScoreboardStall(words + offset,
							remaining);
					offset += count;
					++candidate.packetCount;
					continue;
				}
				precedingScoreboardStall = false;
				const bool nullDepthState = packet == kDepthBufferHeader
					|| packet == kStencilBufferHeader || packet == kHierDepthBufferHeader
					|| packet == kClearParamsHeader;
				if (depthSyncRequired && !nullDepthState)
					return Finish(report, UnsupportedPacket, segment, offset,
						packet, candidate.packetCount, 0);
				if (packet == kUrbAllocationVsHeader) {
					if (urbAllocationSeen || (staged == NULL && run == NULL && candidate.drawCount != 0))
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					size_t failingDword = 0, groupDwords = 0;
					const Result result = DecodeUrbAllocationGroup(words + offset,
						remaining, vertexUrbEntryBytes, failingDword, groupDwords);
					if (result != Success)
						return Finish(report, result, segment, offset + failingDword,
							words[offset + failingDword], candidate.packetCount, 0);
					const size_t packets = kUrbStageCount + groupDwords
						- kUrbStageCount * kUrbAllocationDwords;
					if (packets > packetLimit - candidate.packetCount)
						return Finish(report, CapacityExceeded, segment, offset,
							packet, candidate.packetCount, 0);
					urbAllocationSeen = true;
					offset += groupDwords;
					candidate.packetCount += packets;
					continue;
				}
				if (packet == kIndexBufferHeader) {
					if (remaining < kIndexBufferDwordCount)
						return Finish(report, MalformedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					const uint32_t control = words[offset + 1];
					const uint32_t indexFormat = (control >> 8) & 3;
					if ((control & ~kIndexBufferControlMask) != 0
						|| (control & kIndexBufferMocsMask) == 0
						|| (control & kIndexBufferL3BypassDisable) == 0
						|| (indexFormat != kIndexFormatWord
							&& indexFormat != kIndexFormatDword)
						|| words[offset + 4] == 0)
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					const uint64_t encoded = ((uint64_t)words[offset + 3] << 32)
						| words[offset + 2];
					uint64_t address = 0;
					if (!NormalizeBufferAddress(encoded, address)
						|| !IsGpuAddressRange(address, words[offset + 4]))
						return Finish(report, InvalidAddress, segment, offset,
							packet, candidate.packetCount, encoded);
					indexBufferSource.valid = true;
					indexBufferSource.buffer.gpuAddress = address;
					indexBufferSource.buffer.byteSize = words[offset + 4];
					indexBufferSource.buffer.indexSize =
						indexFormat == kIndexFormatWord ? 2 : 4;
					indexBufferSource.addressLocation = {true, segment,
						offset + 2};
					indexBufferSource.sizeLocation = {true, segment,
						offset + 4};
					indexBufferSource.formatLocation = {true, segment,
						offset + 1};
					setupStateSeen = true;
					setupOnlyUnsupportedState = true;
					offset += kIndexBufferDwordCount;
					++candidate.packetCount;
					continue;
				}
				if (IsMiNoop(packet)) {
					if ((packet & kMiNoopRegisterWriteEnable) != 0)
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					++offset;
					++candidate.packetCount;
					continue;
				}

				if (packet == kMiBatchBufferEnd) {
					if (segment + 1 != viewCount || remaining != 1)
						return Finish(report, InvalidChain, segment, offset,
							packet, candidate.packetCount, 0);
					++offset;
					++candidate.packetCount;
					terminalSeen = true;
					break;
				}

				if (IsMiBatchBufferStart(packet)) {
					if (packet != kMiBatchBufferStartHeader || remaining < 3)
						return Finish(report, MalformedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					const uint64_t target = ((uint64_t)words[offset + 2] << 32)
						| words[offset + 1];
					if ((words[offset + 1] & 7) != 0
						|| (words[offset + 2] >> 16) != 0
						|| target >= kAddressLimit)
						return Finish(report, InvalidAddress, segment, offset,
							packet, candidate.packetCount, target);
					if (segment + 1 >= viewCount
						|| target != views[segment + 1].sourceGpuAddress)
						return Finish(report, InvalidChain, segment, offset,
							packet, candidate.packetCount, target);
					if (remaining > 4)
						return Finish(report, InvalidChain, segment, offset + 4,
							words[offset + 4], candidate.packetCount, target);
					if (remaining == 4 && words[offset + 3] != 0)
						return Finish(report, InvalidChain, segment, offset + 3,
							words[offset + 3], candidate.packetCount, target);
					const size_t packetCount = remaining == 4 ? 2 : 1;
					if (packetCount > packetLimit - candidate.packetCount)
						return Finish(report, CapacityExceeded, segment, offset,
							packet, candidate.packetCount, target);
					candidate.packetCount += packetCount;
					terminalSeen = true;
					break;
				}

				if (IsVertexBufferPacket(packet)) {
					IntelN100Gen12VertexInputDecoder::VertexBufferRecord records[
						IntelN100Gen12VertexInputState::kMaxBindings] = {};
					size_t recordCount = 0;
					size_t packetDwordCount = 0;
					const IntelN100Gen12VertexInputDecoder::Result decoded =
						IntelN100Gen12VertexInputDecoder::DecodeVertexBuffers(
							words + offset, remaining, records,
							IntelN100Gen12VertexInputState::kMaxBindings,
							recordCount, packetDwordCount);
					if (decoded == IntelN100Gen12VertexInputDecoder::OutputCapacityExceeded)
						return Finish(report, CapacityExceeded, segment, offset,
							packet, candidate.packetCount, 0);
					if (decoded != IntelN100Gen12VertexInputDecoder::Success)
						return Finish(report, MalformedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					for (size_t i = 0; i < recordCount; ++i) {
						uint64_t& address = records[i].bufferStartingAddress;
						if (!NormalizeBufferAddress(address, address))
							return Finish(report, InvalidAddress, segment, offset,
								packet, candidate.packetCount, address);
					}
					if (vertexInput.ApplyVertexBuffers(records, recordCount)
							!= IntelN100Gen12VertexInputState::Success)
						return Finish(report, MalformedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					setupStateSeen = true;
					setupOnlyUnsupportedState = true;
					for (size_t i = 0; i < recordCount; ++i) {
						const IntelN100Gen12VertexInputDecoder::VertexBufferRecord& r
							= records[i];
						if (r.vertexBufferIndex >= Geometry::kMaxVertexBindings)
							return Finish(report, CapacityExceeded, segment, offset,
								packet, candidate.packetCount, 0);
						VertexBufferSource& source = vertexBufferSources[
							r.vertexBufferIndex];
						source.binding = r.vertexBufferIndex;
						source.gpuAddress = r.bufferStartingAddress;
						source.byteSize = r.bufferSize;
						source.pointerLocation = {true, segment, offset + 2 + i * 4};
						source.sizeLocation = {true, segment, offset + 4 + i * 4};
						if (vertexBufferSourceCount <= r.vertexBufferIndex)
							vertexBufferSourceCount = r.vertexBufferIndex + 1;
					}
					offset += packetDwordCount;
					++candidate.packetCount;
					continue;
				}

				if (IsVertexElementPacket(packet)) {
					IntelN100Gen12VertexInputDecoder::VertexElementRecord records[
						IntelN100Gen12VertexInputState::kMaxElements] = {};
					size_t recordCount = 0;
					size_t packetDwordCount = 0;
					const IntelN100Gen12VertexInputDecoder::Result decoded =
						IntelN100Gen12VertexInputDecoder::DecodeVertexElements(
							words + offset, remaining, records,
							IntelN100Gen12VertexInputState::kMaxElements,
							recordCount, packetDwordCount);
					if (decoded == IntelN100Gen12VertexInputDecoder::OutputCapacityExceeded)
						return Finish(report, CapacityExceeded, segment, offset,
							packet, candidate.packetCount, 0);
					if (decoded != IntelN100Gen12VertexInputDecoder::Success
						|| vertexInput.ReplaceVertexElements(records, recordCount)
							!= IntelN100Gen12VertexInputState::Success)
						return Finish(report, MalformedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					setupStateSeen = true;
					setupOnlyUnsupportedState = true;
					offset += packetDwordCount;
					++candidate.packetCount;
					continue;
				}

				if ((packet & UINT32_C(0xffff0000)) == kVfHeader) {
					if (remaining < 2
						|| (packet & ~kVfControlMask) != kVfHeader)
						return Finish(report, MalformedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					indexedCut16 = (packet & kIndexedCutEnable) != 0;
					if ((packet & kVfUnsupportedControls) != 0
						|| (indexedCut16 && (staged == NULL || !staged->sceneDepthClear
							|| words[offset + 1] != UINT16_MAX)))
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					// A disabled cut control leaves its payload inactive.
					vfComponentPackingEnabled =
						(packet & kVfComponentPackingEnable) != 0;
					setupStateSeen = true;
					setupOnlyUnsupportedState = true;
					offset += 2;
					++candidate.packetCount;
					continue;
				}

				if ((packet & UINT32_C(0xffff0000)) == UINT32_C(0x78550000)) {
					if (packet != kVfComponentPackingHeader || remaining < 5)
						return Finish(report, MalformedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					// The payload contains 32 four-bit enables. Packing removes
					// components from the VS payload after the fetch (Mesa
					// brw_compiler.h). Geometry bounds the entire element.
					vfComponentPackingKnown = true;
					setupStateSeen = true;
					setupOnlyUnsupportedState = true;
					offset += 5;
					++candidate.packetCount;
					continue;
				}

				if (packet == kVfInstancingHeader) {
					IntelN100Gen12VfStateDecoder::Instancing decoded = {};
					if (IntelN100Gen12VfStateDecoder::DecodeInstancing(
							words + offset, remaining, decoded)
						!= IntelN100Gen12VfStateDecoder::Success
						|| vertexInput.SetInstancing(decoded.element,
							decoded.enabled, decoded.stepRate)
							!= IntelN100Gen12VertexInputState::Success)
						return Finish(report, MalformedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					setupStateSeen = true;
					setupOnlyUnsupportedState = true;
					offset += IntelN100Gen12VfStateDecoder::kInstancingDwordCount;
					++candidate.packetCount;
					continue;
				}

				if (packet == kVfSystemValuesHeader) {
					IntelN100Gen12VfStateDecoder::SystemValues decoded = {};
					if (IntelN100Gen12VfStateDecoder::DecodeSystemValues(
							words + offset, remaining, decoded)
						!= IntelN100Gen12VfStateDecoder::Success
						|| vertexInput.SetSystemValues(Convert(decoded))
							!= IntelN100Gen12VertexInputState::Success)
						return Finish(report, MalformedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					setupStateSeen = true;
					setupOnlyUnsupportedState = true;
					offset += IntelN100Gen12VfStateDecoder::kSystemValuesDwordCount;
					++candidate.packetCount;
					continue;
				}

				if (packet == kVfExtendedSystemValuesHeader) {
					IntelN100Gen12VfStateDecoder::ExtendedSystemValues decoded = {};
					if (IntelN100Gen12VfStateDecoder::DecodeExtendedSystemValues(
							words + offset, remaining, decoded)
						!= IntelN100Gen12VfStateDecoder::Success
						|| vertexInput.SetExtendedSystemValues(Convert(decoded))
							!= IntelN100Gen12VertexInputState::Success)
						return Finish(report, MalformedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					setupStateSeen = true;
					setupOnlyUnsupportedState = true;
					offset += IntelN100Gen12VfStateDecoder::kExtendedSystemValuesDwordCount;
					++candidate.packetCount;
					continue;
				}

				if (packet == kVfTopologyHeader) {
					uint32_t decodedTopology = 0;
					const auto topologyResult =
						IntelN100Gen12VfTopologyDecoder::Decode(words + offset,
							remaining, decodedTopology);
					if (topologyResult
						!= IntelN100Gen12VfTopologyDecoder::Success) {
						if (IntelN100Gen12VfTopologyDecoder::DecodeRectList(
								words + offset, remaining, decodedTopology)
							!= IntelN100Gen12VfTopologyDecoder::Success)
							return Finish(report, MalformedPacket, segment, offset,
								packet, candidate.packetCount, 0);
					}
					if (candidate.drawState.rectangleClear || candidate.rectangleCopy.valid) {
						const auto rejected = Finish(report, UnsupportedPacket, segment,
							offset, packet, candidate.packetCount, 0);
						if (report && candidate.rectangleCopy.valid)
							report->repeatedRectangleCopy = topologyResult
								!= IntelN100Gen12VfTopologyDecoder::Success;
						return rejected;
					}
					setupOnlyUnsupportedState = true;
					topology = decodedTopology;
					topologyKnown = true;
					candidate.topologyKnown = true;
					candidate.topology = topology;
					sourceLocations.vfTopology = {true, segment, offset + 1};
					offset += IntelN100Gen12VfTopologyDecoder::kDwordCount;
					++candidate.packetCount;
					continue;
				}

				if (topologyKnown && topology == 15
					&& IsRectListClearFixedStatePacket(packet)) {
					if (candidate.drawState.rectangleClear || candidate.rectangleCopy.valid)
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					bool* seen = RectListClearFixedStateFlag(packet,
						rectListClearClipSeen, rectListClearSfSeen,
						rectListClearRasterSeen, rectListClearReplicationSeen);
					if (seen == NULL || *seen || (staged == NULL && run == NULL && candidate.drawCount != 0))
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					size_t packetDwordCount = 0;
					const Result fixedState = DecodeRectListClearFixedStatePacket(
						words + offset, remaining, packetDwordCount);
					if (fixedState != Success)
						return Finish(report, fixedState, segment, offset, packet,
							candidate.packetCount, 0);
					*seen = true;
					if (packet == kClipHeader)
						singleViewportKnown = true;
				else if (packet == kPrimitiveReplicationHeader)
					singleReplica = true;
				setupStateSeen = true;
				setupOnlyUnsupportedState = true;
				offset += packetDwordCount;
				++candidate.packetCount;
				continue;
			}

				// The five Gfx12 binding-table-pointer commands in ANV queue init
				// are emitted as zero defaults. HS/DS/GS do not have draw-state
				// decoders here, so accept only their exact disabled form.
				if (IsDisabledBindingTablePointerPacket(packet)) {
					if (remaining < 2 || (packet & UINT32_C(0xff)) != 0
						|| words[offset + 1] != 0)
						return Finish(report, MalformedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					setupStateSeen = true;
					offset += 2;
					++candidate.packetCount;
					continue;
				}

				if (packet == kCpsPointersHeader) {
					if (remaining < 2)
						return Finish(report, MalformedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					const uint32_t nextPointer = words[offset + 1];
					if ((nextPointer & 31) != 0)
						return Finish(report, MalformedPacket, segment, offset,
							packet, candidate.packetCount, nextPointer);
					if (staged != NULL && (nextPointer != 0 || staged->cpsPointer.valid)) {
						if (staged->cpsPointer.valid || !staged->cpsSync.valid
							|| staged->cpsSync.segmentIndex != segment
							|| staged->cpsSync.dwordOffset + 6 != offset)
							return Finish(report, UnsupportedPacket, segment, offset,
								packet, candidate.packetCount, nextPointer);
						const Result cpsResult = ValidateCpsPointer(nextPointer, sba,
							rangeCheck, rangeContext, IntelN100Gen12CpsGroup::kGroupBytes);
						if (cpsResult != Success)
							return Finish(report, cpsResult, segment, offset,
								packet, candidate.packetCount, nextPointer);
						staged->cpsPointer = {true, segment, offset + 1};
						staged->cpsOffset = nextPointer;
						staged->cpsAddress = sba.values.dynamicState.address + nextPointer;
					}
					cpsPointer = nextPointer;
					cpsPointerKnown = true;
					setupStateSeen = true;
					offset += 2;
					++candidate.packetCount;
					continue;
				}

				if (packet == kStateBaseAddressHeader) {
					StateBaseAddressDecoder::State decoded = {};
					size_t packetDwordCount = 0;
					const StateBaseAddressDecoder::Result sbaResult =
						StateBaseAddressDecoder::Decode(words + offset,
							remaining, decoded, packetDwordCount);
					if (sbaResult != StateBaseAddressDecoder::Success) {
						const Result failure = sbaResult
							== StateBaseAddressDecoder::InvalidAddress
							? InvalidAddress : MalformedPacket;
						return Finish(report, failure, segment, offset, packet,
							candidate.packetCount, 0);
					}
					if (workspace.drawDynamic.count != 0
						&& (decoded.dynamicState.modifyEnable
							|| decoded.dynamicStateSizeModifyEnable))
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					setupStateSeen = true;
					if (decoded.dynamicState.modifyEnable || decoded.dynamicStateSizeModifyEnable)
						sceneScissor = {};
					ApplyStateBaseAddress(decoded, sba);
					if (decoded.surfaceState.modifyEnable)
						sourceLocations.sbaSurface = {true, segment, offset + 4};
					if (decoded.dynamicState.modifyEnable)
						sourceLocations.sbaDynamicState = {true, segment,
							offset + 6};
					if (decoded.dynamicStateSizeModifyEnable)
						sourceLocations.sbaDynamicStateSize = {true, segment,
							offset + 13};
					if (decoded.instruction.modifyEnable)
						sourceLocations.sbaInstruction = {true, segment,
							offset + StateBaseAddressDecoder::kInstructionBaseDword};
					if (decoded.instructionSizeModifyEnable)
						sourceLocations.sbaInstructionSize = {true, segment,
							offset + StateBaseAddressDecoder::kInstructionSizeDword};
					offset += packetDwordCount;
					++candidate.packetCount;
					continue;
				}

				if (IsMiLoadRegisterImmediate(packet)) {
					const uint32_t length = packet & UINT32_C(0xff);
					if ((length != 1 && length != 3)
						|| remaining < (size_t)length + 2)
						return Finish(report, MalformedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					const size_t packetDwordCount = (size_t)length + 2;
					for (size_t i = 1; i < packetDwordCount; i += 2) {
						const uint32_t registerOffset = words[offset + i];
						const uint32_t value = words[offset + i + 1];
						if ((registerOffset & 3) != 0
							|| !ValidSetupRegisterWrite(registerOffset, value))
							return Finish(report, UnsupportedPacket, segment,
								offset, packet, candidate.packetCount, registerOffset);
						if (registerOffset == kAuxTableBaseLowRegister) {
							auxLow = value;
							auxLowKnown = true;
						} else if (registerOffset == kAuxTableBaseHighRegister) {
							auxHigh = value;
							auxHighKnown = true;
						} else if (registerOffset == kBindlessSurfaceBaseLowRegister) {
							bindlessLow = value;
							bindlessLowKnown = true;
						} else if (registerOffset
							== kBindlessSurfaceBaseHighRegister) {
							bindlessHigh = value;
							bindlessHighKnown = true;
						}
					}
					setupStateSeen = true;
					offset += packetDwordCount;
					++candidate.packetCount;
					continue;
				}

				if (packet == kPushConstantAllocVsHeader) {
					if (candidate.packetCount
							> packetLimit - kPushConstantStageCount)
						return Finish(report, CapacityExceeded, segment, offset,
							packet, candidate.packetCount, 0);
					size_t rejectedDword = 0;
					if (!ValidPushConstantAllocation(words + offset, remaining,
							rejectedDword))
						return Finish(report, MalformedPacket, segment,
							offset + rejectedDword, words[offset + rejectedDword],
							candidate.packetCount, 0);
					// This setup path ends before any draw can consume the new
					// allocation. A draw path needs validated stage constant reloads.
					const size_t allocationDwords = 2 * kPushConstantStageCount;
					if (candidate.drawCount != 0 || segment + 1 != viewCount
						|| remaining != allocationDwords + 1
						|| words[offset + allocationDwords] != kMiBatchBufferEnd)
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					setupStateSeen = true;
					offset += allocationDwords;
					candidate.packetCount += kPushConstantStageCount;
					continue;
				}

				const DrawDynamicPolicy::Kind descriptor =
					DrawDynamicPolicy::Identify(packet);
				if (descriptor != DrawDynamicPolicy::kCount) {
					DrawDynamicState& dynamic = workspace.drawDynamic;
					DrawDynamicReference& reference = dynamic.references[descriptor];
					if (remaining < 2)
						return Finish(report, MalformedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					const bool inherited = reference.location.valid && staged != NULL
						&& staged->InheritsGeometryState(staged->count)
						&& reference.location.segmentIndex == segment
						&& reference.location.dwordOffset < staged->operations[staged->count - 1]
							.sourceLocations.primitivePacket.dwordOffset;
					if ((staged == NULL && run == NULL && candidate.drawCount != 0)
						|| (reference.location.valid && !inherited))
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					const uint32_t encoded = words[offset + 1];
					const DrawDynamicPolicy::Descriptor spec =
						DrawDynamicPolicy::Describe(descriptor);
					uint64_t address = 0;
					const Result result = ResolveDrawDynamicRange(encoded, spec,
						sba, rangeCheck, rangeContext, address);
					if (result != Success)
						return Finish(report, result, segment, offset, packet,
							candidate.packetCount, address);
					reference = {{true, segment, offset + 1}, address, encoded};
					if (!inherited)
						++dynamic.count;
					setupStateSeen = true;
					setupOnlyUnsupportedState = true;
					offset += 2;
					++candidate.packetCount;
					if (secondPass && pair->next && walk->indexed
						&& descriptor == DrawDynamicPolicy::kBlend) {
						auto& out = *walk->indexed;
						const auto& vs = renderStages.vertex;
						const auto& ps = renderStages.pixel;
						const auto& sbe = renderStages.sbe;
						if (!out.pixelInputs || !psBlendKnown || !topologyKnown || topology != 4
							|| !urbAllocationSeen || !windows.HasSingleInputBlock()
							|| !windows.Fits(vertexUrbEntryBytes, sbe)
							|| !RenderStageState::ValidateForDraw(renderStages)
							|| !vs.enabled || !vs.simd8DispatchEnabled || vs.bindingTableEntryCount != 2
							|| !ps.active || ps.bindingTableEntryCount != 3 || !ps.dispatchEnabled[0]
							|| ps.dispatchEnabled[1] || ps.dispatchEnabled[2] || ps.dualSimd8Enabled
							|| sbe.outputAttributeCount != 1 || sbe.vertexUrbEntryReadOffset != 1
							|| sbe.vertexUrbEntryReadLength != 1 || !depthStencilDisabled
							|| dynamic.count != DrawDynamicPolicy::kCount - 1 || !sceneScissor.location.valid
							|| dynamic.references[DrawDynamicPolicy::kScissor].location.valid
							|| !sourceLocations.vertexKernelPointer.valid
							|| sourceLocations.vertexKernelPointer.dwordOffset <= pair->next
							|| !sourceLocations.pixelKernelPointer[0].valid
							|| sourceLocations.pixelKernelPointer[0].dwordOffset <= pair->next)
							return Finish(report, IncompleteState, segment, offset - 2,
								packet, candidate.packetCount, 0);
						const Result checked = InspectBuffers(workspace, out, views[segment], rangeCheck,
							rangeContext, address);
						if (checked != Success)
							return Finish(report, checked, segment, offset - 2, packet,
								candidate.packetCount, address);
						out.vertexKernel = vs.kernelStartPointer;
						out.pixelKernel = ps.kernelStartPointer[0];
						out.next = offset;
						return Finish(report, Success, segment, offset, 0, candidate.packetCount, 0);
					}
					continue;
				}

				if (packet == kWmDepthStencilHeader && remaining >= 4
					&& (words[offset + 1] & 3) != 0 && staged != NULL && staged->sceneDepthClear) {
					if (!DepthState::DecodeAccess(words + offset, remaining, depth.access))
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					depth.control = {true, segment, offset};
					depthStencilDisabled = false;
					setupStateSeen = true;
					setupOnlyUnsupportedState = true;
					offset += 4;
					++candidate.packetCount;
					continue;
				}

				if (IsDrawOnlyStatePacket(words + offset, remaining)) {
					size_t packetDwordCount = 0;
					const bool copyPixelExtra = packet == kPixelExtraHeader
						&& remaining >= 2 && topologyKnown && topology == 15
						&& (candidate.drawCount == 0 || staged != NULL || run != NULL)
						&& words[offset + 1] == kRectListCopyPixelExtra;
					const bool interpolated = secondPass && pair->next && walk->indexed;
					const bool inspectInputs = packet == kPixelExtraHeader
						&& (interpolated || (pass && pair->next));
					if (inspectInputs) {
						size_t& site = interpolated ? walk->indexed->pixelInputs : pass->pixelInputs;
						RenderStageState::PixelInputs inputs;
						if (site || RenderStageState::DecodePixelInputs(words + offset,
								remaining, inputs) != RenderStageState::Success || !inputs.valid
							|| inputs.attributes != interpolated || inputs.sourceDepth == interpolated
							|| inputs.sourceW == interpolated || inputs.killsPixel != interpolated)
							return Finish(report, UnsupportedPacket, segment, offset,
								packet, candidate.packetCount, 0);
						site = offset;
					}
					const Result decoded = copyPixelExtra || inspectInputs ? Success
						: DecodeDrawOnlyStatePacket(words + offset, remaining,
							packetDwordCount);
					if (copyPixelExtra || inspectInputs)
						packetDwordCount = 2;
					if (decoded != Success)
						return Finish(report, decoded, segment, offset, packet,
							candidate.packetCount, 0);
					if (packet == kPixelExtraHeader) {
						if (rectListCopyPixel)
							return Finish(report, UnsupportedPacket, segment,
								offset, packet, candidate.packetCount, 0);
						rectListCopyPixel = copyPixelExtra;
						pixelExtraKnown = true;
						pixelExtraValid = (words[offset + 1] & kPixelShaderValid) != 0;
					} else if (packet == kClipHeader)
						singleViewportKnown = true;
					else if (packet == kSfHeader || packet == kRasterHeader)
						dynamicRaster = true;
					else if (packet == kPrimitiveReplicationHeader)
						singleReplica = true;
					else if (packet == kStreamoutHeader)
						streamoutDisabled = true;
					else if (packet == kPsBlendHeader) {
						psBlendKnown = true;
						psBlend = words[offset + 1];
						setupOnlyUnsupportedState = setupOnlyUnsupportedState
							|| DrawDynamicPolicy::BlendEnabled(true, psBlend);
					} else if (packet == kWmDepthStencilHeader) {
						depthStencilDisabled = true;
						depth.control = {true, segment, offset};
						depth.access = {};
					} else if ((packet & ~kConstantAllStageMask) == kConstantAllHeader)
						disabledConstantStages |= packet & kConstantAllStageMask;
					if ((packet & ~kConstantAllStageMask) == kConstantAllHeader) {
						if ((packet & UINT32_C(0x0100)) != 0)
							pushConstants[0] = {};
						if ((packet & UINT32_C(0x1000)) != 0)
							pushConstants[1] = {};
					}
					setupStateSeen = true;
					setupOnlyUnsupportedState = true;
					offset += packetDwordCount;
					++candidate.packetCount;
					continue;
				}

				if (packet == kDepthBufferHeader && remaining >= 2
					&& words[offset + 1] != UINT32_C(0xe1000000)
					&& staged != NULL && staged->sceneDepthClear) {
					const bool firstDepth = candidate.drawCount == 0
						|| (secondPass && !staged->count);
					if (depthSyncRequired || depth.setup.valid
						|| (!firstDepth && staged->count != staged->TriangleIndex()))
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					// Padded planes only classify a frame for a full snapshot
					// parse. They cannot authorize a legacy staged draw.
					if (!DepthState::DecodeSetup(words + offset, remaining, depth.footprint,
							frameExtent)) {
						if (!firstDepth || walk || !report
							|| !DepthState::DecodeFrameSetup(words + offset, remaining, depth.footprint))
							return Finish(report, UnsupportedPacket, segment, offset,
								packet, candidate.packetCount, 0);
						paddedFrameProbe = true;
					}
					if (!firstDepth && !SameDepthFootprint(depth.footprint, clearedDepth))
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					if (!rangeCheck(rangeContext, depth.footprint.base, depth.footprint.bytes))
						return Finish(report, OwnerRejected, segment, offset,
							packet, candidate.packetCount, depth.footprint.base);
					if (packetLimit - candidate.packetCount < 4)
						return Finish(report, CapacityExceeded, segment, offset,
							packet, candidate.packetCount, 0);
					depth.setup = {true, segment, offset};
					activeDepthSyncRequired = true;
					setupStateSeen = true;
					setupOnlyUnsupportedState = true;
					offset += DepthState::kSetupDwords;
					candidate.packetCount += 4;
					continue;
				}

				if (IsSetupStatePacket(packet)) {
					size_t packetDwordCount = 0;
					const Result decoded = DecodeSetupStatePacket(words + offset,
						remaining, packetDwordCount);
					if (decoded != Success)
						return Finish(report, decoded, segment, offset, packet,
							candidate.packetCount, 0);
					setupStateSeen = true;
					if (packet == kMultisampleHeader)
						singleSampleKnown = true;
					if (packet == kDepthBufferHeader) {
						depth.footprint = {};
						depth.setup = {};
						depth.setupSync = {};
					}
					depthSyncRequired = nullDepthState;
					offset += packetDwordCount;
					++candidate.packetCount;
					continue;
				}

				if (IsRenderStagePacket(packet)) {
					size_t packetDwordCount = 0;
					const RenderStageState::Result decoded =
						RenderStageState::ApplyPacket(words + offset, remaining,
							btpAlignmentMode, renderStages, packetDwordCount);
					if (decoded != RenderStageState::Success) {
						const Result failure = decoded
							== RenderStageState::UnsupportedActiveStage
							|| decoded == RenderStageState::UnsupportedUavAccess
							? UnsupportedPacket : MalformedPacket;
						return Finish(report, failure, segment, offset, packet,
							candidate.packetCount, 0);
					}
					setupStateSeen = true;
					if ((packet != UINT32_C(0x78260000)
							&& packet != UINT32_C(0x782a0000))
						|| words[offset + 1] != 0)
						setupOnlyUnsupportedState = true;
					if (packet == UINT32_C(0x78100007)) {
						sourceLocations.vertexKernelPointer = {true, segment,
							offset + 1};
						windows.Set(words[offset + 6], words[offset + 8]);
					} else if (packet == UINT32_C(0x7820000a)) {
						// The pixel-coordinate pass has a single dispatch and
						// two GRFs of push data beginning at r4.
						if (pass && pair->next && (!(words[offset + 6] & (1u << 11))
							|| words[offset + 7] != (4u << 16)))
							return Finish(report, UnsupportedPacket, segment, offset,
								packet, candidate.packetCount, 0);
						sourceLocations.pixelKernelPointer[0] = {true, segment,
							offset + 1};
						sourceLocations.pixelKernelPointer[1] = {true, segment,
							offset + 8};
						sourceLocations.pixelKernelPointer[2] = {true, segment,
							offset + 10};
					} else if (packet == UINT32_C(0x78260000))
						sourceLocations.vertexBindingTablePointer = {true,
							segment, offset + 1};
					else if (packet == UINT32_C(0x782a0000))
						sourceLocations.pixelBindingTablePointer = {true,
							segment, offset + 1};
					else if (packet == UINT32_C(0x782b0000))
						sourceLocations.vertexSamplerPointer = {true,
							segment, offset + 1};
					else if (packet == UINT32_C(0x782f0000))
						sourceLocations.pixelSamplerPointer = {true,
							segment, offset + 1};
					offset += packetDwordCount;
					++candidate.packetCount;
					continue;
				}

				if (IsPrimitivePacket(packet)) {
					if (secondPass && pair->next)
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					const bool rectangle =
						packet == kRectListClearPrimitiveHeader;
					const bool depthClear = rectangle && depth.access.write
						&& !depth.access.test && staged != NULL && staged->sceneDepthClear
						&& staged->count == 0;
					const bool depthDraw = !rectangle && depth.access.write
						&& depth.access.test && staged != NULL && staged->sceneDepthClear
						&& staged->count >= staged->TriangleIndex()
						&& staged->count < staged->SecondClearIndex();
					if (depthClear || depthDraw) {
						if (!singleSampleKnown || !depth.control.valid || !depth.setup.valid
							|| !depth.setupSync.valid)
							return Finish(report, IncompleteState, segment, offset,
								packet, candidate.packetCount, depth.footprint.base);
					} else if (depth.access.write || depth.access.test || depth.setup.valid)
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					if (rectangle && (!topologyKnown || topology != 15
							|| (staged == NULL && run == NULL && candidate.drawCount != 0)
							|| viewCount != 1 || segment != 0))
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					if (!rectangle && topologyKnown && topology == 15)
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					if (!rectangle
						&& (candidate.drawState.rectangleClear || rectListCopyPixel))
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					IntelN100Gen12PrimitiveDecoder::Draw draw = {};
					const IntelN100Gen12PrimitiveDecoder::Result decoded =
						rectangle
							? IntelN100Gen12PrimitiveDecoder::DecodeRectListClear(
								words + offset, remaining, draw)
							: IntelN100Gen12PrimitiveDecoder::Decode(words + offset,
								remaining, draw);
					if (decoded != IntelN100Gen12PrimitiveDecoder::Success) {
						const Result failure = decoded
							== IntelN100Gen12PrimitiveDecoder::UnsupportedMode
							? UnsupportedPacket : MalformedPacket;
						return Finish(report, failure, segment, offset, packet,
							candidate.packetCount, 0);
					}
					if (!IntelN100Gen12PrimitiveDecoder::WithinExecutionLimits(draw))
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					if (pass && pair->next && (topology != 4 || draw.instanceCount != 1
						|| draw.firstInstance || draw.geometry.indexed))
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					if (!topologyKnown
						|| (vfComponentPackingEnabled && !vfComponentPackingKnown))
						return Finish(report, IncompleteState, segment, offset,
							packet, candidate.packetCount, 0);
					if (!RenderStageState::ValidateForDraw(renderStages)
						|| (pixelExtraKnown && (!renderStages.pixel.stateKnown
							|| pixelExtraValid != renderStages.pixel.active)))
						return Finish(report, MalformedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					// ANV can retain the scene scissor across a clear, which uses no
				// scissor pointer. Preserve its original patch site for relocation.
				if (!rectangle && staged != NULL && staged->twoPass
					&& staged->count == staged->SecondTriangleIndex() && sceneScissor.location.valid
					&& !workspace.drawDynamic.references[DrawDynamicPolicy::kScissor].location.valid) {
					const auto spec = DrawDynamicPolicy::Describe(DrawDynamicPolicy::kScissor);
					if (!rangeCheck(rangeContext, sceneScissor.address, spec.bytes))
						return Finish(report, OwnerRejected, segment, offset, packet,
							candidate.packetCount, sceneScissor.address);
					workspace.drawDynamic.references[DrawDynamicPolicy::kScissor] = sceneScissor;
					++workspace.drawDynamic.count;
				}
				const bool stagedCpsRange = staged != NULL && staged->cpsPointer.valid
						&& staged->cpsOffset == cpsPointer
						&& sba.values.dynamicState.address + cpsPointer == staged->cpsAddress;
					if (rectangle) {
						const RenderStageState::PixelState& pixel =
							renderStages.pixel;
						const bool tiledReadback = staged != NULL
							? staged->pairedReadback || staged->count == staged->ReadbackIndex()
							: rectListCopyPixel && renderStages.sbe.outputAttributeCount == 2;
						if (pair && !pair->next) {
							// The clear draws each install a one-entry table.
							// The color target cannot inherit the null depth-clear slot.
							const auto& site = sourceLocations.pixelBindingTablePointer;
							const size_t start = depthClear
								? (secondPass ? walk->second->first.next : 0) : pair->depth.next;
							if (pixel.bindingTableEntryCount != 1 || !site.valid
								|| site.dwordOffset <= start
								|| (!depthClear && pixel.bindingTablePointerOffset
									== staged->operations[0].renderStages.pixel.bindingTablePointerOffset))
								return Finish(report, IncompleteState, segment, offset,
									packet, candidate.packetCount, 0);
						}
						unsigned pixelVariants = 0;
						for (bool enabled : pixel.dispatchEnabled)
							pixelVariants += enabled ? 1 : 0;
						if (!rectListClearClipSeen || !rectListClearSfSeen
							|| !rectListClearRasterSeen
							|| !rectListClearReplicationSeen
							|| !singleViewportKnown || !singleReplica
							|| !streamoutDisabled || (!depthStencilDisabled && !depthClear)
							|| (disabledConstantStages & kVertexPixelConstantMask)
								!= kVertexPixelConstantMask
							|| !(depthClear ? HasDepthClearDynamicState(workspace.drawDynamic)
								: HasRectListClearDynamicState(workspace.drawDynamic))
							|| (cpsPointerKnown && cpsPointer != 0 && !stagedCpsRange)
							|| !vertexInput.HasRectListClearSystemValueState()
							|| !renderStages.vertex.stateKnown
							|| renderStages.vertex.enabled
							|| renderStages.vertex.samplerPrefetchCount != 0
							|| !pixel.stateKnown || pixel.active == depthClear
							|| pixel.dualSimd8Enabled || pixelVariants != (depthClear ? 0 : 1)
							|| pixel.samplerPrefetchCount != (rectListCopyPixel ? 1 : 0)
							|| (rectListCopyPixel && (!pixel.samplerPointerKnown
								|| pixel.bindingTableEntryCount != 2
								|| !pixel.dispatchEnabled[0]
								|| !vertexInput.HasRectListCopyVertexInput(tiledReadback)
								|| !HasRectListCopyVaryingState(renderStages.sbe, tiledReadback)))
							|| !pixel.bindingTablePointerKnown
							|| (depthClear && (rectListCopyPixel
								|| (!secondPass && pixel.bindingTablePointerOffset != 0)
								|| !vertexInput.HasRectListDepthClearVertexInput()))
							|| indexBufferSource.valid)
							return Finish(report, IncompleteState, segment, offset,
								packet, candidate.packetCount, 0);
				} else if ((workspace.drawDynamic.count != 0 || dynamicRaster)
						&& (!singleViewportKnown || !singleReplica || !streamoutDisabled
							|| (!depthStencilDisabled && !depthDraw)
							|| (disabledConstantStages & kVertexPixelConstantMask)
								!= kVertexPixelConstantMask
							|| workspace.drawDynamic.count != DrawDynamicPolicy::kCount
							|| (cpsPointerKnown && cpsPointer != 0 && !stagedCpsRange)))
						return Finish(report, IncompleteState, segment, offset,
							packet, candidate.packetCount, 0);
					if (vertexUrbEntryBytes != 0) {
						if ((!rectangle && !renderStages.vertex.enabled)
							|| !windows.Fits(vertexUrbEntryBytes, renderStages.sbe))
							return Finish(report, InvalidGeometry, segment, offset,
								packet, candidate.packetCount, 0);
					}
					if (candidate.drawCount >= (run != NULL ? run->capacity : kMaxDraws))
						return Finish(report, CapacityExceeded, segment, offset,
							packet, candidate.packetCount, 0);
					if (staged != NULL) {
						if (depthClear) {
							clearedDepth = depth.footprint;
							depthClearFlushRequired = true;
						}
						const size_t stage = staged->count;
						const bool readback = stage == staged->ReadbackIndex()
							&& (!staged->twoPass || staged->twoPassReadback);
						const bool copy = staged->pairedReadback || readback || (staged->textured && stage == 0);
						const bool expectedDepthClear = staged->sceneDepthClear && stage == 0;
						const bool expectedRectangle = expectedDepthClear || copy
							|| staged->IsColorClear(stage);
						if (staged->dualColorTargets) {
							// Each draw binds its own immutable table. Both presentation
							// draws sample with zero prefetch; shader sends, descriptor
							// ownership and the sampled payload need separate owner proofs.
							const auto& table = sourceLocations.pixelBindingTablePointer;
							const auto& pixel = renderStages.pixel;
							const bool presentation = stage >= staged->SecondTriangleIndex();
							const unsigned entries = expectedRectangle ? 1 : (presentation ? 3 : 2);
							if (!table.valid || !pixel.bindingTablePointerKnown
								|| (stage > 0 && stage <= staged->LastPresentationIndex()
									&& table.dwordOffset <= staged->operations[stage - 1]
										.sourceLocations.primitivePacket.dwordOffset)
								|| pixel.bindingTableEntryCount != entries
								|| pixel.samplerPrefetchCount != 0
								|| (presentation && !pixel.samplerPointerKnown)
								|| (!rectangle && (draw.geometry.indexed || draw.geometry.vertexCount != 3
									|| topology != (presentation ? 5u : 4u)))
								|| draw.instanceCount != 1 || draw.firstInstance != 0
								|| (stage == staged->SecondSceneClearIndex()
									&& !staged->firstSceneClearFlush.valid))
								return Finish(report, UnsupportedPacket, segment, offset,
									packet, candidate.packetCount, 0);
						}
						if (staged->pairedReadback) {
							const auto& first = staged->operations[0];
							const auto& table = sourceLocations.pixelBindingTablePointer;
							const auto& sampler = sourceLocations.pixelSamplerPointer;
							const size_t syncDwords = IntelN100Gen12BatchValidator::kPipeControlDwordCount;
							if (stage >= 2 || !staged->copySync[stage].fetchSync.valid
								|| staged->copySync[stage].fetchSync.dwordOffset + syncDwords != offset
								|| !table.valid || !sampler.valid || (stage == 1
									&& (table.dwordOffset <= first.sourceLocations.primitivePacket.dwordOffset
										|| sampler.dwordOffset <= first.sourceLocations.primitivePacket.dwordOffset
										|| renderStages.pixel.bindingTablePointerOffset
											== first.renderStages.pixel.bindingTablePointerOffset)))
								return Finish(report, IncompleteState, segment, offset,
									packet, candidate.packetCount, 0);
						}
						if (stage >= staged->ExpectedCount()
							|| rectangle != expectedRectangle || depthClear != expectedDepthClear
							|| rectListCopyPixel != copy || !urbAllocationSeen
							|| (staged->textured && stage == staged->ClearIndex()
								&& !staged->uploadInvalidate.valid)
							|| (!staged->pairedReadback && stage == staged->TriangleIndex() && !staged->clearFlush.valid)
							|| (readback && !(staged->twoPass ? staged->readbackInvalidate.valid
								: staged->samplerInvalidate.valid))
							|| (staged->twoPass && stage == staged->SecondClearIndex()
								&& (!staged->renderFlush.valid || !staged->samplerInvalidate.valid))
							|| (staged->twoPass && stage == staged->SecondTriangleIndex()
								&& !staged->secondClearFlush.valid))
							return Finish(report, UnsupportedPacket, segment, offset,
								packet, candidate.packetCount, 0);
					}

					IntelN100Gen12VertexInputState::GeometryInputs& inputs =
						workspace.geometryInputs;
					const IntelN100Gen12VertexInputState::Result stateResult =
						rectangle
							? vertexInput.BuildRectListClearGeometryInputs(inputs)
							: vertexInput.BuildGeometryInputs(inputs);
					if (stateResult == IntelN100Gen12VertexInputState::UnknownState)
						return Finish(report, IncompleteState, segment, offset,
							packet, candidate.packetCount, 0);
					if (stateResult
						== IntelN100Gen12VertexInputState::UnsupportedFeature)
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					if (stateResult
						== IntelN100Gen12VertexInputState::TooManyElements)
						return Finish(report, CapacityExceeded, segment, offset,
							packet, candidate.packetCount, 0);
					if (stateResult != IntelN100Gen12VertexInputState::Success)
						return Finish(report, InvalidGeometry, segment, offset,
							packet, candidate.packetCount, 0);
					if (vertexUrbEntryBytes != 0 && inputs.urbInputBytes > vertexUrbEntryBytes)
						return Finish(report, InvalidGeometry, segment, offset,
							packet, candidate.packetCount, 0);

					Geometry::Plan& plan = workspace.geometryPlan;
					plan = {};
					Geometry::IndexBuffer& decodedIndexBuffer =
						workspace.decodedIndexBuffer;
					decodedIndexBuffer = {};
					Geometry::IndexSnapshotRange& indexRange = workspace.indexRange;
					indexRange = {};
					const uint8_t*& indexBytes = workspace.indexBytes;
					indexBytes = NULL;
					size_t& indexByteCount = workspace.indexByteCount;
					indexByteCount = 0;
					if (indexedCut16 && (staged == NULL || staged->count < staged->TriangleIndex()
						|| staged->count > staged->LastSceneDrawIndex() || !draw.geometry.indexed
						|| topology != 5 || !indexBufferSource.valid || indexBufferSource.buffer.indexSize != 2))
						return Finish(report, UnsupportedPacket, segment, offset,
							packet, candidate.packetCount, 0);
					if (draw.geometry.indexed && draw.geometry.indexCount != 0) {
						if (!indexBufferSource.valid)
							return Finish(report, IncompleteState, segment, offset,
								packet, candidate.packetCount, 0);
						decodedIndexBuffer = indexBufferSource.buffer;
						const Geometry::Result rangeResult =
							Geometry::GetIndexSnapshotRange(draw.geometry,
								&decodedIndexBuffer, indexRange);
						if (rangeResult != Geometry::Success)
							return Finish(report, InvalidGeometry, segment, offset,
								packet, candidate.packetCount,
								indexBufferSource.buffer.gpuAddress);
						if (!rangeCheck(rangeContext, indexRange.gpuAddress,
								indexRange.byteSize))
							return Finish(report, OwnerRejected, segment, offset,
								packet, candidate.packetCount, indexRange.gpuAddress);
						if (indexSnapshotRead == NULL
							|| !indexSnapshotRead(indexSnapshotContext,
								indexRange.gpuAddress, indexRange.byteSize,
								indexBytes, indexByteCount)
							|| indexBytes == NULL
							|| indexByteCount != indexRange.byteSize)
							return Finish(report, IndexSnapshotUnavailable,
								segment, offset, packet, candidate.packetCount,
								indexRange.gpuAddress);
					}
					if (Geometry::Analyze(draw.geometry,
							draw.geometry.indexed ? &decodedIndexBuffer : NULL,
							indexBytes, indexByteCount,
							inputs.vertexBuffers, inputs.vertexBufferCount,
							inputs.vertexElements, inputs.vertexElementCount, plan, indexedCut16)
						!= Geometry::Success)
						return Finish(report, InvalidGeometry, segment, offset,
							packet, candidate.packetCount, 0);
					for (size_t i = 0; i < plan.vertexRangeCount; ++i) {
						const Geometry::FetchRange& range = plan.vertexRanges[i];
						if (!rangeCheck(rangeContext, range.gpuAddress,
								range.byteSize))
							return Finish(report, OwnerRejected, segment, offset,
								packet, candidate.packetCount, range.gpuAddress);
					}
					sourceLocations.primitivePacket = {true, segment, offset};
					sourceLocations.primitiveControl = {true, segment, offset + 1};
					sourceLocations.primitiveVertexCount = {true, segment, offset + 2};
					sourceLocations.primitiveFirstVertex = {true, segment, offset + 3};
					sourceLocations.primitiveInstanceCount = {true, segment, offset + 4};
					sourceLocations.primitiveFirstInstance = {true, segment, offset + 5};
					sourceLocations.primitiveBaseVertex = {true, segment, offset + 6};
					if (!candidate.drawState.captured) {
						candidate.drawState.captured = true;
						candidate.drawState.singleDirectDraw = !rectangle;
						candidate.drawState.rectangleClear =
							rectangle && !rectListCopyPixel && !depthClear;
						candidate.drawState.depth = depth;
						candidate.drawState.depth.clear = depthClear;
						candidate.drawState.stateBaseAddress = sba;
						candidate.drawState.renderStages = renderStages;
						candidate.drawState.sourceLocations = sourceLocations;
						candidate.drawState.vertexUrbEntryBytes = vertexUrbEntryBytes;
						candidate.drawState.dynamicState = workspace.drawDynamic;
						candidate.drawState.psBlendKnown = psBlendKnown;
						candidate.drawState.psBlend = psBlend;
						memcpy(candidate.drawState.pushConstants, pushConstants,
							sizeof(candidate.drawState.pushConstants));
						candidate.drawState.indexed = draw.geometry.indexed;
						candidate.drawState.indexBuffer = indexBufferSource;
						candidate.drawState.directDraw = draw.geometry;
						candidate.drawState.indexedCut16 = indexedCut16;
						candidate.drawState.indexRange = indexRange;
						candidate.drawState.firstIndexLocation = rectangle
							? SourceLocation{} : SourceLocation{true, segment,
								offset + 3};
						candidate.drawState.vertexBufferCount = 0;
						for (size_t i = 0; i < vertexBufferSourceCount; ++i) {
							if (!vertexBufferSources[i].pointerLocation.valid)
								continue;
						candidate.drawState.vertexBuffers[
								candidate.drawState.vertexBufferCount++] =
								vertexBufferSources[i];
						}
						candidate.drawState.fetchRangeCount =
							plan.vertexRangeCount;
						for (size_t i = 0; i < plan.vertexRangeCount; ++i)
							candidate.drawState.fetchRanges[i] = plan.vertexRanges[i];
					} else {
						candidate.drawState.singleDirectDraw = false;
					}
					if (rectangle && rectListCopyPixel) {
						candidate.rectangleCopy = sourceLocations.primitivePacket;
					} else if (rectangle && !depthClear) {
						candidate.rectangleClear.valid = true;
						candidate.rectangleClear.topology = topology;
						candidate.rectangleClear.geometry = draw.geometry;
						candidate.rectangleClear.instanceCount = draw.instanceCount;
						candidate.rectangleClear.firstInstance = draw.firstInstance;
						candidate.rectangleClear.fetchRangeCount = plan.vertexRangeCount;
						candidate.rectangleClear.topologyLocation =
							sourceLocations.vfTopology;
						candidate.rectangleClear.primitiveLocation =
							sourceLocations.primitivePacket;
					}
					if (run != NULL) {
						if (!rectangle || !rectListCopyPixel || !urbAllocationSeen
							|| !fetchSync.valid || fetchSync.dwordOffset + 6 != offset
							|| !sourceLocations.pixelBindingTablePointer.valid
							|| !sourceLocations.pixelSamplerPointer.valid
							|| (run->count != 0 && (sourceLocations.pixelBindingTablePointer.dwordOffset
								<= lastInvalidate.dwordOffset || sourceLocations.pixelSamplerPointer.dwordOffset
								<= lastInvalidate.dwordOffset)))
							return Finish(report, IncompleteState, segment, offset,
								packet, candidate.packetCount, 0);
						auto& transfer = run->transfers[run->count++];
						transfer.draw = candidate.drawState;
						transfer.fetchSync = fetchSync;
						transfer.renderFlush = {};
						transfer.invalidate = {};
						transfer.invalidateFlags = 0;
						transfer.setupSync = transferSetupSync;
						transferSetupSync = {};
						transfer.hostFlush = false;
						fetchSync = {};
						lastInvalidate = {};
					}
					if (staged != NULL) {
						if (staged->twoPass && staged->count == staged->LastSceneDrawIndex())
							sceneScissor = workspace.drawDynamic.references[DrawDynamicPolicy::kScissor];
						staged->operations[staged->count++] = candidate.drawState;
					}
					if (staged != NULL || run != NULL) {
						candidate.drawState = {};
						candidate.rectangleClear = {};
						candidate.rectangleCopy = {};
						// Mesa emits only changed bindings between geometry draws in
						// one render pass. Keep the effective state and its patch sites.
						if (run != NULL || !staged->InheritsGeometryState(staged->count)) {
							workspace.drawDynamic = {};
							indexBufferSource = {};
							topologyKnown = false;
							urbAllocationSeen = false;
						}
						rectListClearClipSeen = false;
						rectListClearSfSeen = false;
						rectListClearRasterSeen = false;
						rectListClearReplicationSeen = false;
						rectListCopyPixel = false;
					}
					++candidate.drawCount;
					candidate.fetchRangeCount += plan.vertexRangeCount;
					candidate.topologyKnown = true;
					candidate.topology = topology;
					offset += rectangle
						? IntelN100Gen12PrimitiveDecoder::kRectListClearDwordCount
						: IntelN100Gen12PrimitiveDecoder::kDwordCount;
					++candidate.packetCount;
					continue;
				}

				return Finish(report, UnsupportedPacket, segment, offset,
					packet, candidate.packetCount, 0);
			}

			if (!terminalSeen)
				return Finish(report, InvalidChain, segment, dwordCount, 0,
					candidate.packetCount, 0);
		}

		if (prefix != NULL || paddedFrameProbe)
			return Finish(report, IncompleteState, 0, 0, 0, candidate.packetCount, 0);
		candidate.stateBaseAddress = sba;
		memcpy(candidate.pushConstants, pushConstants,
			sizeof(candidate.pushConstants));
		if (cpsPointerKnown) {
			const Result cpsResult = ValidateCpsPointer(cpsPointer, sba, rangeCheck,
				rangeContext, staged != NULL && staged->cpsPointer.valid
					? IntelN100Gen12CpsGroup::kGroupBytes : 32);
			if (cpsResult != Success)
				return Finish(report, cpsResult, viewCount - 1, 0,
					kCpsPointersHeader, candidate.packetCount, cpsPointer);
		}
		if (auxLowKnown != auxHighKnown
			|| (auxLowKnown && (((uint64_t)auxHigh << 32) | auxLow) == 0)
			|| (auxLowKnown && ((((uint64_t)auxHigh << 32) | auxLow) & 32767))
			|| (auxHighKnown && auxHigh > 0xffff))
			return Finish(report, InvalidAddress, viewCount - 1,
				0, 0, candidate.packetCount,
				((uint64_t)auxHigh << 32) | auxLow);
		if (auxLowKnown && !IsGpuAddressRange(
				((uint64_t)auxHigh << 32) | auxLow, 32768))
			return Finish(report, InvalidAddress, viewCount - 1,
				0, 0, candidate.packetCount,
				((uint64_t)auxHigh << 32) | auxLow);
		if (auxLowKnown && !rangeCheck(rangeContext,
				((uint64_t)auxHigh << 32) | auxLow, 32768))
			return Finish(report, OwnerRejected, viewCount - 1,
				0, 0, candidate.packetCount,
				((uint64_t)auxHigh << 32) | auxLow);
		if (bindlessLowKnown != bindlessHighKnown
			|| (bindlessLowKnown
				&& (sba.knownBaseMask
					& StateBaseAddressState::kBindlessSurfaceBase) == 0)
			|| (bindlessLowKnown
				&& (((uint64_t)bindlessHigh << 32) | bindlessLow)
					!= sba.values.bindlessSurface.address))
			return Finish(report, InvalidAddress, viewCount - 1,
				0, 0, candidate.packetCount,
				((uint64_t)bindlessHigh << 32) | bindlessLow);
		if (run != NULL) {
			if (run->count == 0 || !run->terminalDisable.valid || fetchSync.valid)
				return Finish(report, IncompleteState, 0, 0, 0, candidate.packetCount, 0);
			return Finish(report, Success, 0, 0, 0, candidate.packetCount, 0);
		}
		if (staged != NULL) {
			if (staged->count != staged->ExpectedCount() || !staged->terminalDisable.valid)
				return Finish(report, IncompleteState, viewCount - 1, 0,
					0, candidate.packetCount, 0);
			staged->scratchWrites = candidate.scratchWrites;
			if (staged->pairedReadback && !staged->HasCompletePairedReadbacks())
				return Finish(report, IncompleteState, viewCount - 1, 0, 0, candidate.packetCount, 0);
			if (report != NULL)
				*report = {Success, 0, 0, candidate.packetCount, 0, 0};
			return Success;
		}
		candidate.setupOnly = setupStateSeen && candidate.drawCount == 0;
		const bool oneRectListClear = candidate.drawCount == 1
			&& candidate.drawState.rectangleClear
			&& candidate.rectangleClear.valid;
		if (candidate.drawState.rectangleClear != oneRectListClear)
			return Finish(report, UnsupportedPacket, viewCount - 1, 0,
				kRectListClearPrimitiveHeader, candidate.packetCount, 0);
		const bool oneRectList = oneRectListClear
			|| (candidate.drawCount == 1 && candidate.rectangleCopy.valid);
		if (workspace.drawDynamic.count != 0
			&& !candidate.drawState.singleDirectDraw && !oneRectList)
			return Finish(report, UnsupportedPacket, viewCount - 1, 0,
				0, candidate.packetCount, 0);
		if (vertexUrbEntryBytes != 0 && !candidate.drawState.singleDirectDraw
			&& !oneRectList)
			return Finish(report, UnsupportedPacket, viewCount - 1, 0,
				kUrbAllocationVsHeader, candidate.packetCount, 0);
		if (candidate.scratchWrites.count != 0
			&& !candidate.drawState.singleDirectDraw && !oneRectList)
			return Finish(report, UnsupportedPacket, viewCount - 1, 0,
				0, candidate.packetCount, candidate.scratchWrites.address);
		if (candidate.setupOnly && setupOnlyUnsupportedState)
			return Finish(report, UnsupportedPacket, viewCount - 1, 0,
				0, candidate.packetCount, 0);
		if (candidate.setupOnly) {
			bool unbackedInstructionBase = false;
			const Result sbaOwnerResult = ValidateSetupSbaRanges(sba,
				rangeCheck, rangeContext, unbackedInstructionBase);
			if (sbaOwnerResult != Success)
				return Finish(report, sbaOwnerResult, viewCount - 1,
					0, kStateBaseAddressHeader, candidate.packetCount, 0);
			candidate.unbackedInstructionBase = unbackedInstructionBase;
		}
		candidate.sourceLocations = sourceLocations;
		*analysis = candidate;
		if (report != NULL)
			*report = {Success, 0, 0, candidate.packetCount, 0, 0};
		return Success;
	}

	typedef IntelN100Gen12VfStateDecoder VfStateDecoder;

	static const uint64_t kAddressLimit = UINT64_C(1) << 48;
	static const uint32_t kMiTypeMask = UINT32_C(0xe0000000);
	static const uint32_t kMiOpcodeMask = UINT32_C(0x1f800000);
	static const uint32_t kMiNoopRegisterWriteEnable = UINT32_C(0x00400000);
	static const uint32_t kMiBatchBufferEnd = UINT32_C(0x05000000);
	static const uint32_t kMiBatchBufferStartOpcode = UINT32_C(0x18800000);
	static const uint32_t kMiBatchBufferStartHeader = UINT32_C(0x18800101);
	static const uint32_t kMiLoadRegisterImmediateOpcode = UINT32_C(0x11000000);
	// Mesa 26.3.0 GFX120 inherits 3DSTATE_VF from gen110.xml. Header bits
	// 8 through 11 enable indexed cut, component packing, sequential cut and
	// VertexID offset, respectively.
	static const uint32_t kVfHeader = UINT32_C(0x780c0000);
	static const uint32_t kVfControlMask = UINT32_C(0x00000f00);
	static const uint32_t kVfComponentPackingEnable = UINT32_C(1) << 9;
	static const uint32_t kIndexedCutEnable = UINT32_C(1) << 8;
	static const uint32_t kVfUnsupportedControls = kVfControlMask
		& ~(kVfComponentPackingEnable | kIndexedCutEnable);
	// GFX120 inherits the five-dword packing packet from gen90.xml.
	static const uint32_t kVfComponentPackingHeader = UINT32_C(0x78550003);
	static const uint32_t kVfInstancingHeader = UINT32_C(0x78490001);
	static const uint32_t kVfSystemValuesHeader = UINT32_C(0x784a0000);
	static const uint32_t kVfExtendedSystemValuesHeader = UINT32_C(0x78560001);
	static const uint32_t kVfTopologyHeader = UINT32_C(0x784b0000);
	static const uint32_t kRectListClearPrimitiveHeader = UINT32_C(0x7b000005);
	static const uint32_t kStateBaseAddressHeader = UINT32_C(0x61010014);
	static const uint32_t kIndexBufferHeader = UINT32_C(0x780a0003);
	static const size_t kIndexBufferDwordCount = 5;
	static const uint32_t kIndexBufferMocsMask = UINT32_C(0x7f);
	static const uint32_t kIndexBufferL3BypassDisable = UINT32_C(1) << 11;
	static const uint32_t kIndexBufferControlMask = kIndexBufferMocsMask
		| (UINT32_C(3) << 8) | kIndexBufferL3BypassDisable;
	static const uint32_t kIndexFormatWord = 1;
	static const uint32_t kIndexFormatDword = 2;
	static const uint32_t kCpsPointersHeader = UINT32_C(0x78220000);
	static const uint32_t kCsChicken1Register = UINT32_C(0x2580);
	static const uint32_t kFfMode2Register = UINT32_C(0x6604);
	static const uint32_t k3dChicken3Register = UINT32_C(0x2090);
	static const uint32_t kCsDebugMode2Register = UINT32_C(0x20d8);
	static const uint32_t kAuxTableBaseLowRegister = UINT32_C(0x4200);
	static const uint32_t kAuxTableBaseHighRegister = UINT32_C(0x4204);
	static const uint32_t kBindlessSurfaceBaseLowRegister = UINT32_C(0x2668);
	static const uint32_t kBindlessSurfaceBaseHighRegister = UINT32_C(0x266c);
	static const uint32_t kCacheMode0Register = UINT32_C(0x7000);
	static const uint32_t kUrbAllocationVsHeader = UINT32_C(0x78580001);
	static const size_t kUrbStageCount = 4;
	static const size_t kUrbAllocationDwords = 3;

	static const uint32_t kL3AllocRegister = UINT32_C(0xb134);
	static const uint32_t kPipelineSelect3d = UINT32_C(0x69041310);
	static const uint32_t kPixelExtraHeader = UINT32_C(0x784f0000);
	static const uint32_t kPixelShaderValid = UINT32_C(1) << 31;
	// Fragment valid, kill enabled and attribute input, with no UAV or depth.
	static const uint32_t kRectListCopyPixelExtra = UINT32_C(0x90000100);
	static const uint32_t kClipHeader = UINT32_C(0x78120002);
	static const uint32_t kStreamoutHeader = UINT32_C(0x781e0003);

	static const uint32_t kTeHeader = UINT32_C(0x781c0003);
	static const uint32_t kSfHeader = UINT32_C(0x78130002);
	static const uint32_t kSampleMaskHeader = UINT32_C(0x78180000);
	static const uint32_t kWmDepthStencilHeader = UINT32_C(0x784e0002);
	static const uint32_t kDepthBoundsHeader = UINT32_C(0x78710002);
	static const uint32_t kPrimitiveReplicationHeader = UINT32_C(0x786c0004);
	static const uint32_t kWmHeader = UINT32_C(0x78140000);
	static const uint32_t kPsBlendHeader = UINT32_C(0x784d0000);
	static const uint32_t kConstantAllHeader = UINT32_C(0x786d0000);
	static const uint32_t kConstantAllStageMask = UINT32_C(0x1f00);
	static const uint32_t kVertexPixelConstantMask = UINT32_C(0x1100);

	static const uint32_t kVfStatisticsDisabled = UINT32_C(0x680b0000);
	static const uint32_t kDepthBufferHeader = UINT32_C(0x78050006);
	static const uint32_t kStencilBufferHeader = UINT32_C(0x78060006);
	static const uint32_t kHierDepthBufferHeader = UINT32_C(0x78070003);
	static const uint32_t kClearParamsHeader = UINT32_C(0x78040001);
	static const uint32_t kAaLineParametersHeader = UINT32_C(0x790a0001);
	static const uint32_t kDrawingRectangleHeader = UINT32_C(0x79000002);
	static const uint32_t kWmChromakeyHeader = UINT32_C(0x784c0000);
	static const uint32_t kRasterHeader = UINT32_C(0x78500003);
	static const uint32_t kMultisampleHeader = UINT32_C(0x780d0000);
	static const uint32_t kWmHzOpHeader = UINT32_C(0x78520003);
	static const uint32_t kSamplePatternHeader = UINT32_C(0x791c0007);
	static const uint32_t kSubsliceHashHeader = UINT32_C(0x791f000c);
	static const uint32_t k3dModeHeader = UINT32_C(0x791e0000);
	static const uint32_t kBindingTablePoolAllocHeader = UINT32_C(0x79190002);
	static const uint32_t kPushConstantAllocVsHeader = UINT32_C(0x79120000);
	static const size_t kPushConstantStageCount = 5;
	static const uint32_t kPushConstantSpaceKiB = 32;

	static void InitializeReport(Report* report)
	{
		if (report != NULL)
			*report = {InvalidArgument, 0, 0, 0, 0, 0};
	}

	static Result Finish(Report* report, Result result, size_t segment,
		size_t offset, uint32_t packet, size_t packetCount, uint64_t address)
	{
		if (report != NULL)
			*report = {result, segment, offset, packetCount, packet, address};
		return result;
	}

	static bool IsGpuAddressRange(uint64_t address, size_t byteCount)
	{
		if (byteCount == 0 || address >= kAddressLimit)
			return false;
		const uint64_t length = (uint64_t)byteCount;
		return (size_t)length == byteCount && length <= kAddressLimit - address;
	}

	static bool IsMiNoop(uint32_t packet)
	{
		return (packet & kMiTypeMask) == 0
			&& (packet & kMiOpcodeMask) == 0;
	}

	static bool IsMiBatchBufferStart(uint32_t packet)
	{
		return (packet & kMiTypeMask) == 0
			&& (packet & kMiOpcodeMask) == kMiBatchBufferStartOpcode;
	}

	static bool IsMiLoadRegisterImmediate(uint32_t packet)
	{
		return (packet & UINT32_C(0xff800000))
			== kMiLoadRegisterImmediateOpcode;
	}

	static bool ValidSetupRegisterWrite(uint32_t registerOffset, uint32_t value)
	{
		// A client LRI can modify engine state beyond the command stream. The
		// paired owner-retire context has no source-level restore for the client
		// LRI destinations, so keep all such writes out until each destination's
		// isolation is proven. Setup packets that do not write registers remain
		// available to the analyzer.
		(void)registerOffset;
		(void)value;
		return false;
	}

	static bool ValidL3Allocation(uint32_t value)
	{
		if ((value & UINT32_C(0x00000501)) != 0)
			return false;
		const uint32_t urb = (value >> 1) & 0x7f;
		const bool fullWay = (value & (UINT32_C(1) << 9)) != 0;
		const uint32_t readOnly = (value >> 11) & 0x7f;
		const uint32_t dataCache = (value >> 18) & 0x7f;
		const uint32_t all = (value >> 25) & 0x7f;
		if (fullWay)
			return urb == 0 && readOnly == 0 && dataCache == 0 && all == 0;
		return urb + readOnly + dataCache + all <= 126;
	}

	static bool IsVertexBufferPacket(uint32_t packet)
	{
		return (packet & UINT32_C(0xffffff00)) == UINT32_C(0x78080000);
	}

	static bool IsVertexElementPacket(uint32_t packet)
	{
		return (packet & UINT32_C(0xffffff00)) == UINT32_C(0x78090000);
	}

	static bool IsRenderStagePacket(uint32_t packet)
	{
		const uint32_t family = packet & UINT32_C(0xffffff00);
		return family == UINT32_C(0x78100000)
			|| family == UINT32_C(0x78200000)
			|| family == UINT32_C(0x781f0000)
			|| family == UINT32_C(0x78510000)
			|| family == UINT32_C(0x78260000)
			|| family == UINT32_C(0x782a0000)
			|| family == UINT32_C(0x782b0000)
			|| family == UINT32_C(0x782f0000)
			|| family == UINT32_C(0x781b0000)
			|| family == UINT32_C(0x781d0000)
			|| family == UINT32_C(0x78110000);
	}

	// The private ADL-N restore profile reserves 32 URB ways on four live L3
	// banks. At 4 KiB per way and bank this is 512 KiB, including the first
	// 32 KiB for push constants. Intel TGL PRM Vol. 2a and 2d define the group.
	static Result DecodeUrbAllocationGroup(const uint32_t* words,
		size_t remaining, size_t& vertexEntryBytes, size_t& failingDword,
		size_t& groupDwords)
	{
		constexpr size_t kChunkBytes = 8 * 1024;
		constexpr size_t kCapacityBytes = 512 * 1024;
		constexpr size_t kPushConstantChunks = 4;
		groupDwords = 0;
		if (!words || remaining < kUrbStageCount * kUrbAllocationDwords)
			return MalformedPacket;
		size_t cursor = 0;
		for (size_t stage = 0; stage < kUrbStageCount; ++stage) {
			// Padding may consume the last words of a truncated group.
			// Keep the diagnostic location inside the submitted buffer.
			failingDword = cursor < remaining ? cursor : remaining - 1;
			if (remaining - cursor < kUrbAllocationDwords)
				return MalformedPacket;
			const uint32_t* packet = words + cursor;
			if (packet[0] != kUrbAllocationVsHeader + (stage << 16))
				return MalformedPacket;
			const uint32_t allocation = packet[1];
			const size_t start = (allocation >> 10) & 255;
			const size_t size = (allocation & 1023) + 1;
			const size_t entries = packet[2] & 65535;
			if ((allocation & UINT32_C(0xe01c0000)) != 0
				|| ((allocation >> 21) & 255) != start
				|| (packet[2] >> 16) != entries
				|| start < kPushConstantChunks
				|| start >= kCapacityBytes / kChunkBytes)
				return MalformedPacket;
			if (stage != 0) {
				if (entries != 0 || size != 1)
					return UnsupportedPacket;
			} else {
				const size_t byteSize = size * 64;
				if (size > 512 || entries < 64 || entries > 3576
					|| (size < 9 && (entries & 7) != 0)
					|| entries > (kCapacityBytes - start * kChunkBytes) / byteSize)
					return MalformedPacket;
				vertexEntryBytes = byteSize;
			}
			cursor += kUrbAllocationDwords;
			// MI_NOOP changes no state; allow one explicit no-op between URB stages.
			if (stage + 1 < kUrbStageCount && cursor < remaining && words[cursor] == 0)
				++cursor;
		}
		groupDwords = cursor;
		return Success;
	}

	static bool IsDisabledBindingTablePointerPacket(uint32_t packet)
	{
		return packet == UINT32_C(0x78270000)
			|| packet == UINT32_C(0x78280000)
			|| packet == UINT32_C(0x78290000);
	}

	static bool IsDrawOnlyStatePacket(const uint32_t* words, size_t remaining)
	{
		const uint32_t packet = words[0];
		return packet == kPixelExtraHeader || packet == kClipHeader
			|| packet == kStreamoutHeader || packet == kTeHeader
			|| packet == kSfHeader || packet == kSampleMaskHeader
			|| packet == kWmDepthStencilHeader || packet == kDepthBoundsHeader
			|| packet == kPrimitiveReplicationHeader || packet == kWmHeader
			|| packet == kPsBlendHeader
			|| (packet & ~kConstantAllStageMask) == kConstantAllHeader
			|| (packet == kRasterHeader && remaining >= 2
				&& (words[1] & 2) != 0);
	}

	static Result DecodeDrawOnlyStatePacket(const uint32_t* words,
		size_t remaining, size_t& packetDwordCount)
	{
		const uint32_t packet = (words[0] & ~kConstantAllStageMask) == kConstantAllHeader
			? kConstantAllHeader : words[0];
		switch (packet) {
			case kTeHeader:
			case kStreamoutHeader:
				packetDwordCount = 5;
				if (remaining < packetDwordCount)
					return MalformedPacket;
				for (size_t i = 1; i < packetDwordCount; ++i) {
					if (words[i] != 0)
						return UnsupportedPacket;
				}
				return Success;
			case kSfHeader:
				packetDwordCount = 4;
				if (remaining < packetDwordCount)
					return MalformedPacket;
				if ((words[1] & ~UINT32_C(0x3ffff402)) != 0
					|| (words[1] & 2) == 0
					|| (words[2] & ~UINT32_C(0x60030000)) != 0
					|| (words[2] >> 29) == 3
					|| (words[3] & ~UINT32_C(0xfe005fff)) != 0
					|| ((words[3] >> 25) & 3) == 3
					|| ((words[3] >> 27) & 3) == 3
					|| ((words[3] >> 29) & 3) == 3)
					return UnsupportedPacket;
				return Success;
			case kRasterHeader:
				packetDwordCount = 5;
				if (remaining < packetDwordCount)
					return MalformedPacket;
				// ANV can enable global depth offsets for point, wireframe and
				// solid fills with zero constant, clamp and slope values.
				if ((words[1] & ~UINT32_C(0x04e31383)) != 0
					|| (words[1] & 2) == 0 || ((words[1] >> 22) & 3) == 3
					|| words[2] != 0 || words[3] != 0 || words[4] != 0)
					return UnsupportedPacket;
				return Success;
			case kSampleMaskHeader:
				packetDwordCount = 2;
				if (remaining < packetDwordCount)
					return MalformedPacket;
				return (words[1] >> 16) == 0 ? Success : MalformedPacket;
			case kWmDepthStencilHeader:
				packetDwordCount = 4;
				if (remaining < packetDwordCount)
					return MalformedPacket;
				return (words[1] & 15) == 0 && (words[3] >> 16) == 0
					? Success : UnsupportedPacket;
			case kDepthBoundsHeader:
				packetDwordCount = 4;
				if (remaining < packetDwordCount)
					return MalformedPacket;
				return words[1] == 0 && words[2] <= UINT32_C(0x3f800000)
					&& words[3] <= UINT32_C(0x3f800000)
					? Success : UnsupportedPacket;
			case kPrimitiveReplicationHeader:
				packetDwordCount = 6;
				if (remaining < packetDwordCount)
					return MalformedPacket;
				return words[1] == UINT32_C(0x10000) && words[2] == 0
					&& words[3] == 0 && words[4] == 0 && words[5] == 0
					? Success : UnsupportedPacket;
			case kWmHeader:
				packetDwordCount = 2;
				if (remaining < packetDwordCount)
					return MalformedPacket;
				// Interpolation and dispatch controls only. Disable HiZ, depth
				// clear/resolve, stipple, and early depth/stencil overrides.
				return (words[1] & ~UINT32_C(0x801ffbc0)) == 0
					&& ((words[1] >> 17) & 3) != 1
					&& ((words[1] >> 19) & 3) != 3
					? Success : UnsupportedPacket;
			case kPsBlendHeader:
				packetDwordCount = 2;
				if (remaining < packetDwordCount)
					return MalformedPacket;
				return DrawDynamicPolicy::ValidatePsBlend(words[1])
					? Success : UnsupportedPacket;
			case kConstantAllHeader:
				packetDwordCount = 2;
				if (remaining < packetDwordCount)
					return MalformedPacket;
				// Empty pointer mask and normal update mode clear constant
				// buffers for the selected stages without reading memory.
				return (words[0] & kConstantAllStageMask) != 0
					&& words[1] != 0 && words[1] < 128
					? Success : UnsupportedPacket;
			case kPixelExtraHeader: {
				packetDwordCount = 2;
				if (remaining < packetDwordCount)
					return MalformedPacket;
				RenderStageState::PixelInputs inputs;
				if (RenderStageState::DecodePixelInputs(words, remaining, inputs)
						!= RenderStageState::Success
					|| inputs.killsPixel || inputs.sourceDepth || inputs.sourceW)
					return UnsupportedPacket;
				return Success;
			}
			case kClipHeader: {
				packetDwordCount = 4;
				if (remaining < packetDwordCount)
					return MalformedPacket;
				// One viewport and render target layer with ordinary D3D
				// clipping. Reject forced modes and programmable clip distances.
				const uint32_t required = UINT32_C(0xc0000000);
				const uint32_t allowed = required | UINT32_C(0x1400013f);
				if ((words[1] & ~UINT32_C(0x00040400)) != 0
					|| (words[2] & required) != required
					|| (words[2] & ~allowed) != 0
					|| (words[2] & 3) == 3 || ((words[2] >> 2) & 3) == 3
					|| ((words[2] >> 4) & 3) == 3
					|| (words[3] & ~UINT32_C(0x0fffffe0)) != 0
					|| (words[3] & (UINT32_C(1) << 5)) == 0
					|| ((words[3] >> 17) & 2047) > ((words[3] >> 6) & 2047))
					return UnsupportedPacket;
				return Success;
			}
			default:
				return UnsupportedPacket;
		}
	}

	static bool IsSetupStatePacket(uint32_t packet)
	{
		return packet == kPipelineSelect3d
			|| packet == kVfStatisticsDisabled
			|| packet == kDepthBufferHeader
			|| packet == kStencilBufferHeader
			|| packet == kHierDepthBufferHeader
			|| packet == kClearParamsHeader
			|| packet == kAaLineParametersHeader
			|| packet == kDrawingRectangleHeader
			|| packet == kWmChromakeyHeader
			|| packet == kRasterHeader
			|| packet == kMultisampleHeader
			|| packet == kWmHzOpHeader
			|| packet == kSamplePatternHeader
			|| packet == kSubsliceHashHeader
			|| packet == k3dModeHeader
			|| packet == kBindingTablePoolAllocHeader;
	}

	static Result DecodeSetupStatePacket(const uint32_t* words, size_t remaining,
		size_t& packetDwordCount)
	{
		packetDwordCount = 0;
		size_t expected = 0;
		switch (words[0]) {
			case kPipelineSelect3d:
			case kVfStatisticsDisabled:
				expected = 1;
				break;
			case kAaLineParametersHeader:
			case kClearParamsHeader:
				expected = 3;
				break;
			case kDrawingRectangleHeader:
				expected = 4;
				break;
			case kWmChromakeyHeader:
				expected = 2;
				break;
			case kRasterHeader:
			case kHierDepthBufferHeader:
				expected = 5;
				break;
			case kDepthBufferHeader:
			case kStencilBufferHeader:
				expected = 8;
				break;
			case kMultisampleHeader:
				expected = 2;
				break;
			case kWmHzOpHeader:
				expected = 5;
				break;
			case kSamplePatternHeader:
				expected = 9;
				break;
			case kSubsliceHashHeader:
				expected = 14;
				break;
			case k3dModeHeader:
			expected = 2;
				break;
			case kBindingTablePoolAllocHeader:
				expected = 4;
				break;
			default:
				return UnsupportedPacket;
		}
		if (remaining < expected)
			return MalformedPacket;
		switch (words[0]) {
			case kPipelineSelect3d:
				break;
			case kAaLineParametersHeader:
				// Four packed byte fields per payload dword; every value is a
				// valid Gen12 AA-line parameter.
				break;
			case kClearParamsHeader:
				if (words[1] != 0 || words[2] != 0)
					return MalformedPacket;
				break;
			case kDepthBufferHeader:
			case kStencilBufferHeader: {
				// SURFTYPE_NULL. The depth packet also encodes D32_FLOAT.
				const uint32_t nullSurface = words[0] == kDepthBufferHeader
					? UINT32_C(0xe1000000) : UINT32_C(0xe0000000);
				if (words[1] != nullSurface || words[2] != 0 || words[3] != 0
					|| words[4] != 0 || words[5] == 0 || words[5] > 0x7f
					|| words[6] != 0 || words[7] != 0)
					return MalformedPacket;
				break;
			}
			case kHierDepthBufferHeader:
				// Only MOCS may be set. Null depth never enables HiZ access.
				if (words[1] == 0 || (words[1] & UINT32_C(0x01ffffff)) != 0
					|| words[2] != 0 || words[3] != 0 || words[4] != 0)
					return MalformedPacket;
				break;
			case kDrawingRectangleHeader:
				if (words[1] != 0 || words[2] != UINT32_MAX || words[3] != 0)
					return MalformedPacket;
				break;
			case kWmChromakeyHeader:
				if (words[1] != 0)
					return MalformedPacket;
				break;
			case kRasterHeader:
				if (words[1] != UINT32_C(0x00800000) || words[2] != 0
					|| words[3] != 0 || words[4] != 0)
					return MalformedPacket;
				break;
			case kMultisampleHeader:
				// Admit one sample at the pixel center, with offsets disabled.
				if (words[1] != 0)
					return MalformedPacket;
				break;
			case kWmHzOpHeader:
				if (words[1] != 0 || words[2] != 0 || words[3] != 0
					|| words[4] != 0)
					return MalformedPacket;
				break;
			case kSamplePatternHeader:
				if ((words[8] & UINT32_C(0xff000000)) != 0)
					return MalformedPacket;
				break;
			case kSubsliceHashHeader:
				if ((words[1] & UINT32_C(0x3fff0000)) != 0
					|| (words[1] >> 30) > 1)
					return MalformedPacket;
				break;
			case k3dModeHeader:
				if (words[1] != UINT32_C(0x00200020))
					return MalformedPacket;
				break;
			case kBindingTablePoolAllocHeader:
				if ((words[1] & UINT32_C(0x7f)) == 0
					|| (words[1] & UINT32_C(0xfffff800)) != 0
					|| words[2] != 0 || words[3] != 0)
					return MalformedPacket;
				break;
		}
		packetDwordCount = expected;
		return Success;
	}

	static bool ValidPushConstantAllocation(const uint32_t* words,
		size_t remaining, size_t& rejectedDword)
	{
		// ANV programs all five graphics stages before using the allocation.
		// Validate the layout as a group to catch overlaps between stages.
		if (remaining < 2 * kPushConstantStageCount)
			return false;
		uint64_t allocated = 0;
		for (size_t stage = 0; stage < kPushConstantStageCount; ++stage) {
			rejectedDword = 2 * stage;
			const uint32_t header = kPushConstantAllocVsHeader
				+ (uint32_t(stage) << 16);
			const uint32_t payload = words[rejectedDword + 1];
			const uint32_t start = (payload >> 16) & 0x1f;
			const uint32_t size = payload & 0x3f;
			if (words[rejectedDword] != header
				|| (payload & ~UINT32_C(0x001f003f)) != 0
				|| ((start | size) & 1) != 0
				|| size > kPushConstantSpaceKiB - start)
				return false;
			const uint64_t mask = ((UINT64_C(1) << size) - 1) << start;
			if ((allocated & mask) != 0)
				return false;
			allocated |= mask;
		}
		return true;
	}

	static Result ResolveDrawDynamicRange(uint32_t encoded,
		const DrawDynamicPolicy::Descriptor& spec, const StateBaseAddressState& sba,
		ClientRangeCheck rangeCheck, void* rangeContext, uint64_t& address)
	{
		const uint32_t lowMask = spec.alignment - 1;
		if ((encoded & lowMask) != spec.flags)
			return MalformedPacket;
		if ((sba.knownBaseMask & StateBaseAddressState::kDynamicStateBase) == 0
			|| (sba.knownSizeMask & StateBaseAddressState::kDynamicStateSize) == 0)
			return IncompleteState;
		const uint64_t offset = encoded & ~lowMask;
		const uint64_t heapBytes = (uint64_t)sba.values.dynamicStateSizeUnits << 12;
		const uint64_t base = sba.values.dynamicState.address;
		if (offset > heapBytes || spec.bytes > heapBytes - offset
			|| offset > UINT64_MAX - base)
			return InvalidAddress;
		address = base + offset;
		if (!IsGpuAddressRange(address, spec.bytes))
			return InvalidAddress;
		return rangeCheck(rangeContext, address, spec.bytes) ? Success : OwnerRejected;
	}

	static Result ValidateCpsPointer(uint32_t encodedPointer,
		const StateBaseAddressState& sba, ClientRangeCheck rangeCheck,
		void* rangeContext, size_t bytes)
	{
		const uint64_t offset = encodedPointer & ~UINT32_C(31);
		if (offset == 0)
			return Success;
		const uint32_t requiredBases = StateBaseAddressState::kDynamicStateBase;
		const uint32_t requiredSizes = StateBaseAddressState::kDynamicStateSize;
		if ((sba.knownBaseMask & requiredBases) == 0
			|| (sba.knownSizeMask & requiredSizes) == 0
			|| sba.values.dynamicStateSizeUnits == 0)
			return InvalidAddress;
		const uint64_t heapBytes = (uint64_t)sba.values.dynamicStateSizeUnits
			<< 12;
		if (offset > heapBytes || bytes > heapBytes - offset)
			return InvalidAddress;
		const uint64_t base = sba.values.dynamicState.address;
		if (offset > UINT64_MAX - base)
			return InvalidAddress;
		const uint64_t address = base + offset;
		if (!IsGpuAddressRange(address, bytes))
			return InvalidAddress;
		return rangeCheck(rangeContext, address, bytes) ? Success : OwnerRejected;
	}

	static Result ValidateSetupSbaRanges(const StateBaseAddressState& sba,
		ClientRangeCheck rangeCheck, void* rangeContext,
		bool& unbackedInstructionBase)
	{
		unbackedInstructionBase = false;
		struct HeapRange {
			uint32_t knownBit;
			const StateBaseAddressDecoder::HeapBase* base;
			bool sizeKnown;
			uint32_t sizeUnits;
		};
		const HeapRange heaps[] = {
			{StateBaseAddressState::kGeneralStateBase,
				&sba.values.generalState,
				(sba.knownSizeMask & StateBaseAddressState::kGeneralStateSize) != 0,
				sba.values.generalStateSizeUnits},
			{StateBaseAddressState::kSurfaceStateBase,
				&sba.values.surfaceState, false, 0},
			{StateBaseAddressState::kDynamicStateBase,
				&sba.values.dynamicState,
				(sba.knownSizeMask & StateBaseAddressState::kDynamicStateSize) != 0,
				sba.values.dynamicStateSizeUnits},
			{StateBaseAddressState::kIndirectObjectBase,
				&sba.values.indirectObject,
				(sba.knownSizeMask & StateBaseAddressState::kIndirectObjectSize) != 0,
				sba.values.indirectObjectSizeUnits},
			{StateBaseAddressState::kInstructionBase,
				&sba.values.instruction,
				(sba.knownSizeMask & StateBaseAddressState::kInstructionSize) != 0,
				sba.values.instructionSizeUnits},
			{StateBaseAddressState::kBindlessSurfaceBase,
				&sba.values.bindlessSurface,
				sba.bindlessSurfaceSizeKnown,
				sba.values.bindlessSurfaceSizeRaw},
			{StateBaseAddressState::kBindlessSamplerBase,
				&sba.values.bindlessSampler,
				sba.bindlessSamplerSizeKnown,
				sba.values.bindlessSamplerSizeRaw}
		};
		for (size_t i = 0; i < sizeof(heaps) / sizeof(heaps[0]); ++i) {
			const HeapRange& heap = heaps[i];
			if ((sba.knownBaseMask & heap.knownBit) == 0)
				continue;
			uint64_t byteCount = 1;
			if (heap.sizeKnown) {
				byteCount = (uint64_t)heap.sizeUnits << 12;
				if (byteCount == 0)
					continue;
			}
			if (heap.base->address >= kAddressLimit
				|| byteCount > kAddressLimit - heap.base->address)
				return InvalidAddress;
			// Zero is a documented null base for general and indirect heaps.
			// Every non-null base must resolve to readable client-owned memory;
			// actual state dereferences are checked at their exact packet spans.
			if (heap.base->address != 0
				&& !rangeCheck(rangeContext, heap.base->address, 1)) {
				if (heap.knownBit == StateBaseAddressState::kInstructionBase) {
					unbackedInstructionBase = true;
					continue;
				}
				return OwnerRejected;
			}
		}
		return Success;
	}

	static bool IsPrimitivePacket(uint32_t packet)
	{
		return (packet & ~UINT32_C(0x00000700)) == UINT32_C(0x7b000808)
			|| packet == kRectListClearPrimitiveHeader;
	}

	static bool IsRectListClearFixedStatePacket(uint32_t packet)
	{
		return packet == kClipHeader || packet == kSfHeader
			|| packet == kRasterHeader
			|| packet == kPrimitiveReplicationHeader;
	}

	static bool* RectListClearFixedStateFlag(uint32_t packet, bool& clip,
		bool& sf, bool& raster, bool& replication)
	{
		if (packet == kClipHeader)
			return &clip;
		if (packet == kSfHeader)
			return &sf;
		if (packet == kRasterHeader)
			return &raster;
		if (packet == kPrimitiveReplicationHeader)
			return &replication;
		return NULL;
	}

	static Result DecodeRectListClearFixedStatePacket(const uint32_t* words,
		size_t remaining, size_t& packetDwordCount)
	{
		packetDwordCount = 0;
		if (words == NULL)
			return InvalidArgument;
		switch (words[0]) {
			case kClipHeader:
				packetDwordCount = 4;
				if (remaining < packetDwordCount)
					return MalformedPacket;
				return words[1] == 0 && words[2] == UINT32_C(0x00000200)
					&& words[3] == 0 ? Success : UnsupportedPacket;
			case kSfHeader:
				packetDwordCount = 4;
				if (remaining < packetDwordCount)
					return MalformedPacket;
				return words[1] == 0 && words[2] == 0 && words[3] == 0
					? Success : UnsupportedPacket;
			case kRasterHeader:
				packetDwordCount = 5;
				if (remaining < packetDwordCount)
					return MalformedPacket;
				return words[1] == UINT32_C(0x00010000) && words[2] == 0
					&& words[3] == 0 && words[4] == 0
					? Success : UnsupportedPacket;
			case kPrimitiveReplicationHeader:
				packetDwordCount = 6;
				if (remaining < packetDwordCount)
					return MalformedPacket;
				for (size_t i = 1; i < packetDwordCount; ++i) {
					if (words[i] != 0)
						return UnsupportedPacket;
				}
				return Success;
			default:
				return UnsupportedPacket;
		}
	}

	static bool HasRectListCopyVaryingState(const RenderStageState::SbeState& sbe,
		bool tiledReadback)
	{
		return sbe.stateKnown && sbe.primitiveIdOverrideAttributeSelect == 0
			&& sbe.primitiveIdOverrideComponentMask == 0
			&& sbe.vertexUrbEntryReadOffset == 1
			&& sbe.vertexUrbEntryReadLength == (tiledReadback ? 1 : 2)
			&& sbe.outputAttributeCount == (tiledReadback ? 2 : 3)
			&& !sbe.attributeSwizzleEnable
			&& sbe.forceVertexUrbEntryReadOffset && sbe.forceVertexUrbEntryReadLength
			&& sbe.pointSpriteTextureCoordinateEnable == 0
			&& sbe.constantInterpolationEnable == (tiledReadback ? 3u : 7u)
			&& sbe.activeComponentFormats == UINT64_MAX;
	}

	static bool SameDepthFootprint(const DepthState::Footprint& left,
		const DepthState::Footprint& right)
	{
		return left.base == right.base && left.bytes == right.bytes
			&& left.width == right.width && left.height == right.height
			&& left.rowPitch == right.rowPitch;
	}

	static bool HasDepthClearDynamicState(const DrawDynamicState& dynamic)
	{
		return dynamic.count == 2
			&& dynamic.references[DrawDynamicPolicy::kCcViewport].location.valid
			&& dynamic.references[DrawDynamicPolicy::kColorCalc].location.valid;
	}

	static bool HasRectListClearDynamicState(const DrawDynamicState& dynamic)
	{
		return dynamic.count == 3
			&& dynamic.references[DrawDynamicPolicy::kCcViewport].location.valid
			&& dynamic.references[DrawDynamicPolicy::kColorCalc].location.valid
			&& dynamic.references[DrawDynamicPolicy::kBlend].location.valid
			&& !dynamic.references[DrawDynamicPolicy::kSfViewport].location.valid
			&& !dynamic.references[DrawDynamicPolicy::kScissor].location.valid;
	}

	static IntelN100Gen12VertexInputState::SystemValue Convert(
		const VfStateDecoder::SystemValue& value)
	{
		IntelN100Gen12VertexInputState::SystemValue converted = {};
		converted.enabled = value.enabled;
		converted.element = value.element;
		converted.component = value.component;
		converted.sourceSelect = value.sourceSelect;
		return converted;
	}

	static IntelN100Gen12VertexInputState::SystemValues Convert(
		const VfStateDecoder::SystemValues& values)
	{
		IntelN100Gen12VertexInputState::SystemValues converted = {};
		converted.vertexId = Convert(values.vertexId);
		converted.instanceId = Convert(values.instanceId);
		return converted;
	}

	static IntelN100Gen12VertexInputState::ExtendedSystemValues Convert(
		const VfStateDecoder::ExtendedSystemValues& values)
	{
		IntelN100Gen12VertexInputState::ExtendedSystemValues converted = {};
		for (size_t i = 0; i < 3; ++i)
			converted.values[i] = Convert(values.values[i]);
		return converted;
	}

	static void ApplyStateBaseAddress(
		const StateBaseAddressDecoder::State& update,
		StateBaseAddressState& state)
	{
		if (update.generalState.modifyEnable) {
			state.values.generalState = update.generalState;
			state.knownBaseMask |= StateBaseAddressState::kGeneralStateBase;
		}
		state.values.generalState.modifyEnable = update.generalState.modifyEnable;
		if (update.surfaceState.modifyEnable) {
			state.values.surfaceState = update.surfaceState;
			state.knownBaseMask |= StateBaseAddressState::kSurfaceStateBase;
		}
		state.values.surfaceState.modifyEnable = update.surfaceState.modifyEnable;
		if (update.dynamicState.modifyEnable) {
			state.values.dynamicState = update.dynamicState;
			state.knownBaseMask |= StateBaseAddressState::kDynamicStateBase;
		}
		state.values.dynamicState.modifyEnable = update.dynamicState.modifyEnable;
		if (update.indirectObject.modifyEnable) {
			state.values.indirectObject = update.indirectObject;
			state.knownBaseMask |= StateBaseAddressState::kIndirectObjectBase;
		}
		state.values.indirectObject.modifyEnable =
			update.indirectObject.modifyEnable;
		if (update.instruction.modifyEnable) {
			state.values.instruction = update.instruction;
			state.knownBaseMask |= StateBaseAddressState::kInstructionBase;
		}
		state.values.instruction.modifyEnable = update.instruction.modifyEnable;
		if (update.bindlessSurface.modifyEnable) {
			state.values.bindlessSurface = update.bindlessSurface;
			state.knownBaseMask |= StateBaseAddressState::kBindlessSurfaceBase;
		}
		state.values.bindlessSurface.modifyEnable =
			update.bindlessSurface.modifyEnable;
		if (update.bindlessSampler.modifyEnable) {
			state.values.bindlessSampler = update.bindlessSampler;
			state.knownBaseMask |= StateBaseAddressState::kBindlessSamplerBase;
		}
		state.values.bindlessSampler.modifyEnable =
			update.bindlessSampler.modifyEnable;
		if (update.generalStateSizeModifyEnable) {
			state.values.generalStateSizeUnits = update.generalStateSizeUnits;
			state.knownSizeMask |= StateBaseAddressState::kGeneralStateSize;
		}
		state.values.generalStateSizeModifyEnable =
			update.generalStateSizeModifyEnable;
		if (update.dynamicStateSizeModifyEnable) {
			state.values.dynamicStateSizeUnits = update.dynamicStateSizeUnits;
			state.knownSizeMask |= StateBaseAddressState::kDynamicStateSize;
		}
		state.values.dynamicStateSizeModifyEnable =
			update.dynamicStateSizeModifyEnable;
		if (update.indirectObjectSizeModifyEnable) {
			state.values.indirectObjectSizeUnits = update.indirectObjectSizeUnits;
			state.knownSizeMask |= StateBaseAddressState::kIndirectObjectSize;
		}
		state.values.indirectObjectSizeModifyEnable =
			update.indirectObjectSizeModifyEnable;
		if (update.instructionSizeModifyEnable) {
			state.values.instructionSizeUnits = update.instructionSizeUnits;
			state.knownSizeMask |= StateBaseAddressState::kInstructionSize;
		}
		state.values.instructionSizeModifyEnable =
			update.instructionSizeModifyEnable;
		state.values.statelessDataPortMocs = update.statelessDataPortMocs;
		state.values.bindlessSurfaceSizeRaw = update.bindlessSurfaceSizeRaw;
		state.values.bindlessSamplerSizeRaw = update.bindlessSamplerSizeRaw;
		state.statelessDataPortMocsKnown = true;
		state.bindlessSurfaceSizeKnown = true;
		state.bindlessSamplerSizeKnown = true;
	}
};

#endif // INTEL_N100_GEN12_RENDER_STREAM_ANALYZER_H
