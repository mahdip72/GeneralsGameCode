/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2025 Electronic Arts Inc.
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "WWMath/vector2.h"
#include "WWMath/vector3.h"
#include <memory>
#include <new>
#include <stdint.h>
#include <string.h>
#include <xmmintrin.h>

namespace rts
{
namespace render
{
struct SkinInputs
{
	const Vector3 *Positions;
	const Vector3 *Normals;
	const unsigned short *Links;
	const Vector2 *UV0;
	const Vector2 *UV1;
	const unsigned *Diffuse;
};

// Owner-thread cache of the serial skin writer's completed XYZNDUV2 bytes.
// The mesh address selects a slot only. No mesh, asset or output pointer is
// retained. A hit needs both the exact published hierarchy result and every
// input byte, since even shared source buffers have writable accessors.
template<unsigned Capacity = 16 * 1024 * 1024>
class NativeSkinReuse
{
public:
	enum Decision { Bypass, Capture, Restored };

	Decision Probe(const void *mesh, unsigned long long pose, int count, const SkinInputs &src, void *dst)
	{
		if (!pose || count <= 0 || count >= 1024 || !src.Positions || !src.Normals || !src.Links)
			return Bypass;
		const unsigned mode = _mm_getcsr() & ~_MM_EXCEPT_MASK;
		if ((mode & _MM_MASK_MASK) != _MM_MASK_MASK) return Bypass;
		Entry &entry = Slot(mesh);
		// Continuously moving meshes pay no snapshot traffic. Admit after
		// one repeat and keep recording for four changed poses, so the
		// second render of a logic tick can hit on subsequent ticks.
		if (entry.Pose != pose) {
			entry.Pose = pose;
			entry.Count = 0;
			if (!entry.Warm) return Bypass;
			--entry.Warm;
		} else {
			entry.Warm = 4;
		}
		if (entry.Count != count || entry.Mode != mode || entry.Mask != Mask(src) ||
			Head - entry.Start > Capacity)
			return Capture;

		const unsigned char *cursor = Storage.get() + entry.Start % Capacity;
		if (!Matches(cursor, src.Positions, count) || !Matches(cursor, src.Normals, count) ||
			!Matches(cursor, src.Links, count) || !Matches(cursor, src.UV0, count) ||
			!Matches(cursor, src.UV1, count) || !Matches(cursor, src.Diffuse, count))
			return Capture;
		memcpy(dst, cursor, count * PackedSize);
		return Restored;
	}

	void Store(const void *mesh, unsigned long long pose, int count, const SkinInputs &src, const void *packed)
	{
		Entry &entry = Slot(mesh);
		if (entry.Pose != pose || !pose || count <= 0 || count >= 1024 ||
			!src.Positions || !src.Normals || !src.Links) return;
		const unsigned bytes = count * (2 * sizeof(Vector3) + sizeof(unsigned short) + PackedSize +
			(src.UV0 ? sizeof(Vector2) : 0) + (src.UV1 ? sizeof(Vector2) : 0) +
			(src.Diffuse ? sizeof(unsigned) : 0));
		if (bytes > Capacity) return;
		if (!Storage) {
			Storage.reset(new(std::nothrow) unsigned char[Capacity]);
			if (!Storage) return;
		}
		// Absolute offsets make every overlapped record expire, including
		// the skipped suffix at wrap. Reset before the serial could overflow.
		if (Head >= (1ull << 63)) {
			memset(Entries, 0, sizeof(Entries));
			Head = 0;
		}
		const unsigned remaining = Capacity - static_cast<unsigned>(Head % Capacity);
		if (remaining < bytes) Head += remaining;
		unsigned char *cursor = Storage.get() + Head % Capacity;
		Copy(cursor, src.Positions, count);
		Copy(cursor, src.Normals, count);
		Copy(cursor, src.Links, count);
		Copy(cursor, src.UV0, count);
		Copy(cursor, src.UV1, count);
		Copy(cursor, src.Diffuse, count);
		memcpy(cursor, packed, count * PackedSize);
		entry.Start = Head;
		entry.Pose = pose;
		entry.Count = count;
		entry.Mask = Mask(src);
		entry.Mode = _mm_getcsr() & ~_MM_EXCEPT_MASK;
		Head += bytes;
	}

	void Clear()
	{
		Storage.reset();
		memset(Entries, 0, sizeof(Entries));
		Head = 0;
	}

	static constexpr unsigned PackedSize = 44;

private:
	struct Entry
	{
		unsigned long long Pose;
		unsigned long long Start;
		int Count;
		unsigned Mode;
		unsigned Mask;
		unsigned Warm;
	};
	Entry Entries[2048] = {};
	std::unique_ptr<unsigned char[]> Storage;
	unsigned long long Head = 0;

	Entry &Slot(const void *mesh)
	{
		const uintptr_t address = reinterpret_cast<uintptr_t>(mesh);
		return Entries[((address >> 4) ^ (address >> 15) ^ (address >> 26)) & 2047];
	}

	static unsigned Mask(const SkinInputs &src)
	{
		return (src.UV0 ? 1u : 0u) | (src.UV1 ? 2u : 0u) | (src.Diffuse ? 4u : 0u);
	}

	template<class T>
	static bool Matches(const unsigned char *&cursor, const T *src, int count)
	{
		if (!src) return true;
		if (memcmp(cursor, src, count * sizeof(T))) return false;
		cursor += count * sizeof(T);
		return true;
	}

	template<class T>
	static void Copy(unsigned char *&cursor, const T *src, int count)
	{
		if (!src) return;
		memcpy(cursor, src, count * sizeof(T));
		cursor += count * sizeof(T);
	}
};
}
}
