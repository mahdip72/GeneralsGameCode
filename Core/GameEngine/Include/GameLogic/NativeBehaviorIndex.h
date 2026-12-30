#pragma once

#include <atomic>

namespace rts {

// An Object owns one immutable, null-terminated module list between
// completion of onObjectCreated and the first module destructor. Keep
// non-owning shortcuts only for that interval. No state is serialized.
template<class Collide>
class NativeBehaviorIndex
{
public:
	NativeBehaviorIndex() : m_bound(false), m_complete(false) {}

	template<class Behavior>
	void bind(Behavior *const *modules)
	{
		for (unsigned i = 0; i < Slots; ++i)
			m_results[i].store(0, std::memory_order_relaxed);
		m_bound = true;
		m_complete = false;
		unsigned count = 0;
		for (; *modules; ++modules) {
			// Both titles expose a fixed interface pointer or null. Keep
			// the original behavior order, including repeated interfaces.
			Collide *collide = (*modules)->getCollide();
			if (!collide)
				continue;
			if (count == Capacity)
				return; // An incomplete list must never be dispatched.
			m_collisions[count++] = collide;
		}
		m_collisions[count] = nullptr;
		m_complete = true;
	}

	void unbind() { m_bound = m_complete = false; }
	bool bound() const { return m_bound; }
	Collide *const *collisions() const { return m_complete ? m_collisions : nullptr; }

	template<class Behavior, class Key>
	Behavior *find(Behavior *const *modules, Key key) const
	{
		// One atomic word per entry lets simultaneous const readers evict
		// each other without ever seeing a key paired with the wrong slot.
		// High byte: 0 empty, 1 absent, 2..255 module index plus two.
		const unsigned tag = static_cast<unsigned>(key);
		std::atomic<unsigned> &slot = m_results[tag % Slots];
		const unsigned hit = slot.load(std::memory_order_relaxed);
		if (hit && (hit & KeyMask) == tag)
			return (hit >> 24) == 1 ? nullptr : modules[(hit >> 24) - 2];

		// Name keys may be initialized on first use. Never request one
		// eagerly or scan past the first match, even for duplicate names.
		unsigned i = 0;
		while (modules[i] && modules[i]->getModuleNameKey() != key)
			++i;
		const unsigned code = modules[i] ? i + 2 : 1;
		if (tag <= KeyMask && code <= 255)
			slot.store((code << 24) | tag, std::memory_order_relaxed);
		return modules[i];
	}

private:
	enum : unsigned { Slots = 8, Capacity = 3, KeyMask = 0xffffff };
	mutable std::atomic<unsigned> m_results[Slots];
	Collide *m_collisions[Capacity + 1];
	bool m_bound, m_complete;
};

}
