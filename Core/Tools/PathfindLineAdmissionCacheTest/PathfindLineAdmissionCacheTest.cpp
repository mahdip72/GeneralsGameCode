#if defined(_WIN64)
static unsigned spanTaken, spanRefused;
#define RTS_TEST_PATH_SPAN_RESULT(index, taken) (++((taken) ? spanTaken : spanRefused))
#endif
#include "GameLogic/PathfindLineAdmissionCache.h"
#undef RTS_TEST_PATH_SPAN_RESULT

#include <limits.h>
#include <stdio.h>

static bool testCoordinatesAndSearchLifetime()
{
	PathfindLineAdmissionCache firstSearch;
	if (firstSearch.isActive())
		return false;
	firstSearch.activate(2, 4);
	if (!firstSearch.isActive())
		return false;
	for (int x = 0; x <= 2; ++x)
	{
		for (int y = 0; y <= 4; ++y)
		{
			if (firstSearch.get(x, y) != 0)
				return false;
			firstSearch.get(x, y) = 1;
		}
	}

	PathfindLineAdmissionCache nextSearch;
	nextSearch.activate(2, 4);
	if (!nextSearch.isActive())
		return false;
	nextSearch.get(1, 2) = 1;
	return firstSearch.get(2, 4) == 1 && nextSearch.get(2, 4) == 0 &&
		nextSearch.get(1, 2) == 1 && nextSearch.get(2, 1) == 0;
}

static bool testAllocationBounds()
{
	PathfindLineAdmissionCache cache;
	cache.activate(-1, 4);
	if (cache.isActive())
		return false;
	cache.activate(4, -1);
	if (cache.isActive())
		return false;
	cache.activate(INT_MAX, INT_MAX);
	if (cache.isActive())
		return false;
	cache.activate(1024, 1023);
	if (cache.isActive())
		return false;
	cache.activate(1023, 1023);
	if (!cache.isActive() || cache.get(1023, 1023) != 0)
		return false;
	cache.get(1023, 1023) = 1;
	cache.activate(0, 0);
	return cache.get(1023, 1023) == 1;
}


struct TestCell
{
	unsigned short cost;
	bool listed;
	bool ally;
	int parent;
	unsigned int getCostSoFar() const { return cost; }
};

struct TestSearch
{
	TestCell cells[8];
	int changes[32];
	int count;
	int calls;
	int reject;
	int noInfo;
};

static int relax(TestSearch *s, TestCell *from, TestCell *to, int x, int, void *)
{
	if (!from)
		return 0;
	++s->calls;
	if (x == s->reject || (!to->listed && x == s->noInfo))
		return 1;
	to->ally = false;
	const unsigned int proposal = from->getCostSoFar() + 5;
	if (to->listed && to->cost <= proposal)
		return 0;
	to->cost = static_cast<unsigned short>(proposal);
	to->listed = true;
	to->parent = static_cast<int>(from - s->cells);
	s->changes[s->count++] = x;
	return 0;
}

static bool compareRay(TestSearch &plain, TestSearch &fast, PathfindLineAdmissionCache &cache,
	const int *path, int length)
{
	typedef int (*Callback)(TestSearch *, TestCell *, TestCell *, int, int, void *);
	PathfindGroundLineVisit<TestSearch, TestCell, Callback> visit(cache, relax, fast.cells[path[0]].cost, 5);
	for (int i = 0; i < length; ++i) {
		const int x = path[i];
		const int old = relax(&plain, i ? &plain.cells[path[i-1]] : NULL, &plain.cells[x], x, 0, NULL);
		const int now = visit(&fast, i ? &fast.cells[path[i-1]] : NULL, &fast.cells[x], x, 0, NULL);
		if (old != now || plain.count != fast.count)
			return false;
		for (int k = 0; k < plain.count; ++k)
			if (plain.changes[k] != fast.changes[k])
				return false;
		for (int j = 0; j < 8; ++j) {
			const TestCell &a = plain.cells[j], &b = fast.cells[j];
			if (a.cost != b.cost || a.listed != b.listed || a.ally != b.ally || a.parent != b.parent)
				return false;
		}
		if (old)
			break;
	}
	return true;
}

static bool testListedCosts()
{
	PathfindLineAdmissionCache cache;
	cache.activate(7, 0);
	if (!cache.isActive())
		return false;
	TestSearch plain = {};
	plain.cells[0].listed = plain.cells[1].listed = plain.cells[7].listed = true;
	plain.cells[0].cost = 95;
	plain.cells[1].cost = 100;
	plain.cells[1].ally = true;
	plain.cells[7].cost = 55;
	plain.noInfo = 4;
	plain.reject = 5;
	TestSearch fast = plain;
	const int ray[] = {0, 1, 2, 3, 4, 5, 6};
	if (!compareRay(plain, fast, cache, ray, 7) || cache.get(1, 0) != 100 ||
		fast.cells[1].ally || cache.get(4, 0) > 1 || fast.cells[5].listed)
		return false;
	// An admission followed by allocation failure cannot certify a listed cell.
	cache.get(4, 0) = 1;
	plain.noInfo = fast.noInfo = -1;
	if (!compareRay(plain, fast, cache, ray, 7) || fast.calls != plain.calls - 3 ||
		cache.get(5, 0) != 0 || fast.cells[6].listed)
		return false;
	// A bridge fallback lowers cell 1. Failing to demote 100 would suppress
	// the improvement of cell 2 from 105 to 65 on the next ground ray.
	relax(&plain, &plain.cells[7], &plain.cells[1], 1, 0, NULL);
	relax(&fast, &fast.cells[7], &fast.cells[1], 1, 0, NULL);
	cache.invalidateCost(1, 0);
	cache.invalidateCost(6, 0);
	if (cache.get(1, 0) != 1 || cache.get(6, 0) != 0 ||
		!compareRay(plain, fast, cache, ray, 7) || fast.cells[2].cost != 65)
		return false;
	for (unsigned int i = 65530; i <= 65535; ++i) {
		PathfindLineAdmissionCache wrap;
		wrap.activate(7, 0);
		if (!wrap.isActive())
			return false;
		TestSearch a = {};
		a.cells[0].listed = true;
		a.cells[0].cost = static_cast<unsigned short>(i);
		TestSearch b = a;
		if (!compareRay(a, b, wrap, ray, 7) || !compareRay(a, b, wrap, ray, 7))
			return false;
	}
	return true;
}

#if defined(_WIN64)
struct RayGrid
{
	struct Cell
	{
		int id;
		unsigned short cost;
		unsigned int getCostSoFar() const { return cost; }
		enum { NO_UNITS = 0, UNIT_GOAL = 1, UNIT_PRESENT_MOVING = 2, UNIT_GOAL_OTHER_MOVING = 5 };
		int getLayer() const { return 0; }
		int getFlags() const { return NO_UNITS; }
		enum { CELL_CLEAR = 0 };
		int getType() const { return CELL_CLEAR; }
		bool hasInfo() const { return false; }
		bool getPinched() const { return false; }
	};
	struct Zones
	{
		enum { ZONE_BLOCK_SIZE = 10 };
		bool allMarked;
		bool clipIsPassable(int x, int y) const { return allMarked || x || y; }
	};
	enum { MaxX = 36, MaxY = 41 };
	Cell storage[MaxX + 1][MaxY + 1];
	enum { SpanExtent = 128 };
	Cell *rows[SpanExtent + 1];
	int trace[2 * SpanExtent + 2], calls, stopAt, width, height;
	PathfindLineAdmissionCache *invalidate;

	Cell *getCell(int layer, int x, int y)
	{
		return layer == 0 && x >= 1 && x <= width && y >= 1 && y <= height ? &rows[x][y] : NULL;
	}

	void init(PathfindLineAdmissionCache &cache, int mode, int stop, int w = 5, int h = 6)
	{
		calls = 0;
		stopAt = stop;
		width = w;
		height = h;
		invalidate = NULL;
		for (int x = 0; x <= width; ++x) {
			rows[x] = storage[x];
			for (int y = 0; y <= height; ++y) {
				Cell &c = rows[x][y];
				c.id = (height + 1)*x + y;
				c.cost = static_cast<unsigned short>(mode == 2 ? 65530 + c.id % 6 : 100 + c.id % 9);
				cache.get(x, y) = mode && c.id % 3 ? c.cost : c.id % 2;
				if (mode >= 3) {
					const bool miss = c.id == mode - 4;
					c.cost = static_cast<unsigned short>(miss ? 150 : 120 + c.id % 6);
					cache.get(x, y) = miss ? 0 : c.cost;
				}
			}
		}
	}
};

#if defined(TEST_PRODUCTION_LINE_WALK)
typedef RayGrid Pathfinder;
typedef RayGrid::Cell PathfindCell;
typedef int Int;
typedef bool Bool;
typedef int PathfindLayerEnum;
struct ICoord2D { int x, y; };
#include "PathfindLineWalk.inc"
#endif

static int rayCallback(RayGrid *grid, RayGrid::Cell *from, RayGrid::Cell *to, int x, int y, void *data)
{
	if (grid != data || !to || to != grid->getCell(0, x, y) || grid->calls >= grid->width + grid->height + 2)
		return -1;
	grid->trace[grid->calls++] = (from ? from->id : 0) * 32768 + to->id;
	if (grid->invalidate && grid->calls == 2) {
		// A callback on the first miss can invalidate later costs, even
		// those that were speculatively read in the same block.
		for (int i = 1; i <= grid->width; ++i)
			for (int j = 1; j <= grid->height; ++j)
				grid->invalidate->invalidateCost(i, j);
	}
	if (grid->calls == grid->stopAt)
		return 23;
	if (from && to->cost > from->getCostSoFar() + 5)
		to->cost = static_cast<unsigned short>(from->getCostSoFar() + 5);
	return 0;
}

typedef PathfindGroundLineVisit<RayGrid, RayGrid::Cell,
	int (*)(RayGrid *, RayGrid::Cell *, RayGrid::Cell *, int, int, void *)> RayVisit;

// Reference the original inclusive loop, including its two separate visits.
static int referenceRay(RayGrid &grid, RayVisit &visit, int x, int y, int ex, int ey)
{
	const int dx = abs(ex - x), dy = abs(ey - y);
	const int sx = ex >= x ? 1 : -1, sy = ey >= y ? 1 : -1;
	const int den = dx >= dy ? dx : dy;
	int num = den / 2;
	RayGrid::Cell *from = NULL;
	for (int pixel = 0; pixel <= den; ++pixel) {
		RayGrid::Cell *to = grid.getCell(0, x, y);
		if (!to)
			return 0;
		int result = visit(&grid, from, to, x, y, &grid);
		if (result)
			return result;
		num += dx >= dy ? dy : dx;
		if (num >= den) {
			num -= den;
			if (dx >= dy) y += sy; else x += sx;
			from = to;
			to = grid.getCell(0, x, y);
			if (!to)
				return 0;
			result = visit(&grid, from, to, x, y, &grid);
			if (result)
				return result;
		}
		if (dx >= dy) x += sx; else y += sy;
		from = to;
	}
	return 0;
}

static bool testRayBlockCommit()
{
	// Force a real block hit and a miss in each lane, independently of
	// whether walkGround is currently selecting the accelerated policy.
	unsigned short storage[160] = {};
	for (int major = 4; major <= 32; ++major)
	for (int minor = 0; minor <= major; ++minor)
	for (int num = 0; num < major + minor; ++num) {
		const int majorStep = major % 2 ? -16 : 1;
		const int minorStep = major % 2 ? 1 : -16;
		const PathfindRayBlock block(major, minor, majorStep, minorStep);
		for (int miss = -1; miss < 4; ++miss) {
			unsigned short *at = storage + 80, *end = at;
			unsigned int cost = 65535u;
			int current = num, expected = num, count = 7, expectedCount = 7;
			for (int j = 0; j < 4; ++j) {
				const bool takeMinor = expected >= major;
				expected += takeMinor ? -major : minor;
				expectedCount += takeMinor;
				end += takeMinor ? minorStep : majorStep;
				// First lane must compare without 16-bit addition wrap.
				*end = static_cast<unsigned short>(j == miss ? (j < 2 ? j : 100) :
					(j == 0 ? 65535 : 5 * j));
			}
			const bool advanced = block.advance(at, current, count, cost, 5);
			if (advanced != (miss < 0)) return false;
			if (advanced) {
				if (at != end || current != expected || count != expectedCount || cost != *end)
					return false;
			} else if (at != storage + 80 || current != num || count != 7 || cost != 65535u) {
				return false;
			}
		}
	}
	return true;
}

#if defined(_MSC_VER) && defined(_M_X64)
static bool testWavePacket()
{
	// The extra four X columns and Y margins protect every unaligned
	// vector load. Reject even a one-cell overrun on either edge.
	for (int sx = -1; sx <= 1; sx += 2)
	for (int sy = -1; sy <= 1; sy += 2) {
		const int y = sy > 0 ? 3 : 60;
		const int gx = sx > 0 ? 59 : 4, gy = sy > 0 ? 55 : 8;
		if (!PathfindRayOctet::columnsFit(y, gx, gy, sx, sy, 64, 64) ||
			PathfindRayOctet::columnsFit(y - sy, gx, gy, sx, sy, 64, 64) ||
			PathfindRayOctet::columnsFit(y, gx + sx, gy, sx, sy, 64, 64) ||
			PathfindRayOctet::columnsFit(y, gx, gy + sy, sx, sy, 64, 64)) return false;
	}
	if (!PathfindRayOctet::fitsWave(32, 1, 5) || !PathfindRayOctet::fitsWave(8191, 4095, 5) ||
		PathfindRayOctet::fitsWave(31, 512, 5) || PathfindRayOctet::fitsWave(8192, 512, 5) ||
		PathfindRayOctet::fitsWave(128, 4096, 5) || PathfindRayOctet::fitsWave(128, 512, 4))
		return false;
	static unsigned short storage[2 * 8 * 4095 + 1];
	unsigned short *const start = storage + 8 * 4095;
	// Include both signs, the zero slope, equal axes and the maximal
	// signed phase. Check every possible first miss including a mismatch
	// solely in a lane's high byte, which sets just the odd mask bit.
	for (int period = 32; period <= 8191; ++period) {
		const int minor = period % 3 == 0 ? 0 : period % 3 == 1 ? period / 2 : period / 3;
		const int major = period - minor;
		const int sx = period & 1 ? -4095 : 4095, sy = period & 2 ? -1 : 1;
		const int a = period & 4 ? sx : sy, b = period & 4 ? sy : sx;
		PathfindRayOctet wave;
		const __m128i low = wave.prepareWave(major, minor, a, b);
		PathfindRayOctet columns = wave;
		const __m128i physical = a == -1 ? columns.reverseColumns(low) : low;
		for (int trial = 0; trial < 4; ++trial) {
			const int phase = trial == 0 ? 0 : trial == 1 ? period-1 :
				trial == 2 ? major/2 + minor : period/3;
			int num = phase, used = 0;
			unsigned short *cells[8], *p = start;
			short counts[8];
			for (int j = 0; j < 8; ++j) {
				const bool y = num >= major;
				num += y ? -major : minor;
				used += y;
				p += y ? b : a;
				counts[j] = static_cast<short>(used);
				cells[j] = p;
				*p = static_cast<unsigned short>(400 + (j + 1) * 5);
			}
			for (int miss = -1; miss < 8; ++miss) {
				if (miss >= 0)
					*cells[miss] = static_cast<unsigned short>(trial < 2 ? trial : 400 + (miss + 1)*5 + (trial == 2 ? 1 : 256));
				__m128i carry, indices;
				unsigned tail;
				const unsigned mask = wave.probe(start, phase, 400, carry, indices, tail);
				unsigned long bit;
				if (miss < 0 ? mask != 0 : (!_BitScanForward(&bit, mask) || static_cast<int>(bit / 2) != miss))
					return false;
				if (tail != *cells[7]) return false;
				if (a == 1 || a == -1) {
					__m128i flags, positions;
					unsigned end;
					const unsigned errors = a > 0 ?
						columns.probeColumns<1>(start, phase, 400, physical, b - a, flags, positions, end) :
						columns.probeColumns<-1>(start, phase, 400, physical, b - a, flags, positions, end);
					if (end != tail || (errors != 0) != (miss >= 0)) return false;
					if (errors) {
						const int first = a > 0 ? PathfindRayOctet::prefixLength<1>(errors) :
							PathfindRayOctet::prefixLength<-1>(errors);
						if (first != miss || _mm_movemask_epi8(_mm_cmpeq_epi16(indices, positions)) != 0xffff ||
							_mm_movemask_epi8(_mm_cmpeq_epi16(carry, flags)) != 0xffff) return false;
					}
				}
				if (miss >= 0) {
					*cells[miss] = static_cast<unsigned short>(400 + (miss + 1)*5);
					continue;
				}
				short offsets[8], actual[8];
				_mm_storeu_si128(reinterpret_cast<__m128i *>(offsets), _mm_xor_si128(indices, _mm_set1_epi16(-32768)));
				_mm_storeu_si128(reinterpret_cast<__m128i *>(actual), _mm_sub_epi16(low, carry));
				for (int j = 0; j < 8; ++j)
					if (start + offsets[j] != cells[j] || counts[j] != actual[j]) return false;
				int end = phase, n = 0;
				wave.advancePhase(end, n);
				if (end != num || n != used) return false;
			}
		}
	}
	return true;
}

static bool testRayOctetCommit()
{
	if (!PathfindRayOctet::fits(32, 1, 5) || !PathfindRayOctet::fits(32767, 4095, 5) ||
		PathfindRayOctet::fits(31, 500, 5) || PathfindRayOctet::fits(32768, 500, 5) ||
		PathfindRayOctet::fits(80, 4096, 5) || PathfindRayOctet::fits(80, 0, 5) ||
		PathfindRayOctet::fits(80, 500, 4)) return false;
	// Independent unit-step oracle, every phase, mixed axes, both signs,
	// cost underflow markers, cold misses and the largest legal stride.
	static unsigned short storage[2 * 8 * 4095 + 1];
	unsigned short *const origin = storage + 8 * 4095;
	// Maximal positive period and phase, alternating diagonal decisions.
	// The last cost has the sign bit set and must be returned unsigned.
	{
		PathfindRayOctet packet;
		packet.prepare(16384, 16383, -4095, 1);
		unsigned short *at = origin, *expected = origin;
		int phase = 32766, steps = 0;
		unsigned cost = 65530;
		for (int i = 0; i < 4; ++i) {
			*++expected = 65535;
			expected -= 4095;
			*expected = 65535;
		}
		if (!packet.advance(at, phase, steps, cost) || at != expected ||
			steps != 4 || phase != 32762 || cost != 65535u) return false;
	}
	for (int major = 16; major <= 48; ++major)
	for (int minor = 0; minor <= major; ++minor) {
		const int period = major + minor;
		if (period < 32) continue;
		const int stride = major >= 47 ? 4095 : 67;
		const int a = (major & 1) ? -stride : stride;
		const int b = (minor & 1) ? -1 : 1;
		const int majorStep = (minor & 2) ? b : a;
		const int minorStep = (minor & 2) ? a : b;
		PathfindRayOctet packet;
		packet.prepare(major, minor, majorStep, minorStep);
		for (int phase = 0; phase < period; ++phase) {
			unsigned short *cells[8], *cursor = origin;
			int expectedPhase = phase, expectedMinor = 9;
			for (int i = 0; i < 8; ++i) {
				const bool takeMinor = expectedPhase >= major;
				expectedPhase += takeMinor ? -major : minor;
				expectedMinor += takeMinor;
				cursor += takeMinor ? minorStep : majorStep;
				cells[i] = cursor;
				*cursor = static_cast<unsigned short>(i == 0 ? 65535 : 5 * i);
			}
			for (int fail = -1; fail <= 8; ++fail) {
				unsigned short *at = origin;
				unsigned int cost = fail == 8 ? 65536u : 65530u;
				int num = phase, count = 9;
				if (fail >= 0 && fail < 8)
					*cells[fail] = static_cast<unsigned short>(fail == 0 ? 0 : fail == 1 ? 1 : 5 * fail + 1);
				const bool advanced = packet.advance(at, num, count, cost);
				if (advanced != (fail < 0)) return false;
				if (advanced) {
					if (at != cursor || cost != *cursor || count != expectedMinor || num != expectedPhase)
						return false;
				} else if (at != origin || cost != (fail == 8 ? 65536u : 65530u) ||
					count != 9 || num != phase) return false;
				if (fail >= 0 && fail < 8)
					*cells[fail] = static_cast<unsigned short>(fail == 0 ? 65535 : 5 * fail);
			}
		}
	}
	return true;
}
#endif

static bool testLongGroundRays(bool octets = false, bool allMarked = false, bool wave = false)
{
	PathfindLineAdmissionCache a, b;
	const int w = RayGrid::MaxX, h = RayGrid::MaxY;
	a.activate(w, h);
	b.activate(w, h);
	b.setBlockRays(true);
	if (!a.isActive() || !b.isActive()) return false;
	PathfindLineAdmissionCache::SpanCounts counts = {};
	if (octets) {
		RayGrid ground;
		ground.init(b, 0, 0, w, h);
		RayGrid::Zones zones = { allMarked };
		b.requestOctets(wave);
		b.observeSpans(&counts);
		b.prepareGround(ground.rows, zones, 0, 1, true, true);
		if (!b.ground() || b.allMarked() != allMarked || b.wave() != (wave && allMarked)) return false;
	}

	for (int mode = 0; mode < 6; ++mode)
	for (int dx = octets && !allMarked ? w - 1 : 0; dx < w; ++dx)
	for (int dy = 0; dy < h; ++dy)
	for (int signs = 0; signs < 4; ++signs) {
		RayGrid ref, fast;
		const int x = signs & 1 ? w : 1, ex = x + (signs & 1 ? -dx : dx);
		const int y = signs & 2 ? h : 1, ey = y + (signs & 2 ? -dy : dy);
		const int stop = mode == 1 ? 1 + (dx + dy) % 17 : 0;
		ref.init(a, mode, stop, w, h);
		fast.init(b, mode, stop, w, h);
		if (mode >= 4) {
			const int sx = ex >= x ? 1 : -1, sy = ey >= y ? 1 : -1;
			// Each Manhattan shell intersects a monotone ray exactly once.
			const int miss = 1 + (dx * 17 + dy * 11) % (dx + dy + 1);
			for (int i = 0; i <= dx; ++i) {
				const int j = miss - i;
				if (j >= 0 && j <= dy)
					a.get(x + i*sx, y + j*sy) = b.get(x + i*sx, y + j*sy) = 0;
			}
			if (mode == 5) {
				ref.invalidate = &a;
				fast.invalidate = &b;
			}
		}
		RayVisit plain(a, rayCallback, ref.rows[x][y].cost, 5);
		RayVisit quick(b, rayCallback, fast.rows[x][y].cost, 5);
		const int old = referenceRay(ref, plain, x, y, ex, ey);
		const int now = quick.walkGround(&fast, fast.rows, 0, x, y, ex, ey, &fast);
		if (old < 0 || now != old || ref.calls != fast.calls) return false;
		for (int i = 0; i < ref.calls; ++i)
			if (ref.trace[i] != fast.trace[i]) return false;
		for (int i = 0; i <= w; ++i)
			for (int j = 0; j <= h; ++j)
				if (a.get(i, j) != b.get(i, j) || ref.rows[i][j].cost != fast.rows[i][j].cost)
					return false;
	}
	if ((counts.waves != 0) != (wave && allMarked)) return false;
	if (octets && allMarked) return counts.octets && counts.rejectedOctets;
	return !counts.octets && !counts.rejectedOctets;
}

// Every possible candidate in the 32-step proof strip must invalidate it,
// even if the next ray through the same start has a different phase.
static bool testSpanCertificates()
{
	enum { Side = 130 };
	unsigned short costs[Side * Side];
	for (int i = 0; i < Side * Side; ++i) costs[i] = 65535;
	for (int sign = 0; sign < 4; ++sign) {
		const int sx = sign & 1 ? -1 : 1, sy = sign & 2 ? -1 : 1;
		const int ex = sx < 0 ? Side-1 : 0, ey = sy < 0 ? Side-1 : 0;
		for (int d = 64; d <= 128; d += 32)
		for (int dx = 2; dx <= d - 2; ++dx) {
			PathfindRaySpans spans;
			spans.request();
			for (int i = 1; i <= 512; ++i) {
				spans.observed(63);
				spans.observed(256);
				if (spans.begin(ex, ey, Side, Side, 5) != (i == 512)) return false;
			}
			if (spans.begin(ex+sx, ey, Side, Side, 5) || spans.begin(ex, ey, Side, Side, 6))
				return false;
			unsigned short *origin = costs + (ex + sx*dx) * Side + ey + sy*(d-dx);
			if (spans.accepts(costs, origin, 65534)) return false;
			for (int step = 1; step <= 32; ++step)
			for (int ceil = 0; ceil < 2; ++ceil) {
				const int px = (dx * (d - step) + (ceil ? d-1 : 0)) / d;
				const int x = ex + sx*px, y = ey + sy*(d-step-px);
				if (!spans.accepts(costs, origin, 65535)) return false;
				spans.invalidate(x, y);
				costs[x * Side + y] = static_cast<unsigned short>(ceil);
				if (spans.accepts(costs, origin, 65535)) return false;
				costs[x * Side + y] = 65535;
				for (int i = 0; i < 15; ++i)
					if (spans.accepts(costs, origin, 65535)) return false;
			}
		}
	}
	return true;
}

// Isolate every possible cross-lane edge. Two adjacent shells each have
// floor/ceiling candidates. A +6 transition is forbidden only when the two
// cells are one axis step apart. All other edges are within the +5 bound.
static bool testMixedSpanEdges()
{
	enum { Side = 130 };
	unsigned short costs[Side * Side];
	for (int i = 0; i < Side * Side; ++i) costs[i] = 400;
	PathfindRaySpans spans;
	spans.request();
	spans.observed(131072);
	if (!spans.begin(0, 0, Side, Side, 5)) return false;
	int admitted = 0, rejected = 0;
	for (int d = 64; d <= 128; d += 32)
	for (int dx = 2; dx <= d-2; ++dx)
	for (int k = 1; k <= 32; ++k)
	for (int lanes = 0; lanes < 4; ++lanes) {
		const int px = (dx*(d-k+1) + (lanes & 1 ? d-1 : 0)) / d;
		const int py = d-k+1-px;
		const int tx = (dx*(d-k) + (lanes & 2 ? d-1 : 0)) / d;
		const int ty = d-k-tx;
		const bool adjacent = (px == tx && py == ty+1) || (py == ty && px == tx+1);
		unsigned short *origin = costs + dx*Side + d-dx;
		costs[px*Side+py] = 395;
		spans.invalidate(dx,d-dx);
		if (!spans.accepts(costs, origin, *origin)) return false; // +5
		costs[tx*Side+ty] = 401;
		spans.invalidate(tx,ty);
		if (spans.accepts(costs, origin, *origin) == adjacent) return false;
		if (adjacent) ++rejected; else ++admitted;
		costs[px*Side+py] = costs[tx*Side+ty] = 400;
	}
	return admitted != 0 && rejected != 0;
}

struct WideGrid : RayGrid
{
	Cell wide[SpanExtent+1][SpanExtent+1];
	void prepare(PathfindLineAdmissionCache &cache, int ex, int ey)
	{
		width = height = SpanExtent;
		invalidate = NULL;
		for (int x = 0; x <= width; ++x) {
			rows[x] = wide[x];
			for (int y = 0; y <= height; ++y) {
				Cell &cell = wide[x][y];
				cell.id = x*(height+1)+y;
				cell.cost = cache.get(x,y) = static_cast<unsigned short>(1500 - 5*(abs(x-ex)+abs(y-ey)));
			}
		}
	}
};

static bool testSpanTraversal()
{
	const int side = RayGrid::SpanExtent;
	for (int sign = 0; sign < 4; ++sign) {
		const int ex = sign & 1 ? side : 1, ey = sign & 2 ? side : 1;
		const int sx = ex == side ? -1 : 1, sy = ey == side ? -1 : 1;
		PathfindLineAdmissionCache a, b;
		a.activate(side, side);
		b.activate(side, side);
		if (!a.isActive() || !b.isActive()) return false;
		b.setBlockRays(true);
		b.requestSpans();
		WideGrid ref, fast;
		ref.prepare(a,ex,ey);
		fast.prepare(b,ex,ey);
		for (int trial = 0; trial < 5600; ++trial) {
			// Warm up, then vary slope and phase about the same goal.
			const int dx = trial < 800 ? 124 : 48 + (trial*37) % 80;
			const int dy = trial < 800 ? 120 : 44 + (trial*23) % 84;
			const int x = ex + sx*dx, y = ey + sy*dy;
			ref.calls = fast.calls = 0;
			ref.stopAt = fast.stopAt = trial < 1200 ? 0 : trial % 6;
			spanTaken = spanRefused = 0;
			if (trial == 750) {
				// A previously certified edge now exceeds the limit by one.
				// The first span must be rejected and the exact +5 restored.
				const int i = ex + sx*100, j = ey + sy*96;
				ref.rows[i][j].cost = fast.rows[i][j].cost = a.get(i,j) = b.get(i,j) = 521;
			}
			if (trial >= 1200) {
				const int shell = 1 + trial % (dx+dy-1);
				// Invalidate the whole shell, including a point on this ray.
				for (int i = 0; i <= dx; ++i) {
					int j = shell-i;
					if (j < 0 || j > dy) continue;
					a.invalidateCost(ex + sx*i, ey + sy*j);
					b.invalidateCost(ex + sx*i, ey + sy*j);
					if (trial % 4 == 0) {
						const int u = ex + sx*i, v = ey + sy*j;
						const unsigned short changed = static_cast<unsigned short>(
							trial % 8 ? 2 + ((trial + i) % 250) : 65534 + (i & 1));
						ref.rows[u][v].cost = fast.rows[u][v].cost = changed;
						a.get(u,v) = b.get(u,v) = changed;
					}
				}
			}
			if (trial == 3755) {
				ref.invalidate = &a;
				fast.invalidate = &b;
			}
			RayVisit plain(a, rayCallback, ref.rows[x][y].cost, 5);
			RayVisit quick(b, rayCallback, fast.rows[x][y].cost, 5);
			const int old = referenceRay(ref, plain, x, y, ex, ey);
			const int now = quick.walkGround(&fast, fast.rows, 0, x, y, ex, ey, &fast);
			if (old < 0 || now != old || ref.calls != fast.calls) return false;
			for (int i = 0; i < ref.calls; ++i)
				if (ref.trace[i] != fast.trace[i]) return false;
			if (trial < 538 && (spanTaken || spanRefused)) return false;
			if ((trial == 538 || trial == 539) && (spanTaken != 6 || spanRefused)) return false;
			if (trial == 750 && (spanRefused != 1 || spanTaken != 5 || fast.calls != 2 ||
				fast.rows[ex + sx*100][ey + sy*96].cost != 520)) return false;
			ref.invalidate = fast.invalidate = NULL;
		}
		for (int x = 0; x <= side; ++x)
		for (int y = 0; y <= side; ++y)
			if (a.get(x,y) != b.get(x,y) || ref.rows[x][y].cost != fast.rows[x][y].cost)
				return false;
	}
	return true;
}

#if defined(_MSC_VER) && defined(_M_X64)
static unsigned waveChoice(unsigned &state)
{
	state = state * 1664525u + 1013904223u;
	return state >> 8;
}

static bool testWaveColumnInvalidation()
{
	const int side = RayGrid::SpanExtent;
	for (int sy = -1; sy <= 1; sy += 2)
	for (int sx = -1; sx <= 1; sx += 2) {
		const int x = 64, y = 64, ex = x + 16*sx, ey = y + 48*sy;
		PathfindLineAdmissionCache a, b;
		a.activate(side, side);
		b.activate(side, side);
		if (!a.isActive() || !b.isActive()) return false;
		b.setBlockRays(true);
		b.requestOctets(true);
		PathfindLineAdmissionCache::SpanCounts counts = {};
		b.observeSpans(&counts);
		WideGrid ref, fast;
		ref.prepare(a, ex, ey);
		fast.prepare(b, ex, ey);
		RayGrid::Zones zones = { true };
		b.prepareGround(fast.rows, zones, 0, 1, true, true);

		// First packet is Y X Y Y Y X Y Y. Only step 3 is cold.
		// Its callback invalidates the five later costs already loaded
		// from the interior columns. Stop on step 8 so a second packet
		// cannot satisfy the coverage check or mask a missed callback.
		a.invalidateCost(x + sx, y + 2*sy);
		b.invalidateCost(x + sx, y + 2*sy);
		ref.invalidate = &a;
		fast.invalidate = &b;
		ref.calls = fast.calls = 0;
		ref.stopAt = fast.stopAt = 7; // Start, then steps 3 through 8.
		RayVisit plain(a, rayCallback, ref.rows[x][y].cost, 5);
		RayVisit quick(b, rayCallback, fast.rows[x][y].cost, 5);
		const int old = referenceRay(ref, plain, x, y, ex, ey);
		const int now = quick.walkGround(&fast, fast.rows, 0, x, y, ex, ey, &fast);
		if (old != 23 || now != old || ref.calls != 7 || fast.calls != ref.calls) return false;
		if (counts.columnPackets != 1 || counts.rejectedOctets != 1 || counts.prefixSteps != 2) return false;
		for (int i = 0; i < ref.calls; ++i)
			if (ref.trace[i] != fast.trace[i]) return false;
		for (int i = 0; i <= side; ++i)
		for (int j = 0; j <= side; ++j)
			if (a.get(i,j) != b.get(i,j) || ref.rows[i][j].cost != fast.rows[i][j].cost)
				return false;
	}
	return true;
}

static bool testArcMaskLimits()
{
	// Saturated destination costs remain valid for the +5 relaxation.
	// Start at the last bit and exercise both ends of every mask word.
	enum { Width = 514, Height = 257 };
	static unsigned short field[Width * Height];
	for (int i = 0; i < Width * Height; ++i) field[i] = 65535;
	PathfindRayArcs arcs;
	arcs.request();
	const int shells[] = { 32, 33, 63, 64, 65, 127, 128, 129, 191, 192, 193,
		255, 256, 257, 319, 320, 321, 383, 384, 385, 447, 448, 449, 511, 512 };
	for (int m = 0; m <= 256; ++m) {
		int bin = 0;
		PathfindRayArcs::Row *row = arcs.begin(512-m, m, 0, 0, Width, Height, 512-m, m, bin);
		if (m < 9 || m > 247) {
			if (row) return false;
			continue;
		}
		if (!row || bin != m) return false;
		unsigned learned = 0;
		if (PathfindRayArcs::prefix(*row, bin, 512, field, -Height, -1, learned) != 480 ||
			learned != 480) return false;
		int shared;
		learned = 0;
		if (PathfindRayArcs::endpoint(*row, bin, 512, field, -Height, -1, learned, shared) != 32 ||
			shared || learned || row->low() != 32 || row->high() != 512) return false;
		for (int d : shells)
		for (int upper = 0; upper <= 1; ++upper) {
			// Independent endpoint rounding by signed ceiling. With a
			// positive numerator this is (n+1023)/1024.
			const int numerator = (2*d - 1)*(bin + upper) - 512;
			const int y = (numerator + 1023) / 1024;
			const int x = d - y;
			if (y <= 0 || y >= x || y >= Height || x >= Width) return false;
			arcs.invalidate(x, y);
			const int retained = d > 33 ? d - 33 : 0;
			if (row->low() != (retained ? 32 : 0) || row->high() != (retained ? d - 1 : 0)) return false;
			field[x * Height + y] = static_cast<unsigned short>(upper);
			learned = 0;
			const int before = d == 512 ? 0 : 511-d;
			if (PathfindRayArcs::prefix(*row, bin, 512, field, -Height, -1, learned) != before ||
				learned) return false;
			field[x * Height + y] = 65535;
			if (PathfindRayArcs::prefix(*row, bin, 512, field, -Height, -1, learned) != 480 ||
				learned != (d == 32 || d == 512 ? 1u : 2u)) return false;
			learned = 0;
			if (PathfindRayArcs::endpoint(*row, bin, 512, field, -Height, -1, learned, shared) != 32 ||
				shared != retained || learned || row->low() != 32 || row->high() != 512) return false;
		}
	}
	// A long ray must use its original phase through eight ordinary
	// packets above the limit, then enter the last bit on packet nine.
	// The final four packets consume the untouched 32-step center.
	PathfindRayArcs outer;
	outer.request();
	int bin = 0;
	PathfindRayArcs::Row *row = outer.begin(543, 41, 0, 0, 600, 64, 543, 41, bin);
	if (!row) return false;
	PathfindRayOctet packet;
	packet.prepare(543, 41, -64, -1);
	for (int warm = 0; warm < 2; ++warm) {
		PathfindLineAdmissionCache::SpanCounts counts = {};
		unsigned short *entry = field + 543*64 + 41;
		unsigned cost = 65535;
		int first = 1, num = 543/2 + 41, minorCount = 0;
		if (packet.advanceArcs(*row, bin, field, 41, -64, -1, first, entry, num,
			minorCount, cost, &counts) != 13 || first != 585 || entry != field ||
			cost != 65535 || num != 543/2 + 41 || minorCount != 41 ||
			counts.arcLearned != (warm ? 0u : 480u) || counts.arcReused != (warm ? 480u : 0u))
			return false;
	}
	// A single major step of a 513-step ray reaches the top bit.
	// Check the cursor and the phase needed by the following live edge.
	row = outer.begin(472, 41, 0, 0, 600, 64, 472, 41, bin);
	if (!row) return false;
	PathfindLineAdmissionCache::SpanCounts counts = {};
	unsigned short *entry = field + 471*64 + 41;
	unsigned cost = 65535;
	int first = 2, num = 472/2 + 2*41, minorCount = 0;
	PathfindRayOctet::advancePrefix(*row, bin, field, 513, 41, -64, -1, first, entry, num,
		minorCount, cost, &counts);
	if (first != 482 || entry != field + 29*64 + 3 || minorCount != 38 || num != 504 ||
		cost != 65535 || counts.arcLearned != 480 || counts.arcReused) return false;
	return true;
}

static bool testArcIntervalJoins()
{
	enum { Width = 128, Height = 48 };
	unsigned short field[Width * Height];
	for (int i = 0; i < Width * Height; ++i) field[i] = 500;
	PathfindRayArcs arcs;
	arcs.request();
	int bin = 0;
	PathfindRayArcs::Row *row = arcs.begin(108, 36, 0, 0, Width, Height, 108, 36, bin);
	if (!row || bin != 128) return false;
	const auto jump = [&](int distance, int expected, unsigned fresh, int reused) {
		unsigned learned = 0;
		int shared;
		return PathfindRayArcs::endpoint(*row, bin, distance, field, -Height, -1, learned, shared) == expected &&
			learned == fresh && shared == reused;
	};
	// Both endpoints lie in the word containing the interval itself.
	// Stop at a cold destination. Repairing it does not extend the proof
	// until a walk actually checks the edge from 45 to 44.
	field[33*Height + 11] = 0;
	if (!jump(57, 45, 12, 0) || !jump(59, 45, 2, 12) || !jump(54, 45, 0, 9)) return false;
	field[33*Height + 11] = 500;
	if (!jump(59, 45, 0, 14) || !jump(45, 32, 13, 0) || !jump(126, 32, 67, 27)) return false;

	// A lower cost at shell 64 permits its incoming edge from 65 but
	// breaks its outgoing edge to 63. Neither old bit may be trusted.
	arcs.invalidate(48, 16);
	field[48*Height + 16] = 494;
	if (row->high() != 63 || !jump(126, 64, 1, 0) || !jump(106, 64, 0, 42)) return false;
	arcs.invalidate(48, 16);
	field[48*Height + 16] = 500;
	if (row->high() || !jump(126, 32, 2, 0)) return false;
	// Withdraw only the high projection on shell 66. The intact low
	// projection cannot justify crossing the missing high one.
	arcs.invalidate(49, 17);
	field[49*Height + 17] = 1;
	return row->high() == 65 && jump(126, 67, 0, 0) && jump(65, 32, 0, 0);
}

// Compare a jump to a scalar walk on the actual final 512 shells.
// For long rays, seed the phase after complete eight-step packets
// using the original division. No large map is needed before that.
static bool testArcPhase()
{
	enum { Width = 514, Height = 257 };
	static unsigned short field[Width * Height];
	for (int x = 0; x < Width; ++x)
	for (int y = 0; y < Height; ++y)
		field[x*Height+y] = static_cast<unsigned short>(65000 - 5*(x+y));
	PathfindRayArcs::Row rows[256] = {};
	for (int bin = 9; bin <= 247; ++bin) {
		unsigned learned = 0;
		if (PathfindRayArcs::prefix(rows[bin], bin, 512, field, -Height, -1, learned) != 480) return false;
	}
	const auto check = [&](int period) {
		const int steps = period <= 513 ? 1 : ((period - 512 + 7) / 8) * 8;
		const int distance = period - steps;
		for (int minor = 1; minor <= period/2; ++minor) {
			const int bin = 512 * minor / period;
			if (bin < 9 || bin > 247) continue;
			const int major = period - minor;
			const int total = major/2 + minor + steps*minor;
			int first = steps + 1, used = total / period, phase = total % period;
			unsigned short *entry = field + (distance - (minor - used))*Height + (minor - used);
			unsigned cost = *entry;
			// Pick a subrange of the positive bits. Exercise both projections,
			// nonzero entry phases, half ties, and word boundaries.
			const int end = 32 + (97*minor + 53*period) % (distance - 32);
			rows[bin].remember(end, distance);
			int expected = phase, count = used;
			unsigned short *target = entry;
			for (int d = distance; d > end; --d) {
				const bool takeMinor = expected >= major;
				expected += takeMinor ? -major : minor;
				count += takeMinor;
				target -= takeMinor ? 1 : Height;
			}
			PathfindRayOctet::advancePrefix(rows[bin], bin, field, period, minor, -Height, -1,
				first, entry, phase, used, cost, NULL);
			if (first != period + 1 - end || entry != target || phase != expected ||
				used != count || cost != *target) return false;
		}
		return true;
	};
	for (int period = 41; period <= 513; ++period)
		if (!check(period)) return false;
	return check(514) && check(584) && check(8191) && check(8192) && check(32767);
}

// Two different slopes, 36/144 and 36/143, use bin 128. At distance
// 134 their minor offsets differ, so a reusable proof must cover both.
// Exercise each axis choice and sign, including a word boundary (128)
// and a callback invalidating all following edges in the same walk.
static bool testArcSharing()
{
	const int side = RayGrid::SpanExtent;
	for (int octant = 0; octant < 8; ++octant) {
		const bool alongY = (octant & 4) != 0;
		const int sx = (octant & 1) ? -1 : 1, sy = (octant & 2) ? -1 : 1;
		const int ex = sx < 0 ? 1 : side - 1, ey = sy < 0 ? 1 : side - 1;
		PathfindLineAdmissionCache a, b;
		a.activate(side, side);
		b.activate(side, side);
		if (!a.isActive() || !b.isActive()) return false;
		b.setBlockRays(true);
		b.requestOctets(false, true);
		PathfindLineAdmissionCache::SpanCounts counts = {};
		b.observeSpans(&counts);
		WideGrid ref, fast;
		ref.prepare(a, ex, ey);
		fast.prepare(b, ex, ey);
		RayGrid::Zones zones = { true };
		b.prepareGround(fast.rows, zones, 0, 1, true, true);
		const auto run = [&](int major, int callbacks, int minor = 36) {
			const int x = ex - sx * (alongY ? minor : major);
			const int y = ey - sy * (alongY ? major : minor);
			ref.calls = fast.calls = ref.stopAt = fast.stopAt = 0;
			RayVisit plain(a, rayCallback, ref.rows[x][y].cost, 5);
			RayVisit quick(b, rayCallback, fast.rows[x][y].cost, 5);
			const int old = referenceRay(ref, plain, x, y, ex, ey);
			const int now = quick.walkGround(&fast, fast.rows, 0, x, y, ex, ey, &fast);
			if (old || now || ref.calls != callbacks || fast.calls != ref.calls) return false;
			for (int i = 0; i < ref.calls; ++i)
				if (ref.trace[i] != fast.trace[i]) return false;
			return true;
		};
		// Only the first edge precedes the jump. The center still
		// retains all 32 shells outside the proof.
		if (!run(108, 1) || counts.arcLearned != 111 || counts.arcReused) return false;
		// The callback can inspect a listed cost without invalidating any
		// shell. The next visit must reuse the entire learned interval.
		b.enableRaySteps();
		if (!b.raySteps()) return false;
		for (int x = 0; x <= side; ++x)
		for (int y = 0; y <= side; ++y) {
			unsigned short seen;
			if (b.beginRayAdmission(x, y, seen) || seen != fast.rows[x][y].cost) return false;
		}
		if (!run(107, 1) || counts.arcLearned != 111 || counts.arcReused != 110 ||
			counts.arcIntervals != 1 || counts.arcIntervalSteps != 110 || counts.arcExtensions) return false;
		if (!run(111, 1, 37) || counts.arcLearned != 115 || counts.arcReused != 221 ||
			counts.arcIntervals != 2 || counts.arcIntervalSteps != 221 || counts.arcExtensions != 1) return false;

		// Withdraw only the high projection. Walking the lower ray first
		// must not accidentally recertify the high cell.
		const int u = ex - sx * (alongY ? 34 : 100);
		const int v = ey - sy * (alongY ? 100 : 34);
		a.get(u,v) = b.get(u,v) = 1;
		if (!run(108, 1) || !run(107, 2) || !run(108, 1)) return false;

		// A lower cost at shell 128 breaks its outgoing edge to shell
		// 127. Both incident edges must have been withdrawn.
		const int i = ex - sx * (alongY ? 32 : 96);
		const int j = ey - sy * (alongY ? 96 : 32);
		const unsigned short lowered = static_cast<unsigned short>(ref.rows[i][j].cost - 1);
		ref.rows[i][j].cost = fast.rows[i][j].cost = a.get(i,j) = b.get(i,j) = lowered;
		if (!run(108, 129)) return false; // Start, then shells 127..0.
		a.invalidateCost(i,j);
		b.invalidateCost(i,j);
		ref.invalidate = &a;
		fast.invalidate = &b;
		if (!run(108, 130)) return false; // Start, then shells 128..0.
		for (int x = 0; x <= side; ++x)
		for (int y = 0; y <= side; ++y)
			if (a.get(x,y) != b.get(x,y) || ref.rows[x][y].cost != fast.rows[x][y].cost)
				return false;
	}
	return true;
}

// Check the two live edges surrounding a previously proven prefix.
// Both major-first and minor-first rays hit the exact midpoint at d=72.
static bool testArcLiveEdges()
{
	const int side = RayGrid::SpanExtent;
	for (int octant = 0; octant < 8; ++octant)
	for (int steep = 0; steep < 2; ++steep) {
		const bool alongY = (octant & 4) != 0;
		const int sx = (octant & 1) ? -1 : 1, sy = (octant & 2) ? -1 : 1;
		// Leave room for the extra minor step in either direction.
		const int ex = sx < 0 ? 2 : side - 1, ey = sy < 0 ? 2 : side - 1;
		const int major = steep ? 84 : 108, minor = 144 - major;
		const int x = ex - sx * (alongY ? minor : major);
		const int y = ey - sy * (alongY ? major : minor);
		const bool firstX = alongY == bool(steep);
		const int u = x + (firstX ? sx : 0), v = y + (firstX ? 0 : sy);
		PathfindLineAdmissionCache a, b;
		a.activate(side, side);
		b.activate(side, side);
		if (!a.isActive() || !b.isActive()) return false;
		b.setBlockRays(true);
		b.requestOctets(false, true);
		WideGrid ref, fast;
		ref.prepare(a, ex, ey);
		fast.prepare(b, ex, ey);
		RayGrid::Zones zones = { true };
		b.prepareGround(fast.rows, zones, 0, 1, true, true);
		enum { Warm, StopFirst, StopMiddle, RetryMiddle, Wrapped, Withdraw };
		for (int trial = Warm; trial <= Withdraw; ++trial) {
			PathfindLineAdmissionCache::SpanCounts counts = {};
			b.observeSpans(&counts);
			if (trial != Warm && trial != RetryMiddle) a.get(u,v) = b.get(u,v) = 0;
			if (trial == StopMiddle)
				a.get((x+ex)/2, (y+ey)/2) = b.get((x+ex)/2, (y+ey)/2) = 1;
			if (trial == Wrapped) {
				// An admission-only entry cannot anchor an arc, even if
				// the callback just succeeded with a wrapped zero cost.
				ref.rows[u][v].cost = fast.rows[u][v].cost = 0;
			}
			if (trial == Withdraw) {
				ref.rows[u][v].cost = fast.rows[u][v].cost = static_cast<unsigned short>(ref.rows[x][y].cost + 5);
				ref.invalidate = &a;
				fast.invalidate = &b;
			}
			ref.calls = fast.calls = 0;
			ref.stopAt = fast.stopAt = trial == StopFirst ? 2 : (trial == StopMiddle || trial == Wrapped) ? 3 : 0;
			RayVisit plain(a, rayCallback, ref.rows[x][y].cost, 5);
			RayVisit quick(b, rayCallback, fast.rows[x][y].cost, 5);
			const int old = referenceRay(ref, plain, x, y, ex, ey);
			const int now = quick.walkGround(&fast, fast.rows, 0, x, y, ex, ey, &fast);
			b.observeSpans(NULL);
			if (old != (ref.stopAt ? 23 : 0) || old != now || ref.calls != fast.calls || counts.arcRays != 1)
				return false;
			for (int i = 0; i < ref.calls; ++i)
				if (ref.trace[i] != fast.trace[i]) return false;
			if (trial == Warm && counts.arcLearned != 111) return false;
			if (ref.stopAt && (counts.octets || counts.rejectedOctets)) return false;
			// Shell 143 was withdrawn and republished on the first step.
			// Reuse 142..74, then stop on the edge from 73 to 72.
			if (trial == StopMiddle && (counts.arcLearned != 1 || counts.arcReused != 69)) return false;
			// The same edge now succeeds. Only the positive interval up
			// to shell 73 is reusable, and shell 72 must be called again.
			if (trial == RetryMiddle && (fast.calls != 2 || counts.arcIntervalSteps != 70)) return false;
			if ((trial == StopFirst || trial == Wrapped || trial == Withdraw) &&
				(counts.arcLearned || counts.arcReused)) return false;
			if (trial == Withdraw && fast.calls != 145 + steep) return false;
		}
		for (int i = 0; i <= side; ++i)
		for (int j = 0; j <= side; ++j)
			if (a.get(i,j) != b.get(i,j) || ref.rows[i][j].cost != fast.rows[i][j].cost) return false;
	}
	return true;
}

// A certificate includes its starting and landing cells. Withdraw both
// projections independently at the outer limit, at interior steps, and
// in the center where cells can belong to more than one octant.
static bool testChordBounds()
{
	enum { Width = 516, Height = 260 };
	static unsigned short field[Width * Height];
	memset(field, 255, sizeof(field));
	unsigned short *goal = field + Height + 1;
	PathfindRayChords chords;
	chords.request();
	int bin = -1;
	if (chords.begin(0, 32, 1, 1, Width, Height, 32, 1, bin) ||
		chords.begin(514, 2, 1, 1, Width, Height, 514, 1, bin)) return false;
	for (int b = 0; b < 256; ++b) {
		PathfindRayChords::Row *row = chords.begin(513-b, 2+b, 1, 1, Width, Height, 513, b+1, bin);
		if (!row || bin != b) return false;
		int reused;
		if (PathfindRayChords::endpoint(*row, bin, 512, goal, -Height, -1, reused) != 1 || reused ||
			PathfindRayChords::endpoint(*row, bin, 512, goal, -Height, -1, reused) != 1 || reused != 511)
			return false;
		const int shells[] = { 1, 2, 3, 15, 31, 32, 33, 127, 254, 511, 512 };
		for (unsigned i = 0; i < sizeof(shells)/sizeof(*shells); ++i)
		for (int lane = 0; lane < 2; ++lane) {
			const int d = shells[i];
			const int k = ((2*d-1)*(b+lane) + 511) / 1024;
			const int x = 1+d-k, y = 1+k;
			chords.invalidate(x, y);
			field[x*Height+y] = 1;
			const int stop = d == 512 ? d : d + 1;
			if (PathfindRayChords::endpoint(*row, bin, 512, goal, -Height, -1, reused) != stop)
				return false;
			field[x*Height+y] = 65535;
			// Remove the landing cell of whichever run was retained.
			if (row->lo) {
				const int crossing = ((2*row->lo - 1)*b + 511) / 1024;
				chords.invalidate(1 + row->lo - crossing, 1 + crossing);
			}
			if (row->lo || row->hi) return false;
			if (PathfindRayChords::endpoint(*row, bin, 512, goal, -Height, -1, reused) != 1) return false;
		}
	}
	return true;
}

// A mutation on either shared boundary must affect rays arriving
// from BOTH sides of the boundary. Stop the callback on the withdrawn
// cell, then retry and require the exact same ordered scalar trace.
static bool testChordCorners()
{
	const int side = RayGrid::SpanExtent, center = side / 2;
	PathfindLineAdmissionCache a, b;
	a.activate(side, side);
	b.activate(side, side);
	if (!a.isActive() || !b.isActive()) return false;
	b.setBlockRays(true);
	b.requestOctets();
	b.requestChords();
	WideGrid ref, fast;
	ref.prepare(a, center, center);
	fast.prepare(b, center, center);
	RayGrid::Zones zones = { true };
	b.prepareGround(fast.rows, zones, 0, 1, true, true);
	PathfindLineAdmissionCache::SpanCounts counts = {};
	b.observeSpans(&counts);
	for (int sector = 0; sector < 8; ++sector)
	for (int shape = 0; shape < 4; ++shape) {
		const int sx = (sector & 1) ? -1 : 1, sy = (sector & 2) ? -1 : 1;
		const bool alongY = (sector & 4) != 0;
		const int minor = shape < 2 ? shape : 57 + shape; // 0, 1, 59, 60
		const int x = center + sx * (alongY ? minor : 60);
		const int y = center + sy * (alongY ? 60 : minor);
		// At d=1 the last cell is on-axis. At d=2 it is diagonal
		// for both steep rays (including the exact X-major tie).
		const int u = center + (shape >= 2 || !alongY ? sx : 0);
		const int v = center + (shape >= 2 || alongY ? sy : 0);
		for (int trial = 0; trial < 4; ++trial) {
			if (trial == 2) a.get(u,v) = b.get(u,v) = 0;
			ref.calls = fast.calls = 0;
			ref.stopAt = fast.stopAt = trial == 2 ? 2 : 0;
			const unsigned before = counts.chordReused;
			RayVisit plain(a, rayCallback, ref.rows[x][y].cost, 5);
			RayVisit quick(b, rayCallback, fast.rows[x][y].cost, 5);
			const int old = referenceRay(ref, plain, x, y, center, center);
			const int now = quick.walkGround(&fast, fast.rows, 0, x, y, center, center, &fast);
			if (old != (trial == 2 ? 23 : 0) || now != old || ref.calls != fast.calls ||
				fast.calls != (trial < 2 ? 1 : 2)) return false;
			for (int i = 0; i < ref.calls; ++i)
				if (ref.trace[i] != fast.trace[i]) return false;
			if (trial == 1 && counts.chordReused == before) return false;
		}
	}
	return counts.chordRays == 8*4*4 && counts.chordLearned && !counts.arcRays;
}

static bool testPacketTraversal(bool arcs, bool chord = false)
{
	const int side = RayGrid::SpanExtent;
	unsigned state = 0x8fac913u;
	for (int region = 0; region < 5; ++region) {
		const int gx = region == 4 ? 64 : region & 1 ? side : 1;
		const int gy = region == 4 ? 64 : region & 2 ? side : 1;
		PathfindLineAdmissionCache a, b;
		a.activate(side, side);
		b.activate(side, side);
		if (!a.isActive() || !b.isActive()) return false;
		b.setBlockRays(true);
		b.requestOctets(!arcs && !chord, arcs);
		if (chord) b.requestChords();
		PathfindLineAdmissionCache::SpanCounts counts = {};
		b.observeSpans(&counts);
		WideGrid ref, fast;
		ref.prepare(a, gx, gy);
		fast.prepare(b, gx, gy);
		RayGrid::Zones zones = { true };
		b.prepareGround(fast.rows, zones, 0, 1, true, true);
		if (!b.allMarked()) return false;

		for (int trial = 0; trial < 2048; ++trial) {
			// The initial diagonal contains several full groups. Also walk axes,
			// zero-length rays and a second goal across the original axes.
			const bool other = trial && trial % 11 == 0;
			const int ex = other ? side + 1 - gx : gx;
			const int ey = other ? side + 1 - gy : gy;
			int x = 1 + waveChoice(state) % side, y = 1 + waveChoice(state) % side;
			if (!trial || trial == 2047) {
				x = gx == side ? 1 : side;
				y = gy == side ? 1 : side;
			} else {
				if (trial % 9 == 0) x = ex;
				if (trial % 7 == 0) y = ey;
			}
			ref.calls = fast.calls = 0;
			ref.stopAt = fast.stopAt = trial && trial % 3 == 0 ? 1 + waveChoice(state) % 6 : 0;
			const int dx = abs(ex - x), dy = abs(ey - y), d = dx + dy;
			if (trial && d) {
				// Mutate the projected strip, including both sides of signed
				// direction changes and ties. A cold cost must not certify.
				const unsigned short prices[] = { 0, 1, 2, 7, 251, 33000, 65530, 65534, 65535 };
				const int at = trial == 2047 ? 1 : 1 + waveChoice(state) % d;
				const int u = dx * at / d;
				const int i = x + (x < ex ? u : -u);
				const int j = y + (y < ey ? at - u : u - at);
				const unsigned short value = prices[waveChoice(state) % 9];
				ref.rows[i][j].cost = fast.rows[i][j].cost = a.get(i,j) = b.get(i,j) = value;
				if (trial & 1) {
					a.invalidateCost(i,j);
					b.invalidateCost(i,j);
				}
			}
			if (trial == 2047) {
				// Force a live callback in the first packet. It
				// withdraws every listed cost during this very walk.
				ref.invalidate = &a;
				fast.invalidate = &b;
				a.invalidateCost(x, y + (y < ey ? 1 : -1));
				b.invalidateCost(x, y + (y < ey ? 1 : -1));
			}
			RayVisit plain(a, rayCallback, ref.rows[x][y].cost, 5);
			RayVisit quick(b, rayCallback, fast.rows[x][y].cost, 5);
			const unsigned before = counts.waves;
			const int old = referenceRay(ref, plain, x, y, ex, ey);
			const int now = quick.walkGround(&fast, fast.rows, 0, x, y, ex, ey, &fast);
			if (old < 0 || now != old || ref.calls != fast.calls) return false;
			for (int i = 0; i < ref.calls; ++i)
				if (ref.trace[i] != fast.trace[i]) return false;
			if (counts.waves - before != static_cast<unsigned>(!arcs && !chord && d >= 32 && ref.stopAt != 1)) return false;
			if (trial == 2047 && fast.calls < 3) return false;
		}
		if (!counts.rejectedOctets || !counts.octets || counts.hits || counts.misses) return false;
		if (chord) {
			if (!counts.chordRays || !counts.chordLearned || counts.arcRays || counts.waves) return false;
		} else if (arcs) {
			if (!counts.arcRays || counts.prefixSteps || counts.columnPackets) return false;
		} else {
			if (!counts.prefixSteps || (region == 4 && !counts.columnPackets) || counts.arcRays) return false;
		}
		for (int x = 0; x <= side; ++x)
		for (int y = 0; y <= side; ++y)
			if (a.get(x,y) != b.get(x,y) || ref.rows[x][y].cost != fast.rows[x][y].cost)
				return false;
	}
	return true;
}
#endif

static bool testGroundRays()
{
	PathfindLineAdmissionCache a, b;
	a.activate(5, 6);
	b.activate(5, 6);
	if (!a.isActive() || !b.isActive())
		return false;
	for (int blocks = 0; blocks <= 1; ++blocks)
	for (int start = 0; start < 30; ++start)
	for (int end = 0; end < 30; ++end)
	// Mode 3 is fully cached. Modes 4..45 omit one cache entry.
	for (int mode = 0; mode < 46; ++mode)
	for (int stop = 0; stop <= 11; ++stop) {
		RayGrid ref, fast;
		b.setBlockRays(blocks != 0);
		ref.init(a, mode, stop);
		fast.init(b, mode, stop);
		const int x = 1 + start / 6, y = 1 + start % 6;
		const int ex = 1 + end / 6, ey = 1 + end % 6;
		RayVisit plain(a, rayCallback, ref.rows[x][y].cost, 5);
		RayVisit quick(b, rayCallback, fast.rows[x][y].cost, 5);
		const int old = referenceRay(ref, plain, x, y, ex, ey);
		const int now = quick.walkGround(&fast, fast.rows, 0, x, y, ex, ey, &fast);
		if (old < 0 || now != old || ref.calls != fast.calls)
			return false;
		for (int i = 0; i < ref.calls; ++i)
			if (ref.trace[i] != fast.trace[i])
				return false;
		for (int j = 0; j < 6; ++j)
			for (int k = 0; k < 7; ++k)
				if (a.get(j, k) != b.get(j, k) || ref.rows[j][k].cost != fast.rows[j][k].cost)
					return false;
#if defined(TEST_PRODUCTION_LINE_WALK)
		// No skips on a cold ray. For a warm ray, callback counts differ by
		// design, so compare final costs without an artificial call-count abort.
		if (!mode || !stop) {
			RayGrid uncached;
			uncached.init(a, mode, stop);
			const ICoord2D first = { x, y }, last = { ex, ey };
			if (walkPathfindLine(&uncached, first, last, 0, rayCallback, &uncached) != now)
				return false;
			if (!mode) {
				if (uncached.calls != fast.calls)
					return false;
				for (int n = 0; n < fast.calls; ++n)
					if (uncached.trace[n] != fast.trace[n])
						return false;
			}
			for (int j = 0; j < 6; ++j)
				for (int k = 0; k < 7; ++k)
					if (uncached.rows[j][k].cost != fast.rows[j][k].cost)
						return false;
		}
#endif
	}
	return true;
}
#endif

#if defined(_WIN64)
struct GroundCell
{
	enum { NO_UNITS = 0, UNIT_GOAL = 1, UNIT_PRESENT_MOVING = 2, UNIT_GOAL_OTHER_MOVING = 5 };
	int layer, flags;
	int getLayer() const { return layer; }
	int getFlags() const { return flags; }
	enum { CELL_CLEAR = 0 };
	int getType() const { return CELL_CLEAR; }
	bool hasInfo() const { return false; }
	bool getPinched() const { return false; }
};

struct GroundZones
{
	enum { ZONE_BLOCK_SIZE = 10 };
	bool clipIsPassable(int x, int y) const { return x / 10 == 1 && y / 10 == 1; }
};

static bool testGroundSummary()
{
	typedef PathfindLineAdmissionCache Cache;
	enum { width = 15, height = 17 };
	GroundCell cells[width][height];
	GroundCell *rows[width];
	GroundZones zones;
	for (int x = 0; x < width; ++x) {
		rows[x] = cells[x];
		for (int y = 0; y < height; ++y) {
			cells[x][y].layer = (x == 8 && y == 7) ? 15 : 1;
			cells[x][y].flags = 0;
		}
	}
	Cache inactive;
	inactive.prepareGround(rows, zones, 1, 1, false);
	inactive.enableRaySteps();
	if (inactive.ground() || inactive.raySteps())
		return false;
	Cache uncertain;
	uncertain.activate(width - 1, height - 1);
	if (!uncertain.isActive()) return false;
	uncertain.get(4, 5) = 1; // An earlier admission overrides an unmarked zone.
	uncertain.prepareGround(rows, zones, 1, 1, true, true);
	uncertain.enableRaySteps();
	if (!uncertain.ground() || uncertain.exactZones() || uncertain.raySteps()) return false;
	Cache cold;
	cold.activate(width - 1, height - 1);
	cold.prepareGround(rows, zones, 1, 1, true, true);
	cold.enableRaySteps();
	if (!cold.raySteps()) return false;
	unsigned short seen;
	unsigned short *slot = cold.beginRayAdmission(11, 11, seen);
	if (!slot || seen) return false;
	*slot = 1; // Admission alone after a failed allocation.
	if (cold.beginRayAdmission(11, 11, seen) || seen != 1) return false;

	// One occupied cell at every possible source. Compare the inverse
	// scatter against an independent forward footprint at every center.
	for (int radius = 1; radius <= 2; ++radius)
	for (int centered = 0; centered <= 1; ++centered)
	for (int ox = 0; ox < width; ++ox)
	for (int oy = 0; oy < height; ++oy) {
		Cache cache;
		cache.activate(width - 1, height - 1);
		if (!cache.isActive() || cache.ground())
			return false;
		cache.prepareGround(rows, zones, 1, 3, centered != 0);
		if (cache.ground())
			return false;
		cache.get(4, 5) = 1;
		cache.get(6, 7) = 65535;
		const int flags = 1 + (ox + oy) % 5;
		cells[ox][oy].flags = flags;
		cache.prepareGround(rows, zones, 1, radius, centered != 0);
		// Use edge starts in all four quadrants. Find a center in the
		// penalty square by testing each forward footprint independently.
		const int sx = (ox & 1) ? width - 1 : 0, sy = (oy & 1) ? height - 1 : 0;
		Cache ordinary;
		ordinary.activate(width - 1, height - 1);
		ordinary.prepareGround(rows, zones, 1, radius, centered != 0, true, sx, sy);
		cells[ox][oy].flags = 0;
		if (!cache.ground() || !ordinary.ground() || ordinary.raySteps())
			return false;
		cache.enableRaySteps();
		ordinary.enableRaySteps();
		if (cache.raySteps() || !ordinary.raySteps()) return false;
		bool nearStart = false;
		for (int x = 0; x < width; ++x)
		for (int y = 0; y < height; ++y)
			if (std::abs(x - sx) < 10 && std::abs(y - sy) < 10 &&
				ox >= x - radius && ox < x + radius + centered &&
				oy >= y - radius && oy < y + radius + centered)
				nearStart = true;
		const bool moving = flags == GroundCell::UNIT_PRESENT_MOVING || flags == GroundCell::UNIT_GOAL_OTHER_MOVING;
		const bool relevant = flags != GroundCell::UNIT_GOAL && (!moving || nearStart);
		for (int x = 0; x < width; ++x)
		for (int y = 0; y < height; ++y) {
			const bool occupied = ox >= x - radius && oy >= y - radius &&
				ox < x + radius + centered && oy < y + radius + centered;
			const bool mayStep = cells[x][y].layer != 1 || zones.clipIsPassable(x,y) ||
				(x == 4 && y == 5) || (x == 6 && y == 7);
			const int expected = (occupied ? Cache::CheckFootprint : 0) |
				(mayStep ? Cache::MayTakeRayStep : 0);
			if (cache.ground()[x * height + y] != expected)
				return false;
			if (cells[x][y].layer == 1 && ordinary.rayZoneMarked(x,y) != zones.clipIsPassable(x,y))
				return false;
			if (bool(ordinary.ground()[x * height + y] & Cache::CheckFootprint) != (occupied && relevant))
				return false;
		}
	}

	const int dx[] = {1,0,-1,0,1,-1,-1,1}, dy[] = {0,1,0,-1,1,1,-1,-1};
	unsigned char square[25] = {0};
	unsigned char *center = square + 12;
	for (unsigned listed = 0; listed < 256; ++listed)
	for (unsigned may = 0; may < 256; ++may) {
		for (int i = 0; i < 8; ++i)
			center[dx[i] * 5 + dy[i]] = static_cast<unsigned char>(Cache::CheckFootprint |
				((listed >> i) & 1 ? Cache::Listed : 0) |
				((may >> i) & 1 ? Cache::MayTakeRayStep : 0));
		if (Cache::pendingNeighbors(center, 5) != (listed ^ 255u) ||
			Cache::rejectsFirstStep(center, 5) != ((may & 15u) == 0))
			return false;
	}
	return true;
}
#endif

#if defined(TEST_GROUND_EXPANSION)
bool testGeneralsExpansion();
bool testZeroHourExpansion();
#endif

int main()
{
#if defined(TEST_GROUND_EXPANSION)
	if (!testGeneralsExpansion() || !testZeroHourExpansion())
		return 1;
#endif
#if defined(_WIN64)
	if (!testGroundSummary())
	{
		fputs("Pathfinding ground summary failed.\n", stderr);
		return 1;
	}
#endif
#if defined(_WIN64)
#if defined(_MSC_VER) && defined(_M_X64)
	if (!testRayOctetCommit() || !testLongGroundRays(true, true) || !testLongGroundRays(true, false))
	{
		fputs("Pathfinding eight-step commit check failed.\n", stderr);
		return 1;
	}
	if (!testChordBounds() || !testChordCorners() || !testPacketTraversal(false, true))
	{
		fputs("Pathfinding chord traversal failed.\n", stderr);
		return 1;
	}
	if (!testWavePacket() || !testWaveColumnInvalidation() || !testPacketTraversal(false) ||
		!testArcMaskLimits() || !testArcIntervalJoins() || !testArcPhase() ||
		!testArcSharing() || !testArcLiveEdges() || !testPacketTraversal(true) ||
		!testLongGroundRays(true, true, true) || !testLongGroundRays(true, false, true))
	{
		fputs("Pathfinding partial packet traversal failed.\n", stderr);
		return 1;
	}
#endif
	if (!testRayBlockCommit() || !testGroundRays() || !testLongGroundRays() ||
		!testSpanCertificates() || !testMixedSpanEdges() || !testSpanTraversal())
	{
		fputs("Pathfinding ground ray traversal failed.\n", stderr);
		return 1;
	}
#endif
	if (!testListedCosts())
	{
		fputs("Pathfinding listed cost check failed.\n", stderr);
		return 1;
	}
	if (!testCoordinatesAndSearchLifetime())
	{
		fputs("Pathfinding admission cache coordinate or lifetime check failed.\n", stderr);
		return 1;
	}
	if (!testAllocationBounds())
	{
		fputs("Pathfinding admission cache allocation bounds check failed.\n", stderr);
		return 1;
	}
	return 0;
}
