#pragma once

#include <cstdlib>
#include <stddef.h>

// Positive ground-cell admission results for one ordinary, synchronous search.
// Coordinates use the ground map's x-major layout. Clients validate individual
// cells or both ends of an in-bounds monotone ground segment before access.
class PathfindLineAdmissionCache
{
public:
	PathfindLineAdmissionCache() : m_entries(NULL), m_stride(0) {}
	~PathfindLineAdmissionCache()
	{
		if (m_entries)
			std::free(m_entries);
	}

	void activate(int lastX, int lastY)
	{
		const size_t maxCells = 1024 * 1024;
		if (m_entries || lastX < 0 || lastY < 0)
			return;
		const size_t width = static_cast<size_t>(lastX) + 1;
		const size_t height = static_cast<size_t>(lastY) + 1;
		if (width > maxCells / height)
			return;

		m_entries = static_cast<unsigned short *>(std::calloc(width * height, sizeof(*m_entries)));
		m_stride = height;
	}

	bool isActive() const { return m_entries != NULL; }
#if defined(_WIN64)
	// activate caps the entire allocation at 2^20 entries.
	int stride() const { return static_cast<int>(m_stride); }
#endif

	// 0 = unknown, 1 = admitted only, 2..65535 = exact listed cost.
	// A listed cost of 0 or 1 deliberately takes the ordinary callback.
	void invalidateCost(int x, int y)
	{
		unsigned short &entry = get(x, y);
		if (entry > 1)
			entry = 1;
	}

	unsigned short &get(int x, int y)
	{
		return m_entries[static_cast<size_t>(x) * m_stride + static_cast<size_t>(y)];
	}

private:
	PathfindLineAdmissionCache(const PathfindLineAdmissionCache &);
	PathfindLineAdmissionCache &operator=(const PathfindLineAdmissionCache &);

	unsigned short *m_entries;
	size_t m_stride;
};

// Only for fixed-mode ground rays in the serial ordinary search. Every
// successful step has a live open/closed cell with blockedByAlly cleared.
// Neighbor expansion and layer changes skip listed cells. Other line writes
// must invalidate our copy, since a layer lookup can fall back to ground.
template <class Finder, class Cell, class Callback>
class PathfindGroundLineVisit
{
public:
	PathfindGroundLineVisit(PathfindLineAdmissionCache &cache, Callback callback,
		unsigned int startCost, unsigned int step)
		: m_cache(cache), m_callback(callback), m_cost(startCost), m_step(step) {}

	int operator()(Finder *finder, Cell *from, Cell *to, int x, int y, void *data)
	{
		if (!from)
			return m_callback(finder, from, to, x, y, data);

		unsigned short &entry = m_cache.get(x, y);
		if (canSkip(entry, m_cost, m_step))
			return 0;
		return relax(finder, from, to, x, y, entry, data);
	}

#if defined(_WIN64)
	// The caller verifies both endpoints on the same rectangular ground map.
	// The original walker visits a minor-axis step BEFORE each major-axis
	// step, and may visit one more minor-axis cell beyond the endpoint.
	template <class Layer>
	int walkGround(Finder *finder, Cell **map, Layer layer,
		int x, int y, int endX, int endY, void *data)
	{
		int result = m_callback(finder, NULL, &map[x][y], x, y, data);
		if (result)
			return result;

		const int sx = endX >= x ? 1 : -1, sy = endY >= y ? 1 : -1;
		const int dx = (endX - x) * sx, dy = (endY - y) * sy;
		const bool alongX = dx >= dy;
		const int major = alongX ? dx : dy, minor = alongX ? dy : dx;
		const int ax = alongX ? sx : 0, ay = alongX ? 0 : sy;
		const int bx = alongX ? 0 : sx, by = alongX ? sy : 0;
		const int majorStep = ax * m_cache.stride() + ay;
		const int minorStep = bx * m_cache.stride() + by;
		unsigned short *entry = &m_cache.get(x, y);
		// Only the cold path needs the two map addresses. On a run of
		// listed costs, advance the cache cursor and count axis steps.
		const GroundRay ray = { finder, map, data, x, y, ax, ay, bx, by };
		const unsigned int step = m_step;
		unsigned int cost = m_cost;
		int num = major / 2, minorCount = 0;
		for (int i = 0; i < major; ++i) {
			num += minor;
			if (num >= major) {
				num -= major;
				++minorCount;
				entry += minorStep;
				if (!canSkip(*entry, cost, step)) {
					m_cost = cost;
					result = relaxGround(ray, i, minorCount, true, *entry);
					if (result)
						return result;
					cost = m_cost;
				}
			}

			entry += majorStep;
			if (!canSkip(*entry, cost, step)) {
				m_cost = cost;
				result = relaxGround(ray, i + 1, minorCount, false, *entry);
				if (result)
					return result;
				cost = m_cost;
			}
		}
		m_cost = cost;

		// After all major steps, the cursor is at (endX, endY).
		// Preserve the zero-length case, where the old loop tries y+1.
		if (num + minor >= major) {
			Cell *tail = finder->getCell(layer, endX + bx, endY + by);
			if (tail)
				return (*this)(finder, &map[endX][endY], tail, endX + bx, endY + by, data);
		}
		return 0;
	}
#endif

private:
#if defined(_WIN64)
	struct GroundRay
	{
		Finder *finder;
		Cell **map;
		void *data;
		int x, y, ax, ay, bx, by;
	};

	// Keep map address arithmetic out of the cached traversal loop.
#if defined(_MSC_VER)
	__declspec(noinline)
#endif
	int relaxGround(const GroundRay &ray, int majorCount, int minorCount,
		bool minorStep, unsigned short &entry)
	{
		const int x = ray.x + majorCount * ray.ax + minorCount * ray.bx;
		const int y = ray.y + majorCount * ray.ay + minorCount * ray.by;
		const int fromX = x - (minorStep ? ray.bx : ray.ax);
		const int fromY = y - (minorStep ? ray.by : ray.ay);
		return relax(ray.finder, &ray.map[fromX][fromY], &ray.map[x][y], x, y, entry, ray.data);
	}
#endif

	static bool canSkip(unsigned int entry, unsigned int &cost, unsigned int step)
	{
		// Compare before truncation, exactly like the relaxation in the callback.
		if (entry > 1 && entry <= cost + step) {
			cost = entry;
			return true;
		}
		return false;
	}

	int relax(Finder *finder, Cell *from, Cell *to, int x, int y, unsigned short &entry, void *data)
	{
		const int result = m_callback(finder, from, to, x, y, data);
		if (result == 0) {
			// Read the stored cost, including no-improvement and wrapped writes.
			m_cost = to->getCostSoFar();
			entry = static_cast<unsigned short>(m_cost > 1 ? m_cost : 1);
		}
		return result;
	}

	PathfindLineAdmissionCache &m_cache;
	Callback m_callback;
	unsigned int m_cost;
	unsigned int m_step;
};
