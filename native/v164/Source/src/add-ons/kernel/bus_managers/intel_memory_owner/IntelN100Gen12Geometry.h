// SPDX-License-Identifier: MIT
#ifndef INTEL_N100_GEN12_GEOMETRY_H
#define INTEL_N100_GEN12_GEOMETRY_H

#include <stddef.h>
#include <stdint.h>


// Derives bounded Gen12 per-vertex fetch ranges from immutable draw inputs.
// This analyzer does not parse or emit commands and does not authorize queue
// publication. Callers must pass index bytes copied into the owning request.
class IntelN100Gen12Geometry {
public:
	// GFX12 supports the 33 VBs advertised by ANV for Gen11 and later.
	static const size_t kMaxVertexBindings = 33;
	static const size_t kMaxVertexElements = 32;
	// Bound kernel-side index snapshot copies and scans for the initial RCS
	// geometry path. Vulkan limits must not advertise larger indexed draws.
	static const size_t kMaxIndexSnapshotBytes = 256 * 1024;

	enum Result {
		Success,
		InvalidArgument,
		InvalidDraw,
		InvalidIndexBuffer,
		InvalidVertexBuffer,
		InvalidVertexElement,
		InvalidVertexIndex,
		InvalidAddress,
		InvalidSize,
		OutOfBounds,
		NoActiveLease,
		UnmappedResource,
		InsufficientScratch
	};

	struct Draw {
		bool indexed;
		uint32_t firstVertex;
		uint32_t vertexCount;
		uint32_t firstIndex;
		uint32_t indexCount;
		int32_t vertexOffset;
	};

	struct IndexBuffer {
		uint64_t gpuAddress;
		size_t byteSize;
		uint8_t indexSize;
	};

	struct VertexBuffer {
		uint32_t binding;
		uint64_t gpuAddress;
		size_t byteSize;
		uint32_t stride;
	};

	struct VertexElement {
		uint32_t binding;
		uint32_t offset;
		uint32_t byteSize;
		uint32_t alignment;
	};

	struct FetchRange {
		uint32_t binding;
		uint64_t gpuAddress;
		size_t byteSize;
	};

	struct IndexSnapshotRange {
		uint64_t gpuAddress;
		size_t byteSize;
	};

	struct Plan {
		uint32_t minimumVertex;
		uint32_t maximumVertex;
		// Raw analysis leaves this zero. Owner admission fills it only with the
		// GPU address paired with the immutable kernel-owned index snapshot.
		uint64_t ownerIndexGpuAddress;
		size_t indexByteSize;
		size_t vertexRangeCount;
		FetchRange vertexRanges[kMaxVertexBindings];
	};

	// Validate the three screen-space vertices of a full-target rectangle from
	// the immutable position range. Disabled clipping makes the coordinates
	// part of the bounds proof. No floating-point arithmetic is needed.
	static bool ValidateFullScreenRectangle(const uint8_t* positions, size_t size,
		uint32_t width, uint32_t height)
	{
		return ValidateFullScreenRectangleAtDepth(positions, size, width, height, 0);
	}

	static bool ValidateDepthClearRectangle(const uint8_t* positions, size_t size,
		uint32_t width, uint32_t height)
	{
		if (positions == NULL || size != 9 * sizeof(uint32_t))
			return false;
		const uint32_t depth = ReadUnsignedLittleEndian(positions + 2 * sizeof(uint32_t), 4);
		return depth <= UINT32_C(0x3f800000)
			&& ValidateFullScreenRectangleAtDepth(positions, size, width, height, depth);
	}

	// BLORP identity copy maps each output pixel center to the same source
	// texel. The tiled readback variant uses one fewer unused VUE slot.
	static bool ValidateIdentityCopyConstants(const uint8_t* bytes, size_t size,
		bool tiledReadback)
	{
		static const uint32_t expected[] = {
			0, 0, 0, 0, 0x3f800000, 0x3f000000, 0x3f800000, 0x3f000000,
			0, 0, 0, 0, 0, 0, 0, 0,
		};
		if (bytes == NULL || size != (tiledReadback ? 48u : sizeof(expected)))
			return false;
		for (size_t i = 0; i < size / sizeof(uint32_t); ++i) {
			if (ReadUnsignedLittleEndian(bytes + i * sizeof(uint32_t), 4) != expected[i])
				return false;
		}
		return true;
	}

	static Result GetIndexSnapshotRange(const Draw& draw,
		const IndexBuffer* indexBuffer, IndexSnapshotRange& range)
	{
		range = {};
		if (!draw.indexed || draw.indexCount == 0)
			return Success;
		if (indexBuffer == NULL)
			return InvalidArgument;
		if (indexBuffer->indexSize != 2 && indexBuffer->indexSize != 4)
			return InvalidIndexBuffer;
		if (indexBuffer->byteSize == 0)
			return InvalidIndexBuffer;
		if (indexBuffer->gpuAddress % indexBuffer->indexSize != 0
			|| !IsAddressRange(indexBuffer->gpuAddress,
				(uint64_t)indexBuffer->byteSize))
			return InvalidAddress;

		uint64_t indexOffset;
		uint64_t indexByteSize;
		if (!Multiply(draw.firstIndex, indexBuffer->indexSize, indexOffset)
			|| !Multiply(draw.indexCount, indexBuffer->indexSize,
				indexByteSize))
			return InvalidSize;
		if (indexOffset > (uint64_t)indexBuffer->byteSize
			|| indexByteSize > (uint64_t)indexBuffer->byteSize - indexOffset)
			return OutOfBounds;
		if (indexByteSize > MaxSizeT())
			return InvalidSize;
		if (indexByteSize > kMaxIndexSnapshotBytes)
			return InvalidSize;

		uint64_t selectedIndexAddress;
		if (!Add(indexBuffer->gpuAddress, indexOffset,
				selectedIndexAddress)
			|| !IsAddressRange(selectedIndexAddress, indexByteSize))
			return InvalidAddress;
		range.gpuAddress = selectedIndexAddress;
		range.byteSize = (size_t)indexByteSize;
		return Success;
	}

	static Result Analyze(const Draw& draw, const IndexBuffer* indexBuffer,
		const uint8_t* indexSnapshot, size_t indexSnapshotBytes,
		const VertexBuffer* vertexBuffers, size_t vertexBufferCount,
		const VertexElement* vertexElements, size_t vertexElementCount,
		Plan& plan, bool indexedCut16 = false)
	{
		plan = {};
		if (indexedCut16 && (!draw.indexed || indexBuffer == NULL || indexBuffer->indexSize != 2))
			return InvalidDraw;
		if (draw.indexed ? draw.indexCount == 0 : draw.vertexCount == 0) {
			return Success;
		}

		Plan candidate = {};
		if (draw.indexed) {
			IndexSnapshotRange indexRange = {};
			const Result indexRangeResult = GetIndexSnapshotRange(draw,
				indexBuffer, indexRange);
			if (indexRangeResult != Success)
				return indexRangeResult;
			if (indexSnapshot == NULL
				|| indexSnapshotBytes != indexRange.byteSize)
				return InvalidSize;
			candidate.indexByteSize = indexRange.byteSize;

			uint32_t minimum = UINT32_MAX;
			uint32_t maximum = 0;
			bool hasVertex = false;
			for (uint32_t i = 0; i < draw.indexCount; ++i) {
				const uint64_t byteOffset = (uint64_t)i
					* indexBuffer->indexSize;
				const uint32_t index = ReadUnsignedLittleEndian(indexSnapshot + byteOffset,
					indexBuffer->indexSize);
				if (indexedCut16 && index == UINT16_MAX)
					continue;
				hasVertex = true;
				const int64_t effective = (int64_t)index
					+ (int64_t)draw.vertexOffset;
				if (effective < 0 || (uint64_t)effective > UINT32_MAX)
					return InvalidVertexIndex;
				if ((uint32_t)effective < minimum)
					minimum = (uint32_t)effective;
				if ((uint32_t)effective > maximum)
					maximum = (uint32_t)effective;
			}
			if (!hasVertex)
				return InvalidDraw;
			candidate.minimumVertex = minimum;
			candidate.maximumVertex = maximum;
		} else {
			const uint64_t lastVertex = (uint64_t)draw.firstVertex
				+ (uint64_t)draw.vertexCount - 1;
			if (lastVertex > UINT32_MAX)
				return InvalidDraw;
			candidate.minimumVertex = draw.firstVertex;
			candidate.maximumVertex = (uint32_t)lastVertex;
		}

		// A vertex shader may consume only built-in values such as VertexIndex.
		// Such draws have no vertex-buffer fetches; indexed draws still validate
		// and snapshot their index buffer above.
		if (vertexBufferCount == 0 && vertexElementCount == 0) {
			plan = candidate;
			return Success;
		}

		if (vertexBuffers == NULL || vertexBufferCount == 0
			|| vertexBufferCount > kMaxVertexBindings
			|| vertexElements == NULL || vertexElementCount == 0
			|| vertexElementCount > kMaxVertexElements)
			return InvalidArgument;

		for (size_t i = 0; i < vertexBufferCount; ++i) {
			const VertexBuffer& buffer = vertexBuffers[i];
			if (buffer.byteSize == 0)
				return InvalidVertexBuffer;
			if (!IsAddressRange(buffer.gpuAddress,
					(uint64_t)buffer.byteSize))
				return InvalidAddress;
			for (size_t previous = 0; previous < i; ++previous) {
				if (vertexBuffers[previous].binding == buffer.binding)
					return InvalidVertexBuffer;
			}
		}

		for (size_t i = 0; i < vertexElementCount; ++i) {
			const VertexElement& element = vertexElements[i];
			if (element.byteSize == 0 || element.alignment == 0
				|| (element.alignment & (element.alignment - 1)) != 0)
				return InvalidVertexElement;

			const VertexBuffer* buffer = FindBuffer(vertexBuffers,
				vertexBufferCount, element.binding);
			if (buffer == NULL)
				return InvalidVertexElement;
			if (buffer->stride == 0) {
				if (element.offset > buffer->byteSize
					|| element.byteSize > buffer->byteSize - element.offset)
					return InvalidVertexElement;
				// A zero stride uses the same constant element for every vertex.
			} else if (element.offset > buffer->stride
				|| element.byteSize > buffer->stride - element.offset
				|| buffer->stride % element.alignment != 0) {
				return InvalidVertexElement;
			}
			if ((buffer->gpuAddress + element.offset)
					% element.alignment != 0)
				return InvalidVertexElement;
		}

		for (size_t i = 0; i < vertexBufferCount; ++i) {
			const VertexBuffer& buffer = vertexBuffers[i];
			bool used = false;
			uint64_t minimumElementOffset = UINT64_MAX;
			uint64_t maximumElementEnd = 0;
			for (size_t j = 0; j < vertexElementCount; ++j) {
				if (vertexElements[j].binding != buffer.binding)
					continue;
				used = true;
				const uint64_t elementOffset = vertexElements[j].offset;
				const uint64_t elementEnd = elementOffset
					+ vertexElements[j].byteSize;
				if (elementOffset < minimumElementOffset)
					minimumElementOffset = elementOffset;
				if (elementEnd > maximumElementEnd)
					maximumElementEnd = elementEnd;
			}
			if (!used)
				continue;

			uint64_t firstVertexOffset;
			uint64_t lastVertexOffset;
			uint64_t startOffset;
			uint64_t endOffset;
			if (buffer.stride == 0) {
				startOffset = minimumElementOffset;
				endOffset = maximumElementEnd;
			} else {
				if (!Multiply(candidate.minimumVertex, buffer.stride,
						firstVertexOffset)
					|| !Multiply(candidate.maximumVertex, buffer.stride,
						lastVertexOffset)
					|| !Add(firstVertexOffset, minimumElementOffset,
						startOffset)
					|| !Add(lastVertexOffset, maximumElementEnd, endOffset))
					return OutOfBounds;
			}
			if (endOffset > (uint64_t)buffer.byteSize
				|| endOffset < startOffset)
				return OutOfBounds;
			const uint64_t rangeByteSize = endOffset - startOffset;
			if (rangeByteSize > MaxSizeT())
				return InvalidSize;

			uint64_t rangeAddress;
			if (!Add(buffer.gpuAddress, startOffset, rangeAddress)
				|| !IsAddressRange(rangeAddress, rangeByteSize))
				return InvalidAddress;
			FetchRange& range = candidate.vertexRanges[
				candidate.vertexRangeCount++];
			range.binding = buffer.binding;
			range.gpuAddress = rangeAddress;
			range.byteSize = (size_t)rangeByteSize;
		}

		if (candidate.vertexRangeCount == 0)
			return InvalidVertexElement;
		plan = candidate;
		return Success;
	}

private:
	static bool ValidateFullScreenRectangleAtDepth(const uint8_t* positions, size_t size,
		uint32_t width, uint32_t height, uint32_t depth)
	{
		if (positions == NULL || size != 9 * sizeof(uint32_t)
			|| width == 0 || height == 0 || width > 16384 || height > 16384)
			return false;
		const uint32_t floatWidth = ExactPositiveFloatBits(width);
		const uint32_t floatHeight = ExactPositiveFloatBits(height);
		const uint32_t expected[] = {floatWidth, floatHeight, depth,
			0, floatHeight, depth, 0, 0, depth};
		for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
			if (ReadUnsignedLittleEndian(positions + i * sizeof(uint32_t), 4)
				!= expected[i])
				return false;
		}
		return true;
	}


	static uint64_t MaxSizeT()
	{
		return (uint64_t)(size_t)-1;
	}

	static bool Add(uint64_t left, uint64_t right, uint64_t& result)
	{
		if (right > UINT64_MAX - left)
			return false;
		result = left + right;
		return true;
	}

	static bool Multiply(uint64_t left, uint64_t right, uint64_t& result)
	{
		if (right != 0 && left > UINT64_MAX / right)
			return false;
		result = left * right;
		return true;
	}

	static bool IsAddressRange(uint64_t address, uint64_t byteSize)
	{
		const uint64_t addressLimit = UINT64_C(1) << 48;
		return address < addressLimit && byteSize != 0
			&& byteSize <= addressLimit - address;
	}

	static uint32_t ExactPositiveFloatBits(uint32_t value)
	{
		unsigned exponent = 0;
		for (uint32_t bits = value; bits > 1; bits >>= 1)
			++exponent;
		return ((127 + exponent) << 23)
			| ((value << (23 - exponent)) & UINT32_C(0x007fffff));
	}

	static uint32_t ReadUnsignedLittleEndian(const uint8_t* bytes, uint8_t size)
	{
		uint32_t value = bytes[0] | ((uint32_t)bytes[1] << 8);
		if (size == 4)
			value |= ((uint32_t)bytes[2] << 16)
				| ((uint32_t)bytes[3] << 24);
		return value;
	}

	static const VertexBuffer* FindBuffer(const VertexBuffer* buffers,
		size_t bufferCount, uint32_t binding)
	{
		for (size_t i = 0; i < bufferCount; ++i) {
			if (buffers[i].binding == binding)
				return &buffers[i];
		}
		return NULL;
	}
};

#endif // INTEL_N100_GEN12_GEOMETRY_H
