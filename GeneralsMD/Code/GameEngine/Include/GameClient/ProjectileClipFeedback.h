/*
** Command & Conquer Generals Zero Hour(tm)
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

namespace rts {
// Read both the next module and its live guard after each callback. Unknown
// modules and unexpected slots always take the original interface path.
template<class Interface, class Module, class Slot>
inline void DispatchProjectileClips(Module **modules, unsigned remaining, unsigned maximum,
	Slot slot, unsigned slotCount)
{
	const unsigned index = static_cast<unsigned>(slot);
	const unsigned bit = index < slotCount && index < 32 ? 1u << index : 0;
	for (; *modules; ++modules)
	{
		const int *slots = (*modules)->getProjectileFeedbackSlots();
		if (slots && bit && !(static_cast<unsigned>(*slots) & bit))
			continue;
		Interface *draw = (*modules)->getObjectDrawInterface();
		if (draw)
			draw->updateProjectileClipStatus(remaining, maximum, slot);
	}
}
}
