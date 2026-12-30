#pragma once

#include "Lib/HeightMapDynamicLightKernel.h"
#include <string.h>

// Coordinates and bounds are map cells, with inclusive light/cell overlap.
struct HeightMapDynamicLightBounds
{
	int minX, minY, maxX, maxY;
	int prevMinX, prevMinY, prevMaxX, prevMaxY;
};

struct HeightMapDynamicLightEnvelope
{
	int x0, y0, x1, y1;
};

// Input to one prepared tile, in owner traversal order. The scene lights
// include the pre-cull list. Bounds include the last footprint to be erased.
template<unsigned MaxLights>
struct HeightMapDynamicLightSources
{
	HeightMapDynamicLightBounds bounds[MaxLights];
	HeightMapDynamicLightSceneLight lights[MaxLights];
	HeightMapDynamicLightEnvelope area;
	unsigned count;
};

// A generation is only reusable on its original, still-authoritative VB.
// The caller invalidates this entry before any change to its static backup.
template<class Window, unsigned MaxLights>
struct HeightMapDynamicLightPublication
{
	unsigned generation, floatControl;
	Window window;
	HeightMapDynamicLightSources<MaxLights> sources;

	bool matches(unsigned version, unsigned control, const Window &current,
		const HeightMapDynamicLightSources<MaxLights> &inputs) const
	{
		return generation && version == generation && control == floatControl &&
			inputs.count == sources.count && inputs.count <= MaxLights &&
			inputs.area.x0 == sources.area.x0 && inputs.area.y0 == sources.area.y0 &&
			inputs.area.x1 == sources.area.x1 && inputs.area.y1 == sources.area.y1 &&
			!memcmp(inputs.bounds, sources.bounds, inputs.count * sizeof(inputs.bounds[0])) &&
			!memcmp(inputs.lights, sources.lights, inputs.count * sizeof(inputs.lights[0])) &&
			window.matches(current);
	}

	void remember(unsigned version, unsigned control, const Window &current,
		const HeightMapDynamicLightSources<MaxLights> &inputs)
	{
		generation = 0;
		if (!version || inputs.count > MaxLights) return;
		sources.count = inputs.count;
		sources.area = inputs.area;
		memcpy(sources.bounds, inputs.bounds, inputs.count * sizeof(inputs.bounds[0]));
		memcpy(sources.lights, inputs.lights, inputs.count * sizeof(inputs.lights[0]));
		window = current;
		floatControl = control;
		generation = version;
	}
};

// A single contiguous PRESERVE span covers the rectangle, including
// untouched vertices between rows. Offsets are vertices, never bytes.
struct HeightMapDynamicLightUpload
{
	unsigned firstVertex, vertexCount, rowStride, rowVertices, rows;

	bool plan(unsigned side, unsigned capacity, unsigned x, unsigned y,
		unsigned width, unsigned height)
	{
		const unsigned corners = HEIGHTMAP_DYNAMIC_LIGHT_VERTEX_COUNT;
		if (!side || !width || !height || x >= side || y >= side ||
			width > side - x || height > side - y ||
			side > capacity / corners / side || side * side * corners != capacity)
			return false;
		rowStride = side * corners;
		rowVertices = width * corners;
		rows = height;
		firstVertex = y * rowStride + x * corners;
		vertexCount = (rows - 1) * rowStride + rowVertices;
		return vertexCount && firstVertex < capacity && vertexCount <= capacity - firstVertex;
	}

	// The destination starts at the first affected vertex for either lock.
	template<class Vertex>
	void scatter(Vertex *first, const HeightMapDynamicLightVertex *staged) const
	{
		for (unsigned row = 0; row < rows; ++row)
		{
			Vertex *destination = first + row * rowStride;
			for (unsigned i = 0; i < rowVertices; ++i)
				if (staged[i].applyLighting)
					destination[i].diffuse = staged[i].diffuse;
			staged += rowVertices;
		}
	}
};

inline bool HeightMapDynamicLightAxisHit(int minimum, int maximum, int cell)
{
	return minimum <= cell + 1 && maximum >= cell;
}

inline bool HeightMapDynamicLightCellHit(
	const HeightMapDynamicLightBounds &light, int x, int y)
{
	return (HeightMapDynamicLightAxisHit(light.minX, light.maxX, x) &&
		HeightMapDynamicLightAxisHit(light.minY, light.maxY, y)) ||
		(HeightMapDynamicLightAxisHit(light.prevMinX, light.prevMaxX, x) &&
		HeightMapDynamicLightAxisHit(light.prevMinY, light.prevMaxY, y));
}

// Previous bounds remain in HeightMapDynamicLightCellHit above so cells from
// a moved or disabled light are still rewritten. Contributor selection uses
// the current light parameters and exact captured vertex extents.
// Return an order-preserving contributor subsequence. Directional lights
// affect every rewritten cell regardless of their own bounds. Unknown types
// are retained so the full-list validator can select the legacy fallback.
inline bool HeightMapSelectDynamicLightContributors(
	const HeightMapDynamicLightSceneLight *lights,
	unsigned lightCount,
	const HeightMapDynamicLightVertexBounds &vertexBounds,
	HeightMapDynamicLightSceneLight *selected, unsigned *selectedCount)
{
	if (selectedCount == 0 || (lightCount != 0 &&
		(lights == 0 || selected == 0)) ||
		lightCount > HEIGHTMAP_DYNAMIC_LIGHT_MAX_LIGHTS)
		return false;
	*selectedCount = 0;
	for (unsigned index = 0; index < lightCount; ++index)
	{
		const HeightMapDynamicLightSceneLight &light = lights[index];
		const bool keep = light.type == HEIGHTMAP_DYNAMIC_LIGHT_DIRECTIONAL ||
			(light.type != HEIGHTMAP_DYNAMIC_LIGHT_POINT &&
			 light.type != HEIGHTMAP_DYNAMIC_LIGHT_SPOT) ||
			HeightMapDynamicLightMayContributeToVertexBounds(light,
				vertexBounds);
		if (keep)
			selected[(*selectedCount)++] = light;
	}
	return true;
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && (defined(_MSC_VER) || __cplusplus >= 201103L)
#define RTS_W3D_TILE_CAPTURE
#include <emmintrin.h>
#include <stddef.h>

// Only used with a proven contiguous HeightMapTerrainWindow. The window
// includes the clamped or wrapped halo sampled by the last row and column.
struct HeightMapDynamicLightTile
{
	enum { Side = 32 };
	unsigned rows[Side];

	template<class Window, unsigned Capacity>
	void build(const Window &window, const HeightMapDynamicLightSources<Capacity> &inputs)
	{
		const long long x = static_cast<long long>(window.x) - window.border;
		const long long y = static_cast<long long>(window.y) - window.border;
		memset(rows, 0, sizeof(rows));
		for (unsigned i = 0; i < inputs.count; ++i)
		{
			const HeightMapDynamicLightBounds &light = inputs.bounds[i];
			add(light.minX - x - 1, light.minY - y - 1, light.maxX - x, light.maxY - y);
			add(light.prevMinX - x - 1, light.prevMinY - y - 1, light.prevMaxX - x, light.prevMaxY - y);
		}
	}

	// The generation also certifies that the static backup has not been
	// rewritten. Equal envelope and window imply the same vertex bounds.
	// Reapply the same conservative selection to both validated lists,
	// retaining every directional light, duplicates and original order.
	template<class Window, unsigned Capacity>
	bool equivalent(const HeightMapDynamicLightPublication<Window, Capacity> &published,
		unsigned version, unsigned control, const Window &window,
		const HeightMapDynamicLightSources<Capacity> &inputs,
		const HeightMapDynamicLightVertexBounds &bounds) const
	{
		const HeightMapDynamicLightSources<Capacity> &prior = published.sources;
		if (!version || version != published.generation || control != published.floatControl ||
			inputs.count != prior.count || inputs.count > Capacity ||
			inputs.area.x0 != prior.area.x0 || inputs.area.y0 != prior.area.y0 ||
			inputs.area.x1 != prior.area.x1 || inputs.area.y1 != prior.area.y1 ||
			!window.matches(published.window)) return false;
		unsigned a = 0, b = 0;
		for (;;)
		{
			while (a < inputs.count && !HeightMapDynamicLightMayContributeToVertexBounds(inputs.lights[a], bounds)) ++a;
			while (b < prior.count && !HeightMapDynamicLightMayContributeToVertexBounds(prior.lights[b], bounds)) ++b;
			if (a == inputs.count || b == prior.count) break;
			if (memcmp(&inputs.lights[a++], &prior.lights[b++], sizeof(inputs.lights[0]))) return false;
		}
		if (a != inputs.count || b != prior.count) return false;
		HeightMapDynamicLightTile previous;
		previous.build(window, prior);
		return !memcmp(rows, previous.rows, sizeof(rows));
	}

	struct Normal { Real x, y, z; };

	// Only share the terrain normal. XYZ and diffuse can differ even on
	// coincident corners (flipped cells and cliffs), so copy every vertex.
	template<class Window, class Vertex, class MakeNormal>
	void capture(const Window &window, const Vertex *data, int x0, int y0, int x1, int y1,
		HeightMapDynamicLightVertex *out, HeightMapDynamicLightVertexBounds &bounds,
		const MakeNormal &makeNormal) const
	{
		static_assert(offsetof(Vertex, x) == 0 && offsetof(Vertex, y) == 4 &&
			offsetof(Vertex, z) == 8 && offsetof(Vertex, diffuse) == 12 &&
			offsetof(HeightMapDynamicLightVertex, diffuse) == 12, "Packed XYZ and diffuse");
		Normal normals[2][Side + 1];
		unsigned long long ready[2] = {0, 0};
		const __m128 xyz = _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1));
		__m128 lo, hi;
		memcpy(&lo, data + 4*(y0*Side + x0), sizeof(lo));
		lo = hi = _mm_and_ps(lo, xyz);
		for (int y = y0; y < y1; ++y)
		{
			ready[(y + 1) & 1] = 0;
			const Vertex *source = data + 4*(y*Side + x0);
			for (int x = x0; x < x1; ++x)
			{
				const bool hit = (rows[y] & (1u << x)) != 0;
				for (int corner = 0; corner < 4; ++corner, ++source, ++out)
				{
					__m128 position;
					memcpy(&position, source, sizeof(position));
					memcpy(out, &position, sizeof(position));
					position = _mm_and_ps(position, xyz);
					lo = _mm_min_ps(position, lo);
					hi = _mm_max_ps(position, hi);
					out->applyLighting = hit ? 1 : 0;
					Normal normal = {0, 0, 1};
					if (hit)
					{
						const int u = x + (corner == 1 || corner == 2);
						const int v = y + (corner >= 2);
						const unsigned long long bit = 1ull << u;
						Normal &cached = normals[v & 1][u];
						if (!(ready[v & 1] & bit))
						{
							cached = makeNormal(window.samples[v+1][u+2] - window.samples[v+1][u],
								window.samples[v+2][u+1] - window.samples[v][u+1]);
							ready[v & 1] |= bit;
						}
						normal = cached;
					}
					out->normalX = normal.x;
					out->normalY = normal.y;
					out->normalZ = normal.z;
				}
			}
		}
		float lower[4], upper[4];
		_mm_storeu_ps(lower, lo);
		_mm_storeu_ps(upper, hi);
		bounds = {lower[0], lower[1], lower[2], upper[0], upper[1], upper[2]};
	}

private:
	void add(long long left, long long top, long long right, long long bottom)
	{
		if (left < 0) left = 0;
		if (top < 0) top = 0;
		if (right >= Side) right = Side - 1;
		if (bottom >= Side) bottom = Side - 1;
		if (left > right || top > bottom) return;
		const unsigned mask = (~0u << left) & (~0u >> (Side - 1 - right));
		for (int y = static_cast<int>(top); y <= bottom; ++y) rows[y] |= mask;
	}
};
#endif

// xCoords/yCoords are the exact wrapped cell coordinates for this VB tile.
inline bool HeightMapFindDynamicLightEnvelope(
	const int *xCoords, int width, const int *yCoords, int height,
	const HeightMapDynamicLightBounds *lights, int lightCount,
	HeightMapDynamicLightEnvelope &envelope)
{
	envelope.x0 = width;
	envelope.y0 = height;
	envelope.x1 = 0;
	envelope.y1 = 0;
	for (int lightIndex = 0; lightIndex < lightCount; ++lightIndex)
	{
		const HeightMapDynamicLightBounds &light = lights[lightIndex];
		for (int previous = 0; previous < 2; ++previous)
		{
			const int minX = previous ? light.prevMinX : light.minX;
			const int maxX = previous ? light.prevMaxX : light.maxX;
			const int minY = previous ? light.prevMinY : light.minY;
			const int maxY = previous ? light.prevMaxY : light.maxY;
			int firstX = width, lastX = -1;
			int firstY = height, lastY = -1;
			for (int x = 0; x < width; ++x)
				if (HeightMapDynamicLightAxisHit(minX, maxX, xCoords[x]))
				{
					if (firstX == width) firstX = x;
					lastX = x;
				}
			for (int y = 0; y < height; ++y)
				if (HeightMapDynamicLightAxisHit(minY, maxY, yCoords[y]))
				{
					if (firstY == height) firstY = y;
					lastY = y;
				}
			if (lastX < 0 || lastY < 0) continue;
			if (firstX < envelope.x0) envelope.x0 = firstX;
			if (firstY < envelope.y0) envelope.y0 = firstY;
			if (lastX + 1 > envelope.x1) envelope.x1 = lastX + 1;
			if (lastY + 1 > envelope.y1) envelope.y1 = lastY + 1;
			if (envelope.x0 == 0 && envelope.y0 == 0 &&
				envelope.x1 == width && envelope.y1 == height)
				return true;
		}
	}
	return envelope.x1 > envelope.x0 && envelope.y1 > envelope.y0;
}
