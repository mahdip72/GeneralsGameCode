#include "Renderer/RendererDevice.h"
#include "Renderer/NormalMatrixSubgroupCache.h"
#include "Renderer/OffscreenBenchmark.h"
#include "Renderer/BenchmarkFrameIntegrity.h"
#include "Renderer/RigidInstancingPolicy.h"
#include "Renderer/ShadowBatchPolicy.h"
#include "Renderer/ImmutableShadowBatch.h"
#include "ImmutableShadowPlan.h"
#include "Lib/FrameTimingDiagnostics.h"

#include <windows.h>
#include "Lib/NativePerformanceWin.h"
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3d11sdklayers.h>
#include <dxgi1_2.h>

#include "D3D11ResultTranslation.h"
#include "D3D11GpuFrameTiming.h"
#include "PresentFrameTiming.h"
#include "OffscreenBenchmarkCapture.h"
#include "IndexedDrawValidationCache.h"
#include "D3D11PackedIndices.h"
#include "D3D11RigidRangeProof.h"
#include "D3D11BatchTransforms.h"
#include "DeferredSpritePack.h"
#include "RigidRangePacking.h"
#include "MultiplyMatrices.h"
#include "TransformConstantArenaPolicy.h"
#include "LegacyFixedFunctionPS.h"
#include "LegacyFixedFunctionVS.h"
#include "LegacyWaterFlatPS.h"
#include "LegacyWaterRiverPS.h"
#include "LegacySeaWaveVS.h"
#include "LegacySeaWavePS.h"
#include "LegacyTerrainBasePS.h"
#include "LegacyTerrainNoisePS.h"
#include "LegacyTerrainNoise2PS.h"
#include "LegacyRoadNoise2PS.h"
#include "LegacyFlatTerrainBase0PS.h"
#include "LegacyFlatTerrainBasePS.h"
#include "LegacyFlatTerrainNoisePS.h"
#include "LegacyFlatTerrainNoise2PS.h"
#include "LegacyTexturedFixed1PS.h"
#include "LegacyModulatePS.h"
#include "D3D11Modulation.h"
#include "LegacyTexturedFixed2PS.h"
#include "LegacyTexturedPS.h"
#include "LegacyTexturedVS.h"
#include "LegacyTexturedUnweightedVS.h"
#include "LegacyRigidInstancedVS.h"
#include "LegacyRigidPalettedVS.h"
#include "LegacyRigidLitPalettedVS.h"
#include "ShadowVolumeVS.h"
#include "PresentationColorTransformPS.h"
#include "PresentationColorTransformVS.h"

#include <algorithm>
#include <float.h>
#include <stddef.h>
#include <limits.h>
#include <new>
#include <stdio.h>
#include <string.h>
#include <type_traits>
#include <typeinfo>
#include <vector>
#if defined(_M_X64) && !defined(_M_ARM64EC)
#include <emmintrin.h>
#endif

namespace rts
{
namespace render
{
namespace
{
const unsigned int RESOURCE_CAPACITY = 4096;
const unsigned int STATE_CACHE_CAPACITY = 256;
const unsigned int TRANSFORM_CONSTANT_BUFFER_COUNT = 64;
const unsigned int TERRAIN_PIXEL_PROGRAM_COUNT = 8;
const unsigned int LEGACY_VERTEX_LAYOUT_PRETRANSFORMED = 0x80000000U;
// The low layout-flag bits retain the historical normal/diffuse/specular
// contract. Weighted stream presence is carried in the high byte which is
// published to the shader through VertexLayoutParameters.w.
const unsigned int LEGACY_VERTEX_LAYOUT_BLEND_WEIGHT0 = 1U << 16;
const unsigned int LEGACY_VERTEX_LAYOUT_BLEND_WEIGHT1 = 1U << 17;
const unsigned int LEGACY_VERTEX_LAYOUT_BLEND_INDEX = 1U << 18;
const unsigned int MAX_TEXTURE_REFRESH_SUBRESOURCES = 4096;
const size_t MAX_TEXTURE_REFRESH_BYTES = 256U * 1024U * 1024U;

bool Checked_Multiply(size_t left, size_t right, size_t *result)
{
	if (result == 0 || (left != 0 && right >
		static_cast<size_t>(-1) / left))
	{
		return false;
	}
	*result = left * right;
	return true;
}

enum ResourceKind
{
	RESOURCE_NONE,
	RESOURCE_BUFFER,
	RESOURCE_TEXTURE
};

struct BufferByteRange
{
	size_t begin;
	size_t end;
};

bool IsBufferRangeInitialized(const std::vector<BufferByteRange> &ranges,
	size_t begin, size_t end)
{
	if (ranges.size() == 1)
		return ranges.front().begin <= begin && ranges.front().end >= end;
	// ApplyBufferRangeUpdate keeps sorted, disjoint intervals and merges
	// touching writes. Find the last interval whose beginning is <= begin.
	size_t first = 0;
	size_t last = ranges.size();
	while (first < last)
	{
		const size_t middle = first + (last - first) / 2;
		if (ranges[middle].begin <= begin) first = middle + 1;
		else last = middle;
	}
	return first != 0 && ranges[first - 1].end >= end;
}

bool PrepareBufferRangeUpdate(std::vector<BufferByteRange> *ranges,
	size_t begin, size_t end, bool discard)
{
	if (ranges == 0 || begin >= end)
	{
		return false;
	}
	size_t requiredCapacity = discard ? 1 : ranges->size();
	bool mergesExisting = false;
	if (!discard && !ranges->empty())
	{
		const BufferByteRange &last = ranges->back();
		if (begin >= last.begin && begin <= last.end)
		{
			mergesExisting = true;
		}
		else
		{
			for (size_t index = 0; index < ranges->size(); ++index)
			{
				if ((*ranges)[index].end >= begin &&
					(*ranges)[index].begin <= end)
				{
					mergesExisting = true;
					break;
				}
			}
		}
	}
	if (!discard && !mergesExisting)
	{
		++requiredCapacity;
	}
	try
	{
		if (ranges->capacity() < requiredCapacity)
		{
			ranges->reserve(requiredCapacity);
		}
	}
	catch (...)
	{
		return false;
	}
	return true;
}

void ApplyBufferRangeUpdate(std::vector<BufferByteRange> *ranges,
	size_t begin, size_t end, bool discard)
{
	if (discard)
	{
		ranges->clear();
		ranges->push_back(BufferByteRange{ begin, end });
		return;
	}
	if (!ranges->empty())
	{
		BufferByteRange &last = ranges->back();
		if (begin >= last.begin && begin <= last.end)
		{
			if (end > last.end) last.end = end;
			return;
		}
	}
	size_t first = 0;
	while (first < ranges->size() && (*ranges)[first].end < begin)
	{
		++first;
	}
	size_t mergedBegin = begin;
	size_t mergedEnd = end;
	size_t last = first;
	while (last < ranges->size() && (*ranges)[last].begin <= mergedEnd)
	{
		if ((*ranges)[last].begin < mergedBegin)
		{
			mergedBegin = (*ranges)[last].begin;
		}
		if ((*ranges)[last].end > mergedEnd)
		{
			mergedEnd = (*ranges)[last].end;
		}
		++last;
	}
	if (first == last)
	{
		ranges->insert(ranges->begin() + first,
			BufferByteRange{ begin, end });
		return;
	}
	(*ranges)[first] = BufferByteRange{ mergedBegin, mergedEnd };
	ranges->erase(ranges->begin() + first + 1, ranges->begin() + last);
}

RenderResult TranslateResult(HRESULT result)
{
	return detail::TranslateD3D11Result(result);
}

HRESULT TranslateInjectedFault(RenderResult result)
{
	switch (result)
	{
	case RENDER_RESULT_INVALID_ARGUMENT:
		return E_INVALIDARG;
	case RENDER_RESULT_UNSUPPORTED:
		return DXGI_ERROR_UNSUPPORTED;
	case RENDER_RESULT_OUT_OF_MEMORY:
		return E_OUTOFMEMORY;
	case RENDER_RESULT_DEVICE_REMOVED:
		return DXGI_ERROR_DEVICE_REMOVED;
	default:
		return E_FAIL;
	}
}

DXGI_FORMAT TranslateFormat(RenderFormat format)
{
	switch (format)
	{
	case RENDER_FORMAT_R8G8B8A8_UNORM:
		return DXGI_FORMAT_R8G8B8A8_UNORM;
	case RENDER_FORMAT_B8G8R8A8_UNORM:
		return DXGI_FORMAT_B8G8R8A8_UNORM;
	case RENDER_FORMAT_D24_UNORM_S8_UINT:
		return DXGI_FORMAT_D24_UNORM_S8_UINT;
	case RENDER_FORMAT_R16_UINT:
		return DXGI_FORMAT_R16_UINT;
	case RENDER_FORMAT_R32_UINT:
		return DXGI_FORMAT_R32_UINT;
	case RENDER_FORMAT_R8G8_SNORM:
		return DXGI_FORMAT_R8G8_SNORM;
	default:
		return DXGI_FORMAT_UNKNOWN;
	}
}

unsigned int TextureBytesPerPixel(RenderFormat format)
{
	switch (format)
	{
	case RENDER_FORMAT_R8G8B8A8_UNORM:
	case RENDER_FORMAT_B8G8R8A8_UNORM:
	case RENDER_FORMAT_D24_UNORM_S8_UINT:
	case RENDER_FORMAT_R32_UINT:
		return 4;
	case RENDER_FORMAT_R16_UINT:
	case RENDER_FORMAT_R8G8_SNORM:
		return 2;
	default:
		return 0;
	}
}

bool EqualTextureDescriptors(const TextureDescriptor &left,
	const TextureDescriptor &right)
{
	return left.width == right.width && left.height == right.height &&
		left.mipCount == right.mipCount && left.arrayCount == right.arrayCount &&
		left.dimension == right.dimension && left.format == right.format &&
		left.binding == right.binding && left.usage == right.usage;
}

RenderFormat TranslateBackBufferFormat(DXGI_FORMAT format)
{
	switch (format)
	{
	case DXGI_FORMAT_R8G8B8A8_UNORM:
		return RENDER_FORMAT_R8G8B8A8_UNORM;
	case DXGI_FORMAT_B8G8R8A8_UNORM:
		return RENDER_FORMAT_B8G8R8A8_UNORM;
	default:
		return RENDER_FORMAT_UNKNOWN;
	}
}

D3D11_COMPARISON_FUNC TranslateComparison(RenderCompareFunction function)
{
	static const D3D11_COMPARISON_FUNC values[] = {
		D3D11_COMPARISON_NEVER, D3D11_COMPARISON_LESS,
		D3D11_COMPARISON_EQUAL, D3D11_COMPARISON_LESS_EQUAL,
		D3D11_COMPARISON_GREATER, D3D11_COMPARISON_NOT_EQUAL,
		D3D11_COMPARISON_GREATER_EQUAL, D3D11_COMPARISON_ALWAYS
	};
	return values[static_cast<unsigned int>(function) < 8 ? function : 0];
}

D3D11_BLEND TranslateBlend(RenderBlendFactor factor)
{
	static const D3D11_BLEND values[] = {
		D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_SRC_COLOR,
		D3D11_BLEND_INV_SRC_COLOR, D3D11_BLEND_SRC_ALPHA,
		D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_DEST_ALPHA,
		D3D11_BLEND_INV_DEST_ALPHA, D3D11_BLEND_DEST_COLOR,
		D3D11_BLEND_INV_DEST_COLOR
	};
	return values[static_cast<unsigned int>(factor) < 10 ? factor : 0];
}

D3D11_BLEND TranslateAlphaBlend(RenderBlendFactor factor)
{
	switch (factor)
	{
	case RENDER_BLEND_SOURCE_COLOR:
		return D3D11_BLEND_SRC_ALPHA;
	case RENDER_BLEND_INVERSE_SOURCE_COLOR:
		return D3D11_BLEND_INV_SRC_ALPHA;
	case RENDER_BLEND_DESTINATION_COLOR:
		return D3D11_BLEND_DEST_ALPHA;
	case RENDER_BLEND_INVERSE_DESTINATION_COLOR:
		return D3D11_BLEND_INV_DEST_ALPHA;
	default:
		return TranslateBlend(factor);
	}
}

D3D11_BLEND_OP TranslateBlendOperation(RenderBlendOperation operation)
{
	static const D3D11_BLEND_OP values[] = {
		D3D11_BLEND_OP_ADD, D3D11_BLEND_OP_SUBTRACT,
		D3D11_BLEND_OP_REV_SUBTRACT, D3D11_BLEND_OP_MIN,
		D3D11_BLEND_OP_MAX
	};
	return values[static_cast<unsigned int>(operation) < 5 ? operation : 0];
}

D3D11_STENCIL_OP TranslateStencilOperation(RenderStencilOperation operation)
{
	static const D3D11_STENCIL_OP values[] = {
		D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_ZERO,
		D3D11_STENCIL_OP_REPLACE, D3D11_STENCIL_OP_INCR_SAT,
		D3D11_STENCIL_OP_DECR_SAT, D3D11_STENCIL_OP_INVERT,
		D3D11_STENCIL_OP_INCR, D3D11_STENCIL_OP_DECR
	};
	return values[static_cast<unsigned int>(operation) < 8 ? operation : 0];
}

D3D11_TEXTURE_ADDRESS_MODE TranslateAddressMode(RenderTextureAddressMode mode)
{
	static const D3D11_TEXTURE_ADDRESS_MODE values[] = {
		D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_MIRROR,
		D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_BORDER
	};
	return values[static_cast<unsigned int>(mode) < 4 ? mode : 0];
}

D3D11_FILTER TranslateFilter(const LegacySamplerState &sampler)
{
	if (sampler.minification == RENDER_TEXTURE_FILTER_ANISOTROPIC ||
		sampler.magnification == RENDER_TEXTURE_FILTER_ANISOTROPIC ||
		sampler.mipmapping == RENDER_TEXTURE_FILTER_ANISOTROPIC)
	{
		return D3D11_FILTER_ANISOTROPIC;
	}
	const unsigned int bits =
		(sampler.minification == RENDER_TEXTURE_FILTER_LINEAR ? 4U : 0U) |
		(sampler.magnification == RENDER_TEXTURE_FILTER_LINEAR ? 2U : 0U) |
		(sampler.mipmapping == RENDER_TEXTURE_FILTER_LINEAR ? 1U : 0U);
	static const D3D11_FILTER values[] = {
		D3D11_FILTER_MIN_MAG_MIP_POINT,
		D3D11_FILTER_MIN_MAG_POINT_MIP_LINEAR,
		D3D11_FILTER_MIN_POINT_MAG_LINEAR_MIP_POINT,
		D3D11_FILTER_MIN_POINT_MAG_MIP_LINEAR,
		D3D11_FILTER_MIN_LINEAR_MAG_MIP_POINT,
		D3D11_FILTER_MIN_LINEAR_MAG_POINT_MIP_LINEAR,
		D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT,
		D3D11_FILTER_MIN_MAG_MIP_LINEAR
	};
	return values[bits];
}

struct BlendStateEntry
{
	D3D11_BLEND_DESC descriptor;
	ID3D11BlendState *state;
	unsigned int lastUsedSerial;
};

struct DepthStencilStateEntry
{
	D3D11_DEPTH_STENCIL_DESC descriptor;
	ID3D11DepthStencilState *state;
	unsigned int lastUsedSerial;
};

struct RasterizerStateEntry
{
	D3D11_RASTERIZER_DESC descriptor;
	ID3D11RasterizerState *state;
	unsigned int lastUsedSerial;
};

struct SamplerStateEntry
{
	D3D11_SAMPLER_DESC descriptor;
	ID3D11SamplerState *state;
	unsigned int lastUsedSerial;
};

struct InputLayoutEntry
{
	LegacyVertexLayout descriptor;
	ID3D11InputLayout *layout;
	unsigned int layoutFlags;
	unsigned int lastUsedSerial;
};

DXGI_FORMAT TranslateVertexDataFormat(LegacyVertexDataFormat format)
{
	switch (format)
	{
	case RENDER_VERTEX_DATA_FLOAT1: return DXGI_FORMAT_R32_FLOAT;
	case RENDER_VERTEX_DATA_FLOAT2: return DXGI_FORMAT_R32G32_FLOAT;
	case RENDER_VERTEX_DATA_FLOAT3: return DXGI_FORMAT_R32G32B32_FLOAT;
	case RENDER_VERTEX_DATA_FLOAT4: return DXGI_FORMAT_R32G32B32A32_FLOAT;
	case RENDER_VERTEX_DATA_COLOR_BGRA8: return DXGI_FORMAT_B8G8R8A8_UNORM;
	case RENDER_VERTEX_DATA_UBYTE4: return DXGI_FORMAT_R8G8B8A8_UINT;
	// DXGI has no B8G8R8A8_UINT variant. LASTBETA packed-color is a four-byte
	// integer stream, so bind it as the byte-equivalent UINT declaration; the
	// neutral decoder keeps the source spelling distinct from UBYTE4.
	case RENDER_VERTEX_DATA_PACKED_COLOR: return DXGI_FORMAT_R8G8B8A8_UINT;
	default: return DXGI_FORMAT_UNKNOWN;
	}
}

unsigned int VertexDataByteCount(LegacyVertexDataFormat format)
{
	static const unsigned int sizes[] = { 4, 8, 12, 16, 4, 4, 4 };
	return static_cast<unsigned int>(format) <
		static_cast<unsigned int>(sizeof(sizes) / sizeof(sizes[0])) ?
		sizes[format] : 0;
}

bool EqualVertexLayouts(const LegacyVertexLayout &left,
	const LegacyVertexLayout &right)
{
	if (left.stride != right.stride ||
		left.elementCount != right.elementCount ||
		left.preTransformed != right.preTransformed)
	{
		return false;
	}
	for (unsigned int index = 0; index < left.elementCount; ++index)
	{
		const LegacyVertexElement &a = left.elements[index];
		const LegacyVertexElement &b = right.elements[index];
		if (a.semantic != b.semantic || a.semanticIndex != b.semanticIndex ||
			a.format != b.format || a.byteOffset != b.byteOffset)
		{
			return false;
		}
	}
	return true;
}

unsigned int LegacyVertexLayoutFlags(const LegacyVertexLayout &layout)
{
	unsigned int flags = 0;
	for (unsigned int index = 0; index < layout.elementCount; ++index)
	{
		switch (layout.elements[index].semantic)
		{
		case RENDER_VERTEX_SEMANTIC_NORMAL: flags |= 1U; break;
		case RENDER_VERTEX_SEMANTIC_DIFFUSE: flags |= 2U; break;
		case RENDER_VERTEX_SEMANTIC_SPECULAR: flags |= 4U; break;
		case RENDER_VERTEX_SEMANTIC_BLEND_WEIGHT:
			if (layout.elements[index].semanticIndex == 0U)
			{
				flags |= LEGACY_VERTEX_LAYOUT_BLEND_WEIGHT0;
			}
			else if (layout.elements[index].semanticIndex == 1U)
			{
				flags |= LEGACY_VERTEX_LAYOUT_BLEND_WEIGHT1;
			}
			break;
		case RENDER_VERTEX_SEMANTIC_BLEND_INDEX:
			flags |= LEGACY_VERTEX_LAYOUT_BLEND_INDEX;
			break;
		case RENDER_VERTEX_SEMANTIC_TEXTURE_COORDINATE:
			flags |= 1U << (8 + layout.elements[index].semanticIndex);
			break;
		default: break;
		}
	}
	if (layout.preTransformed)
	{
		flags |= LEGACY_VERTEX_LAYOUT_PRETRANSFORMED;
	}
	return flags;
}

bool HasBlendVertexSemantics(const LegacyVertexLayout &layout)
{
	for (unsigned int index = 0; index < layout.elementCount; ++index)
	{
		if (layout.elements[index].semantic == RENDER_VERTEX_SEMANTIC_BLEND_WEIGHT ||
			layout.elements[index].semantic == RENDER_VERTEX_SEMANTIC_BLEND_INDEX)
		{
			return true;
		}
	}
	return false;
}

bool FitsVertexStride(const LegacyVertexLayout &layout, unsigned int offset,
	unsigned int byteCount)
{
	return offset <= layout.stride && byteCount <= layout.stride - offset;
}

struct ResourceSlot
{
	ResourceSlot() : resource(0), view(0), renderTarget(0), depthStencil(0),
		kind(RESOURCE_NONE),
		usage(RENDER_USAGE_DEFAULT), binding(0), byteCount(0),
		gpuAuthoritative(false), bufferContentValid(false), bufferContentVersion(0)
	{
	}

	ID3D11Resource *resource;
	ID3D11ShaderResourceView *view;
	ID3D11RenderTargetView *renderTarget;
	ID3D11DepthStencilView *depthStencil;
	ResourceKind kind;
	RenderUsage usage;
	unsigned int binding;
	size_t byteCount;
	// A resource populated by a GPU copy has no trustworthy CPU shadow.  Keep
	// that distinction explicit so device recovery cannot silently restore the
	// texture contents from data that predates the copy.
	bool gpuAuthoritative;
	// Buffer descriptors survive recovery, but their bytes do not. Consumers
	// must republish before a recovered buffer can be rebound.
	bool bufferContentValid;
	// Stop retaining packed copies for this slot once its 32-bit key wraps.
	bool bufferVersionWrapped = false;
	unsigned int bufferContentVersion;
	BufferDescriptor bufferDescriptor;
	TextureDescriptor textureDescriptor;
	// Immutable buffers cannot be republished through updateBufferResource.
	// Retain their explicit creation source only; mutable buffers retain none.
	std::vector<unsigned char> immutableBufferRecoverySource;
	// Mutable image supports safe dynamic PRESERVE uploads and exact draw-range
	// validation. It is discarded on recovery and is not a recovery source.
	std::vector<unsigned char> bufferImage;
	// Bytes at and above this offset are already zero in the CPU mirror.
	// This is independent of GPU validity, which can be revoked by a null Map.
	size_t bufferImageZeroFrom = size_t(-1);
	std::vector<BufferByteRange> initializedBufferRanges;
	std::vector<unsigned char> shadow;
	std::vector<size_t> subresourceOffsets;
	std::vector<size_t> subresourceRowPitches;
	std::vector<size_t> subresourceSlicePitches;
};

struct LegacyTransformConstants
{
	float worldViewProjection[16];
	float worldView[16];
	float fogColor[4];
	float fogParameters[4];
	unsigned int alphaTestParameters[4];
	unsigned int textureColorParameters[LEGACY_TEXTURE_STAGE_COUNT][4];
	unsigned int textureAlphaParameters[LEGACY_TEXTURE_STAGE_COUNT][4];
	unsigned int textureModifierParameters[LEGACY_TEXTURE_STAGE_COUNT][4];
	float textureBumpParameters0[LEGACY_TEXTURE_STAGE_COUNT][4];
	float textureBumpParameters1[LEGACY_TEXTURE_STAGE_COUNT][4];
	float textureFactor[4];
	float world[16];
	float textureTransforms[LEGACY_TEXTURE_STAGE_COUNT][16];
	float materialDiffuse[4];
	float materialAmbient[4];
	float materialSpecular[4];
	float materialEmissive[4];
	float materialSpecularPower[4];
	struct Lighting
	{
		float globalAmbient[4];
		float lightDiffuse[LEGACY_LIGHT_COUNT][4];
		float lightAmbient[LEGACY_LIGHT_COUNT][4];
		float lightSpecular[LEGACY_LIGHT_COUNT][4];
		float lightPositionAndType[LEGACY_LIGHT_COUNT][4];
		float lightDirectionAndEnabled[LEGACY_LIGHT_COUNT][4];
		float lightAttenuation[LEGACY_LIGHT_COUNT][4];
		float lightSpotParameters[LEGACY_LIGHT_COUNT][4];
	} lighting;
	unsigned int lightingParameters[4];
	unsigned int vertexLayoutParameters[4];
	float viewportParameters[4];
	unsigned int programParameters[4];
	float vertexShaderConstants[LEGACY_VERTEX_CONSTANT_COUNT][4];
	float pixelShaderConstants[LEGACY_PIXEL_CONSTANT_COUNT][4];
	float view[16];
	// Each row of a row-major float3x3 occupies one 16-byte constant-buffer
	// register. Keep the fourth component of each row as explicit padding.
	float worldNormalMatrix[12];
	float worldViewNormalMatrix[12];
	float clipPlanes[LEGACY_CLIP_PLANE_COUNT][4];
	unsigned int clipPlaneParameters[4];
	unsigned int fogStateParameters[4];
};

// b0 holds one such record. The lit rigid shader indexes an array of them at b2.
static_assert(LEGACY_LIGHT_COUNT == 4 && sizeof(LegacyTransformConstants::Lighting) == 29 * 16 &&
	offsetof(LegacyTransformConstants, lighting) == 1488, "Legacy lighting shader layout");

inline void PackLegacyLighting(LegacyTransformConstants::Lighting &shaderConstants,
	const RenderFloat4 &ambient, const LegacyLightState *lights)
{
	shaderConstants.globalAmbient[0] = ambient.x;
	shaderConstants.globalAmbient[1] = ambient.y;
	shaderConstants.globalAmbient[2] = ambient.z;
	shaderConstants.globalAmbient[3] = ambient.w;
	for (unsigned int lightIndex = 0; lightIndex < LEGACY_LIGHT_COUNT;
		++lightIndex)
	{
		const LegacyLightState &light = lights[lightIndex];
		shaderConstants.lightDiffuse[lightIndex][0] = light.diffuse.x;
		shaderConstants.lightDiffuse[lightIndex][1] = light.diffuse.y;
		shaderConstants.lightDiffuse[lightIndex][2] = light.diffuse.z;
		shaderConstants.lightDiffuse[lightIndex][3] = light.diffuse.w;
		shaderConstants.lightAmbient[lightIndex][0] = light.ambient.x;
		shaderConstants.lightAmbient[lightIndex][1] = light.ambient.y;
		shaderConstants.lightAmbient[lightIndex][2] = light.ambient.z;
		shaderConstants.lightAmbient[lightIndex][3] = light.ambient.w;
		shaderConstants.lightSpecular[lightIndex][0] = light.specular.x;
		shaderConstants.lightSpecular[lightIndex][1] = light.specular.y;
		shaderConstants.lightSpecular[lightIndex][2] = light.specular.z;
		shaderConstants.lightSpecular[lightIndex][3] = light.specular.w;
		shaderConstants.lightPositionAndType[lightIndex][0] = light.position.x;
		shaderConstants.lightPositionAndType[lightIndex][1] = light.position.y;
		shaderConstants.lightPositionAndType[lightIndex][2] = light.position.z;
		shaderConstants.lightPositionAndType[lightIndex][3] =
			static_cast<float>(light.type);
		shaderConstants.lightDirectionAndEnabled[lightIndex][0] = light.direction.x;
		shaderConstants.lightDirectionAndEnabled[lightIndex][1] = light.direction.y;
		shaderConstants.lightDirectionAndEnabled[lightIndex][2] = light.direction.z;
		shaderConstants.lightDirectionAndEnabled[lightIndex][3] =
			light.enabled ? 1.0f : 0.0f;
		shaderConstants.lightAttenuation[lightIndex][0] = light.range;
		shaderConstants.lightAttenuation[lightIndex][1] = light.attenuation0;
		shaderConstants.lightAttenuation[lightIndex][2] = light.attenuation1;
		shaderConstants.lightAttenuation[lightIndex][3] = light.attenuation2;
		shaderConstants.lightSpotParameters[lightIndex][0] = light.theta;
		shaderConstants.lightSpotParameters[lightIndex][1] = light.phi;
		shaderConstants.lightSpotParameters[lightIndex][2] = light.falloff;
		shaderConstants.lightSpotParameters[lightIndex][3] = 0.0f;
	}
}

struct PresentationColorConstants
{
	float gamma;
	float brightness;
	float contrast;
	float limit;
};

// Match the unchanged HLSL b0 layout, including padded float3x3 rows.
typedef char TransformConstantArenaLayoutProof[
	(sizeof(float) == 4 && sizeof(unsigned int) == 4 &&
	 sizeof(LegacyTransformConstants) == detail::TransformConstantArenaPolicy::PAYLOAD_BYTES &&
	 offsetof(LegacyTransformConstants, vertexShaderConstants) == 2016 &&
	 offsetof(LegacyTransformConstants, pixelShaderConstants) == 2560 &&
	 offsetof(LegacyTransformConstants, view) == 2688 &&
	 offsetof(LegacyTransformConstants, worldNormalMatrix) == 2752 &&
	 offsetof(LegacyTransformConstants, worldViewNormalMatrix) == 2800 &&
	 offsetof(LegacyTransformConstants, clipPlanes) == 2848 &&
	 offsetof(LegacyTransformConstants, fogStateParameters) == 2960) ? 1 : -1];

using detail::MultiplyMatrices;

bool IsSeaWaveVertexLayout(const LegacyVertexLayout &layout)
{
	if (layout.stride != 24 || layout.elementCount != 3 ||
		layout.preTransformed)
	{
		return false;
	}
	const LegacyVertexElement &position = layout.elements[0];
	const LegacyVertexElement &diffuse = layout.elements[1];
	const LegacyVertexElement &texture = layout.elements[2];
	return position.semantic == RENDER_VERTEX_SEMANTIC_POSITION &&
		position.semanticIndex == 0 &&
		position.format == RENDER_VERTEX_DATA_FLOAT3 &&
		position.byteOffset == 0 &&
		diffuse.semantic == RENDER_VERTEX_SEMANTIC_DIFFUSE &&
		diffuse.semanticIndex == 0 &&
		diffuse.format == RENDER_VERTEX_DATA_COLOR_BGRA8 &&
		diffuse.byteOffset == 12 &&
		texture.semantic == RENDER_VERTEX_SEMANTIC_TEXTURE_COORDINATE &&
		texture.semanticIndex == 0 &&
		texture.format == RENDER_VERTEX_DATA_FLOAT2 &&
		texture.byteOffset == 16;
}

// Called only for the single-stage fixed-function pixel path. Texture type
// can change after pipeline binding, so PSModulate still uses SampleLegacyTexture.
bool CanUseModulationShader(const LegacyPipelineState &pipeline, unsigned int textureMask)
{
	const LegacyTextureStageState &s = pipeline.textureStages[0];
	return (textureMask & 1U) != 0 && pipeline.vertexProgram == RENDER_LEGACY_VERTEX_FIXED_FUNCTION &&
		s.colorOperation == RENDER_TEXTURE_OP_MODULATE && s.alphaOperation == RENDER_TEXTURE_OP_MODULATE &&
		s.colorArgument1 == RENDER_TEXTURE_ARG_TEXTURE && s.alphaArgument1 == RENDER_TEXTURE_ARG_TEXTURE &&
		(s.colorArgument2 == RENDER_TEXTURE_ARG_DIFFUSE || s.colorArgument2 == RENDER_TEXTURE_ARG_CURRENT) &&
		(s.alphaArgument2 == RENDER_TEXTURE_ARG_DIFFUSE || s.alphaArgument2 == RENDER_TEXTURE_ARG_CURRENT) &&
		s.resultArgument == RENDER_TEXTURE_ARG_CURRENT &&
		!s.colorArgument0Complement && !s.colorArgument0AlphaReplicate &&
		!s.colorArgument1Complement && !s.colorArgument1AlphaReplicate &&
		!s.colorArgument2Complement && !s.colorArgument2AlphaReplicate &&
		!s.alphaArgument0Complement && !s.alphaArgument0AlphaReplicate &&
		!s.alphaArgument1Complement && !s.alphaArgument1AlphaReplicate &&
		!s.alphaArgument2Complement && !s.alphaArgument2AlphaReplicate &&
		!s.textureCoordinateIndex && !s.cameraSpacePosition && !s.cameraSpaceNormal &&
		!s.cameraSpaceReflectionVector && !s.textureTransformEnable && !s.projectedCoordinates;
}

unsigned int CountActiveFixedFunctionStages(
	const LegacyPipelineState &pipeline)
{
	unsigned int count = 0;
	while (count < LEGACY_TEXTURE_STAGE_COUNT &&
		pipeline.textureStages[count].colorOperation !=
			RENDER_TEXTURE_OP_DISABLE)
	{
		++count;
	}
	return count;
}

bool CanDisableLegacyPixelShader(const LegacyPipelineState &pipeline)
{
	if ((pipeline.blend.colorWriteMask & 0x0fU) != 0U ||
		pipeline.alphaTestEnable)
	{
		return false;
	}
	// These shaders only produce color and share the optional alpha-test
	// discard. They do not write depth/coverage or have UAV side effects;
	// clipping is still performed by the vertex shader's SV_ClipDistance.
	// Keep an explicit allowlist so a future program is not silently skipped.
	switch (pipeline.pixelProgram)
	{
	case RENDER_LEGACY_PIXEL_FIXED_FUNCTION:
	case RENDER_LEGACY_PIXEL_WATER_FLAT:
	case RENDER_LEGACY_PIXEL_WATER_RIVER:
	case RENDER_LEGACY_PIXEL_TERRAIN_BASE:
	case RENDER_LEGACY_PIXEL_TERRAIN_NOISE:
	case RENDER_LEGACY_PIXEL_TERRAIN_NOISE2:
	case RENDER_LEGACY_PIXEL_ROAD_NOISE2:
	case RENDER_LEGACY_PIXEL_FLAT_TERRAIN_BASE0:
	case RENDER_LEGACY_PIXEL_FLAT_TERRAIN_BASE:
	case RENDER_LEGACY_PIXEL_FLAT_TERRAIN_NOISE:
	case RENDER_LEGACY_PIXEL_FLAT_TERRAIN_NOISE2:
	case RENDER_LEGACY_PIXEL_MONOCHROME:
	case RENDER_LEGACY_PIXEL_WATER_SEA:
	case RENDER_LEGACY_PIXEL_PROFILER_SWIZZLE:
		return true;
	default:
		return false;
	}
}

class D3D11RenderDevice : public IRenderDevice, public IRenderContext
{
	// Bound the GPU lead without waiting for each just-submitted frame.
	enum { OffscreenQueueCapacity = 3, OffscreenWaitTimeoutMs = 5000 };
	struct OffscreenFrame
	{
		ID3D11Query *query;
		uint64_t ordinal;
		uint64_t submitQpc;
	};

public:
	D3D11RenderDevice() : m_device(0), m_context(0), m_context1(0),
		m_featureLevel(D3D_FEATURE_LEVEL_9_1), m_debugLayer(0),
		m_debugLayerActive(false), m_swapChain(0),
		m_offscreenBenchmark(false), m_offscreenCaptureRequested(false),
		m_offscreenCaptureWritten(false), m_offscreenFramePending(false),
		m_offscreenResult(S_OK), m_offscreenFrames(),
		m_offscreenHead(0), m_offscreenPending(0), m_offscreenFrequency(0),
		m_offscreenSubmitted(0),
		m_renderTarget(0), m_renderTargetResource(0),
		m_multisampleColorTexture(0), m_multisampleRenderTarget(0),
		m_presentationSource(0), m_presentationSourceView(0),
		m_depthTexture(0), m_depthStencil(0),
		m_multisampleDepthTexture(0), m_multisampleDepthStencil(0),
		m_activeRenderTarget(0), m_activeDepthStencil(0),
		m_activeColorResource(0), m_activeDepthResource(0),
		m_transformArena(0),
		m_vertexShader(0), m_pixelShader(0), m_positionColorLayout(0),
		m_texturedVertexShader(0), m_texturedPixelShader(0),
		m_texturedUnweightedVertexShader(0), m_instancedVertexShader(0), m_instanceBuffer(0), m_instancedInputLayout(0), m_instancedInputLayout32(0),
		m_shadowVertexShader(0), m_shadowLayout(0), m_shadowPalette(0),
		m_shadowStream(0), m_shadowCursor(0),
		m_texturedFixed1PixelShader(0), m_texturedFixed2PixelShader(0), m_modulationShader(0),
		m_waterFlatPixelShader(0), m_waterRiverPixelShader(0),
		m_seaWaveVertexShader(0), m_seaWavePixelShader(0),
		m_seaWaveLayout(0), m_presentationVertexShader(0),
		m_presentationPixelShader(0), m_presentationConstants(0),
		m_presentationSampler(0),
		m_handles(0), m_faultPoint(RENDER_RESOURCE_FAULT_NONE),
		m_faultCountdown(0), m_faultResult(RENDER_RESULT_FAILED),
		m_lastInputLayoutIndex(UINT_MAX), m_stateUseSerial(0),
		m_ownerThread(0), m_initialized(false),
		m_frameOpen(false), m_pipelineBound(false), m_vertexBufferBound(false),
		m_indexBufferBound(false), m_topologyBound(false),
		m_swapInterval(1), m_gamma(1.0f), m_brightness(0.0f),
		m_contrast(1.0f), m_gammaCalibrate(false), m_gammaUseLimit(true),
		m_transformConstantCursor(0), m_width(0), m_height(0),
		m_multisampleCount(1),
		m_viewportX(0.0f), m_viewportY(0.0f), m_viewportWidth(0.0f),
		m_viewportHeight(0.0f), m_hasVertexLayoutFlagsOverride(false),
		m_vertexLayoutFlagsOverride(0), m_parameters(),
		m_pipelineStateValid(false), m_boundStencilReference(0),
		m_boundBlendState(0), m_boundDepthState(0),
		m_boundRasterizerState(0), m_boundInputLayout(0),
		m_boundVertexShader(0), m_boundPixelShader(0),
		m_pipelineHasTextures(false), m_cachedLegacyStateValid(false),
		m_cachedLegacyVertexFormat(RENDER_VERTEX_POSITION3_COLOR),
		m_cachedLegacyTexturePresenceMask(0), m_cachedLegacyCubeTextureMask(0),
		m_cachedLegacySignedTextureMask(0),
		m_cachedLegacyVertexLayoutFlags(0), m_cachedLegacyInputLayout(0),
		m_transformConstantsValid(false), m_transformConstantsForInstancing(false), m_transformConstantsOrdinaryRestorePending(false), m_originalWorldAdmissionValid(false), m_originalWorldAdmissionControls(0), m_instancedReuseLayoutValid(false), m_instancedPublicationControls(0), m_instancedReuseInputLayout(0),
		m_transformConstantsChanged(false), m_hasInputLayoutOverride(false),
		m_inputLayoutOverride(0), m_renderTargetsBound(false),
		m_textureBindingsValid(false),
		m_boundCubeTextureMask(0), m_boundSignedTextureMask(0),
		m_boundVertexBuffer(), m_boundVertexStride(0), m_boundVertexOffset(0),
		m_boundIndexBuffer(), m_boundIndexFormat(RENDER_FORMAT_UNKNOWN),
		m_boundIndexOffset(0), m_boundTopology(RENDER_PRIMITIVE_TRIANGLE_LIST),
		m_viewportBound(false), m_viewportMinimumDepth(0.0f),
		m_viewportMaximumDepth(1.0f)
	{
		memset(m_transformConstants, 0, sizeof(m_transformConstants));
		memset(m_terrainPixelShaders, 0, sizeof(m_terrainPixelShaders));
		memset(&m_boundBlendDescriptor, 0, sizeof(m_boundBlendDescriptor));
		memset(&m_boundDepthDescriptor, 0, sizeof(m_boundDepthDescriptor));
		memset(&m_boundRasterizerDescriptor, 0,
			sizeof(m_boundRasterizerDescriptor));
		memset(m_boundSamplerStates, 0, sizeof(m_boundSamplerStates));
		memset(m_boundTextures, 0, sizeof(m_boundTextures));
		memset(&m_lastTransformConstants, 0, sizeof(m_lastTransformConstants));
#if defined(_MSC_VER) && defined(_M_X64)
		m_worldNormalCache.invalidate();
		m_worldViewNormalCache.invalidate();
#endif
	}

	virtual ~D3D11RenderDevice()
	{
		shutdown();
	}

	bool modulationBound() const
	{
		return isOwner() && m_frameOpen && m_pipelineBound &&
			m_modulationShader && m_boundPixelShader == m_modulationShader;
	}

	bool transformConstantArenaEnabled() const
	{
		return isOperational() && m_context1 != 0 && m_transformArena != 0;
	}

	virtual RenderBackend backend() const
	{
		return RENDER_BACKEND_D3D11;
	}

	virtual bool isOperational() const
	{
		return m_initialized && m_device != 0 && m_context != 0;
	}

	virtual RenderResult initialize(const RenderDeviceParameters &parameters)
	{
		if (m_initialized || parameters.backend != RENDER_BACKEND_D3D11 ||
			parameters.width == 0 || parameters.height == 0)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}

#if defined(_M_X64) || defined(__x86_64__)
		m_requestRigidRanges = rts::performance::Enabled("RTS_RIGID_RANGES");
		m_reuseRigidRanges = m_requestRigidRanges && detail::RigidRangeReuseRequested();
		m_requestRigidLights = m_requestRigidRanges &&
			rts::performance::Enabled("RTS_RIGID_LIGHTS");
		char immutable[2] = {};
		const DWORD configured = GetEnvironmentVariableA("RTS_SHADOW_IMMUTABLE_RUNS",
			immutable, sizeof(immutable));
		m_requestImmutableShadows = configured == 1 ? immutable[0] == '1' :
			!configured && rts::performance::Enabled("RTS_SHADOW_STREAM");
		m_requestVolumePlan = rts::performance::Enabled("RTS_VOLUME_PLAN");
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
		m_drawColumns = detail::DrawColumnsRequested();
#endif
#endif
		m_offscreenBenchmark = IsOffscreenBenchmarkRequested();
		m_offscreenCaptureRequested = m_offscreenBenchmark && IsOffscreenBenchmarkCaptureRequested();
		m_offscreenCaptureWritten = false;
		m_offscreenSubmitted = 0;
		m_offscreenResult = S_OK;
		if (m_offscreenBenchmark && (parameters.width != OffscreenBenchmarkWidth ||
			parameters.height != OffscreenBenchmarkHeight))
		{
			return TranslateResult(failOffscreenBenchmark(E_INVALIDARG, "target_size"));
		}

		HRESULT result = createNativeDevice(parameters);
		if (FAILED(result))
		{
			if (m_offscreenBenchmark)
				failOffscreenBenchmark(result, "hardware_device");
			releaseDeviceObjects();
			return TranslateResult(result);
		}

		try
		{
			m_handles = new GpuHandleAllocator(RESOURCE_CAPACITY);
			m_resources.resize(RESOURCE_CAPACITY);
		}
		catch (...)
		{
			delete m_handles;
			m_handles = 0;
			releaseDeviceObjects();
			return RENDER_RESULT_OUT_OF_MEMORY;
		}
		if (m_handles == 0 || m_handles->capacity() != RESOURCE_CAPACITY)
		{
			delete m_handles;
			m_handles = 0;
			releaseDeviceObjects();
			return RENDER_RESULT_OUT_OF_MEMORY;
		}

		m_ownerThread = GetCurrentThreadId();
		m_swapInterval = !m_offscreenBenchmark && parameters.enableVsync ? 1 : 0;
		m_width = parameters.width;
		m_height = parameters.height;
		m_parameters = parameters;
		if (!m_offscreenBenchmark && parameters.window != 0)
			result = createSwapChain(static_cast<HWND>(parameters.window));
		if (SUCCEEDED(result) && (m_offscreenBenchmark || m_swapChain != 0))
			result = createBackBufferTargets(m_width, m_height);
		if (FAILED(result))
		{
			if (m_offscreenBenchmark)
				failOffscreenBenchmark(result, "render_targets");
			shutdownInternal();
			return TranslateResult(result);
		}

		result = createPipelineResources();
		if (FAILED(result))
		{
			if (m_offscreenBenchmark)
				failOffscreenBenchmark(result, "render_pipeline");
			shutdownInternal();
			return TranslateResult(result);
		}
		if (m_offscreenBenchmark)
		{
			result = createOffscreenQueries();
			if (FAILED(result))
				failOffscreenBenchmark(result, "completion_queries");
			else if (m_offscreenCaptureRequested)
			{
				if (!m_offscreenCapture.configure())
					result = failOffscreenBenchmark(E_INVALIDARG, "capture_configuration");
			}
			else if (!m_presentTiming.attachDevice(true))
				result = failOffscreenBenchmark(E_FAIL, "timing_configuration");
			if (FAILED(result))
			{
				shutdownInternal();
				m_presentTiming.writeOnShutdown();
				return TranslateResult(result);
			}
		}
		m_initialized = true;
		if (!m_offscreenCaptureRequested)
			m_gpuTiming.attach(m_device, m_context);
		if (!m_offscreenBenchmark)
			m_presentTiming.attachDevice();
		return RENDER_RESULT_OK;
	}

	virtual void shutdown()
	{
		if (m_ownerThread != 0 && GetCurrentThreadId() != m_ownerThread)
		{
			return;
		}
		const bool exportOffscreenTiming =
			m_initialized && m_offscreenBenchmark && !m_offscreenCaptureRequested;
		if (m_offscreenBenchmark && m_initialized)
		{
			pollOffscreenFrames(true);
			if (m_offscreenCaptureRequested && !m_offscreenCaptureWritten)
				failOffscreenBenchmark(E_FAIL, "capture_frame_missing");
		}
		m_gpuTiming.release(detail::GpuTimingShutdownPending);
		shutdownInternal();
		m_gpuTiming.writeOnShutdown();
		if (!m_presentTiming.writeOnShutdown() && exportOffscreenTiming)
			failOffscreenBenchmark(E_FAIL, "timing_export");
	}

	virtual IRenderContext *immediateContext()
	{
		return isOwner() ? this : 0;
	}

	virtual RenderResult createBuffer(const BufferDescriptor &descriptor,
		const void *initialData, size_t initialDataBytes, GpuHandle *buffer)
	{
		if (!isOwner() || buffer == 0 || descriptor.byteCount == 0 ||
			descriptor.byteCount > UINT_MAX || descriptor.binding == 0 ||
			(initialData == 0 && initialDataBytes != 0) ||
			(initialData != 0 && initialDataBytes != descriptor.byteCount) ||
			(descriptor.usage == RENDER_USAGE_IMMUTABLE && initialData == 0) ||
			((descriptor.binding & RENDER_BUFFER_CONSTANT) != 0 &&
				(descriptor.byteCount % 16) != 0))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		*buffer = GpuHandle();

		D3D11_BUFFER_DESC nativeDescriptor;
		memset(&nativeDescriptor, 0, sizeof(nativeDescriptor));
		nativeDescriptor.ByteWidth = static_cast<UINT>(descriptor.byteCount);
		if ((descriptor.binding & RENDER_BUFFER_VERTEX) != 0)
		{
			nativeDescriptor.BindFlags |= D3D11_BIND_VERTEX_BUFFER;
		}
		if ((descriptor.binding & RENDER_BUFFER_INDEX) != 0)
		{
			nativeDescriptor.BindFlags |= D3D11_BIND_INDEX_BUFFER;
		}
		if ((descriptor.binding & RENDER_BUFFER_CONSTANT) != 0)
		{
			nativeDescriptor.BindFlags |= D3D11_BIND_CONSTANT_BUFFER;
		}
		setNativeUsage(descriptor.usage, &nativeDescriptor.Usage,
			&nativeDescriptor.CPUAccessFlags);

		D3D11_SUBRESOURCE_DATA nativeInitialData;
		memset(&nativeInitialData, 0, sizeof(nativeInitialData));
		nativeInitialData.pSysMem = initialData;
		ID3D11Buffer *nativeBuffer = 0;
		const HRESULT result = m_device->CreateBuffer(&nativeDescriptor,
			initialData == 0 ? 0 : &nativeInitialData, &nativeBuffer);
		if (FAILED(result))
		{
			return TranslateResult(result);
		}

		GpuHandle handle = m_handles->allocate();
		if (!handle.isValid())
		{
			nativeBuffer->Release();
			return RENDER_RESULT_OUT_OF_MEMORY;
		}
		ResourceSlot &slot = m_resources[handle.index()];
		m_indexedDrawValidation.clear();
		m_indexRangeSummaries.clear();
		slot.resource = nativeBuffer;
		slot.kind = RESOURCE_BUFFER;
		slot.usage = descriptor.usage;
		slot.binding = descriptor.binding;
		slot.byteCount = descriptor.byteCount;
		slot.bufferDescriptor = descriptor;
		slot.bufferContentValid = initialData != 0 &&
			initialDataBytes == descriptor.byteCount;
		if (slot.bufferContentValid)
		{
			try
			{
				slot.initializedBufferRanges.push_back(
					BufferByteRange{ 0, descriptor.byteCount });
				if (descriptor.usage == RENDER_USAGE_IMMUTABLE)
				{
					slot.immutableBufferRecoverySource.assign(
						static_cast<const unsigned char *>(initialData),
						static_cast<const unsigned char *>(initialData) +
							descriptor.byteCount);
				}
				else if (descriptor.usage == RENDER_USAGE_DYNAMIC ||
					(descriptor.binding & RENDER_BUFFER_INDEX) != 0)
				{
					slot.bufferImage.assign(
						static_cast<const unsigned char *>(initialData),
						static_cast<const unsigned char *>(initialData) +
							descriptor.byteCount);
				}
			}
			catch (...)
			{
				releaseSlot(handle, slot);
				return RENDER_RESULT_OUT_OF_MEMORY;
			}
		}
		if (m_rigidRanges) reserveRigidMirror(slot, initialData);
		*buffer = handle;
		return RENDER_RESULT_OK;
	}

	virtual RenderResult createTexture(const TextureDescriptor &descriptor,
		const TextureSubresourceData *initialData,
		unsigned int initialDataCount, GpuHandle *texture)
	{
		if (texture == 0)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		*texture = GpuHandle();
		size_t uploadBytes = 0;
		const RenderResult validationResult = ValidateTextureUpload(descriptor,
			initialData, initialDataCount, false, MAX_TEXTURE_REFRESH_BYTES,
			&uploadBytes);
		const DXGI_FORMAT format = TranslateFormat(descriptor.format);
		if (!isOwner() || validationResult != RENDER_RESULT_OK)
		{
			return !isOwner() ? RENDER_RESULT_INVALID_ARGUMENT : validationResult;
		}
		const unsigned int subresourceCount = descriptor.mipCount * descriptor.arrayCount;
		if (format == DXGI_FORMAT_UNKNOWN)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		RenderResult injectedResult = RENDER_RESULT_OK;
		if (consumeResourceFault(RENDER_RESOURCE_FAULT_TEXTURE_ALLOCATION,
			&injectedResult))
		{
			return injectedResult;
		}

		D3D11_TEXTURE2D_DESC nativeDescriptor;
		memset(&nativeDescriptor, 0, sizeof(nativeDescriptor));
		nativeDescriptor.Width = descriptor.width;
		nativeDescriptor.Height = descriptor.height;
		nativeDescriptor.MipLevels = descriptor.mipCount;
		nativeDescriptor.ArraySize = descriptor.arrayCount;
		nativeDescriptor.Format = format;
		nativeDescriptor.SampleDesc.Count = 1;
		if (descriptor.dimension == RENDER_TEXTURE_CUBE)
		{
			nativeDescriptor.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
		}
		if ((descriptor.binding & RENDER_TEXTURE_SHADER_RESOURCE) != 0)
		{
			nativeDescriptor.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
		}
		if ((descriptor.binding & RENDER_TEXTURE_RENDER_TARGET) != 0)
		{
			nativeDescriptor.BindFlags |= D3D11_BIND_RENDER_TARGET;
		}
		if ((descriptor.binding & RENDER_TEXTURE_DEPTH_STENCIL) != 0)
		{
			nativeDescriptor.BindFlags |= D3D11_BIND_DEPTH_STENCIL;
		}
		setNativeUsage(descriptor.usage, &nativeDescriptor.Usage,
			&nativeDescriptor.CPUAccessFlags);

		std::vector<D3D11_SUBRESOURCE_DATA> nativeInitialData;
		if (initialData != 0)
		{
			try
			{
				nativeInitialData.resize(initialDataCount);
			}
			catch (...)
			{
				return RENDER_RESULT_OUT_OF_MEMORY;
			}
			for (unsigned int i = 0; i < initialDataCount; ++i)
			{
				if (initialData[i].data == 0 || initialData[i].rowPitch == 0 ||
					initialData[i].rowPitch > UINT_MAX ||
					initialData[i].slicePitch > UINT_MAX)
				{
					return RENDER_RESULT_INVALID_ARGUMENT;
				}
				const unsigned int mip = i % descriptor.mipCount;
				const unsigned int mipWidth = mip < 32 ?
					descriptor.width >> mip : 0;
				const unsigned int mipHeight = mip < 32 ?
					descriptor.height >> mip : 0;
				const size_t width = mipWidth == 0 ? 1 : mipWidth;
				const size_t height = mipHeight == 0 ? 1 : mipHeight;
				const unsigned int bytesPerPixel = TextureBytesPerPixel(
					descriptor.format);
				if (bytesPerPixel == 0 || width > static_cast<size_t>(-1) /
					bytesPerPixel || initialData[i].rowPitch < width *
					bytesPerPixel || height > static_cast<size_t>(-1) /
					initialData[i].rowPitch)
				{
					return RENDER_RESULT_INVALID_ARGUMENT;
				}
				const size_t minimumSlicePitch = initialData[i].rowPitch * height;
				if (initialData[i].slicePitch != 0 &&
					initialData[i].slicePitch < minimumSlicePitch)
				{
					return RENDER_RESULT_INVALID_ARGUMENT;
				}
				nativeInitialData[i].pSysMem = initialData[i].data;
				nativeInitialData[i].SysMemPitch =
					static_cast<UINT>(initialData[i].rowPitch);
				nativeInitialData[i].SysMemSlicePitch =
					static_cast<UINT>(initialData[i].slicePitch);
			}
		}
		ID3D11Texture2D *nativeTexture = 0;
		const HRESULT result = m_device->CreateTexture2D(&nativeDescriptor,
			nativeInitialData.empty() ? 0 : &nativeInitialData[0], &nativeTexture);
		if (FAILED(result))
		{
			return TranslateResult(result);
		}
		GpuHandle handle = m_handles->allocate();
		if (!handle.isValid())
		{
			nativeTexture->Release();
			return RENDER_RESULT_OUT_OF_MEMORY;
		}
		ResourceSlot &slot = m_resources[handle.index()];
		slot.resource = nativeTexture;
		slot.kind = RESOURCE_TEXTURE;
		slot.usage = descriptor.usage;
		slot.binding = descriptor.binding;
		slot.byteCount = 0;
		slot.textureDescriptor = descriptor;
		if (consumeResourceFault(RENDER_RESOURCE_FAULT_TEXTURE_VIEW,
			&injectedResult))
		{
			releaseSlot(handle, slot);
			return injectedResult;
		}
		if ((descriptor.binding & RENDER_TEXTURE_SHADER_RESOURCE) != 0)
		{
			D3D11_SHADER_RESOURCE_VIEW_DESC viewDescriptor;
			D3D11_SHADER_RESOURCE_VIEW_DESC *viewDescriptorPointer = 0;
			if (descriptor.dimension == RENDER_TEXTURE_CUBE)
			{
				memset(&viewDescriptor, 0, sizeof(viewDescriptor));
				viewDescriptor.Format = format;
				if (descriptor.arrayCount == 6)
				{
					viewDescriptor.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
					viewDescriptor.TextureCube.MostDetailedMip = 0;
					viewDescriptor.TextureCube.MipLevels = descriptor.mipCount;
				}
				else
				{
					viewDescriptor.ViewDimension =
						D3D11_SRV_DIMENSION_TEXTURECUBEARRAY;
					viewDescriptor.TextureCubeArray.MostDetailedMip = 0;
					viewDescriptor.TextureCubeArray.MipLevels = descriptor.mipCount;
					viewDescriptor.TextureCubeArray.First2DArrayFace = 0;
					viewDescriptor.TextureCubeArray.NumCubes = descriptor.arrayCount / 6;
				}
				viewDescriptorPointer = &viewDescriptor;
			}
			const HRESULT viewResult = m_device->CreateShaderResourceView(
				nativeTexture, viewDescriptorPointer, &slot.view);
			if (FAILED(viewResult))
			{
				releaseSlot(handle, slot);
				return TranslateResult(viewResult);
			}
		}
		if ((descriptor.binding & RENDER_TEXTURE_RENDER_TARGET) != 0)
		{
			const HRESULT viewResult = m_device->CreateRenderTargetView(
				nativeTexture, 0, &slot.renderTarget);
			if (FAILED(viewResult))
			{
				releaseSlot(handle, slot);
				return TranslateResult(viewResult);
			}
		}
		if ((descriptor.binding & RENDER_TEXTURE_DEPTH_STENCIL) != 0)
		{
			const HRESULT viewResult = m_device->CreateDepthStencilView(
				nativeTexture, 0, &slot.depthStencil);
			if (FAILED(viewResult))
			{
				releaseSlot(handle, slot);
				return TranslateResult(viewResult);
			}
		}
		if (consumeResourceFault(RENDER_RESOURCE_FAULT_TEXTURE_SHADOW,
			&injectedResult))
		{
			releaseSlot(handle, slot);
			return injectedResult;
		}
		if (initialData != 0)
		{
			try
			{
				size_t totalBytes = 0;
				slot.subresourceOffsets.resize(initialDataCount);
				slot.subresourceRowPitches.resize(initialDataCount);
				slot.subresourceSlicePitches.resize(initialDataCount);
				for (unsigned int i = 0; i < initialDataCount; ++i)
				{
					const unsigned int mip = i % descriptor.mipCount;
					const unsigned int mipHeight = mip < 32 ?
						descriptor.height >> mip : 0;
					const size_t rowCount = mipHeight == 0 ? 1 : mipHeight;
					const size_t minimumBytes = initialData[i].rowPitch * rowCount;
					const size_t copyBytes = initialData[i].slicePitch > minimumBytes ?
						initialData[i].slicePitch : minimumBytes;
					if (copyBytes > static_cast<size_t>(-1) - totalBytes)
					{
						releaseSlot(handle, slot);
						return RENDER_RESULT_INVALID_ARGUMENT;
					}
					slot.subresourceOffsets[i] = totalBytes;
					slot.subresourceRowPitches[i] = initialData[i].rowPitch;
					slot.subresourceSlicePitches[i] = initialData[i].slicePitch;
					totalBytes += copyBytes;
				}
				slot.shadow.resize(totalBytes);
				for (unsigned int i = 0; i < initialDataCount; ++i)
				{
					const size_t nextOffset = i + 1 < initialDataCount ?
						slot.subresourceOffsets[i + 1] : totalBytes;
					memcpy(&slot.shadow[slot.subresourceOffsets[i]],
						initialData[i].data, nextOffset - slot.subresourceOffsets[i]);
				}
			}
			catch (...)
			{
				releaseSlot(handle, slot);
				return RENDER_RESULT_OUT_OF_MEMORY;
			}
		}
		*texture = handle;
		return RENDER_RESULT_OK;
	}

	virtual RenderResult refreshTexture(GpuHandle texture,
		const TextureDescriptor &descriptor,
		const TextureSubresourceData *data, unsigned int dataCount)
	{
		if (!isOwner() || !m_handles->isLive(texture) || data == 0)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		ResourceSlot &slot = m_resources[texture.index()];
		if (slot.kind != RESOURCE_TEXTURE || slot.resource == 0)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (!EqualTextureDescriptors(slot.textureDescriptor, descriptor))
		{
			return RENDER_RESULT_UNSUPPORTED;
		}
		// Immutable allocations deliberately retain their creation-time data.
		// The bridge treats this capability result as the narrow recreation path.
		if (slot.usage == RENDER_USAGE_IMMUTABLE)
		{
			return RENDER_RESULT_UNSUPPORTED;
		}
		if ((slot.binding & RENDER_TEXTURE_DEPTH_STENCIL) != 0)
		{
			// UpdateSubresource is illegal for depth-stencil resources. Reject the
			// capability before preparing a shadow or touching backend state.
			return RENDER_RESULT_UNSUPPORTED;
		}
		if (slot.resource == m_activeColorResource ||
			slot.resource == m_activeDepthResource)
		{
			// An active output must be released by the target owner first.  Do not
			// silently replace it underneath the current render-target binding.
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (m_context == 0)
		{
			return RENDER_RESULT_FAILED;
		}
		size_t uploadBytes = 0;
		const RenderResult validationResult = ValidateTextureUpload(descriptor,
			data, dataCount, true, MAX_TEXTURE_REFRESH_BYTES, &uploadBytes);
		if (validationResult != RENDER_RESULT_OK)
		{
			return validationResult;
		}

		// Keep the recovery shadow attached to the logical resource.  The movie
		// path refreshes one fixed-size BGRA texture for every decoded frame; using
		// temporary vectors here would allocate and release the complete 4K image
		// on every refresh even though the existing shadow has the exact capacity
		// needed for recovery.  VideoBuffer allocations use decoder dimensions and
		// display scaling happens at draw time, so a 4K display does not imply a 4K
		// shadow unless the movie source itself is 4K.
		const RenderResult preparationResult = prepareTextureRefreshData(
			descriptor, data, dataCount, &slot);
		if (preparationResult != RENDER_RESULT_OK)
		{
			return preparationResult;
		}

		// D3D11 forbids updating a resource while it is exposed as an SRV.  Clear
		// only the stages that reference this texture so unrelated legacy stages
		// remain intact across the refresh.
		const unsigned int reboundStages = unbindTextureResource(texture);
		RenderResult injectedResult = RENDER_RESULT_OK;
		if (consumeResourceFault(
			RENDER_RESOURCE_FAULT_TEXTURE_REFRESH_AFTER_UNBIND,
			&injectedResult))
		{
			return failTextureRefresh(texture, reboundStages, injectedResult);
		}

		const unsigned int subresourceCount = descriptor.mipCount *
			descriptor.arrayCount;
		const unsigned int bytesPerPixel = TextureBytesPerPixel(
			descriptor.format);
		for (unsigned int index = 0; index < subresourceCount; ++index)
		{
			const unsigned int mip = index % descriptor.mipCount;
			const unsigned int arraySlice = index / descriptor.mipCount;
			const UINT nativeSubresource = D3D11CalcSubresource(mip, arraySlice,
				descriptor.mipCount);
			if (slot.usage == RENDER_USAGE_DYNAMIC)
			{
				D3D11_MAPPED_SUBRESOURCE mapped;
				memset(&mapped, 0, sizeof(mapped));
				const HRESULT mapResult = m_context->Map(slot.resource,
					nativeSubresource, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
				if (FAILED(mapResult))
				{
					// Earlier subresources may already have been written.  The old
					// CPU shadow is therefore no longer a complete description of
					// the native resource; do not let a later device recovery
					// restore a mixed/obsolete image.
					markTextureRecoverySourceUnavailable(slot);
					return failTextureRefresh(texture, reboundStages,
						TranslateResult(mapResult));
				}
				if (mapped.pData == 0 || mapped.RowPitch == 0)
				{
					m_context->Unmap(slot.resource, nativeSubresource);
					markTextureRecoverySourceUnavailable(slot);
					return failTextureRefresh(texture, reboundStages,
						RENDER_RESULT_FAILED);
				}
				const unsigned int mipWidth = mip < 32 ?
					descriptor.width >> mip : 0;
				const unsigned int mipHeight = mip < 32 ?
					descriptor.height >> mip : 0;
				const size_t rowBytes = static_cast<size_t>(mipWidth == 0 ? 1 :
					mipWidth) * bytesPerPixel;
				const unsigned int rowCount = mipHeight == 0 ? 1 : mipHeight;
				if (mapped.RowPitch < rowBytes)
				{
					m_context->Unmap(slot.resource, nativeSubresource);
					markTextureRecoverySourceUnavailable(slot);
					return failTextureRefresh(texture, reboundStages,
						RENDER_RESULT_INVALID_ARGUMENT);
				}
				const unsigned char *source = static_cast<const unsigned char *>(
					data[index].data);
				unsigned char *destination = static_cast<unsigned char *>(
					mapped.pData);
				for (unsigned int row = 0; row < rowCount; ++row)
				{
					memcpy(destination + static_cast<size_t>(row) * mapped.RowPitch,
						source + static_cast<size_t>(row) * data[index].rowPitch,
						rowBytes);
				}
				m_context->Unmap(slot.resource, nativeSubresource);
			}
			else
			{
				m_context->UpdateSubresource(slot.resource, nativeSubresource, 0,
					data[index].data,
					static_cast<UINT>(data[index].rowPitch),
					static_cast<UINT>(data[index].slicePitch));
				const HRESULT deviceResult = m_device->GetDeviceRemovedReason();
				if (FAILED(deviceResult))
				{
					markTextureRecoverySourceUnavailable(slot);
					return failTextureRefresh(texture, reboundStages,
						TranslateResult(deviceResult));
				}
			}
		}

		// The native upload above consumes the caller's owner-thread memory
		// synchronously.  Commit the same bytes to the reusable recovery shadow
		// only after all subresources have uploaded successfully; a failed upload
		// therefore retains no partial image and is invalidated by the paths above.
		for (unsigned int index = 0; index < subresourceCount; ++index)
		{
			const unsigned int mip = index % descriptor.mipCount;
			const unsigned int mipHeight = mip < 32 ?
				descriptor.height >> mip : 0;
			const size_t height = mipHeight == 0 ? 1 : mipHeight;
			const size_t minimumSlicePitch =
				slot.subresourceRowPitches[index] * height;
			const size_t copyBytes = slot.subresourceSlicePitches[index] >
				minimumSlicePitch ? slot.subresourceSlicePitches[index] :
				minimumSlicePitch;
			const size_t offset = slot.subresourceOffsets[index];
			if (offset > slot.shadow.size() ||
				copyBytes > slot.shadow.size() - offset)
			{
				markTextureRecoverySourceUnavailable(slot);
				return failTextureRefresh(texture, reboundStages,
					RENDER_RESULT_FAILED);
			}
			memcpy(&slot.shadow[offset], data[index].data, copyBytes);
		}
		// A successful CPU upload establishes a new recovery source.  A later
		// device loss must preserve this upload rather than treating the resource
		// as GPU-only merely because it was copied earlier in its lifetime.
		slot.gpuAuthoritative = false;
		return rebindTextureResource(texture, reboundStages);
	}

	virtual RenderResult copyActiveColorTargetToTexture(GpuHandle texture)
	{
		if (!isOwner() || !m_frameOpen || !m_activeColorResource ||
			!m_handles->isLive(texture))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		ResourceSlot &destination = m_resources[texture.index()];
		if (destination.kind != RESOURCE_TEXTURE || destination.resource == 0 ||
			(destination.binding & RENDER_TEXTURE_SHADER_RESOURCE) == 0 ||
			destination.textureDescriptor.mipCount != 1 ||
			destination.textureDescriptor.arrayCount != 1 ||
			destination.textureDescriptor.usage == RENDER_USAGE_IMMUTABLE)
		{
			return RENDER_RESULT_UNSUPPORTED;
		}
		if (destination.resource == m_activeColorResource ||
			destination.resource == m_activeDepthResource)
		{
			// Copying a target into itself, or into the active depth resource, is
			// never a valid synchronization operation.
			return RENDER_RESULT_INVALID_ARGUMENT;
		}

		D3D11_RESOURCE_DIMENSION sourceType;
		D3D11_RESOURCE_DIMENSION destinationType;
		m_activeColorResource->GetType(&sourceType);
		destination.resource->GetType(&destinationType);
		if (sourceType != D3D11_RESOURCE_DIMENSION_TEXTURE2D ||
			destinationType != D3D11_RESOURCE_DIMENSION_TEXTURE2D)
		{
			return RENDER_RESULT_UNSUPPORTED;
		}
		ID3D11Texture2D *sourceTexture = 0;
		ID3D11Texture2D *destinationTexture = 0;
		HRESULT result = m_activeColorResource->QueryInterface(
			__uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&sourceTexture));
		if (SUCCEEDED(result))
		{
			result = destination.resource->QueryInterface(__uuidof(ID3D11Texture2D),
				reinterpret_cast<void **>(&destinationTexture));
		}
		if (FAILED(result) || sourceTexture == 0 || destinationTexture == 0)
		{
			if (destinationTexture != 0) destinationTexture->Release();
			if (sourceTexture != 0) sourceTexture->Release();
			return TranslateResult(FAILED(result) ? result : E_NOINTERFACE);
		}

		D3D11_TEXTURE2D_DESC sourceDescriptor;
		D3D11_TEXTURE2D_DESC destinationDescriptor;
		sourceTexture->GetDesc(&sourceDescriptor);
		destinationTexture->GetDesc(&destinationDescriptor);
		const bool matchingShape = sourceDescriptor.Width == destinationDescriptor.Width &&
			sourceDescriptor.Height == destinationDescriptor.Height;
		const bool matchingLayout =
			sourceDescriptor.MipLevels == 1 && destinationDescriptor.MipLevels == 1 &&
			sourceDescriptor.ArraySize == 1 && destinationDescriptor.ArraySize == 1 &&
			sourceDescriptor.Format == destinationDescriptor.Format;
		const bool copyCompatible = matchingLayout && matchingShape &&
			sourceDescriptor.SampleDesc.Count == destinationDescriptor.SampleDesc.Count &&
			sourceDescriptor.SampleDesc.Quality == destinationDescriptor.SampleDesc.Quality;
		const bool regionCompatible = matchingLayout && !matchingShape &&
			sourceDescriptor.Width <= destinationDescriptor.Width &&
			sourceDescriptor.Height <= destinationDescriptor.Height &&
			sourceDescriptor.SampleDesc.Count == 1 &&
			destinationDescriptor.SampleDesc.Count == 1;
		const bool resolveCompatible = matchingLayout && matchingShape &&
			sourceDescriptor.SampleDesc.Count > 1 &&
			destinationDescriptor.SampleDesc.Count == 1;
		if (!copyCompatible && !regionCompatible && !resolveCompatible)
		{
			destinationTexture->Release();
			sourceTexture->Release();
			return RENDER_RESULT_UNSUPPORTED;
		}

		// CopyResource rejects a destination that is still exposed as an SRV.
		// Preserve every unrelated stage and restore the destination stages after
		// the copy completes.
		const unsigned int reboundStages = unbindTextureResource(texture);
		if (resolveCompatible)
		{
			m_context->ResolveSubresource(destinationTexture, 0, sourceTexture, 0,
				sourceDescriptor.Format);
		}
		else if (regionCompatible)
		{
			// A reflection pass occupies the origin of the display-sized smudge
			// background. Copy its entire source without scaling or touching the
			// remainder; the caller maps UVs to this exact copied region.
			const D3D11_BOX sourceBox = { 0, 0, 0, sourceDescriptor.Width,
				sourceDescriptor.Height, 1 };
			m_context->CopySubresourceRegion(destinationTexture, 0, 0, 0, 0,
				sourceTexture, 0, &sourceBox);
		}
		else
		{
			m_context->CopyResource(destinationTexture, sourceTexture);
		}
		// Once a copy or resolve has been issued its outcome may be unknown if
		// removal is reported below. The prior upload is no longer a valid recovery
		// image, even when this call cannot publish a successful content lease.
		markTextureRecoverySourceUnavailable(destination);
		RenderResult injectedResult = RENDER_RESULT_OK;
		const HRESULT deviceResult = consumeResourceFault(
			RENDER_RESOURCE_FAULT_TEXTURE_COPY_AFTER_ISSUE, &injectedResult) ?
			TranslateInjectedFault(injectedResult) : m_device->GetDeviceRemovedReason();
		destinationTexture->Release();
		sourceTexture->Release();
		if (FAILED(deviceResult))
		{
			return TranslateResult(deviceResult);
		}

		return rebindTextureResource(texture, reboundStages);
	}

	virtual bool destroyResource(GpuHandle resource)
	{
		if (!isOwner() || !m_handles->isLive(resource))
		{
			return false;
		}
		ResourceSlot &slot = m_resources[resource.index()];
		RenderResult injectedResult = RENDER_RESULT_OK;
		if ((slot.kind == RESOURCE_TEXTURE && consumeResourceFault(
			RENDER_RESOURCE_FAULT_TEXTURE_DESTRUCTION, &injectedResult)) ||
			(slot.kind == RESOURCE_BUFFER && consumeResourceFault(
				RENDER_RESOURCE_FAULT_BUFFER_DESTRUCTION, &injectedResult)))
		{
			return false;
		}
		if (slot.kind == RESOURCE_TEXTURE)
		{
			unbindTextureResource(resource);
			if (slot.renderTarget == m_activeRenderTarget ||
				slot.depthStencil == m_activeDepthStencil)
			{
				bindDefaultRenderTargets();
			}
		}
		else if (slot.kind == RESOURCE_BUFFER)
		{
			if ((slot.binding & RENDER_BUFFER_VERTEX) != 0 &&
				m_boundVertexBuffer == resource)
			{
				ID3D11Buffer *emptyBuffer = 0;
				const UINT zero = 0;
				m_context->IASetVertexBuffers(0, 1, &emptyBuffer, &zero, &zero);
				m_vertexBufferBound = false;
				m_boundVertexBuffer = GpuHandle();
			}
			if ((slot.binding & RENDER_BUFFER_INDEX) != 0 &&
				m_boundIndexBuffer == resource)
			{
				m_context->IASetIndexBuffer(0, DXGI_FORMAT_UNKNOWN, 0);
				m_indexBufferBound = false;
				m_boundIndexBuffer = GpuHandle();
			}
		}
		return releaseSlot(resource, slot);
	}

	virtual RenderResult recoverDevice()
	{
		if (!isOwner() || m_frameOpen)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (m_offscreenBenchmark)
			return TranslateResult(failOffscreenBenchmark(DXGI_ERROR_UNSUPPORTED, "device_recovery"));
		m_parameters.width = m_width;
		m_parameters.height = m_height;
		m_gpuTiming.release(detail::GpuTimingDeviceReleased);
		m_indexedDrawValidation.clear();
		m_indexRangeSummaries.clear();
		m_activeRenderTarget = 0;
		m_activeDepthStencil = 0;
		m_activeColorResource = 0;
		m_activeDepthResource = 0;
		invalidateContextBindings();
		m_context->ClearState();
		m_context->Flush();
		for (unsigned int i = 0; i < m_resources.size(); ++i)
		{
			ResourceSlot &slot = m_resources[i];
			releaseNativeSlot(slot);
			// Release every mutable image before the new device can reserve
			// mirrors. Late slots still count against the old memory budget.
			if (slot.kind == RESOURCE_BUFFER && slot.bufferDescriptor.usage != RENDER_USAGE_IMMUTABLE)
			{
				std::vector<unsigned char>().swap(slot.bufferImage);
				std::vector<BufferByteRange>().swap(slot.initializedBufferRanges);
				slot.bufferImageZeroFrom = size_t(-1);
				slot.bufferContentValid = false;
			}
		}
		releasePipelineResources();
		releaseBackBufferTargets();
		releaseSwapChain();
		releaseImmediateContext();
		// Report after every logical/native resource has been released, but while
		// the device and debug interface are still alive. Retail devices simply
		// return UNSUPPORTED here because the optional SDK layer is not present.
		reportLiveObjects();
		releaseDeviceObjects();
		HRESULT result = createNativeDevice(m_parameters);
		if (SUCCEEDED(result) && m_parameters.window != 0)
		{
			result = createSwapChain(static_cast<HWND>(m_parameters.window));
			if (SUCCEEDED(result))
			{
				result = createBackBufferTargets(m_width, m_height);
			}
		}
		if (SUCCEEDED(result))
		{
			result = createPipelineResources();
		}
		for (unsigned int i = 0; SUCCEEDED(result) &&
			i < m_resources.size(); ++i)
		{
			ResourceSlot &slot = m_resources[i];
			if (slot.kind == RESOURCE_BUFFER)
			{
				if (m_rigidRanges) reserveRigidMirror(slot, nullptr);
				result = recreateBuffer(slot);
				if (SUCCEEDED(result))
				{
					slot.bufferContentValid =
						slot.bufferDescriptor.usage == RENDER_USAGE_IMMUTABLE &&
						slot.immutableBufferRecoverySource.size() ==
							slot.bufferDescriptor.byteCount;
				}
			}
			else if (slot.kind == RESOURCE_TEXTURE)
			{
				result = recreateTexture(slot);
			}
		}
		if (FAILED(result))
		{
			for (unsigned int i = 0; i < m_resources.size(); ++i)
			{
				releaseNativeSlot(m_resources[i]);
			}
			releasePipelineResources();
			releaseBackBufferTargets();
			releaseDeviceObjects();
			// A failed recovery cannot leave logical slots, allocator state, or
			// active aliases attached to a dead native device. Return to the same
			// clean state as shutdown so a later initialize is safe.
			m_activeRenderTarget = 0;
			m_activeDepthStencil = 0;
			shutdownInternal();
			return TranslateResult(result);
		}
		bindDefaultRenderTargets();
		m_pipelineBound = false;
		m_vertexBufferBound = false;
		m_indexBufferBound = false;
		m_topologyBound = false;
		m_renderTargetsBound = defaultRenderTarget() != 0;
		markTextureBindingsEmpty();
		m_viewportBound = defaultRenderTarget() != 0;
		m_gpuTiming.attach(m_device, m_context);
		m_presentTiming.attachDevice();
		return RENDER_RESULT_OK;
	}

	RenderResult resizeInternal(unsigned int width, unsigned int height,
		bool recoverOnDeviceRemoval, bool *recovered)
	{
		if (!isOwner() || m_frameOpen)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (width == 0 || height == 0 ||
			(width == m_width && height == m_height))
		{
			// DXGI rejects zero-sized ResizeBuffers calls while a window is
			// minimized.  Keep the last valid targets alive and defer the actual
			// resize until a non-zero client area is reported.
			return RENDER_RESULT_OK;
		}
		if (m_offscreenBenchmark)
			return TranslateResult(failOffscreenBenchmark(E_INVALIDARG, "target_resize"));
		m_gpuTiming.resize();
		if (m_swapChain != 0)
		{
			const unsigned int previousWidth = m_width;
			const unsigned int previousHeight = m_height;
			m_activeRenderTarget = 0;
			m_activeDepthStencil = 0;
			m_activeColorResource = 0;
			m_activeDepthResource = 0;
			m_context->OMSetRenderTargets(0, 0, 0);
			unbindTextureResources();
			releaseBackBufferTargets();
			RenderResult retryFault = RENDER_RESULT_OK;
			const bool injectRemoval = recoverOnDeviceRemoval &&
				consumeResourceFault(
					RENDER_RESOURCE_FAULT_RESIZE_RECOVERY_RETRY_TARGETS,
					&retryFault);
			if (injectRemoval)
			{
				m_faultPoint = RENDER_RESOURCE_FAULT_RESIZE_TARGETS;
				m_faultCountdown = 1;
				m_faultResult = retryFault;
			}
			HRESULT result = injectRemoval ? DXGI_ERROR_DEVICE_REMOVED :
				m_swapChain->ResizeBuffers(0, width, height,
					DXGI_FORMAT_UNKNOWN, 0);
			if (FAILED(result))
			{
				// ResizeBuffers is one of the DXGI calls that can first surface a
				// removed, reset, or hung device.  The old swap chain is no longer a
				// valid recovery target in that case: attempting to recreate its
				// back-buffer views merely preserves the failure and can leave the
				// bridge rendering into a black frame.  recoverDevice() releases and
				// recreates native resources in place while retaining every logical
				// handle, so retry the requested size on the fresh swap chain exactly
				// once.
				const RenderResult translatedResult = TranslateResult(result);
				if (translatedResult == RENDER_RESULT_DEVICE_REMOVED &&
					recoverOnDeviceRemoval)
				{
					return recoverAndRetryResize(width, height, recovered);
				}
				if (SUCCEEDED(createBackBufferTargets(previousWidth,
					previousHeight)))
				{
					bindDefaultRenderTargets();
				}
				else
				{
					shutdownInternal();
				}
				return translatedResult;
			}
			RenderResult injectedResult = RENDER_RESULT_OK;
			const bool failRecovery = recoverOnDeviceRemoval &&
				consumeResourceFault(
					RENDER_RESOURCE_FAULT_RESIZE_TARGETS_RECOVERY_FAILURE,
					&injectedResult);
			if (failRecovery)
			{
				m_faultPoint = RENDER_RESOURCE_FAULT_TEXTURE_RECOVERY;
				m_faultCountdown = 1;
				m_faultResult = injectedResult;
			}
			const bool failRollback = consumeResourceFault(
				RENDER_RESOURCE_FAULT_RESIZE_TARGETS_AND_ROLLBACK,
				&injectedResult);
			if (failRecovery)
				result = DXGI_ERROR_DEVICE_REMOVED;
			else if (failRollback || consumeResourceFault(
				RENDER_RESOURCE_FAULT_RESIZE_TARGETS, &injectedResult))
				result = TranslateInjectedFault(injectedResult);
			else
				result = createBackBufferTargets(width, height);
			if (FAILED(result))
			{
				m_activeRenderTarget = 0;
				m_activeDepthStencil = 0;
				m_activeColorResource = 0;
				m_activeDepthResource = 0;
				releaseBackBufferTargets();
				// ResizeBuffers succeeded, but acquiring a view can be the first
				// operation to report removal. The resized swap chain and its old
				// targets cannot be used for rollback on that device.
				if (TranslateResult(result) == RENDER_RESULT_DEVICE_REMOVED &&
					recoverOnDeviceRemoval)
				{
					return recoverAndRetryResize(width, height, recovered);
				}
				if (SUCCEEDED(m_swapChain->ResizeBuffers(0, previousWidth,
					previousHeight, DXGI_FORMAT_UNKNOWN, 0)) &&
					!failRollback &&
					SUCCEEDED(createBackBufferTargets(previousWidth,
						previousHeight)))
				{
					m_width = previousWidth;
					m_height = previousHeight;
					m_parameters.width = previousWidth;
					m_parameters.height = previousHeight;
					bindDefaultRenderTargets();
				}
				else
				{
					shutdownInternal();
				}
				return TranslateResult(result);
			}
			m_width = width;
			m_height = height;
			bindDefaultRenderTargets();
			m_parameters.width = width;
			m_parameters.height = height;
		}
		else
		{
			m_width = width;
			m_height = height;
			m_parameters.width = width;
			m_parameters.height = height;
		}
		return RENDER_RESULT_OK;
	}

	RenderResult recoverAndRetryResize(unsigned int width, unsigned int height,
		bool *recovered)
	{
		const RenderResult recoveryResult = recoverDevice();
		if (recoveryResult != RENDER_RESULT_OK)
		{
			return recoveryResult;
		}
		if (recovered != 0)
			*recovered = true;
		const RenderResult retryResult = resizeInternal(width, height, false,
			recovered);
		if (retryResult != RENDER_RESULT_OK)
		{
			// Recovery replaced every native texture. The threaded wrapper
			// cannot trust GPU-authored content after a failed retry, even
			// when the old-size back buffer was restored.
			shutdownInternal();
		}
		return retryResult;
	}

	virtual RenderResult resize(unsigned int width, unsigned int height)
	{
		bool recovered = false;
		return resizeWithRecovery(width, height, &recovered);
	}

	virtual RenderResult resizeWithRecovery(unsigned int width,
		unsigned int height, bool *recovered)
	{
		if (recovered == 0)
			return RENDER_RESULT_INVALID_ARGUMENT;
		*recovered = false;
		return resizeInternal(width, height, true, recovered);
	}

	virtual RenderResult present()
	{
		rts::frame_timing::Scope presentTiming(rts::frame_timing::RendererPresent);
		if (!isOwner() || m_frameOpen)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (!m_offscreenBenchmark && m_swapChain == 0)
		{
			m_gpuTiming.cancel(detail::GpuTimingUnpresented);
			// Headless passes have no Present call to surface asynchronous device
			// removal.  Query the device at this lifecycle boundary instead of
			// silently reporting success after a lost GPU.
			return TranslateResult(m_device->GetDeviceRemovedReason());
		}
		if (m_offscreenBenchmark)
		{
			if (FAILED(m_offscreenResult))
				return TranslateResult(m_offscreenResult);
			if (!m_offscreenFramePending)
				return TranslateResult(failOffscreenBenchmark(E_FAIL, "frame_not_begun"));
		}
		const bool gammaApplied = !isPresentationIdentity() && isDefaultBackBufferTarget();
		if (m_gpuTiming.enabled()) m_gpuTiming.beforeResolve(gpuTimingFrameInfo(gammaApplied));
		const RenderResult resolveResult = resolveBackBuffer();
		if (resolveResult != RENDER_RESULT_OK)
		{
			m_gpuTiming.cancel(detail::GpuTimingPresentFailed);
			if (m_offscreenBenchmark)
				rejectOffscreenFrame(TranslateInjectedFault(resolveResult), "resolve");
			return resolveResult;
		}
		m_gpuTiming.afterResolve();
		if (gammaApplied)
		{
			const RenderResult transformResult = applyPresentationGamma();
			if (transformResult != RENDER_RESULT_OK)
			{
				m_gpuTiming.cancel(detail::GpuTimingPresentFailed);
				if (m_offscreenBenchmark)
					rejectOffscreenFrame(TranslateInjectedFault(transformResult), "gamma_pass");
				return transformResult;
			}
		}
		m_gpuTiming.beforePresent();
		if (m_offscreenBenchmark)
			return TranslateResult(submitOffscreenFrame());
#ifdef RTS_HAS_PRESENT_CADENCE
		// The optional idle interval is never part of DXGI's Present timing.
		if (auto *pilot = m_presentTiming.pilot())
			pilot->ready(static_cast<HWND>(m_parameters.window), m_swapInterval);
#endif
		const uint64_t cpuPresentStart = detail::BeginPresentTiming(m_gpuTiming, m_presentTiming);
		const HRESULT presentResult = m_swapChain->Present(
			m_swapInterval, 0);
		detail::EndPresentTiming(m_gpuTiming, m_presentTiming, cpuPresentStart, presentResult,
			m_swapInterval, 0, m_width, m_height);
		HRESULT finalResult = presentResult;
		if (SUCCEEDED(presentResult))
		{
			finalResult = m_device->GetDeviceRemovedReason();
			if (FAILED(finalResult)) m_gpuTiming.failPresentation(finalResult);
		}
#if defined(_WIN64)
		if (BenchmarkFrames().active) BenchmarkFrames().completedPresent(presentResult, finalResult);
#endif
#ifdef RTS_HAS_PRESENT_CADENCE
		if (auto *pilot = m_presentTiming.pilot())
			pilot->completed(cpuPresentStart, presentResult, finalResult);
#endif
		return TranslateResult(finalResult);
	}

	virtual RenderResult setSwapInterval(unsigned int interval)
	{
		if (interval > RENDER_SWAP_INTERVAL_MAX || !isOwner() || m_frameOpen)
			return RENDER_RESULT_INVALID_ARGUMENT;
		if (!isOperational())
			return RENDER_RESULT_INVALID_ARGUMENT;
		if (m_offscreenBenchmark)
			return RENDER_RESULT_OK;
		if (m_swapChain == 0)
			return RENDER_RESULT_UNSUPPORTED;
		m_swapInterval = interval;
		return RENDER_RESULT_OK;
	}

	virtual RenderResult getSwapInterval(unsigned int *interval) const
	{
		if (interval == 0 || !isOwner() || m_frameOpen)
			return RENDER_RESULT_INVALID_ARGUMENT;
		if (!isOperational())
			return RENDER_RESULT_INVALID_ARGUMENT;
		if (!m_offscreenBenchmark && m_swapChain == 0)
			return RENDER_RESULT_UNSUPPORTED;
		*interval = m_swapInterval;
		return RENDER_RESULT_OK;
	}

	virtual RenderResult setGamma(float gamma, float brightness, float contrast,
		bool calibrate, bool useLimit)
	{
		if (!isOwner() || m_frameOpen || !isOperational())
			return RENDER_RESULT_INVALID_ARGUMENT;
		if (!m_offscreenBenchmark && m_swapChain == 0)
			return RENDER_RESULT_UNSUPPORTED;
		if (gamma != gamma || brightness != brightness || contrast != contrast)
			return RENDER_RESULT_INVALID_ARGUMENT;
		// Match DX8Wrapper::Set_Gamma: finite values outside the legacy UI
		// range are clamped, while NaN is rejected instead of propagating an
		// undefined pow() result into the presentation shader.
		m_gamma = gamma < 0.6f ? 0.6f : (gamma > 6.0f ? 6.0f : gamma);
		m_brightness = brightness < -0.5f ? -0.5f :
			(brightness > 0.5f ? 0.5f : brightness);
		m_contrast = contrast < 0.5f ? 0.5f :
			(contrast > 2.0f ? 2.0f : contrast);
		m_gammaCalibrate = calibrate;
		m_gammaUseLimit = useLimit;
		return RENDER_RESULT_OK;
	}

	virtual RenderResult getGamma(float *gamma, float *brightness,
		float *contrast, bool *calibrate, bool *useLimit) const
	{
		if (gamma == 0 || brightness == 0 || contrast == 0 ||
			calibrate == 0 || useLimit == 0 || !isOwner() || m_frameOpen ||
			!isOperational())
			return RENDER_RESULT_INVALID_ARGUMENT;
		if (!m_offscreenBenchmark && m_swapChain == 0)
			return RENDER_RESULT_UNSUPPORTED;
		*gamma = m_gamma;
		*brightness = m_brightness;
		*contrast = m_contrast;
		*calibrate = m_gammaCalibrate;
		*useLimit = m_gammaUseLimit;
		return RENDER_RESULT_OK;
	}

	virtual RenderResult getBackBufferInfo(RenderBackBufferInfo *info) const
	{
		if (!isOwner() || info == 0 || (!m_offscreenBenchmark && m_swapChain == 0))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		D3D11_TEXTURE2D_DESC descriptor;
		if (m_offscreenBenchmark)
		{
			if (m_renderTargetResource == 0)
				return RENDER_RESULT_FAILED;
			static_cast<ID3D11Texture2D *>(m_renderTargetResource)->GetDesc(&descriptor);
		}
		else
		{
			ID3D11Texture2D *backBuffer = 0;
			const HRESULT result = m_swapChain->GetBuffer(0,
				__uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&backBuffer));
			if (FAILED(result))
				return TranslateResult(result);
			backBuffer->GetDesc(&descriptor);
			backBuffer->Release();
		}
		const RenderFormat format = TranslateBackBufferFormat(descriptor.Format);
		if (format == RENDER_FORMAT_UNKNOWN || descriptor.Width == 0 ||
			descriptor.Height == 0 || descriptor.SampleDesc.Count != 1)
		{
			return RENDER_RESULT_UNSUPPORTED;
		}
		info->width = descriptor.Width;
		info->height = descriptor.Height;
		info->multisampleCount = m_multisampleCount;
		info->format = format;
		return RENDER_RESULT_OK;
	}

	virtual RenderResult beginFrame()
	{
		if (!isOwner() || m_frameOpen)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (m_offscreenBenchmark)
		{
			if (FAILED(m_offscreenResult))
				return TranslateResult(m_offscreenResult);
			// A projected-shadow texture producer can end without presenting.
			// Its GPU commands remain ordered before the next terminal frame.
			const HRESULT result = pollOffscreenFrames(false);
			if (FAILED(result))
				return TranslateResult(result);
			m_offscreenFramePending = true;
		}
		if (m_gpuTiming.enabled()) m_gpuTiming.begin(gpuTimingFrameInfo(false));
		if (!m_offscreenBenchmark)
			m_presentTiming.beginFrame();
		bindDefaultRenderTargets();
		bindDefaultViewport(m_width, m_height);
		bool needsTextureReset = !m_textureBindingsValid;
		for (unsigned int stage = 0; !needsTextureReset &&
			stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
		{
			needsTextureReset = m_boundTextures[stage].isValid();
		}
		if (needsTextureReset)
		{
			unbindTextureResources();
		}
		m_pipelineStateValid = false;
		m_transformConstantsOrdinaryRestorePending = false;
		m_transformConstantsValid = false;
		m_transformConstantsForInstancing = false;
		m_instancedReuseLayoutValid = false;
		m_originalWorldAdmissionValid = false;
		// A frame reset must discard, never NO_OVERWRITE an earlier live slice.
		m_transformArenaPolicy.reset();
		m_pipelineBound = false;
#if defined(_MSC_VER) && defined(_M_X64)
		m_worldNormalCache.invalidate();
		m_worldViewNormalCache.invalidate();
#endif
		m_vertexBufferBound = false;
		m_indexBufferBound = false;
		m_topologyBound = false;
		m_frameOpen = true;
		return RENDER_RESULT_OK;
	}

	virtual RenderResult updateBuffer(GpuHandle buffer, const void *data,
		size_t byteCount, size_t destinationOffset,
		RenderBufferUpdateMode mode)
	{
		if (!m_frameOpen)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		return updateBufferResource(buffer, data, byteCount,
			destinationOffset, mode);
	}

	virtual RenderResult updateBufferResource(GpuHandle buffer,
		const void *data, size_t byteCount, size_t destinationOffset,
		RenderBufferUpdateMode mode)
	{
		rts::frame_timing::Scope uploadTiming(rts::frame_timing::RendererBufferUpload);
		if (!isOwner() || data == 0 || byteCount == 0 ||
			!m_handles->isLive(buffer))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		ResourceSlot &slot = m_resources[buffer.index()];
		if (slot.kind != RESOURCE_BUFFER || destinationOffset > slot.byteCount ||
			byteCount > slot.byteCount - destinationOffset)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (slot.usage == RENDER_USAGE_IMMUTABLE)
		{
			return RENDER_RESULT_UNSUPPORTED;
		}
		if (mode != RENDER_BUFFER_UPDATE_PRESERVE &&
			mode != RENDER_BUFFER_UPDATE_DISCARD &&
			mode != RENDER_BUFFER_UPDATE_NO_OVERWRITE)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		const bool rangeUpdate = mode != RENDER_BUFFER_UPDATE_PRESERVE;
		if (rangeUpdate && (slot.usage != RENDER_USAGE_DYNAMIC ||
			(slot.binding != RENDER_BUFFER_VERTEX &&
			 slot.binding != RENDER_BUFFER_INDEX) ||
			(mode == RENDER_BUFFER_UPDATE_DISCARD && destinationOffset != 0)))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		const bool fullWrite = destinationOffset == 0 && byteCount == slot.byteCount;
		if (slot.usage == RENDER_USAGE_DYNAMIC &&
			mode == RENDER_BUFFER_UPDATE_PRESERVE && !fullWrite &&
			(slot.binding & (RENDER_BUFFER_VERTEX | RENDER_BUFFER_INDEX)) == 0)
			return RENDER_RESULT_UNSUPPORTED;
		const size_t destinationEnd = destinationOffset + byteCount;
		if (!PrepareBufferRangeUpdate(&slot.initializedBufferRanges,
			destinationOffset, destinationEnd,
			mode == RENDER_BUFFER_UPDATE_DISCARD))
		{
			return RENDER_RESULT_OUT_OF_MEMORY;
		}
		const bool maintainImage =
			(slot.binding & RENDER_BUFFER_INDEX) != 0 ||
			(slot.usage == RENDER_USAGE_DEFAULT && slot.binding == RENDER_BUFFER_VERTEX &&
			 !slot.bufferImage.empty()) ||
			(slot.usage == RENDER_USAGE_DYNAMIC &&
			 (slot.binding & (RENDER_BUFFER_VERTEX | RENDER_BUFFER_INDEX)) != 0);
		// Invalidate before image allocation or a driver call can change bytes.
		// Even a failed accepted upload must not reuse an earlier proof.
		advanceBufferContentVersion(slot);
		if (maintainImage && slot.bufferImage.size() != slot.byteCount)
		{
			try
			{
				slot.bufferImage.assign(slot.byteCount, 0);
				slot.bufferImageZeroFrom = 0;
			}
			catch (...)
			{
				return RENDER_RESULT_OUT_OF_MEMORY;
			}
		}
		if (slot.usage == RENDER_USAGE_DYNAMIC)
		{
			D3D11_MAPPED_SUBRESOURCE mapped;
			// NO_OVERWRITE is the only operation that promises the written range
			// does not overlap queued GPU reads. PRESERVE must use a fresh backing
			// allocation and republish the CPU image; it cannot assume a fence.
			const D3D11_MAP mapMode = mode == RENDER_BUFFER_UPDATE_NO_OVERWRITE ?
				D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD;
			const HRESULT result = m_context->Map(slot.resource, 0,
				mapMode, 0, &mapped);
			if (FAILED(result))
			{
				return TranslateResult(result);
			}
			if (mapped.pData == 0)
			{
				m_context->Unmap(slot.resource, 0);
				slot.bufferContentValid = false;
				slot.initializedBufferRanges.clear();
				return RENDER_RESULT_FAILED;
			}
			// Stream a partial PRESERVE into the renamed buffer in ascending
			// order. Never write the old bytes and then revisit them on WC memory.
			unsigned char *destination = static_cast<unsigned char *>(mapped.pData);
			const bool preserve = mode == RENDER_BUFFER_UPDATE_PRESERVE && !fullWrite;
			if (preserve && destinationOffset)
				memcpy(destination, slot.bufferImage.data(), destinationOffset);
			memcpy(destination + destinationOffset, data, byteCount);
			if (preserve && destinationEnd < slot.byteCount)
				memcpy(destination + destinationEnd, slot.bufferImage.data() + destinationEnd,
					slot.byteCount - destinationEnd);
			m_context->Unmap(slot.resource, 0);
			if (maintainImage)
			{
				rts::frame_timing::Scope shadowTiming(rts::frame_timing::RendererBufferShadow);
				if (mode == RENDER_BUFFER_UPDATE_DISCARD)
				{
					// Most transient pages receive repeated short prefixes. Only
					// a shrinking prefix or an intervening append dirtied this tail.
					const size_t end = (std::min)(slot.bufferImageZeroFrom, slot.byteCount);
					if (byteCount < end)
						memset(slot.bufferImage.data() + byteCount, 0, end - byteCount);
					slot.bufferImageZeroFrom = byteCount;
				}
				else if (destinationEnd > slot.bufferImageZeroFrom)
					slot.bufferImageZeroFrom = destinationEnd;
				memcpy(&slot.bufferImage[destinationOffset], data, byteCount);
			}
			ApplyBufferRangeUpdate(&slot.initializedBufferRanges,
				destinationOffset, destinationEnd,
				mode == RENDER_BUFFER_UPDATE_DISCARD);
			slot.bufferContentValid = !slot.initializedBufferRanges.empty();
			return RENDER_RESULT_OK;
		}

		D3D11_BOX destination;
		destination.left = static_cast<UINT>(destinationOffset);
		destination.right = static_cast<UINT>(destinationOffset + byteCount);
		destination.top = 0;
		destination.bottom = 1;
		destination.front = 0;
		destination.back = 1;
		m_context->UpdateSubresource(slot.resource, 0, &destination, data, 0, 0);
		if (maintainImage)
		{
			rts::frame_timing::Scope shadowTiming(rts::frame_timing::RendererBufferShadow);
			memcpy(&slot.bufferImage[destinationOffset], data, byteCount);
		}
		ApplyBufferRangeUpdate(&slot.initializedBufferRanges,
			destinationOffset, destinationEnd,
			mode == RENDER_BUFFER_UPDATE_DISCARD);
		slot.bufferContentValid = !slot.initializedBufferRanges.empty();
		return RENDER_RESULT_OK;
	}

	virtual RenderResult clear(const RenderFloat4 &color, float depth,
		unsigned int stencil)
	{
		unsigned int clearFlags = 0;
		if (m_activeRenderTarget != 0)
		{
			clearFlags |= RENDER_CLEAR_COLOR;
		}
		if (m_activeDepthStencil != 0)
		{
			clearFlags |= RENDER_CLEAR_DEPTH | RENDER_CLEAR_STENCIL;
		}
		return clearTargets(clearFlags, color, depth, stencil);
	}

	virtual RenderResult clearTargets(unsigned int clearFlags,
		const RenderFloat4 &color, float depth, unsigned int stencil)
	{
		const unsigned int validFlags = RENDER_CLEAR_COLOR |
			RENDER_CLEAR_DEPTH | RENDER_CLEAR_STENCIL;
		const bool clearColor = (clearFlags & RENDER_CLEAR_COLOR) != 0;
		const bool clearDepthStencil =
			(clearFlags & (RENDER_CLEAR_DEPTH | RENDER_CLEAR_STENCIL)) != 0;
		if (!isOwner() || !m_frameOpen || clearFlags == 0 ||
			(clearFlags & ~validFlags) != 0 ||
			(clearColor && m_activeRenderTarget == 0) ||
			(clearDepthStencil && m_activeDepthStencil == 0) ||
			((clearFlags & RENDER_CLEAR_DEPTH) != 0 &&
				(depth < 0.0f || depth > 1.0f)))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		const float nativeColor[4] = { color.x, color.y, color.z, color.w };
		if (clearColor)
		{
			m_context->ClearRenderTargetView(m_activeRenderTarget, nativeColor);
		}
		if (clearDepthStencil)
		{
			UINT nativeFlags = 0;
			if ((clearFlags & RENDER_CLEAR_DEPTH) != 0)
			{
				nativeFlags |= D3D11_CLEAR_DEPTH;
			}
			if ((clearFlags & RENDER_CLEAR_STENCIL) != 0)
			{
				nativeFlags |= D3D11_CLEAR_STENCIL;
			}
			m_context->ClearDepthStencilView(m_activeDepthStencil,
				nativeFlags, depth,
				static_cast<UINT8>(stencil));
		}
		return RENDER_RESULT_OK;
	}

	virtual RenderResult setRenderTargets(const RenderTargetBinding &binding)
	{
		if (!isOwner() || !m_frameOpen)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (binding.useBackBufferColor && binding.hasColor)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (binding.useBackBufferDepth && binding.hasDepth)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (binding.hasColor && !binding.color.resource.isValid())
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (binding.hasDepth && !binding.depth.resource.isValid())
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (binding.hasColor && (binding.color.mip != 0 ||
			binding.color.arraySlice != 0))
		{
			return RENDER_RESULT_UNSUPPORTED;
		}
		if (binding.hasDepth && (binding.depth.mip != 0 ||
			binding.depth.arraySlice != 0))
		{
			return RENDER_RESULT_UNSUPPORTED;
		}

		if (!binding.useBackBufferColor && !binding.hasColor &&
			!binding.useBackBufferDepth && !binding.hasDepth)
		{
			if (m_renderTargetsBound && m_activeRenderTarget == 0 &&
				m_activeDepthStencil == 0 && m_textureBindingsValid)
			{
				return RENDER_RESULT_OK;
			}
			if (!m_textureBindingsValid)
			{
				unbindTextureResources();
			}
			if (!m_renderTargetsBound || m_activeRenderTarget != 0 ||
				m_activeDepthStencil != 0)
			{
				m_context->OMSetRenderTargets(0, 0, 0);
			}
			m_activeRenderTarget = 0;
			m_activeDepthStencil = 0;
			m_activeColorResource = 0;
			m_activeDepthResource = 0;
			m_renderTargetsBound = true;
			return RENDER_RESULT_OK;
		}

		ID3D11RenderTargetView *colorView = 0;
		ID3D11Resource *colorResource = 0;
		if (binding.useBackBufferColor)
		{
			if (defaultRenderTarget() == 0)
			{
				return RENDER_RESULT_UNSUPPORTED;
			}
			colorView = defaultRenderTarget();
			colorResource = defaultColorResource();
		}
		else if (binding.hasColor)
		{
			const GpuHandle colorTarget = binding.color.resource;
			if (!m_handles->isLive(colorTarget))
			{
				return RENDER_RESULT_INVALID_ARGUMENT;
			}
			ResourceSlot &colorSlot = m_resources[colorTarget.index()];
			if (colorSlot.kind != RESOURCE_TEXTURE ||
				colorSlot.renderTarget == 0)
			{
				return RENDER_RESULT_INVALID_ARGUMENT;
			}
			colorView = colorSlot.renderTarget;
			colorResource = colorSlot.resource;
		}

		ID3D11DepthStencilView *depthView = 0;
		ID3D11Resource *depthResource = 0;
		if (binding.useBackBufferDepth)
		{
			const bool customSingleSampleColor = colorResource != 0 &&
				colorResource != defaultColorResource();
			depthView = customSingleSampleColor ? m_depthStencil :
				defaultDepthStencil();
			depthResource = customSingleSampleColor ?
				static_cast<ID3D11Resource *>(m_depthTexture) :
				defaultDepthResource();
			if (depthView == 0)
			{
				return RENDER_RESULT_UNSUPPORTED;
			}
		}
		else if (binding.hasDepth)
		{
			const GpuHandle depthTarget = binding.depth.resource;
			if (!m_handles->isLive(depthTarget))
			{
				return RENDER_RESULT_INVALID_ARGUMENT;
			}
			ResourceSlot &depthSlot = m_resources[depthTarget.index()];
			if (depthSlot.kind != RESOURCE_TEXTURE ||
				depthSlot.depthStencil == 0)
			{
				return RENDER_RESULT_INVALID_ARGUMENT;
			}
			depthView = depthSlot.depthStencil;
			depthResource = depthSlot.resource;
		}
		if (colorResource != 0 && colorResource == depthResource)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (colorResource != 0 && depthResource != 0)
		{
			D3D11_RESOURCE_DIMENSION colorDimension;
			D3D11_RESOURCE_DIMENSION depthDimension;
			colorResource->GetType(&colorDimension);
			depthResource->GetType(&depthDimension);
			if (colorDimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D ||
				depthDimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D)
			{
				return RENDER_RESULT_UNSUPPORTED;
			}

			ID3D11Texture2D *colorTexture = 0;
			ID3D11Texture2D *depthTexture = 0;
			HRESULT result = colorResource->QueryInterface(__uuidof(ID3D11Texture2D),
				reinterpret_cast<void **>(&colorTexture));
			if (SUCCEEDED(result))
			{
				result = depthResource->QueryInterface(__uuidof(ID3D11Texture2D),
					reinterpret_cast<void **>(&depthTexture));
			}
			if (FAILED(result) || colorTexture == 0 || depthTexture == 0)
			{
				if (depthTexture != 0)
				{
					depthTexture->Release();
				}
				if (colorTexture != 0)
				{
					colorTexture->Release();
				}
				return TranslateResult(FAILED(result) ? result : E_NOINTERFACE);
			}

			D3D11_TEXTURE2D_DESC colorDescriptor;
			D3D11_TEXTURE2D_DESC depthDescriptor;
			colorTexture->GetDesc(&colorDescriptor);
			depthTexture->GetDesc(&depthDescriptor);
			const bool compatible =
				colorDescriptor.Width == depthDescriptor.Width &&
				colorDescriptor.Height == depthDescriptor.Height &&
				colorDescriptor.SampleDesc.Count ==
					depthDescriptor.SampleDesc.Count &&
				colorDescriptor.SampleDesc.Quality ==
					depthDescriptor.SampleDesc.Quality;
			depthTexture->Release();
			colorTexture->Release();
			if (!compatible)
			{
				return RENDER_RESULT_INVALID_ARGUMENT;
			}
		}
		// Once a logical resource is bound as an output, its CPU shadow is no
		// longer authoritative: a later draw or clear may modify it entirely on
		// the GPU.  Record that fact before the fast path below so device
		// recovery never restores a custom color/depth target from stale upload
		// bytes.  The replacement is cleared by recreateTexture() when no valid
		// CPU image remains.
		if (binding.hasColor)
		{
			ResourceSlot &colorSlot = m_resources[
				binding.color.resource.index()];
			colorSlot.gpuAuthoritative = true;
		}
		if (binding.hasDepth)
		{
			ResourceSlot &depthSlot = m_resources[
				binding.depth.resource.index()];
			depthSlot.gpuAuthoritative = true;
		}
		const bool sameTargets = m_renderTargetsBound &&
			m_activeRenderTarget == colorView &&
			m_activeDepthStencil == depthView &&
			m_activeColorResource == colorResource &&
			m_activeDepthResource == depthResource;
		if (sameTargets && m_textureBindingsValid)
		{
			return RENDER_RESULT_OK;
		}
		// OMSetRenderTargets implicitly unbinds any SRV that aliases a new
		// output resource.  Invalidate those cached stages before changing
		// targets so a later setTexture call cannot incorrectly suppress the
		// required rebind, while preserving unrelated SRVs across the transition.
		if (!sameTargets)
		{
			invalidateTextureBindingsForTargets(colorResource, depthResource);
		}
		else if (!m_textureBindingsValid)
		{
			unbindTextureResources();
		}
		if (!sameTargets)
		{
			m_context->OMSetRenderTargets(colorView == 0 ? 0 : 1,
				colorView == 0 ? 0 : &colorView, depthView);
		}
		m_activeRenderTarget = colorView;
		m_activeDepthStencil = depthView;
		m_activeColorResource = colorResource;
		m_activeDepthResource = depthResource;
		m_renderTargetsBound = true;
		return RENDER_RESULT_OK;
	}

	virtual RenderResult setRenderTargets(GpuHandle colorTarget,
		GpuHandle depthTarget)
	{
		RenderTargetBinding binding;
		// Preserve the original two-handle contract: two invalid handles restore
		// the swap-chain targets, while one valid handle binds only that custom
		// attachment.  Callers that need a custom color plus default depth use the
		// explicit RenderTargetBinding overload.
		if (!colorTarget.isValid() && !depthTarget.isValid())
		{
			return setRenderTargets(binding);
		}
		binding.useBackBufferColor = false;
		binding.useBackBufferDepth = false;
		if (colorTarget.isValid())
		{
			binding.hasColor = true;
			binding.color.resource = colorTarget;
		}
		if (depthTarget.isValid())
		{
			binding.hasDepth = true;
			binding.depth.resource = depthTarget;
		}
		return setRenderTargets(binding);
	}

	virtual RenderResult setViewport(float x, float y, float width,
		float height, float minimumDepth, float maximumDepth)
	{
		if (!isOwner() || !m_frameOpen || width <= 0.0f || height <= 0.0f ||
			minimumDepth < 0.0f || maximumDepth > 1.0f ||
			minimumDepth > maximumDepth)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (m_viewportBound && m_viewportX == x && m_viewportY == y &&
			m_viewportWidth == width && m_viewportHeight == height &&
			m_viewportMinimumDepth == minimumDepth &&
			m_viewportMaximumDepth == maximumDepth)
		{
			return RENDER_RESULT_OK;
		}
		D3D11_VIEWPORT viewport;
		viewport.TopLeftX = x;
		viewport.TopLeftY = y;
		viewport.Width = width;
		viewport.Height = height;
		viewport.MinDepth = minimumDepth;
		viewport.MaxDepth = maximumDepth;
		m_context->RSSetViewports(1, &viewport);
		m_viewportX = x;
		m_viewportY = y;
		m_viewportWidth = width;
		m_viewportHeight = height;
		m_viewportMinimumDepth = minimumDepth;
		m_viewportMaximumDepth = maximumDepth;
		m_viewportBound = true;
		// Viewport coordinates are part of the transform constant payload, not
		// the native pipeline object.  Keep the published logical state cached so
		// the draw boundary can republish those constants without rebuilding the
		// entire pipeline.
		m_transformConstantsChanged = true;
		return RENDER_RESULT_OK;
	}

	// The legacy additive and alpha sprite presets can alternate within the
	// depth-sorted stream. Preserve every draw and all SRV validation. Skip
	// non-blend setup only when the published constants and pipeline match.
	bool canReuseOrdinaryBlendInputs(const LegacyLogicalState &state,
		LegacyVertexFormat vertexFormat, unsigned int texturePresenceMask,
		unsigned int vertexLayoutFlags, ID3D11InputLayout *inputLayout,
		bool instancedConstants)
	{
		if (instancedConstants || !state.pipeline.blend.blendEnable ||
			state.pipeline.pixelProgram != RENDER_LEGACY_PIXEL_FIXED_FUNCTION ||
			state.pipeline.vertexProgram != RENDER_LEGACY_VERTEX_FIXED_FUNCTION ||
			!(texturePresenceMask & 1U) || CountActiveFixedFunctionStages(state.pipeline) != 1)
			return false;
		if (!m_pipelineStateValid || !m_pipelineBound || !m_cachedLegacyStateValid ||
			!m_transformConstantsValid || m_transformConstantsChanged ||
			m_transformConstantsForInstancing || m_transformConstantsOrdinaryRestorePending)
			return false;
		if (m_cachedLegacyVertexFormat != vertexFormat ||
			m_cachedLegacyTexturePresenceMask != texturePresenceMask ||
			m_cachedLegacyCubeTextureMask != m_boundCubeTextureMask ||
			m_cachedLegacySignedTextureMask != m_boundSignedTextureMask ||
			m_cachedLegacyVertexLayoutFlags != vertexLayoutFlags ||
			m_cachedLegacyInputLayout != inputLayout)
			return false;
		const LegacyPipelineState &previous = m_cachedLegacyState.pipeline;
		const unsigned int shaderDelta = previous.shaderBits ^ state.pipeline.shaderBits;
		// ShaderClass destination blend bits 5..7 and source bits 14..15.
		// The write mask also determines whether the pixel shader is bound.
		if (!shaderDelta || (shaderDelta & ~0xc0e0U) || !previous.blend.blendEnable ||
			previous.blend.colorWriteMask != state.pipeline.blend.colorWriteMask)
			return false;
		if ((m_blendPublicationControls & 0x1f80U) != 0x1f80U ||
			(detail::ReadNormalMatrixCacheControls() & ~0x3fU) != m_blendPublicationControls)
			return false;
		static_assert(offsetof(LegacyLogicalState, pipeline) == 0 &&
			offsetof(LegacyPipelineState, shaderBits) == 0, "legacy state prefix");
		const size_t header = sizeof(previous.shaderBits);
		const size_t blend = offsetof(LegacyPipelineState, blend);
		const size_t afterBlend = blend + sizeof(previous.blend);
		const unsigned char *oldBytes = reinterpret_cast<const unsigned char *>(&m_cachedLegacyState);
		const unsigned char *newBytes = reinterpret_cast<const unsigned char *>(&state);
		if (memcmp(oldBytes + header, newBytes + header, blend - header) != 0)
			return false;
		if (memcmp(oldBytes + afterBlend, newBytes + afterBlend,
			sizeof(previous) - afterBlend) != 0)
			return false;
		if (memcmp(oldBytes + sizeof(previous), newBytes + sizeof(previous),
			sizeof(state) - sizeof(previous)) != 0)
			return false;
		return true;
	}

	void publishLegacyBlend(const LegacyLogicalState &state, ID3D11BlendState *blendState,
		const D3D11_BLEND_DESC &blendDescriptor)
	{
		if (m_boundBlendState != blendState ||
			memcmp(&m_boundBlendDescriptor, &blendDescriptor, sizeof(blendDescriptor)) != 0)
		{
			const float blendFactor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
			m_context->OMSetBlendState(blendState, blendFactor, 0xffffffffU);
		}
		m_boundBlendDescriptor = blendDescriptor;
		m_boundBlendState = blendState;
		m_cachedLegacyState.pipeline.shaderBits = state.pipeline.shaderBits;
		memcpy(&m_cachedLegacyState.pipeline.blend, &state.pipeline.blend, sizeof(state.pipeline.blend));
	}

	struct InstancedWorldAdmission
	{
		InstancedWorldAdmission(const RenderMatrix4 &source, unsigned int validatedControls) :
			world(&source), controls(validatedControls) {}
		const RenderMatrix4 *world;
		unsigned int controls;
	};

	virtual RenderResult setLegacyState(const LegacyLogicalState &state,
		LegacyVertexFormat vertexFormat, unsigned int texturePresenceMask)
	{
		return setLegacyStateInternal(state, vertexFormat, texturePresenceMask, false);
	}

	RenderResult setLegacyStateInternal(const LegacyLogicalState &state,
		LegacyVertexFormat vertexFormat, unsigned int texturePresenceMask,
		bool instancedConstants, const InstancedWorldAdmission *admission = 0)
	{
		if (!isOwner() || !m_frameOpen)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (!instancedConstants) m_instancedReuseLayoutValid = false;
		const bool hasTextures = texturePresenceMask != 0;
		const bool useFullPipeline = hasTextures || vertexFormat ==
			RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
		// The textured shader has inputs for every legacy material/texture
		// channel.  There is no safe canonical vertex declaration for the
		// compact LegacyVertexFormat enum: fabricating COLOR1 or TEXCOORD1..7
		// offsets would read unrelated bytes (or beyond the caller's stride).
		// The bridge always supplies the actual declaration through
		// setLegacyStateForLayout; reject the ambiguous fallback instead of
		// silently binding an inferred declaration.
		if (useFullPipeline && !m_hasInputLayoutOverride)
		{
			return RENDER_RESULT_UNSUPPORTED;
		}
		const bool useSeaWavePipeline = state.pipeline.pixelProgram ==
			RENDER_LEGACY_PIXEL_WATER_SEA || state.pipeline.vertexProgram ==
			RENDER_LEGACY_VERTEX_WATER_SEA;
		if (useSeaWavePipeline &&
			(state.pipeline.pixelProgram != RENDER_LEGACY_PIXEL_WATER_SEA ||
			state.pipeline.vertexProgram != RENDER_LEGACY_VERTEX_WATER_SEA ||
			(texturePresenceMask & 0x03U) != 0x03U))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if ((!useFullPipeline && vertexFormat != RENDER_VERTEX_POSITION3_COLOR) ||
			(useFullPipeline && vertexFormat !=
				RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1))
		{
			return RENDER_RESULT_UNSUPPORTED;
		}
		const unsigned int vertexLayoutFlags = m_hasVertexLayoutFlagsOverride ?
			m_vertexLayoutFlagsOverride : (useFullPipeline ? 0x10bU : 0x02U);
		ID3D11InputLayout *inputLayout = m_hasInputLayoutOverride ?
			m_inputLayoutOverride : (useSeaWavePipeline ? m_seaWaveLayout :
			m_positionColorLayout);
		if (m_pipelineStateValid && m_pipelineBound &&
			m_cachedLegacyStateValid &&
			m_cachedLegacyVertexFormat == vertexFormat &&
			m_cachedLegacyTexturePresenceMask == texturePresenceMask &&
			m_cachedLegacyCubeTextureMask == m_boundCubeTextureMask &&
			m_cachedLegacySignedTextureMask == m_boundSignedTextureMask &&
			m_cachedLegacyVertexLayoutFlags == vertexLayoutFlags &&
			m_cachedLegacyInputLayout == inputLayout &&
			memcmp(&m_cachedLegacyState.pipeline, &state.pipeline, sizeof(state.pipeline)) == 0)
		{
			// Partition the entire representation, including padding and the trailing
			// logical texture mask. A matrix-only change need not rewrite the tail.
			static_assert(offsetof(LegacyLogicalState, pipeline) == 0, "pipeline prefix");
			const size_t first = sizeof(state.pipeline);
			const size_t tail = offsetof(LegacyLogicalState, constants) +
				offsetof(LegacyFixedFunctionConstants, textureTransforms);
			unsigned char *cached = reinterpret_cast<unsigned char *>(&m_cachedLegacyState);
			const unsigned char *incoming = reinterpret_cast<const unsigned char *>(&state);
			const bool sameTail = memcmp(cached + tail, incoming + tail, sizeof(state) - tail) == 0;
			if (sameTail && m_transformConstantsForInstancing == instancedConstants &&
				(instancedConstants || !m_transformConstantsOrdinaryRestorePending) &&
				memcmp(cached + first, incoming + first, tail - first) == 0)
			{
				return RENDER_RESULT_OK;
			}
			// The complete pipeline and layout already matched. The five
			// texture-stage arrays use only that pipeline, even when the
			// material, light or texture matrices have changed. Failed
			// descriptor lookup or upload leaves the publication dirty.
			bool sameStages = false;
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
			sameStages = m_drawColumns && m_stagesPublished &&
				m_transformConstantsValid && !m_transformConstantsChanged &&
				m_transformConstantsForInstancing == instancedConstants && !m_transformConstantsOrdinaryRestorePending;
#endif
			const HRESULT transformResult = updateTransformConstants(state,
				vertexLayoutFlags, texturePresenceMask, m_boundCubeTextureMask, instancedConstants, admission, sameStages);
			if (FAILED(transformResult))
			{
				return TranslateResult(transformResult);
			}
			m_transformConstantsChanged = false;
			// Only the successful publication may advance the logical snapshot.
			memcpy(cached + first, incoming + first, (sameTail ? tail : sizeof(state)) - first);
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
			m_stagesPublished = true;
#endif
			return RENDER_RESULT_OK;
		}
		if (state.pipeline.ambientMaterialSource >
			RENDER_MATERIAL_SOURCE_COLOR2 ||
			state.pipeline.diffuseMaterialSource >
				RENDER_MATERIAL_SOURCE_COLOR2 ||
			state.pipeline.emissiveMaterialSource >
				RENDER_MATERIAL_SOURCE_COLOR2 ||
			state.pipeline.specularMaterialSource >
				RENDER_MATERIAL_SOURCE_COLOR2)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if ((state.pipeline.clipPlaneEnableMask &
				~((1U << LEGACY_CLIP_PLANE_COUNT) - 1U)) != 0U)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (!useFullPipeline && state.pipeline.lightingEnable)
		{
			return RENDER_RESULT_UNSUPPORTED;
		}
		for (unsigned int stage = 0; useFullPipeline &&
			stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
		{
			if (state.pipeline.textureStages[stage].colorOperation >
					RENDER_TEXTURE_OP_LINEAR_INTERPOLATE ||
				state.pipeline.textureStages[stage].alphaOperation >
					RENDER_TEXTURE_OP_LINEAR_INTERPOLATE)
			{
				return RENDER_RESULT_UNSUPPORTED;
			}
		}
		// Clip equations are published in world space.  The fixed-function
		// shader deliberately does not reinterpret them for POSITIONT data;
		// reject that combination instead of silently drawing with clipping
		// disabled.
		if (state.pipeline.clipPlaneEnableMask != 0U &&
			(vertexLayoutFlags & LEGACY_VERTEX_LAYOUT_PRETRANSFORMED) != 0U)
		{
			return RENDER_RESULT_UNSUPPORTED;
		}
		const bool blendOnly = canReuseOrdinaryBlendInputs(state, vertexFormat,
			texturePresenceMask, vertexLayoutFlags, inputLayout, instancedConstants);
		if (!blendOnly)
		{
			const HRESULT transformResult = updateTransformConstants(state,
				vertexLayoutFlags, texturePresenceMask, m_boundCubeTextureMask, instancedConstants, admission);
			if (FAILED(transformResult))
				return TranslateResult(transformResult);
		}

		D3D11_BLEND_DESC blendDescriptor;
		memset(&blendDescriptor, 0, sizeof(blendDescriptor));
		D3D11_RENDER_TARGET_BLEND_DESC &target = blendDescriptor.RenderTarget[0];
		target.BlendEnable = state.pipeline.blend.blendEnable;
		target.SrcBlend = TranslateBlend(state.pipeline.blend.sourceColor);
		target.DestBlend = TranslateBlend(state.pipeline.blend.destinationColor);
		target.BlendOp = TranslateBlendOperation(state.pipeline.blend.colorOperation);
		target.SrcBlendAlpha = TranslateAlphaBlend(
			state.pipeline.blend.sourceAlpha);
		target.DestBlendAlpha = TranslateAlphaBlend(
			state.pipeline.blend.destinationAlpha);
		target.BlendOpAlpha = TranslateBlendOperation(
			state.pipeline.blend.alphaOperation);
		target.RenderTargetWriteMask =
			static_cast<UINT8>(state.pipeline.blend.colorWriteMask & 0x0fU);
		ID3D11BlendState *blendState = 0;
		HRESULT result = findOrCreateBlendState(blendDescriptor, &blendState);
		if (FAILED(result))
		{
			// A failed full bind leaves the previous logical snapshot live.
			// Even a byte-identical retry can describe an unpublished pack.
			if (!blendOnly) m_transformConstantsChanged = true;
			return TranslateResult(result);
		}

		if (blendOnly)
		{
			// The existing resolver protects bound objects and reports allocation
			// failure before this point. Keep no second, unpinned cache entry.
			publishLegacyBlend(state, blendState, blendDescriptor);
			return RENDER_RESULT_OK;
		}

		D3D11_DEPTH_STENCIL_DESC depthDescriptor;
		memset(&depthDescriptor, 0, sizeof(depthDescriptor));
		depthDescriptor.DepthEnable = state.pipeline.depthStencil.depthEnable;
		depthDescriptor.DepthWriteMask = state.pipeline.depthStencil.depthWrite ?
			D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
		depthDescriptor.DepthFunc = TranslateComparison(
			state.pipeline.depthStencil.depthFunction);
		depthDescriptor.StencilEnable = state.pipeline.depthStencil.stencilEnable;
		depthDescriptor.StencilReadMask = static_cast<UINT8>(
			state.pipeline.depthStencil.stencilReadMask);
		depthDescriptor.StencilWriteMask = static_cast<UINT8>(
			state.pipeline.depthStencil.stencilWriteMask);
		depthDescriptor.FrontFace.StencilFunc = TranslateComparison(
			state.pipeline.depthStencil.stencilFunction);
		depthDescriptor.FrontFace.StencilFailOp = TranslateStencilOperation(
			state.pipeline.depthStencil.stencilFail);
		depthDescriptor.FrontFace.StencilDepthFailOp = TranslateStencilOperation(
			state.pipeline.depthStencil.stencilDepthFail);
		depthDescriptor.FrontFace.StencilPassOp = TranslateStencilOperation(
			state.pipeline.depthStencil.stencilPass);
		depthDescriptor.BackFace = depthDescriptor.FrontFace;
		ID3D11DepthStencilState *depthState = 0;
		result = findOrCreateDepthState(depthDescriptor, &depthState);
		if (FAILED(result))
		{
			m_transformConstantsChanged = true;
			return TranslateResult(result);
		}

		D3D11_RASTERIZER_DESC rasterizerDescriptor;
		memset(&rasterizerDescriptor, 0, sizeof(rasterizerDescriptor));
		rasterizerDescriptor.FillMode = state.pipeline.rasterizer.fillMode ==
			RENDER_FILL_WIREFRAME ? D3D11_FILL_WIREFRAME : D3D11_FILL_SOLID;
		switch (state.pipeline.rasterizer.cullMode)
		{
		case RENDER_CULL_NONE:
			rasterizerDescriptor.CullMode = D3D11_CULL_NONE;
			break;
		case RENDER_CULL_FRONT:
			rasterizerDescriptor.CullMode = D3D11_CULL_FRONT;
			break;
		default:
			rasterizerDescriptor.CullMode = D3D11_CULL_BACK;
			break;
		}
		rasterizerDescriptor.FrontCounterClockwise =
			state.pipeline.rasterizer.frontCounterClockwise;
		rasterizerDescriptor.DepthBias = state.pipeline.rasterizer.depthBias;
		rasterizerDescriptor.SlopeScaledDepthBias =
			state.pipeline.rasterizer.slopeScaledDepthBias;
		rasterizerDescriptor.DepthClipEnable = true;
		rasterizerDescriptor.ScissorEnable =
			state.pipeline.rasterizer.scissorEnable;
		// MultisampleEnable controls the line rasterization algorithm even on
		// feature level 11.  Key it to the negotiated device sample count rather
		// than the request; D3D11 ignores this flag on the single-sample RTTs used
		// by the legacy render-to-texture passes, while cached pipeline state stays
		// valid when those passes switch back to the multisampled scene target.
		rasterizerDescriptor.MultisampleEnable = m_multisampleCount > 1;
		ID3D11RasterizerState *rasterizerState = 0;
		result = findOrCreateRasterizerState(rasterizerDescriptor, &rasterizerState);
		if (FAILED(result))
		{
			m_transformConstantsChanged = true;
			return TranslateResult(result);
		}
		ID3D11SamplerState *samplerStates[LEGACY_TEXTURE_STAGE_COUNT] = { 0 };
		if (hasTextures)
		{
			for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT;
				++stage)
			{
				const LegacySamplerState &sampler =
					state.pipeline.textureStages[stage].sampler;
				D3D11_SAMPLER_DESC samplerDescriptor;
				memset(&samplerDescriptor, 0, sizeof(samplerDescriptor));
				samplerDescriptor.Filter = TranslateFilter(sampler);
				samplerDescriptor.AddressU = TranslateAddressMode(sampler.addressU);
				samplerDescriptor.AddressV = TranslateAddressMode(sampler.addressV);
				samplerDescriptor.AddressW = TranslateAddressMode(sampler.addressW);
				samplerDescriptor.MipLODBias = sampler.mipLodBias;
				samplerDescriptor.MaxAnisotropy =
					sampler.maximumAnisotropy == 0 ? 1 : sampler.maximumAnisotropy;
				if (samplerDescriptor.MaxAnisotropy > 16)
				{
					samplerDescriptor.MaxAnisotropy = 16;
				}
				samplerDescriptor.ComparisonFunc = D3D11_COMPARISON_NEVER;
				samplerDescriptor.BorderColor[0] = sampler.borderColor.x;
				samplerDescriptor.BorderColor[1] = sampler.borderColor.y;
				samplerDescriptor.BorderColor[2] = sampler.borderColor.z;
				samplerDescriptor.BorderColor[3] = sampler.borderColor.w;
				// D3DTEXF_NONE disables mip selection altogether.  D3D11 has no
				// separate "no mip" filter bit; pinning both LOD bounds to the base
				// level is the equivalent operation.  Treating NONE as POINT alone
				// still selects lower mip levels under minification and makes smudge
				// and UI surfaces shimmer.
				if (sampler.mipmapping == RENDER_TEXTURE_FILTER_NONE)
				{
					samplerDescriptor.MinLOD = 0.0f;
					samplerDescriptor.MaxLOD = 0.0f;
				}
				else
				{
					// The historical maximum-mip-level state excludes higher-detail
					// levels. The native equivalent is a minimum LOD, not a maximum LOD.
					samplerDescriptor.MinLOD =
						static_cast<float>(sampler.maximumMipLevel);
					samplerDescriptor.MaxLOD = FLT_MAX;
				}
				result = findOrCreateSamplerState(samplerDescriptor,
					&samplerStates[stage], samplerStates, stage);
				if (FAILED(result))
				{
					m_transformConstantsChanged = true;
					return TranslateResult(result);
				}
			}
		}

		const bool weightedVertexInput = (vertexLayoutFlags &
			(LEGACY_VERTEX_LAYOUT_BLEND_WEIGHT0 |
			 LEGACY_VERTEX_LAYOUT_BLEND_WEIGHT1 |
			 LEGACY_VERTEX_LAYOUT_BLEND_INDEX)) != 0U;
		ID3D11VertexShader *vertexShader = useSeaWavePipeline ?
			m_seaWaveVertexShader : (useFullPipeline ?
			(weightedVertexInput ? m_texturedVertexShader :
			 m_texturedUnweightedVertexShader) : m_vertexShader);
		ID3D11PixelShader *pixelShader = useSeaWavePipeline ?
			m_seaWavePixelShader : (useFullPipeline ?
			m_texturedPixelShader : m_pixelShader);
		if (useFullPipeline && state.pipeline.pixelProgram ==
			RENDER_LEGACY_PIXEL_FIXED_FUNCTION)
		{
			const unsigned int activeStages =
				CountActiveFixedFunctionStages(state.pipeline);
			if (activeStages <= 1)
			{
				pixelShader = activeStages == 1 && m_modulationShader &&
					CanUseModulationShader(state.pipeline, texturePresenceMask) ?
					m_modulationShader : m_texturedFixed1PixelShader;
			}
			else if (activeStages == 2)
			{
				pixelShader = m_texturedFixed2PixelShader;
			}
		}
		if (useFullPipeline && state.pipeline.pixelProgram ==
			RENDER_LEGACY_PIXEL_WATER_FLAT)
		{
			pixelShader = m_waterFlatPixelShader;
		}
		else if (useFullPipeline && state.pipeline.pixelProgram ==
			RENDER_LEGACY_PIXEL_WATER_RIVER)
		{
			pixelShader = m_waterRiverPixelShader;
		}
		else if (useFullPipeline && state.pipeline.pixelProgram >=
			RENDER_LEGACY_PIXEL_TERRAIN_BASE &&
			state.pipeline.pixelProgram <=
			RENDER_LEGACY_PIXEL_FLAT_TERRAIN_NOISE2)
		{
			pixelShader = m_terrainPixelShaders[
				state.pipeline.pixelProgram - RENDER_LEGACY_PIXEL_TERRAIN_BASE];
		}
		if (CanDisableLegacyPixelShader(state.pipeline))
		{
			pixelShader = 0;
		}
		const bool pipelineMatches = m_pipelineStateValid &&
			!m_transformConstantsChanged &&
			memcmp(&m_boundBlendDescriptor, &blendDescriptor,
				sizeof(blendDescriptor)) == 0 &&
			memcmp(&m_boundDepthDescriptor, &depthDescriptor,
				sizeof(depthDescriptor)) == 0 &&
			memcmp(&m_boundRasterizerDescriptor, &rasterizerDescriptor,
				sizeof(rasterizerDescriptor)) == 0 &&
			m_boundStencilReference ==
				state.pipeline.depthStencil.stencilReference &&
			m_boundBlendState == blendState &&
			m_boundDepthState == depthState &&
			m_boundRasterizerState == rasterizerState &&
			m_boundInputLayout == inputLayout &&
			m_boundVertexShader == vertexShader &&
			m_boundPixelShader == pixelShader &&
			m_pipelineHasTextures == hasTextures &&
			(!hasTextures || memcmp(m_boundSamplerStates, samplerStates,
				sizeof(samplerStates)) == 0);
		if (pipelineMatches)
		{
			m_pipelineBound = true;
			cacheLegacyState(state, vertexFormat, texturePresenceMask,
				vertexLayoutFlags, inputLayout);
			return RENDER_RESULT_OK;
		}

		const bool forcePipeline = !m_pipelineStateValid;
		const float blendFactor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
		if (forcePipeline || memcmp(&m_boundBlendDescriptor, &blendDescriptor,
			sizeof(blendDescriptor)) != 0 || m_boundBlendState != blendState)
		{
			m_context->OMSetBlendState(blendState, blendFactor, 0xffffffffU);
		}
		if (forcePipeline || memcmp(&m_boundDepthDescriptor, &depthDescriptor,
			sizeof(depthDescriptor)) != 0 || m_boundDepthState != depthState ||
			m_boundStencilReference !=
				state.pipeline.depthStencil.stencilReference)
		{
			m_context->OMSetDepthStencilState(depthState,
				state.pipeline.depthStencil.stencilReference);
		}
		if (forcePipeline || memcmp(&m_boundRasterizerDescriptor,
			&rasterizerDescriptor, sizeof(rasterizerDescriptor)) != 0 ||
			m_boundRasterizerState != rasterizerState)
		{
			m_context->RSSetState(rasterizerState);
		}
		if (forcePipeline || m_boundInputLayout != inputLayout)
		{
			m_context->IASetInputLayout(inputLayout);
		}
		if (forcePipeline || m_boundVertexShader != vertexShader)
		{
			m_context->VSSetShader(vertexShader, 0, 0);
		}
		if (forcePipeline || m_boundPixelShader != pixelShader)
		{
			m_context->PSSetShader(pixelShader, 0, 0);
		}
		if (hasTextures && (forcePipeline || !m_pipelineHasTextures ||
			memcmp(m_boundSamplerStates, samplerStates,
				sizeof(samplerStates)) != 0))
		{
			m_context->PSSetSamplers(0, LEGACY_TEXTURE_STAGE_COUNT,
				samplerStates);
		}
		m_boundBlendDescriptor = blendDescriptor;
		m_boundDepthDescriptor = depthDescriptor;
		m_boundRasterizerDescriptor = rasterizerDescriptor;
		m_boundStencilReference =
			state.pipeline.depthStencil.stencilReference;
		m_boundBlendState = blendState;
		m_boundDepthState = depthState;
		m_boundRasterizerState = rasterizerState;
		m_boundInputLayout = inputLayout;
		m_boundVertexShader = vertexShader;
		m_boundPixelShader = pixelShader;
		m_pipelineHasTextures = hasTextures;
		if (hasTextures)
		{
			memcpy(m_boundSamplerStates, samplerStates,
				sizeof(m_boundSamplerStates));
		}
		m_pipelineBound = true;
		m_pipelineStateValid = true;
		m_transformConstantsChanged = false;
		cacheLegacyState(state, vertexFormat, texturePresenceMask,
			vertexLayoutFlags, inputLayout);
		return RENDER_RESULT_OK;
	}

#if defined(RTS_HAS_DEFERRED_SPRITE_PACK)
	RenderResult publishDeferredSprite(detail::DeferredSpritePack &pack,
		const ThreadedIndexedDraw &draw, unsigned slot)
	{
		using Relations = detail::SpriteStateRelations;
		const auto &state = draw.state;
		const unsigned mask = draw.texturePresenceMask;
		// All runs have the same declaration. Between two state calls the
		// owner only binds geometry and textures and draws; an SRV type
		// change can still invalidate the constant publication.
		if (pack.previous != pack.None && isOwner() && m_frameOpen &&
			m_pipelineStateValid && m_pipelineBound && m_cachedLegacyStateValid &&
			m_transformConstantsValid && !m_transformConstantsChanged &&
			!m_transformConstantsForInstancing && !m_transformConstantsOrdinaryRestorePending &&
			m_cachedLegacyVertexFormat == RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1 &&
			m_cachedLegacyTexturePresenceMask == mask &&
			m_cachedLegacyCubeTextureMask == m_boundCubeTextureMask &&
			m_cachedLegacySignedTextureMask == m_boundSignedTextureMask &&
			m_lastInputLayoutIndex < m_inputLayouts.size())
		{
			auto &layout = m_inputLayouts[m_lastInputLayoutIndex];
			const auto change = pack.relations.Lookup(pack.previous, slot, m_cachedLegacyState, state);
			const unsigned blend = pack.blendSlots[slot];
			if (layout.layout == m_cachedLegacyInputLayout && layout.layout == m_boundInputLayout &&
				layout.layoutFlags == m_cachedLegacyVertexLayoutFlags &&
				(change == Relations::Identical || (change == Relations::Blend &&
					blend && blend <= m_blendStates.size() && (mask & 1U) &&
					CountActiveFixedFunctionStages(state.pipeline) == 1 &&
					pack.MatchControls(m_blendPublicationControls, detail::ReadNormalMatrixCacheControls()))))
			{
				// Touch the same two LRU entries in the ordinary lookup order.
				layout.lastUsedSerial = nextStateUseSerial();
				m_instancedReuseLayoutValid = false;
				if (change == Relations::Blend)
				{
					auto &entry = m_blendStates[blend - 1];
					entry.lastUsedSerial = nextStateUseSerial();
					publishLegacyBlend(state, entry.state, entry.descriptor);
					if (pack.counters) ++pack.counters->blend;
				}
				else if (pack.counters) ++pack.counters->identical;
				pack.previous = slot;
				return RENDER_RESULT_OK;
			}
		}

		// Only a full state call can insert a blend in this scope. Below
		// capacity an insertion appends; at capacity eviction can shift
		// every index. Drop all hints before any such call, even on failure.
		pack.BeginOrdinary(m_blendStates.size() >= STATE_CACHE_CAPACITY);
		if (pack.counters) ++pack.counters->ordinary;
		const RenderResult result = setLegacyStateForLayout(state, draw.layout, mask);
		if (result != RENDER_RESULT_OK || !m_cachedLegacyStateValid ||
			state.pipeline.vertexProgram != RENDER_LEGACY_VERTEX_FIXED_FUNCTION ||
			state.pipeline.pixelProgram != RENDER_LEGACY_PIXEL_FIXED_FUNCTION ||
			memcmp(&m_cachedLegacyState, &state, sizeof(state)) != 0)
			return result;
		pack.previous = slot;
		if (!pack.blendSlots[slot] && state.pipeline.blend.blendEnable)
			for (unsigned i = 0; i < m_blendStates.size(); ++i)
			{
				const auto &entry = m_blendStates[i];
				if (entry.state == m_boundBlendState &&
					!memcmp(&entry.descriptor, &m_boundBlendDescriptor, sizeof(entry.descriptor)))
				{
					pack.blendSlots[slot] = i + 1;
					break;
				}
			}
		return result;
	}
#endif

	virtual RenderResult setLegacyStateForLayout(const LegacyLogicalState &state,
		const LegacyVertexLayout &vertexLayout, unsigned int texturePresenceMask)
	{
		return setLegacyStateForLayoutInternal(state, vertexLayout, texturePresenceMask, false);
	}

	virtual RenderResult setLegacyStateForInstancedDraw(const LegacyLogicalState &state,
		const LegacyVertexLayout &vertexLayout, unsigned int texturePresenceMask)
	{
		if (!isOwner() || !m_frameOpen) return RENDER_RESULT_INVALID_ARGUMENT;
		bool originalWorldAdmitted = false;
		if (tryReuseInstancedConstants(state, vertexLayout, texturePresenceMask, &originalWorldAdmitted))
			return RENDER_RESULT_OK;
		if (!originalWorldAdmitted)
		{
		if (!useInstancedConstantDomain())
		{
			m_originalWorldAdmissionValid = false;
			return setLegacyStateForLayout(state, vertexLayout, texturePresenceMask);
		}
		if (!supportsRigidInstancing() ||
			(!EqualVertexLayouts(vertexLayout, rigidVertexLayout(true)) &&
			 !EqualVertexLayouts(vertexLayout, rigidVertexLayout(false))) ||
			state.pipeline.vertexProgram != RENDER_LEGACY_VERTEX_FIXED_FUNCTION ||
			state.pipeline.pixelProgram != RENDER_LEGACY_PIXEL_FIXED_FUNCTION ||
			state.pipeline.alphaTestEnable || state.pipeline.blend.blendEnable ||
			state.pipeline.nPatchEnable) return RENDER_RESULT_UNSUPPORTED;
		// Validate the original owner world before the pack-local normalization.
		if (!validateOriginalInstancedWorld(state.constants.world)) return RENDER_RESULT_INVALID_ARGUMENT;
		}
		const size_t worldOffset = offsetof(LegacyLogicalState, constants) +
			offsetof(LegacyFixedFunctionConstants, world);
		const size_t worldEnd = worldOffset + sizeof(state.constants.world);
		const size_t viewOffset = offsetof(LegacyLogicalState, constants) +
			offsetof(LegacyFixedFunctionConstants, view);
		const size_t viewEnd = viewOffset + sizeof(state.constants.view);
		const unsigned char *stateBytes = reinterpret_cast<const unsigned char *>(&state);
		const unsigned char *cached = reinterpret_cast<const unsigned char *>(&m_cachedLegacyState);
		const bool ordinaryViewChange = m_cachedLegacyStateValid &&
			m_cachedLegacyTexturePresenceMask == texturePresenceMask &&
			m_cachedLegacyCubeTextureMask == m_boundCubeTextureMask &&
			m_cachedLegacySignedTextureMask == m_boundSignedTextureMask &&
			memcmp(cached + viewOffset, &state.constants.view, sizeof(state.constants.view)) != 0 &&
			(originalWorldAdmitted ||
			 (m_cachedLegacyVertexFormat == RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1 &&
			  m_cachedLegacyInputLayout == m_instancedReuseInputLayout &&
			  EqualVertexLayouts(m_instancedReuseLayout, vertexLayout) &&
			  memcmp(cached, stateBytes, worldOffset) == 0)) &&
			memcmp(cached + worldEnd, stateBytes + worldEnd, viewOffset - worldEnd) == 0 &&
			memcmp(cached + viewEnd, stateBytes + viewEnd, sizeof(state) - viewEnd) == 0;
		// Both sources name the CURRENT validated controls; neither publishes a proof before success.
		const unsigned int admittedControls = originalWorldAdmitted ?
			m_instancedPublicationControls : m_originalWorldAdmissionControls;
		const InstancedWorldAdmission admission(state.constants.world, admittedControls);
		m_instancedReuseLayoutValid = false;
		RenderResult result;
		if (ordinaryViewChange && originalWorldAdmitted)
		{
			const HRESULT transformResult = updateTransformConstants(state,
				m_cachedLegacyVertexLayoutFlags, texturePresenceMask, m_boundCubeTextureMask, false);
			if (FAILED(transformResult)) return TranslateResult(transformResult);
			m_transformConstantsChanged = false;
			// Strict selection proved every other logical byte and all metadata unchanged.
			memcpy(&m_cachedLegacyState.constants.world, &state.constants.world, sizeof(state.constants.world));
			memcpy(&m_cachedLegacyState.constants.view, &state.constants.view, sizeof(state.constants.view));
			result = RENDER_RESULT_OK;
		}
		else
		{
			result = ordinaryViewChange ?
				setLegacyStateForLayout(state, vertexLayout, texturePresenceMask) :
				setLegacyStateForLayoutInternal(state, vertexLayout, texturePresenceMask, true, &admission);
		}
		if (result == RENDER_RESULT_OK && m_transformConstantsValid &&
			(ordinaryViewChange || m_transformConstantsForInstancing) && !m_transformConstantsChanged)
		{
			if (ordinaryViewChange) m_instancedPublicationControls = admittedControls;
			if (!ordinaryViewChange && !originalWorldAdmitted)
				memcpy(&m_instancedReuseLayout, &vertexLayout, sizeof(vertexLayout));
			m_instancedReuseInputLayout = m_cachedLegacyInputLayout;
			m_instancedReuseLayoutValid = true;
		}
		return result;
	}

	RenderResult setLegacyStateForLayoutInternal(const LegacyLogicalState &state,
		const LegacyVertexLayout &vertexLayout, unsigned int texturePresenceMask,
		bool instancedConstants, const InstancedWorldAdmission *admission = 0)
	{
		if (!isOwner() || !m_frameOpen)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		ID3D11InputLayout *inputLayout = 0;
		unsigned int layoutFlags = 0;
		HRESULT layoutResult = S_OK;
		if (state.pipeline.vertexProgram == RENDER_LEGACY_VERTEX_WATER_SEA)
		{
			if (state.pipeline.pixelProgram != RENDER_LEGACY_PIXEL_WATER_SEA ||
			!IsSeaWaveVertexLayout(vertexLayout) || m_seaWaveLayout == 0)
			{
				return RENDER_RESULT_INVALID_ARGUMENT;
			}
			inputLayout = m_seaWaveLayout;
			layoutFlags = LegacyVertexLayoutFlags(vertexLayout);
		}
		else
		{
			layoutResult = findOrCreateInputLayout(vertexLayout,
				&inputLayout, &layoutFlags);
		}
		if (FAILED(layoutResult))
		{
			return TranslateResult(layoutResult);
		}
		m_hasVertexLayoutFlagsOverride = true;
		m_vertexLayoutFlagsOverride = layoutFlags;
		m_hasInputLayoutOverride = true;
		m_inputLayoutOverride = inputLayout;
		const RenderResult stateResult = setLegacyStateInternal(state,
			RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1, texturePresenceMask, instancedConstants, admission);
		m_hasVertexLayoutFlagsOverride = false;
		m_vertexLayoutFlagsOverride = 0;
		m_hasInputLayoutOverride = false;
		m_inputLayoutOverride = 0;
		return stateResult;
	}

	virtual RenderResult setVertexBuffer(GpuHandle buffer, unsigned int stride,
		unsigned int offset)
	{
		if (!isOwner() || !m_frameOpen || stride == 0 ||
			!m_handles->isLive(buffer))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		ResourceSlot &slot = m_resources[buffer.index()];
		if (slot.kind != RESOURCE_BUFFER || !slot.bufferContentValid ||
			(slot.binding & RENDER_BUFFER_VERTEX) == 0 || offset >= slot.byteCount)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (m_vertexBufferBound && m_boundVertexBuffer == buffer &&
			m_boundVertexStride == stride && m_boundVertexOffset == offset)
		{
			return RENDER_RESULT_OK;
		}
		ID3D11Buffer *nativeBuffer = static_cast<ID3D11Buffer *>(slot.resource);
		const UINT nativeStride = stride;
		const UINT nativeOffset = offset;
		m_context->IASetVertexBuffers(0, 1, &nativeBuffer, &nativeStride,
			&nativeOffset);
		m_vertexBufferBound = true;
		m_boundVertexBuffer = buffer;
		m_boundVertexStride = stride;
		m_boundVertexOffset = offset;
		return RENDER_RESULT_OK;
	}

	virtual RenderResult setIndexBuffer(GpuHandle buffer, RenderFormat format,
		unsigned int offset)
	{
		const DXGI_FORMAT nativeFormat = TranslateFormat(format);
		const unsigned int indexSize = format == RENDER_FORMAT_R16_UINT ? 2U :
			(format == RENDER_FORMAT_R32_UINT ? 4U : 0U);
		if (!isOwner() || !m_frameOpen || indexSize == 0 ||
			nativeFormat == DXGI_FORMAT_UNKNOWN || !m_handles->isLive(buffer))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		ResourceSlot &slot = m_resources[buffer.index()];
		if (slot.kind != RESOURCE_BUFFER || !slot.bufferContentValid ||
			(slot.binding & RENDER_BUFFER_INDEX) == 0 || offset >= slot.byteCount ||
			(offset % indexSize) != 0)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (m_indexBufferBound && m_boundIndexBuffer == buffer &&
			m_boundIndexFormat == format && m_boundIndexOffset == offset)
		{
			return RENDER_RESULT_OK;
		}
		ID3D11Buffer *nativeBuffer = static_cast<ID3D11Buffer *>(slot.resource);
		m_context->IASetIndexBuffer(nativeBuffer, nativeFormat, offset);
		m_indexBufferBound = true;
		m_boundIndexBuffer = buffer;
		m_boundIndexFormat = format;
		m_boundIndexOffset = offset;
		return RENDER_RESULT_OK;
	}

	virtual RenderResult setTexture(unsigned int stage, GpuHandle texture)
	{
		if (!isOwner() || !m_frameOpen || stage >= LEGACY_TEXTURE_STAGE_COUNT)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (!texture.isValid())
		{
			if (m_textureBindingsValid && !m_boundTextures[stage].isValid() &&
				(m_boundCubeTextureMask & (1U << stage)) == 0U &&
				(m_boundSignedTextureMask & (1U << stage)) == 0U)
			{
				return RENDER_RESULT_OK;
			}
			ID3D11ShaderResourceView *emptyView = 0;
			m_context->PSSetShaderResources(stage, 1, &emptyView);
			m_context->PSSetShaderResources(8 + stage, 1, &emptyView);
			m_boundTextures[stage] = GpuHandle();
			const bool typeChanged = ((m_boundCubeTextureMask |
				m_boundSignedTextureMask) & (1U << stage)) != 0U;
			m_boundCubeTextureMask &= ~(1U << stage);
			m_boundSignedTextureMask &= ~(1U << stage);
			if (typeChanged) m_transformConstantsChanged = true;
			m_textureBindingsValid = true;
			return RENDER_RESULT_OK;
		}
		if (!m_handles->isLive(texture))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		ResourceSlot &slot = m_resources[texture.index()];
		if (slot.kind != RESOURCE_TEXTURE || slot.view == 0)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		// D3D11 forbids binding a resource as an SRV while any subresource of
		// the same resource is still bound as an output.  Compare resources,
		// rather than view pointers, so future mip/array views remain safe too.
		if (slot.resource == m_activeColorResource ||
			slot.resource == m_activeDepthResource)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		const bool isCube = slot.textureDescriptor.dimension ==
			RENDER_TEXTURE_CUBE;
		const bool isSigned = slot.textureDescriptor.format ==
			RENDER_FORMAT_R8G8_SNORM;
		const bool wasCube = (m_boundCubeTextureMask & (1U << stage)) != 0U;
		const bool wasSigned = (m_boundSignedTextureMask & (1U << stage)) != 0U;
		if (m_textureBindingsValid && m_boundTextures[stage] == texture &&
			wasCube == isCube && wasSigned == isSigned)
		{
			return RENDER_RESULT_OK;
		}
		// Each known stage occupies at most one of the disjoint 2D/cube
		// slots. A replacement of the same dimension cannot leave an SRV
		// in the opposite slot. Unknown bindings still require both writes.
		ID3D11ShaderResourceView *emptyView = 0;
		if (isCube)
		{
			if (!m_textureBindingsValid || !wasCube)
				m_context->PSSetShaderResources(stage, 1, &emptyView);
			m_context->PSSetShaderResources(8 + stage, 1, &slot.view);
			m_boundCubeTextureMask |= 1U << stage;
		}
		else
		{
			m_context->PSSetShaderResources(stage, 1, &slot.view);
			if (!m_textureBindingsValid || wasCube)
				m_context->PSSetShaderResources(8 + stage, 1, &emptyView);
			m_boundCubeTextureMask &= ~(1U << stage);
		}
		if (isSigned)
		{
			m_boundSignedTextureMask |= 1U << stage;
		}
		else
		{
			m_boundSignedTextureMask &= ~(1U << stage);
		}
		m_boundTextures[stage] = texture;
		m_textureBindingsValid = true;
		// The SRV was rebound above. Only its cube/signed type bits enter the
		// transform payload; a same-type replacement leaves those bytes intact.
		if (wasCube != isCube || wasSigned != isSigned)
		{
			m_transformConstantsChanged = true;
		}
		return RENDER_RESULT_OK;
	}

	virtual RenderResult setPrimitiveTopology(RenderPrimitiveTopology topology)
	{
		if (!isOwner() || !m_frameOpen)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		D3D11_PRIMITIVE_TOPOLOGY nativeTopology;
		switch (topology)
		{
		case RENDER_PRIMITIVE_TRIANGLE_LIST:
			nativeTopology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
			break;
		case RENDER_PRIMITIVE_TRIANGLE_STRIP:
			nativeTopology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
			break;
		case RENDER_PRIMITIVE_LINE_LIST:
			nativeTopology = D3D11_PRIMITIVE_TOPOLOGY_LINELIST;
			break;
		case RENDER_PRIMITIVE_LINE_STRIP:
			nativeTopology = D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP;
			break;
		default:
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (m_topologyBound && m_boundTopology == topology)
		{
			return RENDER_RESULT_OK;
		}
		m_context->IASetPrimitiveTopology(nativeTopology);
		m_topologyBound = true;
		m_boundTopology = topology;
		return RENDER_RESULT_OK;
	}

	virtual RenderResult draw(unsigned int vertexCount, unsigned int startVertex)
	{
		rts::frame_timing::Scope validationTiming(rts::frame_timing::RendererDrawValidation);
		if (!isOwner() || !m_frameOpen || !m_pipelineBound || !m_topologyBound ||
			!m_vertexBufferBound || !m_handles->isLive(m_boundVertexBuffer))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		const ResourceSlot &vertexSlot =
			m_resources[m_boundVertexBuffer.index()];
		if (!isElementRangeWithinBuffer(vertexSlot.byteCount,
			m_boundVertexOffset, m_boundVertexStride, startVertex, vertexCount))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		const size_t firstVertexByte = m_boundVertexOffset +
			static_cast<size_t>(startVertex) * m_boundVertexStride;
		const size_t vertexByteEnd = firstVertexByte +
			static_cast<size_t>(vertexCount) * m_boundVertexStride;
		if (!IsBufferRangeInitialized(vertexSlot.initializedBufferRanges,
			firstVertexByte, vertexByteEnd))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		const RenderResult transformResult = refreshTransformConstantsForDraw();
		if (transformResult != RENDER_RESULT_OK)
		{
			return transformResult;
		}
		validationTiming.finish();
		rts::frame_timing::Scope submissionTiming(rts::frame_timing::RendererDrawSubmit);
		m_context->Draw(vertexCount, startVertex);
		return RENDER_RESULT_OK;
	}

	RenderResult validateIndexedDraw(unsigned int indexCount, unsigned int startIndex, int baseVertex)
	{
		rts::frame_timing::Scope validationTiming(rts::frame_timing::RendererDrawValidation);
		if (!isOwner() || !m_frameOpen || !m_pipelineBound || !m_topologyBound ||
			!m_vertexBufferBound || !m_indexBufferBound ||
			!m_handles->isLive(m_boundVertexBuffer) ||
			!m_handles->isLive(m_boundIndexBuffer))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		const ResourceSlot &indexSlot = m_resources[m_boundIndexBuffer.index()];
		const ResourceSlot &vertexSlot = m_resources[m_boundVertexBuffer.index()];
		if (!indexSlot.bufferContentValid || !vertexSlot.bufferContentValid)
			return RENDER_RESULT_INVALID_ARGUMENT;
		const unsigned int indexSize = m_boundIndexFormat ==
			RENDER_FORMAT_R16_UINT ? 2U : (m_boundIndexFormat ==
			RENDER_FORMAT_R32_UINT ? 4U : 0U);
		// UINT offset, start and count with at most four bytes per index.
		// Check the exclusive end in 64 bits before narrowing either address.
		const uint64_t firstByte = m_boundIndexOffset + static_cast<uint64_t>(startIndex) * indexSize;
		const uint64_t endByte = firstByte + static_cast<uint64_t>(indexCount) * indexSize;
		if (!indexSize || !indexCount || endByte > indexSlot.byteCount)
			return RENDER_RESULT_INVALID_ARGUMENT;
		const size_t firstIndexByte = static_cast<size_t>(firstByte);
		const size_t indexByteEnd = static_cast<size_t>(endByte);
		if (!IsBufferRangeInitialized(indexSlot.initializedBufferRanges,
			firstIndexByte, indexByteEnd))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		// Sorted sprites walk short, usually unique ranges in a dynamic IB.
		// With one initialized vertex interval its extrema are an exact proof.
		// Read the current bytes directly rather than looking up and replacing
		// two cache entries per sprite. Fragmented ranges retain the hole-aware
		// validation below. All byte arithmetic here is explicitly 64-bit.
		if (indexSize == 2 && indexCount <= 24 && indexSlot.usage == RENDER_USAGE_DYNAMIC &&
			vertexSlot.initializedBufferRanges.size() == 1)
		{
			if (indexSlot.bufferImage.size() != indexSlot.byteCount || !m_boundVertexStride)
				return RENDER_RESULT_INVALID_ARGUMENT;
			const unsigned char *source = indexSlot.bufferImage.data() + firstIndexByte;
			unsigned int minimum, maximum;
			detail::ReadR16Extrema(source, indexCount, minimum, maximum);
			const long long first = static_cast<long long>(baseVertex) + minimum;
			if (first < 0) return RENDER_RESULT_INVALID_ARGUMENT;
			// INT_MAX + UINT16_MAX + 1 fits in 32 unsigned bits. Multiplication
			// by a UINT stride and addition of a UINT offset cannot wrap uint64_t.
			const uint64_t last = static_cast<long long>(baseVertex) + maximum + 1;
			const uint64_t begin = m_boundVertexOffset + static_cast<uint64_t>(first) * m_boundVertexStride;
			const uint64_t end = m_boundVertexOffset + last * m_boundVertexStride;
			const BufferByteRange &initialized = vertexSlot.initializedBufferRanges.front();
			return begin >= initialized.begin && end <= initialized.end && end <= vertexSlot.byteCount ?
				RENDER_RESULT_OK : RENDER_RESULT_INVALID_ARGUMENT;
		}
		detail::IndexedDrawValidationKey validationKey;
		validationKey.vertexBuffer = m_boundVertexBuffer;
		validationKey.indexBuffer = m_boundIndexBuffer;
		validationKey.vertexVersion = vertexSlot.bufferContentVersion;
		validationKey.indexVersion = indexSlot.bufferContentVersion;
		validationKey.vertexOffset = m_boundVertexOffset;
		validationKey.vertexStride = m_boundVertexStride;
		validationKey.firstIndexByte = firstIndexByte;
		validationKey.indexSize = indexSize;
		validationKey.indexCount = indexCount;
		validationKey.baseVertex = baseVertex;
		if (!m_indexedDrawValidation.contains(validationKey))
		{
			const std::vector<unsigned char> *indexBytes =
				indexSlot.usage == RENDER_USAGE_IMMUTABLE ?
				&indexSlot.immutableBufferRecoverySource : &indexSlot.bufferImage;
			if (indexBytes->size() != indexSlot.byteCount)
			{
				return RENDER_RESULT_INVALID_ARGUMENT;
			}
			// A contiguous initialized interval covering the actual min/max
			// referenced vertices proves every indexed address is initialized.
			// If that interval contains holes, retain the original per-index
			// validation so unused holes never reject an otherwise valid draw.
			bool intervalValidated = false;
			if (indexCount != 0)
			{
				unsigned int minIndex = UINT_MAX;
				unsigned int maxIndex = 0;
				detail::IndexRangeSummaryKey summaryKey;
				summaryKey.indexBuffer = m_boundIndexBuffer;
				summaryKey.indexVersion = indexSlot.bufferContentVersion;
				summaryKey.firstIndexByte = firstIndexByte;
				summaryKey.indexSize = indexSize;
				summaryKey.indexCount = indexCount;
				if (!m_indexRangeSummaries.find(summaryKey, &minIndex, &maxIndex))
				{
					const unsigned char *source = indexBytes->data() + firstIndexByte;
					if (indexSize == 2)
						detail::ReadR16Extrema(source, indexCount, minIndex, maxIndex);
					else
					{
						for (unsigned int index = 0; index < indexCount; ++index)
						{
							unsigned int value;
							memcpy(&value, source, sizeof(value));
							source += sizeof(value);
							minIndex = (std::min)(minIndex, value);
							maxIndex = (std::max)(maxIndex, value);
						}
					}
					m_indexRangeSummaries.store(summaryKey, minIndex, maxIndex);
				}
				const long long minVertex =
					static_cast<long long>(minIndex) + baseVertex;
				const long long maxVertex =
					static_cast<long long>(maxIndex) + baseVertex;
				if (minVertex < 0 || maxVertex > UINT_MAX || !m_boundVertexStride)
					return RENDER_RESULT_INVALID_ARGUMENT;
				// The extrema are ordered and the stride is positive. Even
				// (UINT_MAX + 1) * UINT_MAX + UINT_MAX fits uint64_t.
				const uint64_t vertexEnd = m_boundVertexOffset +
					static_cast<uint64_t>(maxVertex + 1) * m_boundVertexStride;
				if (vertexEnd > vertexSlot.byteCount) return RENDER_RESULT_INVALID_ARGUMENT;
				const size_t vertexByteBegin = m_boundVertexOffset +
					static_cast<size_t>(minVertex) * m_boundVertexStride;
				intervalValidated = IsBufferRangeInitialized(
					vertexSlot.initializedBufferRanges,
					vertexByteBegin, static_cast<size_t>(vertexEnd));
			}
			for (unsigned int index = 0;
				!intervalValidated && index < indexCount; ++index)
			{
				const size_t sourceOffset = firstIndexByte +
					static_cast<size_t>(index) * indexSize;
				unsigned int vertexIndex = 0;
				if (indexSize == 2)
				{
					unsigned short value = 0;
					memcpy(&value, &(*indexBytes)[sourceOffset], sizeof(value));
					vertexIndex = value;
				}
				else
				{
					memcpy(&vertexIndex, &(*indexBytes)[sourceOffset],
						sizeof(vertexIndex));
				}
				const long long addressedVertex =
					static_cast<long long>(vertexIndex) + baseVertex;
				if (addressedVertex < 0 || addressedVertex > UINT_MAX ||
					!isElementRangeWithinBuffer(vertexSlot.byteCount,
						m_boundVertexOffset, m_boundVertexStride,
						static_cast<unsigned int>(addressedVertex), 1))
				{
					return RENDER_RESULT_INVALID_ARGUMENT;
				}
				const size_t vertexByteBegin = m_boundVertexOffset +
					static_cast<size_t>(addressedVertex) * m_boundVertexStride;
				if (!IsBufferRangeInitialized(vertexSlot.initializedBufferRanges,
					vertexByteBegin, vertexByteBegin + m_boundVertexStride))
				{
					return RENDER_RESULT_INVALID_ARGUMENT;
				}
			}
			m_indexedDrawValidation.store(validationKey);
		}
		return RENDER_RESULT_OK;
	}

	virtual RenderResult drawIndexed(unsigned int indexCount, unsigned int startIndex, int baseVertex)
	{
		RenderResult result = validateIndexedDraw(indexCount, startIndex, baseVertex);
		if (result != RENDER_RESULT_OK) return result;
		result = refreshTransformConstantsForDraw();
		if (result != RENDER_RESULT_OK) return result;
		rts::frame_timing::Scope submissionTiming(rts::frame_timing::RendererDrawSubmit);
		m_context->DrawIndexed(indexCount, startIndex, baseVertex);
		return RENDER_RESULT_OK;
	}

	virtual bool supportsShadowBatch() const
	{
		return m_initialized && m_shadowVertexShader && m_shadowLayout &&
			m_shadowPalette && m_shadowStream;
	}

	virtual bool supportsImmutableShadowBatch() const
	{
		return supportsShadowBatch() && m_shadowStreamBytes >= SHADOW_IMMUTABLE_STREAM_BYTES;
	}

	bool hasShadowPipeline() const
	{
		if (!m_pipelineBound || !m_pipelineStateValid || !m_cachedLegacyStateValid ||
			!ShadowBatchEligible(m_cachedLegacyState) || m_boundPixelShader ||
			!m_topologyBound || m_boundTopology != RENDER_PRIMITIVE_TRIANGLE_LIST)
			return false;
		for (const InputLayoutEntry &entry : m_inputLayouts)
		{
			if (entry.layout != m_boundInputLayout) continue;
			const LegacyVertexLayout &layout = entry.descriptor;
			const LegacyVertexElement &position = layout.elements[0];
			if (!layout.preTransformed && layout.stride == 12 && layout.elementCount == 1 &&
				position.semantic == RENDER_VERTEX_SEMANTIC_POSITION && position.semanticIndex == 0 &&
				position.format == RENDER_VERTEX_DATA_FLOAT3 && position.byteOffset == 0)
				return true;
		}
		return false;
	}

	virtual RenderResult drawShadowBatch(const RenderShadowVolume *draws, unsigned int count)
	{
		if (!isOwner() || !m_frameOpen || !draws || count < 2 ||
			count > RENDER_SHADOW_VOLUME_MAX)
			return RENDER_RESULT_INVALID_ARGUMENT;
		if (!supportsShadowBatch()) return RENDER_RESULT_UNSUPPORTED;
		if (!m_vertexBufferBound || !m_indexBufferBound ||
			m_boundVertexStride != 12 || m_boundVertexOffset || m_boundIndexOffset ||
			m_boundIndexFormat != RENDER_FORMAT_R16_UINT ||
			!m_handles->isLive(m_boundVertexBuffer) || !m_handles->isLive(m_boundIndexBuffer) ||
			!hasShadowPipeline() ||
			memcmp(draws[count - 1].world.values, m_cachedLegacyState.constants.world.values,
				sizeof(draws[0].world.values)) != 0)
			return RENDER_RESULT_INVALID_ARGUMENT;

		const ResourceSlot &vertices = m_resources[m_boundVertexBuffer.index()];
		const ResourceSlot &indices = m_resources[m_boundIndexBuffer.index()];
		const std::vector<unsigned char> &source = indices.usage == RENDER_USAGE_IMMUTABLE ?
			indices.immutableBufferRecoverySource : indices.bufferImage;
		if (!vertices.bufferContentValid || !indices.bufferContentValid ||
			source.size() != indices.byteCount)
			return RENDER_RESULT_INVALID_ARGUMENT;
		unsigned int indexCount = 0, vertexEnd = 0;
		float transforms[RENDER_SHADOW_VOLUME_MAX][16];
		{
			rts::frame_timing::Scope validationTiming(rts::frame_timing::RendererDrawValidation);
			for (unsigned int i = 0; i < count; ++i)
			{
				const RenderShadowVolume &v = draws[i];
				if (!v.vertexCount || v.vertexStart >= SHADOW_VERTEX_LIMIT ||
					v.vertexCount > SHADOW_VERTEX_LIMIT - v.vertexStart ||
					!v.indexCount || v.indexCount % 3 || v.indexStart >= SHADOW_INDEX_LIMIT ||
					v.indexCount > SHADOW_INDEX_LIMIT - v.indexStart ||
					v.indexCount > SHADOW_INDEX_LIMIT - indexCount)
					return RENDER_RESULT_INVALID_ARGUMENT;
				const unsigned int end = v.vertexStart + v.vertexCount;
				const unsigned int indexEnd = v.indexStart + v.indexCount;
				if (end * 12 > vertices.byteCount || indexEnd * 2 > indices.byteCount ||
					!IsBufferRangeInitialized(vertices.initializedBufferRanges,
						v.vertexStart * 12, end * 12) ||
					!IsBufferRangeInitialized(indices.initializedBufferRanges,
						v.indexStart * 2, indexEnd * 2))
					return RENDER_RESULT_INVALID_ARGUMENT;
				// The second pass walks caster groups in a different order. Each
				// vertex still needs exactly one palette index, even across gaps.
				for (unsigned int j = 0; j < i; ++j)
					if (draws[j].vertexStart < end &&
						v.vertexStart < draws[j].vertexStart + draws[j].vertexCount)
						return RENDER_RESULT_INVALID_ARGUMENT;
				for (float value : v.world.values)
					if (!_finite(value)) return RENDER_RESULT_INVALID_ARGUMENT;
				float worldView[16];
				MultiplyMatrices(v.world.values, m_cachedLegacyState.constants.view.values, worldView);
				MultiplyMatrices(worldView, m_cachedLegacyState.constants.projection.values, transforms[i]);
				indexCount += v.indexCount;
				vertexEnd = (std::max)(vertexEnd, end);
			}
		}
		RenderResult result = refreshTransformConstantsForDraw();
		if (result != RENDER_RESULT_OK) return result;

		// Each append holds a compact R16 index list followed by absolute vertex
		// IDs. The original XYZ page and its local-index page never change.
		const unsigned int bytes = (indexCount * 2 + vertexEnd + 3U) & ~3U;
		UINT start, idOffset;
		{
			rts::frame_timing::Scope uploadTiming(rts::frame_timing::RendererBufferUpload);
			unsigned char *base;
			result = mapShadowStream(bytes, start, base);
			if (result != RENDER_RESULT_OK) return result;
			idOffset = start + indexCount * 2;
			unsigned short *output = reinterpret_cast<unsigned short *>(base + start);
			for (unsigned int i = 0; i < count; ++i)
			{
				const RenderShadowVolume &v = draws[i];
				memset(base + idOffset + v.vertexStart, i, v.vertexCount);
				const unsigned char *local = source.data() + v.indexStart * 2;
				for (unsigned int n = 0; n < v.indexCount; ++n)
				{
					unsigned short index;
					memcpy(&index, local + n * 2, sizeof(index));
					if (index >= v.vertexCount)
					{
						m_context->Unmap(m_shadowStream, 0);
						return RENDER_RESULT_INVALID_ARGUMENT;
					}
					*output++ = static_cast<unsigned short>(index + v.vertexStart);
				}
			}
			result = finishShadowUpload(start + bytes, transforms, count);
			if (result != RENDER_RESULT_OK) return result;
		}
		return submitShadowBatch(indexCount, start, idOffset, nullptr);
	}

	virtual RenderResult drawImmutableShadowBatch(const ImmutableShadowDraw *draws, unsigned int count)
	{
		static_assert(static_cast<UINT>(ImmutableShadowGeometry::MaxDraws) == RENDER_SHADOW_VOLUME_MAX &&
			static_cast<UINT>(ImmutableShadowGeometry::MaxVertices) == SHADOW_VERTEX_LIMIT &&
			static_cast<UINT>(ImmutableShadowGeometry::MaxIndices) == SHADOW_INDEX_LIMIT &&
			SHADOW_VERTEX_LIMIT <= 65536 &&
			SHADOW_VERTEX_LIMIT * 13 + SHADOW_INDEX_LIMIT * 2 <= SHADOW_IMMUTABLE_STREAM_BYTES,
			"one complete XYZ, R16 and palette-ID run must fit the shadow stream");
		if (!isOwner() || !m_frameOpen || !draws || !count || count > RENDER_SHADOW_VOLUME_MAX)
			return RENDER_RESULT_INVALID_ARGUMENT;
		if (!supportsImmutableShadowBatch()) return RENDER_RESULT_UNSUPPORTED;
		// Slot 0 and the index buffer are borrowed for this draw only. Neither
		// needs to be set, but any logical binding must be safe to restore.
		if (!hasShadowPipeline() ||
			(m_vertexBufferBound && !m_handles->isLive(m_boundVertexBuffer)) ||
			(m_indexBufferBound && !m_handles->isLive(m_boundIndexBuffer)))
			return RENDER_RESULT_INVALID_ARGUMENT;

		UINT vertexCount, indexCount;
		float transforms[RENDER_SHADOW_VOLUME_MAX][16];
		{
			rts::frame_timing::Scope validationTiming(rts::frame_timing::RendererDrawValidation);
			if (!ValidImmutableShadowBatch(draws, count, &vertexCount, &indexCount))
				return RENDER_RESULT_INVALID_ARGUMENT;
			const LegacyLogicalState &state = m_cachedLegacyState;
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
			if (m_drawColumns && shadow_lanes::Enabled() &&
				detail::ShadowPaletteProducts::Eligible(count, state.constants.view, state.constants.projection))
			{
				const detail::ShadowPaletteProducts products(state.constants.view, state.constants.projection);
				if (!products.writeBatch(draws, count, state.constants.world, transforms))
					return RENDER_RESULT_INVALID_ARGUMENT;
			}
			else
#endif
			for (UINT i = 0; i < count; ++i)
			{
				const RenderMatrix4 world = ImmutableShadowWorld(draws[i]);
				if (i + 1 == count && memcmp(world.values, state.constants.world.values, sizeof(world.values)))
					return RENDER_RESULT_INVALID_ARGUMENT;
				float worldView[16];
				MultiplyMatrices(world.values, state.constants.view.values, worldView);
				MultiplyMatrices(worldView, state.constants.projection.values, transforms[i]);
			}
		}
		RenderResult result = refreshTransformConstantsForDraw();
		if (result != RENDER_RESULT_OK) return result;

		if (m_shadowPlan)
			return drawPlannedShadowBatch(draws, count, vertexCount, indexCount, transforms);

		// Pack in primitive order, even for the reversed second pass. Each
		// range is written once, without reading write-combined mapped data.
		const UINT bytes = (vertexCount * 13 + indexCount * 2 + 3U) & ~3U;
		UINT start, indexOffset, idOffset;
		{
			rts::frame_timing::Scope uploadTiming(rts::frame_timing::RendererBufferUpload);
			unsigned char *base;
			result = mapShadowStream(bytes, start, base);
			if (result != RENDER_RESULT_OK) return result;
			indexOffset = start + vertexCount * 12;
			idOffset = indexOffset + indexCount * 2;
			unsigned char *xyz = base + start;
			for (UINT i = 0; i < count; ++i)
			{
				const auto &block = *draws[i].geometry;
				memcpy(xyz, block.VertexData(), block.VertexCount() * 12);
				xyz += block.VertexCount() * 12;
			}
			auto *output = reinterpret_cast<unsigned short *>(base + indexOffset);
			UINT vertexBase = 0;
			for (UINT i = 0; i < count; ++i)
			{
				// Creation validated each local R16 index before sealing the
				// block. The aggregate bound proves the rebase also fits R16.
				const auto &block = *draws[i].geometry;
				detail::WriteRebasedR16(output, block.IndexData(), block.IndexCount(), vertexBase);
				output += block.IndexCount();
				vertexBase += block.VertexCount();
			}
			unsigned char *ids = base + idOffset;
			for (UINT i = 0; i < count; ++i)
			{
				const UINT vertices = draws[i].geometry->VertexCount();
				memset(ids, i, vertices);
				ids += vertices;
			}
			result = finishShadowUpload(start + bytes, transforms, count);
			if (result != RENDER_RESULT_OK) return result;
		}
		return submitShadowBatch(indexCount, indexOffset, idOffset, &start);
	}

	RenderResult drawPlannedShadowBatch(const ImmutableShadowDraw *draws, UINT count,
		UINT vertices, UINT indices, const float transforms[][16])
	{
		ImmutableShadowPlan::Request request;
		const auto match = m_shadowPlan->Find(draws, count, vertices, m_shadowCursor, request);
		const UINT full = (vertices * 13 + indices * 2 + 3u) & ~3u;
		m_shadowPlan->requestedBytes += full;
		{
			rts::frame_timing::Scope uploadTiming(rts::frame_timing::RendererBufferUpload);
			if (match == ImmutableShadowPlan::Complete)
			{
				// No geometry map, but every draw still consumes its current
				// view, projection and ordered world transforms.
				const RenderResult result = uploadShadowPalette(transforms, count);
				if (result != RENDER_RESULT_OK) { m_shadowCursor = 0; return result; }
				++m_shadowPlan->complete;
			}
			else
			{
				// Never reference old XYZ through a DISCARD. Align new ranges
				// to 12 bytes so disjoint batches share the same vertex grid.
				const UINT partial = match == ImmutableShadowPlan::Positions ?
					(indices * 2 + request.span + 3u) & ~3u : 0;
				const bool reuse = partial && partial <= m_shadowStreamBytes - m_shadowCursor;
				UINT start;
				unsigned char *base;
				RenderResult result = mapShadowStream(reuse ? partial : full + 8, start, base);
				if (result != RENDER_RESULT_OK) return result;
				UINT end;
				if (reuse)
				{
					request.indices = start;
					end = start + partial;
					++m_shadowPlan->positions;
				}
				else
				{
					request.xyz = ((start + 11) / 12) * 12;
					request.indices = request.xyz + vertices * 12;
					end = request.xyz + full;
					UINT next = 0;
					for (UINT i = 0; i < count; ++i)
					{
						const auto &block = *draws[i].geometry;
						request.bases[i] = next;
						memcpy(base + request.xyz + next * 12, block.VertexData(), block.VertexCount() * 12);
						next += block.VertexCount();
					}
					++m_shadowPlan->uploads;
				}
				request.palette = request.indices + indices * 2;
				auto *output = reinterpret_cast<unsigned short *>(base + request.indices);
				for (UINT i = 0; i < count; ++i)
				{
					const auto &block = *draws[i].geometry;
					detail::WriteRebasedR16(output, block.IndexData(), block.IndexCount(), request.bases[i]);
					output += block.IndexCount();
				}
				// No rebased index can address holes between XYZ ranges.
				for (UINT i = 0; i < count; ++i)
					memset(base + request.palette + request.bases[i], i, draws[i].geometry->VertexCount());
				result = finishShadowUpload(end, transforms, count);
				if (result != RENDER_RESULT_OK) return result;
				m_shadowPlan->reservedBytes += end - start;
				m_shadowPlan->Remember(request, draws, request.xyz, request.indices, request.palette, !reuse);
			}
		}
		const RenderResult result = submitShadowBatch(indices, request.indices, request.palette, &request.xyz);
		if (result != RENDER_RESULT_OK) m_shadowCursor = 0;
		return result;
	}

	RenderResult mapShadowStream(UINT bytes, UINT &start, unsigned char *&base)
	{
		if (bytes > m_shadowStreamBytes) return RENDER_RESULT_INVALID_ARGUMENT;
		start = bytes > m_shadowStreamBytes - m_shadowCursor ? 0 : m_shadowCursor;
		if (!start && m_shadowPlan) m_shadowPlan->Discard();
		D3D11_MAPPED_SUBRESOURCE mapped = {};
		const HRESULT hr = m_context->Map(m_shadowStream, 0, start ?
			D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD, 0, &mapped);
		if (FAILED(hr))
		{
			if (m_shadowPlan) m_shadowCursor = 0;
			return TranslateResult(hr);
		}
		// A mid-upload rejection forces DISCARD on retry. Never expose a
		// partially written range or rely on it for a later NO_OVERWRITE.
		m_shadowCursor = 0;
		base = static_cast<unsigned char *>(mapped.pData);
		if (!base)
		{
			m_context->Unmap(m_shadowStream, 0);
			return RENDER_RESULT_FAILED;
		}
		return RENDER_RESULT_OK;
	}

	RenderResult finishShadowUpload(UINT end, const float transforms[][16], UINT count)
	{
		m_context->Unmap(m_shadowStream, 0);
		const RenderResult result = uploadShadowPalette(transforms, count);
		if (result == RENDER_RESULT_OK) m_shadowCursor = end;
		return result;
	}

	RenderResult uploadShadowPalette(const float transforms[][16], UINT count)
	{
		D3D11_MAPPED_SUBRESOURCE mapped = {};
		const HRESULT hr = m_context->Map(m_shadowPalette, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
		if (FAILED(hr)) return TranslateResult(hr);
		if (!mapped.pData)
		{
			m_context->Unmap(m_shadowPalette, 0);
			return RENDER_RESULT_FAILED;
		}
		memcpy(mapped.pData, transforms, count * sizeof(transforms[0]));
		m_context->Unmap(m_shadowPalette, 0);
		return RENDER_RESULT_OK;
	}

	RenderResult submitShadowBatch(UINT indexCount, UINT indexOffset, UINT idOffset, const UINT *xyzOffset)
	{
		rts::frame_timing::Scope submitTiming(rts::frame_timing::RendererDrawSubmit);
		ID3D11Buffer *streams[] = { m_shadowStream, m_shadowStream };
		UINT strides[] = { 12, 1 }, offsets[] = { xyzOffset ? *xyzOffset : 0, idOffset };
		const UINT first = xyzOffset ? 0 : 1;
		m_context->IASetVertexBuffers(first, 2 - first, streams + first, strides + first, offsets + first);
		m_context->IASetIndexBuffer(m_shadowStream, DXGI_FORMAT_R16_UINT, indexOffset);
		m_context->IASetInputLayout(m_shadowLayout);
		m_context->VSSetConstantBuffers(1, 1, &m_shadowPalette);
		m_context->VSSetShader(m_shadowVertexShader, 0, 0);
		m_context->DrawIndexed(indexCount, 0, 0);

		// Restore physical bindings before reporting device failure. Slot b0,
		// the ordinary VS constants, and the logical state remain untouched.
		ID3D11Buffer *empty = 0;
		m_context->VSSetShader(m_boundVertexShader, 0, 0);
		m_context->VSSetConstantBuffers(1, 1, &empty);
		m_context->IASetInputLayout(m_boundInputLayout);
		m_context->IASetIndexBuffer(m_indexBufferBound ?
			static_cast<ID3D11Buffer *>(m_resources[m_boundIndexBuffer.index()].resource) : nullptr,
			m_indexBufferBound ? TranslateFormat(m_boundIndexFormat) : DXGI_FORMAT_UNKNOWN,
			m_indexBufferBound ? m_boundIndexOffset : 0);
		streams[0] = xyzOffset && m_vertexBufferBound ?
			static_cast<ID3D11Buffer *>(m_resources[m_boundVertexBuffer.index()].resource) : nullptr;
		streams[1] = nullptr;
		strides[0] = streams[0] ? m_boundVertexStride : 0;
		offsets[0] = streams[0] ? m_boundVertexOffset : 0;
		strides[1] = offsets[1] = 0;
		m_context->IASetVertexBuffers(first, 2 - first, streams + first, strides + first, offsets + first);
		return TranslateResult(m_device->GetDeviceRemovedReason());
	}

	// Both rigid paths consume the same CPU-built rows. b1 in the palette
	// shader has exactly the same layout as the instance stream.
	struct InstanceRecord { float wvp[16], wv[16], world[16], normal[12], viewNormal[12]; };
	static_assert(sizeof(InstanceRecord) == 288 && RENDER_RIGID_INSTANCE_MAX == 32,
		"rigid shader palette ABI");

	struct RigidSlice
	{
		ID3D11Buffer *stream;
		UINT vertex, ids, index, indexCount;
	};

	struct RigidCacheEntry
	{
		detail::RigidRangeProof proof;
		RigidSlice slice;
	};

	enum RigidFallback { RigidPacked, RigidNoMirror, RigidBudget, RigidGaps };
	enum class RigidLayout { Instanced, Palette, LitPalette, LitOriginal };
	struct LitRigidResources
	{
		ID3D11VertexShader *shader = nullptr;
		ID3D11InputLayout *layout = nullptr, *layout32 = nullptr;
		ID3D11InputLayout *original = nullptr, *original32 = nullptr;
		ID3D11Buffer *lights = nullptr, *identities = nullptr;
		unsigned long long draws = 0, ranges = 0, hits = 0, lightChanges = 0;
		unsigned long long reusedRanges = 0;
		unsigned long long fallbacks[4] = {}, fallbackRanges = 0;
	};
	struct RigidRangeResources
	{
		enum { CacheSlots = 512, CacheBytes = 16 * 1024 * 1024, StreamBytes = 3 * 1024 * 1024,
			MaxVertices = 65536, MaxIndices = 196608 };
		static_assert(MaxVertices * 37 + MaxIndices * 2 + 8 <= StreamBytes && StreamBytes <= CacheBytes);
		ID3D11VertexShader *shader = nullptr;
		ID3D11InputLayout *layout = nullptr, *layout32 = nullptr;
		ID3D11Buffer *palette = nullptr, *cache = nullptr, *stream = nullptr;
		LitRigidResources lit;
		RigidCacheEntry entries[CacheSlots];
		UINT cacheCursor = 0, streamCursor = 0;
		size_t mirrorBytes = 0;
		char directory[MAX_PATH] = {};
		unsigned long long draws = 0, ranges = 0, hits = 0, transient = 0;
		unsigned long long reusedRanges = 0;
		unsigned long long fallbacks[4] = {}, fallbackRanges = 0;
	};

	void reserveRigidMirror(ResourceSlot &slot, const void *initialData)
	{
		// WW3D's non-dynamic vertex buffers use DEFAULT and are filled after
		// creation. Mirror only the two rigid strides; never recover from this
		// image. Budget exhaustion or allocation failure keeps ordinary draws.
		if (slot.usage != RENDER_USAGE_DEFAULT || slot.binding != RENDER_BUFFER_VERTEX ||
			(slot.bufferDescriptor.stride != 32 && slot.bufferDescriptor.stride != 36) ||
			slot.byteCount > 4U * 1024U * 1024U ||
			slot.byteCount > 64U * 1024U * 1024U - m_rigidRanges->mirrorBytes)
			return;
		try { slot.bufferImage.resize(slot.byteCount); }
		catch (...) { return; }
		if (initialData) memcpy(slot.bufferImage.data(), initialData, slot.byteCount);
		m_rigidRanges->mirrorBytes += slot.byteCount;
	}

	HRESULT createRigidRangeResources()
	{
		m_rigidRanges = new (std::nothrow) RigidRangeResources;
		if (!m_rigidRanges) return E_OUTOFMEMORY;
		RigidRangeResources &r = *m_rigidRanges;
		HRESULT hr = m_device->CreateVertexShader(g_LegacyRigidPalettedVS,
			sizeof(g_LegacyRigidPalettedVS), nullptr, &r.shader);
		if (SUCCEEDED(hr)) hr = createRigidInstancedInputLayout(true, &r.layout, RigidLayout::Palette);
		if (SUCCEEDED(hr)) hr = createRigidInstancedInputLayout(false, &r.layout32, RigidLayout::Palette);
		D3D11_BUFFER_DESC descriptor = {};
		descriptor.ByteWidth = sizeof(InstanceRecord) * RENDER_RIGID_INSTANCE_MAX;
		descriptor.Usage = D3D11_USAGE_DYNAMIC;
		descriptor.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		descriptor.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		if (SUCCEEDED(hr)) hr = m_device->CreateBuffer(&descriptor, nullptr, &r.palette);
		descriptor.BindFlags = D3D11_BIND_INDEX_BUFFER | D3D11_BIND_VERTEX_BUFFER;
		descriptor.ByteWidth = RigidRangeResources::CacheBytes;
		if (SUCCEEDED(hr)) hr = m_device->CreateBuffer(&descriptor, nullptr, &r.cache);
		descriptor.ByteWidth = RigidRangeResources::StreamBytes;
		if (SUCCEEDED(hr)) hr = m_device->CreateBuffer(&descriptor, nullptr, &r.stream);
		if (SUCCEEDED(hr))
		{
			const DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR",
				r.directory, sizeof(r.directory));
			if (!length || length >= sizeof(r.directory)) r.directory[0] = 0;
		}
		return hr;
	}

	HRESULT createLitRigidResources()
	{
		LitRigidResources &lit = m_rigidRanges->lit;
		HRESULT hr = m_device->CreateVertexShader(g_LegacyRigidLitPalettedVS,
			sizeof(g_LegacyRigidLitPalettedVS), nullptr, &lit.shader);
		if (SUCCEEDED(hr)) hr = createRigidInstancedInputLayout(true, &lit.layout, RigidLayout::LitPalette);
		if (SUCCEEDED(hr)) hr = createRigidInstancedInputLayout(false, &lit.layout32, RigidLayout::LitPalette);
		if (SUCCEEDED(hr)) hr = createRigidInstancedInputLayout(true, &lit.original, RigidLayout::LitOriginal);
		if (SUCCEEDED(hr)) hr = createRigidInstancedInputLayout(false, &lit.original32, RigidLayout::LitOriginal);
		if (FAILED(hr)) return hr;

		D3D11_BUFFER_DESC palette = {};
		static_assert(RENDER_RIGID_INSTANCE_MAX == 32, "Rigid light palette capacity");
		palette.ByteWidth = sizeof(LegacyTransformConstants::Lighting) * RENDER_RIGID_INSTANCE_MAX;
		palette.Usage = D3D11_USAGE_DYNAMIC;
		palette.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		palette.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		hr = m_device->CreateBuffer(&palette, nullptr, &lit.lights);
		if (FAILED(hr)) return hr;

		// Original geometry has no per-vertex palette ID. Supply one explicit
		// byte per instance instead, independent of SV_InstanceID semantics.
		unsigned char ids[RENDER_RIGID_INSTANCE_MAX];
		for (UINT i = 0; i < RENDER_RIGID_INSTANCE_MAX; ++i) ids[i] = static_cast<unsigned char>(i);
		D3D11_BUFFER_DESC identities = {};
		identities.ByteWidth = sizeof(ids);
		identities.Usage = D3D11_USAGE_IMMUTABLE;
		identities.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		D3D11_SUBRESOURCE_DATA initial = {};
		initial.pSysMem = ids;
		return m_device->CreateBuffer(&identities, &initial, &lit.identities);
	}

	void releaseLitRigidResources()
	{
		LitRigidResources &lit = m_rigidRanges->lit;
		if (lit.identities) lit.identities->Release();
		if (lit.lights) lit.lights->Release();
		if (lit.original32) lit.original32->Release();
		if (lit.original) lit.original->Release();
		if (lit.layout32) lit.layout32->Release();
		if (lit.layout) lit.layout->Release();
		if (lit.shader) lit.shader->Release();
		lit = {};
	}

	void releaseRigidRangeResources()
	{
		if (!m_rigidRanges) return;
		RigidRangeResources &r = *m_rigidRanges;
		if (r.directory[0])
		{
			char path[MAX_PATH];
			const int n = _snprintf(path, sizeof(path), "%s\\rigid-ranges-%lu-%llu.csv",
				r.directory, GetCurrentProcessId(), GetTickCount64());
			if (n > 0 && n < static_cast<int>(sizeof(path)))
				if (FILE *f = fopen(path, "wx"))
				{
					fprintf(f, "packed_draws,packed_ranges,cache_hits,transient_draws,"
						"fallback_no_mirror,fallback_budget,fallback_gaps,fallback_ranges,reused_validation_ranges\n"
						"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
						r.draws, r.ranges, r.hits, r.transient, r.fallbacks[RigidNoMirror],
						r.fallbacks[RigidBudget], r.fallbacks[RigidGaps], r.fallbackRanges, r.reusedRanges);
					fclose(f);
				}
			const LitRigidResources &lit = r.lit;
			if (lit.shader)
			{
				const int length = _snprintf(path, sizeof(path), "%s\\rigid-lights-%lu-%llu.csv",
					r.directory, GetCurrentProcessId(), GetTickCount64());
				if (length > 0 && length < static_cast<int>(sizeof(path)))
					if (FILE *f = fopen(path, "wx"))
					{
						fprintf(f, "packed_draws,packed_ranges,cache_hits,light_changes,"
							"fallback_no_mirror,fallback_budget,fallback_gaps,fallback_ranges,reused_validation_ranges\n"
							"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
							lit.draws, lit.ranges, lit.hits, lit.lightChanges, lit.fallbacks[RigidNoMirror],
							lit.fallbacks[RigidBudget], lit.fallbacks[RigidGaps], lit.fallbackRanges, lit.reusedRanges);
						fclose(f);
					}
			}
		}
		releaseLitRigidResources();
		if (r.stream) r.stream->Release();
		if (r.cache) r.cache->Release();
		if (r.palette) r.palette->Release();
		if (r.layout32) r.layout32->Release();
		if (r.layout) r.layout->Release();
		if (r.shader) r.shader->Release();
		delete m_rigidRanges;
		m_rigidRanges = nullptr;
	}

	detail::RigidRangeProof::Binding rigidBinding(const ResourceSlot &vb, const ResourceSlot &ib) const
	{
		return {m_boundVertexBuffer, m_boundIndexBuffer, vb.bufferContentVersion,
			ib.bufferContentVersion, m_boundVertexStride, m_boundVertexOffset, m_boundIndexOffset};
	}

	RigidCacheEntry &rigidCandidate(const detail::RigidRangeProof::Binding &binding,
		const RenderRigidRange *ranges, UINT count)
	{
		// A collision only selects a candidate. Compare both bindings and
		// the complete ordered range array before consuming its slice.
		UINT hash = binding.vb.generation() * 31U + binding.ib.generation();
		for (UINT i = 0; i < count; ++i)
			hash = (hash * 16777619U) ^ ranges[i].startIndex ^ (UINT(ranges[i].baseVertex) * 31U);
		return m_rigidRanges->entries[(hash ^ (hash >> 16)) % RigidRangeResources::CacheSlots];
	}

	RenderResult prepareRigidGeometry(const RenderRigidRange *ranges, UINT count,
		RigidSlice &slice, RigidFallback &fallback, bool &hit, bool certify)
	{
		using Resources = RigidRangeResources;
		Resources &r = *m_rigidRanges;
		const ResourceSlot &vb = m_resources[m_boundVertexBuffer.index()];
		const ResourceSlot &ib = m_resources[m_boundIndexBuffer.index()];
		const auto &vertices = vb.usage == RENDER_USAGE_IMMUTABLE ?
			vb.immutableBufferRecoverySource : vb.bufferImage;
		const auto &indices = ib.usage == RENDER_USAGE_IMMUTABLE ?
			ib.immutableBufferRecoverySource : ib.bufferImage;
		if (vertices.size() != vb.byteCount || indices.size() != ib.byteCount)
		{
			fallback = RigidNoMirror;
			return RENDER_RESULT_OK;
		}

		// DEFAULT updates advance the version before any mutation, including
		// an accepted upload that fails. A wrap permanently bypasses caching
		// for that allocation. Device recovery releases all entries.
		RigidCacheEntry *entry = nullptr;
		const auto binding = rigidBinding(vb, ib);
		if (vb.usage != RENDER_USAGE_DYNAMIC && ib.usage != RENDER_USAGE_DYNAMIC &&
			!vb.bufferVersionWrapped && !ib.bufferVersionWrapped)
		{
			entry = &rigidCandidate(binding, ranges, count);
			if (entry->proof.matches(binding, ranges, count))
			{
				slice = entry->slice;
				hit = true;
				return RENDER_RESULT_OK;
			}
		}

		RigidRangePackingPlan plan;
		const RenderResult planned = PlanRigidRangePacking(ranges, count, vertices.data(),
			vertices.size(), m_boundVertexStride, m_boundVertexOffset, indices.data(),
			indices.size(), m_boundIndexOffset, Resources::MaxVertices, Resources::MaxIndices, plan);
		if (planned == RENDER_RESULT_UNSUPPORTED)
		{
			fallback = RigidBudget;
			return RENDER_RESULT_OK;
		}
		if (planned != RENDER_RESULT_OK) return planned;
		for (UINT i = 0; i < count; ++i)
		{
			// The original draws can legally skip holes which a contiguous
			// copy would read. Keep the originals in that case.
			if (!IsBufferRangeInitialized(vb.initializedBufferRanges,
				plan.spans[i].vertexByteBegin, plan.spans[i].vertexByteEnd))
			{
				fallback = RigidGaps;
				return RENDER_RESULT_OK;
			}
		}

		// One append holds vertices, R8 per-vertex transform IDs, then R16
		// indices. Keep transient uploads separate from reusable geometry.
		const UINT vbBytes = plan.vertexCount * m_boundVertexStride;
		const UINT indexStart = (vbBytes + plan.vertexCount + 3U) & ~3U;
		const UINT bytes = (indexStart + plan.indexCount * 2U + 3U) & ~3U;
		UINT &cursor = entry ? r.cacheCursor : r.streamCursor;
		const UINT capacity = entry ? Resources::CacheBytes : Resources::StreamBytes;
		const UINT start = bytes > capacity - cursor ? 0 : cursor;
		slice = { entry ? r.cache : r.stream, start, start + vbBytes,
			start + indexStart, plan.indexCount };
		rts::frame_timing::Scope uploadTiming(rts::frame_timing::RendererBufferUpload);
		D3D11_MAPPED_SUBRESOURCE mapped = {};
		const HRESULT hr = m_context->Map(slice.stream, 0, start ?
			D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD, 0, &mapped);
		if (FAILED(hr)) return TranslateResult(hr);
		if (entry && (!start || !mapped.pData))
			for (auto &old : r.entries) old.proof.invalidate();
		if (!mapped.pData)
		{
			m_context->Unmap(slice.stream, 0);
			cursor = 0;
			return RENDER_RESULT_FAILED;
		}
		unsigned char *base = static_cast<unsigned char *>(mapped.pData);
		PackRigidRanges(plan, base + slice.vertex, base + slice.ids, base + slice.index);
		m_context->Unmap(slice.stream, 0);
		cursor = start + bytes;
		if (entry)
		{
			entry->slice = slice;
			entry->proof.publish(binding, ranges, count, certify);
		}
		return RENDER_RESULT_OK;
	}

	bool hasRigidInput() const
	{
		if (!m_cachedLegacyStateValid || m_boundTopology != RENDER_PRIMITIVE_TRIANGLE_LIST ||
			(m_boundVertexStride != 36 && m_boundVertexStride != 32)) return false;
		const LegacyPipelineState &p = m_cachedLegacyState.pipeline;
		if (p.vertexProgram != RENDER_LEGACY_VERTEX_FIXED_FUNCTION ||
			p.pixelProgram != RENDER_LEGACY_PIXEL_FIXED_FUNCTION ||
			p.alphaTestEnable || p.blend.blendEnable || p.nPatchEnable) return false;
		const LegacyVertexLayout canonical = rigidVertexLayout(m_boundVertexStride == 36);
		bool rigidLayout = false;
		for (const InputLayoutEntry &entry : m_inputLayouts)
			if (entry.layout == m_boundInputLayout)
				rigidLayout = EqualVertexLayouts(entry.descriptor, canonical);
		return rigidLayout;
	}

	bool buildRigidRecords(const RenderMatrix4 *worlds, UINT instanceCount, InstanceRecord *records) const
	{
		const LegacyLogicalState &state = m_cachedLegacyState;
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
		const bool columns = m_drawColumns && detail::DrawColumnsMasked();
#endif
		for (unsigned int i = 0; i < instanceCount; ++i)
		{
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
			if (columns)
			{
				if (!detail::RigidNormalRows::validWorld(worlds[i], records[i].normal)) return false;
			}
			else
#endif
			if (!RigidInstancingWorldValid(worlds[i], records[i].normal)) return false;
			RenderMatrix4 worldView;
			MultiplyMatrices(worlds[i].values, state.constants.view.values, worldView.values);
			memcpy(records[i].wv, worldView.values, sizeof(records[i].wv));
			MultiplyMatrices(worldView.values, state.constants.projection.values, records[i].wvp);
			memcpy(records[i].world, worlds[i].values, sizeof(records[i].world));
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
			if (columns) detail::RigidNormalRows::build(worldView, records[i].viewNormal);
			else
#endif
			BuildLegacyInverseTransposeNormalMatrix(worldView, records[i].viewNormal);
		}
		return true;
	}

	static RenderResult terminalRigidResult(RenderResult result)
	{
		return result == RENDER_RESULT_UNSUPPORTED ? RENDER_RESULT_FAILED : result;
	}

	RenderResult uploadRigidRecords(ID3D11Buffer *buffer, const InstanceRecord *records, UINT count)
	{
		RenderResult result = refreshTransformConstantsForDraw(m_transformConstantsForInstancing);
		if (result != RENDER_RESULT_OK) return terminalRigidResult(result);
		D3D11_MAPPED_SUBRESOURCE mapped = {};
		const HRESULT upload = m_context->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
		if (FAILED(upload)) return terminalRigidResult(TranslateResult(upload));
		if (mapped.pData == 0)
		{
			m_context->Unmap(buffer, 0);
			return RENDER_RESULT_FAILED;
		}
		memcpy(mapped.pData, records, count * sizeof(InstanceRecord));
		m_context->Unmap(buffer, 0);
		return RENDER_RESULT_OK;
	}

	RenderResult uploadRigidLights(ID3D11Buffer *buffer, const RenderRigidLightRun *runs,
		UINT runCount, UINT count)
	{
		D3D11_MAPPED_SUBRESOURCE mapped = {};
		const HRESULT hr = m_context->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
		if (FAILED(hr)) return terminalRigidResult(TranslateResult(hr));
		if (!mapped.pData)
		{
			m_context->Unmap(buffer, 0);
			return RENDER_RESULT_FAILED;
		}
		// uploadRigidRecords has refreshed b0. Preserve its exact first light
		// record and pack each change once, never reading write-combined memory.
		LegacyTransformConstants::Lighting active = m_lastTransformConstants.lighting;
		UINT next = 0;
		for (UINT i = 0; i < count; ++i)
		{
			if (next < runCount && runs[next].first == i)
			{
				PackLegacyLighting(active, runs[next].globalAmbient, runs[next].lights);
				++next;
			}
			memcpy(static_cast<unsigned char *>(mapped.pData) + i * sizeof(active),
				&active, sizeof(active));
		}
		m_context->Unmap(buffer, 0);
		return RENDER_RESULT_OK;
	}

	RenderResult submitRigidInstances(const InstanceRecord *records, UINT count,
		UINT indexCount, UINT startIndex, int baseVertex, const RenderRigidRange *ranges)
	{
		RenderResult result = uploadRigidRecords(m_instanceBuffer, records, count);
		if (result != RENDER_RESULT_OK) return result;
		UINT stride = sizeof(InstanceRecord), offset = 0;
		m_context->IASetVertexBuffers(1, 1, &m_instanceBuffer, &stride, &offset);
		m_context->IASetInputLayout(m_boundVertexStride == 36 ? m_instancedInputLayout : m_instancedInputLayout32);
		m_context->VSSetShader(m_instancedVertexShader, 0, 0);
		if (ranges)
		{
			// Prevalidated original VB/IB and one instance per draw. StartInstanceLocation
			// selects the corresponding world without changing b0 or the state cache.
			for (UINT i = 0; i < count; ++i)
			{
				m_context->DrawIndexedInstanced(ranges[i].indexCount, 1,
					ranges[i].startIndex, ranges[i].baseVertex, i);
				result = terminalRigidResult(TranslateResult(m_device->GetDeviceRemovedReason()));
				if (result != RENDER_RESULT_OK) break;
			}
		}
		else
			m_context->DrawIndexedInstanced(indexCount, count, startIndex, baseVertex, 0);
		m_context->VSSetShader(m_boundVertexShader, 0, 0);
		m_context->IASetInputLayout(m_boundInputLayout);
		ID3D11Buffer *nullBuffer = 0; stride = offset = 0;
		m_context->IASetVertexBuffers(1, 1, &nullBuffer, &stride, &offset);
		return ranges ? result : terminalRigidResult(TranslateResult(m_device->GetDeviceRemovedReason()));
	}

	virtual bool supportsRigidInstancing() const
	{
		return m_initialized && m_instancedVertexShader && m_instanceBuffer && m_instancedInputLayout && m_instancedInputLayout32;
	}

	virtual RenderResult drawIndexedInstanced(unsigned int indexCount,
		unsigned int startIndex, int baseVertex, const RenderMatrix4 *worlds,
		unsigned int instanceCount)
	{
		if (!isOwner() || !m_frameOpen || !worlds || instanceCount < 2 ||
			instanceCount > RENDER_RIGID_INSTANCE_MAX) return RENDER_RESULT_INVALID_ARGUMENT;
		if (!supportsRigidInstancing() || !hasRigidInput()) return RENDER_RESULT_UNSUPPORTED;
		const RenderResult result = validateIndexedDraw(indexCount, startIndex, baseVertex);
		if (result != RENDER_RESULT_OK) return result;
		InstanceRecord records[RENDER_RIGID_INSTANCE_MAX];
		if (!buildRigidRecords(worlds, instanceCount, records)) return RENDER_RESULT_INVALID_ARGUMENT;
		return submitRigidInstances(records, instanceCount, indexCount, startIndex, baseVertex, nullptr);
	}

	virtual bool supportsRigidRanges() const
	{
		return m_rigidRanges && supportsRigidInstancing();
	}

	virtual bool supportsLitRigidRanges() const
	{
		if (!m_requestRigidLights || !supportsRigidRanges()) return false;
		const LitRigidResources &lit = m_rigidRanges->lit;
		return lit.shader && lit.layout && lit.layout32 && lit.original && lit.original32 &&
			lit.lights && lit.identities;
	}

	virtual RenderResult drawRigidRanges(const RenderMatrix4 *worlds,
		const RenderRigidRange *ranges, unsigned int count)
	{
		return drawRigidRangeBatch(worlds, ranges, count, nullptr, 0);
	}

	virtual RenderResult drawLitRigidRanges(const RenderMatrix4 *worlds,
		const RenderRigidRange *ranges, unsigned int count,
		const RenderRigidLightRun *runs, unsigned int runCount)
	{
		if (!runs) return RENDER_RESULT_INVALID_ARGUMENT;
		return drawRigidRangeBatch(worlds, ranges, count, runs, runCount);
	}

	RenderResult drawRigidRangeBatch(const RenderMatrix4 *worlds,
		const RenderRigidRange *ranges, UINT count, const RenderRigidLightRun *runs, UINT runCount)
	{
		if (!isOwner() || !m_frameOpen || !worlds || !ranges || count < 2 ||
			count > RENDER_RIGID_INSTANCE_MAX || (runs && !ValidRigidLightRuns(runs, runCount, count)))
			return RENDER_RESULT_INVALID_ARGUMENT;
		if (runs ? !supportsLitRigidRanges() : !supportsRigidRanges()) return RENDER_RESULT_UNSUPPORTED;
		if (!m_pipelineBound || !m_pipelineStateValid || !m_cachedLegacyStateValid ||
			!m_vertexBufferBound || !m_indexBufferBound || !m_topologyBound ||
			!m_handles->isLive(m_boundVertexBuffer) || !m_handles->isLive(m_boundIndexBuffer))
			return RENDER_RESULT_INVALID_ARGUMENT;
		if (m_boundIndexFormat != RENDER_FORMAT_R16_UINT || !hasRigidInput())
			return RENDER_RESULT_UNSUPPORTED;
		if (memcmp(worlds[0].values, m_cachedLegacyState.constants.world.values,
			sizeof(worlds[0].values)) != 0) return RENDER_RESULT_INVALID_ARGUMENT;

		// Only this owner's previously validated, successfully packed static
		// geometry can certify the whole sequence. No application or device
		// call intervenes before record construction. A miss, a transient
		// upload or an absent mirror still requires every interval and index.
		const ResourceSlot &vb = m_resources[m_boundVertexBuffer.index()];
		const ResourceSlot &ib = m_resources[m_boundIndexBuffer.index()];
		RigidSlice slice = {};
		bool reused = false;
		const bool certify = m_reuseRigidRanges && detail::RigidRangeProof::canReuse(vb, ib);
		if (certify)
		{
			const auto binding = rigidBinding(vb, ib);
			const auto &entry = rigidCandidate(binding, ranges, count);
			if (entry.proof.certifies(binding, ranges, count))
			{
				slice = entry.slice;
				reused = true;
			}
		}
		const UINT checks = reused ? 0 : count;
		for (UINT i = 0; i < checks; ++i)
		{
			const RenderRigidRange &range = ranges[i];
			const long long first = static_cast<long long>(range.baseVertex) + range.minimumVertexIndex;
			if (first < 0 || first > UINT_MAX || !range.indexCount || range.indexCount % 3 ||
				!isElementRangeWithinBuffer(vb.byteCount, m_boundVertexOffset, m_boundVertexStride,
					static_cast<UINT>(first), range.vertexCount))
				return RENDER_RESULT_INVALID_ARGUMENT;
			const RenderResult valid = validateIndexedDraw(range.indexCount, range.startIndex, range.baseVertex);
			if (valid != RENDER_RESULT_OK) return valid;
		}
		InstanceRecord records[RENDER_RIGID_INSTANCE_MAX];
		if (!buildRigidRecords(worlds, count, records)) return RENDER_RESULT_INVALID_ARGUMENT;
		RigidRangeResources &r = *m_rigidRanges;
		RigidFallback fallback = RigidPacked;
		bool hit = reused;
		RenderResult result = reused ? RENDER_RESULT_OK :
			prepareRigidGeometry(ranges, count, slice, fallback, hit, certify);
		if (result != RENDER_RESULT_OK) return terminalRigidResult(result);
		if (fallback != RigidPacked && !runs)
		{
			result = submitRigidInstances(records, count, 0, 0, 0, ranges);
			if (result == RENDER_RESULT_OK && r.directory[0])
			{
				++r.fallbacks[fallback];
				r.fallbackRanges += count;
			}
			return result;
		}
		result = uploadRigidRecords(r.palette, records, count);
		if (result != RENDER_RESULT_OK) return result;
		LitRigidResources &lit = r.lit;
		if (runs)
		{
			result = uploadRigidLights(lit.lights, runs, runCount, count);
			if (result != RENDER_RESULT_OK) return result;
		}

		rts::frame_timing::Scope submitTiming(rts::frame_timing::RendererDrawSubmit);
		ID3D11Buffer *streams[] = { slice.stream, slice.stream };
		UINT strides[] = { m_boundVertexStride, 1 };
		UINT offsets[] = { slice.vertex, slice.ids };
		const bool diffuse = m_boundVertexStride == 36;
		ID3D11InputLayout *layout = diffuse ? r.layout : r.layout32;
		if (fallback == RigidPacked)
		{
			m_context->IASetVertexBuffers(0, 2, streams, strides, offsets);
			m_context->IASetIndexBuffer(slice.stream, DXGI_FORMAT_R16_UINT, slice.index);
			if (runs) layout = diffuse ? lit.layout : lit.layout32;
		}
		else
		{
			// Keep the prevalidated VB and IB. StartInstanceLocation selects a
			// byte in slot 1, indexing both palettes in original draw order.
			const UINT offset = 0;
			m_context->IASetVertexBuffers(1, 1, &lit.identities, &strides[1], &offset);
			layout = diffuse ? lit.original : lit.original32;
		}
		m_context->IASetInputLayout(layout);
		ID3D11Buffer *palettes[] = { r.palette, lit.lights };
		const UINT paletteCount = runs ? 2 : 1;
		m_context->VSSetConstantBuffers(1, paletteCount, palettes);
		m_context->VSSetShader(runs ? lit.shader : r.shader, nullptr, 0);
		if (fallback == RigidPacked)
			m_context->DrawIndexed(slice.indexCount, 0, 0);
		else
		{
			for (UINT i = 0; i < count; ++i)
			{
				m_context->DrawIndexedInstanced(ranges[i].indexCount, 1,
					ranges[i].startIndex, ranges[i].baseVertex, i);
				result = terminalRigidResult(TranslateResult(m_device->GetDeviceRemovedReason()));
				if (result != RENDER_RESULT_OK) break;
			}
		}

		// The physical IA and VS must agree with the ordinary cache on every
		// exit. Slot 1, b1 and (for lit batches) b2 are temporary.
		ID3D11Buffer *empty[2] = {};
		m_context->VSSetShader(m_boundVertexShader, nullptr, 0);
		m_context->VSSetConstantBuffers(1, paletteCount, empty);
		m_context->IASetInputLayout(m_boundInputLayout);
		m_context->IASetIndexBuffer(static_cast<ID3D11Buffer *>(ib.resource),
			DXGI_FORMAT_R16_UINT, m_boundIndexOffset);
		streams[0] = static_cast<ID3D11Buffer *>(vb.resource);
		streams[1] = nullptr;
		strides[1] = 0;
		offsets[0] = m_boundVertexOffset;
		offsets[1] = 0;
		m_context->IASetVertexBuffers(0, 2, streams, strides, offsets);
		if (result == RENDER_RESULT_OK)
			result = terminalRigidResult(TranslateResult(m_device->GetDeviceRemovedReason()));
		if (result == RENDER_RESULT_OK && r.directory[0])
		{
			if (runs)
			{
				lit.lightChanges += runCount;
				if (fallback == RigidPacked)
				{
					++lit.draws;
					lit.ranges += count;
					lit.hits += hit;
					if (reused) lit.reusedRanges += count;
				}
				else
				{
					++lit.fallbacks[fallback];
					lit.fallbackRanges += count;
				}
			}
			else
			{
				++r.draws;
				r.ranges += count;
				r.hits += hit;
				if (reused) r.reusedRanges += count;
				r.transient += slice.stream == r.stream;
			}
		}
		return result;
	}

	virtual RenderResult endFrame()
	{
		if (!isOwner() || !m_frameOpen)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		m_frameOpen = false;
		const HRESULT result = m_device->GetDeviceRemovedReason();
		if (m_offscreenBenchmark && FAILED(result))
			rejectOffscreenFrame(result, "end_frame");
		return TranslateResult(result);
	}

	virtual RenderResult captureBackBuffer(void *destination,
		size_t destinationBytes, size_t destinationRowPitch,
		RenderFormat *format)
	{
		// Game screenshot requests cannot introduce readback into this mode.
		// The separate visual diagnostic reads its selected frame internally.
		if (m_offscreenBenchmark)
			return RENDER_RESULT_UNSUPPORTED;
		return captureBackBufferPixels(destination, destinationBytes, destinationRowPitch, format, false);
	}

	RenderResult captureBackBufferPixels(void *destination, size_t destinationBytes,
		size_t destinationRowPitch, RenderFormat *format, bool resolved)
	{
		size_t requiredRowBytes = 0;
		size_t requiredBytes = 0;
		const bool validSize = Checked_Multiply(static_cast<size_t>(m_width),
			4, &requiredRowBytes) &&
			Checked_Multiply(destinationRowPitch, static_cast<size_t>(m_height),
				&requiredBytes);
		const bool hasCaptureSource = m_offscreenBenchmark ?
			m_offscreenCaptureRequested && resolved && m_renderTargetResource != 0 : m_swapChain != 0;
		if (!isOwner() || m_frameOpen || !hasCaptureSource || destination == 0 ||
			format == 0 || m_width == 0 || m_height == 0 || !validSize ||
			destinationRowPitch < requiredRowBytes ||
			destinationBytes < requiredBytes)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		m_gpuTiming.markReadback();
		if (!resolved)
		{
			const RenderResult resolveResult = resolveBackBuffer();
			if (resolveResult != RENDER_RESULT_OK)
				return resolveResult;
		}
		ID3D11Texture2D *backBuffer = 0;
		if (m_offscreenBenchmark)
		{
			backBuffer = static_cast<ID3D11Texture2D *>(m_renderTargetResource);
			backBuffer->AddRef();
		}
		else
		{
			const HRESULT result = m_swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D),
				reinterpret_cast<void **>(&backBuffer));
			if (FAILED(result))
				return TranslateResult(result);
		}
		D3D11_TEXTURE2D_DESC descriptor;
		backBuffer->GetDesc(&descriptor);
		const RenderFormat captureFormat =
			TranslateBackBufferFormat(descriptor.Format);
		if (descriptor.Width != m_width || descriptor.Height != m_height ||
			descriptor.SampleDesc.Count != 1 || captureFormat ==
			RENDER_FORMAT_UNKNOWN)
		{
			backBuffer->Release();
			return RENDER_RESULT_FAILED;
		}
		descriptor.BindFlags = 0;
		descriptor.MiscFlags = 0;
		descriptor.Usage = D3D11_USAGE_STAGING;
		descriptor.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		ID3D11Texture2D *staging = 0;
		HRESULT result = m_device->CreateTexture2D(&descriptor, 0, &staging);
		if (SUCCEEDED(result))
		{
			m_context->CopyResource(staging, backBuffer);
			D3D11_MAPPED_SUBRESOURCE mapped;
			if (m_offscreenBenchmark)
			{
				// No Present will submit this copy. Flush once, then bound the
				// offscreen diagnostic wait without changing ordinary screenshots.
				m_context->Flush();
				result = detail::MapOffscreenReadback(
					[&] { return m_context->Map(staging, 0, D3D11_MAP_READ,
						D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped); },
					[] { return GetTickCount64(); }, [] { Sleep(1); }, OffscreenWaitTimeoutMs);
			}
			else
			{
				result = m_context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
			}
			if (SUCCEEDED(result))
			{
				if (mapped.pData == 0 || mapped.RowPitch < requiredRowBytes)
				{
					// A successful Map must still provide a complete readable row;
					// reject malformed mapping metadata before touching the destination.
					result = E_FAIL;
				}
				else
				{
					unsigned char *output = static_cast<unsigned char *>(destination);
					const unsigned char *input =
						static_cast<const unsigned char *>(mapped.pData);
					for (unsigned int row = 0; row < m_height; ++row)
					{
						memcpy(output + row * destinationRowPitch,
							input + row * mapped.RowPitch, requiredRowBytes);
					}
				}
				m_context->Unmap(staging, 0);
				if (SUCCEEDED(result))
				{
					*format = captureFormat;
				}
			}
		}
		if (staging != 0)
		{
			staging->Release();
		}
		backBuffer->Release();
		return TranslateResult(result);
	}

	virtual RenderResult getDebugValidationErrorCount(unsigned int *count) const
	{
		if (!isOwner() || count == 0)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		ID3D11InfoQueue *queue = 0;
		const HRESULT queryResult = m_device->QueryInterface(
			__uuidof(ID3D11InfoQueue), reinterpret_cast<void **>(&queue));
		if (FAILED(queryResult))
		{
			return RENDER_RESULT_UNSUPPORTED;
		}
		*count = 0;
		const UINT64 messageCount = queue->GetNumStoredMessagesAllowedByRetrievalFilter();
		for (UINT64 index = 0; index < messageCount; ++index)
		{
			SIZE_T messageBytes = 0;
			if (FAILED(queue->GetMessage(index, 0, &messageBytes)))
			{
				queue->Release();
				return RENDER_RESULT_FAILED;
			}
			std::vector<unsigned char> storage;
			try
			{
				storage.resize(messageBytes);
			}
			catch (...)
			{
				queue->Release();
				return RENDER_RESULT_OUT_OF_MEMORY;
			}
			D3D11_MESSAGE *message =
				reinterpret_cast<D3D11_MESSAGE *>(&storage[0]);
			if (FAILED(queue->GetMessage(index, message, &messageBytes)))
			{
				queue->Release();
				return RENDER_RESULT_FAILED;
			}
			if (message->Severity == D3D11_MESSAGE_SEVERITY_CORRUPTION ||
				message->Severity == D3D11_MESSAGE_SEVERITY_ERROR)
			{
				++*count;
			}
		}
		queue->Release();
		return RENDER_RESULT_OK;
	}

	virtual RenderResult getTextureFilterCapabilities(
		RenderTextureFilterCapabilities *capabilities) const
	{
		if (capabilities == 0)
			return RENDER_RESULT_INVALID_ARGUMENT;
		*capabilities = RenderTextureFilterCapabilities();
		if (!isOwner() || !isOperational())
			return RENDER_RESULT_INVALID_ARGUMENT;

		// This renderer requests feature level 11_0 and rejects lower levels in
		// createNativeDevice.  D3D11 feature level 11_0 guarantees point and
		// linear sampler filtering; D3D11_REQ_MAXANISOTROPY is the API minimum
		// contract for the sampler MaxAnisotropy field.  Keep the capability
		// derivation here, beside the actual device and obtained feature level,
		// so the game-owner layer never invents a backend limit.
		if (m_featureLevel < D3D_FEATURE_LEVEL_11_0)
			return RENDER_RESULT_UNSUPPORTED;
		capabilities->supportsPoint = true;
		capabilities->supportsLinear = true;
		capabilities->supportsAnisotropic = true;
		capabilities->maxAnisotropy = D3D11_REQ_MAXANISOTROPY;
		return RENDER_RESULT_OK;
	}

	virtual RenderResult configureResourceFaultInjection(
		RenderResourceFaultPoint point, unsigned int failOnInvocation,
		RenderResult result)
	{
		if (!isOwner() || m_frameOpen)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (point == RENDER_RESOURCE_FAULT_NONE)
		{
			m_faultPoint = RENDER_RESOURCE_FAULT_NONE;
			m_faultCountdown = 0;
			m_faultResult = RENDER_RESULT_FAILED;
			return RENDER_RESULT_OK;
		}
		if (point < RENDER_RESOURCE_FAULT_TEXTURE_ALLOCATION ||
			point > RENDER_RESOURCE_FAULT_TEXTURE_COPY_AFTER_ISSUE ||
			failOnInvocation == 0 ||
			(result != RENDER_RESULT_OUT_OF_MEMORY &&
			 result != RENDER_RESULT_DEVICE_REMOVED &&
			 result != RENDER_RESULT_FAILED))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		m_faultPoint = point;
		m_faultCountdown = failOnInvocation;
		m_faultResult = result;
		return RENDER_RESULT_OK;
	}

	virtual RenderResult getDebugResourceStatistics(
		RenderResourceStatistics *statistics) const
	{
		if (!isOwner() || statistics == 0 || m_handles == 0)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		*statistics = RenderResourceStatistics();
		statistics->liveHandles = m_handles->liveCount();
		for (unsigned int index = 0; index < m_resources.size(); ++index)
		{
			const ResourceSlot &slot = m_resources[index];
			if (slot.kind == RESOURCE_BUFFER)
			{
				++statistics->bufferCount;
			}
			else if (slot.kind == RESOURCE_TEXTURE)
			{
				++statistics->textureCount;
			}
			if (slot.resource != 0)
			{
				++statistics->nativeResourceCount;
			}
			if (slot.view != 0)
			{
				++statistics->shaderResourceViewCount;
			}
			if (slot.renderTarget != 0)
			{
				++statistics->renderTargetViewCount;
			}
			if (slot.depthStencil != 0)
			{
				++statistics->depthStencilViewCount;
			}
			if (slot.kind == RESOURCE_TEXTURE &&
				slot.shadow.size() > (size_t)-1 -
				statistics->recoveryShadowBytes)
			{
				return RENDER_RESULT_FAILED;
			}
			if (slot.kind == RESOURCE_TEXTURE)
			{
				statistics->recoveryShadowBytes += slot.shadow.size();
			}
			if (slot.kind == RESOURCE_BUFFER)
			{
				if (slot.immutableBufferRecoverySource.size() > (size_t)-1 -
					statistics->recoveryShadowBytes)
				{
					return RENDER_RESULT_FAILED;
				}
				statistics->recoveryShadowBytes +=
					slot.immutableBufferRecoverySource.size();
			}
		}
		return RENDER_RESULT_OK;
	}

	virtual RenderResult reportDebugLiveObjects()
	{
		if (!isOwner() || m_frameOpen)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		return reportLiveObjects();
	}

private:
	ID3D11RenderTargetView *defaultRenderTarget() const
	{
		return m_multisampleRenderTarget != 0 ?
			m_multisampleRenderTarget : m_renderTarget;
	}

	ID3D11Resource *defaultColorResource() const
	{
		return m_multisampleColorTexture != 0 ?
			static_cast<ID3D11Resource *>(m_multisampleColorTexture) :
			m_renderTargetResource;
	}

	ID3D11DepthStencilView *defaultDepthStencil() const
	{
		return m_multisampleDepthStencil != 0 ?
			m_multisampleDepthStencil : m_depthStencil;
	}

	ID3D11Resource *defaultDepthResource() const
	{
		return m_multisampleDepthTexture != 0 ?
			static_cast<ID3D11Resource *>(m_multisampleDepthTexture) :
			static_cast<ID3D11Resource *>(m_depthTexture);
	}

	void bindDefaultRenderTargets()
	{
		ID3D11RenderTargetView *colorView = defaultRenderTarget();
		ID3D11DepthStencilView *depthView = defaultDepthStencil();
		if (colorView != 0)
			m_context->OMSetRenderTargets(1, &colorView, depthView);
		else
			m_context->OMSetRenderTargets(0, 0, 0);
		m_activeRenderTarget = colorView;
		m_activeDepthStencil = depthView;
		m_activeColorResource = defaultColorResource();
		m_activeDepthResource = defaultDepthResource();
		m_renderTargetsBound = colorView != 0;
	}

	void bindDefaultViewport(unsigned int width, unsigned int height)
	{
		if (defaultRenderTarget() == 0 || width == 0 || height == 0)
		{
			m_viewportBound = false;
			return;
		}
		D3D11_VIEWPORT viewport;
		viewport.TopLeftX = 0.0f;
		viewport.TopLeftY = 0.0f;
		viewport.Width = static_cast<float>(width);
		viewport.Height = static_cast<float>(height);
		viewport.MinDepth = 0.0f;
		viewport.MaxDepth = 1.0f;
		m_context->RSSetViewports(1, &viewport);
		m_viewportX = viewport.TopLeftX;
		m_viewportY = viewport.TopLeftY;
		m_viewportWidth = viewport.Width;
		m_viewportHeight = viewport.Height;
		m_viewportMinimumDepth = viewport.MinDepth;
		m_viewportMaximumDepth = viewport.MaxDepth;
		m_viewportBound = true;
		m_transformConstantsChanged = true;
	}

	HRESULT failOffscreenBenchmark(HRESULT result, const char *reason)
	{
		if (SUCCEEDED(m_offscreenResult))
		{
			m_offscreenResult = result;
			MarkOffscreenBenchmarkFailed();
			fprintf(stderr, "GGC_OFFSCREEN_BENCHMARK_FAIL reason=%s hresult=0x%08lx\n",
				reason, static_cast<unsigned long>(result));
		}
		return m_offscreenResult;
	}

	HRESULT rejectOffscreenFrame(HRESULT result, const char *reason)
	{
		result = failOffscreenBenchmark(result, reason);
		pollOffscreenFrames(false);
		if (m_offscreenFramePending)
		{
			if (!m_offscreenCaptureRequested)
				m_presentTiming.recordOffscreenCompletion(m_offscreenSubmitted + 1,
					0, 0, m_offscreenFrequency, result, m_width, m_height);
			m_offscreenFramePending = false;
		}
		return result;
	}

	HRESULT createOffscreenQueries()
	{
		detail::PresentTimingClockDriver clock;
		m_offscreenFrequency = clock.cpuFrequency();
		if (m_offscreenFrequency == 0 || clock.clock() == 0)
			return E_FAIL;
		const D3D11_QUERY_DESC descriptor = { D3D11_QUERY_EVENT, 0 };
		for (unsigned int index = 0; index < OffscreenQueueCapacity; ++index)
		{
			const HRESULT result = m_device->CreateQuery(&descriptor, &m_offscreenFrames[index].query);
			if (FAILED(result))
				return result;
		}
		return S_OK;
	}

	HRESULT submitOffscreenFrame()
	{
		if (m_offscreenPending == OffscreenQueueCapacity)
			return rejectOffscreenFrame(E_FAIL, "completion_queue_full");
		const HRESULT deviceResult = m_device->GetDeviceRemovedReason();
		if (FAILED(deviceResult))
			return rejectOffscreenFrame(deviceResult, "submit_device");
		const uint64_t submitQpc = detail::PresentTimingClockDriver().clock();
		if (submitQpc == 0)
			return rejectOffscreenFrame(E_FAIL, "submit_clock");

		OffscreenFrame &frame = m_offscreenFrames[
			(m_offscreenHead + m_offscreenPending) % OffscreenQueueCapacity];
		frame.ordinal = ++m_offscreenSubmitted;
		frame.submitQpc = submitQpc;
		// An event query ends after the color/depth draws, resolve, and gamma.
		// Flush submits the command buffer because DXGI Present is absent.
		m_context->End(frame.query);
		m_context->Flush();
		++m_offscreenPending;
		m_offscreenFramePending = false;
		if (m_offscreenCaptureRequested && m_offscreenCapture.matches(frame.ordinal))
			return captureOffscreenFrame();
		return S_OK;
	}

	HRESULT captureOffscreenFrame()
	{
		const size_t rowPitch = static_cast<size_t>(m_width) * 4;
		const size_t byteCount = rowPitch * m_height;
		std::vector<unsigned char> pixels;
		try
		{
			pixels.resize(byteCount);
		}
		catch (...)
		{
			return failOffscreenBenchmark(E_OUTOFMEMORY, "capture_allocation");
		}
		RenderFormat format = RENDER_FORMAT_UNKNOWN;
		const RenderResult result = captureBackBufferPixels(pixels.data(), byteCount, rowPitch, &format, true);
		if (result != RENDER_RESULT_OK)
			return failOffscreenBenchmark(TranslateInjectedFault(result), "capture_readback");
		if (format != RENDER_FORMAT_B8G8R8A8_UNORM)
			return failOffscreenBenchmark(DXGI_ERROR_UNSUPPORTED, "capture_format");
		if (!m_offscreenCapture.write(pixels.data(), m_width, m_height))
			return failOffscreenBenchmark(E_FAIL, "capture_write");
		m_offscreenCaptureWritten = true;
		return S_OK;
	}

	HRESULT pollOffscreenFrames(bool drain)
	{
		const ULONGLONG startTick = m_offscreenPending != 0 &&
			(drain || m_offscreenPending == OffscreenQueueCapacity) ? GetTickCount64() : 0;
		while (m_offscreenPending != 0)
		{
			OffscreenFrame &frame = m_offscreenFrames[m_offscreenHead];
			HRESULT result = m_offscreenResult;
			uint64_t completionQpc = 0;
			if (SUCCEEDED(result))
			{
				BOOL completed = FALSE;
				result = m_context->GetData(frame.query, &completed, sizeof(completed),
					D3D11_ASYNC_GETDATA_DONOTFLUSH);
				if (result == S_FALSE)
				{
					if (!drain && m_offscreenPending < OffscreenQueueCapacity)
						return S_OK;
					if (GetTickCount64() - startTick < OffscreenWaitTimeoutMs)
					{
						Sleep(0);
						continue;
					}
					result = HRESULT_FROM_WIN32(WAIT_TIMEOUT);
				}
				else if (result == S_OK && completed)
				{
					// QPC marks when the owner observed GPU completion, which
					// can be later than when the GPU reached the event.
					completionQpc = detail::PresentTimingClockDriver().clock();
					if (completionQpc < frame.submitQpc)
						result = E_FAIL;
				}
				else if (SUCCEEDED(result))
					result = E_FAIL;
				if (FAILED(result))
				{
					const HRESULT removed = m_device->GetDeviceRemovedReason();
					if (FAILED(removed))
						result = removed;
					failOffscreenBenchmark(result, "gpu_completion");
				}
			}
#if defined(_WIN64)
			if (BenchmarkFrames().active) BenchmarkFrames().completed(result == S_OK);
#endif
			if (!m_offscreenCaptureRequested)
				m_presentTiming.recordOffscreenCompletion(frame.ordinal, frame.submitQpc,
					completionQpc, m_offscreenFrequency, result, m_width, m_height);
			m_offscreenHead = (m_offscreenHead + 1) % OffscreenQueueCapacity;
			--m_offscreenPending;
		}
		return m_offscreenResult;
	}

	void releaseOffscreenQueries()
	{
		for (unsigned int index = 0; index < OffscreenQueueCapacity; ++index)
		{
			OffscreenFrame &frame = m_offscreenFrames[index];
			if (frame.query != 0)
				frame.query->Release();
			frame = OffscreenFrame();
		}
		m_offscreenHead = m_offscreenPending = 0;
		m_offscreenFrequency = 0;
		m_offscreenFramePending = false;
	}

	detail::GpuTimingFrameInfo gpuTimingFrameInfo(bool gammaApplied) const
	{
		detail::GpuTimingFrameInfo info;
		info.width = m_width; info.height = m_height; info.samples = m_multisampleCount;
		info.gamma = m_gamma; info.brightness = m_brightness; info.contrast = m_contrast;
		info.gammaLimit = m_gammaUseLimit; info.gammaApplied = gammaApplied;
		info.swapInterval = m_swapInterval; info.presentFlags = 0;
		return info;
	}

	RenderResult resolveBackBuffer()
	{
		if (m_multisampleCount == 1)
			return RENDER_RESULT_OK;
		if (m_context == 0 || m_device == 0 ||
			m_multisampleColorTexture == 0 || m_renderTargetResource == 0)
		{
			return RENDER_RESULT_FAILED;
		}
		m_context->ResolveSubresource(m_renderTargetResource, 0,
			m_multisampleColorTexture, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
		return TranslateResult(m_device->GetDeviceRemovedReason());
	}

	bool isPresentationIdentity() const
	{
		return m_gamma == 1.0f && m_brightness == 0.0f &&
			m_contrast == 1.0f;
	}

	bool isDefaultBackBufferTarget() const
	{
		return defaultRenderTarget() != 0 && defaultColorResource() != 0 &&
			m_activeRenderTarget == defaultRenderTarget() &&
			m_activeColorResource == defaultColorResource();
	}

	HRESULT createPresentationResources()
	{
		if (m_presentationSource != 0 && m_presentationSourceView != 0)
			return S_OK;
		if (m_device == 0 || m_width == 0 || m_height == 0)
			return E_INVALIDARG;
		releasePresentationResources();
		D3D11_TEXTURE2D_DESC descriptor;
		memset(&descriptor, 0, sizeof(descriptor));
		descriptor.Width = m_width;
		descriptor.Height = m_height;
		descriptor.MipLevels = 1;
		descriptor.ArraySize = 1;
		descriptor.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		descriptor.SampleDesc.Count = 1;
		descriptor.Usage = D3D11_USAGE_DEFAULT;
		descriptor.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		HRESULT result = m_device->CreateTexture2D(&descriptor, 0,
			&m_presentationSource);
		if (FAILED(result))
			return result;

		D3D11_SHADER_RESOURCE_VIEW_DESC viewDescriptor;
		memset(&viewDescriptor, 0, sizeof(viewDescriptor));
		viewDescriptor.Format = descriptor.Format;
		viewDescriptor.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		viewDescriptor.Texture2D.MipLevels = 1;
		result = m_device->CreateShaderResourceView(m_presentationSource,
			&viewDescriptor, &m_presentationSourceView);
		if (FAILED(result))
			releasePresentationResources();
		return result;
	}

	void releasePresentationResources()
	{
		if (m_presentationSourceView != 0)
		{
			m_presentationSourceView->Release();
			m_presentationSourceView = 0;
		}
		if (m_presentationSource != 0)
		{
			m_presentationSource->Release();
			m_presentationSource = 0;
		}
	}

	void clearPresentationBindings()
	{
		if (m_context == 0)
			return;
		ID3D11ShaderResourceView *emptyViews[LEGACY_TEXTURE_STAGE_COUNT * 2] =
			{ 0 };
		m_context->PSSetShaderResources(0, LEGACY_TEXTURE_STAGE_COUNT * 2,
			emptyViews);
		ID3D11SamplerState *emptySamplers[LEGACY_TEXTURE_STAGE_COUNT] = { 0 };
		m_context->PSSetSamplers(0, LEGACY_TEXTURE_STAGE_COUNT,
			emptySamplers);
		ID3D11Buffer *emptyConstantBuffer = 0;
		m_context->VSSetConstantBuffers(0, 1, &emptyConstantBuffer);
		m_context->PSSetConstantBuffers(0, 1, &emptyConstantBuffer);
		// Presentation overwrote b0; identical bytes must rebind a fresh range.
		m_transformConstantsValid = false;
		m_transformConstantsForInstancing = false;
		m_instancedReuseLayoutValid = false;
		m_originalWorldAdmissionValid = false;
		m_transformConstantsChanged = true;
		m_context->VSSetShader(0, 0, 0);
		m_context->PSSetShader(0, 0, 0);
		m_context->IASetInputLayout(0);
		ID3D11Buffer *emptyBuffers[1] = { 0 };
		const UINT zero = 0;
		m_context->IASetVertexBuffers(0, 1, emptyBuffers, &zero, &zero);
		m_context->IASetIndexBuffer(0, DXGI_FORMAT_UNKNOWN, 0);
		m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED);
		const float blendFactor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
		m_context->OMSetBlendState(0, blendFactor, 0xffffffffU);
		m_context->OMSetDepthStencilState(0, 0);
		m_context->RSSetState(0);
		m_context->OMSetRenderTargets(0, 0, 0);
		m_context->RSSetViewports(0, 0);
		invalidateContextBindings();
	}

	RenderResult applyPresentationGamma()
	{
		if (m_device == 0 || m_context == 0 || m_renderTarget == 0 ||
			m_renderTargetResource == 0 || m_presentationVertexShader == 0 ||
			m_presentationPixelShader == 0 || m_presentationConstants == 0 ||
			m_presentationSampler == 0)
			return RENDER_RESULT_UNSUPPORTED;
		HRESULT result = createPresentationResources();
		if (FAILED(result))
			return TranslateResult(result);

		D3D11_MAPPED_SUBRESOURCE mapped;
		result = m_context->Map(m_presentationConstants, 0,
			D3D11_MAP_WRITE_DISCARD, 0, &mapped);
		if (FAILED(result))
			return TranslateResult(result);
		if (mapped.pData == 0)
		{
			m_context->Unmap(m_presentationConstants, 0);
			return RENDER_RESULT_FAILED;
		}
		PresentationColorConstants *constants =
			static_cast<PresentationColorConstants *>(mapped.pData);
		constants->gamma = m_gamma;
		constants->brightness = m_brightness;
		constants->contrast = m_contrast;
		constants->limit = m_gammaUseLimit ?
			(m_contrast - 1.0f) / 2.0f * m_contrast : 0.0f;
		m_context->Unmap(m_presentationConstants, 0);

		m_context->CopyResource(m_presentationSource, m_renderTargetResource);
		result = m_device->GetDeviceRemovedReason();
		if (FAILED(result))
			return TranslateResult(result);

		// The swap-chain resource was the current output, so no legacy SRV may
		// remain bound while the intermediate is sampled into that output.
		unbindTextureResources();
		const float blendFactor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
		m_context->OMSetBlendState(0, blendFactor, 0xffffffffU);
		m_context->OMSetDepthStencilState(0, 0);
		m_context->RSSetState(0);
		m_context->OMSetRenderTargets(1, &m_renderTarget, 0);
		m_context->IASetInputLayout(0);
		ID3D11Buffer *emptyBuffers[1] = { 0 };
		const UINT zero = 0;
		m_context->IASetVertexBuffers(0, 1, emptyBuffers, &zero, &zero);
		m_context->IASetIndexBuffer(0, DXGI_FORMAT_UNKNOWN, 0);
		m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		m_context->VSSetShader(m_presentationVertexShader, 0, 0);
		m_context->PSSetShader(m_presentationPixelShader, 0, 0);
		m_context->VSSetConstantBuffers(0, 1, &m_presentationConstants);
		m_context->PSSetConstantBuffers(0, 1, &m_presentationConstants);
		m_context->PSSetShaderResources(0, 1, &m_presentationSourceView);
		m_context->PSSetSamplers(0, 1, &m_presentationSampler);
		D3D11_VIEWPORT viewport;
		viewport.TopLeftX = 0.0f;
		viewport.TopLeftY = 0.0f;
		viewport.Width = static_cast<float>(m_width);
		viewport.Height = static_cast<float>(m_height);
		viewport.MinDepth = 0.0f;
		viewport.MaxDepth = 1.0f;
		m_context->RSSetViewports(1, &viewport);
		m_context->Draw(3, 0);
		RenderResult passResult = TranslateResult(
			m_device->GetDeviceRemovedReason());
		RenderResult injectedResult = RENDER_RESULT_OK;
		const bool injected = consumeResourceFault(
			RENDER_RESOURCE_FAULT_PRESENTATION_PASS, &injectedResult);
		clearPresentationBindings();
		if (injected)
			return injectedResult;
		return passResult;
	}

	RenderResult reportLiveObjects()
	{
		if (!m_debugLayerActive || m_debugLayer == 0)
		{
			return RENDER_RESULT_UNSUPPORTED;
		}
		// Context references are themselves reported as live objects. Clear and
		// flush them before asking the SDK layer for its summary so this check is
		// useful both at an explicit test point and during final device teardown.
		if (m_context != 0)
		{
			m_context->ClearState();
			m_context->Flush();
			invalidateContextBindings();
		}
		return TranslateResult(m_debugLayer->ReportLiveDeviceObjects(
			D3D11_RLDO_DETAIL));
	}

	bool isOwner() const
	{
		return m_initialized && GetCurrentThreadId() == m_ownerThread;
	}

	bool consumeResourceFault(RenderResourceFaultPoint point,
		RenderResult *result)
	{
		if (result == 0 || point == RENDER_RESOURCE_FAULT_NONE ||
			m_faultPoint != point || m_faultCountdown == 0)
		{
			return false;
		}
		--m_faultCountdown;
		if (m_faultCountdown != 0)
		{
			return false;
		}
		*result = m_faultResult;
		m_faultPoint = RENDER_RESOURCE_FAULT_NONE;
		m_faultResult = RENDER_RESULT_FAILED;
		return true;
	}

	RenderResult refreshTransformConstantsForDraw(bool instancedConstants = false)
	{
		instancedConstants = instancedConstants && useInstancedConstantDomain();
		if (!m_transformConstantsChanged &&
			m_transformConstantsForInstancing == instancedConstants)
		{
			return RENDER_RESULT_OK;
		}
		if (!m_cachedLegacyStateValid)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		const LegacyLogicalState &state = m_cachedLegacyState;
		const HRESULT result = updateTransformConstants(state,
			m_cachedLegacyVertexLayoutFlags,
			m_cachedLegacyTexturePresenceMask, m_boundCubeTextureMask, instancedConstants);
		if (FAILED(result))
		{
			return TranslateResult(result);
		}
		// The native SRV bindings are now represented by the published constants;
		// retain the logical-state cache so a later setLegacyState can stay on its
		// cached path instead of forcing a redundant pipeline bind.
		m_cachedLegacyCubeTextureMask = m_boundCubeTextureMask;
		m_cachedLegacySignedTextureMask = m_boundSignedTextureMask;
		m_transformConstantsChanged = false;
		return RENDER_RESULT_OK;
	}

	void cacheLegacyState(const LegacyLogicalState &state,
		LegacyVertexFormat vertexFormat, unsigned int texturePresenceMask,
		unsigned int vertexLayoutFlags, ID3D11InputLayout *inputLayout)
	{
		memcpy(&m_cachedLegacyState, &state, sizeof(state));
		m_cachedLegacyVertexFormat = vertexFormat;
		m_cachedLegacyTexturePresenceMask = texturePresenceMask;
		m_cachedLegacyCubeTextureMask = m_boundCubeTextureMask;
		m_cachedLegacySignedTextureMask = m_boundSignedTextureMask;
		m_cachedLegacyVertexLayoutFlags = vertexLayoutFlags;
		m_cachedLegacyInputLayout = inputLayout;
		m_cachedLegacyStateValid = true;
		m_blendPublicationControls = m_transformConstantsForInstancing ? 0 : m_ordinaryPackControls;
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
		m_stagesPublished = true;
#endif
	}

	// Only a successful full bind publishes an ordinary pack for blend reuse.
	// Zero fails the masked-exception guard, including on non-MSVC-x64 builds.
	unsigned int m_ordinaryPackControls = 0;
	unsigned int m_blendPublicationControls = 0;
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
	bool m_drawColumns = false;
	bool m_stagesPublished = false;
#endif

	void invalidatePipelineBindings()
	{
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
		m_stagesPublished = false;
#endif
		m_transformConstantsOrdinaryRestorePending = false;
		m_pipelineStateValid = false;
		m_pipelineBound = false;
		m_cachedLegacyStateValid = false;
		m_transformConstantsValid = false;
		m_transformConstantsForInstancing = false;
		m_instancedReuseLayoutValid = false;
		m_originalWorldAdmissionValid = false;
		m_transformConstantsChanged = true;
#if defined(_MSC_VER) && defined(_M_X64)
		m_worldNormalCache.invalidate();
		m_worldViewNormalCache.invalidate();
#endif
	}

	void invalidateResourceBindings()
	{
		m_renderTargetsBound = false;
		m_textureBindingsValid = false;
		m_vertexBufferBound = false;
		m_indexBufferBound = false;
		m_topologyBound = false;
		m_viewportBound = false;
	}

	void invalidateContextBindings()
	{
		invalidatePipelineBindings();
		invalidateResourceBindings();
	}

	void markTextureBindingsEmpty()
	{
		m_textureBindingsValid = true;
		m_boundCubeTextureMask = 0;
		m_boundSignedTextureMask = 0;
		m_transformConstantsChanged = true;
		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT;
			++stage)
		{
			m_boundTextures[stage] = GpuHandle();
		}
	}

	void markTextureRecoverySourceUnavailable(ResourceSlot &slot)
	{
		// An issued refresh/copy can fail after GPU writes. Its prior CPU shadow
		// must not be replayed over an unknown or partially updated image during
		// recovery; force deterministic output clear/repopulation instead.
		slot.gpuAuthoritative = true;
		slot.shadow.clear();
		slot.subresourceOffsets.clear();
		slot.subresourceRowPitches.clear();
		slot.subresourceSlicePitches.clear();
	}

	void unbindTextureResources()
	{
		ID3D11ShaderResourceView *emptyViews[LEGACY_TEXTURE_STAGE_COUNT * 2] = { 0 };
		m_context->PSSetShaderResources(0, LEGACY_TEXTURE_STAGE_COUNT * 2,
			emptyViews);
		markTextureBindingsEmpty();
	}

	void clearTextureStage(unsigned int stage)
	{
		ID3D11ShaderResourceView *emptyView = 0;
		m_context->PSSetShaderResources(stage, 1, &emptyView);
		m_context->PSSetShaderResources(8 + stage, 1, &emptyView);
		m_boundTextures[stage] = GpuHandle();
		m_boundCubeTextureMask &= ~(1U << stage);
		m_boundSignedTextureMask &= ~(1U << stage);
		m_transformConstantsChanged = true;
	}

	unsigned int unbindTextureResource(GpuHandle texture)
	{
		if (!m_textureBindingsValid)
		{
			unbindTextureResources();
			return 0;
		}
		unsigned int affectedStages = 0;
		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT;
			++stage)
		{
			if (m_boundTextures[stage] != texture)
			{
				continue;
			}
			clearTextureStage(stage);
			affectedStages |= 1U << stage;
		}
		return affectedStages;
	}

	RenderResult rebindTextureResource(GpuHandle texture,
		unsigned int affectedStages)
	{
		if (affectedStages == 0 || !m_frameOpen)
		{
			return RENDER_RESULT_OK;
		}
		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT;
			++stage)
		{
			if ((affectedStages & (1U << stage)) == 0)
			{
				continue;
			}
			const RenderResult bindingResult = setTexture(stage, texture);
			if (bindingResult != RENDER_RESULT_OK)
			{
				return bindingResult;
			}
		}
		return RENDER_RESULT_OK;
	}

	virtual RenderResult getDebugTextureBinding(GpuHandle texture,
		unsigned int stage, bool *bound) const
	{
		if (!isOwner() || bound == 0 || stage >= LEGACY_TEXTURE_STAGE_COUNT ||
			!m_handles->isLive(texture) || m_context == 0)
			return RENDER_RESULT_INVALID_ARGUMENT;
		const ResourceSlot &slot = m_resources[texture.index()];
		if (slot.kind != RESOURCE_TEXTURE || slot.view == 0)
			return RENDER_RESULT_INVALID_ARGUMENT;
		ID3D11ShaderResourceView *view = 0;
		const unsigned int nativeStage = slot.textureDescriptor.dimension ==
			RENDER_TEXTURE_CUBE ? 8 + stage : stage;
		m_context->PSGetShaderResources(nativeStage, 1, &view);
		*bound = view == slot.view;
		if (view != 0) view->Release();
		return RENDER_RESULT_OK;
	}

	RenderResult failTextureRefresh(GpuHandle texture,
		unsigned int affectedStages, RenderResult failure)
	{
		(void)rebindTextureResource(texture, affectedStages);
		return failure;
	}

	void advanceBufferContentVersion(ResourceSlot &slot)
	{
		++slot.bufferContentVersion;
		if (slot.bufferContentVersion == 0)
		{
			slot.bufferVersionWrapped = true;
			m_indexedDrawValidation.clear();
			m_indexRangeSummaries.clear();
		}
	}

	static bool isElementRangeWithinBuffer(size_t byteCapacity,
		size_t byteOffset, size_t elementSize, unsigned int start,
		unsigned int count)
	{
		if (elementSize == 0 || count == 0 || byteOffset > byteCapacity)
		{
			return false;
		}
		const size_t availableElements =
			(byteCapacity - byteOffset) / elementSize;
		const size_t firstElement = static_cast<size_t>(start);
		return firstElement <= availableElements &&
			static_cast<size_t>(count) <= availableElements - firstElement;
	}

	void invalidateTextureBindingsForTargets(ID3D11Resource *colorResource,
		ID3D11Resource *depthResource)
	{
		if (!m_textureBindingsValid)
		{
			unbindTextureResources();
			return;
		}
		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT;
			++stage)
		{
			const GpuHandle handle = m_boundTextures[stage];
			if (!m_handles->isLive(handle))
			{
				continue;
			}
			const ResourceSlot &slot = m_resources[handle.index()];
			if (slot.resource != colorResource && slot.resource != depthResource)
			{
				continue;
			}
			clearTextureStage(stage);
		}
	}

	static void setNativeUsage(RenderUsage usage, D3D11_USAGE *nativeUsage,
		UINT *cpuAccessFlags)
	{
		*cpuAccessFlags = 0;
		switch (usage)
		{
		case RENDER_USAGE_IMMUTABLE:
			*nativeUsage = D3D11_USAGE_IMMUTABLE;
			break;
		case RENDER_USAGE_DYNAMIC:
			*nativeUsage = D3D11_USAGE_DYNAMIC;
			*cpuAccessFlags = D3D11_CPU_ACCESS_WRITE;
			break;
		default:
			*nativeUsage = D3D11_USAGE_DEFAULT;
			break;
		}
	}

	RenderResult prepareTextureRefreshData(const TextureDescriptor &descriptor,
		const TextureSubresourceData *data, unsigned int dataCount,
		ResourceSlot *slot) const
	{
		if (data == 0 || slot == 0 || descriptor.arrayCount == 0 ||
			descriptor.mipCount == 0 ||
			descriptor.mipCount > UINT_MAX / descriptor.arrayCount)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		const unsigned int subresourceCount = descriptor.mipCount *
			descriptor.arrayCount;
		if (dataCount != subresourceCount)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (subresourceCount > MAX_TEXTURE_REFRESH_SUBRESOURCES)
		{
			return RENDER_RESULT_UNSUPPORTED;
		}
		const unsigned int bytesPerPixel = TextureBytesPerPixel(
			descriptor.format);
		if (bytesPerPixel == 0)
		{
			return RENDER_RESULT_UNSUPPORTED;
		}

		size_t totalBytes = 0;
		for (unsigned int index = 0; index < subresourceCount; ++index)
		{
			if (data[index].data == 0 || data[index].rowPitch == 0 ||
				data[index].rowPitch > UINT_MAX ||
				data[index].slicePitch > UINT_MAX)
			{
				return RENDER_RESULT_INVALID_ARGUMENT;
			}
			const unsigned int mip = index % descriptor.mipCount;
			const unsigned int mipWidth = mip < 32 ? descriptor.width >> mip : 0;
			const unsigned int mipHeight = mip < 32 ? descriptor.height >> mip : 0;
			const size_t width = mipWidth == 0 ? 1 : mipWidth;
			const size_t height = mipHeight == 0 ? 1 : mipHeight;
			if (width > static_cast<size_t>(-1) / bytesPerPixel)
			{
				return RENDER_RESULT_INVALID_ARGUMENT;
			}
			const size_t minimumRowPitch = width * bytesPerPixel;
			if (data[index].rowPitch < minimumRowPitch ||
				height > static_cast<size_t>(-1) / data[index].rowPitch)
			{
				return RENDER_RESULT_INVALID_ARGUMENT;
			}
			const size_t minimumSlicePitch = data[index].rowPitch * height;
			if (data[index].slicePitch != 0 &&
				data[index].slicePitch < minimumSlicePitch)
			{
				return RENDER_RESULT_INVALID_ARGUMENT;
			}
			const size_t copyBytes = data[index].slicePitch > minimumSlicePitch ?
				data[index].slicePitch : minimumSlicePitch;
			if (copyBytes > MAX_TEXTURE_REFRESH_BYTES ||
				totalBytes > MAX_TEXTURE_REFRESH_BYTES - copyBytes)
			{
				return RENDER_RESULT_UNSUPPORTED;
			}
			totalBytes += copyBytes;
		}

		// Reserve before changing any values so a failed allocation leaves the
		// previous complete recovery description intact.  Once capacity is
		// established, the steady-state movie refresh only resizes to the same
		// lengths and writes the new frame in place.
		const size_t oldShadowSize = slot->shadow.size();
		const size_t oldOffsetCount = slot->subresourceOffsets.size();
		const size_t oldRowPitchCount = slot->subresourceRowPitches.size();
		const size_t oldSlicePitchCount = slot->subresourceSlicePitches.size();
		try
		{
			slot->shadow.reserve(totalBytes);
			slot->subresourceOffsets.reserve(subresourceCount);
			slot->subresourceRowPitches.reserve(subresourceCount);
			slot->subresourceSlicePitches.reserve(subresourceCount);
			slot->shadow.resize(totalBytes);
			slot->subresourceOffsets.resize(subresourceCount);
			slot->subresourceRowPitches.resize(subresourceCount);
			slot->subresourceSlicePitches.resize(subresourceCount);
		}
		catch (...)
		{
			// reserve() never shrinks storage, so restoring the old sizes cannot
			// throw and leaves the old shadow bytes available for recovery.
			slot->shadow.resize(oldShadowSize);
			slot->subresourceOffsets.resize(oldOffsetCount);
			slot->subresourceRowPitches.resize(oldRowPitchCount);
			slot->subresourceSlicePitches.resize(oldSlicePitchCount);
			return RENDER_RESULT_OUT_OF_MEMORY;
		}

		size_t offset = 0;
		for (unsigned int index = 0; index < subresourceCount; ++index)
		{
			const unsigned int mip = index % descriptor.mipCount;
			const unsigned int mipHeight = mip < 32 ?
				descriptor.height >> mip : 0;
			const size_t height = mipHeight == 0 ? 1 : mipHeight;
			const size_t minimumSlicePitch = data[index].rowPitch * height;
			const size_t copyBytes = data[index].slicePitch > minimumSlicePitch ?
				data[index].slicePitch : minimumSlicePitch;
			slot->subresourceOffsets[index] = offset;
			slot->subresourceRowPitches[index] = data[index].rowPitch;
			slot->subresourceSlicePitches[index] = data[index].slicePitch;
			offset += copyBytes;
		}
		if (offset != totalBytes)
		{
			// Keep this invariant explicit: the commit loop relies on every
			// subresource range being inside the reserved shadow.
			slot->shadow.resize(oldShadowSize);
			slot->subresourceOffsets.resize(oldOffsetCount);
			slot->subresourceRowPitches.resize(oldRowPitchCount);
			slot->subresourceSlicePitches.resize(oldSlicePitchCount);
			return RENDER_RESULT_FAILED;
		}
		return RENDER_RESULT_OK;
	}

	enum { SHADOW_VERTEX_LIMIT = 16384, SHADOW_INDEX_LIMIT = 49152,
		SHADOW_STREAM_BYTES = 256 * 1024, SHADOW_IMMUTABLE_STREAM_BYTES = 512 * 1024 };

	HRESULT createShadowResources()
	{
		static_assert(RENDER_SHADOW_VOLUME_MAX == 32, "ShadowVolume.hlsl palette length");
		const D3D11_INPUT_ELEMENT_DESC elements[] = {
			{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 0, DXGI_FORMAT_R8_UINT, 1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 }
		};
		HRESULT result = m_device->CreateVertexShader(g_ShadowVolumeVS,
			sizeof(g_ShadowVolumeVS), 0, &m_shadowVertexShader);
		if (FAILED(result)) return result;
		result = m_device->CreateInputLayout(elements, 2,
			g_ShadowVolumeVS, sizeof(g_ShadowVolumeVS), &m_shadowLayout);
		if (FAILED(result)) return result;

		D3D11_BUFFER_DESC descriptor = {};
		descriptor.ByteWidth = RENDER_SHADOW_VOLUME_MAX * 16 * sizeof(float);
		descriptor.Usage = D3D11_USAGE_DYNAMIC;
		descriptor.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		descriptor.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		result = m_device->CreateBuffer(&descriptor, 0, &m_shadowPalette);
		if (FAILED(result)) return result;
		descriptor.BindFlags = D3D11_BIND_INDEX_BUFFER | D3D11_BIND_VERTEX_BUFFER;
		if (m_requestImmutableShadows)
		{
			if (m_requestVolumePlan)
			{
				m_shadowPlan = new (std::nothrow) ImmutableShadowPlan;
				if (m_shadowPlan)
				{
					descriptor.ByteWidth = ImmutableShadowPlan::Bytes;
					result = m_device->CreateBuffer(&descriptor, 0, &m_shadowStream);
					if (SUCCEEDED(result))
					{
						m_shadowStreamBytes = descriptor.ByteWidth;
						return result;
					}
					delete m_shadowPlan;
					m_shadowPlan = nullptr;
					if (TranslateResult(result) == RENDER_RESULT_DEVICE_REMOVED) return result;
					const HRESULT removed = m_device->GetDeviceRemovedReason();
					if (FAILED(removed)) return removed;
				}
			}
			// A full run additionally carries packed XYZ in the same append.
			// Failure here must leave ordinary page-backed batching available.
			descriptor.ByteWidth = SHADOW_IMMUTABLE_STREAM_BYTES;
			result = m_device->CreateBuffer(&descriptor, 0, &m_shadowStream);
			if (SUCCEEDED(result))
			{
				m_shadowStreamBytes = descriptor.ByteWidth;
				return result;
			}
			if (TranslateResult(result) == RENDER_RESULT_DEVICE_REMOVED) return result;
			const HRESULT removed = m_device->GetDeviceRemovedReason();
			if (FAILED(removed)) return removed;
		}
		descriptor.ByteWidth = SHADOW_STREAM_BYTES;
		return m_device->CreateBuffer(&descriptor, 0, &m_shadowStream);
	}

	void releaseShadowResources()
	{
		if (m_shadowPlan)
		{
			char dir[MAX_PATH], path[MAX_PATH];
			const DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", dir, sizeof(dir));
			if (length && length < sizeof(dir))
			{
				const int n = _snprintf(path, sizeof(path), "%s\\shadow-residency-%lu-%llu.csv",
					dir, GetCurrentProcessId(), GetTickCount64());
				if (n > 0 && n < static_cast<int>(sizeof(path)))
					if (FILE *f = fopen(path, "wx"))
					{
						fprintf(f, "full_uploads,position_hits,complete_hits,requested_bytes,reserved_bytes\n"
							"%llu,%llu,%llu,%llu,%llu\n", m_shadowPlan->uploads, m_shadowPlan->positions,
							m_shadowPlan->complete, m_shadowPlan->requestedBytes, m_shadowPlan->reservedBytes);
						fclose(f);
					}
			}
			delete m_shadowPlan;
			m_shadowPlan = nullptr;
		}
		m_shadowCursor = 0;
		m_shadowStreamBytes = SHADOW_STREAM_BYTES;
		if (m_shadowStream) { m_shadowStream->Release(); m_shadowStream = 0; }
		if (m_shadowPalette) { m_shadowPalette->Release(); m_shadowPalette = 0; }
		if (m_shadowLayout) { m_shadowLayout->Release(); m_shadowLayout = 0; }
		if (m_shadowVertexShader) { m_shadowVertexShader->Release(); m_shadowVertexShader = 0; }
	}

	HRESULT createPipelineResources()
	{
		D3D11_BUFFER_DESC constantDescriptor;
		memset(&constantDescriptor, 0, sizeof(constantDescriptor));
		constantDescriptor.ByteWidth = sizeof(LegacyTransformConstants);
		constantDescriptor.Usage = D3D11_USAGE_DYNAMIC;
		constantDescriptor.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		constantDescriptor.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		HRESULT result = S_OK;
		for (unsigned int index = 0; index < TRANSFORM_CONSTANT_BUFFER_COUNT;
			++index)
		{
			result = m_device->CreateBuffer(&constantDescriptor, 0,
				&m_transformConstants[index]);
			if (FAILED(result))
			{
				return result;
			}
		}
		m_transformConstantCursor = 0;
		m_transformArenaPolicy.reset();
		if (m_context1 != 0)
		{
			D3D11_BUFFER_DESC arenaDescriptor = constantDescriptor;
			arenaDescriptor.ByteWidth = detail::TransformConstantArenaPolicy::PAGE_BYTES;
			const HRESULT arenaResult = m_device->CreateBuffer(&arenaDescriptor, 0,
				&m_transformArena);
			if (FAILED(arenaResult))
			{
				if (m_transformArena != 0)
				{
					m_transformArena->Release();
					m_transformArena = 0;
				}
				const HRESULT deviceResult = m_device->GetDeviceRemovedReason();
				if (FAILED(deviceResult)) return deviceResult;
				// Optional healthy-device allocation failure retains the original ring.
			}
		}
		result = m_device->CreateVertexShader(g_LegacyFixedFunctionVS,
			sizeof(g_LegacyFixedFunctionVS), 0, &m_vertexShader);
		if (FAILED(result))
		{
			return result;
		}
		result = m_device->CreatePixelShader(g_LegacyFixedFunctionPS,
			sizeof(g_LegacyFixedFunctionPS), 0, &m_pixelShader);
		if (FAILED(result))
		{
			return result;
		}
		const D3D11_INPUT_ELEMENT_DESC elements[] = {
			{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
				D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "COLOR", 0, DXGI_FORMAT_B8G8R8A8_UNORM, 0, 12,
				D3D11_INPUT_PER_VERTEX_DATA, 0 }
		};
		result = m_device->CreateInputLayout(elements,
			static_cast<UINT>(sizeof(elements) / sizeof(elements[0])),
			g_LegacyFixedFunctionVS, sizeof(g_LegacyFixedFunctionVS),
			&m_positionColorLayout);
		if (FAILED(result))
		{
			return result;
		}
		result = m_device->CreateVertexShader(g_LegacyTexturedVS,
			sizeof(g_LegacyTexturedVS), 0, &m_texturedVertexShader);
		if (FAILED(result))
		{
			return result;
		}
		result = m_device->CreateVertexShader(g_LegacyTexturedUnweightedVS,
			sizeof(g_LegacyTexturedUnweightedVS), 0,
			&m_texturedUnweightedVertexShader);
		if (FAILED(result))
		{
			return result;
		}
	result = m_device->CreatePixelShader(g_LegacyTexturedPS,
		 sizeof(g_LegacyTexturedPS), 0, &m_texturedPixelShader);
	if (FAILED(result))
	{
		return result;
	}
		result = m_device->CreateVertexShader(g_LegacyRigidInstancedVS,
			sizeof(g_LegacyRigidInstancedVS), 0, &m_instancedVertexShader);
		if (SUCCEEDED(result))
		{
			D3D11_BUFFER_DESC instanceDescriptor = {};
			instanceDescriptor.ByteWidth = sizeof(InstanceRecord) * RENDER_RIGID_INSTANCE_MAX;
			instanceDescriptor.Usage = D3D11_USAGE_DYNAMIC;
			instanceDescriptor.BindFlags = D3D11_BIND_VERTEX_BUFFER;
			instanceDescriptor.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			result = m_device->CreateBuffer(&instanceDescriptor, 0, &m_instanceBuffer);
		}
		if (SUCCEEDED(result)) result = createRigidInstancedInputLayout(true, &m_instancedInputLayout);
		if (SUCCEEDED(result)) result = createRigidInstancedInputLayout(false, &m_instancedInputLayout32);
		if (FAILED(result))
		{
			// Instancing is optional on a healthy device. Release the partial
			// capability without disabling the established ordinary pipeline.
			if (m_instancedInputLayout32) { m_instancedInputLayout32->Release(); m_instancedInputLayout32 = 0; }
			if (m_instancedInputLayout) { m_instancedInputLayout->Release(); m_instancedInputLayout = 0; }
			if (m_instanceBuffer) { m_instanceBuffer->Release(); m_instanceBuffer = 0; }
			if (m_instancedVertexShader) { m_instancedVertexShader->Release(); m_instancedVertexShader = 0; }
			const HRESULT deviceResult = m_device->GetDeviceRemovedReason();
			if (FAILED(deviceResult)) return deviceResult;
			if (TranslateResult(result) == RENDER_RESULT_DEVICE_REMOVED) return result;
		}
		if (m_requestRigidRanges && m_instancedVertexShader)
		{
			result = createRigidRangeResources();
			if (FAILED(result))
			{
				releaseRigidRangeResources();
				const HRESULT deviceResult = m_device->GetDeviceRemovedReason();
				if (FAILED(deviceResult)) return deviceResult;
				if (TranslateResult(result) == RENDER_RESULT_DEVICE_REMOVED) return result;
			}
		}
		if (m_requestRigidLights && m_rigidRanges)
		{
			result = createLitRigidResources();
			if (FAILED(result))
			{
				releaseLitRigidResources();
				const HRESULT deviceResult = m_device->GetDeviceRemovedReason();
				if (FAILED(deviceResult)) return deviceResult;
				if (TranslateResult(result) == RENDER_RESULT_DEVICE_REMOVED) return result;
			}
		}
		result = createShadowResources();
		if (FAILED(result))
		{
			// Keep ordinary draws available if this optional lane is unsupported.
			releaseShadowResources();
			const HRESULT deviceResult = m_device->GetDeviceRemovedReason();
			if (FAILED(deviceResult)) return deviceResult;
			if (TranslateResult(result) == RENDER_RESULT_DEVICE_REMOVED) return result;
		}
	result = m_device->CreatePixelShader(g_LegacyTexturedFixed1PS,
		sizeof(g_LegacyTexturedFixed1PS), 0, &m_texturedFixed1PixelShader);
	if (FAILED(result))
	{
		return result;
	}
	result = m_device->CreatePixelShader(g_LegacyTexturedFixed2PS,
		sizeof(g_LegacyTexturedFixed2PS), 0, &m_texturedFixed2PixelShader);
	if (FAILED(result))
	{
		return result;
	}
	// Optional, created once per device alongside the reference shader.
	result = m_device->CreatePixelShader(g_LegacyModulatePS,
		sizeof(g_LegacyModulatePS), 0, &m_modulationShader);
	if (FAILED(result))
	{
		const HRESULT deviceResult = m_device->GetDeviceRemovedReason();
		if (FAILED(deviceResult)) return deviceResult;
		if (TranslateResult(result) == RENDER_RESULT_DEVICE_REMOVED) return result;
		m_modulationShader = 0;
		result = S_OK;
	}
	struct TerrainPixelShaderBlob
	{
		const void *data;
		size_t byteCount;
	};
	const TerrainPixelShaderBlob terrainPixelShaders[
		TERRAIN_PIXEL_PROGRAM_COUNT] = {
		{ g_LegacyTerrainBasePS, sizeof(g_LegacyTerrainBasePS) },
		{ g_LegacyTerrainNoisePS, sizeof(g_LegacyTerrainNoisePS) },
		{ g_LegacyTerrainNoise2PS, sizeof(g_LegacyTerrainNoise2PS) },
		{ g_LegacyRoadNoise2PS, sizeof(g_LegacyRoadNoise2PS) },
		{ g_LegacyFlatTerrainBase0PS, sizeof(g_LegacyFlatTerrainBase0PS) },
		{ g_LegacyFlatTerrainBasePS, sizeof(g_LegacyFlatTerrainBasePS) },
		{ g_LegacyFlatTerrainNoisePS, sizeof(g_LegacyFlatTerrainNoisePS) },
		{ g_LegacyFlatTerrainNoise2PS, sizeof(g_LegacyFlatTerrainNoise2PS) }
	};
	for (unsigned int programIndex = 0;
		programIndex < TERRAIN_PIXEL_PROGRAM_COUNT; ++programIndex)
	{
		result = m_device->CreatePixelShader(terrainPixelShaders[programIndex].data,
			terrainPixelShaders[programIndex].byteCount, 0,
			&m_terrainPixelShaders[programIndex]);
		if (FAILED(result))
		{
			return result;
		}
	}
	result = m_device->CreatePixelShader(g_LegacyWaterFlatPS,
		sizeof(g_LegacyWaterFlatPS), 0, &m_waterFlatPixelShader);
	if (FAILED(result))
	{
		return result;
	}
	result = m_device->CreatePixelShader(g_LegacyWaterRiverPS,
		sizeof(g_LegacyWaterRiverPS), 0, &m_waterRiverPixelShader);
	if (FAILED(result))
	{
		return result;
	}
	result = m_device->CreateVertexShader(g_LegacySeaWaveVS,
		sizeof(g_LegacySeaWaveVS), 0, &m_seaWaveVertexShader);
	if (FAILED(result))
	{
		return result;
	}
	result = m_device->CreatePixelShader(g_LegacySeaWavePS,
		sizeof(g_LegacySeaWavePS), 0, &m_seaWavePixelShader);
	if (FAILED(result))
	{
		return result;
	}
	const D3D11_INPUT_ELEMENT_DESC seaWaveElements[] = {
		{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
			D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "COLOR", 0, DXGI_FORMAT_B8G8R8A8_UNORM, 0, 12,
			D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 16,
			D3D11_INPUT_PER_VERTEX_DATA, 0 }
	};
	result = m_device->CreateInputLayout(seaWaveElements,
		static_cast<UINT>(sizeof(seaWaveElements) /
			 sizeof(seaWaveElements[0])), g_LegacySeaWaveVS,
		 sizeof(g_LegacySeaWaveVS), &m_seaWaveLayout);
	if (FAILED(result))
	{
		return result;
	}
	result = m_device->CreateVertexShader(g_PresentationColorTransformVS,
		sizeof(g_PresentationColorTransformVS), 0,
		&m_presentationVertexShader);
	if (FAILED(result))
	{
		return result;
	}
	result = m_device->CreatePixelShader(g_PresentationColorTransformPS,
		sizeof(g_PresentationColorTransformPS), 0,
		&m_presentationPixelShader);
	if (FAILED(result))
	{
		return result;
	}
	D3D11_BUFFER_DESC presentationConstantsDescriptor;
	memset(&presentationConstantsDescriptor, 0,
		sizeof(presentationConstantsDescriptor));
	presentationConstantsDescriptor.ByteWidth =
		static_cast<UINT>(sizeof(PresentationColorConstants));
	presentationConstantsDescriptor.Usage = D3D11_USAGE_DYNAMIC;
	presentationConstantsDescriptor.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	presentationConstantsDescriptor.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	result = m_device->CreateBuffer(&presentationConstantsDescriptor, 0,
		&m_presentationConstants);
	if (FAILED(result))
	{
		return result;
	}
	D3D11_SAMPLER_DESC presentationSamplerDescriptor;
	memset(&presentationSamplerDescriptor, 0,
		sizeof(presentationSamplerDescriptor));
	presentationSamplerDescriptor.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
	presentationSamplerDescriptor.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
	presentationSamplerDescriptor.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
	presentationSamplerDescriptor.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	presentationSamplerDescriptor.ComparisonFunc = D3D11_COMPARISON_NEVER;
	presentationSamplerDescriptor.MinLOD = 0.0f;
	presentationSamplerDescriptor.MaxLOD = FLT_MAX;
	result = m_device->CreateSamplerState(&presentationSamplerDescriptor,
		&m_presentationSampler);
	if (FAILED(result))
	{
		return result;
	}
		return S_OK;
	}

	bool tryReuseInstancedConstants(const LegacyLogicalState &state,
		const LegacyVertexLayout &vertexLayout, unsigned int texturePresenceMask,
		bool *originalWorldAdmitted = 0)
	{
		if (originalWorldAdmitted) *originalWorldAdmitted = false;
#if defined(_MSC_VER) && defined(_M_X64)
		// A successful physical publication, not the mathematical memo, certifies eligibility.
		if (!m_instancedReuseLayoutValid || !m_transformConstantsValid ||
			m_transformConstantsChanged ||
			m_transformConstantsOrdinaryRestorePending || !m_pipelineStateValid ||
			!m_pipelineBound || !m_cachedLegacyStateValid ||
			m_cachedLegacyVertexFormat != RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1 ||
			m_cachedLegacyInputLayout != m_instancedReuseInputLayout ||
			!supportsRigidInstancing() || !EqualVertexLayouts(m_instancedReuseLayout, vertexLayout))
			return false;
		const unsigned int controls = detail::ReadNormalMatrixCacheControls() & ~0x3fU;
		if ((controls & 0x1f80U) != 0x1f80U || controls != m_instancedPublicationControls)
			return false;
		const size_t worldOffset = offsetof(LegacyLogicalState, constants) +
			offsetof(LegacyFixedFunctionConstants, world);
		const size_t worldEnd = worldOffset + sizeof(state.constants.world);
		const unsigned char *bytes = reinterpret_cast<const unsigned char *>(&state);
		const unsigned char *cached = reinterpret_cast<const unsigned char *>(&m_cachedLegacyState);
		// This includes every pipeline byte and any padding before the original world.
		if (memcmp(cached, bytes, worldOffset) != 0) return false;
		const bool sameWorld = memcmp(cached + worldOffset,
			&state.constants.world, sizeof(state.constants.world)) == 0;
		if (!sameWorld && !validateOriginalInstancedWorld(state.constants.world)) return false;
		// Local proof permits the regular setter to handle changed live constants/masks.
		if (originalWorldAdmitted) *originalWorldAdmitted = true;
		if (!m_transformConstantsForInstancing ||
			m_cachedLegacyTexturePresenceMask != texturePresenceMask ||
			m_cachedLegacyCubeTextureMask != m_boundCubeTextureMask ||
			m_cachedLegacySignedTextureMask != m_boundSignedTextureMask ||
			memcmp(cached + worldEnd, bytes + worldEnd, sizeof(state) - worldEnd) != 0)
			return false;
		if (!sameWorld)
			memcpy(&m_cachedLegacyState.constants.world, &state.constants.world, sizeof(state.constants.world));
		return true;
#else
		(void)state; (void)vertexLayout; (void)texturePresenceMask;
		return false;
#endif
	}

	static bool useInstancedConstantDomain()
	{
#if defined(_MSC_VER) && defined(_M_X64)
		return (detail::ReadNormalMatrixCacheControls() & 0x1f80U) == 0x1f80U;
#else
		return false;
#endif
	}

	bool validateOriginalInstancedWorld(const RenderMatrix4 &world)
	{
#if defined(_MSC_VER) && defined(_M_X64)
		const unsigned int rawControls = detail::ReadNormalMatrixCacheControls();
		if ((rawControls & 0x1f80U) != 0x1f80U)
		{
			m_originalWorldAdmissionValid = false;
			return false;
		}
		// All MXCSR control bits are keyed; bits0..5 are sticky status, not controls.
		const unsigned int controls = rawControls & ~0x3fU;
		if (m_originalWorldAdmissionValid &&
			m_originalWorldAdmissionControls == controls &&
			memcmp(m_originalWorldAdmissionValues, world.values, sizeof(world.values)) == 0)
			return true;
		m_originalWorldAdmissionValid = false;
		if (!RigidInstancingWorldValid(world)) return false;
		memcpy(m_originalWorldAdmissionValues, world.values, sizeof(world.values));
		m_originalWorldAdmissionControls = controls;
		m_originalWorldAdmissionValid = true;
		return true;
#else
		(void)world;
		m_originalWorldAdmissionValid = false;
		return false;
#endif
	}

	HRESULT updateTransformConstants(const LegacyLogicalState &state,
		unsigned int vertexLayoutFlags, unsigned int texturePresenceMask,
		unsigned int cubeTextureMask, bool instancedConstants = false,
		const InstancedWorldAdmission *admission = 0, bool sameStages = false)
	{
		// A later descriptor lookup can fail even after constants were uploaded.
		// Partial refreshes and failed retries must not authorize blend reuse.
		m_blendPublicationControls = 0;
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
		// A retry can match a physical pack whose logical bind failed.
		// Clear the proof until the matching state is also committed.
		m_stagesPublished = false;
#endif
		bool originalWorldAdmitted = false;
#if defined(_MSC_VER) && defined(_M_X64)
		// A stack-local proof is consumed only for the same immutable owner-call argument.
		// Re-read controls after layout/D3D calls; no ABI-preservation assumption.
		if (instancedConstants && admission && admission->world == &state.constants.world)
		{
			const unsigned int controls = detail::ReadNormalMatrixCacheControls() & ~0x3fU;
			originalWorldAdmitted = (controls & 0x1f80U) == 0x1f80U && controls == admission->controls;
		}
#endif
		if (instancedConstants && (originalWorldAdmitted || useInstancedConstantDomain()))
		{
			if (!originalWorldAdmitted && !validateOriginalInstancedWorld(state.constants.world)) return E_INVALIDARG;
			// RenderMatrix4 constructs identity. No full logical state copy.
			const RenderMatrix4 canonicalWorld;
			return updateTransformConstantsPacked(state, vertexLayoutFlags,
				texturePresenceMask, cubeTextureMask, true, canonicalWorld, sameStages);
		}
		if (instancedConstants) m_originalWorldAdmissionValid = false;
		m_instancedReuseLayoutValid = false;
		// Centralize effective ordinary publication, including an unmasked true request.
		if (m_transformConstantsForInstancing)
			m_transformConstantsOrdinaryRestorePending = true;
		return updateTransformConstantsPacked(state, vertexLayoutFlags,
			texturePresenceMask, cubeTextureMask, false, state.constants.world, sameStages);
	}

	HRESULT updateTransformConstantsPacked(const LegacyLogicalState &state,
		unsigned int vertexLayoutFlags, unsigned int texturePresenceMask,
		unsigned int cubeTextureMask, bool instancedConstants, const RenderMatrix4 &world, bool sameStages)
	{
		rts::frame_timing::Scope packingTiming(rts::frame_timing::RendererConstantPack);
		LegacyTransformConstants shaderConstants;
#if defined(_MSC_VER) && defined(_M_X64)
		detail::NormalMatrixSubgroupCache::Entry pendingWorldNormal;
		detail::NormalMatrixSubgroupCache::Entry pendingWorldViewNormal;
		unsigned int normalControls = 0;
#endif
		if (instancedConstants)
		{
#if defined(_MSC_VER) && defined(_M_X64)
			normalControls = detail::ReadNormalMatrixCacheControls();
#endif
			// These five globals are replaced by instance records in the admitted VS,
			// and are unused by the admitted fixed-function PS. View stays live below.
			for (unsigned int component = 0; component < 16; ++component)
			{
				shaderConstants.worldView[component] = world.values[component];
				shaderConstants.worldViewProjection[component] = world.values[component];
			}
			for (unsigned int component = 0; component < 12; ++component)
			{
				const float value = component == 0 || component == 5 || component == 10 ? 1.0f : 0.0f;
				shaderConstants.worldNormalMatrix[component] = value;
				shaderConstants.worldViewNormalMatrix[component] = value;
			}
		}
		else
		{
		RenderMatrix4 worldViewMatrix;
		MultiplyMatrices(world.values, state.constants.view.values,
			worldViewMatrix.values);
		for (unsigned int component = 0; component < 16; ++component)
		{
			shaderConstants.worldView[component] = worldViewMatrix.values[component];
		}
		MultiplyMatrices(worldViewMatrix.values,
			state.constants.projection.values,
			shaderConstants.worldViewProjection);
		// Invert once while publishing the logical state.  The vertex shader only
		// multiplies by these matrices; it must not perform a cofactor/determinant
		// calculation for every vertex.
#if defined(_MSC_VER) && defined(_M_X64)
		normalControls = detail::ReadNormalMatrixCacheControls();
		m_ordinaryPackControls = normalControls & ~0x3fU;
		m_worldNormalCache.stage(world,
			shaderConstants.worldNormalMatrix, pendingWorldNormal, normalControls);
		m_worldViewNormalCache.stage(worldViewMatrix,
			shaderConstants.worldViewNormalMatrix, pendingWorldViewNormal, normalControls);
#else
		BuildLegacyInverseTransposeNormalMatrix(world,
			shaderConstants.worldNormalMatrix);
		BuildLegacyInverseTransposeNormalMatrix(worldViewMatrix,
			shaderConstants.worldViewNormalMatrix);
#endif
		}
		// The legacy shader has three distinct fog equations.  The scale-fragment
		// variant deliberately sets the fixed-function fog color to black so that
		// the visibility factor multiplies the fragment instead of blending it
		// toward the scene fog color.  Keeping the configured fog color here makes
		// D3D11 output visibly different from the legacy FOG_SCALE_FRAGMENT path.
		const RenderFloat4 fogColor = state.pipeline.fogMode == RENDER_FOG_WHITE ?
			RenderFloat4(1.0f, 1.0f, 1.0f, 1.0f) :
			(state.pipeline.fogMode == RENDER_FOG_SCALE_FRAGMENT ?
				RenderFloat4(0.0f, 0.0f, 0.0f, 0.0f) : state.constants.fog.color);
		shaderConstants.fogColor[0] = fogColor.x;
		shaderConstants.fogColor[1] = fogColor.y;
		shaderConstants.fogColor[2] = fogColor.z;
		shaderConstants.fogColor[3] = fogColor.w;
		shaderConstants.fogParameters[0] = state.constants.fog.start;
		shaderConstants.fogParameters[1] = state.constants.fog.end;
		shaderConstants.fogParameters[2] = state.constants.fog.density;
		shaderConstants.fogParameters[3] = state.constants.fog.enabled ?
			static_cast<float>(state.pipeline.fogMode) : 0.0f;
		shaderConstants.alphaTestParameters[0] =
			state.pipeline.alphaTestEnable ? 1U : 0U;
		shaderConstants.alphaTestParameters[1] =
			static_cast<unsigned int>(state.pipeline.alphaFunction);
		shaderConstants.alphaTestParameters[2] =
			state.pipeline.alphaReference > 255 ? 255 :
			state.pipeline.alphaReference;
		shaderConstants.alphaTestParameters[3] = 0;
		shaderConstants.fogStateParameters[0] =
			state.pipeline.rangeFogEnable ? 1U : 0U;
		shaderConstants.fogStateParameters[1] = 0;
		shaderConstants.fogStateParameters[2] = 0;
		shaderConstants.fogStateParameters[3] = 0;
		if (sameStages)
		{
			// No device call occurs between acceptance and this local copy.
			// Texture factors and all independently mutable inputs stay live.
			constexpr size_t first = offsetof(LegacyTransformConstants, textureColorParameters);
			constexpr size_t bytes = offsetof(LegacyTransformConstants, textureFactor) - first;
			static_assert(bytes == 5 * LEGACY_TEXTURE_STAGE_COUNT * 16, "five complete texture-stage arrays");
			memcpy(reinterpret_cast<unsigned char *>(&shaderConstants) + first,
				reinterpret_cast<const unsigned char *>(&m_lastTransformConstants) + first, bytes);
		}
		else
		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
		{
			const LegacyTextureStageState &textureStage =
				state.pipeline.textureStages[stage];
			shaderConstants.textureColorParameters[stage][0] =
				static_cast<unsigned int>(textureStage.colorOperation);
			shaderConstants.textureColorParameters[stage][1] =
				static_cast<unsigned int>(textureStage.colorArgument0);
			shaderConstants.textureColorParameters[stage][2] =
				static_cast<unsigned int>(textureStage.colorArgument1);
			shaderConstants.textureColorParameters[stage][3] =
				static_cast<unsigned int>(textureStage.colorArgument2);
			shaderConstants.textureAlphaParameters[stage][0] =
				static_cast<unsigned int>(textureStage.alphaOperation);
			shaderConstants.textureAlphaParameters[stage][1] =
				static_cast<unsigned int>(textureStage.alphaArgument0);
			shaderConstants.textureAlphaParameters[stage][2] =
				static_cast<unsigned int>(textureStage.alphaArgument1);
			shaderConstants.textureAlphaParameters[stage][3] =
				static_cast<unsigned int>(textureStage.alphaArgument2);
#if defined(_M_X64) && !defined(_M_ARM64EC)
			// The twelve adjacent bools are already in shader bit order.
			// Compare bytes with zero. Discard the final four lanes, which
			// belong to resultArgument and are packed separately below.
			constexpr size_t flags = offsetof(LegacyTextureStageState, colorArgument0Complement);
			static_assert(sizeof(bool) == 1 &&
				offsetof(LegacyTextureStageState, alphaArgument0Complement) == flags + 6 &&
				offsetof(LegacyTextureStageState, alphaArgument2AlphaReplicate) == flags + 11 &&
				offsetof(LegacyTextureStageState, resultArgument) == flags + 12 &&
				sizeof(textureStage.resultArgument) == 4, "contiguous texture argument flags");
			__m128i bytes;
			memcpy(&bytes, reinterpret_cast<const unsigned char *>(&textureStage) + flags, sizeof(bytes));
			const unsigned modifiers = ~static_cast<unsigned>(
				_mm_movemask_epi8(_mm_cmpeq_epi8(bytes, _mm_setzero_si128())));
			shaderConstants.textureModifierParameters[stage][0] = modifiers & 63u;
			shaderConstants.textureModifierParameters[stage][1] = (modifiers >> 6) & 63u;
#else
			shaderConstants.textureModifierParameters[stage][0] =
				(static_cast<unsigned int>(textureStage.colorArgument0Complement) << 0) |
				(static_cast<unsigned int>(textureStage.colorArgument0AlphaReplicate) << 1) |
				(static_cast<unsigned int>(textureStage.colorArgument1Complement) << 2) |
				(static_cast<unsigned int>(textureStage.colorArgument1AlphaReplicate) << 3) |
				(static_cast<unsigned int>(textureStage.colorArgument2Complement) << 4) |
				(static_cast<unsigned int>(textureStage.colorArgument2AlphaReplicate) << 5);
			shaderConstants.textureModifierParameters[stage][1] =
				(static_cast<unsigned int>(textureStage.alphaArgument0Complement) << 0) |
				(static_cast<unsigned int>(textureStage.alphaArgument0AlphaReplicate) << 1) |
				(static_cast<unsigned int>(textureStage.alphaArgument1Complement) << 2) |
				(static_cast<unsigned int>(textureStage.alphaArgument1AlphaReplicate) << 3) |
				(static_cast<unsigned int>(textureStage.alphaArgument2Complement) << 4) |
				(static_cast<unsigned int>(textureStage.alphaArgument2AlphaReplicate) << 5);
#endif
			shaderConstants.textureModifierParameters[stage][2] =
				(textureStage.textureCoordinateIndex & 7U) |
				(textureStage.resultArgument == RENDER_TEXTURE_ARG_TEMP ? 0x100U : 0U);
			shaderConstants.textureModifierParameters[stage][3] =
				(textureStage.projectedCoordinates ? 1U : 0U) |
				(textureStage.cameraSpacePosition ? 2U : 0U) |
				(textureStage.textureTransformEnable ? 4U : 0U) |
				(textureStage.cameraSpaceNormal ? 8U : 0U) |
				(textureStage.cameraSpaceReflectionVector ? 16U : 0U) |
				((textureStage.textureTransformCount & 7U) << 5);
			shaderConstants.textureBumpParameters0[stage][0] =
				textureStage.bumpEnvironmentMatrix00;
			shaderConstants.textureBumpParameters0[stage][1] =
				textureStage.bumpEnvironmentMatrix01;
			shaderConstants.textureBumpParameters0[stage][2] =
				textureStage.bumpEnvironmentMatrix10;
			shaderConstants.textureBumpParameters0[stage][3] =
				textureStage.bumpEnvironmentMatrix11;
			shaderConstants.textureBumpParameters1[stage][0] =
				textureStage.bumpEnvironmentLuminanceScale;
			shaderConstants.textureBumpParameters1[stage][1] =
				textureStage.bumpEnvironmentLuminanceOffset;
			shaderConstants.textureBumpParameters1[stage][2] = 0.0f;
			shaderConstants.textureBumpParameters1[stage][3] = 0.0f;
		}
		static_assert(offsetof(RenderMatrix4, values) == 0 &&
			sizeof(state.constants.textureTransforms) == sizeof(shaderConstants.textureTransforms),
			"contiguous texture matrices");
		memcpy(shaderConstants.textureTransforms, state.constants.textureTransforms,
			sizeof(shaderConstants.textureTransforms));
		const unsigned int textureFactor = state.pipeline.textureFactor;
		shaderConstants.textureFactor[0] =
			static_cast<float>((textureFactor >> 16) & 0xffU) / 255.0f;
		shaderConstants.textureFactor[1] =
			static_cast<float>((textureFactor >> 8) & 0xffU) / 255.0f;
		shaderConstants.textureFactor[2] =
			static_cast<float>(textureFactor & 0xffU) / 255.0f;
		shaderConstants.textureFactor[3] =
			static_cast<float>((textureFactor >> 24) & 0xffU) / 255.0f;
		for (unsigned int component = 0; component < 16; ++component)
		{
			shaderConstants.world[component] = world.values[component];
			shaderConstants.view[component] = state.constants.view.values[component];
		}
		shaderConstants.materialDiffuse[0] = state.constants.material.diffuse.x;
		shaderConstants.materialDiffuse[1] = state.constants.material.diffuse.y;
		shaderConstants.materialDiffuse[2] = state.constants.material.diffuse.z;
		shaderConstants.materialDiffuse[3] = state.constants.material.diffuse.w;
		shaderConstants.materialAmbient[0] = state.constants.material.ambient.x;
		shaderConstants.materialAmbient[1] = state.constants.material.ambient.y;
		shaderConstants.materialAmbient[2] = state.constants.material.ambient.z;
		shaderConstants.materialAmbient[3] = state.constants.material.ambient.w;
		shaderConstants.materialSpecular[0] = state.constants.material.specular.x;
		shaderConstants.materialSpecular[1] = state.constants.material.specular.y;
		shaderConstants.materialSpecular[2] = state.constants.material.specular.z;
		shaderConstants.materialSpecular[3] = state.constants.material.specular.w;
		shaderConstants.materialEmissive[0] = state.constants.material.emissive.x;
		shaderConstants.materialEmissive[1] = state.constants.material.emissive.y;
		shaderConstants.materialEmissive[2] = state.constants.material.emissive.z;
		shaderConstants.materialEmissive[3] = state.constants.material.emissive.w;
		shaderConstants.materialSpecularPower[0] =
			state.constants.material.specularPower;
		shaderConstants.materialSpecularPower[1] = 0.0f;
		shaderConstants.materialSpecularPower[2] = 0.0f;
		shaderConstants.materialSpecularPower[3] = 0.0f;
		PackLegacyLighting(shaderConstants.lighting, state.constants.globalAmbient,
			state.constants.lights);
		shaderConstants.lightingParameters[0] =
			state.pipeline.lightingEnable ? 1U : 0U;
		shaderConstants.lightingParameters[1] =
			state.pipeline.normalizeNormals ? 1U : 0U;
		shaderConstants.lightingParameters[2] =
			static_cast<unsigned int>(state.pipeline.pixelProgram);
		shaderConstants.lightingParameters[3] = texturePresenceMask & 0xffU;
		shaderConstants.lightingParameters[3] |=
			(cubeTextureMask & 0xffU) << 8;
		shaderConstants.lightingParameters[3] |=
			(m_boundSignedTextureMask & 0xffU) << 16;
		shaderConstants.vertexLayoutParameters[0] =
			(vertexLayoutFlags & 1U) != 0 ? 1U : 0U;
		shaderConstants.vertexLayoutParameters[1] =
			(vertexLayoutFlags & 2U) != 0 ? 1U : 0U;
		shaderConstants.vertexLayoutParameters[2] =
			(vertexLayoutFlags & 4U) != 0 ? 1U : 0U;
		shaderConstants.vertexLayoutParameters[3] = vertexLayoutFlags >> 8;
		shaderConstants.vertexLayoutParameters[3] |=
			(vertexLayoutFlags & LEGACY_VERTEX_LAYOUT_PRETRANSFORMED) != 0 ?
				0x80000000U : 0U;
		shaderConstants.viewportParameters[0] = m_viewportX;
		shaderConstants.viewportParameters[1] = m_viewportY;
		shaderConstants.viewportParameters[2] = m_viewportWidth;
		shaderConstants.viewportParameters[3] = m_viewportHeight;
		shaderConstants.programParameters[0] =
			static_cast<unsigned int>(state.pipeline.vertexProgram);
		shaderConstants.programParameters[1] =
			state.pipeline.secondaryGradientEnable ? 1U : 0U;
		// Keep the four D3DMCS selectors in the existing spare program words.
		// Two bits are sufficient for MATERIAL/COLOR1/COLOR2 and leaving the
		// unused values rejected above prevents an accidental HLSL fallback.
		shaderConstants.programParameters[2] =
			static_cast<unsigned int>(state.pipeline.ambientMaterialSource) |
			(static_cast<unsigned int>(state.pipeline.diffuseMaterialSource) << 2) |
			(static_cast<unsigned int>(state.pipeline.emissiveMaterialSource) << 4);
		shaderConstants.programParameters[3] =
			static_cast<unsigned int>(state.pipeline.specularMaterialSource);
		// Preserve the full float representations, including signed zero and NaN payloads.
		static_assert(sizeof(RenderFloat4) == 4 * sizeof(float) &&
			offsetof(RenderFloat4, x) == 0 && offsetof(RenderFloat4, y) == sizeof(float) &&
			offsetof(RenderFloat4, z) == 2 * sizeof(float) && offsetof(RenderFloat4, w) == 3 * sizeof(float) &&
			sizeof(state.constants.vertexShaderConstants) == sizeof(shaderConstants.vertexShaderConstants) &&
			sizeof(state.constants.pixelShaderConstants) == sizeof(shaderConstants.pixelShaderConstants) &&
			sizeof(state.constants.clipPlanes) == sizeof(shaderConstants.clipPlanes), "packed float4 arrays");
		memcpy(shaderConstants.vertexShaderConstants, state.constants.vertexShaderConstants,
			sizeof(shaderConstants.vertexShaderConstants));
		memcpy(shaderConstants.pixelShaderConstants, state.constants.pixelShaderConstants,
			sizeof(shaderConstants.pixelShaderConstants));
		memcpy(shaderConstants.clipPlanes, state.constants.clipPlanes, sizeof(shaderConstants.clipPlanes));
		shaderConstants.clipPlaneParameters[0] =
			state.pipeline.clipPlaneEnableMask;
		shaderConstants.clipPlaneParameters[1] = 0;
		shaderConstants.clipPlaneParameters[2] = 0;
		shaderConstants.clipPlaneParameters[3] = 0;
		if (m_transformConstantsValid &&
			m_transformConstantsForInstancing == instancedConstants && memcmp(&m_lastTransformConstants,
			&shaderConstants, sizeof(shaderConstants)) == 0)
		{
			m_transformConstantsChanged = false;
			if (!instancedConstants) m_transformConstantsOrdinaryRestorePending = false;
#if defined(_MSC_VER) && defined(_M_X64)
			if (instancedConstants) m_instancedPublicationControls = normalControls & ~0x3fU;
			else
			{
			m_worldNormalCache.commit(pendingWorldNormal);
			m_worldViewNormalCache.commit(pendingWorldViewNormal);
			}
#endif
			return S_OK;
		}
		packingTiming.finish();
		rts::frame_timing::Scope uploadTiming(rts::frame_timing::RendererConstantUpload);
		const bool arena = m_transformArena != 0 && m_context1 != 0;
		const detail::TransformConstantArenaPolicy::Range range =
			m_transformArenaPolicy.reserve();
		ID3D11Buffer *constantBuffer = arena ? m_transformArena :
			m_transformConstants[m_transformConstantCursor];
		if (!arena)
			m_transformConstantCursor = (m_transformConstantCursor + 1) %
				TRANSFORM_CONSTANT_BUFFER_COUNT;
		D3D11_MAPPED_SUBRESOURCE mapped;
		const HRESULT result = m_context->Map(constantBuffer, 0,
			arena && !range.discard ? D3D11_MAP_WRITE_NO_OVERWRITE :
				D3D11_MAP_WRITE_DISCARD, 0, &mapped);
		if (FAILED(result))
		{
			m_transformConstantsValid = false;
		m_transformConstantsForInstancing = false;
		m_instancedReuseLayoutValid = false;
		m_originalWorldAdmissionValid = false;
			m_transformConstantsChanged = true;
			return result;
		}
		if (mapped.pData == 0)
		{
			m_context->Unmap(constantBuffer, 0);
			m_transformConstantsValid = false;
		m_transformConstantsForInstancing = false;
		m_instancedReuseLayoutValid = false;
		m_originalWorldAdmissionValid = false;
			m_transformConstantsChanged = true;
			return E_FAIL;
		}
		if (arena)
			detail::TransformConstantArenaPolicy::WriteSlice(
				static_cast<unsigned char *>(mapped.pData) + range.byteOffset,
				&shaderConstants);
		else
			memcpy(mapped.pData, &shaderConstants, sizeof(shaderConstants));
		m_context->Unmap(constantBuffer, 0);
		if (arena)
		{
			m_context1->VSSetConstantBuffers1(0, 1, &constantBuffer,
				&range.firstConstant, &range.constantCount);
			m_context1->PSSetConstantBuffers1(0, 1, &constantBuffer,
				&range.firstConstant, &range.constantCount);
			if (!m_transformArenaPolicy.commit(range))
			{
				// The published slice cannot be reused with NO_OVERWRITE on retry.
				m_transformArenaPolicy.reset();
				m_transformConstantsValid = false;
		m_transformConstantsForInstancing = false;
		m_instancedReuseLayoutValid = false;
		m_originalWorldAdmissionValid = false;
				m_transformConstantsChanged = true;
				return E_FAIL;
			}
		}
		else
		{
			m_context->VSSetConstantBuffers(0, 1, &constantBuffer);
			m_context->PSSetConstantBuffers(0, 1, &constantBuffer);
		}
		m_lastTransformConstants = shaderConstants;
		m_transformConstantsForInstancing = instancedConstants;
		if (!instancedConstants) m_transformConstantsOrdinaryRestorePending = false;
		m_transformConstantsValid = true;
		m_transformConstantsChanged = true;
#if defined(_MSC_VER) && defined(_M_X64)
		if (instancedConstants) m_instancedPublicationControls = normalControls & ~0x3fU;
		else
		{
		m_worldNormalCache.commit(pendingWorldNormal);
		m_worldViewNormalCache.commit(pendingWorldViewNormal);
		}
#endif
		return S_OK;
	}

	void releaseNativeSlot(ResourceSlot &slot)
	{
		if (slot.depthStencil != 0)
		{
			slot.depthStencil->Release();
			slot.depthStencil = 0;
		}
		if (slot.renderTarget != 0)
		{
			slot.renderTarget->Release();
			slot.renderTarget = 0;
		}
		if (slot.view != 0)
		{
			slot.view->Release();
			slot.view = 0;
		}
		if (slot.resource != 0)
		{
			slot.resource->Release();
			slot.resource = 0;
		}
	}

	HRESULT recreateBuffer(ResourceSlot &slot)
	{
		const BufferDescriptor &descriptor = slot.bufferDescriptor;
		const bool immutable = descriptor.usage == RENDER_USAGE_IMMUTABLE;
		if ((immutable && slot.immutableBufferRecoverySource.size() !=
			descriptor.byteCount) ||
			(!immutable && !slot.immutableBufferRecoverySource.empty()))
		{
			return E_FAIL;
		}
		D3D11_BUFFER_DESC nativeDescriptor;
		memset(&nativeDescriptor, 0, sizeof(nativeDescriptor));
		nativeDescriptor.ByteWidth = static_cast<UINT>(descriptor.byteCount);
		if ((descriptor.binding & RENDER_BUFFER_VERTEX) != 0)
		{
			nativeDescriptor.BindFlags |= D3D11_BIND_VERTEX_BUFFER;
		}
		if ((descriptor.binding & RENDER_BUFFER_INDEX) != 0)
		{
			nativeDescriptor.BindFlags |= D3D11_BIND_INDEX_BUFFER;
		}
		if ((descriptor.binding & RENDER_BUFFER_CONSTANT) != 0)
		{
			nativeDescriptor.BindFlags |= D3D11_BIND_CONSTANT_BUFFER;
		}
		setNativeUsage(descriptor.usage, &nativeDescriptor.Usage,
			&nativeDescriptor.CPUAccessFlags);
		D3D11_SUBRESOURCE_DATA initialData;
		memset(&initialData, 0, sizeof(initialData));
		initialData.pSysMem = immutable ?
			&slot.immutableBufferRecoverySource[0] : 0;
		return m_device->CreateBuffer(&nativeDescriptor,
			initialData.pSysMem == 0 ? 0 : &initialData,
			reinterpret_cast<ID3D11Buffer **>(&slot.resource));
	}

	HRESULT recreateTexture(ResourceSlot &slot)
	{
		RenderResult injectedResult = RENDER_RESULT_OK;
		if (consumeResourceFault(RENDER_RESOURCE_FAULT_TEXTURE_RECOVERY,
			&injectedResult))
		{
			return TranslateInjectedFault(injectedResult);
		}
		const TextureDescriptor &descriptor = slot.textureDescriptor;
		if ((descriptor.dimension != RENDER_TEXTURE_2D &&
			descriptor.dimension != RENDER_TEXTURE_CUBE) ||
			(descriptor.dimension == RENDER_TEXTURE_2D &&
				descriptor.arrayCount != 1) ||
			(descriptor.dimension == RENDER_TEXTURE_CUBE &&
				(descriptor.width != descriptor.height ||
				descriptor.arrayCount != 6 ||
				(descriptor.binding & (RENDER_TEXTURE_RENDER_TARGET |
					RENDER_TEXTURE_DEPTH_STENCIL)) != 0)))
		{
			return E_INVALIDARG;
		}
		const DXGI_FORMAT format = TranslateFormat(descriptor.format);
		D3D11_TEXTURE2D_DESC nativeDescriptor;
		memset(&nativeDescriptor, 0, sizeof(nativeDescriptor));
		nativeDescriptor.Width = descriptor.width;
		nativeDescriptor.Height = descriptor.height;
		nativeDescriptor.MipLevels = descriptor.mipCount;
		nativeDescriptor.ArraySize = descriptor.arrayCount;
		nativeDescriptor.Format = format;
		nativeDescriptor.SampleDesc.Count = 1;
		if (descriptor.dimension == RENDER_TEXTURE_CUBE)
		{
			nativeDescriptor.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
		}
		if ((descriptor.binding & RENDER_TEXTURE_SHADER_RESOURCE) != 0)
		{
			nativeDescriptor.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
		}
		if ((descriptor.binding & RENDER_TEXTURE_RENDER_TARGET) != 0)
		{
			nativeDescriptor.BindFlags |= D3D11_BIND_RENDER_TARGET;
		}
		if ((descriptor.binding & RENDER_TEXTURE_DEPTH_STENCIL) != 0)
		{
			nativeDescriptor.BindFlags |= D3D11_BIND_DEPTH_STENCIL;
		}
		setNativeUsage(descriptor.usage, &nativeDescriptor.Usage,
			&nativeDescriptor.CPUAccessFlags);
		std::vector<D3D11_SUBRESOURCE_DATA> initialData;
		if (!slot.gpuAuthoritative && !slot.subresourceOffsets.empty())
		{
			try
			{
				initialData.resize(slot.subresourceOffsets.size());
			}
			catch (...)
			{
				return E_OUTOFMEMORY;
			}
			for (unsigned int i = 0; i < initialData.size(); ++i)
			{
				initialData[i].pSysMem = &slot.shadow[slot.subresourceOffsets[i]];
				initialData[i].SysMemPitch =
					static_cast<UINT>(slot.subresourceRowPitches[i]);
				initialData[i].SysMemSlicePitch =
					static_cast<UINT>(slot.subresourceSlicePitches[i]);
			}
		}
		ID3D11Texture2D *nativeTexture = 0;
		HRESULT result = m_device->CreateTexture2D(&nativeDescriptor,
			initialData.empty() ? 0 : &initialData[0], &nativeTexture);
		if (FAILED(result))
		{
			return result;
		}
		slot.resource = nativeTexture;
		if ((descriptor.binding & RENDER_TEXTURE_SHADER_RESOURCE) != 0)
		{
			D3D11_SHADER_RESOURCE_VIEW_DESC viewDescriptor;
			D3D11_SHADER_RESOURCE_VIEW_DESC *viewDescriptorPointer = 0;
			if (descriptor.dimension == RENDER_TEXTURE_CUBE)
			{
				memset(&viewDescriptor, 0, sizeof(viewDescriptor));
				viewDescriptor.Format = format;
				if (descriptor.arrayCount == 6)
				{
					viewDescriptor.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
					viewDescriptor.TextureCube.MostDetailedMip = 0;
					viewDescriptor.TextureCube.MipLevels = descriptor.mipCount;
				}
				else
				{
					viewDescriptor.ViewDimension =
						D3D11_SRV_DIMENSION_TEXTURECUBEARRAY;
					viewDescriptor.TextureCubeArray.MostDetailedMip = 0;
					viewDescriptor.TextureCubeArray.MipLevels = descriptor.mipCount;
					viewDescriptor.TextureCubeArray.First2DArrayFace = 0;
					viewDescriptor.TextureCubeArray.NumCubes =
						descriptor.arrayCount / 6;
				}
				viewDescriptorPointer = &viewDescriptor;
			}
			result = m_device->CreateShaderResourceView(nativeTexture,
				viewDescriptorPointer, &slot.view);
		}
		if (SUCCEEDED(result) &&
			(descriptor.binding & RENDER_TEXTURE_RENDER_TARGET) != 0)
		{
			result = m_device->CreateRenderTargetView(nativeTexture, 0,
				&slot.renderTarget);
		}
		if (SUCCEEDED(result) &&
			(descriptor.binding & RENDER_TEXTURE_DEPTH_STENCIL) != 0)
		{
			result = m_device->CreateDepthStencilView(nativeTexture, 0,
				&slot.depthStencil);
		}
		if (SUCCEEDED(result) && slot.gpuAuthoritative && m_context != 0)
		{
			// GPU-authoritative render targets have no valid CPU recovery image.
			// Start the replacement from a known value so a producer that has not
			// rendered yet cannot expose undefined memory after recovery.
			const float clearColor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
			if (slot.renderTarget != 0)
			{
				m_context->ClearRenderTargetView(slot.renderTarget, clearColor);
			}
			if (slot.depthStencil != 0)
			{
				m_context->ClearDepthStencilView(slot.depthStencil,
					D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
			}
		}
		if (FAILED(result))
		{
			releaseNativeSlot(slot);
		}
		return result;
	}

	HRESULT createBackBufferTargets(unsigned int width, unsigned int height)
	{
		if ((!m_offscreenBenchmark && m_swapChain == 0) || width == 0 || height == 0)
		{
			return E_INVALIDARG;
		}
		ID3D11Texture2D *backBuffer = 0;
		HRESULT result;
		if (m_offscreenBenchmark)
		{
			D3D11_TEXTURE2D_DESC descriptor = {};
			descriptor.Width = width;
			descriptor.Height = height;
			descriptor.MipLevels = 1;
			descriptor.ArraySize = 1;
			descriptor.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			descriptor.SampleDesc.Count = 1;
			descriptor.Usage = D3D11_USAGE_DEFAULT;
			descriptor.BindFlags = D3D11_BIND_RENDER_TARGET;
			result = m_device->CreateTexture2D(&descriptor, 0, &backBuffer);
		}
		else
		{
			result = m_swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D),
				reinterpret_cast<void **>(&backBuffer));
		}
		if (SUCCEEDED(result))
		{
			result = m_device->CreateRenderTargetView(backBuffer, 0,
				&m_renderTarget);
			if (SUCCEEDED(result))
			{
				backBuffer->AddRef();
				m_renderTargetResource = backBuffer;
			}
		}
		if (backBuffer != 0)
		{
			backBuffer->Release();
		}
		if (FAILED(result))
		{
			return result;
		}
		m_multisampleCount = 1;

		D3D11_TEXTURE2D_DESC depthDescriptor;
		memset(&depthDescriptor, 0, sizeof(depthDescriptor));
		depthDescriptor.Width = width;
		depthDescriptor.Height = height;
		depthDescriptor.MipLevels = 1;
		depthDescriptor.ArraySize = 1;
		depthDescriptor.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
		depthDescriptor.SampleDesc.Count = 1;
		depthDescriptor.Usage = D3D11_USAGE_DEFAULT;
		depthDescriptor.BindFlags = D3D11_BIND_DEPTH_STENCIL;
		result = m_device->CreateTexture2D(&depthDescriptor, 0, &m_depthTexture);
		if (SUCCEEDED(result))
		{
			result = m_device->CreateDepthStencilView(m_depthTexture, 0,
				&m_depthStencil);
		}
		unsigned int requestedMultisampleCount = m_parameters.multisampleCount;
		if (requestedMultisampleCount != 2 && requestedMultisampleCount != 4 &&
			requestedMultisampleCount != 8)
		{
			requestedMultisampleCount = 1;
		}
		for (unsigned int sampleCount = requestedMultisampleCount;
			SUCCEEDED(result) && sampleCount >= 2;
			sampleCount = m_offscreenBenchmark ? 0 : sampleCount / 2)
		{
			UINT colorQualityLevels = 0;
			UINT depthQualityLevels = 0;
			HRESULT colorQualityResult = m_device->CheckMultisampleQualityLevels(
				DXGI_FORMAT_B8G8R8A8_UNORM, sampleCount, &colorQualityLevels);
			HRESULT depthQualityResult = m_device->CheckMultisampleQualityLevels(
				DXGI_FORMAT_D24_UNORM_S8_UINT, sampleCount, &depthQualityLevels);
			if (FAILED(colorQualityResult) || FAILED(depthQualityResult))
			{
				const HRESULT deviceResult = m_device->GetDeviceRemovedReason();
				if (FAILED(deviceResult))
				{
					result = deviceResult;
					break;
				}
				continue;
			}
			const UINT commonQualityLevels = colorQualityLevels < depthQualityLevels ?
				colorQualityLevels : depthQualityLevels;
			if (commonQualityLevels == 0)
				continue;

			D3D11_TEXTURE2D_DESC colorDescriptor;
			memset(&colorDescriptor, 0, sizeof(colorDescriptor));
			colorDescriptor.Width = width;
			colorDescriptor.Height = height;
			colorDescriptor.MipLevels = 1;
			colorDescriptor.ArraySize = 1;
			colorDescriptor.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			colorDescriptor.SampleDesc.Count = sampleCount;
			colorDescriptor.SampleDesc.Quality = commonQualityLevels - 1;
			colorDescriptor.Usage = D3D11_USAGE_DEFAULT;
			colorDescriptor.BindFlags = D3D11_BIND_RENDER_TARGET;
			HRESULT multisampleResult = m_device->CreateTexture2D(&colorDescriptor,
				0, &m_multisampleColorTexture);
			if (SUCCEEDED(multisampleResult))
			{
				multisampleResult = m_device->CreateRenderTargetView(
					m_multisampleColorTexture, 0, &m_multisampleRenderTarget);
			}
			D3D11_TEXTURE2D_DESC multisampleDepthDescriptor = depthDescriptor;
			multisampleDepthDescriptor.SampleDesc = colorDescriptor.SampleDesc;
			if (SUCCEEDED(multisampleResult))
			{
				multisampleResult = m_device->CreateTexture2D(
					&multisampleDepthDescriptor, 0, &m_multisampleDepthTexture);
			}
			if (SUCCEEDED(multisampleResult))
			{
				multisampleResult = m_device->CreateDepthStencilView(
					m_multisampleDepthTexture, 0, &m_multisampleDepthStencil);
			}
			if (SUCCEEDED(multisampleResult))
			{
				m_multisampleCount = sampleCount;
				break;
			}
			if (m_multisampleDepthStencil != 0)
			{
				m_multisampleDepthStencil->Release();
				m_multisampleDepthStencil = 0;
			}
			if (m_multisampleDepthTexture != 0)
			{
				m_multisampleDepthTexture->Release();
				m_multisampleDepthTexture = 0;
			}
			if (m_multisampleRenderTarget != 0)
			{
				m_multisampleRenderTarget->Release();
				m_multisampleRenderTarget = 0;
			}
			if (m_multisampleColorTexture != 0)
			{
				m_multisampleColorTexture->Release();
				m_multisampleColorTexture = 0;
			}
			const HRESULT deviceResult = m_device->GetDeviceRemovedReason();
			if (FAILED(deviceResult))
			{
				result = deviceResult;
				break;
			}
			if (m_offscreenBenchmark)
				result = multisampleResult;
		}
		if (m_offscreenBenchmark && SUCCEEDED(result) &&
			m_multisampleCount != requestedMultisampleCount)
			result = DXGI_ERROR_UNSUPPORTED;
		if (FAILED(result))
		{
			releaseBackBufferTargets();
		}
		else
		{
			// The legacy API publishes a full-back-buffer viewport when a device or reset
			// completes. Mirror that default here because the legacy state cache
			// may suppress its first SetViewport call after this backend starts.
			bindDefaultViewport(width, height);
		}
		return result;
	}

	void releaseBackBufferTargets()
	{
		releasePresentationResources();
		m_activeRenderTarget = 0;
		m_activeDepthStencil = 0;
		m_activeColorResource = 0;
		m_activeDepthResource = 0;
		m_renderTargetsBound = false;
		m_viewportBound = false;
		if (m_depthStencil != 0)
		{
			m_depthStencil->Release();
			m_depthStencil = 0;
		}
		if (m_depthTexture != 0)
		{
			m_depthTexture->Release();
			m_depthTexture = 0;
		}
		if (m_multisampleDepthStencil != 0)
		{
			m_multisampleDepthStencil->Release();
			m_multisampleDepthStencil = 0;
		}
		if (m_multisampleDepthTexture != 0)
		{
			m_multisampleDepthTexture->Release();
			m_multisampleDepthTexture = 0;
		}
		if (m_multisampleRenderTarget != 0)
		{
			m_multisampleRenderTarget->Release();
			m_multisampleRenderTarget = 0;
		}
		if (m_multisampleColorTexture != 0)
		{
			m_multisampleColorTexture->Release();
			m_multisampleColorTexture = 0;
		}
		if (m_renderTarget != 0)
		{
			m_renderTarget->Release();
			m_renderTarget = 0;
		}
		if (m_renderTargetResource != 0)
		{
			m_renderTargetResource->Release();
			m_renderTargetResource = 0;
		}
		m_multisampleCount = 1;
	}

	unsigned int nextStateUseSerial()
	{
		++m_stateUseSerial;
		if (m_stateUseSerial == 0)
		{
			// Keep the ordering deterministic across the (very long) serial
			// lifetime. Existing entries become older than the first post-wrap
			// access without requiring a signed comparison.
			m_stateUseSerial = 1;
			for (unsigned int index = 0; index < m_blendStates.size(); ++index)
			{
				m_blendStates[index].lastUsedSerial = 0;
			}
			for (unsigned int index = 0; index < m_depthStates.size(); ++index)
			{
				m_depthStates[index].lastUsedSerial = 0;
			}
			for (unsigned int index = 0; index < m_rasterizerStates.size(); ++index)
			{
				m_rasterizerStates[index].lastUsedSerial = 0;
			}
			for (unsigned int index = 0; index < m_samplerStates.size(); ++index)
			{
				m_samplerStates[index].lastUsedSerial = 0;
			}
			for (unsigned int index = 0; index < m_inputLayouts.size(); ++index)
			{
				m_inputLayouts[index].lastUsedSerial = 0;
			}
		}
		return m_stateUseSerial;
	}

	bool evictBlendState()
	{
		if (m_blendStates.size() < STATE_CACHE_CAPACITY)
		{
			return true;
		}
		unsigned int oldest = static_cast<unsigned int>(m_blendStates.size());
		for (unsigned int index = 0; index < m_blendStates.size(); ++index)
		{
			if (m_blendStates[index].state == m_boundBlendState)
			{
				continue;
			}
			if (oldest == m_blendStates.size() ||
				m_blendStates[index].lastUsedSerial <
				m_blendStates[oldest].lastUsedSerial)
			{
				oldest = index;
			}
		}
		if (oldest == m_blendStates.size())
		{
			return false;
		}
		m_blendStates[oldest].state->Release();
		m_blendStates.erase(m_blendStates.begin() + oldest);
		return true;
	}

	bool evictDepthState()
	{
		if (m_depthStates.size() < STATE_CACHE_CAPACITY)
		{
			return true;
		}
		unsigned int oldest = static_cast<unsigned int>(m_depthStates.size());
		for (unsigned int index = 0; index < m_depthStates.size(); ++index)
		{
			if (m_depthStates[index].state == m_boundDepthState)
			{
				continue;
			}
			if (oldest == m_depthStates.size() ||
				m_depthStates[index].lastUsedSerial <
				m_depthStates[oldest].lastUsedSerial)
			{
				oldest = index;
			}
		}
		if (oldest == m_depthStates.size())
		{
			return false;
		}
		m_depthStates[oldest].state->Release();
		m_depthStates.erase(m_depthStates.begin() + oldest);
		return true;
	}

	bool evictRasterizerState()
	{
		if (m_rasterizerStates.size() < STATE_CACHE_CAPACITY)
		{
			return true;
		}
		unsigned int oldest = static_cast<unsigned int>(m_rasterizerStates.size());
		for (unsigned int index = 0; index < m_rasterizerStates.size(); ++index)
		{
			if (m_rasterizerStates[index].state == m_boundRasterizerState)
			{
				continue;
			}
			if (oldest == m_rasterizerStates.size() ||
				m_rasterizerStates[index].lastUsedSerial <
				m_rasterizerStates[oldest].lastUsedSerial)
			{
				oldest = index;
			}
		}
		if (oldest == m_rasterizerStates.size())
		{
			return false;
		}
		m_rasterizerStates[oldest].state->Release();
		m_rasterizerStates.erase(m_rasterizerStates.begin() + oldest);
		return true;
	}

	bool evictSamplerState(ID3D11SamplerState *const *gatheredStates,
		unsigned int gatheredCount)
	{
		if (m_samplerStates.size() < STATE_CACHE_CAPACITY)
		{
			return true;
		}
		unsigned int oldest = static_cast<unsigned int>(m_samplerStates.size());
		for (unsigned int index = 0; index < m_samplerStates.size(); ++index)
		{
			bool bound = false;
			for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT;
				++stage)
			{
				if (m_boundSamplerStates[stage] == m_samplerStates[index].state)
				{
					bound = true;
					break;
				}
			}
			// Rollover can make a state gathered earlier in this pipeline look
			// oldest. Its cache reference must survive until PSSetSamplers takes
			// the native context reference, even though it is not yet bound.
			for (unsigned int stage = 0; !bound && stage < gatheredCount; ++stage)
			{
				if (gatheredStates[stage] == m_samplerStates[index].state)
					bound = true;
			}
			if (bound)
			{
				continue;
			}
			if (oldest == m_samplerStates.size() ||
				m_samplerStates[index].lastUsedSerial <
				m_samplerStates[oldest].lastUsedSerial)
			{
				oldest = index;
			}
		}
		if (oldest == m_samplerStates.size())
		{
			return false;
		}
		m_samplerStates[oldest].state->Release();
		m_samplerStates.erase(m_samplerStates.begin() + oldest);
		return true;
	}

	bool evictInputLayout()
	{
		if (m_inputLayouts.size() < STATE_CACHE_CAPACITY)
		{
			return true;
		}
		unsigned int oldest = static_cast<unsigned int>(m_inputLayouts.size());
		for (unsigned int index = 0; index < m_inputLayouts.size(); ++index)
		{
			if (m_inputLayouts[index].layout == m_boundInputLayout)
			{
				continue;
			}
			if (oldest == m_inputLayouts.size() ||
				m_inputLayouts[index].lastUsedSerial <
				m_inputLayouts[oldest].lastUsedSerial)
			{
				oldest = index;
			}
		}
		if (oldest == m_inputLayouts.size())
		{
			return false;
		}
		m_inputLayouts[oldest].layout->Release();
		m_inputLayouts.erase(m_inputLayouts.begin() + oldest);
		m_lastInputLayoutIndex = UINT_MAX;
		return true;
	}

	HRESULT findOrCreateBlendState(const D3D11_BLEND_DESC &descriptor,
		ID3D11BlendState **state)
	{
		for (unsigned int index = 0; index < m_blendStates.size(); ++index)
		{
			if (memcmp(&m_blendStates[index].descriptor, &descriptor,
				sizeof(descriptor)) == 0)
			{
				m_blendStates[index].lastUsedSerial = nextStateUseSerial();
				*state = m_blendStates[index].state;
				return S_OK;
			}
		}
		if (!evictBlendState())
		{
			return E_OUTOFMEMORY;
		}
		BlendStateEntry entry;
		entry.descriptor = descriptor;
		entry.state = 0;
		entry.lastUsedSerial = nextStateUseSerial();
		HRESULT result = m_device->CreateBlendState(&descriptor, &entry.state);
		if (FAILED(result))
		{
			return result;
		}
		try
		{
			m_blendStates.push_back(entry);
		}
		catch (...)
		{
			entry.state->Release();
			return E_OUTOFMEMORY;
		}
		*state = entry.state;
		return S_OK;
	}

	HRESULT findOrCreateDepthState(const D3D11_DEPTH_STENCIL_DESC &descriptor,
		ID3D11DepthStencilState **state)
	{
		for (unsigned int index = 0; index < m_depthStates.size(); ++index)
		{
			if (memcmp(&m_depthStates[index].descriptor, &descriptor,
				sizeof(descriptor)) == 0)
			{
				m_depthStates[index].lastUsedSerial = nextStateUseSerial();
				*state = m_depthStates[index].state;
				return S_OK;
			}
		}
		if (!evictDepthState())
		{
			return E_OUTOFMEMORY;
		}
		DepthStencilStateEntry entry;
		entry.descriptor = descriptor;
		entry.state = 0;
		entry.lastUsedSerial = nextStateUseSerial();
		HRESULT result = m_device->CreateDepthStencilState(&descriptor, &entry.state);
		if (FAILED(result))
		{
			return result;
		}
		try
		{
			m_depthStates.push_back(entry);
		}
		catch (...)
		{
			entry.state->Release();
			return E_OUTOFMEMORY;
		}
		*state = entry.state;
		return S_OK;
	}

	HRESULT findOrCreateRasterizerState(const D3D11_RASTERIZER_DESC &descriptor,
		ID3D11RasterizerState **state)
	{
		for (unsigned int index = 0; index < m_rasterizerStates.size(); ++index)
		{
			if (memcmp(&m_rasterizerStates[index].descriptor, &descriptor,
				sizeof(descriptor)) == 0)
			{
				m_rasterizerStates[index].lastUsedSerial = nextStateUseSerial();
				*state = m_rasterizerStates[index].state;
				return S_OK;
			}
		}
		if (!evictRasterizerState())
		{
			return E_OUTOFMEMORY;
		}
		RasterizerStateEntry entry;
		entry.descriptor = descriptor;
		entry.state = 0;
		entry.lastUsedSerial = nextStateUseSerial();
		HRESULT result = m_device->CreateRasterizerState(&descriptor, &entry.state);
		if (FAILED(result))
		{
			return result;
		}
		try
		{
			m_rasterizerStates.push_back(entry);
		}
		catch (...)
		{
			entry.state->Release();
			return E_OUTOFMEMORY;
		}
		*state = entry.state;
		return S_OK;
	}

	HRESULT findOrCreateSamplerState(const D3D11_SAMPLER_DESC &descriptor,
		ID3D11SamplerState **state, ID3D11SamplerState *const *gatheredStates,
		unsigned int gatheredCount)
	{
		for (unsigned int index = 0; index < m_samplerStates.size(); ++index)
		{
			if (memcmp(&m_samplerStates[index].descriptor, &descriptor,
				sizeof(descriptor)) == 0)
			{
				m_samplerStates[index].lastUsedSerial = nextStateUseSerial();
				*state = m_samplerStates[index].state;
				return S_OK;
			}
		}
		if (!evictSamplerState(gatheredStates, gatheredCount))
		{
			return E_OUTOFMEMORY;
		}
		SamplerStateEntry entry;
		entry.descriptor = descriptor;
		entry.state = 0;
		entry.lastUsedSerial = nextStateUseSerial();
		HRESULT result = m_device->CreateSamplerState(&descriptor, &entry.state);
		if (FAILED(result))
		{
			return result;
		}
		try
		{
			m_samplerStates.push_back(entry);
		}
		catch (...)
		{
			entry.state->Release();
			return E_OUTOFMEMORY;
		}
		*state = entry.state;
		return S_OK;
	}

	static LegacyVertexLayout rigidVertexLayout(bool hasDiffuse = true)
	{
		LegacyVertexLayout descriptor;
		descriptor.stride = 36; descriptor.elementCount = 4;
		const LegacyVertexSemantic semantics[] = { RENDER_VERTEX_SEMANTIC_POSITION,
			RENDER_VERTEX_SEMANTIC_NORMAL, RENDER_VERTEX_SEMANTIC_DIFFUSE,
			RENDER_VERTEX_SEMANTIC_TEXTURE_COORDINATE };
		const LegacyVertexDataFormat formats[] = { RENDER_VERTEX_DATA_FLOAT3,
			RENDER_VERTEX_DATA_FLOAT3, RENDER_VERTEX_DATA_COLOR_BGRA8, RENDER_VERTEX_DATA_FLOAT2 };
		const unsigned int offsets[] = { 0, 12, 24, 28 };
		for (unsigned int i = 0; i < 4; ++i)
		{
			descriptor.elements[i].semantic = semantics[i];
			descriptor.elements[i].format = formats[i];
			descriptor.elements[i].byteOffset = offsets[i];
		}
		if (!hasDiffuse)
		{
			descriptor.stride = 32; descriptor.elementCount = 3;
			descriptor.elements[2] = descriptor.elements[3];
			descriptor.elements[2].byteOffset = 24;
			descriptor.elements[3] = LegacyVertexElement();
		}
		return descriptor;
	}

	static HRESULT buildNativeInputElements(const LegacyVertexLayout &descriptor,
		D3D11_INPUT_ELEMENT_DESC *nativeElements, unsigned int &nativeElementCount)
	{
		const bool weightedVertexInput = HasBlendVertexSemantics(descriptor);
		bool hasPosition = false;
		bool hasNormal = false;
		bool hasDiffuse = false;
		bool hasSpecular = false;
		bool hasBlendWeight[2] = { false, false };
		bool hasBlendIndex = false;
		bool hasTextureCoordinate[LEGACY_TEXTURE_STAGE_COUNT] = { false };
		unsigned int positionOffset = 0;
		for (unsigned int index = 0; index < descriptor.elementCount; ++index)
		{
			const LegacyVertexElement &element = descriptor.elements[index];
			const unsigned int byteCount = VertexDataByteCount(element.format);
			if (byteCount == 0 || element.byteOffset > descriptor.stride ||
				byteCount > descriptor.stride - element.byteOffset)
			{
				return E_INVALIDARG;
			}
			const char *semanticName = 0;
			unsigned int semanticIndex = element.semanticIndex;
			switch (element.semantic)
			{
			case RENDER_VERTEX_SEMANTIC_POSITION:
				if (hasPosition || semanticIndex != 0 ||
					(element.format != RENDER_VERTEX_DATA_FLOAT3 &&
					 element.format != RENDER_VERTEX_DATA_FLOAT4))
				{
					return E_INVALIDARG;
				}
				hasPosition = true;
				positionOffset = element.byteOffset;
				semanticName = "POSITION";
				break;
			case RENDER_VERTEX_SEMANTIC_NORMAL:
				if (hasNormal || semanticIndex != 0 ||
					element.format != RENDER_VERTEX_DATA_FLOAT3)
				{
					return E_INVALIDARG;
				}
				hasNormal = true;
				semanticName = "NORMAL";
				break;
			case RENDER_VERTEX_SEMANTIC_DIFFUSE:
				if (hasDiffuse || semanticIndex != 0 ||
					element.format != RENDER_VERTEX_DATA_COLOR_BGRA8)
				{
					return E_INVALIDARG;
				}
				hasDiffuse = true;
				semanticName = "COLOR";
				semanticIndex = 0;
				break;
			case RENDER_VERTEX_SEMANTIC_SPECULAR:
				if (hasSpecular || semanticIndex != 0 ||
					element.format != RENDER_VERTEX_DATA_COLOR_BGRA8)
				{
					return E_INVALIDARG;
				}
				hasSpecular = true;
				semanticName = "COLOR";
				semanticIndex = 1;
				break;
			case RENDER_VERTEX_SEMANTIC_BLEND_WEIGHT:
				if (semanticIndex >= 2U || hasBlendWeight[semanticIndex] ||
					(element.format != RENDER_VERTEX_DATA_FLOAT1 &&
					 element.format != RENDER_VERTEX_DATA_FLOAT2 &&
					 element.format != RENDER_VERTEX_DATA_FLOAT3 &&
					 element.format != RENDER_VERTEX_DATA_FLOAT4))
				{
					return E_INVALIDARG;
				}
				hasBlendWeight[semanticIndex] = true;
				semanticName = "BLENDWEIGHT";
				break;
			case RENDER_VERTEX_SEMANTIC_BLEND_INDEX:
				if (hasBlendIndex || semanticIndex != 0U ||
					(element.format != RENDER_VERTEX_DATA_UBYTE4 &&
						 element.format != RENDER_VERTEX_DATA_PACKED_COLOR))
				{
					return E_INVALIDARG;
				}
				hasBlendIndex = true;
				semanticName = "BLENDINDICES";
				break;
			case RENDER_VERTEX_SEMANTIC_TEXTURE_COORDINATE:
				if (semanticIndex >= LEGACY_TEXTURE_STAGE_COUNT ||
					hasTextureCoordinate[semanticIndex] ||
					element.format == RENDER_VERTEX_DATA_COLOR_BGRA8)
				{
					return E_INVALIDARG;
				}
				hasTextureCoordinate[semanticIndex] = true;
				semanticName = "TEXCOORD";
				break;
			default:
				return E_INVALIDARG;
			}
			for (unsigned int previous = 0; previous < index; ++previous)
			{
				if (nativeElements[previous].SemanticIndex == semanticIndex &&
					strcmp(nativeElements[previous].SemanticName, semanticName) == 0)
				{
					return E_INVALIDARG;
				}
			}
			nativeElements[index].SemanticName = semanticName;
			nativeElements[index].SemanticIndex = semanticIndex;
			nativeElements[index].Format = TranslateVertexDataFormat(element.format);
			if (nativeElements[index].Format == DXGI_FORMAT_UNKNOWN)
			{
				return E_INVALIDARG;
			}
			nativeElements[index].InputSlot = 0;
			nativeElements[index].AlignedByteOffset = element.byteOffset;
			nativeElements[index].InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
			nativeElements[index].InstanceDataStepRate = 0;
		}
		if (!hasPosition)
		{
			return E_INVALIDARG;
		}
		nativeElementCount = descriptor.elementCount;
		if (!hasNormal)
		{
			if (!FitsVertexStride(descriptor, positionOffset, 3U * sizeof(float)))
			{
				return E_INVALIDARG;
			}
			D3D11_INPUT_ELEMENT_DESC &element =
				nativeElements[nativeElementCount++];
			element.SemanticName = "NORMAL";
			element.SemanticIndex = 0;
			element.Format = DXGI_FORMAT_R32G32B32_FLOAT;
			element.InputSlot = 0;
			element.AlignedByteOffset = positionOffset;
			element.InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
			element.InstanceDataStepRate = 0;
		}
		if (!hasDiffuse)
		{
			if (!FitsVertexStride(descriptor, positionOffset, 3U * sizeof(float)))
			{
				return E_INVALIDARG;
			}
			D3D11_INPUT_ELEMENT_DESC &element =
				nativeElements[nativeElementCount++];
			element.SemanticName = "COLOR";
			element.SemanticIndex = 0;
			element.Format = DXGI_FORMAT_R32G32B32_FLOAT;
			element.InputSlot = 0;
			element.AlignedByteOffset = positionOffset;
			element.InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
			element.InstanceDataStepRate = 0;
		}
		if (!hasSpecular)
		{
			if (!FitsVertexStride(descriptor, positionOffset, 3U * sizeof(float)))
			{
				return E_INVALIDARG;
			}
			D3D11_INPUT_ELEMENT_DESC &element =
				nativeElements[nativeElementCount++];
			element.SemanticName = "COLOR";
			element.SemanticIndex = 1;
			element.Format = DXGI_FORMAT_R32G32B32_FLOAT;
			element.InputSlot = 0;
			element.AlignedByteOffset = positionOffset;
			element.InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
			element.InstanceDataStepRate = 0;
		}
		if (weightedVertexInput)
		{
			if (!hasBlendWeight[0])
			{
				if (!FitsVertexStride(descriptor, positionOffset,
					4U * sizeof(float)))
				{
					return E_INVALIDARG;
				}
				D3D11_INPUT_ELEMENT_DESC &element =
					nativeElements[nativeElementCount++];
				element.SemanticName = "BLENDWEIGHT";
				element.SemanticIndex = 0;
				element.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
				element.InputSlot = 0;
				element.AlignedByteOffset = positionOffset;
				element.InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
				element.InstanceDataStepRate = 0;
			}
			if (!hasBlendWeight[1])
			{
				if (!FitsVertexStride(descriptor, positionOffset, sizeof(float)))
				{
					return E_INVALIDARG;
				}
				D3D11_INPUT_ELEMENT_DESC &element =
					nativeElements[nativeElementCount++];
				element.SemanticName = "BLENDWEIGHT";
				element.SemanticIndex = 1;
				element.Format = DXGI_FORMAT_R32_FLOAT;
				element.InputSlot = 0;
				element.AlignedByteOffset = positionOffset;
				element.InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
				element.InstanceDataStepRate = 0;
			}
			if (!hasBlendIndex)
			{
				if (!FitsVertexStride(descriptor, positionOffset, sizeof(unsigned int)))
				{
					return E_INVALIDARG;
				}
				D3D11_INPUT_ELEMENT_DESC &element =
					nativeElements[nativeElementCount++];
				element.SemanticName = "BLENDINDICES";
				element.SemanticIndex = 0;
				element.Format = DXGI_FORMAT_R8G8B8A8_UINT;
				element.InputSlot = 0;
				element.AlignedByteOffset = positionOffset;
				element.InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
				element.InstanceDataStepRate = 0;
			}
		}
		for (unsigned int coordinate = 0;
			coordinate < LEGACY_TEXTURE_STAGE_COUNT; ++coordinate)
		{
			if (!hasTextureCoordinate[coordinate])
			{
				if (!FitsVertexStride(descriptor, positionOffset,
					3U * sizeof(float)))
				{
					return E_INVALIDARG;
				}
				D3D11_INPUT_ELEMENT_DESC &element =
					nativeElements[nativeElementCount++];
				element.SemanticName = "TEXCOORD";
				element.SemanticIndex = coordinate;
				element.Format = DXGI_FORMAT_R32G32B32_FLOAT;
				element.InputSlot = 0;
				element.AlignedByteOffset = positionOffset;
				element.InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
				element.InstanceDataStepRate = 0;
			}
		}
		return S_OK;
	}

	HRESULT createRigidInstancedInputLayout(bool hasDiffuse, ID3D11InputLayout **layout,
		RigidLayout kind = RigidLayout::Instanced)
	{
		D3D11_INPUT_ELEMENT_DESC elements[
			LegacyVertexLayout::MAX_ELEMENT_COUNT + LEGACY_TEXTURE_STAGE_COUNT + 24];
		unsigned int count = 0;
		const HRESULT result = buildNativeInputElements(rigidVertexLayout(hasDiffuse), elements, count);
		if (FAILED(result)) return result;
		if (kind != RigidLayout::Instanced)
		{
			const bool original = kind == RigidLayout::LitOriginal;
			elements[count] = { "INSTANCE", 0, DXGI_FORMAT_R8_UINT, 1, 0,
				original ? D3D11_INPUT_PER_INSTANCE_DATA : D3D11_INPUT_PER_VERTEX_DATA,
				original ? 1U : 0U };
			if (kind != RigidLayout::Palette)
				return m_device->CreateInputLayout(elements, count + 1,
					g_LegacyRigidLitPalettedVS, sizeof(g_LegacyRigidLitPalettedVS), layout);
			return m_device->CreateInputLayout(elements, count + 1,
				g_LegacyRigidPalettedVS, sizeof(g_LegacyRigidPalettedVS), layout);
		}
		for (unsigned int row = 0; row < 18; ++row)
		{
			D3D11_INPUT_ELEMENT_DESC &e = elements[count + row];
			e.SemanticName = "INSTANCE"; e.SemanticIndex = row;
			e.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
			e.InputSlot = 1; e.AlignedByteOffset = row * 16;
			e.InputSlotClass = D3D11_INPUT_PER_INSTANCE_DATA; e.InstanceDataStepRate = 1;
		}
		return m_device->CreateInputLayout(elements, count + 18,
			g_LegacyRigidInstancedVS, sizeof(g_LegacyRigidInstancedVS), layout);
	}

	HRESULT findOrCreateInputLayout(const LegacyVertexLayout &descriptor,
		ID3D11InputLayout **layout, unsigned int *layoutFlags)
	{
		if (layout == 0 || layoutFlags == 0 || descriptor.stride == 0 ||
			descriptor.elementCount == 0 ||
			descriptor.elementCount > LegacyVertexLayout::MAX_ELEMENT_COUNT)
		{
			return E_INVALIDARG;
		}
		// The cache is ordered by insertion, not recent use. The last matching
		// index avoids a linear scan for repeated layouts, but always rechecks
		// the complete descriptor before using the current native entry.
		if (m_lastInputLayoutIndex < m_inputLayouts.size() &&
			EqualVertexLayouts(m_inputLayouts[m_lastInputLayoutIndex].descriptor,
				descriptor))
		{
			InputLayoutEntry &entry = m_inputLayouts[m_lastInputLayoutIndex];
			entry.lastUsedSerial = nextStateUseSerial();
			*layout = entry.layout;
			*layoutFlags = entry.layoutFlags;
			return S_OK;
		}
		for (unsigned int cached = 0; cached < m_inputLayouts.size(); ++cached)
		{
			if (EqualVertexLayouts(m_inputLayouts[cached].descriptor, descriptor))
			{
				m_inputLayouts[cached].lastUsedSerial = nextStateUseSerial();
				m_lastInputLayoutIndex = cached;
				*layout = m_inputLayouts[cached].layout;
				*layoutFlags = m_inputLayouts[cached].layoutFlags;
				return S_OK;
			}
		}
		if (!evictInputLayout())
		{
			return E_OUTOFMEMORY;
		}
		const bool weightedVertexInput = HasBlendVertexSemantics(descriptor);
		D3D11_INPUT_ELEMENT_DESC nativeElements[
			LegacyVertexLayout::MAX_ELEMENT_COUNT + LEGACY_TEXTURE_STAGE_COUNT + 24];
		unsigned int nativeElementCount = 0;
		const HRESULT elementsResult = buildNativeInputElements(descriptor, nativeElements, nativeElementCount);
		if (FAILED(elementsResult)) return elementsResult;
		InputLayoutEntry entry;
		entry.descriptor = descriptor;
		entry.layout = 0;
		entry.layoutFlags = LegacyVertexLayoutFlags(descriptor);
		entry.lastUsedSerial = nextStateUseSerial();
		const void *vertexShaderBytecode = weightedVertexInput ?
			static_cast<const void *>(g_LegacyTexturedVS) :
			static_cast<const void *>(g_LegacyTexturedUnweightedVS);
		const size_t vertexShaderBytecodeSize = weightedVertexInput ?
			sizeof(g_LegacyTexturedVS) : sizeof(g_LegacyTexturedUnweightedVS);
		HRESULT result = m_device->CreateInputLayout(nativeElements,
			nativeElementCount, vertexShaderBytecode, vertexShaderBytecodeSize,
			&entry.layout);
		if (FAILED(result))
		{
			return result;
		}
		try
		{
			m_inputLayouts.push_back(entry);
		}
		catch (...)
		{
			entry.layout->Release();
			return E_OUTOFMEMORY;
		}
		m_lastInputLayoutIndex =
			static_cast<unsigned int>(m_inputLayouts.size() - 1);
		*layout = entry.layout;
		*layoutFlags = entry.layoutFlags;
		return S_OK;
	}

	HRESULT createSwapChain(HWND window)
	{
		IDXGIDevice *dxgiDevice = 0;
		IDXGIAdapter *adapter = 0;
		IDXGIFactory2 *factory = 0;
		HRESULT result = m_device->QueryInterface(__uuidof(IDXGIDevice),
			reinterpret_cast<void **>(&dxgiDevice));
		if (SUCCEEDED(result))
		{
			result = dxgiDevice->GetAdapter(&adapter);
		}
		if (SUCCEEDED(result))
		{
			result = adapter->GetParent(__uuidof(IDXGIFactory2),
				reinterpret_cast<void **>(&factory));
		}
		if (SUCCEEDED(result))
		{
			DXGI_SWAP_CHAIN_DESC1 descriptor;
			memset(&descriptor, 0, sizeof(descriptor));
			descriptor.Width = m_width;
			descriptor.Height = m_height;
			descriptor.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			descriptor.SampleDesc.Count = 1;
			descriptor.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
			descriptor.BufferCount = 2;
			descriptor.Scaling = DXGI_SCALING_STRETCH;
			descriptor.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
			descriptor.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
			result = factory->CreateSwapChainForHwnd(m_device, window,
				&descriptor, 0, 0, &m_swapChain);
			if (SUCCEEDED(result))
			{
				factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
			}
		}
		if (factory != 0)
		{
			factory->Release();
		}
		if (adapter != 0)
		{
			adapter->Release();
		}
		if (dxgiDevice != 0)
		{
			dxgiDevice->Release();
		}
		return result;
	}

	HRESULT verifyOffscreenHardware()
	{
		IDXGIDevice *dxgiDevice = 0;
		IDXGIAdapter *adapter = 0;
		IDXGIAdapter1 *adapter1 = 0;
		HRESULT result = m_device->QueryInterface(__uuidof(IDXGIDevice),
			reinterpret_cast<void **>(&dxgiDevice));
		if (SUCCEEDED(result))
			result = dxgiDevice->GetAdapter(&adapter);
		if (SUCCEEDED(result))
			result = adapter->QueryInterface(__uuidof(IDXGIAdapter1),
				reinterpret_cast<void **>(&adapter1));
		DXGI_ADAPTER_DESC1 descriptor = {};
		if (SUCCEEDED(result))
			result = adapter1->GetDesc1(&descriptor);
		if (adapter1 != 0)
			adapter1->Release();
		if (adapter != 0)
			adapter->Release();
		if (dxgiDevice != 0)
			dxgiDevice->Release();
		if (FAILED(result))
			return result;
		if ((descriptor.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0)
			return DXGI_ERROR_UNSUPPORTED;
		fprintf(stderr, "GGC_OFFSCREEN_BENCHMARK_ADAPTER vendor=0x%04x device=0x%04x luid=%08lx:%08lx\n",
			descriptor.VendorId, descriptor.DeviceId,
			static_cast<unsigned long>(descriptor.AdapterLuid.HighPart),
			static_cast<unsigned long>(descriptor.AdapterLuid.LowPart));
		return S_OK;
	}

	HRESULT createNativeDevice(const RenderDeviceParameters &parameters)
	{
		UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
		if (parameters.enableDebugLayer)
		{
			flags |= D3D11_CREATE_DEVICE_DEBUG;
		}
		const D3D_FEATURE_LEVEL requestedLevel = D3D_FEATURE_LEVEL_11_0;
		D3D_FEATURE_LEVEL obtainedLevel = D3D_FEATURE_LEVEL_9_1;
		IDXGIAdapter1 *selectedAdapter = 0;
		if (parameters.adapterIndex != UINT_MAX)
		{
			IDXGIFactory1 *factory = 0;
			HRESULT adapterResult = CreateDXGIFactory1(__uuidof(IDXGIFactory1),
				reinterpret_cast<void **>(&factory));
			if (SUCCEEDED(adapterResult))
			{
				adapterResult = factory->EnumAdapters1(parameters.adapterIndex,
					&selectedAdapter);
				factory->Release();
			}
			if (FAILED(adapterResult) || selectedAdapter == 0)
			{
				if (selectedAdapter != 0)
				{
					selectedAdapter->Release();
				}
				return E_INVALIDARG;
			}
		}
		const D3D_DRIVER_TYPE driverType = selectedAdapter == 0 ?
			D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_UNKNOWN;
		HRESULT result = D3D11CreateDevice(selectedAdapter, driverType, 0,
			flags, &requestedLevel, 1, D3D11_SDK_VERSION, &m_device,
			&obtainedLevel, &m_context);
		// The debug layer is an optional Windows SDK component. A request for
		// diagnostics must never make the retail renderer fail to initialize when
		// that component is absent; retry the same adapter without the flag only
		// for the documented missing-component result.
		if (!m_offscreenBenchmark && FAILED(result) && parameters.enableDebugLayer &&
			result == DXGI_ERROR_SDK_COMPONENT_MISSING)
		{
			flags &= ~static_cast<UINT>(D3D11_CREATE_DEVICE_DEBUG);
			releaseDeviceObjects();
			result = D3D11CreateDevice(selectedAdapter, driverType, 0,
				flags, &requestedLevel, 1, D3D11_SDK_VERSION, &m_device,
				&obtainedLevel, &m_context);
		}
		if (selectedAdapter != 0)
		{
			selectedAdapter->Release();
		}
		if (!m_offscreenBenchmark && FAILED(result) && parameters.adapterIndex == UINT_MAX &&
			parameters.allowSoftwareFallback)
		{
			result = D3D11CreateDevice(0, D3D_DRIVER_TYPE_WARP, 0,
				flags, &requestedLevel, 1, D3D11_SDK_VERSION, &m_device,
				&obtainedLevel, &m_context);
			if (FAILED(result) && parameters.enableDebugLayer &&
				result == DXGI_ERROR_SDK_COMPONENT_MISSING)
			{
				flags &= ~static_cast<UINT>(D3D11_CREATE_DEVICE_DEBUG);
				releaseDeviceObjects();
				result = D3D11CreateDevice(0, D3D_DRIVER_TYPE_WARP, 0,
					flags, &requestedLevel, 1, D3D11_SDK_VERSION, &m_device,
					&obtainedLevel, &m_context);
			}
		}
		if (SUCCEEDED(result) && m_offscreenBenchmark)
			result = verifyOffscreenHardware();
		if (SUCCEEDED(result) && obtainedLevel != D3D_FEATURE_LEVEL_11_0)
		{
			releaseDeviceObjects();
			return DXGI_ERROR_UNSUPPORTED;
		}
		if (SUCCEEDED(result))
		{
			m_featureLevel = obtainedLevel;
			D3D11_FEATURE_DATA_D3D11_OPTIONS options;
			memset(&options, 0, sizeof(options));
			ID3D11DeviceContext1 *context1 = 0;
			const bool hasContext1 = SUCCEEDED(m_context->QueryInterface(
				__uuidof(ID3D11DeviceContext1), reinterpret_cast<void **>(&context1)));
			const bool hasOptions = SUCCEEDED(m_device->CheckFeatureSupport(
				D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options)));
			if (detail::TransformConstantArenaPolicy::Supported(hasContext1 && context1 != 0,
				hasOptions && options.ConstantBufferOffsetting != FALSE,
				hasOptions && options.MapNoOverwriteOnDynamicConstantBuffer != FALSE))
				m_context1 = context1;
			else if (context1 != 0)
				context1->Release();
			const HRESULT deviceResult = m_device->GetDeviceRemovedReason();
			if (FAILED(deviceResult)) return deviceResult;
			m_debugLayerActive = false;
			if ((flags & D3D11_CREATE_DEVICE_DEBUG) != 0)
			{
				ID3D11Debug *debugLayer = 0;
				if (SUCCEEDED(m_device->QueryInterface(__uuidof(ID3D11Debug),
					reinterpret_cast<void **>(&debugLayer))))
				{
					m_debugLayer = debugLayer;
					m_debugLayerActive = true;
				}
			}
		}
		return result;
	}

	bool releaseSlot(GpuHandle handle, ResourceSlot &slot)
	{
		if (slot.kind == RESOURCE_BUFFER)
		{
			if (m_rigidRanges && slot.usage == RENDER_USAGE_DEFAULT && slot.binding == RENDER_BUFFER_VERTEX)
				m_rigidRanges->mirrorBytes -= slot.bufferImage.size();
			slot.bufferVersionWrapped = false;
			m_indexedDrawValidation.clear();
			m_indexRangeSummaries.clear();
		}
		if (slot.depthStencil != 0)
		{
			slot.depthStencil->Release();
		}
		if (slot.renderTarget != 0)
		{
			slot.renderTarget->Release();
		}
		if (slot.view != 0)
		{
			slot.view->Release();
		}
		if (slot.resource != 0)
		{
			slot.resource->Release();
		}
		slot.resource = 0;
		slot.view = 0;
		slot.renderTarget = 0;
		slot.depthStencil = 0;
		slot.kind = RESOURCE_NONE;
		slot.usage = RENDER_USAGE_DEFAULT;
		slot.binding = 0;
		slot.byteCount = 0;
		slot.gpuAuthoritative = false;
		slot.bufferContentValid = false;
		slot.bufferDescriptor = BufferDescriptor();
		slot.bufferImageZeroFrom = size_t(-1);
		// This logical resource is gone, unlike an in-place refresh or device
		// recovery. Do not retain its largest CPU shadow in the reusable slot.
		std::vector<unsigned char>().swap(slot.immutableBufferRecoverySource);
		std::vector<unsigned char>().swap(slot.bufferImage);
		std::vector<BufferByteRange>().swap(slot.initializedBufferRanges);
		std::vector<unsigned char>().swap(slot.shadow);
		std::vector<size_t>().swap(slot.subresourceOffsets);
		std::vector<size_t>().swap(slot.subresourceRowPitches);
		std::vector<size_t>().swap(slot.subresourceSlicePitches);
		return m_handles->release(handle);
	}

	void shutdownInternal()
	{
		m_gpuTiming.release(detail::GpuTimingDeviceReleased);
		m_frameOpen = false;
		m_pipelineBound = false;
		m_vertexBufferBound = false;
		m_indexBufferBound = false;
		m_topologyBound = false;
		if (m_handles != 0)
		{
			for (unsigned int i = 0; i < m_resources.size(); ++i)
			{
				ResourceSlot &slot = m_resources[i];
				if (slot.depthStencil != 0)
				{
					slot.depthStencil->Release();
					slot.depthStencil = 0;
				}
				if (slot.renderTarget != 0)
				{
					slot.renderTarget->Release();
					slot.renderTarget = 0;
				}
				if (slot.view != 0)
				{
					slot.view->Release();
					slot.view = 0;
				}
				if (slot.resource != 0)
				{
					slot.resource->Release();
					slot.resource = 0;
				}
				slot.shadow.clear();
			}
		}
		m_resources.clear();
		delete m_handles;
		m_handles = 0;
		if (m_context != 0)
		{
			m_context->ClearState();
			m_context->Flush();
			invalidateContextBindings();
		}
		releasePipelineResources();
		releaseBackBufferTargets();
		releaseSwapChain();
		releaseImmediateContext();
		reportLiveObjects();
		releaseDeviceObjects();
		m_ownerThread = 0;
		m_featureLevel = D3D_FEATURE_LEVEL_9_1;
		m_activeRenderTarget = 0;
		m_activeDepthStencil = 0;
		m_activeColorResource = 0;
		m_activeDepthResource = 0;
		m_faultPoint = RENDER_RESOURCE_FAULT_NONE;
		m_faultCountdown = 0;
		m_faultResult = RENDER_RESULT_FAILED;
		m_swapInterval = 1;
		m_gamma = 1.0f;
		m_brightness = 0.0f;
		m_contrast = 1.0f;
		m_gammaCalibrate = false;
		m_gammaUseLimit = true;
		m_initialized = false;
		m_width = 0;
		m_height = 0;
	}

	void releasePipelineResources()
	{
		releaseRigidRangeResources();
		releaseShadowResources();
		if (m_transformArena != 0)
		{
			m_transformArena->Release();
			m_transformArena = 0;
		}
		m_transformArenaPolicy.reset();
		m_transformConstantsValid = false;
		m_transformConstantsForInstancing = false;
		m_instancedReuseLayoutValid = false;
		m_originalWorldAdmissionValid = false;
		if (m_presentationSampler != 0)
		{
			m_presentationSampler->Release();
			m_presentationSampler = 0;
		}
		if (m_presentationConstants != 0)
		{
			m_presentationConstants->Release();
			m_presentationConstants = 0;
		}
		if (m_presentationPixelShader != 0)
		{
			m_presentationPixelShader->Release();
			m_presentationPixelShader = 0;
		}
		if (m_presentationVertexShader != 0)
		{
			m_presentationVertexShader->Release();
			m_presentationVertexShader = 0;
		}
		for (unsigned int index = 0; index < m_inputLayouts.size(); ++index)
		{
			m_inputLayouts[index].layout->Release();
		}
		m_inputLayouts.clear();
		m_lastInputLayoutIndex = UINT_MAX;
		for (unsigned int index = 0; index < m_blendStates.size(); ++index)
		{
			m_blendStates[index].state->Release();
		}
		m_blendStates.clear();
		for (unsigned int index = 0; index < m_depthStates.size(); ++index)
		{
			m_depthStates[index].state->Release();
		}
		m_depthStates.clear();
		for (unsigned int index = 0; index < m_rasterizerStates.size(); ++index)
		{
			m_rasterizerStates[index].state->Release();
		}
		m_rasterizerStates.clear();
		for (unsigned int index = 0; index < m_samplerStates.size(); ++index)
		{
			m_samplerStates[index].state->Release();
		}
		m_samplerStates.clear();
		for (unsigned int index = 0; index < TRANSFORM_CONSTANT_BUFFER_COUNT;
			++index)
		{
			if (m_transformConstants[index] != 0)
			{
				m_transformConstants[index]->Release();
				m_transformConstants[index] = 0;
			}
		}
		m_transformConstantCursor = 0;
		if (m_texturedPixelShader != 0)
		{
			m_texturedPixelShader->Release();
			m_texturedPixelShader = 0;
		}
		for (unsigned int programIndex = 0;
			programIndex < TERRAIN_PIXEL_PROGRAM_COUNT; ++programIndex)
		{
			if (m_terrainPixelShaders[programIndex] != 0)
			{
				m_terrainPixelShaders[programIndex]->Release();
				m_terrainPixelShaders[programIndex] = 0;
			}
		}
		if (m_modulationShader)
		{
			m_modulationShader->Release();
			m_modulationShader = 0;
		}
		if (m_texturedFixed2PixelShader != 0)
		{
			m_texturedFixed2PixelShader->Release();
			m_texturedFixed2PixelShader = 0;
		}
		if (m_texturedFixed1PixelShader != 0)
		{
			m_texturedFixed1PixelShader->Release();
			m_texturedFixed1PixelShader = 0;
		}
		if (m_texturedVertexShader != 0)
		{
			m_texturedVertexShader->Release();
			m_texturedVertexShader = 0;
		}
		if (m_instancedInputLayout32) { m_instancedInputLayout32->Release(); m_instancedInputLayout32 = 0; }
		if (m_instancedInputLayout) { m_instancedInputLayout->Release(); m_instancedInputLayout = 0; }
		if (m_instanceBuffer) { m_instanceBuffer->Release(); m_instanceBuffer = 0; }
		if (m_instancedVertexShader) { m_instancedVertexShader->Release(); m_instancedVertexShader = 0; }
		if (m_texturedUnweightedVertexShader != 0)
		{
			m_texturedUnweightedVertexShader->Release();
			m_texturedUnweightedVertexShader = 0;
		}
		if (m_waterRiverPixelShader != 0)
		{
			m_waterRiverPixelShader->Release();
			m_waterRiverPixelShader = 0;
		}
		if (m_waterFlatPixelShader != 0)
		{
			m_waterFlatPixelShader->Release();
			m_waterFlatPixelShader = 0;
		}
		if (m_seaWaveLayout != 0)
		{
			m_seaWaveLayout->Release();
			m_seaWaveLayout = 0;
		}
		if (m_seaWavePixelShader != 0)
		{
			m_seaWavePixelShader->Release();
			m_seaWavePixelShader = 0;
		}
		if (m_seaWaveVertexShader != 0)
		{
			m_seaWaveVertexShader->Release();
			m_seaWaveVertexShader = 0;
		}
		if (m_positionColorLayout != 0)
		{
			m_positionColorLayout->Release();
			m_positionColorLayout = 0;
		}
		if (m_pixelShader != 0)
		{
			m_pixelShader->Release();
			m_pixelShader = 0;
		}
		if (m_vertexShader != 0)
		{
			m_vertexShader->Release();
			m_vertexShader = 0;
		}
	}

	void releaseSwapChain()
	{
		if (m_swapChain != 0)
		{
			m_swapChain->Release();
			m_swapChain = 0;
		}
	}

	void releaseImmediateContext()
	{
		releaseOffscreenQueries();
		if (m_context1 != 0)
		{
			m_context1->Release();
			m_context1 = 0;
		}
		if (m_context != 0)
		{
			m_context->Release();
			m_context = 0;
		}
	}

	void releaseDeviceObjects()
	{
		invalidateContextBindings();
		releaseSwapChain();
		releaseImmediateContext();
		if (m_debugLayer != 0)
		{
			m_debugLayer->Release();
			m_debugLayer = 0;
		}
		m_debugLayerActive = false;
		if (m_device != 0)
		{
			m_device->Release();
			m_device = 0;
		}
	}

	detail::D3D11GpuFrameTiming m_gpuTiming;
	detail::D3D11PresentFrameTiming m_presentTiming;
	ID3D11Device *m_device;
	ID3D11DeviceContext *m_context;
	ID3D11DeviceContext1 *m_context1;
	D3D_FEATURE_LEVEL m_featureLevel;
	ID3D11Debug *m_debugLayer;
	bool m_debugLayerActive;
	IDXGISwapChain1 *m_swapChain;
	bool m_offscreenBenchmark;
	bool m_offscreenCaptureRequested;
	bool m_offscreenCaptureWritten;
	bool m_offscreenFramePending;
	HRESULT m_offscreenResult;
	OffscreenFrame m_offscreenFrames[OffscreenQueueCapacity];
	unsigned int m_offscreenHead, m_offscreenPending;
	uint64_t m_offscreenFrequency;
	uint64_t m_offscreenSubmitted;
	detail::OffscreenBenchmarkCapture m_offscreenCapture;
	ID3D11RenderTargetView *m_renderTarget;
	ID3D11Resource *m_renderTargetResource;
	ID3D11Texture2D *m_multisampleColorTexture;
	ID3D11RenderTargetView *m_multisampleRenderTarget;
	ID3D11Texture2D *m_presentationSource;
	ID3D11ShaderResourceView *m_presentationSourceView;
	ID3D11Texture2D *m_depthTexture;
	ID3D11DepthStencilView *m_depthStencil;
	ID3D11Texture2D *m_multisampleDepthTexture;
	ID3D11DepthStencilView *m_multisampleDepthStencil;
	ID3D11RenderTargetView *m_activeRenderTarget;
	ID3D11DepthStencilView *m_activeDepthStencil;
	ID3D11Resource *m_activeColorResource;
	ID3D11Resource *m_activeDepthResource;
	ID3D11Buffer *m_transformConstants[TRANSFORM_CONSTANT_BUFFER_COUNT];
	ID3D11Buffer *m_transformArena;
	detail::TransformConstantArenaPolicy m_transformArenaPolicy;
	ID3D11VertexShader *m_vertexShader;
	ID3D11PixelShader *m_pixelShader;
	ID3D11InputLayout *m_positionColorLayout;
	ID3D11VertexShader *m_texturedVertexShader;
	ID3D11VertexShader *m_texturedUnweightedVertexShader;
	bool m_requestRigidRanges = false;
	bool m_reuseRigidRanges = false;
	bool m_requestRigidLights = false;
	RigidRangeResources *m_rigidRanges = nullptr;
	ID3D11VertexShader *m_instancedVertexShader;
	ID3D11Buffer *m_instanceBuffer;
	ID3D11InputLayout *m_instancedInputLayout;
	ID3D11InputLayout *m_instancedInputLayout32;
	ID3D11VertexShader *m_shadowVertexShader;
	ID3D11InputLayout *m_shadowLayout;
	ID3D11Buffer *m_shadowPalette;
	ID3D11Buffer *m_shadowStream;
	unsigned int m_shadowCursor;
	unsigned int m_shadowStreamBytes = SHADOW_STREAM_BYTES;
	bool m_requestImmutableShadows = false;
	bool m_requestVolumePlan = false;
	ImmutableShadowPlan *m_shadowPlan = nullptr;
	ID3D11PixelShader *m_texturedPixelShader;
	ID3D11PixelShader *m_texturedFixed1PixelShader;
	ID3D11PixelShader *m_texturedFixed2PixelShader;
	ID3D11PixelShader *m_modulationShader;
	ID3D11PixelShader *m_terrainPixelShaders[TERRAIN_PIXEL_PROGRAM_COUNT];
	ID3D11PixelShader *m_waterFlatPixelShader;
	ID3D11PixelShader *m_waterRiverPixelShader;
	ID3D11VertexShader *m_seaWaveVertexShader;
	ID3D11PixelShader *m_seaWavePixelShader;
	ID3D11InputLayout *m_seaWaveLayout;
	ID3D11VertexShader *m_presentationVertexShader;
	ID3D11PixelShader *m_presentationPixelShader;
	ID3D11Buffer *m_presentationConstants;
	ID3D11SamplerState *m_presentationSampler;
	GpuHandleAllocator *m_handles;
	RenderResourceFaultPoint m_faultPoint;
	unsigned int m_faultCountdown;
	RenderResult m_faultResult;
	std::vector<ResourceSlot> m_resources;
	detail::IndexedDrawValidationCache m_indexedDrawValidation;
	detail::IndexRangeSummaryCache m_indexRangeSummaries;
	std::vector<BlendStateEntry> m_blendStates;
	std::vector<DepthStencilStateEntry> m_depthStates;
	std::vector<RasterizerStateEntry> m_rasterizerStates;
	std::vector<SamplerStateEntry> m_samplerStates;
	std::vector<InputLayoutEntry> m_inputLayouts;
	unsigned int m_lastInputLayoutIndex;
	unsigned int m_stateUseSerial;
	DWORD m_ownerThread;
	bool m_initialized;
	bool m_frameOpen;
	bool m_pipelineBound;
	bool m_vertexBufferBound;
	bool m_indexBufferBound;
	bool m_topologyBound;
	unsigned int m_swapInterval;
	float m_gamma;
	float m_brightness;
	float m_contrast;
	bool m_gammaCalibrate;
	bool m_gammaUseLimit;
	unsigned int m_transformConstantCursor;
	unsigned int m_width;
	unsigned int m_height;
	unsigned int m_multisampleCount;
	float m_viewportX;
	float m_viewportY;
	float m_viewportWidth;
	float m_viewportHeight;
	bool m_hasVertexLayoutFlagsOverride;
	unsigned int m_vertexLayoutFlagsOverride;
	RenderDeviceParameters m_parameters;
	bool m_pipelineStateValid;
	D3D11_BLEND_DESC m_boundBlendDescriptor;
	D3D11_DEPTH_STENCIL_DESC m_boundDepthDescriptor;
	D3D11_RASTERIZER_DESC m_boundRasterizerDescriptor;
	unsigned int m_boundStencilReference;
	ID3D11BlendState *m_boundBlendState;
	ID3D11DepthStencilState *m_boundDepthState;
	ID3D11RasterizerState *m_boundRasterizerState;
	ID3D11InputLayout *m_boundInputLayout;
	ID3D11VertexShader *m_boundVertexShader;
	ID3D11PixelShader *m_boundPixelShader;
	ID3D11SamplerState *m_boundSamplerStates[LEGACY_TEXTURE_STAGE_COUNT];
	bool m_pipelineHasTextures;
	// All publications own one complete object representation. Partial updates
	// may change constants only, so the pipeline shares this validity bit.
	static_assert(std::is_trivially_copyable<LegacyLogicalState>::value &&
		std::is_standard_layout<LegacyLogicalState>::value, "legacy snapshot layout");
	LegacyLogicalState m_cachedLegacyState;
	bool m_cachedLegacyStateValid;
	LegacyVertexFormat m_cachedLegacyVertexFormat;
	unsigned int m_cachedLegacyTexturePresenceMask;
	unsigned int m_cachedLegacyCubeTextureMask;
	unsigned int m_cachedLegacySignedTextureMask;
	unsigned int m_cachedLegacyVertexLayoutFlags;
	ID3D11InputLayout *m_cachedLegacyInputLayout;
	LegacyTransformConstants m_lastTransformConstants;
#if defined(_MSC_VER) && defined(_M_X64)
	detail::NormalMatrixSubgroupCache m_worldNormalCache;
	detail::NormalMatrixSubgroupCache m_worldViewNormalCache;
#endif
	bool m_transformConstantsValid;
	bool m_transformConstantsForInstancing;
	bool m_transformConstantsOrdinaryRestorePending;
	bool m_originalWorldAdmissionValid;
	unsigned int m_originalWorldAdmissionControls;
	float m_originalWorldAdmissionValues[16];
	bool m_instancedReuseLayoutValid;
	unsigned int m_instancedPublicationControls;
	ID3D11InputLayout *m_instancedReuseInputLayout;
	LegacyVertexLayout m_instancedReuseLayout;
	bool m_transformConstantsChanged;
	bool m_hasInputLayoutOverride;
	ID3D11InputLayout *m_inputLayoutOverride;
	bool m_renderTargetsBound;
	bool m_textureBindingsValid;
	unsigned int m_boundCubeTextureMask;
	unsigned int m_boundSignedTextureMask;
	GpuHandle m_boundTextures[LEGACY_TEXTURE_STAGE_COUNT];
	GpuHandle m_boundVertexBuffer;
	unsigned int m_boundVertexStride;
	unsigned int m_boundVertexOffset;
	GpuHandle m_boundIndexBuffer;
	RenderFormat m_boundIndexFormat;
	unsigned int m_boundIndexOffset;
	RenderPrimitiveTopology m_boundTopology;
	bool m_viewportBound;
	float m_viewportMinimumDepth;
	float m_viewportMaximumDepth;
};
}

#if defined(RTS_HAS_DEFERRED_SPRITE_PACK)
bool detail::DeferredSpritePack::Attach(IRenderDevice *device, IRenderContext *immediate)
{
	if (!immediate || typeid(*immediate) != typeid(D3D11RenderDevice) ||
		static_cast<D3D11RenderDevice *>(immediate) != device) return false;
	context = immediate;
	return true;
}

RenderResult detail::DeferredSpritePack::Publish(const ThreadedIndexedDraw &draw, unsigned slot)
{
	return static_cast<D3D11RenderDevice *>(context)->publishDeferredSprite(*this, draw, slot);
}
#endif

IRenderDevice *CreateD3D11RenderDevice()
{
	try
	{
		return new (std::nothrow) D3D11RenderDevice();
	}
	catch (...)
	{
		return 0;
	}
}

bool detail::D3D11ModulationBound(IRenderDevice *device)
{
	return device && device->backend() == RENDER_BACKEND_D3D11 && !device->threadedDevice() &&
		static_cast<D3D11RenderDevice *>(device)->modulationBound();
}

bool detail::D3D11TransformConstantArenaEnabled(IRenderDevice *device)
{
	// Internal coverage query; callers supply the actual backend factory result.
	return device != 0 && device->backend() == RENDER_BACKEND_D3D11 &&
		static_cast<D3D11RenderDevice *>(device)->transformConstantArenaEnabled();
}
}
}
