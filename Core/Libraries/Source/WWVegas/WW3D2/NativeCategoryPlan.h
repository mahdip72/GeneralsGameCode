/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#include <atomic>

namespace rts::render {

// Only a live polygon on the category owner can issue a range identity.
// Never copy one into another renderer or recycle it after a registration
// or range edit. Zero (including counter exhaustion) cannot prove a hit.
class CategoryRangeRevision
{
	unsigned long long value = 0;
public:
	CategoryRangeRevision() = default;
	CategoryRangeRevision(const CategoryRangeRevision &) {}
	CategoryRangeRevision &operator=(const CategoryRangeRevision &) { Reset(); return *this; }
	void Reset() { value = 0; }
	unsigned long long Get()
	{
		if (value) return value;
		static std::atomic<unsigned long long> next{1};
		auto id = next.load(std::memory_order_relaxed);
		while (id && !next.compare_exchange_weak(id, id + 1, std::memory_order_relaxed)) {}
		return value = id;
	}
};

// One value per stack position. The task page still owns and resolves the
// current leaf and polygon. No material, device binding or address survives.
struct CategoryPlanSlot
{
	unsigned long long revision = 0;
	unsigned short startIndex, triangles, minVertex, vertices;

	template<class Polygon, class Range>
	bool Resolve(Polygon &polygon, Range &range, bool &reused)
	{
		const auto id = polygon.Get_Category_Range_Revision();
		reused = id && revision == id;
		if (reused) {
			range = {startIndex, triangles, minVertex, vertices};
			return true;
		}
		if (polygon.Is_Strip()) return false;
		range = polygon.Get_Rigid_Range();
		*this = {id, range.startIndex, range.triangles, range.minVertex, range.vertices};
		return true;
	}
};
}
#endif
