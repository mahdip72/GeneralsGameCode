#pragma once

#if defined(_WIN64)
#include <cstdlib>
#include "Lib/NativePerformance.h"
#include <cstring>
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#include <emmintrin.h>
#include <typeinfo>
#if defined(_MSC_VER) && defined(_M_X64)
#include <locale.h>
#endif
#endif

namespace rts { namespace render {

inline bool ParticleSlotsEnabled()
{
	static const bool enabled = [] {
		const char *value = rts::performance::Option("RTS_PARTICLE_SLOTS");
		return value && value[0] == '1' && !value[1];
	}();
	return enabled;
}

// Short texture names can be looked up without obtaining a temporary WW
// string. Do not retain a name, a table slot or a texture across calls. The
// CRT's current locale and the live hash table are authoritative every time.
template<class Table>
inline auto FindParticleTexture(const Table &textures, const char *name, size_t length)
	-> decltype(textures.Get_String(name, 0U))
{
	if (!name || !length || length > 63) return nullptr;
	char lower[256]; // Leave room for a multibyte result from locale mapping.
	unsigned int combined = 0;
	for (size_t i = 0; i < length; ++i)
	{
		lower[i] = name[i];
		combined |= static_cast<unsigned char>(name[i]);
	}
	lower[length] = 0;
	// The original StringClass stores the input length. Use the ordinary
	// path for non-ASCII input and any mapping that might change the length.
	if (combined >= 128 || _strlwr_s(lower, sizeof(lower)) != 0 ||
		std::strlen(lower) != length)
		return nullptr;
	return textures.Get_String(lower, static_cast<unsigned int>(length));
}

#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
// The WW filename hash uses four bytes eight bytes from the end. Guess
// the bucket only to prefetch its first entry while the CRT normalizes the
// real name. Never retain or use the predicted slot as a lookup result.
template<bool folded = false, class Table>
inline auto FindPointTexture(Table &textures, const char *name, size_t length)
	-> decltype(textures.Get_String(name, 0U))
{
	if (!name || length < 8 || length > 63) return nullptr;
	char lower[folded ? 64 : 256];
	__m128i combined = _mm_setzero_si128();
	const auto convert = [&](__m128i bytes) {
		combined = _mm_or_si128(combined, bytes);
		if constexpr (folded)
		{
			const __m128i upper = _mm_and_si128(_mm_cmpgt_epi8(bytes, _mm_set1_epi8('A' - 1)),
				_mm_cmpgt_epi8(_mm_set1_epi8('Z' + 1), bytes));
			return _mm_or_si128(bytes, _mm_and_si128(upper, _mm_set1_epi8(32)));
		}
		return bytes;
	};
	if (length >= 16)
	{
		const auto copy = [&](size_t offset) {
			__m128i block;
			std::memcpy(&block, name + offset, sizeof(block));
			block = convert(block);
			std::memcpy(lower + offset, &block, sizeof(block));
		};
		// Overlap the tail rather than reading through a short allocation.
		for (size_t i = 0; i < length - 16; i += 16) copy(i);
		copy(length - 16);
	}
	else
	{
		__m128i first = _mm_setzero_si128(), last = _mm_setzero_si128();
		std::memcpy(&first, name, 8);
		std::memcpy(&last, name + length - 8, 8);
		first = convert(first);
		last = convert(last);
		std::memcpy(lower, &first, 8);
		std::memcpy(lower + length - 8, &last, 8);
	}
	if (_mm_movemask_epi8(combined)) return nullptr;
	lower[length] = 0;
	if constexpr (folded) return textures.Get_String(lower, static_cast<unsigned>(length));
	const unsigned size = textures.Get_Size();
	const int *heads = textures.Get_Hash();
	auto *entries = textures.Get_Table();
	if (heads && entries && size)
	{
		int suffix;
		std::memcpy(&suffix, name + length - 8, sizeof(suffix));
		const __m128i word = _mm_cvtsi32_si128(suffix);
		const __m128i upper = _mm_and_si128(_mm_cmpgt_epi8(word, _mm_set1_epi8('A' - 1)),
			_mm_cmpgt_epi8(_mm_set1_epi8('Z' + 1), word));
		const unsigned guess = static_cast<unsigned>(_mm_cvtsi128_si32(
			_mm_or_si128(word, _mm_and_si128(upper, _mm_set1_epi8(32)))));
		const unsigned hash = guess + (guess >> 5) + (guess >> 10) + (guess >> 20);
		const unsigned head = static_cast<unsigned>(heads[hash & (size - 1)]);
		if (head < size) _mm_prefetch(reinterpret_cast<const char *>(entries + head), _MM_HINT_T0);
	}
	if (_strlwr_s(lower, sizeof(lower)) || std::strlen(lower) != length) return nullptr;
	return textures.Get_String(lower, static_cast<unsigned>(length));
}

#if defined(_CPPRTTI) || defined(__cpp_rtti)
// Only the exact title manager's default Get_Texture call has this hit
// contract. Its ZHC policy affects creation only. Preserve all overrides,
// creation, unusual names and failed conversions on the virtual path.
template<class Manager>
inline auto TryPointTexture(Manager *assets, const char *name)
	-> decltype(assets->Get_Texture(name))
{
	// A separate RTTI object across module boundaries is a conservative miss.
	if (!assets || !name || &typeid(*assets) != &typeid(Manager)) return nullptr;
	auto *hit = FindPointTexture(assets->Texture_Hash(), name, std::strlen(name));
	if (hit) hit->Add_Ref();
	return hit;
}

// The returned pointer is a live table observation only. Either use the
// matching group's existing ownership or take a reference before any callout.
template<class Manager>
inline auto PeekBatchPointTexture(Manager *assets, const char *name, unsigned long long *folded)
	-> decltype(assets->Get_Texture(name))
{
	if (!assets || !name || &typeid(*assets) != &typeid(Manager)) return nullptr;
	const size_t length = std::strlen(name);
#if defined(_MSC_VER) && defined(_M_X64)
	// The Windows CRT represents LC_CTYPE=C with a null category name.
	// Observe it separately on every call, even for adjacent emitters.
	// Never reuse a table entry, a locale pointer or a texture from a draw.
	const auto *categories = ___lc_locale_name_func();
	if (categories && !categories[LC_CTYPE])
	{
		auto *hit = FindPointTexture<true>(assets->Texture_Hash(), name, length);
		if (hit && folded) ++*folded;
		return hit;
	}
#else
	(void)folded;
#endif
	return FindPointTexture(assets->Texture_Hash(), name, length);
}

template<class Manager>
inline auto TryBatchPointTexture(Manager *assets, const char *name, unsigned long long *folded)
	-> decltype(assets->Get_Texture(name))
{
	auto *hit = PeekBatchPointTexture(assets, name, folded);
	if (hit) hit->Add_Ref();
	return hit;
}
#endif
#endif

} }
#endif
