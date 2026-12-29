/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include <cstdint>
#include <cstring>

namespace rts {

// Owned by the scene producer. No allocations, jobs, callbacks or virtual
// calls inside the borrowed rigid-leaf walk. A learned address is a hash
// key only. No pointer to the scene is ever supplied to the worker.
class ShadowOverlapCapture
{
	using Key = std::uintptr_t;
	struct Hint
	{
		Key key = 0;
		unsigned learned, captured, request;
		unsigned table, offset, faces, controls;
		float previous[12], light[3], floor;
	};
	Hint hints[8192]{};
	unsigned display = 0;
	Hint &Find(Key key) { return hints[(static_cast<unsigned>(key >> 4) * 2654435761u) >> 19]; }

public:
	static constexpr unsigned Capacity = 1024, Groups = 16;
	struct Input
	{
		unsigned table, offset, faces, controls, group;
		float world[12], box[6], light[3], floor;
	};
	Input inputs[Capacity];
	unsigned size = 0, group = 0;
	inline static thread_local ShadowOverlapCapture *collecting = nullptr;

	void Begin(bool discard = false)
	{
		if (!++display || discard) {
			for (auto &hint : hints) hint.key = 0;
			display = 1;
		}
		size = group = 0;
	}

	template<class Matrix, class Vector>
	void Learn(const Matrix &world, const Vector &light, float floor, unsigned table, unsigned offset,
		unsigned faces, unsigned controls)
	{
		static_assert(sizeof(Matrix) == 48 && sizeof(Vector) == 12);
		const Key key = reinterpret_cast<Key>(&world);
		auto &hint = Find(key);
		hint.key = key;
		hint.learned = display;
		hint.captured = 0;
		hint.table = table;
		hint.offset = offset;
		hint.faces = faces;
		hint.controls = controls;
		std::memcpy(hint.previous, &world, sizeof(world));
		std::memcpy(hint.light, &light, sizeof(light));
		hint.floor = floor;
	}

	template<class Matrix, class Box>
	void Capture(const Matrix &world, const Box &box, unsigned controls)
	{
		static_assert(sizeof(Matrix) == 48 && sizeof(Box) == 24);
		if (size == Capacity || group == Groups) return;
		const Key key = reinterpret_cast<Key>(&world);
		auto &hint = Find(key);
		if (hint.key != key || display - hint.learned > 8 || hint.captured == display ||
			hint.controls != controls || !std::memcmp(hint.previous, &world, sizeof(world))) return;
		hint.captured = display;
		hint.request = size;
		auto &in = inputs[size++];
		in.group = group;
		in.table = hint.table;
		in.offset = hint.offset;
		in.faces = hint.faces;
		in.controls = controls;
		std::memcpy(in.world, &world, sizeof(world));
		std::memcpy(in.box, &box, sizeof(box));
		std::memcpy(in.light, hint.light, sizeof(in.light));
		in.floor = hint.floor;
	}

	// Revalidate all operands before reading any result. Even a stale hint
	// that collided with recycled memory can only reuse identical arithmetic.
	template<class Matrix, class Box, class Vector>
	const Input *Lookup(const Matrix &world, const Box &box, const Vector &light, float floor, unsigned controls)
	{
		static_assert(sizeof(Matrix) == 48 && sizeof(Box) == 24 && sizeof(Vector) == 12);
		const Key key = reinterpret_cast<Key>(&world);
		const auto &hint = Find(key);
		if (hint.key != key || hint.captured != display) return nullptr;
		const auto &in = inputs[hint.request];
		if (in.group >= group || in.controls != controls || std::memcmp(in.world, &world, sizeof(world)) ||
			std::memcmp(in.box, &box, sizeof(box)) || std::memcmp(in.light, &light, sizeof(light)) ||
			std::memcmp(&in.floor, &floor, sizeof(floor))) return nullptr;
		return &in;
	}
};

} // namespace rts
