/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Common/GameCommon.h"
#include "Common/GameThreadOwnership.h"
#include "Lib/NativePerformance.h"

class Object;

namespace rts { namespace client_lane {

inline bool Enabled()
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	if (!rts::performance::UseNativeDefaults()) return false;
	static const bool requested = rts::performance::IsOne(rts::performance::Option("RTS_CLIENT_LANE"));
	return requested && GameThreadOwnership::IsCurrentThread();
#else
	return false;
#endif
}

struct ShroudCounts
{
	unsigned long long localClear = 0, remoteKnown = 0, remoteRefresh = 0;
};

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
ObjectShroudStatus OverlayShroud(const Object &object, int player);
#endif

// PartitionData::getShroudedStatus invalidates even a previously clear
// entry between reset and the first partition update.
template<class Manager>
inline ObjectShroudStatus CurrentShroud(const ObjectShroudStatus *entries, int player, const Manager *manager)
{
	if (!entries || static_cast<unsigned>(player) >= MAX_PLAYER_COUNT ||
		!manager || !manager->getUpdatedSinceLastReset()) return OBJECTSHROUD_INVALID;
	return entries[player];
}

// This is the side-effect-only ghost sweep followed by the local query.
// A valid live partition entry cannot trigger a snapshot or a transition.
// Its remote return value is discarded. For the local player only CLEAR
// agrees with both possible outcomes of the ALWAYS_VISIBLE template test.
template<class Owner, class Lookup>
inline ObjectShroudStatus SweepShroud(Owner &object, int local, const int *remote,
	int count, Lookup lookup, ShroudCounts *stats)
{
	const auto *partition = object.friend_getConstPartitionData();
	if (count && partition && partition->getGhostObject()) {
		for (int i = 0; i < count; ++i) {
			const auto status = lookup(partition, remote[i]);
			if (status >= OBJECTSHROUD_CLEAR && status <= OBJECTSHROUD_SHROUDED) {
				if (stats) ++stats->remoteKnown;
				continue;
			}
			if (stats) ++stats->remoteRefresh;
			object.getShroudedStatus(remote[i]);
			// A snapshot callback can change the binding. Keep the original
			// once-per-object ghost decision, but follow the live partition.
			partition = object.friend_getConstPartitionData();
		}
	}
	if (lookup(partition, local) == OBJECTSHROUD_CLEAR) {
		if (stats) ++stats->localClear;
		return OBJECTSHROUD_CLEAR;
	}
	return object.getShroudedStatus(local);
}

// The caller has already saved its ordinary next pointer. Issue hints
// from the live list before the callback, with no retained cursor or
// speculative visits. The callback may destroy the current node, remove
// a later one, insert nodes or start a nested traversal.
template<class Node, class Hints>
inline void Ahead(const Node *next, Hints &hints, bool detailed)
{
	if (!next) return;
	if (const Node *second = next->getNextDrawable()) {
		if (const Node *third = second->getNextDrawable())
			hints.links(*third, detailed);
		if (detailed) hints.storage(*second);
	}
	if (detailed) hints.targets(*next);
}

} } // namespace rts::client_lane
