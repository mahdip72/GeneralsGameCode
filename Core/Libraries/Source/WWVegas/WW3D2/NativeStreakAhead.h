/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2025 Electronic Arts Inc.
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
// BaseTypeCore selects GameEngine warning levels. Keep the renderer's
// existing diagnostics for the rest of each translation unit.
#ifdef _MSC_VER
#pragma warning(push)
#endif
#include "Lib/ParticleRenderPage.h"
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include "WWMath/vector3.h"
#include "WWMath/matrix3d.h"
#include "WWMath/Vector3i.h"
#include "WW3D2/dx8fvf.h"
#include <cstring>
#include <emmintrin.h>

namespace rts { namespace streak {

// SimpleDynVecClass::Add_Multiple grows even on an exact fit. Require
// spare capacity in every array before changing any of the active counts.
template<class Positions, class Widths, class Colors, class Color, class Invalidate>
bool FillWarm(Positions &positions, Widths &widths, Colors &colors, unsigned count,
	int positionCapacity, int widthCapacity, int colorCapacity,
	const Vector3 *xyz, const float *sizes, const Color *rgba, Invalidate invalidate)
{
	if (!xyz || !sizes || !rgba || count < 2 || count > 512 ||
		positionCapacity <= static_cast<int>(count) ||
		widthCapacity <= static_cast<int>(count) ||
		colorCapacity <= static_cast<int>(count))
		return false;
	const auto fill = [count](auto &target, const auto *values) {
		target.Delete_All(false);
		auto *out = target.Add_Multiple(static_cast<int>(count));
		for (unsigned i = 0; i < count; ++i) out[i] = values[i];
	};
	fill(positions, xyz);
	invalidate();
	fill(widths, sizes);
	fill(colors, rgba);
	invalidate();
	return true;
}

// The compute job owns a share of this page, never a manager or renderer.
// Source offsets are unique within a tick, including after emitter deletion.
struct AheadPage
{
	enum : unsigned { MaxPoints = 4096, MaxRanges = 384, MaxChunk = 129, SourceCapacity = 16384 };
	struct Range { unsigned source, first, count, vertices; float sphere[4]; };
	uint64_t epoch, phase;
	unsigned fp, used, ranges;
	bool packed, shortLanes, built, sourceSpace;
	float camera[16];
	const Matrix3D objectTransform{true};
	const float lineWidth = 0.0f;
	unsigned short index[SourceCapacity];
	Range spans[MaxRanges];
	ParticleRenderInput inputs[MaxPoints];
	Vector3 keyPoints[MaxPoints];
	float widths[MaxPoints];
	unsigned personalities[MaxPoints];
	VertexFormatXYZUV1 vertices[2 * MaxPoints];
	Vector3i faces[2 * MaxPoints];

	void begin(uint64_t tick, uint64_t submission, unsigned control, bool useSource = false)
	{
		sourceSpace = useSource;
		epoch = tick;
		phase = submission;
		fp = control;
		used = ranges = 0;
		built = false;
		std::memset(index, 0, sizeof(index));
	}

	void append(unsigned source, const ParticleRenderInput *values, unsigned n)
	{
		if (!values || n < 2 || n > MaxChunk || n > MaxPoints - used ||
			ranges == MaxRanges || source >= SourceCapacity || n > SourceCapacity - source)
			return;
		std::memcpy(inputs + used, values, n * sizeof(*values));
		spans[ranges] = {source, used, n, 0, {}};
		index[source] = static_cast<unsigned short>(++ranges);
		used += n;
	}

	const Range *find(unsigned source, unsigned n) const
	{
		if (source >= SourceCapacity || !index[source]) return nullptr;
		const Range &range = spans[index[source] - 1];
		return range.source == source && range.count == n && range.vertices >= 3 &&
			range.vertices <= 2 * n ? &range : nullptr;
	}

	// Select the same packed-plane mode as the live renderer on GAME.
	void selectMode(bool lanes);
	void build(unsigned rangeIndex);
};
static_assert(sizeof(AheadPage) < 640 * 1024, "bounded particle preparation");

// Stack-only GAME view. Late callbacks may replace the render phase or the
// tick, so check both at the point of use, after reading the real matrices.
struct AheadCandidate
{
	const AheadPage &page;
	const AheadPage::Range &span;
	const ParticleRenderPage &live;
	const uint64_t &phase;
	unsigned long long &hits;

	bool current(unsigned count) const
	{
		return phase == page.phase && live.epoch() == page.epoch && count == span.count &&
			page.fp == (_mm_getcsr() & ~_MM_EXCEPT_MASK);
	}

	// The object sphere is evaluated before GET_VIEW. It depends only on
	// the original coordinates and the line's width/subdivision settings.
	bool sphere(const Vector3 *points, unsigned count, float width, unsigned subdivisions,
		Vector3 &center, float &radius) const
	{
		if (!page.sourceSpace || subdivisions || std::memcmp(&width, &page.lineWidth, sizeof(width)) ||
			!current(count) || std::memcmp(points, page.keyPoints + span.first, count * sizeof(*points)))
			return false;
		center.Set(span.sphere[0], span.sphere[1], span.sphere[2]);
		radius = span.sphere[3];
		return true;
	}

	// A source key is valid only with the exact object transform used by
	// the worker. Numeric equality would also admit negative zeros.
	bool matches(const void *camera, const Vector3 *points, const float *widths,
		const unsigned *personalities, unsigned count, bool packed, bool shortLanes,
		const Matrix3D *object = nullptr) const
	{
		if (page.sourceSpace != (object != nullptr) || !current(count) ||
			page.packed != packed || page.shortLanes != shortLanes ||
			std::memcmp(page.camera, camera, sizeof(page.camera)))
			return false;
		if (object) {
			static_assert(sizeof(Matrix3D) == 12 * sizeof(float), "packed object matrix");
			if (std::memcmp(object, &page.objectTransform, sizeof(Matrix3D))) return false;
		}
		const unsigned first = span.first;
		return !std::memcmp(points, page.keyPoints + first, count * sizeof(*points)) &&
			!std::memcmp(widths, page.widths + first, count * sizeof(*widths)) &&
			!std::memcmp(personalities, page.personalities + first, count * sizeof(*personalities));
	}

	void copy(VertexFormatXYZUV1 *vertices, Vector3i *faces) const
	{
		std::memcpy(vertices, page.vertices + 2 * span.first, span.vertices * sizeof(*vertices));
		if (faces) std::memcpy(faces, page.faces + 2 * span.first, (span.vertices - 2) * sizeof(*faces));
		++hits;
	}
};

} }
#endif
