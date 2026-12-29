// Device-free tests of the byte streams consumed by the rigid palette draw.
#include "../../Libraries/Source/Renderer/RigidRangePacking.h"
#include <stdio.h>
#include <vector>

namespace {
using namespace rts::render;
int failures = 0;
#define CHECK(x) do { if (!(x)) { ++failures; fprintf(stderr, "line %d: %s\n", __LINE__, #x); } } while (0)

void CheckOrderedPacking(unsigned int stride)
{
	// Deliberately unaligned host images, nonzero binding offsets, reversed
	// discovery order, overlapping index/vertex ranges and a repeated triangle.
	const unsigned int vbOffset = 5, ibOffset = 4;
	const uint16_t raw[] = { 99, 0, 2, 1, 7, 4, 5, 6, 3, 4, 12, 12, 12 };
	std::vector<unsigned char> vb(1 + vbOffset + 6 * stride);
	std::vector<unsigned char> ib(1 + ibOffset + sizeof(raw));
	for (size_t i = 0; i < vb.size(); ++i)
		vb[i] = static_cast<unsigned char>(i * 43 + i / 11);
	memcpy(ib.data() + 1 + ibOffset, raw, sizeof(raw));
	const auto beforeVB = vb, beforeIB = ib;
	const RenderRigidRange ranges[] = {
		// The first declaration covers [2,4), actual vertices cover [1,6).
		{ 2, UINT_MAX, 4, 6, 4, -2 },
		{ 1, 0, 1, 3, 1, 1 },
		{ 4, 44, 2, 3, 7, -1 },
		{ 1, 0, 12, 3, 10, -9 }
	};
	const unsigned int starts[] = { 1, 1, 2, 3 }, lengths[] = { 5, 3, 4, 1 };
	const uint16_t expected[] = { 4, 1, 2, 3, 0, 1, 5, 7, 6, 11, 8, 9, 12, 12, 12 };
	RigidRangePackingPlan plan;
	const RenderResult result = PlanRigidRangePacking(ranges, 4,
		vb.data() + 1, vb.size() - 1, stride, vbOffset,
		ib.data() + 1, ib.size() - 1, ibOffset, 13, 15, plan);
	CHECK(result == RENDER_RESULT_OK);
	if (result != RENDER_RESULT_OK) return;
	CHECK(plan.rangeCount == 4 && plan.vertexCount == 13 && plan.indexCount == 15);
	const unsigned char guard = 0xDB;
	std::vector<unsigned char> vertices(2 + 13 * stride, guard);
	std::vector<unsigned char> ids(2 + 13, guard);
	std::vector<unsigned char> indices(2 + sizeof(expected), guard);
	PackRigidRanges(plan, vertices.data() + 1, ids.data() + 1, indices.data() + 1);
	CHECK(vertices.front() == guard && vertices.back() == guard);
	CHECK(ids.front() == guard && ids.back() == guard);
	CHECK(indices.front() == guard && indices.back() == guard);
	CHECK(memcmp(indices.data() + 1, expected, sizeof(expected)) == 0);
	unsigned int vertex = 0, index = 0;
	for (unsigned int i = 0; i < 4; ++i)
	{
		const size_t firstByte = vbOffset + starts[i] * stride;
		CHECK(plan.spans[i].vertexByteBegin == firstByte);
		CHECK(plan.spans[i].vertexByteEnd == firstByte + lengths[i] * stride);
		CHECK(memcmp(vertices.data() + 1 + vertex * stride,
			vb.data() + 1 + firstByte, lengths[i] * stride) == 0);
		for (unsigned int j = 0; j < lengths[i]; ++j) CHECK(ids[1 + vertex++] == i);
		// Independent indexed fetch oracle, including every color/UV byte.
		for (unsigned int j = 0; j < ranges[i].indexCount; ++j, ++index)
		{
			const int original = ranges[i].baseVertex + raw[ranges[i].startIndex + j];
			const unsigned int packed = expected[index];
			CHECK(ids[1 + packed] == i);
			CHECK(memcmp(vertices.data() + 1 + packed * stride,
				vb.data() + 1 + vbOffset + original * stride, stride) == 0);
		}
	}
	CHECK(vb == beforeVB && ib == beforeIB);
}

void CheckLimits()
{
	unsigned char v[32] = {};
	const uint16_t triangle[] = { 65535, 65535, 65535 };
	RenderRigidRange repeated[RENDER_RIGID_INSTANCE_MAX];
	for (auto &range : repeated) range = { 1, 0, 65535, 3, 0, -65535 };
	RigidRangePackingPlan plan;
	CHECK(PlanRigidRangePacking(repeated, RENDER_RIGID_INSTANCE_MAX,
		v, sizeof(v), 32, 0, triangle, sizeof(triangle), 0, 32, 96, plan) == RENDER_RESULT_OK);
	CHECK(plan.rangeCount == 32 && plan.vertexCount == 32 && plan.indexCount == 96);
	unsigned char vertices[32 * 32] = {}, ids[32] = {};
	uint16_t indices[96] = {};
	PackRigidRanges(plan, vertices, ids, indices);
	for (unsigned int i = 0; i < 96; ++i) CHECK(indices[i] == i / 3 && ids[i / 3] == i / 3);

	// The R16 address limit does not cap the number of submitted indices.
	const unsigned int perRange = 98304;
	std::vector<uint16_t> shared(perRange, 65535), combined(2 * perRange);
	repeated[0].indexCount = repeated[1].indexCount = perRange;
	CHECK(PlanRigidRangePacking(repeated, 2, v, sizeof(v), 32, 0, shared.data(),
		shared.size() * sizeof(uint16_t), 0, 2, 196608, plan) == RENDER_RESULT_OK);
	CHECK(plan.vertexCount == 2 && plan.indexCount == 196608);
	PackRigidRanges(plan, vertices, ids, combined.data());
	CHECK(combined.front() == 0 && combined[perRange - 1] == 0 &&
		combined[perRange] == 1 && combined.back() == 1);
	CHECK(PlanRigidRangePacking(repeated, 2, v, sizeof(v), 32, 0, shared.data(),
		shared.size() * sizeof(uint16_t), 0, 2, 196607, plan) == RENDER_RESULT_UNSUPPORTED);

	std::vector<unsigned char> wide(65536U * 32U);
	std::vector<unsigned char> packed(wide.size()), palette(65536);
	uint16_t raw[] = { 0, 65534, 1, 65535, 65535, 65535 };
	const RenderRigidRange boundaries[] = {
		{ 65536, 0, 0, 3, 0, 0 }, { 1, 0, 65535, 3, 3, -65535 }
	};
	CHECK(PlanRigidRangePacking(boundaries, 2, wide.data(), wide.size(), 32, 0,
		raw, sizeof(raw), 0, UINT_MAX, UINT_MAX, plan) == RENDER_RESULT_OK);
	CHECK(plan.vertexCount == 65536 && plan.indexCount == 6);
	PackRigidRanges(plan, packed.data(), palette.data(), indices);
	CHECK(memcmp(indices, raw, sizeof(raw)) == 0);
	CHECK(palette[65534] == 0 && palette[65535] == 1);
	raw[1] = 65535; // Both draws still valid. Combined span now needs 65537.
	CHECK(PlanRigidRangePacking(boundaries, 2, wide.data(), wide.size(), 32, 0,
		raw, sizeof(raw), 0, UINT_MAX, UINT_MAX, plan) == RENDER_RESULT_UNSUPPORTED);
	CHECK(!plan.rangeCount && !plan.vertexCount && !plan.indexCount);
}

void CheckRejectedInputs()
{
	unsigned char vertices[3 * 32] = {};
	uint16_t indices[] = { 0, 1, 2, 1, 0, 2 };
	const RenderRigidRange valid = { 3, 0, 0, 3, 0, 0 };
	RenderRigidRange ranges[] = { valid, valid };
	ranges[1].startIndex = 3;
	RigidRangePackingPlan plan;
	const auto check = [&](RenderResult expected, unsigned int count = 2,
		unsigned int maxV = 6, unsigned int maxI = 6, unsigned int stride = 32,
		unsigned int vbOffset = 0, unsigned int ibOffset = 0)
	{
		CHECK(PlanRigidRangePacking(ranges, count, vertices, sizeof(vertices), stride, vbOffset,
			indices, sizeof(indices), ibOffset, maxV, maxI, plan) == expected);
		CHECK(!plan.rangeCount && !plan.vertexCount && !plan.indexCount);
	};
	const RenderResult invalid = RENDER_RESULT_INVALID_ARGUMENT;
	check(invalid, 0);
	check(invalid, 1);
	check(invalid, RENDER_RIGID_INSTANCE_MAX + 1);
	check(invalid, 2, 6, 6, 0);
	check(invalid, 2, 6, 6, 32, 1);
	check(invalid, 2, 6, 6, 32, 0, 2);
	check(invalid, 2, 6, 6, 32, UINT_MAX);
	check(invalid, 2, 6, 6, 32, 0, UINT_MAX);
	check(RENDER_RESULT_UNSUPPORTED, 2, 6, 6, 28);
	check(RENDER_RESULT_UNSUPPORTED, 2, 5);
	check(RENDER_RESULT_UNSUPPORTED, 2, 6, 5);
	check(RENDER_RESULT_UNSUPPORTED, 2, 0, 0);
	indices[5] = 3;
	check(invalid, 2, 0, 0); // A later bad index takes priority over capacity fallback.
	indices[5] = 2;
	ranges[1] = { 1, 0, 1, 3, 3, -1 }; // Valid declaration, negative actual address.
	check(invalid);
	ranges[1] = { 1, 0, 0, 3, 3, INT_MIN };
	check(invalid);
	ranges[1] = { 1, 0, UINT_MAX, 3, 3, INT_MAX };
	check(invalid);
	ranges[1] = { 2, 0, 2, 3, 3, 0 }; // Actual addresses fit, declared end does not.
	check(invalid, 2, 1, 1);
	ranges[1] = { UINT_MAX, 0, 0, 3, 3, 0 };
	check(invalid);
	ranges[1] = valid;
	ranges[1].vertexCount = 0;
	check(invalid);
	ranges[1] = valid;
	ranges[1].indexCount = 0;
	check(invalid);
	ranges[1].indexCount = 2;
	check(invalid);
	ranges[1].indexCount = UINT_MAX;
	check(invalid);
	ranges[1] = valid;
	ranges[1].startIndex = UINT_MAX;
	check(invalid);
	ranges[1] = valid;
	check(invalid, 2, 6, 6, 32, 0, 1); // R16 binding must be aligned.
	CHECK(PlanRigidRangePacking(nullptr, 2, vertices, sizeof(vertices), 32, 0,
		indices, sizeof(indices), 0, 6, 6, plan) == invalid);
	CHECK(PlanRigidRangePacking(ranges, 2, nullptr, sizeof(vertices), 32, 0,
		indices, sizeof(indices), 0, 6, 6, plan) == invalid);
	CHECK(PlanRigidRangePacking(ranges, 2, vertices, sizeof(vertices), 32, 0,
		nullptr, sizeof(indices), 0, 6, 6, plan) == invalid);
}
}

int main()
{
	CheckOrderedPacking(32);
	CheckOrderedPacking(36);
	CheckLimits();
	CheckRejectedInputs();
	return failures ? 1 : 0;
}
