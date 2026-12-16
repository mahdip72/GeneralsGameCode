#pragma once

#include <cstdlib>
#if defined(_MSC_VER) && _MSC_VER >= 1400
#include <intrin.h>
#endif

class PathfindCell;

// The intrusive list remains authoritative. In fixed mode, index the last
// listed cell at every occupied 16-bit total cost. Higher masks let us skip
// missing costs without walking cells or scanning a large range of words.
class PathfindOpenDirectory
{
public:
	PathfindOpenDirectory() : m_index(NULL) {}
	~PathfindOpenDirectory()
	{
#if !defined(MEMORYPOOL_OVERRIDE_MALLOC)
		std::free(m_index);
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
		// A clear parent bit makes its entire subtree inaccessible, including
		// stale cell addresses. Record initializes a child before publishing it.
		if (m_index)
			m_index->groups = 0;
	}

	PathfindCell *predecessor(unsigned short cost) const
	{
		if (!m_index)
			return NULL;
		const unsigned key = findKey(cost);
		return key == noKey ? NULL : m_index->last[key];
	}

	void record(unsigned short cost, PathfindCell *cell)
	{
		if (!m_index)
			return;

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

		const unsigned block = key >> 6;
		const unsigned group = block >> 6;
		m_index->costs[block] &= ~bit(key);
		if (!m_index->costs[block]) {
			m_index->blocks[group] &= ~bit(block);
			if (!m_index->blocks[group])
				m_index->groups &= ~bit(group);
		}
	}

	enum { noKey = 65536 };

private:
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
