#ifndef RTS_RENDERER_SHADOW_BATCH_POLICY_H
#define RTS_RENDERER_SHADOW_BATCH_POLICY_H

#include "Renderer/RendererDevice.h"

namespace rts { namespace render {

// A position-only shader without a pixel stage is equivalent only when the
// fixed-function path cannot discard pixels, clip vertices or write color.
inline bool ShadowBatchEligible(const LegacyLogicalState &state)
{
	const LegacyPipelineState &p = state.pipeline;
	return p.vertexProgram == RENDER_LEGACY_VERTEX_FIXED_FUNCTION &&
		p.pixelProgram == RENDER_LEGACY_PIXEL_FIXED_FUNCTION &&
		!p.alphaTestEnable && !p.nPatchEnable && p.clipPlaneEnableMask == 0 &&
		p.depthStencil.stencilEnable && !p.depthStencil.depthWrite &&
		p.blend.colorWriteMask == 0;
}

} }

#endif
