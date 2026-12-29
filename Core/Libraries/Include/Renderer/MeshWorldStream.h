/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#ifdef _WIN64
class NativeW3D2;

namespace rts { namespace render {
struct RenderMatrix4;
class ThreadedRenderOwnerView;

// One synchronous publication. Only the native owner can create this
// object, after proving a concrete queue. No callback, wait or other world
// writer can intervene between publication and the draw's live-state check.
class MeshWorldStream
{
	friend class ::NativeW3D2;
	friend class GameRigidDrawBatch;
	friend class LegacyShadowSnapshot;
	explicit MeshWorldStream(const ThreadedRenderOwnerView &view, bool chain = false)
		: owner(view), chainLights(chain) {}
	MeshWorldStream(const MeshWorldStream &) = delete;
	MeshWorldStream &operator=(const MeshWorldStream &) = delete;

	const ThreadedRenderOwnerView &owner;
	const bool chainLights;
	bool normalOrZero = false;
	// Only the clean directional repeat can certify this same draw. The
	// address is the live WORLD destination, never the prior snapshot.
	const RenderMatrix4 *lightWorld = nullptr;
	unsigned long long lightIdentity, lightBase;
	unsigned int lightMask;
	void Publish(const float (&values)[16]);
	const RenderMatrix4 *LiveWorld(unsigned long long identity, unsigned long long base, unsigned int mask) const;
};
} }
#endif
