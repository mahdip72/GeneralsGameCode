/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

namespace rts {

template<class Buffer>
bool ValidShadowCandidate(Buffer *buffer, const unsigned &generation, unsigned expected)
{
	return buffer && generation == expected && buffer->Is_Valid() && generation == expected;
}

// Acquiring a dynamic page can service device callbacks. Keep pages private
// until the entire recovery (including the static pool) has succeeded.
template<class VertexBuffer, class IndexBuffer, unsigned Capacity>
class ShadowStreamPages
{
	VertexBuffer *vb[Capacity] = {};
	IndexBuffer *ib[Capacity] = {};

public:
	ShadowStreamPages() = default;
	ShadowStreamPages(const ShadowStreamPages &) = delete;
	ShadowStreamPages &operator=(const ShadowStreamPages &) = delete;
	~ShadowStreamPages()
	{
		for (unsigned i = 0; i < Capacity; ++i)
		{
			if (ib[i]) ib[i]->Release_Ref();
			if (vb[i]) vb[i]->Release_Ref();
		}
	}

	template<class CreateIB, class CreateVB>
	bool Create(unsigned count, const unsigned &epoch, unsigned expected,
		CreateIB createIB, CreateVB createVB)
	{
		if (!count || count > Capacity || epoch != expected) return false;
		for (unsigned i = 0; i < count; ++i)
		{
			ib[i] = createIB();
			if (!ValidShadowCandidate(ib[i], epoch, expected)) return false;
			vb[i] = createVB();
			if (!ValidShadowCandidate(vb[i], epoch, expected)) return false;
		}
		return true;
	}

	// Either detach all globals before release, or install complete pages.
	void Exchange(VertexBuffer *(&vertices)[Capacity], IndexBuffer *(&indices)[Capacity])
	{
		for (unsigned i = 0; i < Capacity; ++i)
		{
			auto *vertex = vertices[i];
			auto *index = indices[i];
			vertices[i] = vb[i];
			indices[i] = ib[i];
			vb[i] = vertex;
			ib[i] = index;
		}
	}
};

// The shadow pool's slot and page headers survive a device reset. Only
// complete sets of valid wrappers may be attached to those headers.
template<class VertexBuffer, class IndexBuffer, unsigned MaxVB, unsigned MaxIB>
class StaticShadowBuffers
{
	struct Pending
	{
		VertexBuffer *vb[MaxVB] = {};
		IndexBuffer *ib[MaxIB] = {};
		~Pending()
		{
			for (auto *buffer : vb) if (buffer) buffer->Release_Ref();
			for (auto *buffer : ib) if (buffer) buffer->Release_Ref();
		}
	};
	unsigned generation = 0;
	bool active = true;

public:
	// Even a recursive free-list hit could change pool capacity while a
	// new wrapper is being constructed. Reject the interrupted reservation.
	bool BeginReservation()
	{
		if (!active) return false;
		++generation;
		return true;
	}

	template<class Create>
	auto Allocate(Create create) -> decltype(create())
	{
		if (!active) return nullptr;
		const unsigned start = generation;
		auto *buffer = create();
		if (!buffer) return nullptr;
		if (ValidShadowCandidate(buffer, generation, start))
			return buffer;
		buffer->Release_Ref();
		return nullptr;
	}

	template<class VB, class IB>
	bool Valid(const VB (&vertices)[MaxVB], int nv, const IB (&indices)[MaxIB], int ni) const
	{
		if (!active) return false;
		for (int i = 0; i < nv; ++i)
			if (!vertices[i].m_DX8VertexBuffer || !vertices[i].m_DX8VertexBuffer->Is_Valid())
				return false;
		for (int i = 0; i < ni; ++i)
			if (!indices[i].m_DX8IndexBuffer || !indices[i].m_DX8IndexBuffer->Is_Valid())
				return false;
		return true;
	}

	template<class VB, class IB>
	bool Release(VB (&vertices)[MaxVB], int nv, IB (&indices)[MaxIB], int ni)
	{
		const unsigned start = ++generation;
		active = false;
		{
			// Detach *both* arrays before the first release callback. A nested
			// recovery can now populate these headers without being overwritten.
			Pending old;
			for (int i = 0; i < nv; ++i)
			{
				old.vb[i] = vertices[i].m_DX8VertexBuffer;
				vertices[i].m_DX8VertexBuffer = nullptr;
			}
			for (int i = 0; i < ni; ++i)
			{
				old.ib[i] = indices[i].m_DX8IndexBuffer;
				indices[i].m_DX8IndexBuffer = nullptr;
			}
		}
		return start == generation;
	}

	template<class VB, class IB, class CreateVB, class CreateIB>
	bool Restore(VB (&vertices)[MaxVB], int nv, IB (&indices)[MaxIB], int ni,
		CreateVB createVB, CreateIB createIB)
	{
		if (active) return !nv && !ni;
		const unsigned start = ++generation;
		Pending next;
		for (int i = 0; i < nv; ++i)
		{
			next.vb[i] = createVB(vertices[i]);
			if (!ValidShadowCandidate(next.vb[i], generation, start)) return false;
		}
		for (int i = 0; i < ni; ++i)
		{
			next.ib[i] = createIB(indices[i]);
			if (!ValidShadowCandidate(next.ib[i], generation, start)) return false;
		}
		if (start != generation) return false;
		for (int i = 0; i < nv; ++i)
		{
			vertices[i].m_DX8VertexBuffer = next.vb[i];
			next.vb[i] = nullptr;
		}
		for (int i = 0; i < ni; ++i)
		{
			indices[i].m_DX8IndexBuffer = next.ib[i];
			next.ib[i] = nullptr;
		}
		active = true;
		return true;
	}
};

} // namespace rts
