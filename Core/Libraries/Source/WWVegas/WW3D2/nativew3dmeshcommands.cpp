/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
**
** SPDX-License-Identifier: GPL-3.0-or-later
*/

// Keep mesh dispatch independent of the title-specific texture facade.
// Native owner tests can link the real pin, admission and failure paths.
#include "Utility/CppMacros.h"
#include "Lib/NativePerformance.h"
#include "Lib/FrameTimingDiagnostics.h"
#include "Renderer/RenderGameClient.h"
#include "Renderer/RenderGameClientNative.h"
#include "nativew3d2.h"
#include "nativew3daffinematrix.h"

#include <cstdlib>
#include <typeinfo>

namespace rts { namespace render {

#ifdef _WIN64
namespace
{
template <class Submit>
void SubmitMeshOperation(IGameRenderClientNativeOwner *owner, Submit submit)
{
	if (!owner) return;
	const RenderResult result = owner->IsReadyForRendering() ? submit(*owner) :
		RENDER_RESULT_INVALID_ARGUMENT;
	if (result != RENDER_RESULT_OK)
		owner->RecordGameFailure(result);
}
}

GameRigidMeshScope::GameRigidMeshScope(const Matrix3D &world) : m_native(nullptr)
{
	RenderMatrix4 converted;
	CopyNativeAffine(world, &converted);
	rts::frame_timing::SampledScope timing(
		rts::frame_timing::RendererNativeSubmitCommandSampled64);
	IGameRenderClientNativeOwner *owner = m_pin.Get();
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	static const bool enabled = [] {
		const char *value = rts::performance::Option("RTS_RIGID_ADMISSION");
		return value && value[0] == '1' && !value[1];
	}();
	static const bool join = [] {
		const char *value = rts::performance::Option("RTS_RIGID_JOIN");
		return value && value[0] == '1' && !value[1];
	}();
	// Neither derived nor compatibility owners may lose virtual hooks.
	if ((enabled || join) && owner && typeid(*owner) == typeid(NativeW3D2))
	{
		m_native = static_cast<NativeW3D2 *>(owner);
		m_joinDraw = join;
		if (m_native->TrySetPinnedRigidWorld(converted)) return;
	}
#endif
	SubmitMeshOperation(owner, [&](IGameRenderClientNativeOwner &pinned) {
		return pinned.SetGameWorldMatrix(converted);
	});
}

#if defined(_M_X64) || defined(__x86_64__)
bool GameRigidMeshScope::TryLane(const MeshLightEnvironment *lights, const Matrix3D &world,
	bool &lightsApplied)
{
	lightsApplied = false;
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	auto *owner = m_pin.Get();
	if (owner && typeid(*owner) == typeid(NativeW3D2))
	{
		RenderMatrix4 converted;
		CopyNativeAffine(world, &converted);
		auto *native = static_cast<NativeW3D2 *>(owner);
		if (!native->TrySetMeshLane(lights, converted, lightsApplied)) return false;
		m_native = native;
		m_meshLane = m_joinDraw = true;
		return true;
	}
#endif
	return false;
}
#endif

void GameRigidMeshScope::Draw(const void *geometry, const void *category,
	unsigned int baseVertex, unsigned short startIndex, unsigned short polygonCount,
	unsigned short minVertexIndex, unsigned short vertexCount)
{
	rts::frame_timing::SampledScope timing(
		rts::frame_timing::RendererNativeSubmitCommandSampled64);
	if (m_native && (m_joinDraw ?
		m_native->TrySubmitJoinedRigidMesh(geometry, category, baseVertex,
			startIndex, polygonCount, minVertexIndex, vertexCount, m_meshLane) :
		m_native->TryAppendPinnedRigidMesh(geometry, category, baseVertex,
			startIndex, polygonCount, minVertexIndex, vertexCount)))
		return;
	IGameRenderClientNativeOwner *owner = m_pin.Get();
	if (owner == 0)
		return;
	// Begin can decline instancing. As on the ordinary path, still submit
	// the draw and retire the hint even on failure or an exception.
	(void)owner->BeginGameRigidDrawScope(geometry, category);
	struct RetireHint
	{
		IGameRenderClientNativeOwner *owner;
		~RetireHint() { owner->EndGameRigidDrawScope(); }
	} retire = { owner };
	SubmitMeshOperation(owner, [&](IGameRenderClientNativeOwner &pinned) {
		return pinned.SubmitGameMesh(baseVertex, startIndex, polygonCount,
			minVertexIndex, vertexCount);
	});
}

void DrawGameMeshTriangles(unsigned int baseVertex, unsigned short startIndex,
	unsigned short polygonCount, unsigned short minVertexIndex, unsigned short vertexCount)
{
	NativeGameRenderOwnerScope pin;
	rts::frame_timing::SampledScope timing(
		rts::frame_timing::RendererNativeSubmitCommandSampled64);
	SubmitMeshOperation(pin.Get(), [&](IGameRenderClientNativeOwner &owner) {
		return owner.SubmitGameMesh(baseVertex, startIndex, polygonCount, minVertexIndex, vertexCount);
	});
}
#endif

} }
