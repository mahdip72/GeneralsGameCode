#pragma once

#include "Lib/ParticleRenderKernel.h"
#include <vector>

// Owner-thread storage. Values are captured inline with the simulation's
// survivor walk, never by keeping particles alive across a renderer callback.
// Neither spans nor writers are part of the saved particle-system state.
class ParticleRenderPage
{
public:
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	class SurvivorWriter;
#endif
	class Span
	{
	public:
		Span() : page(0), epoch(0), first(0), count(0) {}
		void invalidate() { epoch = 0; }
	private:
		friend class ParticleRenderPage;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		friend class SurvivorWriter;
#endif
		const ParticleRenderPage *page;
		uint64_t epoch;
		unsigned first, count;
	};

#if defined(_WIN64)
	// Page epochs reject a replaced page. This separate, emitter-local
	// guard rejects changes to an earlier survivor within the same epoch.
	// Only the outer walk can reset the state, even after nested callbacks.
	class CaptureState
	{
		enum State : unsigned char { Idle, Writing, Cancelled };
		State state = Idle;
	public:
		void invalidate(Span &published)
		{
			published.invalidate();
			if (state == Writing) state = Cancelled;
		}
		void removed(Span &published, bool ownerExpiry)
		{
			if (ownerExpiry) published.invalidate();
			else invalidate(published);
		}

		class Scope
		{
		public:
			Scope(CaptureState &owner, Span &published) : capture(owner), outer(owner.state == Idle)
			{
				published.invalidate();
				capture.state = outer ? Writing : Cancelled;
			}
			~Scope() { if (outer) capture.state = Idle; }
			Scope(const Scope &) = delete;
			Scope &operator=(const Scope &) = delete;
			bool canPublish() const { return capture.state == Writing; }
		private:
			CaptureState &capture;
			const bool outer;
		};
	};
#endif

	ParticleRenderPage() : m_epoch(1), m_used(0) {}

	// Allocate once in the W3D manager. A failed allocation or exhausted
	// page only disables capture, never particle creation or rendering.
	void initialize(unsigned capacity)
	{
		if (!m_data.empty() || !capacity || capacity > PARTICLE_RENDER_MAX_COUNT) return;
		try { m_data.resize(capacity); }
		catch (...) {}
	}

#if defined(_WIN64)
	// Optional index of immutable streak captures. Never retain a system or
	// its Span. A removed emitter can leave an unused entry in the page.
	void enableStreakIndex(unsigned capacity)
	{
		if (capacity > m_data.size() || !m_streaks.empty()) return;
		try { m_streaks.reserve(capacity); }
		catch (...) {}
	}
	bool wantsStreaks() const { return m_streaks.size() < m_streaks.capacity(); }
	void indexStreak(const Span &span)
	{
		if (wantsStreaks() && span.count >= 2 && read(span, span.count))
			m_streaks.push_back({span.first, span.count});
	}
	// Live span validation stays on GAME. The optional index records
	// published ranges only. Never lend the index or m_data to a worker.
	void enablePointIndex(unsigned capacity)
	{
		if (!capacity || capacity > m_data.size() || m_points.capacity()) return;
		try { m_points.reserve(capacity); }
		catch (...) {}
	}
	bool wantsPoints() const { return m_points.size() < m_points.capacity(); }
	void indexPoint(const Span &span)
	{
		if (wantsPoints() && read(span, span.count))
			m_points.push_back({span.first, span.count});
	}
	unsigned pointCount() const { return static_cast<unsigned>(m_points.size()); }
	template<class Destination>
	void copyPoints(Destination &destination) const
	{
		destination.capture(m_data.data(), m_points.data(), pointCount());
	}

	uint64_t epoch() const { return m_epoch; }
	unsigned streakCount() const { return static_cast<unsigned>(m_streaks.size()); }

	// The argument is the result of a successful read on this page.
	unsigned offsetOf(const ParticleRenderInput *input) const
	{
		return static_cast<unsigned>(input - m_data.data());
	}

#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	// Pass the result and count of a successful read immediately, with no
	// intervening callback. Capture order usually follows render order. A hole
	// or a different emitter simply makes this hint less useful.
	void prefetchFollowing(const ParticleRenderInput *input, unsigned count) const
	{
		const ParticleRenderInput *next = input + count;
		const ParticleRenderInput *end = m_data.data() + m_used;
		if (next < end)
		{
			_mm_prefetch(reinterpret_cast<const char *>(next), _MM_HINT_T0);
			if (next + 1 < end)
				_mm_prefetch(reinterpret_cast<const char *>(&next[1].angle), _MM_HINT_T0);
		}
	}
#endif

	template<class Destination>
	void copyStreaks(Destination &destination) const
	{
		for (const StreakRange &span : m_streaks)
			destination.append(span.first, &m_data[span.first], span.count);
	}
#endif

	void beginTick()
	{
#if defined(_WIN64)
		m_streaks.clear();
		m_points.clear();
#endif
		m_used = 0;
		if (m_epoch) ++m_epoch; // Permanently fail closed on serial exhaustion.
	}

	// Reserve for the entire list before update. Deaths leave holes until
	// the next tick so writers can never collide, even on nested updates.
	bool reserve(unsigned count, Span &pending)
	{
		pending.invalidate();
		if (!m_epoch || !count || count > m_data.size() - m_used) return false;
		pending.page = this;
		pending.epoch = m_epoch;
		pending.first = m_used;
		pending.count = count;
		m_used += count;
		return true;
	}

	ParticleRenderInput *write(const Span &pending, unsigned index)
	{
		// Never keep a writable pointer across an update or destruction.
		return pending.epoch && pending.epoch == m_epoch && pending.page == this && index < pending.count ?
			&m_data[pending.first + index] : 0;
	}

#if defined(_WIN64)
	// Both survivor paths copy the same post-update values. These are
	// plain field reads, with no callbacks or owner mutation.
	template<class Particle>
	static void copyInput(ParticleRenderInput &out, Particle &particle)
	{
		const auto *pos = particle.getPosition();
		const auto *color = particle.getColor();
		out.x = pos->x; out.y = pos->y; out.z = pos->z;
		out.size = particle.getSize();
		out.red = color->red; out.green = color->green; out.blue = color->blue;
		out.alpha = particle.getAlpha();
		out.angle = particle.getAngle();
		out.personality = particle.getPersonality();
	}
#endif

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	// A single, private reservation for an owner walk. The reservation
	// cannot be reassigned or reused from another page. Only a nested
	// beginTick() can revoke it while the owner visits its particles.
	class SurvivorWriter
	{
	public:
		SurvivorWriter(ParticleRenderPage &page, unsigned count) : owner(page)
		{
			owner.reserve(count, pending);
		}
		SurvivorWriter(const SurvivorWriter &) = delete;
		SurvivorWriter &operator=(const SurvivorWriter &) = delete;

		// Recheck after the update, before obtaining the destination.
		template<class Particle>
		void append(Particle &particle)
		{
			if (written >= pending.count || pending.epoch != owner.m_epoch) return;
			copyInput(owner.m_data[pending.first + written++], particle);
		}

		void publish(Span &target, unsigned live) const
		{
			owner.publish(target, pending, written, live);
		}

	private:
		ParticleRenderPage &owner;
		Span pending;
		unsigned written = 0;
	};
#endif

	void publish(Span &target, const Span &pending, unsigned captured, unsigned live) const
	{
		if (pending.page != this || !pending.epoch || pending.epoch != m_epoch ||
			!captured || captured != live || captured > pending.count)
		{
			target.invalidate();
			return;
		}
		target = pending;
		target.count = captured;
	}

	const ParticleRenderInput *read(const Span &span, unsigned live) const
	{
		return span.epoch && span.epoch == m_epoch && span.page == this && span.count == live ?
			&m_data[span.first] : 0;
	}

private:
	ParticleRenderPage(const ParticleRenderPage &);
	ParticleRenderPage &operator=(const ParticleRenderPage &);
	std::vector<ParticleRenderInput> m_data;
#if defined(_WIN64)
	struct StreakRange { unsigned first, count; };
	std::vector<StreakRange> m_streaks;
	struct PointRange { unsigned first, count; };
	std::vector<PointRange> m_points;
#endif
	uint64_t m_epoch;
	unsigned m_used;
};
