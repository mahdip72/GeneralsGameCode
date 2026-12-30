/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include <emmintrin.h>
#include <typeinfo>

namespace rts::render {

// Links are unsigned 16-bit indices. The caller owns the complete live
// range and must check its allocation length before passing the pointer.
// Neither a large palette nor a short scalar mesh relaxes that contract.
inline bool ValidSkinLinks(const unsigned short *links, int count, int pivots)
{
	if (!links || count <= 0 || pivots <= 0) return false;
	if (pivots >= 65536) return true;
	if (count < 8) {
		for (int i = 0; i < count; ++i)
			if (links[i] >= pivots) return false;
		return true;
	}

	// Saturating unsigned subtraction leaves zero exactly for legal lanes.
	// Keep the final load inside the array, overlapping up to seven links.
	const __m128i limit = _mm_set1_epi16(static_cast<short>(pivots - 1));
	const auto excess = [&](int i) {
		return _mm_subs_epu16(_mm_loadu_si128(reinterpret_cast<const __m128i *>(links + i)), limit);
	};
	const int last = count - 8;
	__m128i a = excess(last), b = _mm_setzero_si128();
	int i = 0;
	for (; i < last - 8; i += 16) {
		a = _mm_or_si128(a, excess(i));
		b = _mm_or_si128(b, excess(i + 8));
	}
	if (i < last) a = _mm_or_si128(a, excess(i));
	const auto valid = _mm_cmpeq_epi8(_mm_or_si128(a, b), _mm_setzero_si128());
	return _mm_movemask_epi8(valid) == 0xffff;
}

// The fresh visible chain retains its meshes through the current page. No
// tree, parent, skin input or hint address is saved for the following visit.
// Warm just the embedded links two entries ahead. Only the immediate next
// entry gets pivot hints, and only through an exact, already published tree.
template<class Hierarchy, class Mesh, class Hint>
inline unsigned WarmNextSkin(Mesh *current, Mesh *tail, Hint hint)
{
#if defined(_CPPRTTI) || defined(__cpp_rtti)
	if (!current || !tail || current == tail) return 0;
	auto *next = current->Peek_Next_Visible_Skin();
	if (!next || next == current) return 0;
	if (next != tail) {
		if (auto *following = next->Peek_Next_Visible_Skin())
			following->Prefetch_Native_Skin();
	}
	if (!next->Is_Attached_Plain_Mesh()) return 0;
	const auto *parent = next->Get_Container();
	if (!parent || typeid(*parent) != typeid(Hierarchy)) return 0;
	// Use the qualified, nonvirtual tree accessor. Never validate a pose,
	// call a specialized getter or read a matrix value speculatively.
	const auto *tree = static_cast<const Hierarchy *>(parent)->Hierarchy::Get_HTree();
	if (!tree || !tree->Skin_Pose_Id()) return 0;
	const int count = tree->Num_Pivots();
	if (count <= 0 || count > 64) return 0;
	for (int i = 0; i < count; ++i) hint(tree->Get_Transform(i));
	return static_cast<unsigned>(count);
#else
	return 0;
#endif
}

}
