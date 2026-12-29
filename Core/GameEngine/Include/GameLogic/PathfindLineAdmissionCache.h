#pragma once

#include <cstdlib>
#include <type_traits>
#include <stddef.h>
#include <string.h>
#if defined(_MSC_VER) && defined(_M_X64)
#include <intrin.h>
#include <emmintrin.h>
#endif

#if defined(_WIN64)
// One goal and one step cost per ordinary search. A byte on each aligned
// Manhattan shell certifies the next 32 steps for ALL rays through that cell.
// No live cells, callbacks, or open-list links are stored here.
class PathfindRaySpans
{
public:
	enum { Length = 32, Ready = 255 };
	PathfindRaySpans() : m_state(NULL), m_warmup(0) {}
	~PathfindRaySpans() { if (m_state) std::free(m_state); }

	void request() { if (!m_state) m_warmup = 131072; }

	// Count only traversed long prefixes. Rays that hit a wall near
	// their origin should not pay to initialize a proof map.
	void observed(int count)
	{
		if (m_warmup > 0 && count >= 2 * Length)
			m_warmup = count >= m_warmup ? -1 : m_warmup - count;
	}

	bool begin(int x, int y, int width, int height, unsigned int step)
	{
		if (!m_state) {
			if (m_warmup != -1)
				return false;
			m_warmup = 0;
			m_state = static_cast<unsigned char *>(std::calloc(width * height, 1));
			if (!m_state)
				return false;
			m_x = x;
			m_y = y;
			m_width = width;
			m_height = height;
			m_step = step;
		}
		return m_x == x && m_y == y && m_step == step;
	}

	// Only called at distance D >= 64 divisible by 32. The live starting
	// cost must match too, including on a reused proof.
	bool accepts(const unsigned short *base, const unsigned short *entry, unsigned int cost)
	{
		if (cost <= 1 || *entry != cost)
			return false;
		unsigned char &state = m_state[entry - base];
		if (state == Ready)
			return true;
		if (state) {
			--state;
			return false;
		}
		// Bound retries on sparse frontiers. A cold proof only pays off
		// after several rays, so revisit failed strips infrequently.
		if (!prove(base, static_cast<int>(entry - base))) {
			state = 15;
			return false;
		}
		state = Ready;
		return true;
	}

	// A write on shell d can only affect the outward aligned shell D or
	// its own start if aligned. Invert |x - startX*d/D| < 1. D/d <= 2,
	// so just four candidate starts around floor(x*D/d) suffice.
	void invalidate(int x, int y)
	{
		if (!m_state)
			return;
		const int sx = x < m_x ? -1 : 1, sy = y < m_y ? -1 : 1;
		const int dx = (x - m_x) * sx, dy = (y - m_y) * sy;
		const int d = dx + dy;
		if (!dx || !dy || d < Length)
			return;
		const int extra = Length - d % Length;
		if (extra == Length)
			m_state[x * m_height + y] = 0;
		const int D = d + extra;
		// Keep products bounded even on a 2^20 by 1 map.
		const int center = dx + dx * extra / d;
		for (int i = center - 1; i <= center + 2; ++i) {
			const int cx = m_x + sx * i, cy = m_y + sy * (D - i);
			if (cx >= 0 && cx < m_width && cy >= 0 && cy < m_height) {
				unsigned char &state = m_state[cx * m_height + cy];
				if (state == Ready)
					state = 0;
			}
		}
	}

private:
	PathfindRaySpans(const PathfindRaySpans &);
	PathfindRaySpans &operator=(const PathfindRaySpans &);

	// For a ray with phase f in [0,1), the number of minor steps after
	// j visits is floor(f + j*slope). Subtracting the line through the
	// CURRENT point and the endpoint leaves the phase at j minus a convex
	// combination of the two endpoint phases (opposite sign for major).
	// Its magnitude is strictly < 1. On shell d, remaining x therefore
	// equals floor(dx*d/D) or ceil(dx*d/D). Check every possible unit
	// edge between these pairs. This can reject a good span but cannot
	// skip a callback, even at an unsigned-short wrap.
#if defined(_MSC_VER)
	__declspec(noinline)
#endif
	bool prove(const unsigned short *base, int index) const
	{
		const int x = index / m_height, y = index % m_height;
		const int sx = x < m_x ? -1 : 1, sy = y < m_y ? -1 : 1;
		const int dx = (x - m_x) * sx, dy = (y - m_y) * sy;
		// Both projected distances stay >= 1, hence all candidates
		// stay strictly in this quadrant, including the last shell.
		if (dx < 2 || dy < 2)
			return false;
		const int D = dx + dy;
		if (D < 2 * Length || D % Length)
			return false;
		int remainder = 0;
		const int xStep = -sx * m_height, yStep = -sy;
		unsigned int low = base[index], high = low;
		for (int j = 0; j < Length; ++j) {
			// Follow floor(j*dx/D) x steps, and test the ceiling too.
			remainder += dx;
			const bool advanceX = remainder >= D;
			if (advanceX) {
				remainder -= D;
				index += xStep;
			} else {
				index += yStep;
			}
			const unsigned int a = base[index];
			const unsigned int b = remainder ? base[index + xStep - yStep] : a;
			// Each lane can follow itself. If the floor advanced, only
			// the low lane can also follow the previous high lane. If
			// it did not, only the high lane can cross from low.
			if (a <= 1 || b <= 1 || a > low + m_step || b > high + m_step ||
				(advanceX ? a > high + m_step : b > low + m_step))
				return false;
			low = a;
			high = b;
		}
		return true;
	}

	unsigned char *m_state;
	int m_warmup, m_x, m_y, m_width, m_height;
	unsigned int m_step;
};

#if defined(_MSC_VER) && defined(_M_X64)
// For d > Inner, bit d-1 certifies all legal inward steps d -> d-1
// for one octant and slope interval. Costs stay in the ordinary
// admission cache. Nothing in this index outlives that search.
class PathfindRayArcs
{
public:
	typedef unsigned __int64 Word;
	enum { Limit = 512, Inner = 32, Bins = 256, First = 9, Last = 247 };
	struct Row
	{
		Word ready[Limit / 64];

		// Record one contiguous range (low, high] of set bits in the
		// unused center of the same row. A write to shell Inner clears
		// bit Inner-1 too, so keep that bit clear of both endpoints.
		static const int Bits = 10, Mask = (1 << Bits) - 1;
		static_assert(Limit <= Mask && 2 * Bits < Inner, "Arc endpoints must fit below the first edge");
		int low() const { return static_cast<int>(ready[0] & Mask); }
		int high() const { return static_cast<int>((ready[0] >> Bits) & Mask); }
		void remember(int inner, int outer)
		{
			const Word mask = (Word(1) << (2 * Bits)) - 1;
			ready[0] = (ready[0] & ~mask) | static_cast<unsigned>(inner | (outer << Bits));
		}
	};

	PathfindRayArcs() : m_rows(NULL), m_suffix(NULL), m_requested(false), m_fast(false) {}
	~PathfindRayArcs()
	{
		if (m_rows) std::free(m_rows);
		if (m_suffix) std::free(m_suffix);
	}
	void request() { m_requested = true; }
	bool requested() const { return m_requested; }
	void requestFast() { m_fast = true; request(); }
	bool fast() const { return m_fast; }

	// The low bits of the regular arc mask store the outer interval.
	// Separately retain a positive run [end, Inner] in each active bin.
	// Zero means unknown. The next edge always gets a fresh live test.
	void requestSuffix()
	{
		if (!m_suffix)
			m_suffix = static_cast<unsigned char *>(std::calloc(8 * Bins, 1));
	}
	unsigned char *suffix(Row *row)
	{
		return m_suffix && row ? m_suffix + (row - m_rows) : NULL;
	}

	// A strictly lower positive cost cannot break an incoming edge.
	// An outgoing arc edge can only reduce the Manhattan distance by
	// one. Cold and admission-only successors were never part of a
	// proof. This covers both projections and the entire inner suffix.
	bool preservesDecrease(int x, int y, int stride, const unsigned short *entry, unsigned cost) const
	{
		if (!m_rows) return false;
		const unsigned ceiling = cost + 5u;
		return (x == m_x || entry[x < m_x ? stride : -stride] <= ceiling) &&
			(y == m_y || entry[y < m_y ? 1 : -1] <= ceiling);
	}

	Row *begin(int x, int y, int ex, int ey, int width, int height, int major, int minor, int &bin)
	{
		// At any shell through the limit the projected width is less
		// than one. The alternate cell can be one beyond the origin
		// on either axis, but cannot cross the goal (see prove).
		const int period = major + minor;
		if (!m_requested || period <= Inner + 8 ||
			x <= 0 || y <= 0 || x + 1 >= width || y + 1 >= height)
			return NULL;
		bin = Limit * minor / period;
		if (m_fast) {
			// The exact diagonal is the closed upper edge of the last bin.
			if (bin == Bins) --bin;
		} else if (bin < First || bin > Last)
			return NULL;
		if (!m_rows) {
			m_rows = static_cast<Row *>(std::calloc(8 * Bins, sizeof(Row)));
			if (!m_rows) {
				m_requested = false;
				return NULL;
			}
			m_x = ex;
			m_y = ey;
		}
		if (m_x != ex || m_y != ey)
			return NULL;
		return m_rows + sector(x, y, (x < ex ? ex - x : x - ex) < major) + bin;
	}

	// At shell d the two possible minor coordinates in bin b are
	// floor(((2d-1)*b+511)/1024) and the same expression for b+1.
	// Invert the bounds to find *all* bins containing this cell.
	// It can be either the start of edge d or the end of edge d+1.
	void invalidate(int x, int y)
	{
		if (!m_rows)
			return;
		const int dx = x < m_x ? m_x - x : x - m_x;
		const int dy = y < m_y ? m_y - y : y - m_y;
		const int d = dx + dy;
		// A write at either endpoint can break a suffix. Inner cells
		// can straddle both signs on an axis or both major directions
		// on a diagonal. Drop every inner proof before any octant cut.
		if (m_suffix && d <= Inner)
			memset(m_suffix, 0, 8 * Bins);
		if (d < Inner || d > Limit || (!m_fast && (!dx || !dy || dx == dy)))
			return;
		const int center = (dx < dy ? dx : dy) * 1024;
		int first = center ? (center - 512) / (2*d - 1) : 0;
		int last = (center + 512) / (2*d - 1);
		if (m_fast) {
			if (last >= Bins) last = Bins - 1;
		} else {
			if (first < First) first = First;
			if (last > Last) last = Last;
		}
		const int index = sector(x, y, dx < dy);
		trim(index, first, last, d);
		// Both choices of major axis can reach a diagonal. An axis
		// belongs to both signs of the zero coordinate. sector() returns
		// a row offset, so toggle the corresponding whole group of bins.
		if (dx == dy) trim(index ^ (4 * Bins), first, last, d);
		else if (!dx) trim(index ^ Bins, first, last, d);
		else if (!dy) trim(index ^ (2 * Bins), first, last, d);
	}

private:
	void trim(int index, int first, int last, int d)
	{
		Row *rows = m_rows + index;
		const int w = (d - 1) >> 6;
		const Word keep = ~(Word(3) << ((d - 1) & 63));
		for (int i = first; i <= last; ++i) {
			Row &row = rows[i];
			row.ready[w] &= keep;
			if (!(d & 63) && d < Limit)
				row.ready[w + 1] &= ~Word(1);
			// Both endpoints are cells of the proof. After removing
			// d and d+1 only edges up through d-1 can remain inside it.
			const int low = row.low();
			if (d >= low && d <= row.high()) {
				if (low < d - 1) row.remember(low, d - 1);
				else row.remember(0, 0);
			}
		}
	}

public:
	// Prove only through the requested shell. Both scans exclude the
	// lower bound, including the packed endpoints in word zero.
	__declspec(noinline) static int prefix(Row &row, int bin, int distance, const unsigned short *goal,
		int majorStep, int minorStep, unsigned &learned, int limit = Inner)
	{
		if (limit < Inner) limit = Inner;
		int d = distance;
		while (d > limit) {
			const int base = (d - 1) & ~63;
			Word &ready = row.ready[base >> 6];
			const int floor = base > limit ? base : limit;
			const Word range = (~Word(0) >> (64 - (d - base))) & (~Word(0) << (floor - base));
			unsigned long missing;
			if (!_BitScanReverse64(&missing, range & ~ready)) {
				d = floor;
				continue;
			}
			// Jump to the first hole. Check only its unproven run, up to
			// the next known bit or the end of this 64-shell group.
			d = base + static_cast<int>(missing) + 1;
			const Word through = ~Word(0) >> (63 - missing);
			unsigned long known;
			const int stop = _BitScanReverse64(&known, through & ready & range) ?
				base + static_cast<int>(known) + 1 : floor;
			const int end = prove(bin, d, stop, goal, majorStep, minorStep);
			if (end < d) {
				ready |= through & (~Word(0) << (end - base));
				learned += d - end;
			}
			d = end;
			if (d != stop)
				break;
		}
		return distance - d;
	}

	// Return the last certified shell, never a prediction of the next
	// callback. A farther origin can join the interval only after proving
	// every intervening edge. Publish before returning to the live walk
	// so a callback can immediately invalidate the new range.
	static __forceinline int endpoint(Row &row, int bin, int distance, const unsigned short *goal,
		int majorStep, int minorStep, unsigned &learned, int &shared)
	{
		const int low = row.low(), high = row.high();
		if (distance > low && distance <= high) {
			shared = distance - low;
			return low;
		}
		const int limit = high && distance > high ? high : Inner;
		const int end = distance - prefix(row, bin, distance, goal, majorStep, minorStep, learned, limit);
		if (high && end == high) {
			shared = high - low;
			row.remember(low, distance);
			return low;
		}
		shared = 0;
		// Extend inward on contact. For disjoint runs retain the longer
		// one as a shortcut. All other positive bits remain available.
		if (end < distance && distance == low)
			row.remember(end, high);
		else if (distance - end > high - low)
			row.remember(end, distance);
		return end;
	}

private:
	friend class PathfindRayChords; // Share the pure projected-edge test.
	friend class PathfindRayOctet;
	PathfindRayArcs(const PathfindRayArcs &);
	PathfindRayArcs &operator=(const PathfindRayArcs &);

	int sector(int x, int y, bool alongY) const
	{
		return Bins * ((alongY ? 4 : 0) + (x > m_x ? 1 : 0) + (y > m_y ? 2 : 0));
	}

	// For major M, minor m and P=M+m, the original walk has taken
	// floor((floor(M/2)+m+(P-d)*m)/P) minor steps at distance d.
	// Subtracting from m gives ceil(((2d-1)*m/P-1)/2). For odd M the
	// numerator before division by 2P is odd, so adding one for the
	// floor in M/2 cannot change this ceiling. Thus only m/P matters.
	//
	// Bound it by [bin/512,(bin+1)/512], including both endpoints and
	// rounding exact half ties down. The projected width is <1 at
	// d<=512. For d>=32 and bin 9..247 both minor coordinates lie
	// strictly between zero and d/2, removing octant ambiguity. The
	// two columns are at most one cell apart and never move outward.
	static int prove(int bin, int d, int stop, const unsigned short *goal, int majorStep, int minorStep)
	{
		const int delta = majorStep - minorStep;
		int phase = (2*d - 1) * bin + 511;
		int offset = -d * majorStep;
		int low = phase >> 10;
		int high = (phase + 2*d - 1) >> 10;
		unsigned a = goal[offset + low*delta], b = goal[offset + high*delta];
		if (a < 2 || b < 2)
			return d;
		while (d > stop) {
			phase -= 2*bin;
			offset += majorStep;
			const int nextLow = phase >> 10;
			const int nextHigh = (phase + 2*d - 3) >> 10;
			const unsigned c = goal[offset + nextLow*delta], e = goal[offset + nextHigh*delta];
			// Each extreme follows itself. Cross edges exist only when
			// minor distance stays constant or decreases by exactly one.
			if (c < 2 || e < 2 || c > a + 5u || e > b + 5u ||
				(nextHigh == low && e > a + 5u) || (high == nextLow + 1 && c > b + 5u))
				break;
			a = c;
			b = e;
			low = nextLow;
			high = nextHigh;
			--d;
		}
		return d;
	}

	Row *m_rows;
	unsigned char *m_suffix;
	bool m_requested, m_fast;
	int m_x, m_y;
};

// A single uninterrupted range per direction fits in 8 KiB for a search.
// Unlike the long-distance mask, this index covers the center, axes and
// diagonals too. Each [lo,hi] certifies inward edges hi -> ... -> lo.
// The goal and the optional extra step are always handled by the walker.
class PathfindRayChords
{
public:
	enum { Bins = 256, Limit = 512 };
	struct Row { unsigned short lo, hi; };

	PathfindRayChords() : m_rows(NULL), m_requested(false), m_stop(false) {}
	~PathfindRayChords() { if (m_rows) std::free(m_rows); }
	void request(bool stop = false) { m_requested = true; m_stop = stop; }
	bool requested() const { return m_requested; }
	bool stops() const { return m_stop && m_rows; }

	Row *begin(int x, int y, int ex, int ey, int width, int height, int period, int minor, int &bin)
	{
		// After the first live edge d <= 512. The alternate projection
		// is at most one cell outside the actual walk on either axis.
		if (!m_requested || period < 32 || period > Limit + 1 ||
			x <= 0 || y <= 0 || x + 1 >= width || y + 1 >= height)
			return NULL;
		if (!m_rows) {
			m_rows = static_cast<Row *>(std::calloc(8 * Bins, sizeof(Row)));
			if (!m_rows) {
				m_requested = false;
				return NULL;
			}
			m_x = ex;
			m_y = ey;
		}
		if (m_x != ex || m_y != ey)
			return NULL;
		bin = Limit * minor / period;
		if (bin == Bins) --bin; // exact diagonal is the closed upper bound
		const int dx = x < ex ? ex - x : x - ex;
		const int dy = y < ey ? ey - y : y - ey;
		return m_rows + sector(x, y, dx < dy) * Bins + bin;
	}

	// The same two-projection cost test works down to d=1. Both minor
	// distances stay in [0,floor(d/2)], so which axis is major can only
	// become ambiguous at a tie. Never infer that the next edge fails.
	static __forceinline int endpoint(Row &row, int bin, int d, const unsigned short *goal,
		int majorStep, int minorStep, int &reused)
	{
		const int lo = row.lo, hi = row.hi;
		if (d > lo && d <= hi) {
			reused = d - lo;
			return lo;
		}
		reused = 0;
		const int stop = d > hi && hi ? hi : 1;
		const int end = PathfindRayArcs::prove(bin, d, stop, goal, majorStep, minorStep);
		if (end == hi) {
			row.hi = static_cast<unsigned short>(d);
			reused = hi - lo;
			return lo;
		}
		if (d == lo)
			row.lo = static_cast<unsigned short>(end);
		else if (d - end > hi - lo) {
			row.lo = static_cast<unsigned short>(end);
			row.hi = static_cast<unsigned short>(d);
		}
		return end;
	}

	void invalidate(int x, int y)
	{
		if (!m_rows)
			return;
		const int dx = x < m_x ? m_x - x : x - m_x;
		const int dy = y < m_y ? m_y - y : y - m_y;
		const int d = dx + dy;
		if (!d || d > Limit)
			return;
		// Invert floor(((2d-1)*b + 511)/1024) <= k <= the
		// projection for b+1. At k=0 clamp before signed division.
		const int center = (dx < dy ? dx : dy) * 1024;
		const int first = center ? (center - 512) / (2*d - 1) : 0;
		const int last = (center + 512) / (2*d - 1);
		const int index = sector(x, y, dx < dy);
		trim(index, first, last, d);
		// Axis cells belong to both signs, diagonal cells to both
		// choices of major axis. The goal itself is excluded above.
		if (dx == dy) trim(index ^ 4, first, last, d);
		else if (!dx) trim(index ^ 1, first, last, d);
		else if (!dy) trim(index ^ 2, first, last, d);
	}

private:
	PathfindRayChords(const PathfindRayChords &);
	PathfindRayChords &operator=(const PathfindRayChords &);

	int sector(int x, int y, bool alongY) const
	{
		return (alongY ? 4 : 0) + (x > m_x ? 1 : 0) + (y > m_y ? 2 : 0);
	}

	void trim(int index, int first, int last, int d)
	{
		Row *rows = m_rows + index * Bins;
		for (int i = first; i <= last && i < Bins; ++i) {
			Row &row = rows[i];
			// Remove the changed cell and both incident edges before
			// the next query, including either endpoint of the range.
			if (d >= row.lo && d <= row.hi) {
				if (d - 1 > row.lo) row.hi = static_cast<unsigned short>(d - 1);
				else row.hi = row.lo = 0;
			}
		}
	}

	Row *m_rows;
	int m_x, m_y;
	bool m_requested, m_stop;
};
#endif
#endif

// Positive ground-cell admission results for one ordinary, synchronous search.
// Coordinates use the ground map's x-major layout. Clients validate individual
// cells or both ends of an in-bounds monotone ground segment before access.
class PathfindLineAdmissionCache
{
public:
	enum { MovingPenaltyRange = 10 };

	PathfindLineAdmissionCache() : m_entries(NULL), m_stride(0)
#if defined(_WIN64)
		, m_ground(NULL), m_floor(NULL), m_width(0), m_originX(0), m_originY(0), m_window(false),
		m_floorRequested(false), m_blockRays(false), m_exactZones(false),
		m_allMarked(false), m_octets(false), m_wave(false), m_raySteps(false), m_routeProofs(false),
		m_routeTerminal(false), m_arcStops(false), m_accel(false), m_cursor(false), m_spanCounts(NULL)
#endif
	{}
	~PathfindLineAdmissionCache()
	{
		if (m_entries)
			std::free(m_entries);
#if defined(_WIN64)
		if (m_ground)
			std::free(m_ground);
		if (m_floor)
			std::free(m_floor);
#endif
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
#if defined(_WIN64)
		m_width = static_cast<int>(width);
#endif
	}

	bool isActive() const { return m_entries != NULL; }
#if defined(_WIN64)
	// activate caps the entire allocation at 2^20 entries.
	int stride() const { return static_cast<int>(m_stride); }
	void setBlockRays(bool enabled) { m_blockRays = enabled; }
	bool blockRays() const { return m_blockRays; }
	bool exactZones() const { return m_exactZones; }
	bool allMarked() const { return m_allMarked; }
	// Only a full native ground summary certifies both the terrain zone
	// and the stable footprint inputs. Windowed and failed setups stay off.
	void enableRaySteps() { m_raySteps = m_ground && m_exactZones; }
	bool raySteps() const { return m_raySteps; }

	// A cold slot can never be part of a cost proof. Give the ground
	// callback write access only to that slot for its initial admission.
	// Existing costs remain read-only until relax() publishes an actual
	// change and invalidates its incident proofs.
	unsigned short *beginRayAdmission(int x, int y, unsigned short &seen)
	{
		unsigned short &slot = cursor(x, y);
		seen = slot;
		return seen ? NULL : &slot;
	}
	struct SpanCounts {
		unsigned hits, misses, octets, rejectedOctets;
		unsigned waves, prefixSteps, liveSteps, clearSteps, admittedSteps, columnPackets;
		unsigned arcRays, arcReused, arcLearned, arcMisses;
		unsigned arcIntervals, arcExtensions, arcIntervalSteps;
		unsigned costSeeds, headingReads;
		unsigned chordRays, chordLearned, chordReused;
		unsigned stopProbes, stopRays, stopSkipped, stopLearned;
		unsigned arcStopProbes, arcStopTerrain, arcStopPinched, arcStopLogical, arcStopBlocked, arcStopAlly;
		unsigned suffixProbes, suffixLearned, suffixReused;
		unsigned accelProbes, accelRays, accelSkipped, accelRekeys, accelPreserved, accelInserts;
		unsigned edgeRays, edgeOctets, edgeMisses, longRays, longOctets, longMisses;
		unsigned cursorRays, cursorSteps, cursorJumps;
	};
	enum ArcStop { ArcContinue, ArcTerrain, ArcPinched, ArcLogical, ArcBlocked, ArcAlly };
	void observeSpans(SpanCounts *counts) { m_spanCounts = counts; }
	void requestOctets(bool wave = false, bool arcs = false)
	{
		m_octets = true;
		m_wave = wave;
#if defined(_MSC_VER) && defined(_M_X64)
		if (arcs && !wave) m_arcs.request();
#endif
	}
#if defined(_MSC_VER) && defined(_M_X64)
	void requestArcStops()
	{
		m_arcStops = m_routeProofs && m_allMarked && m_blockRays && m_octets && !m_wave && m_arcs.requested();
	}
	void requestSuffix()
	{
		requestArcStops();
		if (m_arcStops) m_arcs.requestSuffix();
	}
	void requestAccel()
	{
		requestSuffix();
		m_accel = m_arcStops;
		if (m_accel) enableRaySteps();
	}
	void requestFast(bool withAccel = false)
	{
		if (withAccel) requestAccel();
		else requestSuffix();
		if (m_arcStops) m_arcs.requestFast();
	}
	bool fast() const { return m_arcs.fast(); }
	bool accel() const { return m_accel; }
	void requestCursor() { m_cursor = m_accel; }
	bool cursorEnabled() const { return m_cursor; }
	void observeAccelRekey() { if (m_spanCounts) ++m_spanCounts->accelRekeys; }
	void observeAccelInsert() { if (m_spanCounts) ++m_spanCounts->accelInserts; }
	void requestChords(bool stop = false)
	{
		if (m_octets && !m_wave && !m_arcs.requested()) m_chords.request(stop);
	}
	bool routeStops() const
	{
		return m_chords.stops() && m_routeProofs && m_allMarked && m_blockRays &&
			m_octets && !m_wave && !m_arcs.requested();
	}
#endif
	bool wave() const { return m_wave && m_blockRays && m_allMarked && m_exactZones; }
	void observeWaveStep(bool admitted)
	{
		if (m_spanCounts) {
			++m_spanCounts->liveSteps;
			if (admitted) ++m_spanCounts->admittedSteps;
		}
	}
	void observeClearFootprint() { if (m_spanCounts) ++m_spanCounts->clearSteps; }
	void requestSpans() { if (m_blockRays && m_entries && !m_window) m_spans.request(); }

	// Cache short searches without clearing a whole battlefield. Every ray
	// in a search has the same goal. Leave room for nearby start cells and
	// the walker's optional minor-axis step beyond that goal.
	void activateWindow(int x, int y, int goalX, int goalY)
	{
		const int pad = 8;
		if (m_entries || x < 0 || y < 0 || goalX < 0 || goalY < 0 ||
			x > 1048575 || y > 1048575 || goalX > 1048575 || goalY > 1048575)
			return;
		const int loX = (x < goalX ? x : goalX) - pad;
		const int loY = (y < goalY ? y : goalY) - pad;
		const int width = (x > goalX ? x : goalX) + pad - loX + 1;
		const int height = (y > goalY ? y : goalY) + pad - loY + 1;
		if (width > 4096 / height)
			return;
		activate(width - 1, height - 1);
		if (m_entries) {
			m_originX = loX;
			m_originY = loY;
			m_window = true;
		}
	}

	void retireWindow()
	{
		if (!m_window)
			return;
		std::free(m_entries);
		m_entries = NULL;
		m_stride = m_width = m_originX = m_originY = 0;
		m_window = false;
	}

	bool coversRay(int x, int y, int goalX, int goalY) const
	{
		// Both endpoints cover the monotone walk. Require a one-cell
		// margin around the goal for the final step in any direction.
		return !m_window || (contains(x, y) &&
			goalX > m_originX && goalX < m_originX + m_width - 1 &&
			goalY > m_originY && goalY < m_originY + stride() - 1);
	}

	// Separate from ray admissions. A listed neighbor need not be admissible
	// on a ray, and a positive admission can precede allocation failure.
	enum { Listed = 1, CheckFootprint = 2, MayTakeRayStep = 4,
		Checked = 8, Blocked = 16, FixedAlly = 32, MovingAlly = 64, AllyGoal = 128 };
	unsigned char *ground() const { return m_ground; }

	// A positive byte certifies initially unowned, clear ground. Interior
	// insertions and block-ray visits publish Listed in the live summary.
	// For any write outside those paths revoke the coordinate instead,
	// including a possible ground alias of another layer.
	void requestFloor() { m_floorRequested = true; }
	const unsigned char *floorMap() const { return m_floor; }
	void revokeFloor(int x, int y)
	{
		if (m_floor && contains(x, y))
			m_floor[x * stride() + y] = 0;
	}

	template<class Cell>
	void beforeLayerChange(const Cell *parent, int invalidLayer)
	{
		if (m_floor && parent->getConnectLayer() != invalidLayer)
			revokeFloor(parent->getXIndex(), parent->getYIndex());
	}

	// raySteps() requires exactZones(). The caller already checked the
	// destination layer. Only a marked zone can set this bit on ground.
	bool rayZoneMarked(int x, int y) const { return (m_ground[x * stride() + y] & MayTakeRayStep) != 0; }

	// A ray can reach the boundary even when its starting cell is interior.
	// Footprint results are only conclusive when all cells are on the map.
	unsigned char *interior(int x, int y, int radius) const
	{
		if (!m_ground || x < radius || y < radius ||
			x + radius >= m_width || y + radius >= stride())
			return NULL;
		return m_ground + x * stride() + y;
	}

	// Called once with the same zero-origin map as activate. In the serial
	// search, unit flags, zone marks and the mover footprint remain fixed.
	// Only ordinary NO_ATTACK searches can supply the optional start.
#if defined(_MSC_VER) && defined(_M_X64)
	template <bool Batch = false, class Cell, class Zones>
#else
	template <class Cell, class Zones>
#endif
	void prepareGround(Cell **map, const Zones &zones, int groundLayer,
		int radius, bool centerInCell, bool exactZones = false, int startX = -1, int startY = -1,
		bool verifyRoute = false, bool markedRoute = false, bool terminal = false)
	{
		if (!m_entries || m_window || m_ground || radius < 1 || radius > 2)
			return;
		const int width = m_width, height = stride();
		m_ground = static_cast<unsigned char *>(std::calloc(width * height, 1));
		if (!m_ground)
			return;

		// MayTakeRayStep encodes precisely the inverse zone penalty unless a
		// pre-existing admission overrides an unmarked ground cell. In that
		// case retain every original hint but use the live zone lookup.
		m_exactZones = exactZones;
		m_allMarked = true;
		const int upper = radius + (centerInCell ? 1 : 0);
		const bool noAttack = startX >= 0 && startX < width && startY >= 0 && startY < height;
		bool wantFloor = m_floorRequested && m_blockRays && noAttack && exactZones;
		// Every possible ray predecessor must use this ground footprint.
		// Keep the cell coordinates exact through the unsigned short getters.
		// The combined pilot requires the ordinary packet walker. Spans,
		// waves and chords retain their existing strategy for this search.
#if defined(_MSC_VER) && defined(_M_X64)
		markedRoute = markedRoute && m_blockRays && m_octets && !m_wave && !m_chords.requested();
#else
		markedRoute = false;
#endif
		bool ordinary = (verifyRoute || markedRoute) && noAttack && exactZones && width <= 65536 && height <= 65536;
		for (int x = 0; x < width; ++x) {
			const Cell *row = map[x];
			for (int begin = 0; begin < height; begin += Zones::ZONE_BLOCK_SIZE) {
				const int end = begin + Zones::ZONE_BLOCK_SIZE;
				const bool marked = zones.clipIsPassable(x, begin);
				m_allMarked = m_allMarked && marked;
				// Dry pages only use unmarked terrain. Delay allocation to
				// the first such block and never retry a failed allocation.
				if (!marked && wantFloor) {
					wantFloor = false;
					m_floor = static_cast<unsigned char *>(std::calloc(width * height, 1));
				}
				if (!marked && !verifyRoute)
					ordinary = false;
#if defined(_MSC_VER) && defined(_M_X64)
				if (Batch && Zones::ZONE_BLOCK_SIZE == 10 && end <= height &&
					prepareColdBlock(row + begin, x * height + begin, groundLayer, marked))
					continue;
#endif
				for (int y = begin; y < end && y < height; ++y) {
					const int index = x * height + y;
					if (m_floor && !marked)
						m_floor[index] = row[y].getLayer() == groundLayer && !row[y].hasInfo() &&
							row[y].getType() == Cell::CELL_CLEAR && !row[y].getPinched();
					if (ordinary && row[y].getLayer() != groundLayer)
						ordinary = false;
					// Only an unmarked ground cell with a cold admission
					// is certain to reject every future first ray step.
					if (marked || row[y].getLayer() != groundLayer)
						m_ground[index] |= MayTakeRayStep;
					else if (m_entries[index]) {
						m_ground[index] |= MayTakeRayStep;
						m_exactZones = false;
					}
					// A cost is published only after a successful ray step.
					// Admission alone (1) may precede a failed allocation.
					if (m_blockRays && m_entries[index] > 1)
						m_ground[index] |= Listed;
					const int flags = row[y].getFlags();
					if (flags == Cell::NO_UNITS)
						continue;
					// The forward footprint is [center-radius, center+upper).
					// Rays ignore goals and moving units. NO_ATTACK neighbors
					// ignore goals too, and charge moving allies only near
					// the start. Test the whole inverse interval of centers,
					// including the asymmetric footprint of an even diameter.
					if (noAttack) {
						if (flags == Cell::UNIT_GOAL)
							continue;
						if ((flags == Cell::UNIT_PRESENT_MOVING || flags == Cell::UNIT_GOAL_OTHER_MOVING) &&
							(x + radius <= startX - MovingPenaltyRange || x - upper + 1 >= startX + MovingPenaltyRange ||
							 y + radius <= startY - MovingPenaltyRange || y - upper + 1 >= startY + MovingPenaltyRange))
							continue;
					}
					for (int i = x - upper + 1; i <= x + radius; ++i) {
						if (i < 0 || i >= width)
							continue;
						for (int j = y - upper + 1; j <= y + radius; ++j)
							if (j >= 0 && j < height)
								m_ground[i * height + j] |= CheckFootprint;
					}
				}
			}
		}
		m_routeProofs = ordinary && m_exactZones;
#if defined(_MSC_VER) && defined(_M_X64)
		// Only a fully verified marked search can opt into the terminal
		// check. Use chords there so proofs also cover the inner 32 shells,
		// axes and diagonals. Both indices allocate lazily.
		if (markedRoute && m_routeProofs && m_allMarked) {
			if (terminal && !m_arcs.requested()) {
				m_routeTerminal = true;
				m_chords.request();
			} else {
				m_arcs.request();
			}
		}
#endif
	}

	bool routeProofs() const { return m_routeProofs; }
	void observeRouteHeading() { if (m_spanCounts) ++m_spanCounts->headingReads; }

	// The page caller has just inserted this fresh, interior, clear cell
	// and cleared blocked-by-ally. A marked zone and an empty footprint
	// make the first unchanged ray visit a no-op. Seed only a cold slot:
	// no existing span or arc can depend on it. Repricing and fallback
	// writes still go through relax() and invalidateCost(), respectively.
	void seedFreshCost(int x, int y, unsigned cost)
	{
		if (!m_routeProofs || !m_allMarked || !m_blockRays || cost <= 1 || cost > 65535u)
			return;
		const int index = x * stride() + y;
		if (m_ground[index] != (MayTakeRayStep | Listed) || m_entries[index])
			return;
		m_entries[index] = static_cast<unsigned short>(cost);
		if (m_spanCounts) ++m_spanCounts->costSeeds;
	}

	// Consume only leading rows whose occupancy is unambiguous. A fixed
	// occupant (3) always sets both low bits, even when combined with other
	// cells. A goal (1) OR moving (2) also gives 3, so keep the entire row
	// for the ordered scan in that case. Never publish a goal from an
	// unconsumed row: a busy ally may end the scan before that goal.
	template <int Width, class Cell>
	static int simpleGroundRows(Cell *const *rows, int y, bool ignoreMoving, bool &hasGoal)
	{
		unsigned accepted = 0;
		int i = 0;
		for (; i < Width; ++i) {
			const Cell *row = rows[i] + y;
			unsigned flags = row[0].getFlags() | row[1].getFlags();
			if (Width >= 3) flags |= row[2].getFlags();
			if (Width >= 4) flags |= row[3].getFlags();
			if (Width >= 5) flags |= row[4].getFlags();
			if (flags > Cell::UNIT_GOAL && (!ignoreMoving ||
				(flags != Cell::UNIT_PRESENT_MOVING && flags != Cell::UNIT_GOAL_OTHER_MOVING)))
				break;
			accepted |= flags;
		}
		hasGoal = (accepted & Cell::UNIT_GOAL) != 0;
		return i;
	}

	// All four possible first steps must be cold, unmarked ground. This
	// covers a minor step before a major one and the zero-length y+1 tail.
	static bool rejectsFirstStep(const unsigned char *at, int stride)
	{
		return ((at[stride] | at[1] | at[-stride] | at[-1]) & MayTakeRayStep) == 0;
	}

	// Snapshot only positive membership, in the original delta[] order.
	static unsigned pendingNeighbors(const unsigned char *at, int stride)
	{
		const unsigned listed =
			(at[stride] & Listed) | ((at[1] & Listed) << 1) |
			((at[-stride] & Listed) << 2) | ((at[-1] & Listed) << 3) |
			((at[stride+1] & Listed) << 4) | ((at[1-stride] & Listed) << 5) |
			((at[-stride-1] & Listed) << 6) | ((at[stride-1] & Listed) << 7);
		return 0xffu ^ listed;
	}
#endif

	// 0 = unknown, 1 = admitted only, 2..65535 = exact listed cost.
	// A listed cost of 0 or 1 deliberately takes the ordinary callback.
	void invalidateCost(int x, int y)
	{
#if defined(_WIN64)
		if (m_window && !contains(x, y))
			return;
		revokeFloor(x, y);
#endif
		unsigned short &entry = get(x, y);
		if (entry > 1)
			entry = 1;
	}

	unsigned short &get(int x, int y)
	{
#if defined(_WIN64)
		// Mutable admission access, including non-ground fallback writes.
		// A proof cannot contain a cold or admission-only entry.
		unsigned short &entry = cursor(x, y);
		if (entry > 1)
			invalidateProofs(x, y);
		return entry;
#else
		return m_entries[static_cast<size_t>(x) * m_stride + static_cast<size_t>(y)];
#endif
	}

private:
	PathfindLineAdmissionCache(const PathfindLineAdmissionCache &);
	PathfindLineAdmissionCache &operator=(const PathfindLineAdmissionCache &);

	unsigned short *m_entries;
	size_t m_stride;
#if defined(_WIN64)
	template <class Finder, class Cell, class Callback> friend class PathfindGroundLineVisit;
	PathfindRaySpans m_spans;
#if defined(_MSC_VER) && defined(_M_X64)
	PathfindRayArcs m_arcs;
	PathfindRayChords m_chords;

	// Test one complete ten-cell zone strip using live getters. No object
	// representation assumptions, no result shared across searches. Any
	// earlier admission, off-layer cell or unit needs the scalar rules.
	template<class Cell>
	__forceinline bool prepareColdBlock(const Cell *row, int index, int groundLayer, bool marked)
	{
		unsigned __int64 first, second;
		unsigned tail;
		memcpy(&first, m_entries + index, sizeof(first));
		memcpy(&second, m_entries + index + 4, sizeof(second));
		memcpy(&tail, m_entries + index + 8, sizeof(tail));
		if (first | second | tail)
			return false;

		int differences = 0;
		for (int i = 0; i < 10; ++i)
			differences |= (row[i].getLayer() ^ groundLayer) | (row[i].getFlags() ^ Cell::NO_UNITS);
		if (differences)
			return false;

		if (marked) {
			// Earlier occupants can already have scattered CheckFootprint
			// into these cells. Add only the zone bit and preserve it.
			unsigned __int64 head;
			unsigned short last;
			memcpy(&head, m_ground + index, sizeof(head));
			memcpy(&last, m_ground + index + 8, sizeof(last));
			head |= 0x0101010101010101ULL * MayTakeRayStep;
			last |= 0x0101 * MayTakeRayStep;
			memcpy(m_ground + index, &head, sizeof(head));
			memcpy(m_ground + index + 8, &last, sizeof(last));
		} else if (m_floor) {
			for (int i = 0; i < 10; ++i)
				m_floor[index + i] = !row[i].hasInfo() && row[i].getType() == Cell::CELL_CLEAR && !row[i].getPinched();
		}
		return true;
	}
#endif
	void invalidateProofs(int x, int y)
	{
		m_spans.invalidate(x, y);
#if defined(_MSC_VER) && defined(_M_X64)
		m_arcs.invalidate(x, y);
		m_chords.invalidate(x, y);
#endif
	}
	unsigned short &cursor(int x, int y)
	{
		return m_entries[(x - m_originX) * stride() + y - m_originY];
	}

	unsigned char *m_ground;
	unsigned char *m_floor;
	int m_width, m_originX, m_originY;
	bool m_window;
	bool m_floorRequested;
	bool m_blockRays;
	bool m_exactZones;
	bool m_allMarked;
	bool m_octets;
	bool m_wave;
	bool m_raySteps;
	bool m_routeProofs;
	bool m_routeTerminal;
	bool m_arcStops;
	bool m_accel;
	bool m_cursor;
	SpanCounts *m_spanCounts;
	bool contains(int x, int y) const
	{
		return x >= m_originX && x < m_originX + m_width &&
			y >= m_originY && y < m_originY + stride();
	}
#endif
};

// Small searches rarely justify scanning the whole battlefield. Keep the
// same per-cell observations as the full summary, initialized conservatively
// so every first visit still performs the live zone and occupancy checks.
// One instance belongs to one synchronous search with a fixed mover.
class PathfindGroundWindow
{
public:
#if defined(_WIN64)
	enum { Width = 32 };
	PathfindGroundWindow() : m_warmup(4), m_x(0), m_y(0), m_empty(true) {}

	bool warmingUp() const { return m_warmup > 0; }
	void disable() { m_warmup = -1; }

	unsigned char *center(int x, int y)
	{
		if (m_warmup < 0)
			return NULL;
		if (m_warmup && --m_warmup)
			return NULL;
		// Keep one full neighboring ring within the window. Moving to a
		// new window drops hints only and never alters live list membership.
		if (m_empty || x <= m_x || x >= m_x + Width - 1 ||
			y <= m_y || y >= m_y + Width - 1) {
			m_x = x - Width / 2;
			m_y = y - Width / 2;
			memset(m_cells, PathfindLineAdmissionCache::MayTakeRayStep |
				PathfindLineAdmissionCache::CheckFootprint, sizeof(m_cells));
			m_empty = false;
		}
		return m_cells + (x - m_x) * Width + (y - m_y);
	}

private:
	int m_warmup, m_x, m_y;
	bool m_empty;
	unsigned char m_cells[Width * Width];
#endif
};

#if defined(_WIN64)
// Four independent lookup addresses for a run of cached ray costs. One
// scalar step advances num by minor modulo period = major + minor. After
// j steps, the minor-axis count is floor((num + j*minor) / period).
// Since 0 <= num < period, each prefix has just two possible offsets.
class PathfindRayBlock
{
	struct Prefix
	{
		int threshold, low, high;
		int offset(int num) const { return num >= threshold ? high : low; }
	};
	Prefix m_prefix[4];
	int m_period, m_fourMinor;

public:
	PathfindRayBlock(int major, int minor, int majorStep, int minorStep)
		: m_period(major + minor), m_fourMinor(0)
	{
		int remainder = 0;
		for (int j = 0; j < 4; ++j) {
			remainder += minor;
			if (remainder >= m_period) {
				remainder -= m_period;
				++m_fourMinor;
			}
			Prefix &p = m_prefix[j];
			p.threshold = m_period - remainder;
			p.low = (j + 1 - m_fourMinor) * majorStep + m_fourMinor * minorStep;
			p.high = p.low + minorStep - majorStep;
		}
	}

	// The caller has four in-bounds steps left. Inspect only the dense
	// admission cache. On any miss, commit nothing and replay the group
	// in order with live reads, including writes from earlier callbacks.
	bool advance(unsigned short *&entry, int &num, int &minorCount,
		unsigned int &cost, unsigned int step) const
	{
		const unsigned int a = entry[m_prefix[0].offset(num)];
		const unsigned int b = entry[m_prefix[1].offset(num)];
		const unsigned int c = entry[m_prefix[2].offset(num)];
		const int last = m_prefix[3].offset(num);
		const unsigned int d = entry[last];
		// With bounded costs and step >= 2, one unsigned comparison
		// checks both ends of [2, predecessor + step]. Entries 0 and 1
		// underflow above every valid bound. Never truncate the sum.
		const unsigned int margin = step - 2u;
		if (cost > 65535u || !((a - 2u <= cost + margin) & (b - 2u <= a + margin) &
			(c - 2u <= b + margin) & (d - 2u <= c + margin)))
			return false;
		const int carry = num >= m_prefix[3].threshold;
		num += m_period - m_prefix[3].threshold - carry * m_period;
		minorCount += m_fourMinor + carry;
		entry += last;
		cost = d;
		return true;
	}
};

#if defined(_MSC_VER) && defined(_M_X64)
// For bounded strides and periods, all eight offsets and carry thresholds
// fit in signed 16 bits. As in the four-step proof, each lane is one real
// visit in the original order. No speculative access touches a map cell.
class PathfindRayOctet
{
	__m128i m_offsets, m_thresholds, m_delta;
	int m_period, m_eightMinor, m_remainder;

	// Bias the indices so extracting a lane never requires sign extension.
	// Gather only one 16-bit entry at each address, even on the last cell.
	template<int I>
	static __forceinline __m128i gatherFour(const unsigned short *p, __m128i indices)
	{
		__m128i v = _mm_cvtsi32_si128(p[_mm_extract_epi16(indices, I) - 32768]);
		v = _mm_insert_epi16(v, p[_mm_extract_epi16(indices, I+1) - 32768], 1);
		v = _mm_insert_epi16(v, p[_mm_extract_epi16(indices, I+2) - 32768], 2);
		return _mm_insert_epi16(v, p[_mm_extract_epi16(indices, I+3) - 32768], 3);
	}

public:
	static bool fits(int period, int stride, unsigned int step)
	{
		return period >= 32 && period <= 32767 && stride > 0 && stride <= 4095 && step == 5;
	}

	void prepare(int major, int minor, int majorStep, int minorStep)
	{
		m_period = major + minor;
		m_eightMinor = m_remainder = 0;
		short offsets[8], thresholds[8];
		int position = 0;
		for (int i = 0; i < 8; ++i) {
			m_remainder += minor;
			const int carry = m_remainder >= m_period;
			m_remainder -= carry * m_period;
			m_eightMinor += carry;
			position += majorStep + carry * (minorStep - majorStep);
			offsets[i] = static_cast<short>(position);
			thresholds[i] = static_cast<short>(m_period - m_remainder - 1);
		}
		m_offsets = _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i *>(offsets)),
			_mm_set1_epi16(-32768));
		m_thresholds = _mm_loadu_si128(reinterpret_cast<const __m128i *>(thresholds));
		m_delta = _mm_set1_epi16(static_cast<short>(minorStep - majorStep));
	}

	// For this shorter period bound, j*minor and 4*period-1 both
	// fit signed 16-bit lanes. Count the multiples crossed at j=1..8
	// directly, without the per-ray serial remainder loop.
	static bool fitsWave(int period, int stride, unsigned int step)
	{
		return period <= 8191 && fits(period, stride, step);
	}

	__m128i prepareWave(int major, int minor, int majorStep, int minorStep)
	{
		m_period = major + minor;
		const __m128i j = _mm_set_epi16(8, 7, 6, 5, 4, 3, 2, 1);
		const __m128i phase = _mm_mullo_epi16(j, _mm_set1_epi16(static_cast<short>(minor)));
		const __m128i one = _mm_set1_epi16(static_cast<short>(m_period - 1));
		const __m128i two = _mm_set1_epi16(static_cast<short>(2 * m_period - 1));
		const __m128i three = _mm_set1_epi16(static_cast<short>(3 * m_period - 1));
		const __m128i four = _mm_set1_epi16(static_cast<short>(4 * m_period - 1));
		const __m128i crossed = _mm_add_epi16(
			_mm_add_epi16(_mm_cmpgt_epi16(phase, one), _mm_cmpgt_epi16(phase, two)),
			_mm_add_epi16(_mm_cmpgt_epi16(phase, three), _mm_cmpgt_epi16(phase, four)));
		const __m128i counts = _mm_sub_epi16(_mm_setzero_si128(), crossed);
		const __m128i remainder = _mm_sub_epi16(phase,
			_mm_mullo_epi16(counts, _mm_set1_epi16(static_cast<short>(m_period))));
		m_thresholds = _mm_sub_epi16(one, remainder);
		m_delta = _mm_set1_epi16(static_cast<short>(minorStep - majorStep));
		m_offsets = _mm_xor_si128(_mm_set1_epi16(-32768), _mm_add_epi16(
			_mm_mullo_epi16(j, _mm_set1_epi16(static_cast<short>(majorStep))), _mm_mullo_epi16(counts, m_delta)));
		m_eightMinor = _mm_extract_epi16(counts, 7);
		m_remainder = _mm_extract_epi16(remainder, 7);
		return counts;
	}

	// Each lane contributes two adjacent mask bits. A nonzero bit in
	// either byte requires a live visit. Only earlier lanes can commit.
	__forceinline unsigned probe(const unsigned short *entry, int num, unsigned cost,
		__m128i &carry, __m128i &index, unsigned &last) const
	{
		carry = _mm_cmpgt_epi16(_mm_set1_epi16(static_cast<short>(num)), m_thresholds);
		index = _mm_add_epi16(m_offsets, _mm_and_si128(carry, m_delta));
		const __m128i values = _mm_unpacklo_epi64(gatherFour<0>(entry, index), gatherFour<4>(entry, index));
		return failures<false>(values, cost, last);
	}

	template<bool backward>
	static __forceinline unsigned failures(__m128i values, unsigned cost, unsigned &last)
	{
		last = _mm_extract_epi16(values, backward ? 0 : 7);
		const __m128i previous = backward ?
			_mm_insert_epi16(_mm_srli_si128(values, 2), static_cast<int>(cost), 7) :
			_mm_insert_epi16(_mm_slli_si128(values, 2), static_cast<int>(cost), 0);
		// 0 and 1 require the live callback. Saturating the upper bound
		// is exact because the destination cannot exceed 65535.
		const __m128i ceiling = _mm_adds_epu16(previous, _mm_set1_epi16(5));
		const __m128i invalid = _mm_or_si128(_mm_subs_epu16(_mm_set1_epi16(2), values),
			_mm_subs_epu16(values, ceiling));
		return _mm_movemask_epi8(_mm_cmpeq_epi8(invalid, _mm_setzero_si128())) ^ 0xffffu;
	}

	// With Y as the major axis, j steps cross k=0..4 columns.
	// Offset = j*sy + k*(sx*stride-sy). For each k, the eight
	// candidates are contiguous. Check the superset once for the
	// whole monotone ray, including lanes that will be masked out.
	static bool columnsFit(int y, int ex, int ey, int sx, int sy, int width, int height)
	{
		const int outerX = ex + 4 * sx;
		const int nearY = y - 3 * sy, farY = ey + 8 * sy;
		return outerX >= 0 && outerX < width && nearY >= 0 && nearY < height && farY >= 0 && farY < height;
	}

	static __forceinline __m128i reverse(__m128i v)
	{
		v = _mm_shufflelo_epi16(v, _MM_SHUFFLE(0,1,2,3));
		v = _mm_shufflehi_epi16(v, _MM_SHUFFLE(0,1,2,3));
		return _mm_shuffle_epi32(v, _MM_SHUFFLE(1,0,3,2));
	}

	__m128i reverseColumns(__m128i base)
	{
		m_thresholds = reverse(m_thresholds);
		return reverse(base);
	}

	static __forceinline __m128i column(const unsigned short *p, __m128i counts, short k)
	{
		return _mm_and_si128(_mm_loadu_si128(reinterpret_cast<const __m128i *>(p)),
			_mm_cmpeq_epi16(counts, _mm_set1_epi16(k)));
	}

	template<int YStep>
	__forceinline unsigned probeColumns(const unsigned short *entry, int num, unsigned cost,
		__m128i base, int delta, __m128i &carry, __m128i &index, unsigned &last) const
	{
		carry = _mm_cmpgt_epi16(_mm_set1_epi16(static_cast<short>(num)), m_thresholds);
		const __m128i counts = _mm_sub_epi16(base, carry);
		const unsigned short *p = entry + (YStep > 0 ? 1 : -8);
		const __m128i a = _mm_or_si128(column(p, counts, 0), column(p + delta, counts, 1));
		const __m128i b = _mm_or_si128(column(p + 2*delta, counts, 2), column(p + 3*delta, counts, 3));
		const __m128i values = _mm_or_si128(_mm_or_si128(a, b), column(p + 4*delta, counts, 4));
		// Keeping the lanes in physical order lets both orientations
		// test all eight steps without any shuffles on a complete hit.
		const unsigned faults = failures<(YStep < 0)>(values, cost, last);
		if (faults) {
			if (YStep < 0) carry = reverse(carry);
			index = _mm_add_epi16(m_offsets, _mm_and_si128(carry, m_delta));
		} else {
			index = _mm_setzero_si128();
		}
		return faults;
	}

	template<int YStep>
	static __forceinline int prefixLength(unsigned faults)
	{
		unsigned long bit;
		if (YStep < 0) {
			_BitScanReverse(&bit, faults);
			return 7 - bit / 2;
		}
		_BitScanForward(&bit, faults);
		return bit / 2;
	}

	__forceinline void advancePhase(int &num, int &minorCount) const
	{
		const int extra = num + m_remainder >= m_period;
		num += m_remainder - extra * m_period;
		minorCount += m_eightMinor + extra;
	}

	__forceinline bool advance(unsigned short *&entry, int &num, int &minorCount, unsigned int &cost) const
	{
		__m128i carry, index;
		unsigned last;
		if (cost > 65535u || probe(entry, num, cost, carry, index, last))
			return false;
		advancePhase(num, minorCount);
		entry += _mm_extract_epi16(index, 7) - 32768;
		cost = last;
		return true;
	}

	// Both walkers enter with a verified, exact starting cost. Return
	// the shell reached before the first edge requiring a live check.
	static __forceinline int certifiedEnd(PathfindRayArcs::Row &row, int bin, const unsigned short *goal,
		int distance, int majorStep, int minorStep, PathfindLineAdmissionCache::SpanCounts *stats,
		unsigned char *suffix)
	{
		if (distance <= PathfindRayArcs::Inner || distance > PathfindRayArcs::Limit)
			return distance;
		unsigned learned = 0;
		int shared;
		int end = PathfindRayArcs::endpoint(row, bin, distance, goal, majorStep, minorStep, learned, shared);
		const int count = distance - end;
		if (stats) {
			stats->arcLearned += learned;
			stats->arcReused += count - learned;
			if (!count) ++stats->arcMisses;
			if (shared) {
				++stats->arcIntervals;
				if (count > shared) ++stats->arcExtensions;
				stats->arcIntervalSteps += shared;
			}
		}
		if (!count)
			return distance;
		// Join only at the verified boundary. The projections remain in
		// [0, floor(d/2)] down to d=1. As in the chord test, prove every
		// possible inward edge and leave the goal and extra visit live.
		if (suffix && end == PathfindRayArcs::Inner) {
			if (stats) ++stats->suffixProbes;
			if (*suffix) {
				if (stats) stats->suffixReused += end - *suffix;
				end = *suffix;
			} else {
				const int stop = PathfindRayArcs::prove(bin, end, 1, goal, majorStep, minorStep);
				if (stop < end) *suffix = static_cast<unsigned char>(stop);
				if (stats) stats->suffixLearned += end - stop;
				end = stop;
			}
		}
		return end;
	}

	// The preceding scalar step or complete packet established a live
	// starting cost. Advance the same integer phase by exactly the
	// certified edge count. No speculative read survives a callback.
	static __forceinline void advancePrefix(PathfindRayArcs::Row &row, int bin, const unsigned short *goal,
		int period, int minor, int majorStep, int minorStep, int &first, unsigned short *&entry, int &num,
		int &minorCount, unsigned &cost, PathfindLineAdmissionCache::SpanCounts *stats,
		unsigned char *suffix = NULL)
	{
		const int distance = period + 1 - first;
		const int end = certifiedEnd(row, bin, goal, distance, majorStep, minorStep, stats, suffix);
		const int count = distance - end;
		if (!count) return;
		// At shell end, remaining minor steps k give the exact phase
		// initial + k*period - end*minor. The bin projection gives k or
		// k-1. Only one has phase in [0, period), including half ties.
		// end <= 512 and minor <= 16383 keep every product below 2^24.
		const int lower = ((2*end - 1) * bin + 511) >> 10;
		const int phase = (period + minor) / 2 + lower * period - end * minor;
		const int carry = phase < 0;
		num = phase + carry * period;
		const int used = minor - lower - carry - minorCount;
		minorCount += used;
		entry += count * majorStep + used * (minorStep - majorStep);
		cost = *entry;
		first += count;
	}

	// Keep the jump bookkeeping out of the default packet loop.
	__declspec(noinline) unsigned advanceArcs(PathfindRayArcs::Row &row, int bin, const unsigned short *goal,
		int minor, int majorStep, int minorStep, int &first, unsigned short *&entry, int &num,
		int &minorCount, unsigned &cost, PathfindLineAdmissionCache::SpanCounts *stats, bool stopCold = false,
		unsigned char *suffix = NULL) const
	{
		unsigned packets = 0;
		while (first + 7 <= m_period && advance(entry, num, minorCount, cost)) {
			first += 8;
			++packets;
			advancePrefix(row, bin, goal, m_period, minor, majorStep, minorStep,
				first, entry, num, minorCount, cost, stats, suffix);
			// A cold first lane necessarily rejects the next packet. Let the
			// usual rejected-octet replay resolve it, with the exact live phase.
			if (stopCold && first + 7 <= m_period && !entry[num >= m_period - minor ? minorStep : majorStep])
				break;
		}
		return packets;
	}
};
#endif
#endif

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
#if defined(_MSC_VER) && defined(_M_X64)
	// A marked page consumes the complete ray or declines before its first
	// callback. Keep the live Bresenham phase across a changed edge instead
	// of probing an unchanged ray, restarting and preparing an octet packet.
	template<class Layer, class RejectArc>
	bool tryCursor(Finder *finder, Cell **map, Layer layer, int x, int y, int endX, int endY,
		void *data, RejectArc &rejectArc)
	{
		const int sx = endX >= x ? 1 : -1, sy = endY >= y ? 1 : -1;
		const int dx = (endX - x) * sx, dy = (endY - y) * sy;
		const bool alongX = dx >= dy;
		const int major = alongX ? dx : dy, minor = alongX ? dy : dx;
		const int period = major + minor, stride = m_cache.stride();
		if (!m_cache.cursorEnabled() || period <= PathfindRayArcs::Inner + 8 ||
			period > PathfindRayArcs::Limit + 1 || !PathfindRayOctet::fits(period, stride, m_step))
			return false;
		int bin;
		PathfindRayArcs::Row *row = m_cache.m_arcs.begin(x, y, endX, endY,
			m_cache.m_width, stride, major, minor, bin);
		if (!row) return false;
		PathfindLineAdmissionCache::SpanCounts *stats = m_cache.m_spanCounts;
		if (stats) {
			++stats->cursorRays;
			++stats->arcRays;
			if (bin < PathfindRayArcs::First || bin > PathfindRayArcs::Last) ++stats->edgeRays;
		}
		if (m_callback(finder, NULL, &map[x][y], x, y, data)) return true;
		const int ax = alongX ? sx : 0, ay = alongX ? 0 : sy;
		const int bx = alongX ? 0 : sx, by = alongX ? sy : 0;
		const int majorStep = ax * stride + ay, minorStep = bx * stride + by;
		const GroundRay ray = { finder, map, data, x, y, ax, ay, bx, by };
		unsigned char *suffix = m_cache.m_arcs.suffix(row);
		unsigned short *entry = &m_cache.cursor(x, y);
		const unsigned short *goal = &m_cache.cursor(endX, endY);
		const int initial = major / 2 + minor;
		int num = initial, minorCount = 0;
		unsigned cost = m_cost;
		for (int first = 1; first <= period; ) {
			// The origin is not necessarily a listed admission. Resolve the
			// first edge live, then rejoin proofs only on an exact cost.
			const bool takeMinor = num >= major;
			num += takeMinor ? -major : minor;
			minorCount += takeMinor;
			entry += takeMinor ? minorStep : majorStep;
			if (stats) ++stats->cursorSteps;
			if (!canSkip(*entry, cost, m_step)) {
				m_cost = cost;
				if (first > 1 && first < period && !*entry &&
					stopsOnArc(ray, first - minorCount, minorCount, takeMinor, rejectArc))
					return true;
				if (relaxGround(ray, first - minorCount, minorCount, takeMinor, *entry))
					return true;
				// relax() has committed any rekey, invalidated affected proofs
				// and published the stored cost, including wrapped values.
				cost = m_cost;
			}
			++first;
			if (period + 1 - first > PathfindRayArcs::Inner && cost > 1 && *entry == cost) {
				const int before = first;
				PathfindRayOctet::advancePrefix(*row, bin, goal, period, minor, majorStep, minorStep,
					first, entry, num, minorCount, cost, stats, suffix);
				if (stats && first != before) ++stats->cursorJumps;
			}
		}
		m_cost = cost;
		// The goal edge is always live. As in walkGround, a final minor
		// visit may resolve outside the rectangle through getCell().
		if (initial >= major) {
			Cell *tail = finder->getCell(layer, endX + bx, endY + by);
			if (tail)
				(*this)(finder, &map[endX][endY], tail, endX + bx, endY + by, data);
		}
		return true;
	}

	// The ordinary page has already closed the live parent. Resolve an
	// entire effect-free ray before setting up the generic walker. A miss
	// changes only reusable positive proofs, never an admission or cost.
	bool stopsOnAccel(Cell **map, int x, int y, int endX, int endY, int radius)
	{
		const int sx = endX >= x ? 1 : -1, sy = endY >= y ? 1 : -1;
		const int dx = (endX - x) * sx, dy = (endY - y) * sy;
		const bool alongX = dx >= dy;
		const int major = alongX ? dx : dy, minor = alongX ? dy : dx;
		const int period = major + minor, stride = m_cache.stride();
		if (!m_cache.accel() || period <= PathfindRayArcs::Inner + 8 ||
			period > PathfindRayArcs::Limit + 1 || !PathfindRayOctet::fits(period, stride, m_step))
			return false;
		typedef PathfindLineAdmissionCache Cache;
		Cache::SpanCounts *stats = m_cache.m_spanCounts;
		if (stats) ++stats->accelProbes;
		const int majorStep = alongX ? sx * stride : sy;
		const int minorStep = alongX ? sy : sx * stride;
		const int first = major / 2 + minor >= major ? minorStep : majorStep;
		unsigned cost = m_cost;
		if (!canSkip((&m_cache.cursor(x, y))[first], cost, m_step))
			return false;
		int bin;
		PathfindRayArcs::Row *row = m_cache.m_arcs.begin(x, y, endX, endY,
			m_cache.m_width, stride, major, minor, bin);
		if (!row) return false;
		unsigned char *suffix = m_cache.m_arcs.suffix(row);
		const unsigned short *goal = &m_cache.cursor(endX, endY);
		// Pick the actual projection without reconstructing the walk
		// phase. The bin gives the lower of at most two coordinates.
		// Equality belongs to the lower one, including half-step ties.
		const auto project = [=](int d) {
			const int width = 2*d - 1;
			const int low = (width * bin + 511) >> 10;
			return low + (width * minor > (2*low + 1) * period);
		};
		int d = period - 1;
		for (int pass = 0; pass < 3; ++pass) {
			const int end = PathfindRayOctet::certifiedEnd(*row, bin, goal, d,
				majorStep, minorStep, NULL, suffix);
			if (end <= 1) return false; // Keep the goal and extra step live.
			const int stop = end - 1, k = project(stop);
			const unsigned next = goal[k * (majorStep - minorStep) - stop * majorStep];
			if (!next) {
				const int tx = endX - sx * (alongX ? stop - k : k);
				const int ty = endY - sy * (alongX ? k : stop - k);
				if (!map[tx][ty].getPinched()) {
					const unsigned char *flag = m_cache.interior(tx, ty, radius);
					if (!flag || !(*flag & Cache::Checked) || !(*flag & (Cache::Blocked | Cache::FixedAlly)))
						return false;
				}
				if (stats) {
					++stats->accelRays;
					stats->accelSkipped += period - stop;
					if (bin < PathfindRayArcs::First || bin > PathfindRayArcs::Last)
						++stats->edgeRays;
				}
				return true;
			}
			// The other projection may be the sole reason the proof
			// stopped. Bridge a bounded number of actual unchanged edges
			// and rejoin the next interval without constructing a packet.
			if (next == 1 || stop <= PathfindRayArcs::Inner || pass == 2)
				return false;
			if (d != end)
				cost = goal[project(end) * (majorStep - minorStep) - end * majorStep];
			if (!canSkip(next, cost, m_step)) return false;
			d = stop;
		}
		return false;
	}

	// Only the ordinary page calls this after a committed pop. Its origin
	// callback has no effects. Check the first edge against the live cost,
	// then require a proven chord and an independently verified rejection.
	bool stopsAtPinch(Cell **map, int x, int y, int endX, int endY)
	{
		const int sx = endX >= x ? 1 : -1, sy = endY >= y ? 1 : -1;
		const int dx = (endX - x) * sx, dy = (endY - y) * sy;
		const bool alongX = dx >= dy;
		const int major = alongX ? dx : dy, minor = alongX ? dy : dx;
		const int period = major + minor, stride = m_cache.stride();
		if (!PathfindRayOctet::fits(period, stride, m_step))
			return false;
		int bin;
		PathfindRayChords::Row *row = m_cache.m_chords.begin(x, y, endX, endY,
			m_cache.m_width, stride, period, minor, bin);
		if (!row) return false;
		PathfindLineAdmissionCache::SpanCounts *stats = m_cache.m_spanCounts;
		if (stats) ++stats->stopProbes;
		const int d = period - 1;
		if (row->lo <= 1 || d < row->lo)
			return false;
		const int majorStep = alongX ? sx * stride : sy;
		const int minorStep = alongX ? sy : sx * stride;
		const int first = major / 2 + minor >= major ? minorStep : majorStep;
		const unsigned short *origin = &m_cache.cursor(x, y);
		unsigned cost = m_cost;
		if (!canSkip(origin[first], cost, m_step))
			return false;

		// The shell after the chord must have exactly one projection
		// throughout this slope bin. A cold pinched cell always rejects
		// before occupancy, allocation, ally flags or queue writes. It
		// cannot reach the goal or the optional step beyond it.
		const int stop = row->lo - 1;
		const int phase = (2 * stop - 1) * bin + 511;
		const int k = phase >> 10;
		if (k != ((phase + 2 * stop - 1) >> 10))
			return false;
		const int tx = endX - sx * (alongX ? stop - k : k);
		const int ty = endY - sy * (alongX ? k : stop - k);
		if (!m_cache.contains(tx, ty) || m_cache.cursor(tx, ty) || !map[tx][ty].getPinched())
			return false;

		// Probe a copy so even a disjoint run cannot displace the
		// original proof on fallback. Only a complete join publishes.
		if (d > row->hi) {
			PathfindRayChords::Row extended = *row;
			int reused;
			if (PathfindRayChords::endpoint(extended, bin, d, &m_cache.cursor(endX, endY),
				majorStep, minorStep, reused) != row->lo)
				return false;
			if (stats) stats->stopLearned += d - row->hi;
			*row = extended;
		}
		if (stats) {
			++stats->stopRays;
			stats->stopSkipped += period - row->lo;
		}
		return true;
	}

	// At the first unproved edge both possible targets must reject. A
	// cached positive admission (even 1 after allocation failure) bypasses
	// the rejection checks. Never retain a failure across calls or infer
	// one from the end of a proof. The goal and extra visit stay live.
	template <class Reject>
	bool terminalAt(int shell, int bin, int endX, int endY,
		int ax, int ay, int bx, int by, Reject reject) const
	{
		const int width = 2 * shell - 1;
		const int phase = width * bin + 511;
		const int low = phase >> 10, high = (phase + width) >> 10;
		const auto cold = [&](int k) {
			const int x = endX - ax * (shell - k) - bx * k;
			const int y = endY - ay * (shell - k) - by * k;
			return m_cache.contains(x, y) && !m_cache.cursor(x, y) && reject(x, y);
		};
		return cold(low) && (low == high || cold(high));
	}
#endif
	struct NoTerminal {
		bool operator()(int, int) const { return false; }
		PathfindLineAdmissionCache::ArcStop operator()(Cell *, Cell *, int, int) const
			{ return PathfindLineAdmissionCache::ArcContinue; }
	};
	// The caller verifies both endpoints on the same rectangular ground map.
	// The original walker visits a minor-axis step BEFORE each major-axis
	// step, and may visit one more minor-axis cell beyond the endpoint.
	template <class Layer, class Reject = NoTerminal, class RejectArc = NoTerminal>
	int walkGround(Finder *finder, Cell **map, Layer layer,
		int x, int y, int endX, int endY, void *data, Reject reject = Reject(), RejectArc rejectArc = RejectArc())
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
		unsigned short *entry = &m_cache.cursor(x, y);
		// Only the cold path needs the two map addresses. On a run of
		// listed costs, advance the cache cursor and count axis steps.
		const GroundRay ray = { finder, map, data, x, y, ax, ay, bx, by };
		const unsigned int step = m_step;
		unsigned int cost = m_cost;
		// Fold Bresenham's two visits into one stream of axis steps. The
		// numerator already includes the next minor increment. Crossing the
		// threshold consumes a minor step without starting another pixel.
		// Otherwise consume the major step and start the next pixel. Since
		// minor <= major, two minor steps can never occur in succession.
		const int initial = major / 2 + minor;
		int num = initial, minorCount = 0;
		int first = 1;
#if defined(_MSC_VER) && defined(_M_X64)
		if (m_cache.wave() && cost <= 65535u &&
			PathfindRayOctet::fitsWave(major + minor, m_cache.stride(), step)) {
			if (!alongX && PathfindRayOctet::columnsFit(y, endX, endY, sx, sy, m_cache.m_width, m_cache.stride())) {
				result = sy > 0 ? walkWave<1>(ray, entry, major, minor, majorStep, minorStep, num, cost) :
					walkWave<-1>(ray, entry, major, minor, majorStep, minorStep, num, cost);
			} else {
				result = walkWave<0>(ray, entry, major, minor, majorStep, minorStep, num, cost);
			}
			if (result)
				return result;
			first = major + minor + 1;
		} else
#endif
		if (m_cache.blockRays() && major + minor >= 8 && step >= 2u && step <= 65535u) {
			const int period = major + minor;
			const int span = PathfindRaySpans::Length;
			const bool spans = period >= 2 * span && m_cache.m_spans.begin(
				endX, endY, m_cache.m_width, m_cache.stride(), step);
#if defined(_MSC_VER) && defined(_M_X64)
			const bool octets = m_cache.m_octets && m_cache.allMarked() && !spans &&
				PathfindRayOctet::fits(period, m_cache.stride(), step);
			// First resolve the frontier step. Try a second chord only
			// after a real jump and its first uncertain edge. All cold,
			// wrapped or changing edges keep the original scalar callback.
			if (octets && m_cache.m_chords.requested() && m_cache.exactZones() &&
				!m_cache.m_arcs.requested() && !m_cache.m_wave) {
				int chordBin;
				PathfindRayChords::Row *row = m_cache.m_chords.begin(x, y, endX, endY,
					m_cache.m_width, m_cache.stride(), period, minor, chordBin);
				if (row) {
					PathfindLineAdmissionCache::SpanCounts *stats = m_cache.m_spanCounts;
					if (stats) ++stats->chordRays;
					for (int edge = 0; edge < 3 && first <= period; ++edge) {
						if (edge) {
							const int d = period + 1 - first;
							if (d <= 1 || cost <= 1 || *entry != cost)
								break;
							int reused;
							const int end = PathfindRayChords::endpoint(*row, chordBin, d,
								&m_cache.cursor(endX, endY), majorStep, minorStep, reused);
							if (end == d)
								break;
							if (stats) {
								stats->chordLearned += d - end - reused;
								stats->chordReused += reused;
							}
							// The live first step and any rekey have already run.
							// A proven prefix followed by a cold rejection cannot
							// allocate, clear an ally flag, or change the frontier.
							if (!std::is_same<Reject, NoTerminal>::value && m_cache.m_routeTerminal && end > 1) {
								if (stats) ++stats->stopProbes;
								if (terminalAt(end - 1, chordBin, endX, endY, ax, ay, bx, by, reject)) {
									if (stats) {
										++stats->stopRays;
										stats->stopSkipped += d - end;
										stats->stopLearned += d - end - reused;
									}
									return 1;
								}
							}
							// At shell end, the remaining minor distance is
							// lower or lower+1. Only one restores the exact
							// phase initial + k*period - end*minor in [0,period).
							const int lower = ((2*end - 1) * chordBin + 511) >> 10;
							const int phase = initial + lower * period - end * minor;
							const int carry = phase < 0;
							num = phase + carry * period;
							const int used = minor - lower - carry - minorCount;
							minorCount += used;
							entry += (d - end) * majorStep + used * (minorStep - majorStep);
							cost = *entry;
							first += d - end;
						}
						const bool takeMinor = num >= major;
						num += takeMinor ? -major : minor;
						minorCount += takeMinor;
						entry += takeMinor ? minorStep : majorStep;
						if (!canSkip(*entry, cost, step)) {
							m_cost = cost;
							result = relaxGround(ray, first - minorCount, minorCount, takeMinor, *entry);
							if (result)
								return result;
							cost = m_cost;
						}
						++first;
					}
				}
			}
			int bin = 0;
			const bool tryArcs = octets && m_cache.m_arcs.requested() && m_cache.exactZones();
			PathfindRayArcs::Row *arc = tryArcs ?
				m_cache.m_arcs.begin(x, y, endX, endY, m_cache.m_width, m_cache.stride(), major, minor, bin) : NULL;
			// Separate rays normally excluded by angle from rays whose
			// first edge lies beyond the mask. The two groups can overlap.
			bool edgeAngle = false, longRay = false;
			if (tryArcs && m_cache.m_spanCounts) {
				if (arc) ++m_cache.m_spanCounts->arcRays;
				edgeAngle = period > PathfindRayArcs::Inner + 8 &&
					x > 0 && y > 0 && x + 1 < m_cache.m_width && y + 1 < m_cache.stride() &&
					(bin < PathfindRayArcs::First || bin > PathfindRayArcs::Last);
				longRay = period > PathfindRayArcs::Limit + 1;
				if (edgeAngle) ++m_cache.m_spanCounts->edgeRays;
				if (longRay) ++m_cache.m_spanCounts->longRays;
			}
			const bool arcStops = !std::is_same<RejectArc, NoTerminal>::value && arc && m_cache.m_arcStops;
			unsigned char *suffix = arcStops ? m_cache.m_arcs.suffix(arc) : NULL;
			if (arc && period <= PathfindRayArcs::Limit + 1) {
				// The first edge often admits a new cell. The first edge after
				// a proven run often stops the ray. Visit both before building
				// either packet. A suffix may leave only the goal edge.
				for (int edge = 0; edge < 2; ++edge) {
					if (edge && cost > 1 && *entry == cost)
						PathfindRayOctet::advancePrefix(*arc, bin, &m_cache.cursor(endX, endY),
							period, minor, majorStep, minorStep, first, entry, num, minorCount, cost, m_cache.m_spanCounts, suffix);
					const bool takeMinor = num >= major;
					num += takeMinor ? -major : minor;
					minorCount += takeMinor;
					entry += takeMinor ? minorStep : majorStep;
					if (!canSkip(*entry, cost, step)) {
						m_cost = cost;
						result = arcStops && edge && first < period && !*entry &&
							stopsOnArc(ray, first - minorCount, minorCount, takeMinor, rejectArc) ?
							1 : relaxGround(ray, first - minorCount, minorCount, takeMinor, *entry);
						if (result) {
							m_cache.m_spans.observed(first - 1);
							return result;
						}
						cost = m_cost;
					}
					++first;
				}
			}
			PathfindRayOctet packet;
			if (octets) {
				// Reuse just the parallel offset setup, also for rays outside
				// the arc bins. Traversal still uses the ordinary packet.
				if (tryArcs && PathfindRayOctet::fitsWave(period, m_cache.stride(), step))
					packet.prepareWave(major, minor, majorStep, minorStep);
				else
					packet.prepare(major, minor, majorStep, minorStep);
			}
#endif
			const PathfindRayBlock block(major, minor, majorStep, minorStep);
			// Align on remaining distance, so different ray origins share
			// the same certificates. Precompute division once per long ray.
			const int low = spans ? span * minor / period : 0;
			const int residue = span * minor - low * period;
			int boundary = spans ? 1 + period % span : period + 1;
			while (first <= period) {
				if (first == boundary) {
					if (period + 1 - first < 2 * span) {
						boundary = period + 1;
					} else {
						boundary += span;
						if (m_cache.m_spans.accepts(m_cache.m_entries, entry, cost)) {
							if (m_cache.m_spanCounts) ++m_cache.m_spanCounts->hits;
#ifdef RTS_TEST_PATH_SPAN_RESULT
							RTS_TEST_PATH_SPAN_RESULT(entry - m_cache.m_entries, true);
#endif
							num += residue;
							const int carry = num >= period;
							num -= carry * period;
							const int count = low + carry;
							minorCount += count;
							entry += (span - count) * majorStep + count * minorStep;
							cost = *entry;
							first += span;
							continue;
						}
						if (m_cache.m_spanCounts) ++m_cache.m_spanCounts->misses;
#ifdef RTS_TEST_PATH_SPAN_RESULT
						RTS_TEST_PATH_SPAN_RESULT(entry - m_cache.m_entries, false);
#endif
					}
				}
				int replay = 4;
#if defined(_MSC_VER) && defined(_M_X64)
				if (octets && first + 7 < boundary) {
					unsigned complete;
					if (arc) {
						complete = packet.advanceArcs(*arc, bin, &m_cache.cursor(endX, endY), minor,
							majorStep, minorStep, first, entry, num, minorCount, cost, m_cache.m_spanCounts, arcStops, suffix);
					} else {
						const int begin = first;
						while (first + 7 < boundary && packet.advance(entry, num, minorCount, cost))
							first += 8;
						complete = static_cast<unsigned>(first - begin) / 8;
					}
					// A rejected group may contain live callbacks. Re-read it
					// once in order instead of proving both halves again.
					if (first + 7 < boundary)
						replay = 8;
					if (m_cache.m_spanCounts) {
						m_cache.m_spanCounts->octets += complete;
						if (replay == 8) ++m_cache.m_spanCounts->rejectedOctets;
						if (edgeAngle) {
							m_cache.m_spanCounts->edgeOctets += complete;
							m_cache.m_spanCounts->edgeMisses += replay == 8;
						}
						if (longRay) {
							m_cache.m_spanCounts->longOctets += complete;
							m_cache.m_spanCounts->longMisses += replay == 8;
						}
					}
				}
#endif
				if (replay == 4) {
					while (first + 3 < boundary && block.advance(entry, num, minorCount, cost, step))
						first += 4;
				}
				if (first == boundary)
					continue;
				const int stop = first + replay < boundary ? first + replay : boundary;
				for (; first < stop; ++first) {
					const bool takeMinor = num >= major;
					num += takeMinor ? -major : minor;
					minorCount += takeMinor;
					entry += takeMinor ? minorStep : majorStep;
					if (!canSkip(*entry, cost, step)) {
						m_cost = cost;
#if defined(_MSC_VER) && defined(_M_X64)
						if (arcStops && first > 1 && first < period && !*entry &&
							stopsOnArc(ray, first - minorCount, minorCount, takeMinor, rejectArc))
							result = 1;
						else
#endif
							result = relaxGround(ray, first - minorCount, minorCount, takeMinor, *entry);
						if (result) {
							m_cache.m_spans.observed(first - 1);
							return result;
						}
						cost = m_cost;
					}
				}
			}
			m_cache.m_spans.observed(period);
		}
		for (int i = first; i <= major + minor; ++i) {
			const bool takeMinor = num >= major;
			num += takeMinor ? -major : minor;
			minorCount += takeMinor;
			entry += takeMinor ? minorStep : majorStep;
			if (!canSkip(*entry, cost, step)) {
				m_cost = cost;
				result = relaxGround(ray, i - minorCount, minorCount, takeMinor, *entry);
				if (result)
					return result;
				cost = m_cost;
			}
		}
		m_cost = cost;

		// After the exact major + minor steps, the numerator is back at
		// initial. Preserve the zero-length case, where the loop tries y+1.
		if (initial >= major) {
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

#if defined(_MSC_VER) && defined(_M_X64)
	// Only the actual next cold target is eligible. A different projection
	// in the same slope bin can require a live admission or rekey. Never
	// retain a denial, even on a warm interval or a failed allocation.
	template<class RejectArc>
	__forceinline bool stopsOnArc(const GroundRay &ray, int majorCount, int minorCount,
		bool minorStep, RejectArc &reject)
	{
		const int x = ray.x + majorCount * ray.ax + minorCount * ray.bx;
		const int y = ray.y + majorCount * ray.ay + minorCount * ray.by;
		const int fromX = x - (minorStep ? ray.bx : ray.ax);
		const int fromY = y - (minorStep ? ray.by : ray.ay);
		typedef PathfindLineAdmissionCache Cache;
		const Cache::ArcStop reason = reject(&ray.map[fromX][fromY], &ray.map[x][y], x, y);
		if (Cache::SpanCounts *stats = m_cache.m_spanCounts) {
			++stats->arcStopProbes;
			switch (reason) {
				case Cache::ArcTerrain: ++stats->arcStopTerrain; break;
				case Cache::ArcPinched: ++stats->arcStopPinched; break;
				case Cache::ArcLogical: ++stats->arcStopLogical; break;
				case Cache::ArcBlocked: ++stats->arcStopBlocked; break;
				case Cache::ArcAlly: ++stats->arcStopAlly; break;
				default: break;
			}
		}
		return reason != Cache::ArcContinue;
	}

	// The addresses in a packet depend only on the line geometry. A
	// failed proof commits its valid prefix. From that point on, read
	// through the original cache for each visit, even when the previous
	// callback changed a later cell in this same packet.
	template<int YStep>
	__declspec(noinline)
	int walkWave(const GroundRay &ray, unsigned short *entry, int major, int minor,
		int majorStep, int minorStep, int num, unsigned &cost)
	{
		PathfindRayOctet packet;
		const __m128i base = packet.prepareWave(major, minor, majorStep, minorStep);
		const __m128i columns = YStep < 0 ? packet.reverseColumns(base) : base;
		const int period = major + minor;
		int first = 1, minorCount = 0;
		PathfindLineAdmissionCache::SpanCounts *stats = m_cache.m_spanCounts;
		if (stats) ++stats->waves;
		while (first + 7 <= period) {
			const int begin = first;
			__m128i carry, index;
			unsigned faults;
			do {
				unsigned last;
				faults = YStep ? packet.probeColumns<YStep>(entry, num, cost, columns,
					minorStep - majorStep, carry, index, last) : packet.probe(entry, num, cost, carry, index, last);
				if (faults)
					break;
				const int previous = minorCount;
				packet.advancePhase(num, minorCount);
				entry += YStep ? 8 * YStep + (minorCount - previous) * (minorStep - YStep) :
					_mm_extract_epi16(index, 7) - 32768;
				cost = last;
				first += 8;
			} while (first + 7 <= period);
			if (stats) {
				const unsigned complete = static_cast<unsigned>(first - begin) / 8;
				stats->octets += complete;
				if (YStep) stats->columnPackets += complete + (faults != 0);
			}
			if (!faults)
				break;

			const int prefix = PathfindRayOctet::prefixLength<YStep>(faults);
			if (stats) {
				++stats->rejectedOctets;
				stats->prefixSteps += prefix;
			}
			// carry is 0 or -1. The true count includes that extra
			// minor-axis step. Keep no speculative cost after a callback.
			short offset[8], count[8];
			_mm_storeu_si128(reinterpret_cast<__m128i *>(offset),
				_mm_xor_si128(index, _mm_set1_epi16(-32768)));
			_mm_storeu_si128(reinterpret_cast<__m128i *>(count), _mm_sub_epi16(base, carry));
			if (prefix)
				cost = entry[offset[prefix - 1]];
			for (int j = prefix; j < 8; ++j) {
				unsigned short &current = entry[offset[j]];
				if (j != prefix && canSkip(current, cost, 5))
					continue;
				const int used = minorCount + count[j];
				const bool takeMinor = count[j] != (j ? count[j-1] : 0);
				m_cost = cost;
				const int result = relaxGround(ray, first + j - used, used, takeMinor, current);
				if (result)
					return result;
				cost = m_cost;
			}
			packet.advancePhase(num, minorCount);
			entry += offset[7];
			first += 8;
		}
		for (; first <= period; ++first) {
			const bool takeMinor = num >= major;
			num += takeMinor ? -major : minor;
			minorCount += takeMinor;
			entry += takeMinor ? minorStep : majorStep;
			if (!canSkip(*entry, cost, 5)) {
				m_cost = cost;
				const int result = relaxGround(ray, first - minorCount, minorCount, takeMinor, *entry);
				if (result)
					return result;
				cost = m_cost;
			}
		}
		return 0;
	}
#endif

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
#if defined(_WIN64)
			if (entry > 1 && entry != m_cost) {
#if defined(_MSC_VER) && defined(_M_X64)
				if (m_cache.accel() && m_cost > 1 && m_cost < entry &&
					m_cache.m_arcs.preservesDecrease(x, y, m_cache.stride(), &entry, m_cost)) {
					m_cache.m_spans.invalidate(x, y);
					m_cache.m_chords.invalidate(x, y);
					if (m_cache.m_spanCounts) ++m_cache.m_spanCounts->accelPreserved;
				} else
#endif
					m_cache.invalidateProofs(x, y);
			}
#endif
			entry = static_cast<unsigned short>(m_cost > 1 ? m_cost : 1);
#if defined(_WIN64)
			// Successful ground relaxations either found a live listed
			// cell or finished inserting one, including wrapped costs.
			if (m_cache.blockRays() && m_cache.ground())
				m_cache.ground()[x * m_cache.stride() + y] |= PathfindLineAdmissionCache::Listed;
#endif
		}
		return result;
	}

	PathfindLineAdmissionCache &m_cache;
	Callback m_callback;
	unsigned int m_cost;
	unsigned int m_step;
};
