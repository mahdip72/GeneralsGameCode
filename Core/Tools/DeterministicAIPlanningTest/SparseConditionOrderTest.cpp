/*
** Command & Conquer Generals Zero Hour(tm)
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#include <algorithm>
#include <bitset>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

// The two production headers only need these aliases and string declarations.
using Int = int;
using UnsignedInt = unsigned;
using UnsignedInt64 = unsigned long long;
using Bool = bool;
using std::min;
class AsciiString {
public:
	void concat(const char *);
	AsciiString &operator=(const char *);
};
#define stricmp _stricmp
#define CPP_11(...) __VA_ARGS__
#undef RTS_DEBUG
#define DEBUG_ASSERTCRASH(condition, args) check(condition, #condition)
static void check(bool ok, const char *message)
{
	if (!ok) {
		std::fprintf(stderr, "%s\n", message);
		std::exit(1);
	}
}
#include "Common/SparseMatchFinder.h"

namespace
{
struct TestTag {};
template<size_t N> using Flags = BitFlags<N, TestTag>;

template<class Mask>
bool scalarLess(const Mask &a, const Mask &b)
{
	for (int i = 0; i < a.size(); ++i)
		if (a.test(i) != b.test(i))
			return b.test(i);
	return false;
}

template<size_t N>
void compare(const Flags<N> &a, const Flags<N> &b)
{
	check(a.precedesByBitIndex(b) == scalarLess(a, b), "flag order changed");
	check(b.precedesByBitIndex(a) == scalarLess(b, a), "reverse order changed");
}

unsigned seed = 1729;
unsigned nextValue()
{
	seed = seed * 1664525u + 1013904223u;
	return seed;
}

template<size_t N>
Flags<N> randomFlags()
{
	Flags<N> bits;
	for (int i = 0; i < bits.size(); ++i)
		bits.set(i, nextValue() >> 31);
	return bits;
}

template<class Mask>
struct Match {
	Mask rows[2];
	int getConditionsYesCount() const { return 2; }
	const Mask &getNthConditionsYes(int index) const { return rows[index]; }
};

template<size_t N>
void testOrderAndMatches()
{
	for (int first = 0; first < int(N); ++first) {
		auto a = randomFlags<N>();
		auto b = a;
		compare(a, b);
		a.set(first, 0);
		b.set(first);
		for (int i = first + 1; i < int(N); ++i) {
			a.set(i);
			b.set(i, 0);
		}
		compare(a, b);
	}
	using Mask = Flags<N>;
	using Row = Match<Mask>;
	std::vector<Row> entries(13);
	for (auto &entry : entries)
		for (auto &flags : entry.rows)
			flags = randomFlags<N>();
	entries.back() = entries.front(); // a tie must still prefer the first entry
	SparseMatchFinder<Row, Mask> finder;
	for (int query = 0; query < 512; ++query) {
		const Mask a = query == 0 ? entries.front().rows[0] : randomFlags<N>();
		compare(a, randomFlags<N>());
		int bestYes = -1, bestExtra = 0;
		const Row *winner = nullptr;
		for (const auto &entry : entries) {
			for (const auto &flags : entry.rows) {
				int yes = 0, extra = 0;
				for (int i = 0; i < int(N); ++i)
					if (flags.test(i)) {
						if (a.test(i)) ++yes;
						else ++extra;
					}
				if (yes > bestYes || (yes == bestYes && extra < bestExtra)) {
					bestYes = yes;
					bestExtra = extra;
					winner = &entry;
				}
			}
		}
		check(finder.findBestInfo(entries, a) == winner, "lookup winner changed");
		check(finder.findBestInfo(entries, a) == winner, "warm lookup winner changed");
		if ((query % 113) == 0)
			finder.clear();
	}
}

// Observe dispatch through the actual private std::map comparator. A legacy
// mask exposing only the scalar operations must continue to instantiate.
struct ScalarMask {
	Flags<8> flags;
	int size() const { return flags.size(); }
	bool test(int i) const { return flags.test(i); }
	int countIntersection(const ScalarMask &b) const { return flags.countIntersection(b.flags); }
	int countInverseIntersection(const ScalarMask &b) const { return flags.countInverseIntersection(b.flags); }
};
static unsigned fastCalls;
struct ObservedMask : ScalarMask {
	bool precedesByBitIndex(const ObservedMask &b) const {
		++fastCalls;
		return flags.precedesByBitIndex(b.flags);
	}
};

template<class Mask>
void testDispatch()
{
	using Row = Match<Mask>;
	std::vector<Row> rows(2);
	rows[0].rows[0].flags.set(0);
	rows[1].rows[0].flags.set(1);
	SparseMatchFinder<Row, Mask, SparseMatchFinderFlags_NoCopy> finder;
	for (int i : {0, 1, 0, 1})
		check(finder.findBestInfo(rows, rows[i].rows[0]) == &rows[i], "dispatch returned wrong row");
}
}

int main(int argc, char **argv)
{
	check(argc == 2, "expected mode");
	const bool enabled = std::strcmp(argv[1], "1") == 0;
	check(rts::UseLogicRows() == enabled, "environment switch");
	testDispatch<ScalarMask>();
	testDispatch<ObservedMask>();
	check((fastCalls != 0) == enabled, "wrong comparator selected");
	for (unsigned i = 0; i < 256; ++i)
		for (unsigned j = 0; j < 256; ++j)
			compare(Flags<8>(i), Flags<8>(j));
	testOrderAndMatches<8>();
	testOrderAndMatches<17>();
	testOrderAndMatches<64>();
	testOrderAndMatches<65>();
	testOrderAndMatches<117>();
	testOrderAndMatches<129>();
	return 0;
}
