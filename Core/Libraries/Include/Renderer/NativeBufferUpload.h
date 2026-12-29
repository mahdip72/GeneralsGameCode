/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#ifndef RTS_RENDERER_NATIVEBUFFERUPLOAD_H
#define RTS_RENDERER_NATIVEBUFFERUPLOAD_H

// A packet may release the final reference on the renderer thread. Keep its
// allocation independent of W3D's debug macros and game memory bookkeeping.
#pragma push_macro("malloc")
#pragma push_macro("free")
#pragma push_macro("new")
#undef malloc
#undef free
#undef new
#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <new>

namespace rts { namespace render {

// A dynamic buffer's contiguous CPU image, shared only with already admitted
// updates. Only the producer reads or advances the cursor. Packet readers
// have their own immutable offset and length, never a mutable view or facade.
class NativeBufferUpload final
{
public:
	static constexpr size_t MaxCapacity = 4u * 1024u * 1024u;
	static constexpr size_t Budget = 32u * 1024u * 1024u;

	// Charge headers, idle pages, and pages retained only by packets. The
	// packet pin limit alone cannot bound a pool spread across many owners.
	static NativeBufferUpload *Create(size_t capacity)
	{
		if (!capacity || capacity > MaxCapacity) return nullptr;
		const size_t bytes = sizeof(NativeBufferUpload) + capacity;
		auto &live = LiveBytes();
		size_t used = live.load(std::memory_order_relaxed);
		do
		{
			if (bytes > Budget - used) return nullptr;
		} while (!live.compare_exchange_weak(used, used + bytes, std::memory_order_relaxed));
		void *memory = std::malloc(bytes);
		if (!memory)
		{
			live.fetch_sub(bytes, std::memory_order_relaxed);
			return nullptr;
		}
		auto *page = ::new (memory) NativeBufferUpload(capacity);
		::new (page + 1) unsigned char[capacity];
		return page;
	}
	static size_t BytesInUse() { return LiveBytes().load(std::memory_order_relaxed); }
	const unsigned char *Data() const { return reinterpret_cast<const unsigned char *>(this + 1); }
	size_t Capacity() const { return m_capacity; }
	size_t WrittenEnd() const { return m_written; }
	unsigned int References() const { return m_references.load(std::memory_order_acquire); }
	bool Restart()
	{
		// The owner holds one reference. Synchronize with the last reader
		// before writing bytes from a previous DISCARD.
		if (References() != 1) return false;
		m_written = 0;
		return true;
	}
	// A copied queue command (e.g. two R16 indices) needs no reference,
	// but can still extend the producer's image without copying its prefix.
	bool Append(size_t offset, const void *source, size_t bytes)
	{
		unsigned char *destination = ProducerTail(offset, bytes);
		if (!source || !destination) return false;
		// The skin writer can finish this exact range before publication.
		// Do not pass identical, overlapping spans to memcpy.
		if (source != destination) std::memcpy(destination, source, bytes);
		m_written += bytes;
		return true;
	}
	bool Capture(size_t offset, const void *source, size_t bytes)
	{
		if (!Append(offset, source, bytes)) return false;
		m_references.fetch_add(1, std::memory_order_relaxed);
		return true;
	}
	void Release()
	{
		if (m_references.fetch_sub(1, std::memory_order_acq_rel) != 1) return;
		const size_t bytes = sizeof(NativeBufferUpload) + m_capacity;
		this->~NativeBufferUpload();
		std::free(this);
		LiveBytes().fetch_sub(bytes, std::memory_order_relaxed);
	}

private:
	friend class NativeW3DBufferOwner;
	// Existing packet references cover only the immutable prefix. The
	// cursor is advanced exclusively by the ordinary Append/Capture path.
	unsigned char *ProducerTail(size_t offset, size_t bytes)
	{
		if (!bytes || offset != m_written || bytes > m_capacity - m_written)
			return nullptr;
		return reinterpret_cast<unsigned char *>(this + 1) + offset;
	}

	explicit NativeBufferUpload(size_t capacity) : m_capacity(capacity) {}
	~NativeBufferUpload() = default;
	static std::atomic<size_t> &LiveBytes()
	{
		static std::atomic<size_t> live(0);
		return live;
	}
	std::atomic<unsigned int> m_references{1};
	const size_t m_capacity;
	size_t m_written = 0;
};

} }
#pragma pop_macro("new")
#pragma pop_macro("free")
#pragma pop_macro("malloc")
#endif
