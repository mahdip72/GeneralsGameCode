/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "Renderer/RendererDevice.h"
#include "Renderer/ShadowSecondPassUploadReusePolicy.h"
#include <cstring>

namespace rts {
namespace render {

// Producer-owned. Never retains a page pointer, a geometry pointer or a
// transform. Only the immediately preceding render can supply a proof.
template<int Discard, int NoOverwrite>
class ShadowResidentUpload
{
	using Reservation = ShadowStreamPageReservation;
	enum { Groups = 64, Volumes = 128, ScratchBytes = 16384 * 12 };
	struct Stamp
	{
		GpuHandle handle;
		unsigned int page, start, generation;
	};
	struct Group
	{
		unsigned int epoch = 0, count;
		Stamp vb, ib;
		unsigned short sizes[Volumes][2];
	};
	struct Retained
	{
		GpuHandle handle;
		unsigned int oldGeneration, writeGeneration;
	};
	Group history[Groups];
	Retained vertices[ShadowStreamPageMaximumCount], indices[ShadowStreamPageMaximumCount];
	unsigned int next = 0;
	unsigned char scratch[ScratchBytes];

public:
	struct Result
	{
		bool reused = false;
		bool vertexDiscard = false, indexDiscard = false;
		size_t bytes = 0;
	};

	void Begin()
	{
		next = 0;
		for (unsigned int i = 0; i < ShadowStreamPageMaximumCount; ++i)
		{
			vertices[i].handle = GpuHandle();
			indices[i].handle = GpuHandle();
		}
	}

	void Clear()
	{
		Begin();
		for (auto &group : history) group.epoch = 0;
	}

	template<class Buffer>
	struct Stream
	{
		Buffer &buffer;
		ShadowStreamPageState *pages;
		const Reservation &range;
		unsigned int capacity;
		unsigned int stride;

		bool Valid(unsigned int pageCount) const
		{
			if (!range.valid || !range.renderEpoch || !pages || range.pageIndex >= pageCount ||
				!stride || !range.appendCount || capacity > ShadowStreamPageMaximumCapacity ||
				range.start >= capacity ||
				range.appendCount > capacity - range.start || capacity > ScratchBytes / stride)
				return false;
			const auto &page = pages[range.pageIndex];
			return page.owner == &buffer && (range.discard ? range.start == 0 :
				page.usedThisEpoch && page.renderEpoch == range.renderEpoch && page.cursor == range.start);
		}
	};

private:
	template<class Buffer, class Volume>
	static bool Matches(const Stream<Buffer> &s, const Stamp &stamp, const Retained &live,
		const Volume *volumes, unsigned int count, bool vertex)
	{
		const Reservation &r = s.range;
		const auto &page = s.pages[r.pageIndex];
		if (stamp.page != r.pageIndex || stamp.start != r.start || !stamp.handle.isValid())
			return false;
		if (r.discard)
		{
			if (!page.usedThisEpoch || page.renderEpoch != r.renderEpoch - 1 ||
				page.discardGeneration != stamp.generation || page.cursor < r.appendCount)
				return false;
		}
		else
		{
			// Adopting the old page at offset zero committed a logical discard.
			unsigned int expected = stamp.generation;
			AdvanceShadowStreamPageGeneration(&expected);
			if (page.discardGeneration != expected || live.handle != stamp.handle ||
				live.oldGeneration != stamp.generation || live.writeGeneration != s.buffer.Get_Generation())
				return false;
		}

		GpuHandle current;
		const unsigned char *bytes = s.buffer.Peek_Dynamic_Prefix(s.stride, r.start + r.appendCount, &current);
		if (!bytes || current != stamp.handle) return false;
		bytes += r.start * s.stride;
		for (unsigned int i = 0; i < count; ++i)
		{
			const auto &v = volumes[i];
			const size_t size = (vertex ? v.vertexCount : v.indexCount) * s.stride;
			if (std::memcmp(bytes, vertex ? v.VertexData() : v.IndexData(), size)) return false;
			bytes += size;
		}
		return true;
	}

	template<class Buffer, class Volume, class Current>
	bool Write(const Stream<Buffer> &s, Retained &live, const Volume *volumes,
		unsigned int count, bool vertex, Current &current, bool &discard, size_t &total)
	{
		const Reservation &r = s.range;
		// An earlier hit can leave the entire old page in flight, including
		// its unused tail. Never issue NO_OVERWRITE into that allocation.
		// Copy only this epoch's fully validated prefix before DISCARD clears
		// the owner's image. The replacement preserves every live offset,
		// so it is still a logical append for second-pass generation checks.
		const size_t start = r.start * s.stride;
		discard = r.discard || live.handle.isValid();
		const size_t prefix = discard ? start : 0;
		if (prefix)
		{
			GpuHandle handle;
			const auto *source = s.buffer.Peek_Dynamic_Prefix(s.stride, r.start, &handle);
			unsigned int expected = live.oldGeneration;
			AdvanceShadowStreamPageGeneration(&expected);
			if (!source || handle != live.handle || s.buffer.Get_Generation() != live.writeGeneration ||
				s.pages[r.pageIndex].discardGeneration != expected)
				return false;
			std::memcpy(scratch, source, prefix);
		}
		live.handle = GpuHandle();
		const size_t bytes = prefix + r.appendCount * s.stride;
		void *data = nullptr;
		if (!current() || !s.buffer.Lock_Buffer_For_Full_Overwrite(start - prefix, bytes,
			discard ? Discard : NoOverwrite, &data))
			return false;
		if (!data || !current())
		{
			// Consume even a retired lock without publishing uninitialized staging.
			if (data) std::memset(data, 0, bytes);
			s.buffer.Unlock_Buffer();
			return false;
		}
		auto *out = static_cast<unsigned char *>(data);
		if (prefix) std::memcpy(out, scratch, prefix);
		out += prefix;
		for (unsigned int i = 0; i < count; ++i)
		{
			const auto &v = volumes[i];
			const size_t size = (vertex ? v.vertexCount : v.indexCount) * s.stride;
			std::memcpy(out, vertex ? v.VertexData() : v.IndexData(), size);
			out += size;
		}
		total += bytes;
		return s.buffer.Unlock_Buffer() && current();
	}

	template<class Buffer>
	static void Record(const Stream<Buffer> &s, Stamp &stamp, Retained &live, bool reused)
	{
		const auto &r = s.range;
		if (reused && r.discard)
		{
			live.handle = stamp.handle;
			live.oldGeneration = stamp.generation;
			live.writeGeneration = s.buffer.Get_Generation();
		}
		// Missing authority only declines next frame's optional optimization.
		if (!reused && !s.buffer.Peek_Dynamic_Prefix(s.stride, r.start + r.appendCount, &stamp.handle))
			stamp.handle = GpuHandle();
		stamp.page = r.pageIndex;
		stamp.start = r.start;
		stamp.generation = s.pages[r.pageIndex].discardGeneration;
	}

public:
	// The caller pins both owners and invalidates all proofs on any failure.
	// No partial upload can publish a range. Second-pass misses also come
	// through this path so their writes respect any retained prefix.
	template<class VB, class IB, class Volume, class Current>
	bool Submit(const Stream<VB> &vb, const Stream<IB> &ib, unsigned int pageCount,
		const Volume *volumes, unsigned int count, bool secondPass, Current current, Result &result)
	{
		result = Result();
		if (!current() || !volumes || !count || count > Volumes ||
			pageCount > ShadowStreamPageMaximumCount || !vb.Valid(pageCount) || !ib.Valid(pageCount) ||
			vb.range.renderEpoch != ib.range.renderEpoch)
			return false;
		Group *group = !secondPass && next < Groups ? &history[next++] : nullptr;
		bool matches = group && group->epoch && group->epoch == vb.range.renderEpoch - 1 &&
			group->count == count;
		unsigned int v = 0, j = 0;
		for (unsigned int i = 0; i < count; ++i)
		{
			const auto &volume = volumes[i];
			if (!volume.vertexCount || !volume.indexCount || !volume.VertexData() || !volume.IndexData() ||
				volume.vertexCount > vb.range.appendCount - v || volume.indexCount > ib.range.appendCount - j)
				return false;
			v += volume.vertexCount;
			j += volume.indexCount;
			if (matches && (group->sizes[i][0] != volume.vertexCount || group->sizes[i][1] != volume.indexCount))
				matches = false;
		}
		if (v != vb.range.appendCount || j != ib.range.appendCount) return false;

		auto &vertex = vertices[vb.range.pageIndex];
		auto &index = indices[ib.range.pageIndex];
		result.reused = matches && Matches(vb, group->vb, vertex, volumes, count, true) &&
			Matches(ib, group->ib, index, volumes, count, false);
		if (!result.reused &&
			(!Write(vb, vertex, volumes, count, true, current, result.vertexDiscard, result.bytes) ||
			 !Write(ib, index, volumes, count, false, current, result.indexDiscard, result.bytes)))
			return false;

		if (!current() || !CommitShadowStreamPageAppend(vb.pages, pageCount, vb.capacity, vb.range) ||
			!CommitShadowStreamPageAppend(ib.pages, pageCount, ib.capacity, ib.range))
			return false;
		if (group)
		{
			Record(vb, group->vb, vertex, result.reused);
			Record(ib, group->ib, index, result.reused);
			group->epoch = vb.range.renderEpoch;
			group->count = count;
			for (unsigned int i = 0; i < count; ++i)
			{
				group->sizes[i][0] = static_cast<unsigned short>(volumes[i].vertexCount);
				group->sizes[i][1] = static_cast<unsigned short>(volumes[i].indexCount);
			}
		}
		return true;
	}
};

} // namespace render
} // namespace rts
