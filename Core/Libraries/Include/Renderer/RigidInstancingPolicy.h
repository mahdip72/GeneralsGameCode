#ifndef RTS_RENDERER_RIGIDINSTANCINGPOLICY_H
#define RTS_RENDERER_RIGIDINSTANCINGPOLICY_H

#include "Renderer/NativeW3DRenderer.h"
#include <float.h>
#include <limits.h>
#include <stddef.h>
#include <string.h>
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#include "Renderer/NativeMatrixLanes.h"
#endif

namespace rts { namespace render {
namespace rigid_instancing_detail {
// Preserve signed zero and NaN payloads even for disabled lights. Padding
// never causes a split. A raw match can prove equality on padded types,
// but only padding-free spans may prove inequality.
inline bool Equal(const float &a, const float &b) { return memcmp(&a, &b, sizeof(float)) == 0; }
template <class T> inline bool Equal(const T &a, const T &b) { return a == b; }
inline bool Equal(const RenderFloat4 &a, const RenderFloat4 &b)
{
	if (!Equal(a.x, b.x)) return false;
	if (!Equal(a.y, b.y)) return false;
	if (!Equal(a.z, b.z)) return false;
	if (!Equal(a.w, b.w)) return false;
	return true;
}
inline bool Equal(const RenderMatrix4 &a, const RenderMatrix4 &b)
{
	return memcmp(a.values, b.values, sizeof(a.values)) == 0;
}
inline bool Equal(const LegacyBlendState &a, const LegacyBlendState &b)
{
	if (!Equal(a.blendEnable, b.blendEnable)) return false;
	if (!Equal(a.sourceColor, b.sourceColor)) return false;
	if (!Equal(a.destinationColor, b.destinationColor)) return false;
	if (!Equal(a.colorOperation, b.colorOperation)) return false;
	if (!Equal(a.sourceAlpha, b.sourceAlpha)) return false;
	if (!Equal(a.destinationAlpha, b.destinationAlpha)) return false;
	if (!Equal(a.alphaOperation, b.alphaOperation)) return false;
	if (!Equal(a.colorWriteMask, b.colorWriteMask)) return false;
	return true;
}
inline bool Equal(const LegacyDepthStencilState &a, const LegacyDepthStencilState &b)
{
	if (!Equal(a.depthEnable, b.depthEnable)) return false;
	if (!Equal(a.depthWrite, b.depthWrite)) return false;
	if (!Equal(a.depthFunction, b.depthFunction)) return false;
	if (!Equal(a.stencilEnable, b.stencilEnable)) return false;
	if (!Equal(a.stencilReadMask, b.stencilReadMask)) return false;
	if (!Equal(a.stencilWriteMask, b.stencilWriteMask)) return false;
	if (!Equal(a.stencilReference, b.stencilReference)) return false;
	if (!Equal(a.stencilFunction, b.stencilFunction)) return false;
	if (!Equal(a.stencilFail, b.stencilFail)) return false;
	if (!Equal(a.stencilDepthFail, b.stencilDepthFail)) return false;
	if (!Equal(a.stencilPass, b.stencilPass)) return false;
	return true;
}
inline bool Equal(const LegacyRasterizerState &a, const LegacyRasterizerState &b)
{
	if (!Equal(a.fillMode, b.fillMode)) return false;
	if (!Equal(a.cullMode, b.cullMode)) return false;
	if (!Equal(a.frontCounterClockwise, b.frontCounterClockwise)) return false;
	if (!Equal(a.scissorEnable, b.scissorEnable)) return false;
	if (!Equal(a.depthBias, b.depthBias)) return false;
	if (!Equal(a.slopeScaledDepthBias, b.slopeScaledDepthBias)) return false;
	return true;
}
inline bool Equal(const LegacySamplerState &a, const LegacySamplerState &b)
{
	if (!Equal(a.addressU, b.addressU)) return false;
	if (!Equal(a.addressV, b.addressV)) return false;
	if (!Equal(a.addressW, b.addressW)) return false;
	if (!Equal(a.minification, b.minification)) return false;
	if (!Equal(a.magnification, b.magnification)) return false;
	if (!Equal(a.mipmapping, b.mipmapping)) return false;
	if (!Equal(a.maximumAnisotropy, b.maximumAnisotropy)) return false;
	if (!Equal(a.maximumMipLevel, b.maximumMipLevel)) return false;
	if (!Equal(a.mipLodBias, b.mipLodBias)) return false;
	if (!Equal(a.borderColor, b.borderColor)) return false;
	return true;
}
inline bool Equal(const LegacyTextureStageState &a, const LegacyTextureStageState &b)
{
	if (!Equal(a.colorOperation, b.colorOperation)) return false;
	if (!Equal(a.colorArgument0, b.colorArgument0)) return false;
	if (!Equal(a.colorArgument1, b.colorArgument1)) return false;
	if (!Equal(a.colorArgument2, b.colorArgument2)) return false;
	if (!Equal(a.alphaOperation, b.alphaOperation)) return false;
	if (!Equal(a.alphaArgument0, b.alphaArgument0)) return false;
	if (!Equal(a.alphaArgument1, b.alphaArgument1)) return false;
	if (!Equal(a.alphaArgument2, b.alphaArgument2)) return false;
	if (!Equal(a.colorArgument0Complement, b.colorArgument0Complement)) return false;
	if (!Equal(a.colorArgument0AlphaReplicate, b.colorArgument0AlphaReplicate)) return false;
	if (!Equal(a.colorArgument1Complement, b.colorArgument1Complement)) return false;
	if (!Equal(a.colorArgument1AlphaReplicate, b.colorArgument1AlphaReplicate)) return false;
	if (!Equal(a.colorArgument2Complement, b.colorArgument2Complement)) return false;
	if (!Equal(a.colorArgument2AlphaReplicate, b.colorArgument2AlphaReplicate)) return false;
	if (!Equal(a.alphaArgument0Complement, b.alphaArgument0Complement)) return false;
	if (!Equal(a.alphaArgument0AlphaReplicate, b.alphaArgument0AlphaReplicate)) return false;
	if (!Equal(a.alphaArgument1Complement, b.alphaArgument1Complement)) return false;
	if (!Equal(a.alphaArgument1AlphaReplicate, b.alphaArgument1AlphaReplicate)) return false;
	if (!Equal(a.alphaArgument2Complement, b.alphaArgument2Complement)) return false;
	if (!Equal(a.alphaArgument2AlphaReplicate, b.alphaArgument2AlphaReplicate)) return false;
	if (!Equal(a.resultArgument, b.resultArgument)) return false;
	if (!Equal(a.textureCoordinateIndex, b.textureCoordinateIndex)) return false;
	if (!Equal(a.cameraSpacePosition, b.cameraSpacePosition)) return false;
	if (!Equal(a.cameraSpaceNormal, b.cameraSpaceNormal)) return false;
	if (!Equal(a.cameraSpaceReflectionVector, b.cameraSpaceReflectionVector)) return false;
	if (!Equal(a.textureTransformEnable, b.textureTransformEnable)) return false;
	if (!Equal(a.projectedCoordinates, b.projectedCoordinates)) return false;
	if (!Equal(a.textureTransformCount, b.textureTransformCount)) return false;
	if (!Equal(a.bumpEnvironmentMatrix00, b.bumpEnvironmentMatrix00)) return false;
	if (!Equal(a.bumpEnvironmentMatrix01, b.bumpEnvironmentMatrix01)) return false;
	if (!Equal(a.bumpEnvironmentMatrix10, b.bumpEnvironmentMatrix10)) return false;
	if (!Equal(a.bumpEnvironmentMatrix11, b.bumpEnvironmentMatrix11)) return false;
	if (!Equal(a.bumpEnvironmentLuminanceScale, b.bumpEnvironmentLuminanceScale)) return false;
	if (!Equal(a.bumpEnvironmentLuminanceOffset, b.bumpEnvironmentLuminanceOffset)) return false;
	if (!Equal(a.sampler, b.sampler)) return false;
	return true;
}
inline bool Equal(const LegacyPipelineState &a, const LegacyPipelineState &b)
{
#ifdef _WIN64
	// The common case shares all eight texture stages. Fall through to
	// the original field walk on any byte mismatch, including padding.
	if (memcmp(&a, &b, sizeof(a)) == 0) return true;
#endif
	if (!Equal(a.shaderBits, b.shaderBits)) return false;
	if (!Equal(a.pixelProgram, b.pixelProgram)) return false;
	if (!Equal(a.vertexProgram, b.vertexProgram)) return false;
	if (!Equal(a.blend, b.blend)) return false;
	if (!Equal(a.depthStencil, b.depthStencil)) return false;
	if (!Equal(a.rasterizer, b.rasterizer)) return false;
	for (unsigned int i = 0; i < LEGACY_TEXTURE_STAGE_COUNT; ++i)
		if (!Equal(a.textureStages[i], b.textureStages[i])) return false;
	if (!Equal(a.fogMode, b.fogMode)) return false;
	if (!Equal(a.rangeFogEnable, b.rangeFogEnable)) return false;
	if (!Equal(a.secondaryGradientEnable, b.secondaryGradientEnable)) return false;
	if (!Equal(a.nPatchEnable, b.nPatchEnable)) return false;
	if (!Equal(a.lightingEnable, b.lightingEnable)) return false;
	if (!Equal(a.normalizeNormals, b.normalizeNormals)) return false;
	if (!Equal(a.alphaTestEnable, b.alphaTestEnable)) return false;
	if (!Equal(a.alphaFunction, b.alphaFunction)) return false;
	if (!Equal(a.alphaReference, b.alphaReference)) return false;
	if (!Equal(a.textureFactor, b.textureFactor)) return false;
	if (!Equal(a.clipPlaneEnableMask, b.clipPlaneEnableMask)) return false;
	if (!Equal(a.ambientMaterialSource, b.ambientMaterialSource)) return false;
	if (!Equal(a.diffuseMaterialSource, b.diffuseMaterialSource)) return false;
	if (!Equal(a.emissiveMaterialSource, b.emissiveMaterialSource)) return false;
	if (!Equal(a.specularMaterialSource, b.specularMaterialSource)) return false;
	return true;
}
inline bool Equal(const LegacyMaterialState &a, const LegacyMaterialState &b)
{
#ifdef _WIN64
	if (sizeof(a) == 17 * sizeof(float)) return memcmp(&a, &b, sizeof(a)) == 0;
#endif
	if (!Equal(a.diffuse, b.diffuse)) return false;
	if (!Equal(a.ambient, b.ambient)) return false;
	if (!Equal(a.specular, b.specular)) return false;
	if (!Equal(a.emissive, b.emissive)) return false;
	if (!Equal(a.specularPower, b.specularPower)) return false;
	return true;
}
inline bool Equal(const LegacyLightState &a, const LegacyLightState &b)
{
	if (!Equal(a.enabled, b.enabled)) return false;
#ifdef _WIN64
	// Skip the padding after the enabled bit. From type onward the
	// ordinary layout has one enum, five float4s and seven floats.
	const size_t first = offsetof(LegacyLightState, type);
	if (sizeof(a) - first == sizeof(RenderLightType) + 27 * sizeof(float))
		return memcmp(reinterpret_cast<const unsigned char *>(&a) + first,
			reinterpret_cast<const unsigned char *>(&b) + first, sizeof(a) - first) == 0;
#endif
	if (!Equal(a.type, b.type)) return false;
	if (!Equal(a.diffuse, b.diffuse)) return false;
	if (!Equal(a.specular, b.specular)) return false;
	if (!Equal(a.ambient, b.ambient)) return false;
	if (!Equal(a.position, b.position)) return false;
	if (!Equal(a.direction, b.direction)) return false;
	if (!Equal(a.range, b.range)) return false;
	if (!Equal(a.falloff, b.falloff)) return false;
	if (!Equal(a.attenuation0, b.attenuation0)) return false;
	if (!Equal(a.attenuation1, b.attenuation1)) return false;
	if (!Equal(a.attenuation2, b.attenuation2)) return false;
	if (!Equal(a.theta, b.theta)) return false;
	if (!Equal(a.phi, b.phi)) return false;
	return true;
}
inline bool Equal(const LegacyFogConstants &a, const LegacyFogConstants &b)
{
	if (!Equal(a.enabled, b.enabled)) return false;
	if (!Equal(a.color, b.color)) return false;
	if (!Equal(a.start, b.start)) return false;
	if (!Equal(a.end, b.end)) return false;
	if (!Equal(a.density, b.density)) return false;
	return true;
}
// The base proof of LegacyShadowSnapshot excludes exactly this block
// and world. Even disabled lights and fog participate in draw equality.
inline bool EqualMaterialAndLighting(const LegacyFixedFunctionConstants &a,
	const LegacyFixedFunctionConstants &b)
{
	if (!Equal(a.material, b.material)) return false;
	for (unsigned int light = 0; light < LEGACY_LIGHT_COUNT; ++light)
		if (!Equal(a.lights[light], b.lights[light])) return false;
	if (!Equal(a.fog, b.fog)) return false;
	if (!Equal(a.globalAmbient, b.globalAmbient)) return false;
	return true;
}
inline bool Equal(const LegacyFixedFunctionConstants &a, const LegacyFixedFunctionConstants &b)
{
#ifdef _WIN64
	// Check the variable block before walking the much larger view,
	// texture transforms and shader constants. Never compare world.
	const size_t view = offsetof(LegacyFixedFunctionConstants, view);
	const size_t transforms = offsetof(LegacyFixedFunctionConstants, material) - view;
	const size_t planes = offsetof(LegacyFixedFunctionConstants, clipPlanes);
	if (transforms == (2 + LEGACY_TEXTURE_STAGE_COUNT) * 16 * sizeof(float) &&
		sizeof(a) - planes == (LEGACY_CLIP_PLANE_COUNT + LEGACY_VERTEX_CONSTANT_COUNT +
			LEGACY_PIXEL_CONSTANT_COUNT) * 4 * sizeof(float))
	{
		const unsigned char *left = reinterpret_cast<const unsigned char *>(&a);
		const unsigned char *right = reinterpret_cast<const unsigned char *>(&b);
		return EqualMaterialAndLighting(a, b) &&
			memcmp(left + view, right + view, transforms) == 0 &&
			memcmp(left + planes, right + planes, sizeof(a) - planes) == 0;
	}
#endif
	if (!Equal(a.view, b.view)) return false;
	if (!Equal(a.projection, b.projection)) return false;
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
		if (!Equal(a.textureTransforms[stage], b.textureTransforms[stage])) return false;
	if (!EqualMaterialAndLighting(a, b)) return false;
	for (unsigned int plane = 0; plane < LEGACY_CLIP_PLANE_COUNT; ++plane)
		if (!Equal(a.clipPlanes[plane], b.clipPlanes[plane])) return false;
	for (unsigned int vertexConstant = 0; vertexConstant < LEGACY_VERTEX_CONSTANT_COUNT; ++vertexConstant)
		if (!Equal(a.vertexShaderConstants[vertexConstant], b.vertexShaderConstants[vertexConstant])) return false;
	for (unsigned int pixelConstant = 0; pixelConstant < LEGACY_PIXEL_CONSTANT_COUNT; ++pixelConstant)
		if (!Equal(a.pixelShaderConstants[pixelConstant], b.pixelShaderConstants[pixelConstant])) return false;
	return true;
}
inline bool Equal(const LegacyLogicalState &a, const LegacyLogicalState &b)
{
	if (!Equal(a.texturePresenceMask, b.texturePresenceMask)) return false;
	if (!Equal(a.constants, b.constants)) return false;
	if (!Equal(a.pipeline, b.pipeline)) return false;
	return true;
}
inline bool Equal(const RenderVertexElement &a, const RenderVertexElement &b)
{
	if (!Equal(a.semantic, b.semantic)) return false;
	if (!Equal(a.semanticIndex, b.semanticIndex)) return false;
	if (!Equal(a.format, b.format)) return false;
	if (!Equal(a.byteOffset, b.byteOffset)) return false;
	return true;
}
inline bool Equal(const RenderVertexLayout &a, const RenderVertexLayout &b)
{
	if (!Equal(a.stride, b.stride)) return false;
	if (!Equal(a.elementCount, b.elementCount)) return false;
	if (!Equal(a.preTransformed, b.preTransformed)) return false;
	for (unsigned int i = 0; i < RenderVertexLayout::MAX_ELEMENT_COUNT; ++i)
		if (!Equal(a.elements[i], b.elements[i])) return false;
	return true;
}
// A range draw may vary exactly the six fields carried in RenderRigidRange.
// Deliberately compare unused vertex elements and disabled texture stages too.
inline bool EqualBindings(const NativeDrawPacket &a, const NativeDrawPacket &b)
{
	if (!Equal(a.vertexBuffer, b.vertexBuffer)) return false;
	if (!Equal(a.indexBuffer, b.indexBuffer)) return false;
	for (unsigned int i = 0; i < LEGACY_TEXTURE_STAGE_COUNT; ++i)
		if (!Equal(a.textures[i], b.textures[i])) return false;
	if (!Equal(a.vertexStride, b.vertexStride)) return false;
	if (!Equal(a.vertexOffset, b.vertexOffset)) return false;
	if (!Equal(a.indexOffset, b.indexOffset)) return false;
	if (!Equal(a.indexFormat, b.indexFormat)) return false;
	if (!Equal(a.vertexFormat, b.vertexFormat)) return false;
	// Common across many adjacent submeshes. A byte mismatch may only
	// be padding, so retain the full field comparison on that path.
	if (memcmp(&a.vertexLayout, &b.vertexLayout, sizeof(RenderVertexLayout)) != 0 &&
		!Equal(a.vertexLayout, b.vertexLayout)) return false;
	if (!Equal(a.topology, b.topology)) return false;
	if (!Equal(a.texturePresenceMask, b.texturePresenceMask)) return false;
	return Equal(a.indexed, b.indexed);
}
template<typename Range>
inline bool EqualRange(const NativeDrawPacket &a, const Range &b)
{
	if (!Equal(a.vertexCount, b.vertexCount)) return false;
	if (!Equal(a.startVertex, b.startVertex)) return false;
	if (!Equal(a.indexCount, b.indexCount)) return false;
	if (!Equal(a.startIndex, b.startIndex)) return false;
	if (!Equal(a.minimumVertexIndex, b.minimumVertexIndex)) return false;
	return Equal(a.baseVertex, b.baseVertex);
}
inline bool Equal(const NativeDrawPacket &a, const NativeDrawPacket &b)
{
	return EqualBindings(a, b) && EqualRange(a, b);
}
// Shared by complete packets and mesh commands with proven common bindings.
template<typename Range>
inline bool ValidRangeFields(const Range &p)
{
	return p.indexCount && p.indexCount % 3U == 0 && p.startIndex <= UINT_MAX - p.indexCount &&
		p.vertexCount && p.minimumVertexIndex < 65536U &&
		p.vertexCount <= 65536U - p.minimumVertexIndex &&
		static_cast<int64_t>(p.minimumVertexIndex) + p.baseVertex >= 0;
}
inline bool RangeShape(const NativeDrawPacket &p)
{
	// Ordinary instancing retains its existing eligibility. These additional
	// constraints only gate promotion to the mixed R16 triangle-list path.
	return p.indexed && p.topology == RENDER_PRIMITIVE_TRIANGLE_LIST &&
		p.indexFormat == RENDER_FORMAT_R16_UINT && !(p.indexOffset & 1U) &&
		ValidRangeFields(p);
}
inline RenderRigidRange RangeOf(const NativeDrawPacket &p)
{
	const RenderRigidRange range = { p.vertexCount, p.startVertex, p.minimumVertexIndex,
		p.indexCount, p.startIndex, p.baseVertex };
	return range;
}
inline void ApplyRange(NativeDrawPacket &p, const RenderRigidRange &range)
{
	p.vertexCount = range.vertexCount;
	p.startVertex = range.startVertex;
	p.minimumVertexIndex = range.minimumVertexIndex;
	p.indexCount = range.indexCount;
	p.startIndex = range.startIndex;
	p.baseVertex = range.baseVertex;
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
using matrix_lanes::NormalOrZeroMatrix;

// A sufficient admission proof for validation-only callers. A miss needs
// the full ordinary calculation, including its singularity threshold.
template<bool KnownNormalOrZero = false>
inline bool BoundedNonsingularWorld(const float *m)
{
	// Bound the first three rows by 4. Translation may be any finite
	// magnitude. Keep exceptional lanes on the ordinary scalar path.
	const __m128i magnitude = _mm_set1_epi32(0x7fffffff);
	const __m128i four = _mm_set1_epi32(0x40800000);
	const __m128i a = _mm_and_si128(_mm_castps_si128(_mm_loadu_ps(m)), magnitude);
	const __m128i b = _mm_and_si128(_mm_castps_si128(_mm_loadu_ps(m + 4)), magnitude);
	const __m128i c = _mm_and_si128(_mm_castps_si128(_mm_loadu_ps(m + 8)), magnitude);
	const __m128i large = _mm_or_si128(_mm_cmpgt_epi32(a, four),
		_mm_or_si128(_mm_cmpgt_epi32(b, four), _mm_cmpgt_epi32(c, four)));
	if (_mm_movemask_epi8(large) || (!KnownNormalOrZero && !NormalOrZeroMatrix(m, 16))) return false;

	// Same expansion as BuildLegacyInverseTransposeNormalMatrix. Each
	// cofactor is at most 32 and the six absolute triple products sum
	// to at most 384. Even five rounded operations per term at 2^-23
	// relative error change the sum by less than 0.00024. Requiring
	// |det| >= 2^-10 keeps both evaluations safely above 1e-6, even
	// with contraction or directed rounding. The inverse entries cannot
	// overflow. There is no need to divide or build the other six cofactors.
	const float c00 = m[5] * m[10] - m[6] * m[9];
	const float c10 = m[6] * m[8] - m[4] * m[10];
	const float c20 = m[4] * m[9] - m[5] * m[8];
	const float det = m[0] * c00 + m[1] * c10 + m[2] * c20;
	return det >= 1.0f / 1024.0f || det <= -1.0f / 1024.0f;
}
#endif

template<unsigned int Count>
inline bool FiniteMatrix(const float *p)
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	if (NormalOrZeroMatrix(p, Count)) return true;
#endif
	for (unsigned int i = 0; i < Count; ++i)
		if (!(p[i] <= FLT_MAX && p[i] >= -FLT_MAX)) return false;
	return true;
}
} // namespace rigid_instancing_detail

inline bool RigidInstancingPacketEqual(const NativeDrawPacket &a,
	const NativeDrawPacket &b)
{ return rigid_instancing_detail::Equal(a, b); }

inline bool RigidInstancingSharedStateEqual(const LegacyLogicalState &a,
	const LegacyLogicalState &b)
{ return rigid_instancing_detail::Equal(a, b); }

// Admit exactly the colored36 and no-diffuse32 unweighted declarations.
inline bool IsRigidInstancingLayout(const RenderVertexLayout &layout)
{
	const bool colored = layout.stride == 36 && layout.elementCount == 4;
	const bool noDiffuse = layout.stride == 32 && layout.elementCount == 3;
	if (layout.preTransformed || (!colored && !noDiffuse)) return false;
	const RenderVertexSemantic semantic[4] = { RENDER_VERTEX_SEMANTIC_POSITION,
		RENDER_VERTEX_SEMANTIC_NORMAL, RENDER_VERTEX_SEMANTIC_DIFFUSE,
		RENDER_VERTEX_SEMANTIC_TEXTURE_COORDINATE };
	const RenderVertexDataFormat format[4] = { RENDER_VERTEX_DATA_FLOAT3,
		RENDER_VERTEX_DATA_FLOAT3, RENDER_VERTEX_DATA_COLOR_BGRA8,
		RENDER_VERTEX_DATA_FLOAT2 };
	const unsigned int offset[4] = { 0, 12, 24, 28 };
	for (unsigned int i = 0; i < layout.elementCount; ++i)
	{
		// The no-diffuse stream omits COLOR0 and packs TEXCOORD0 at24.
		const unsigned int declaration = noDiffuse && i == 2 ? 3 : i;
		const unsigned int byteOffset = noDiffuse && i == 2 ? 24 : offset[i];
		if (layout.elements[i].semantic != semantic[declaration] ||
			layout.elements[i].semanticIndex != 0 ||
			layout.elements[i].format != format[declaration] ||
			layout.elements[i].byteOffset != byteOffset) return false;
	}
	return true;
}

// Returns the exact padded ordinary normal upload while validating the world.
// Callers must use the output only on success. No arithmetic is duplicated or
// reordered relative to BuildLegacyInverseTransposeNormalMatrix.
inline bool RigidInstancingWorldValid(const RenderMatrix4 &world,
	float normal[12])
{
	if (normal == 0 || !rigid_instancing_detail::FiniteMatrix<16>(world.values)) return false;
	if (!BuildLegacyInverseTransposeNormalMatrix(world, normal)) return false;
	return rigid_instancing_detail::FiniteMatrix<12>(normal);
}

inline bool RigidInstancingWorldValid(const RenderMatrix4 &world)
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	if (rigid_instancing_detail::BoundedNonsingularWorld(world.values)) return true;
#endif
	float normal[12];
	return RigidInstancingWorldValid(world, normal);
}

inline bool RigidInstancingDrawEligible(const NativeDrawPacket &packet,
	const LegacyLogicalState &state)
{
	return packet.indexed && packet.indexCount != 0 &&
		packet.vertexCount != 0 && packet.vertexStride == packet.vertexLayout.stride &&
		packet.vertexFormat == RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1 &&
		packet.topology == RENDER_PRIMITIVE_TRIANGLE_LIST &&
		IsRigidInstancingLayout(packet.vertexLayout) &&
		state.pipeline.vertexProgram == RENDER_LEGACY_VERTEX_FIXED_FUNCTION &&
		state.pipeline.pixelProgram == RENDER_LEGACY_PIXEL_FIXED_FUNCTION &&
		!state.pipeline.blend.blendEnable && !state.pipeline.alphaTestEnable &&
		!state.pipeline.nPatchEnable && RigidInstancingWorldValid(state.constants.world);
}

inline bool RigidInstancingCompatible(const NativeDrawPacket &a,
	const LegacyLogicalState &stateA, uint64_t epochA,
	const NativeDrawPacket &b, const LegacyLogicalState &stateB, uint64_t epochB)
{
	return epochA == epochB && RigidInstancingPacketEqual(a, b) &&
		RigidInstancingSharedStateEqual(stateA, stateB);
}
} }
#endif
