// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdint.h>

#include <IntelN100Gen12Geometry.h>

using Geometry = IntelN100Gen12Geometry;

static void
TestClearRectangleMatchesCompleteTarget()
{
	// V53's decoded screen-space rectangle: (256,256,0), (0,256,0), (0,0,0).
	uint8_t positions[] = {
		0, 0, 0x80, 0x43, 0, 0, 0x80, 0x43, 0, 0, 0, 0,
		0, 0, 0, 0, 0, 0, 0x80, 0x43, 0, 0, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	};
	assert(Geometry::ValidateFullScreenRectangle(positions, sizeof(positions),
		256, 256));
	assert(!Geometry::ValidateFullScreenRectangle(positions, sizeof(positions),
		256, 128));
	assert(!Geometry::ValidateFullScreenRectangle(positions, sizeof(positions) - 1,
		256, 256));
	positions[3] = 0x7f; // Non-finite coordinate.
	assert(!Geometry::ValidateFullScreenRectangle(positions, sizeof(positions),
		256, 256));
}


static void
TestInterleavedIndexedDrawProducesExactFetchSpans()
{
	const uint8_t indices[] = {0, 0, 2, 0, 1, 0};
	const Geometry::Draw draw = {true, 0, 0, 0, 3, 0};
	const Geometry::IndexBuffer indexBuffer = {0x2000, 64, 2};
	const Geometry::VertexBuffer vertexBuffers[] = {
		{0, 0x1000, 64, 16}
	};
	const Geometry::VertexElement elements[] = {
		{0, 0, 8, 4},
		{0, 8, 4, 4}
	};
	Geometry::Plan plan = {};
	assert(Geometry::Analyze(draw, &indexBuffer, indices, sizeof(indices),
		vertexBuffers, 1, elements, 2, plan) == Geometry::Success);
	assert(plan.minimumVertex == 0 && plan.maximumVertex == 2);
	assert(plan.ownerIndexGpuAddress == 0 && plan.indexByteSize == 6);
	assert(plan.vertexRangeCount == 1);
	assert(plan.vertexRanges[0].binding == 0);
	assert(plan.vertexRanges[0].gpuAddress == 0x1000);
	assert(plan.vertexRanges[0].byteSize == 44);
}


static void
TestIndexedDrawUsesSelectedIndexSliceAcrossBindings()
{
	const uint8_t indices[] = {2, 0, 3, 0};
	const Geometry::Draw draw = {true, 0, 0, 1, 2, 0};
	const Geometry::IndexBuffer indexBuffer = {0x2000, 8, 2};
	const Geometry::VertexBuffer vertexBuffers[] = {
		{0, 0x1000, 64, 8},
		{1, 0x3000, 64, 12}
	};
	const Geometry::VertexElement elements[] = {
		{0, 0, 4, 4},
		{1, 4, 4, 4}
	};
	Geometry::Plan plan = {};
	assert(Geometry::Analyze(draw, &indexBuffer, indices, sizeof(indices),
		vertexBuffers, 2, elements, 2, plan) == Geometry::Success);
	assert(plan.minimumVertex == 2 && plan.maximumVertex == 3);
	assert(plan.ownerIndexGpuAddress == 0 && plan.indexByteSize == 4);
	assert(plan.vertexRangeCount == 2);
	assert(plan.vertexRanges[0].binding == 0);
	assert(plan.vertexRanges[0].gpuAddress == 0x1010);
	assert(plan.vertexRanges[0].byteSize == 12);
	assert(plan.vertexRanges[1].binding == 1);
	assert(plan.vertexRanges[1].gpuAddress == 0x301c);
	assert(plan.vertexRanges[1].byteSize == 16);
}


static void
TestNonIndexedDrawUsesFirstVertex()
{
	const Geometry::Draw draw = {false, 4, 2, 0, 0, 0};
	const Geometry::VertexBuffer vertexBuffers[] = {
		{0, 0x4000, 128, 16}
	};
	const Geometry::VertexElement elements[] = {
		{0, 8, 4, 4}
	};
	Geometry::Plan plan = {};
	assert(Geometry::Analyze(draw, NULL, NULL, 0, vertexBuffers, 1,
		elements, 1, plan) == Geometry::Success);
	assert(plan.minimumVertex == 4 && plan.maximumVertex == 5);
	assert(plan.indexByteSize == 0 && plan.vertexRangeCount == 1);
	assert(plan.vertexRanges[0].gpuAddress == 0x4048);
	assert(plan.vertexRanges[0].byteSize == 20);
}


static void
TestZeroStrideReadsOneConstantAttributeRange()
{
	const Geometry::Draw draw = {false, 23, 7, 0, 0, 0};
	const Geometry::VertexBuffer vertexBuffers[] = {
		{0, 0x8000, 64, 0}
	};
	const Geometry::VertexElement elements[] = {
		{0, 8, 12, 4}
	};
	Geometry::Plan plan = {};

	assert(Geometry::Analyze(draw, NULL, NULL, 0, vertexBuffers, 1,
		elements, 1, plan) == Geometry::Success);
	assert(plan.minimumVertex == 23 && plan.maximumVertex == 29);
	assert(plan.vertexRangeCount == 1);
	assert(plan.vertexRanges[0].binding == 0);
	assert(plan.vertexRanges[0].gpuAddress == 0x8008);
	assert(plan.vertexRanges[0].byteSize == 12);

	const Geometry::VertexBuffer shortBuffer[] = {
		{0, 0x9000, 16, 0}
	};
	assert(Geometry::Analyze(draw, NULL, NULL, 0, shortBuffer, 1,
		elements, 1, plan) == Geometry::InvalidVertexElement);
}


static void
TestSupportsGen12MaximumVertexBindingCount()
{
	const size_t kBindingCount = 33;
	const size_t kAttributeCount = 29;
	const Geometry::Draw draw = {false, 0, 1, 0, 0, 0};
	Geometry::VertexBuffer vertexBuffers[kBindingCount] = {};
	Geometry::VertexElement elements[kAttributeCount] = {};
	for (size_t i = 0; i < kBindingCount; ++i) {
		vertexBuffers[i] = {(uint32_t)i, 0x100000 + i * 0x1000, 4, 4};
	}
	for (size_t i = 0; i < kAttributeCount; ++i)
		elements[i] = {(uint32_t)i, 0, 4, 4};

	Geometry::Plan plan = {};
	assert(Geometry::Analyze(draw, NULL, NULL, 0, vertexBuffers,
		kBindingCount, elements, kAttributeCount, plan) == Geometry::Success);
	assert(plan.vertexRangeCount == kAttributeCount);
	for (size_t i = 0; i < kAttributeCount; ++i)
		assert(plan.vertexRanges[i].binding == i);
}


static void
TestBuiltInOnlyDrawNeedsNoVertexFetches()
{
	Geometry::Plan plan = {};
	const Geometry::Draw nonIndexed = {false, 5, 3, 0, 0, 0};
	assert(Geometry::Analyze(nonIndexed, NULL, NULL, 0, NULL, 0, NULL, 0,
		plan) == Geometry::Success);
	assert(plan.minimumVertex == 5 && plan.maximumVertex == 7);
	assert(plan.indexByteSize == 0 && plan.vertexRangeCount == 0);

	const uint8_t indices[] = {4, 0, 6, 0};
	const Geometry::Draw indexed = {true, 0, 0, 0, 2, 0};
	const Geometry::IndexBuffer indexBuffer = {0x5000, 4, 2};
	assert(Geometry::Analyze(indexed, &indexBuffer, indices, sizeof(indices),
		NULL, 0, NULL, 0, plan) == Geometry::Success);
	assert(plan.minimumVertex == 4 && plan.maximumVertex == 6);
	assert(plan.indexByteSize == 4 && plan.vertexRangeCount == 0);
}


static void
TestNegativeVertexOffsetIsCheckedAfterIndexDecode()
{
	const uint8_t indices[] = {2, 0, 3, 0};
	const Geometry::Draw draw = {true, 0, 0, 0, 2, -1};
	const Geometry::IndexBuffer indexBuffer = {0x2000, 4, 2};
	const Geometry::VertexBuffer vertexBuffers[] = {
		{0, 0x1000, 64, 8}
	};
	const Geometry::VertexElement elements[] = {
		{0, 0, 4, 4}
	};
	Geometry::Plan plan = {};
	assert(Geometry::Analyze(draw, &indexBuffer, indices, sizeof(indices),
		vertexBuffers, 1, elements, 1, plan) == Geometry::Success);
	assert(plan.minimumVertex == 1 && plan.maximumVertex == 2);

	const uint8_t underflowingIndices[] = {0, 0, 2, 0};
	assert(Geometry::Analyze(draw, &indexBuffer, underflowingIndices,
		sizeof(underflowingIndices), vertexBuffers, 1, elements, 1, plan)
		== Geometry::InvalidVertexIndex);
}


static void
TestThirtyTwoBitIndicesAreDecodedLittleEndian()
{
	const uint8_t indices[] = {0, 0, 1, 0};
	const Geometry::Draw draw = {true, 0, 0, 0, 1, 0};
	const Geometry::IndexBuffer indexBuffer = {0x2000, 4, 4};
	const Geometry::VertexBuffer vertexBuffers[] = {
		{0, 0x1000, 262148, 4}
	};
	const Geometry::VertexElement elements[] = {
		{0, 0, 4, 4}
	};
	Geometry::Plan plan = {};
	assert(Geometry::Analyze(draw, &indexBuffer, indices, sizeof(indices),
		vertexBuffers, 1, elements, 1, plan) == Geometry::Success);
	assert(plan.minimumVertex == 65536 && plan.maximumVertex == 65536);
	assert(plan.vertexRanges[0].gpuAddress == 0x41000);
	assert(plan.vertexRanges[0].byteSize == 4);
}


static void
TestIndexSnapshotSizeIsBoundedForBothWidths()
{
	static const size_t kExpectedLimit = Geometry::kMaxIndexSnapshotBytes;
	static uint8_t indices[kExpectedLimit + 4] = {};
	const Geometry::VertexBuffer vertexBuffers[] = {
		{0, 0x1000, 4, 4}
	};
	const Geometry::VertexElement elements[] = {{0, 0, 4, 4}};

	for (uint8_t indexSize = 2; indexSize <= 4; indexSize += 2) {
		const uint32_t maximumCount = kExpectedLimit / indexSize;
		const Geometry::IndexBuffer indexBuffer = {
			0x2000, kExpectedLimit, indexSize
		};
		const Geometry::Draw maximumDraw = {
			true, 0, 0, 0, maximumCount, 0
		};		Geometry::IndexSnapshotRange range = {};
		assert(Geometry::GetIndexSnapshotRange(maximumDraw, &indexBuffer,
			range) == Geometry::Success);
		assert(range.byteSize == kExpectedLimit);
		Geometry::Plan plan = {};
		assert(Geometry::Analyze(maximumDraw, &indexBuffer, indices,
			kExpectedLimit, vertexBuffers, 1, elements, 1, plan)
			== Geometry::Success);
		assert(plan.indexByteSize == kExpectedLimit);

		const Geometry::Draw oversizedDraw = {
			true, 0, 0, 0, maximumCount + 1, 0
		};
		const Geometry::IndexBuffer oversizedBuffer = {
			0x2000, kExpectedLimit + 4, indexSize
		};
		assert(Geometry::GetIndexSnapshotRange(oversizedDraw,
			&oversizedBuffer, range) == Geometry::InvalidSize);
		plan.indexByteSize = 13;
		plan.vertexRangeCount = 2;
		assert(Geometry::Analyze(oversizedDraw, &oversizedBuffer, indices,
			kExpectedLimit + indexSize, vertexBuffers, 1, elements, 1, plan)
			== Geometry::InvalidSize);
		assert(plan.indexByteSize == 0 && plan.vertexRangeCount == 0);
	}
}


static void
TestMalformedIndexAndElementRangesAreRejected()
{
	const uint8_t indices[] = {2, 0, 3, 0};
	const Geometry::Draw draw = {true, 0, 0, 0, 2, 0};
	const Geometry::IndexBuffer indexBuffer = {0x2000, 4, 2};
	const Geometry::VertexBuffer vertexBuffers[] = {
		{0, 0x1000, 64, 8}
	};
	const Geometry::VertexElement elements[] = {
		{0, 0, 4, 4}
	};
	Geometry::Plan plan = {};
	plan.indexByteSize = 91;
	plan.vertexRangeCount = 7;
	assert(Geometry::Analyze(draw, &indexBuffer, indices, 3,
		vertexBuffers, 1, elements, 1, plan) == Geometry::InvalidSize);
	assert(plan.indexByteSize == 0 && plan.vertexRangeCount == 0);

	const Geometry::IndexBuffer badWidth = {0x2000, 8, 3};
	assert(Geometry::Analyze(draw, &badWidth, indices, sizeof(indices),
		vertexBuffers, 1, elements, 1, plan)
		== Geometry::InvalidIndexBuffer);

	const Geometry::IndexBuffer unaligned = {0x2001, 8, 2};
	assert(Geometry::Analyze(draw, &unaligned, indices, sizeof(indices),
		vertexBuffers, 1, elements, 1, plan) == Geometry::InvalidAddress);

	const Geometry::VertexElement misaligned[] = {{0, 2, 4, 4}};
	assert(Geometry::Analyze(draw, &indexBuffer, indices, sizeof(indices),
		vertexBuffers, 1, misaligned, 1, plan)
		== Geometry::InvalidVertexElement);

	const Geometry::VertexElement widerThanStride[] = {{0, 4, 8, 4}};
	assert(Geometry::Analyze(draw, &indexBuffer, indices, sizeof(indices),
		vertexBuffers, 1, widerThanStride, 1, plan)
		== Geometry::InvalidVertexElement);

	const Geometry::VertexBuffer tooSmall[] = {{0, 0x1000, 19, 8}};
	assert(Geometry::Analyze(draw, &indexBuffer, indices, sizeof(indices),
		tooSmall, 1, elements, 1, plan) == Geometry::OutOfBounds);
}


static void
TestArithmeticOverflowAndDuplicateBindingsAreRejected()
{
	const Geometry::Draw overflowingDraw = {
		false, UINT32_MAX, 2, 0, 0, 0
	};
	const Geometry::VertexBuffer vertexBuffers[] = {
		{0, 0x1000, 64, 8}
	};
	const Geometry::VertexElement elements[] = {{0, 0, 4, 4}};
	Geometry::Plan plan = {};
	assert(Geometry::Analyze(overflowingDraw, NULL, NULL, 0,
		vertexBuffers, 1, elements, 1, plan) == Geometry::InvalidDraw);

	const Geometry::Draw indexedDraw = {true, 0, 0, 0, 1, 0};
	const uint8_t index[] = {0, 0};
	const Geometry::IndexBuffer indexBuffer = {0x2000, 2, 2};
	const Geometry::VertexBuffer duplicateBindings[] = {
		{0, 0x1000, 64, 8},
		{0, 0x3000, 64, 8}
	};
	assert(Geometry::Analyze(indexedDraw, &indexBuffer, index, sizeof(index),
		duplicateBindings, 2, elements, 1, plan)
		== Geometry::InvalidVertexBuffer);

	const uint64_t addressLimit = UINT64_C(1) << 48;
	const Geometry::VertexBuffer wrappingBuffer[] = {
		{0, addressLimit - 8, 16, 8}
	};
	assert(Geometry::Analyze(indexedDraw, &indexBuffer, index, sizeof(index),
		wrappingBuffer, 1, elements, 1, plan) == Geometry::InvalidAddress);
}


static void
TestIndexedCutUsesFrozenUint16Elements()
{
	const Geometry::Draw draw = {true, 0, 0, 0, 4, -1};
	const Geometry::IndexBuffer index = {0x2000, 8, 2};
	const Geometry::VertexBuffer vb = {0, 0x3000, 32, 8};
	const Geometry::VertexElement ve = {0, 0, 4, 4};
	uint8_t bytes[] = {2, 0, 0xff, 0xff, 4, 0, 1, 0};
	Geometry::Plan plan = {};
	assert(Geometry::Analyze(draw, &index, bytes, sizeof(bytes), &vb, 1, &ve, 1,
		plan, true) == Geometry::Success);
	assert(plan.minimumVertex == 0 && plan.maximumVertex == 3 && plan.indexByteSize == 8);
	assert(Geometry::Analyze(draw, &index, bytes, sizeof(bytes), &vb, 1, &ve, 1,
		plan, false) != Geometry::Success);
	bytes[0] = 0;
	assert(Geometry::Analyze(draw, &index, bytes, sizeof(bytes), &vb, 1, &ve, 1,
		plan, true) == Geometry::InvalidVertexIndex);
	for (size_t i = 0; i < sizeof(bytes); ++i)
		bytes[i] = 0xff;
	assert(Geometry::Analyze(draw, &index, bytes, sizeof(bytes), &vb, 1, &ve, 1,
		plan, true) == Geometry::InvalidDraw);
}


int
main()
{
	TestIndexedCutUsesFrozenUint16Elements();
	TestClearRectangleMatchesCompleteTarget();
	TestInterleavedIndexedDrawProducesExactFetchSpans();
	TestIndexedDrawUsesSelectedIndexSliceAcrossBindings();
	TestNonIndexedDrawUsesFirstVertex();
	TestZeroStrideReadsOneConstantAttributeRange();
	TestSupportsGen12MaximumVertexBindingCount();
	TestBuiltInOnlyDrawNeedsNoVertexFetches();
	TestNegativeVertexOffsetIsCheckedAfterIndexDecode();
	TestThirtyTwoBitIndicesAreDecodedLittleEndian();
	TestIndexSnapshotSizeIsBoundedForBothWidths();
	TestMalformedIndexAndElementRangesAreRejected();
	TestArithmeticOverflowAndDuplicateBindingsAreRejected();
	return 0;
}
