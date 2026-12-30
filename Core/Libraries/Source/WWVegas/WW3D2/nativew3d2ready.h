#ifndef RTS_WW3D2_NATIVEW3D2READY_H
#define RTS_WW3D2_NATIVEW3D2READY_H

#include "nativew3d2.h"

#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#include "Lib/FrameTimingDiagnostics.h"

// The facade observes the backend on every call. Pending completions are
// still serviced separately at the original command boundary.
inline bool NativeW3D2::StreamInitialized() const
{
	rts::frame_timing::SampledScope timing(rts::frame_timing::RendererReadinessCheckSampled64);
	const bool ready = m_renderer.OwnerBackendReady();
	timing.finish();
	return ready || IsAttachedToBorrowedBackend();
}

inline bool NativeW3D2::StreamOperational() const
{
	return StreamInitialized() && m_gameResourcesOperational &&
		m_activeRenderTargetKind != rts::render::GAME_RENDER_TARGET_UNKNOWN;
}

inline bool NativeW3D2::IsReadyForPinnedRendering() const
{
	return m_ownerStream ? StreamOperational() : IsReadyForRendering();
}
#endif

#endif
