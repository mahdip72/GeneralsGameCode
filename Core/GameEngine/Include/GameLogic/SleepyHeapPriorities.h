/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2025 Electronic Arts Inc.
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_M_X64) && defined(RTS_ZEROHOUR) && RTS_ZEROHOUR
#include <intrin.h>
#include <emmintrin.h>
#endif

namespace rts
{
// Mirror the top thirteen levels, optionally fourteen for native Zero Hour.
// The pointer vector remains authoritative for order, ownership and lifetime.
// Slots beyond the initialized prefix always use the original module reads.
class SleepyHeapPriorities
{
public:
#if defined(_M_X64) && defined(RTS_ZEROHOUR) && RTS_ZEROHOUR
	enum { Capacity = 8191, ExtendedCapacity = 16383 };
#else
	enum { Capacity = 8191, ExtendedCapacity = Capacity };
#endif

	void invalidate()
	{
		m_count = 0;
		clearPrefix();
	}

	template<class Heap>
	void extend(const Heap &heap, bool extended = false)
	{
		clearPrefix();
		const unsigned limit = extended ? ExtendedCapacity : Capacity;
		const unsigned size = heap.size() < limit ? static_cast<unsigned>(heap.size()) : limit;
		if (m_count > size) m_count = size;
		while (m_count < size)
		{
			m_keys[m_count] = heap[m_count] ? heap[m_count]->friend_getPriority() : ~0U;
			++m_count;
		}
	}

	void set(unsigned index, unsigned priority)
	{
		clearPrefix();
		if (index < m_count) m_keys[index] = priority;
	}

	// A negative answer can only exclude an owner. True still runs all
	// original identity, wake, module and snapshot validation.
	bool mayBeDue(unsigned index, unsigned now, unsigned phase) const
	{
		if (index >= m_count) return true;
		const unsigned key = m_keys[index];
		return (key >> 2) <= now && (key & 3U) == phase;
	}

#if defined(_M_X64) && defined(RTS_ZEROHOUR) && RTS_ZEROHOUR
	// Restrict lookahead to initialized keys still in the live heap. Return
	// the first possible ordinal, leaving every uncached slot to the caller.
	unsigned nextDue(unsigned i, unsigned size, unsigned now, unsigned phase) const
	{
		const unsigned end = m_count < size ? m_count : size;
		if (i >= end) return i;
		// Unpacking leaves 30-bit frames, so a saturated signed compare is exact.
		const __m128i deadline = _mm_set1_epi32(static_cast<int>(now < 0x3fffffffU ? now : 0x3fffffffU));
		const __m128i wanted = _mm_set1_epi32(static_cast<int>(phase));
		for (; end - i >= 4; i += 4)
		{
			const __m128i keys = _mm_loadu_si128(reinterpret_cast<const __m128i *>(m_keys + i));
			const __m128i future = _mm_cmpgt_epi32(_mm_srli_epi32(keys, 2), deadline);
			const __m128i match = _mm_cmpeq_epi32(_mm_and_si128(keys, _mm_set1_epi32(3)), wanted);
			const unsigned mask = _mm_movemask_ps(_mm_castsi128_ps(_mm_andnot_si128(future, match)));
			unsigned long first;
			if (_BitScanForward(&first, mask)) return i + first;
		}
		while (i < end && !mayBeDue(i, now, phase)) ++i;
		return i;
	}
#endif

	// Hint only. A callback can change the heap before the next wake.
	// Never use an unmirrored or popped child, even for prefetch.
	unsigned dueChildHint(unsigned size, unsigned now) const
	{
		if (size < 3 || m_count < 3) return 0;
		const unsigned child = m_keys[2] < m_keys[1] ? 2u : 1u;
		return (m_keys[child] >> 2) <= now ? child : 0;
	}

	template<class Heap>
	int siftDown(Heap &heap, int i)
	{
		return sift<false>(heap, i);
	}

	// Called after the callback. Its module need no longer be the root.
	template<class Heap>
	int siftWakeRoot(Heap &heap)
	{
		return sift<true>(heap, 0);
	}

#if defined(_M_X64) && !defined(_M_ARM64EC) && defined(RTS_ZEROHOUR) && RTS_ZEROHOUR
	template<class Heap>
	int siftPrefixRoot(Heap &heap, bool &reused)
	{
		reused = false;
		return sift<false, true>(heap, 0, &reused);
	}
#endif

private:
	void clearPrefix()
	{
#if defined(_M_X64) && !defined(_M_ARM64EC) && defined(RTS_ZEROHOUR) && RTS_ZEROHOUR
		m_prefixEnd = 0;
#endif
	}

	struct Choice { int index; unsigned priority; };
	struct Pair { Choice child, grandchild; };

	Pair winners(int parent) const
	{
		const int left = 2 * parent + 1;
		const int first = 2 * left + 1;
		const Choice child = better(left);
		const Choice a = better(first);
		const Choice b = better(first + 2);
		// Only the winning index feeds the next pair of levels.
		return { child, { child.index == left ? a.index : b.index,
			child.index == left ? a.priority : b.priority } };
	}

	template<bool WakeRoot, bool Prefix = false, class Heap>
	int sift(Heap &heap, int i, bool *reused = nullptr)
	{
		static_assert(!WakeRoot || !Prefix, "Root descent strategies are mutually exclusive");
		const int size = static_cast<int>(heap.size());
		// Heap reconstruction includes index zero for the empty heap.
		if (i >= size) return i;
		const int start = i;
		auto moving = heap[i];
		const unsigned priority = moving->friend_getPriority();
		// A parent has two mirrored children iff 2*i + 2 < paired.
		// Split the descent once. Below this prefix no later child can
		// re-enter it. A promoted child also proves its parent is cached.
		const int paired = static_cast<int>(m_count) < size ? static_cast<int>(m_count) : size;
		const int cachedParents = (paired - 1) / 2;
		const auto promote = [&](Choice child) {
			auto best = heap[child.index];
			heap[i] = best;
			m_keys[i] = child.priority;
			best->friend_setIndexInLogic(i);
			i = child.index;
		};
#if defined(_M_X64) && !defined(_M_ARM64EC) && defined(RTS_ZEROHOUR) && RTS_ZEROHOUR
		// Only the ordinal survives an update. A tail pop can shrink the
		// live heap without a key write, so require all four sibling pairs.
		int previous = 0;
		if (Prefix && paired >= 31 && m_prefixEnd != 0)
		{
			const unsigned key = m_keys[m_prefixEnd];
			if (priority > key)
			{
				previous = m_prefixEnd;
				const int path = previous + 1;
				promote({ (path >> 3) - 1, key });
				promote({ (path >> 2) - 1, key });
				promote({ (path >> 1) - 1, key });
				promote({ previous, key });
				*reused = true;
			}
		}
#else
		(void)reused;
#endif
		// Eight descents from the root fit entirely in slots [0,510].
		// Size and mirror coverage can both change in an update. Read
		// neither a pointer nor a live key below a possible stop.
		if (WakeRoot && paired >= 511)
		{
			const auto later = [](unsigned a, unsigned b) { return a > b ? a : b; };
			for (int block = 0; block != 2; ++block)
			{
				const Pair top = winners(i);
				const Pair bottom = winners(top.grandchild.index);
				// Check all four keys, even during reconstruction or if a
				// callback moved the owner. Equality stops the normal sift.
				const unsigned limit = later(later(top.child.priority, top.grandchild.priority),
					later(bottom.child.priority, bottom.grandchild.priority));
				if (priority <= limit) break;
				promote(top.child);
				promote(top.grandchild);
				promote(bottom.child);
				promote(bottom.grandchild);
			}
		}
		// Both children are cached parents iff 4*i+6 < paired. Derive
		// the bound first so even a large live index is never quadrupled.
		// Compute both pairs from i so their loads do not depend on which
		// child wins. Direct promotion writes only the parent's slot and
		// the promoted module's index. Grandchild keys cannot change here.
		const int cachedGrandparents = (cachedParents - 1) / 2;
		while (i < cachedParents)
		{
			const int left = 2 * i + 1;
			const Choice child = better(left);
			if (priority <= child.priority) break;
			if (i >= cachedGrandparents)
			{
				promote(child);
				continue;
			}
			const int first = 2 * left + 1;
			const Choice underLeft = better(first);
			const Choice underRight = better(first + 2);
			const Choice next = child.index == left ? underLeft : underRight;
			promote(child);
			// Equality must stop here, before touching the grandchild module.
			if (priority <= next.priority) break;
			promote(next);
		}
		// This also handles a lone left child or a partially mirrored pair.
		if (i >= cachedParents)
		{
			while (i < size / 2)
			{
				int child = 2 * i + 1;
				unsigned bestPriority = heap[child]->friend_getPriority();
				if (child + 1 < size)
				{
					const unsigned right = heap[child + 1]->friend_getPriority();
					child += right < bestPriority;
					if (right < bestPriority) bestPriority = right;
				}
				if (priority <= bestPriority) break;
				auto best = heap[child];
				heap[i] = best;
				set(i, bestPriority);
				best->friend_setIndexInLogic(i);
				i = child;
			}
		}
		// Every ordinary sift and external key change clears the old path.
		set(i, priority);
#if defined(_M_X64) && !defined(_M_ARM64EC) && defined(RTS_ZEROHOUR) && RTS_ZEROHOUR
		if (Prefix && paired >= 31 && i >= 31)
		{
			// Five promotions of the same packed key leave the first four
			// winning child keys unchanged. Their siblings did not move, so
			// even right wins and left ties will repeat on the next descent.
			// After reuse only the fifth promotion needs checking.
			const unsigned key = m_keys[0];
			if (previous)
			{
				if (m_keys[previous] == key) m_prefixEnd = previous;
			}
			else
			{
				unsigned long depth;
				_BitScanReverse(&depth, static_cast<unsigned>(i) + 1);
				const int path = (i + 1) >> (depth - 4);
				if (m_keys[(path >> 3) - 1] == key && m_keys[(path >> 2) - 1] == key &&
					m_keys[(path >> 1) - 1] == key && m_keys[path - 1] == key)
					m_prefixEnd = path - 1;
			}
		}
#endif
		if (i != start)
		{
			heap[i] = moving;
			moving->friend_setIndexInLogic(i);
		}
		return i;
	}

	Choice better(int first) const
	{
		const unsigned left = m_keys[first], right = m_keys[first + 1];
		// Strict right selection preserves left ties at both levels.
		return { first + (right < left), right < left ? right : left };
	}

#if defined(_M_X64) && !defined(_M_ARM64EC) && defined(RTS_ZEROHOUR) && RTS_ZEROHOUR
	int m_prefixEnd = 0;
#endif
	unsigned m_count = 0;
	unsigned m_keys[ExtendedCapacity];
};
}
