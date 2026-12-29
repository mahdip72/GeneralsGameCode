#pragma once

#include <cstdlib>
#if defined(_MSC_VER) && _MSC_VER >= 1400
#include <intrin.h>
#endif

class PathfindCell;
#if defined(_WIN64) || defined(RTS_TEST_PATH_BUCKETS)
#define RTS_HAVE_PATH_BUCKETS
class PathfindCellInfo;
#endif

// Normally the intrusive list is authoritative. In fixed mode, index the last
// listed cell at every occupied 16-bit total cost. Higher masks let us skip
// missing costs without walking cells or scanning a large range of words.
class PathfindOpenDirectory
{
public:
	PathfindOpenDirectory() : m_index(NULL)
#ifdef RTS_HAVE_PATH_BUCKETS
		, m_storage(NULL), m_buckets(NULL)
#endif
	{}
	~PathfindOpenDirectory()
	{
#if !defined(MEMORYPOOL_OVERRIDE_MALLOC)
		std::free(m_index);
#ifdef RTS_HAVE_PATH_BUCKETS
		std::free(m_storage);
#endif
#endif
	}

	// Called only on fixed insertion into an empty list. Reuse the allocation
	// across searches. On failure, stay on the original sort until empty again.
	void begin()
	{
#if !defined(MEMORYPOOL_OVERRIDE_MALLOC) && (!defined(_MSC_VER) || _MSC_VER >= 1300)
		if (!m_index)
			m_index = static_cast<Index *>(std::malloc(sizeof(Index)));
#endif
		reset();
	}

	bool enabled() const { return m_index != NULL; }

	void reset()
	{
#ifdef RTS_HAVE_PATH_BUCKETS
		// Forced resets abandon the entire list. Drop pointers without
		// following links into records which may already have been freed.
		if (m_buckets) {
			while (m_index->groups) {
				const unsigned key = firstKey();
				m_buckets[key].first = m_buckets[key].last = NULL;
				vacate(key);
			}
			m_buckets = NULL;
		}
#endif
		// A clear parent bit makes its entire subtree inaccessible, including
		// stale cell addresses. Record initializes a child before publishing it.
		if (m_index)
			m_index->groups = 0;
	}

	PathfindCell *predecessor(unsigned short cost) const
	{
#ifdef RTS_HAVE_PATH_BUCKETS
		if (m_buckets)
			return NULL; // The temporary queue shares masks, not predecessor links.
#endif
		if (!m_index)
			return NULL;
		const unsigned key = findKey(cost);
		return key == noKey ? NULL : m_index->last[key];
	}

	void record(unsigned short cost, PathfindCell *cell)
	{
		if (!m_index)
			return;

		occupy(cost);
		m_index->last[cost] = cell;
	}

	void remove(PathfindCell *cell, PathfindCell *previous, unsigned previousCost, unsigned nextCost)
	{
		if (!m_index || !nextCost)
			return;

		// Relaxation can change the cell's cost BEFORE unlinking it. If it
		// ended a tie, its old key is the largest key strictly below the
		// successor's (or the maximum key for the tail). Otherwise the
		// directory points at another cell and needs no change.
		const unsigned key = findKey(nextCost - 1);
		if (key == noKey || m_index->last[key] != cell)
			return;
		if (previous && previousCost == key) {
			m_index->last[key] = previous;
			return;
		}

		vacate(key);
	}

	enum { noKey = 65536 };

private:
	void occupy(unsigned cost)
	{
		const unsigned block = cost >> 6;
		const unsigned group = block >> 6;
		const Word groupBit = bit(group);
		const Word blockBit = bit(block);
		if (!(m_index->groups & groupBit)) {
			m_index->blocks[group] = 0;
			m_index->groups |= groupBit;
		}
		if (!(m_index->blocks[group] & blockBit)) {
			m_index->costs[block] = 0;
			m_index->blocks[group] |= blockBit;
		}
		m_index->costs[block] |= bit(cost);
	}

	void vacate(unsigned key)
	{
		const unsigned block = key >> 6;
		const unsigned group = block >> 6;
		m_index->costs[block] &= ~bit(key);
		if (!m_index->costs[block]) {
			m_index->blocks[group] &= ~bit(block);
			if (!m_index->blocks[group])
				m_index->groups &= ~bit(group);
		}
	}

	PathfindOpenDirectory(const PathfindOpenDirectory &);
	PathfindOpenDirectory &operator=(const PathfindOpenDirectory &);

#if defined(_MSC_VER)
	typedef unsigned __int64 Word;
#else
	typedef unsigned long long Word;
#endif
	struct Index
	{
		Word groups;       // one bit per 4096 costs
		Word blocks[16];   // one bit per 64 costs
		Word costs[1024];  // one bit per cost
		PathfindCell *last[noKey];
	};
	Index *m_index;

#ifdef RTS_HAVE_PATH_BUCKETS
	friend class PathfindCell;
	friend class PathfindCellList;
	struct Bucket
	{
		PathfindCellInfo *first, *last;
	};
	Bucket *m_storage, *m_buckets;

	// Ordinary fixed searches can borrow the existing masks after their
	// first long prefix. Storage is only allocated on the first migration.
	// Empty slots are always cleared during removal, flattening and reset.
	bool activateBuckets()
	{
#if !defined(MEMORYPOOL_OVERRIDE_MALLOC)
		if (!m_index || m_buckets)
			return false;
		if (!m_storage)
			m_storage = static_cast<Bucket *>(std::calloc(noKey, sizeof(Bucket)));
		if (!m_storage)
			return false;
		m_buckets = m_storage;
		m_index->groups = 0;
		return true;
#else
		return false;
#endif
	}

	static unsigned lowest(Word mask)
	{
#if defined(_MSC_VER) && defined(_M_X64)
		unsigned long position;
		_BitScanForward64(&position, mask);
		return position;
#elif defined(__GNUC__) || defined(__clang__)
		return __builtin_ctzll(mask);
#else
		unsigned position = 0;
		while (!(mask & 1)) { mask >>= 1; ++position; }
		return position;
#endif
	}

	// Caller guarantees nonempty. Only deleting the last member of
	// the minimum bucket requires a new minimum.
	unsigned firstKey() const
	{
		const unsigned group = lowest(m_index->groups);
		const unsigned block = (group << 6) + lowest(m_index->blocks[group]);
		return (block << 6) + lowest(m_index->costs[block]);
	}

	// Called just after vacating the minimum. No lower key can remain,
	// so an occupied bit in this word beats every other word.
	unsigned afterMinimum(unsigned key) const
	{
		const Word rest = m_index->costs[key >> 6];
		if (rest)
			return (key & ~63u) + lowest(rest);
		return m_index->groups ? firstKey() : static_cast<unsigned>(noKey);
	}
#endif

	static Word bit(unsigned index) { return Word(1) << (index & 63); }

	// Caller guarantees a nonzero mask.
	static unsigned highest(Word mask)
	{
#if defined(_MSC_VER) && _MSC_VER >= 1400 && defined(_M_X64)
		unsigned long position;
		_BitScanReverse64(&position, mask);
		return position;
#elif defined(_MSC_VER) && _MSC_VER >= 1400 && defined(_M_IX86)
		unsigned long position;
		const unsigned long upper = static_cast<unsigned long>(mask >> 32);
		_BitScanReverse(&position, upper ? upper : static_cast<unsigned long>(mask));
		return position + (upper ? 32 : 0);
#elif defined(__GNUC__) || defined(__clang__)
		return 63u - __builtin_clzll(mask);
#else
		unsigned position = 0;
		while (mask >>= 1)
			++position;
		return position;
#endif
	}

	unsigned findKey(unsigned cost) const
	{
		unsigned block = cost >> 6;
		unsigned group = block >> 6;
		const Word groupBit = bit(group);
		if (m_index->groups & groupBit) {
			const Word blocks = m_index->blocks[group];
			const Word blockBit = bit(block);
			if (blocks & blockBit) {
				const Word costBit = bit(cost);
				const Word match = m_index->costs[block] & (costBit | (costBit - 1));
				if (match)
					return (block << 6) + highest(match);
			}
			const Word earlierBlocks = blocks & (blockBit - 1);
			if (earlierBlocks) {
				block = (group << 6) + highest(earlierBlocks);
				return (block << 6) + highest(m_index->costs[block]);
			}
		}
		const Word earlierGroups = m_index->groups & (groupBit - 1);
		if (!earlierGroups)
			return noKey;
		group = highest(earlierGroups);
		block = (group << 6) + highest(m_index->blocks[group]);
		return (block << 6) + highest(m_index->costs[block]);
	}
};
