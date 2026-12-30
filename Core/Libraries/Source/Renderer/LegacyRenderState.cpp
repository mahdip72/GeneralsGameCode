#include "Renderer/LegacyRenderState.h"
#include "Renderer/MeshWorldStream.h"
#include "Renderer/NativeMatrixLanes.h"

#include <math.h>
#include <string.h>
#ifdef _WIN64
#include "Lib/NativePerformance.h"
#include <type_traits>
#include <cstddef>
#endif

class TextureBaseClass;
class TextureClass;

namespace rts
{
namespace render
{
namespace
{
LegacyLogicalState g_liveState;
const LegacyLogicalState &g_trackedLogicalState = g_liveState;
#ifdef _WIN64
LegacyLogicalState g_shadowSnapshot;
bool g_shadowDirty = true;
bool g_shadowInUse = false;
unsigned long long g_shadowIdentity = 0;
bool g_shadowBaseDirty = true;
unsigned long long g_shadowBaseIdentity = 0;
// Reset and same-address replacement must both invalidate earlier runs.
// Saturating disables the optimization rather than recycling a revision.
unsigned long long g_pipelineRevision = 1;
// Names the live lights (including disabled slots), fog and ambient.
// Independent of leases that consume the ordinary shadow dirty bits.
unsigned long long g_lightingRevision = 1;
// Ordinary sorted sprites frequently alternate two shaders. The world and
// camera are checked directly, and presence is always read independently.
// Material and lighting writes require a fresh byte comparison. Other
// constant changes invalidate both entries, never an outstanding lease.
struct BillboardSlot
{
	LegacyLogicalState state;
	unsigned long long pipelineRevision = 0;
	unsigned long long shaderBase = 0;
	unsigned long long identity = 0;
	bool constantsCurrent = false;
	bool materialCurrent = false;
	bool lightingCurrent = false;
};
BillboardSlot g_billboards[2];
const BillboardSlot *g_activeBillboard = nullptr;
unsigned long long g_billboardIdentity = 0;
// Only native shader publications with the same write mask and their
// unchanged winding preambles can extend a run. Other pipeline edits
// advance g_pipelineRevision without updating last.
struct BillboardShaderRun
{
	unsigned long long base = 0;
	unsigned long long last = 0;
	unsigned long long reused = 0;

	unsigned long long currentBase() const
	{
		return last == g_pipelineRevision ? base : 0;
	}
};
BillboardShaderRun g_billboardShaders;
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
// Only non-world transforms, shader registers, clip planes and reset
// invalidate the constants outside the world and material-to-ambient ranges.
bool g_meshConstantsCurrent = false;
// Pending writes target the live image only. A held snapshot remains
// byte-stable even if a nested command resets the entire domain.
static_assert(LEGACY_TEXTURE_STAGE_COUNT == 8 &&
	LEGACY_TRANSFORM_COUNT - LEGACY_TRANSFORM_TEXTURE0 == LEGACY_TEXTURE_STAGE_COUNT,
	"mesh texture dirty mask");
unsigned int g_meshDirtyTextures = 0;
LegacyLogicalState g_meshSnapshot;
bool g_meshInUse = false;
unsigned long long g_meshPacketBase = 0;
unsigned long long g_meshFactoredConstants = 0;
#endif
#endif

// All non-world writes invalidate reuse. Exact no-op setters need no write.
// Never modify an outstanding snapshot, even during a reentrant reset.
LegacyLogicalState &editTrackedState()
{
#ifdef _WIN64
	g_shadowDirty = g_shadowBaseDirty = true;
	if (g_pipelineRevision != ~0ULL)
		++g_pipelineRevision;
#endif
	return g_liveState;
}

// Revalidate only the affected billboard fields when next acquired. The
// ordinary non-world revision still changes on each publication.
void invalidateLighting()
{
#ifdef _WIN64
	if (g_lightingRevision != ~0ULL)
		++g_lightingRevision;
	g_shadowDirty = true;
	g_billboards[0].lightingCurrent = g_billboards[1].lightingCurrent = false;
#endif
}

LegacyFixedFunctionConstants &editTrackedConstants()
{
#ifdef _WIN64
	g_shadowDirty = g_shadowBaseDirty = true;
	g_billboards[0].constantsCurrent = g_billboards[1].constantsCurrent = false;
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	g_meshConstantsCurrent = false;
#endif
#endif
	return g_liveState.constants;
}

unsigned int &editTrackedPresence()
{
#ifdef _WIN64
	g_shadowDirty = g_shadowBaseDirty = true;
#endif
	return g_liveState.texturePresenceMask;
}
bool g_trackedPipelineStateValid = false;
bool g_legacyStatePublicationFailed = false;
TextureBaseClass *g_publishedRenderTextures[LEGACY_TEXTURE_STAGE_COUNT] = { 0 };
unsigned int g_renderTextureUseCount = 0;
}

RenderFloat4::RenderFloat4() : x(0.0f), y(0.0f), z(0.0f), w(0.0f) {}

RenderFloat4::RenderFloat4(float xValue, float yValue, float zValue,
	float wValue) : x(xValue), y(yValue), z(zValue), w(wValue)
{
}

RenderMatrix4::RenderMatrix4()
{
	setIdentity();
}

void RenderMatrix4::setIdentity()
{
#ifdef _WIN64
	static const float identity[16] = {
		1, 0, 0, 0,
		0, 1, 0, 0,
		0, 0, 1, 0,
		0, 0, 0, 1
	};
	memcpy(values, identity, sizeof(values));
#else
	for (unsigned int index = 0; index < 16; ++index)
	{
		values[index] = 0.0f;
	}
	values[0] = 1.0f;
	values[5] = 1.0f;
	values[10] = 1.0f;
	values[15] = 1.0f;
#endif
}

LegacyBlendState::LegacyBlendState() :
	blendEnable(false), sourceColor(RENDER_BLEND_ONE),
	destinationColor(RENDER_BLEND_ZERO), colorOperation(RENDER_BLEND_ADD),
	sourceAlpha(RENDER_BLEND_ONE), destinationAlpha(RENDER_BLEND_ZERO),
	alphaOperation(RENDER_BLEND_ADD), colorWriteMask(0x0fU)
{
}

LegacyDepthStencilState::LegacyDepthStencilState() :
	depthEnable(true), depthWrite(true), depthFunction(RENDER_COMPARE_LESS_EQUAL),
	stencilEnable(false), stencilReadMask(0xffU), stencilWriteMask(0xffU),
	stencilReference(0), stencilFunction(RENDER_COMPARE_ALWAYS),
	stencilFail(RENDER_STENCIL_KEEP), stencilDepthFail(RENDER_STENCIL_KEEP),
	stencilPass(RENDER_STENCIL_KEEP)
{
}

LegacyRasterizerState::LegacyRasterizerState() :
	fillMode(RENDER_FILL_SOLID), cullMode(RENDER_CULL_BACK),
	frontCounterClockwise(false), scissorEnable(false), depthBias(0),
	slopeScaledDepthBias(0.0f)
{
}

LegacySamplerState::LegacySamplerState() :
	addressU(RENDER_TEXTURE_ADDRESS_WRAP),
	addressV(RENDER_TEXTURE_ADDRESS_WRAP),
	addressW(RENDER_TEXTURE_ADDRESS_WRAP),
	minification(RENDER_TEXTURE_FILTER_LINEAR),
	magnification(RENDER_TEXTURE_FILTER_LINEAR),
	mipmapping(RENDER_TEXTURE_FILTER_LINEAR), maximumAnisotropy(1),
	maximumMipLevel(0), mipLodBias(0.0f), borderColor()
{
}

LegacyTextureStageState::LegacyTextureStageState() :
	colorOperation(RENDER_TEXTURE_OP_DISABLE),
	colorArgument0(RENDER_TEXTURE_ARG_CURRENT),
	colorArgument1(RENDER_TEXTURE_ARG_TEXTURE),
	colorArgument2(RENDER_TEXTURE_ARG_DIFFUSE),
	alphaOperation(RENDER_TEXTURE_OP_DISABLE),
	alphaArgument0(RENDER_TEXTURE_ARG_CURRENT),
	alphaArgument1(RENDER_TEXTURE_ARG_TEXTURE),
	alphaArgument2(RENDER_TEXTURE_ARG_DIFFUSE),
	colorArgument0Complement(false), colorArgument0AlphaReplicate(false),
	colorArgument1Complement(false), colorArgument1AlphaReplicate(false),
	colorArgument2Complement(false), colorArgument2AlphaReplicate(false),
	alphaArgument0Complement(false), alphaArgument0AlphaReplicate(false),
	alphaArgument1Complement(false), alphaArgument1AlphaReplicate(false),
	alphaArgument2Complement(false), alphaArgument2AlphaReplicate(false),
	resultArgument(RENDER_TEXTURE_ARG_CURRENT), textureCoordinateIndex(0),
	cameraSpacePosition(false), cameraSpaceNormal(false),
	cameraSpaceReflectionVector(false), textureTransformEnable(false),
	projectedCoordinates(false), textureTransformCount(0),
	bumpEnvironmentMatrix00(1.0f),
	bumpEnvironmentMatrix01(0.0f), bumpEnvironmentMatrix10(0.0f),
	bumpEnvironmentMatrix11(1.0f), bumpEnvironmentLuminanceScale(1.0f),
	bumpEnvironmentLuminanceOffset(0.0f), sampler()
{
}

#ifdef _WIN64
// Construct all eight stages once using the ordinary member initializers.
// Use a local static since tracked state is itself initialized before main.
// The delegating constructor copies a complete independent value each time.
const LegacyPipelineState &LegacyPipelineState::Defaults()
{
	static const LegacyPipelineState defaults(InitializeDefaults{});
	return defaults;
}

LegacyPipelineState::LegacyPipelineState() : LegacyPipelineState(Defaults()) {}

LegacyPipelineState::LegacyPipelineState(InitializeDefaults) :
#else
LegacyPipelineState::LegacyPipelineState() :
#endif
	shaderBits(0), pixelProgram(RENDER_LEGACY_PIXEL_FIXED_FUNCTION),
	vertexProgram(RENDER_LEGACY_VERTEX_FIXED_FUNCTION), blend(),
	depthStencil(), rasterizer(),
	fogMode(RENDER_FOG_DISABLED), rangeFogEnable(false),
	secondaryGradientEnable(false),
	nPatchEnable(false), lightingEnable(false),
	normalizeNormals(false), alphaTestEnable(false),
	alphaFunction(RENDER_COMPARE_ALWAYS), alphaReference(0), textureFactor(0),
	clipPlaneEnableMask(0),
	ambientMaterialSource(RENDER_MATERIAL_SOURCE_MATERIAL),
	diffuseMaterialSource(RENDER_MATERIAL_SOURCE_COLOR1),
	emissiveMaterialSource(RENDER_MATERIAL_SOURCE_MATERIAL),
	specularMaterialSource(RENDER_MATERIAL_SOURCE_COLOR2)
{
	textureStages[0].colorOperation = RENDER_TEXTURE_OP_MODULATE;
	textureStages[0].alphaOperation = RENDER_TEXTURE_OP_MODULATE;
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		textureStages[stage].textureCoordinateIndex = stage;
	}
}

LegacyMaterialState::LegacyMaterialState() :
	diffuse(1.0f, 1.0f, 1.0f, 1.0f),
	ambient(1.0f, 1.0f, 1.0f, 1.0f), specular(), emissive(),
	specularPower(0.0f)
{
}

LegacyVertexMaterialState::LegacyVertexMaterialState() :
	material(), lightingEnable(false),
	ambientMaterialSource(RENDER_MATERIAL_SOURCE_MATERIAL),
	diffuseMaterialSource(RENDER_MATERIAL_SOURCE_MATERIAL),
	emissiveMaterialSource(RENDER_MATERIAL_SOURCE_MATERIAL),
	textureStageResetMask(0)
{
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		textureCoordinateIndex[stage] = stage;
	}
}

LegacyLightState::LegacyLightState() :
	enabled(false), type(RENDER_LIGHT_DIRECTIONAL), diffuse(), specular(),
	ambient(), position(0.0f, 0.0f, 0.0f, 1.0f),
	direction(0.0f, 0.0f, 1.0f, 0.0f), range(0.0f), falloff(1.0f),
	attenuation0(1.0f), attenuation1(0.0f), attenuation2(0.0f),
	theta(0.0f), phi(0.0f)
{
}

LegacyFogConstants::LegacyFogConstants() :
	enabled(false), color(), start(0.0f), end(1.0f), density(1.0f)
{
}

LegacyFixedFunctionConstants::LegacyFixedFunctionConstants() :
	world(), view(), projection(), material(), fog(),
	globalAmbient(0.0f, 0.0f, 0.0f, 1.0f)
{
	// Keep an uninitialized-but-enabled legacy clip plane on the accepted side
	// of the plane. This prevents a neutral state from clipping the whole
	// frame before the caller supplies its equation.
	for (unsigned int index = 0; index < LEGACY_CLIP_PLANE_COUNT; ++index)
	{
		clipPlanes[index] = RenderFloat4(0.0f, 0.0f, 0.0f, 1.0f);
	}
}

LegacyLogicalState::LegacyLogicalState() :
	pipeline(), constants(), texturePresenceMask(0) {}

LegacyShaderKey::LegacyShaderKey()
{
	for (unsigned int index = 0; index < WORD_COUNT; ++index)
	{
		words[index] = 0;
	}
}

bool LegacyShaderKey::operator==(const LegacyShaderKey &other) const
{
	for (unsigned int index = 0; index < WORD_COUNT; ++index)
	{
		if (words[index] != other.words[index])
		{
			return false;
		}
	}
	return true;
}

bool LegacyShaderKey::operator!=(const LegacyShaderKey &other) const
{
	return !(*this == other);
}

LegacyShaderKey BuildLegacyShaderKey(const LegacyPipelineState &state,
	unsigned int vertexFormat, unsigned int texturePresenceMask)
{
	LegacyShaderKey key;
	key.words[0] = state.shaderBits;
	key.words[1] = vertexFormat;
	key.words[2] = (texturePresenceMask & 0xffU) |
		(static_cast<unsigned int>(state.fogMode) << 8) |
		(static_cast<unsigned int>(state.lightingEnable) << 12) |
		(static_cast<unsigned int>(state.normalizeNormals) << 13) |
		(static_cast<unsigned int>(state.alphaTestEnable) << 14) |
		(static_cast<unsigned int>(state.alphaFunction) << 15) |
		(static_cast<unsigned int>(state.pixelProgram) << 24);
	key.words[19] = static_cast<unsigned int>(state.vertexProgram);

	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		const LegacyTextureStageState &textureStage = state.textureStages[stage];
		const unsigned int firstWord = 3 + (stage * 2);
		key.words[firstWord] =
			static_cast<unsigned int>(textureStage.colorOperation) |
			(static_cast<unsigned int>(textureStage.colorArgument0) << 5) |
			(static_cast<unsigned int>(textureStage.colorArgument1) << 8) |
			(static_cast<unsigned int>(textureStage.colorArgument2) << 11) |
			(static_cast<unsigned int>(textureStage.alphaOperation) << 14) |
			(static_cast<unsigned int>(textureStage.alphaArgument0) << 19) |
			(static_cast<unsigned int>(textureStage.alphaArgument1) << 22) |
			(static_cast<unsigned int>(textureStage.alphaArgument2) << 25) |
			((textureStage.textureCoordinateIndex & 0x0fU) << 28);
		key.words[firstWord + 1] =
			static_cast<unsigned int>(textureStage.projectedCoordinates) |
			(static_cast<unsigned int>(textureStage.colorArgument0Complement) << 1) |
			(static_cast<unsigned int>(textureStage.colorArgument0AlphaReplicate) << 2) |
			(static_cast<unsigned int>(textureStage.colorArgument1Complement) << 3) |
			(static_cast<unsigned int>(textureStage.colorArgument1AlphaReplicate) << 4) |
			(static_cast<unsigned int>(textureStage.colorArgument2Complement) << 5) |
			(static_cast<unsigned int>(textureStage.colorArgument2AlphaReplicate) << 6) |
			(static_cast<unsigned int>(textureStage.alphaArgument0Complement) << 7) |
			(static_cast<unsigned int>(textureStage.alphaArgument0AlphaReplicate) << 8) |
			(static_cast<unsigned int>(textureStage.alphaArgument1Complement) << 9) |
			(static_cast<unsigned int>(textureStage.alphaArgument1AlphaReplicate) << 10) |
			(static_cast<unsigned int>(textureStage.alphaArgument2Complement) << 11) |
			(static_cast<unsigned int>(textureStage.alphaArgument2AlphaReplicate) << 12) |
			(static_cast<unsigned int>(textureStage.resultArgument) << 13) |
			(static_cast<unsigned int>(textureStage.textureTransformEnable) << 14) |
			(static_cast<unsigned int>(textureStage.cameraSpacePosition) << 15) |
			(static_cast<unsigned int>(textureStage.cameraSpaceNormal) << 16) |
			(static_cast<unsigned int>(
				textureStage.cameraSpaceReflectionVector) << 17) |
			((textureStage.textureTransformCount & 7U) << 18);
	}
	key.words[2] |= static_cast<unsigned int>(state.secondaryGradientEnable) << 22;
	key.words[2] |= static_cast<unsigned int>(state.nPatchEnable) << 23;
	return key;
}

namespace
{
unsigned int legacyField(unsigned int bits, unsigned int shift,
	unsigned int mask)
{
	return (bits >> shift) & mask;
}

void setTextureOperation(LegacyTextureStageState *stage,
	RenderTextureOperation colorOperation, RenderTextureArgument colorArgument1,
	RenderTextureArgument colorArgument2,
	RenderTextureOperation alphaOperation, RenderTextureArgument alphaArgument1,
	RenderTextureArgument alphaArgument2)
{
	stage->colorOperation = colorOperation;
	stage->colorArgument1 = colorArgument1;
	stage->colorArgument2 = colorArgument2;
	stage->alphaOperation = alphaOperation;
	stage->alphaArgument1 = alphaArgument1;
	stage->alphaArgument2 = alphaArgument2;
}

// Requires a freshly default-initialized pipeline. Tracking callers already
// construct one, so avoid resetting all eight texture stages a second time.
bool decodeFreshLegacyShaderBits(unsigned int shaderBits,
	LegacyPipelineState *state)
{
	const unsigned int depthCompare = legacyField(shaderBits, 0, 7);
	const unsigned int depthWrite = legacyField(shaderBits, 3, 1);
	const unsigned int colorWrite = legacyField(shaderBits, 4, 1);
	const unsigned int destinationBlend = legacyField(shaderBits, 5, 7);
	const unsigned int fog = legacyField(shaderBits, 8, 3);
	const unsigned int primaryGradient = legacyField(shaderBits, 10, 7);
	const unsigned int secondaryGradient = legacyField(shaderBits, 13, 1);
	const unsigned int sourceBlend = legacyField(shaderBits, 14, 3);
	const unsigned int texturing = legacyField(shaderBits, 16, 1);
	const unsigned int nPatch = legacyField(shaderBits, 17, 1);
	const unsigned int alphaTest = legacyField(shaderBits, 18, 1);
	const unsigned int cull = legacyField(shaderBits, 19, 1);
	const unsigned int detailColor = legacyField(shaderBits, 20, 15);
	const unsigned int detailAlpha = legacyField(shaderBits, 24, 7);
	if (destinationBlend > 5 || primaryGradient > 5 ||
		detailColor > 12 || detailAlpha > 3)
	{
		return false;
	}

	state->shaderBits = shaderBits;
	state->depthStencil.depthFunction =
		static_cast<RenderCompareFunction>(depthCompare);
	state->depthStencil.depthWrite = depthWrite != 0;
	state->rasterizer.cullMode = cull != 0 ? RENDER_CULL_BACK : RENDER_CULL_NONE;
	state->secondaryGradientEnable = secondaryGradient != 0;
	state->nPatchEnable = nPatch != 0;

	static const RenderBlendFactor sourceBlendFactors[4] = {
		RENDER_BLEND_ZERO, RENDER_BLEND_ONE, RENDER_BLEND_SOURCE_ALPHA,
		RENDER_BLEND_INVERSE_SOURCE_ALPHA
	};
	static const RenderBlendFactor destinationBlendFactors[6] = {
		RENDER_BLEND_ZERO, RENDER_BLEND_ONE, RENDER_BLEND_SOURCE_COLOR,
		RENDER_BLEND_INVERSE_SOURCE_COLOR, RENDER_BLEND_SOURCE_ALPHA,
		RENDER_BLEND_INVERSE_SOURCE_ALPHA
	};
	state->blend.sourceColor = sourceBlendFactors[sourceBlend];
	state->blend.destinationColor = destinationBlendFactors[destinationBlend];
	if (colorWrite == 0)
	{
		state->blend.sourceColor = RENDER_BLEND_ZERO;
		state->blend.destinationColor = RENDER_BLEND_ONE;
		state->blend.colorWriteMask = 0;
	}
	state->blend.sourceAlpha = state->blend.sourceColor;
	state->blend.destinationAlpha = state->blend.destinationColor;
	state->blend.blendEnable = state->blend.sourceColor != RENDER_BLEND_ONE ||
		state->blend.destinationColor != RENDER_BLEND_ZERO;

	state->alphaTestEnable = alphaTest != 0;
	if (state->alphaTestEnable)
	{
		if (state->blend.sourceColor == RENDER_BLEND_INVERSE_SOURCE_ALPHA)
		{
			state->alphaReference = 0xffU - 0x60U;
			state->alphaFunction = RENDER_COMPARE_LESS_EQUAL;
		}
		else
		{
			state->alphaReference = 0x60U;
			state->alphaFunction = RENDER_COMPARE_GREATER_EQUAL;
		}
	}

	switch (fog)
	{
	case 1: state->fogMode = RENDER_FOG_LINEAR; break;
	case 2: state->fogMode = RENDER_FOG_SCALE_FRAGMENT; break;
	case 3: state->fogMode = RENDER_FOG_WHITE; break;
	default: state->fogMode = RENDER_FOG_DISABLED; break;
	}

	LegacyTextureStageState *primary = &state->textureStages[0];
	if (texturing != 0)
	{
		switch (primaryGradient)
		{
		case 0:
			setTextureOperation(primary, RENDER_TEXTURE_OP_SELECT_ARGUMENT_1,
				RENDER_TEXTURE_ARG_TEXTURE, RENDER_TEXTURE_ARG_CURRENT,
				RENDER_TEXTURE_OP_SELECT_ARGUMENT_1,
				RENDER_TEXTURE_ARG_TEXTURE, RENDER_TEXTURE_ARG_CURRENT);
			break;
		case 2:
			setTextureOperation(primary, RENDER_TEXTURE_OP_ADD,
				RENDER_TEXTURE_ARG_TEXTURE, RENDER_TEXTURE_ARG_DIFFUSE,
				RENDER_TEXTURE_OP_MODULATE,
				RENDER_TEXTURE_ARG_TEXTURE, RENDER_TEXTURE_ARG_DIFFUSE);
			break;
		case 3:
			setTextureOperation(primary, RENDER_TEXTURE_OP_BUMP_ENVIRONMENT,
				RENDER_TEXTURE_ARG_TEXTURE, RENDER_TEXTURE_ARG_DIFFUSE,
				RENDER_TEXTURE_OP_DISABLE,
				RENDER_TEXTURE_ARG_TEXTURE, RENDER_TEXTURE_ARG_CURRENT);
			break;
		case 4:
			setTextureOperation(primary,
				RENDER_TEXTURE_OP_BUMP_ENVIRONMENT_LUMINANCE,
				RENDER_TEXTURE_ARG_TEXTURE, RENDER_TEXTURE_ARG_DIFFUSE,
				RENDER_TEXTURE_OP_DISABLE,
				RENDER_TEXTURE_ARG_TEXTURE, RENDER_TEXTURE_ARG_CURRENT);
			break;
		case 5:
			setTextureOperation(primary, RENDER_TEXTURE_OP_MODULATE_2X,
				RENDER_TEXTURE_ARG_TEXTURE, RENDER_TEXTURE_ARG_DIFFUSE,
				RENDER_TEXTURE_OP_MODULATE,
				RENDER_TEXTURE_ARG_TEXTURE, RENDER_TEXTURE_ARG_DIFFUSE);
			break;
		default:
			setTextureOperation(primary, RENDER_TEXTURE_OP_MODULATE,
				RENDER_TEXTURE_ARG_TEXTURE, RENDER_TEXTURE_ARG_DIFFUSE,
				RENDER_TEXTURE_OP_MODULATE,
				RENDER_TEXTURE_ARG_TEXTURE, RENDER_TEXTURE_ARG_DIFFUSE);
			break;
		}
	}
	else if (primaryGradient == 0)
	{
		setTextureOperation(primary, RENDER_TEXTURE_OP_DISABLE,
			RENDER_TEXTURE_ARG_TEXTURE, RENDER_TEXTURE_ARG_CURRENT,
			RENDER_TEXTURE_OP_DISABLE,
			RENDER_TEXTURE_ARG_TEXTURE, RENDER_TEXTURE_ARG_CURRENT);
	}
	else
	{
		setTextureOperation(primary, RENDER_TEXTURE_OP_SELECT_ARGUMENT_2,
			RENDER_TEXTURE_ARG_TEXTURE, RENDER_TEXTURE_ARG_DIFFUSE,
			RENDER_TEXTURE_OP_SELECT_ARGUMENT_2,
			RENDER_TEXTURE_ARG_TEXTURE, RENDER_TEXTURE_ARG_DIFFUSE);
	}

	LegacyTextureStageState *detail = &state->textureStages[1];
	if (texturing != 0)
	{
		static const RenderTextureOperation detailColorOperations[13] = {
			RENDER_TEXTURE_OP_DISABLE, RENDER_TEXTURE_OP_SELECT_ARGUMENT_1,
			RENDER_TEXTURE_OP_MODULATE, RENDER_TEXTURE_OP_ADD_SMOOTH,
			RENDER_TEXTURE_OP_ADD, RENDER_TEXTURE_OP_SUBTRACT,
			RENDER_TEXTURE_OP_SUBTRACT, RENDER_TEXTURE_OP_BLEND_TEXTURE_ALPHA,
			RENDER_TEXTURE_OP_BLEND_CURRENT_ALPHA, RENDER_TEXTURE_OP_ADD_SIGNED,
			RENDER_TEXTURE_OP_ADD_SIGNED_2X, RENDER_TEXTURE_OP_MODULATE_2X,
			RENDER_TEXTURE_OP_MODULATE_ALPHA_ADD_COLOR
		};
		static const RenderTextureOperation detailAlphaOperations[4] = {
			RENDER_TEXTURE_OP_DISABLE, RENDER_TEXTURE_OP_SELECT_ARGUMENT_1,
			RENDER_TEXTURE_OP_MODULATE, RENDER_TEXTURE_OP_ADD_SMOOTH
		};
		detail->colorOperation = detailColorOperations[detailColor];
		detail->colorArgument1 = detailColor == 6 ?
			RENDER_TEXTURE_ARG_CURRENT : RENDER_TEXTURE_ARG_TEXTURE;
		detail->colorArgument2 = detailColor == 6 ?
			RENDER_TEXTURE_ARG_TEXTURE : RENDER_TEXTURE_ARG_CURRENT;
		if (detailColor == 12)
		{
			detail->colorArgument1 = RENDER_TEXTURE_ARG_CURRENT;
			detail->colorArgument2 = RENDER_TEXTURE_ARG_TEXTURE;
		}
		detail->alphaOperation = detailAlphaOperations[detailAlpha];
		detail->alphaArgument1 = RENDER_TEXTURE_ARG_TEXTURE;
		detail->alphaArgument2 = RENDER_TEXTURE_ARG_CURRENT;
		if (detail->colorOperation != RENDER_TEXTURE_OP_DISABLE &&
			detail->alphaOperation == RENDER_TEXTURE_OP_DISABLE)
		{
			detail->alphaOperation = RENDER_TEXTURE_OP_SELECT_ARGUMENT_2;
		}
		else if (detail->colorOperation == RENDER_TEXTURE_OP_DISABLE &&
			detail->alphaOperation != RENDER_TEXTURE_OP_DISABLE)
		{
			detail->colorOperation = RENDER_TEXTURE_OP_SELECT_ARGUMENT_2;
		}
	}
	return true;
}
}

bool DecodeLegacyShaderBits(unsigned int shaderBits,
	LegacyPipelineState *state)
{
	if (state == 0)
	{
		return false;
	}

	*state = LegacyPipelineState();
	return decodeFreshLegacyShaderBits(shaderBits, state);
}

void ResetTrackedLegacyState()
{
	// A whole-state replacement includes the constants as well as the pipeline.
	(void)editTrackedConstants();
	invalidateLighting();
	editTrackedState() = LegacyLogicalState();
	g_trackedPipelineStateValid = false;
	g_legacyStatePublicationFailed = false;
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		g_publishedRenderTextures[stage] = 0;
	}
	g_renderTextureUseCount = 0;
}

void SeedTrackedLegacyPipelineState()
{
	editTrackedState().pipeline = LegacyPipelineState();
	g_trackedPipelineStateValid = true;
}

void ResetLegacyStatePublicationFailure()
{
	g_legacyStatePublicationFailed = false;
}

void MarkLegacyStatePublicationFailure()
{
	g_legacyStatePublicationFailed = true;
}

bool HasLegacyStatePublicationFailure()
{
	return g_legacyStatePublicationFailed;
}

namespace
{
void mergeTrackedShaderFields(const LegacyPipelineState &decoded)
{
	// ShaderClass owns only this subset of legacy state. Decoding into a fresh
	// LegacyPipelineState and replacing the whole tracked pipeline erases live
	// lighting, material sources, texture factor, clipping, stencil, fill and
	// depth-bias state.  The retail Set_Shader path never resets those values.
	LegacyPipelineState &current = editTrackedState().pipeline;
	current.shaderBits = decoded.shaderBits;
	// ShaderClass::Apply controls blend enable and, when blending is active,
	// the source/destination factors.  It does not touch BLENDOP,
	// COLORWRITEENABLE, or the retained factors for an opaque shader.
	current.blend.blendEnable = decoded.blend.blendEnable;
	if (decoded.blend.blendEnable)
	{
		current.blend.sourceColor = decoded.blend.sourceColor;
		current.blend.destinationColor = decoded.blend.destinationColor;
		current.blend.sourceAlpha = decoded.blend.sourceAlpha;
		current.blend.destinationAlpha = decoded.blend.destinationAlpha;
	}
	current.depthStencil.depthWrite = decoded.depthStencil.depthWrite;
	current.depthStencil.depthFunction = decoded.depthStencil.depthFunction;
	current.rasterizer.cullMode = decoded.rasterizer.cullMode;
	current.fogMode = decoded.fogMode;
	current.secondaryGradientEnable = decoded.secondaryGradientEnable;
	current.nPatchEnable = decoded.nPatchEnable;
	current.alphaTestEnable = decoded.alphaTestEnable;
	if (decoded.alphaTestEnable)
	{
		current.alphaFunction = decoded.alphaFunction;
		current.alphaReference = decoded.alphaReference;
	}
}
}

void TrackLegacyShaderBits(unsigned int shaderBits)
{
	LegacyPipelineState decoded;
	g_trackedPipelineStateValid = decodeFreshLegacyShaderBits(shaderBits, &decoded);
	if (g_trackedPipelineStateValid)
	{
		mergeTrackedShaderFields(decoded);
	}
}

#ifdef _WIN64
static void publishNativeShader(const LegacyPipelineState &decoded, bool frontCounterClockwise)
{
	mergeTrackedShaderFields(decoded);
	LegacyPipelineState &current = editTrackedState().pipeline;
	// The legacy adapter publishes combiners separately after shader bits.
	// Native ShaderClass delegates the whole operation here, including the
	// primary/detail stages that must replace scene-specific shroud effects.
	// Keep material coordinate generation and texture-owned samplers intact.
	for (unsigned int stage = 0; stage < 2; ++stage)
	{
		LegacyTextureStageState &target = current.textureStages[stage];
		const LegacyTextureStageState &source = decoded.textureStages[stage];
		target.colorOperation = source.colorOperation;
		target.colorArgument1 = source.colorArgument1;
		target.colorArgument2 = source.colorArgument2;
		target.colorArgument1Complement = source.colorArgument1Complement;
		target.colorArgument1AlphaReplicate = source.colorArgument1AlphaReplicate;
		target.colorArgument2Complement = source.colorArgument2Complement;
		target.colorArgument2AlphaReplicate = source.colorArgument2AlphaReplicate;
		target.alphaOperation = source.alphaOperation;
		target.alphaArgument1 = source.alphaArgument1;
		target.alphaArgument2 = source.alphaArgument2;
		target.alphaArgument1Complement = source.alphaArgument1Complement;
		target.alphaArgument1AlphaReplicate = source.alphaArgument1AlphaReplicate;
		target.alphaArgument2Complement = source.alphaArgument2Complement;
		target.alphaArgument2AlphaReplicate = source.alphaArgument2AlphaReplicate;
	}
	current.rasterizer.frontCounterClockwise = frontCounterClockwise;
	g_trackedPipelineStateValid = true;
}

bool TryTrackNativeShaderBits(unsigned int shaderBits, bool frontCounterClockwise)
{
	const unsigned long long base = g_trackedPipelineStateValid && !g_legacyStatePublicationFailed ?
		g_billboardShaders.currentBase() : 0;
	if (base && !g_activeBillboard && g_pipelineRevision < ~0ULL - 2ULL)
	{
		for (BillboardSlot &slot : g_billboards)
		{
			const LegacyPipelineState &saved = slot.state.pipeline;
			if (slot.shaderBase != base || saved.shaderBits != shaderBits ||
				saved.rasterizer.frontCounterClockwise != frontCounterClockwise)
				continue;
			// The two ordinary edits still publish all fields and invalidate
			// previous proofs. The untouched fields date to the same base, so
			// this slot now matches without comparing eight stages again.
			publishNativeShader(saved, frontCounterClockwise);
			slot.pipelineRevision = g_pipelineRevision;
			g_billboardShaders.last = g_billboardShaders.reused = g_pipelineRevision;
			return true;
		}
	}

	LegacyPipelineState decoded;
	if (!decodeFreshLegacyShaderBits(shaderBits, &decoded))
		return false;

	publishNativeShader(decoded, frontCounterClockwise);
	// With blending enabled and alpha testing disabled every shader
	// replaces the blend factors and retains the alpha comparison and
	// reference. Any other write mask ends the run.
	if (decoded.blend.blendEnable && !decoded.alphaTestEnable && g_pipelineRevision != ~0ULL)
	{
		g_billboardShaders.base = base ? base : g_pipelineRevision;
		g_billboardShaders.last = g_pipelineRevision;
	}
	return true;
}

void TrackNativeFrontFaceIfValid(bool frontCounterClockwise)
{
	if (g_trackedPipelineStateValid)
	{
		// ShaderClass::Apply always publishes winding before the bits.
		// Keep the new revision (all prior draw proofs expire), but an
		// identical value does not change any field in the shader run.
		const bool continues = g_billboardShaders.currentBase() &&
			!g_legacyStatePublicationFailed && !g_activeBillboard &&
			g_trackedLogicalState.pipeline.rasterizer.frontCounterClockwise == frontCounterClockwise;
		editTrackedState().pipeline.rasterizer.frontCounterClockwise = frontCounterClockwise;
		if (continues && g_pipelineRevision != ~0ULL)
			g_billboardShaders.last = g_pipelineRevision;
	}
}
#endif

void TrackLegacyPixelProgram(RenderLegacyPixelProgram program)
{
	if (program < RENDER_LEGACY_PIXEL_FIXED_FUNCTION ||
		program > RENDER_LEGACY_PIXEL_PROFILER_SWIZZLE)
	{
		program = RENDER_LEGACY_PIXEL_FIXED_FUNCTION;
	}
	editTrackedState().pipeline.pixelProgram = program;
	g_trackedPipelineStateValid = true;
}

void TrackLegacyVertexProgram(RenderLegacyVertexProgram program)
{
	if (program < RENDER_LEGACY_VERTEX_FIXED_FUNCTION ||
		program > RENDER_LEGACY_VERTEX_WATER_SEA)
	{
		program = RENDER_LEGACY_VERTEX_FIXED_FUNCTION;
	}
#ifdef _WIN64
	if (g_trackedPipelineStateValid && g_trackedLogicalState.pipeline.vertexProgram == program)
		return;
#endif
	editTrackedState().pipeline.vertexProgram = program;
	g_trackedPipelineStateValid = true;
}

void TrackLegacyCullState(bool enabled, bool frontCounterClockwise)
{
	editTrackedState().pipeline.rasterizer.cullMode = enabled ?
		RENDER_CULL_BACK : RENDER_CULL_NONE;
	editTrackedState().pipeline.rasterizer.frontCounterClockwise =
		frontCounterClockwise;
}

void TrackLegacyPipelineState(const LegacyPipelineState &state)
{
	editTrackedState().pipeline = state;
	g_trackedPipelineStateValid = true;
}

bool HasTrackedLegacyPipelineState()
{
	return g_trackedPipelineStateValid;
}

bool GetTrackedLegacyPipelineState(LegacyPipelineState *state)
{
	if (state == 0 || !g_trackedPipelineStateValid)
	{
		return false;
	}
	*state = g_trackedLogicalState.pipeline;
	return true;
}

#ifdef _WIN64
LegacyPipelineState &LegacyPipelineState::BeginValidatedEdit()
{
	LegacyPipelineState &pipeline = editTrackedState().pipeline;
	if (!g_trackedPipelineStateValid)
	{
		pipeline = LegacyPipelineState();
		g_trackedPipelineStateValid = true;
	}
	return pipeline;
}

bool LegacyBillboardPipeline::Capture()
{
	revision = 0;
	if (!g_trackedPipelineStateValid || g_legacyStatePublicationFailed ||
		g_pipelineRevision == ~0ULL)
		return false;
	revision = g_pipelineRevision;
	shaderBits = g_trackedLogicalState.pipeline.shaderBits;
	return true;
}

bool LegacyBillboardPipeline::ReusedShaderPublication() const
{
	return g_trackedPipelineStateValid && !g_legacyStatePublicationFailed &&
		revision && revision == g_pipelineRevision && revision == g_billboardShaders.reused;
}

namespace
{
// Compare the complete matrix or material object representation, including
// signed zeros and NaN payloads. Never perform FP arithmetic on those bits.
template<class Value>
inline bool sameBillboardBytes(const Value &a, const Value &b)
{
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	static_assert(sizeof(Value) >= 64, "short billboard field");
	const unsigned char *left = reinterpret_cast<const unsigned char *>(&a);
	const unsigned char *right = reinterpret_cast<const unsigned char *>(&b);
	const auto difference = [&](size_t offset) {
		__m128i x, y;
		memcpy(&x, left + offset, 16);
		memcpy(&y, right + offset, 16);
		return _mm_xor_si128(x, y);
	};
	const __m128i lo = _mm_or_si128(difference(0), difference(16));
	const __m128i hi = _mm_or_si128(difference(32), difference(48));
	const __m128i equal = _mm_cmpeq_epi32(_mm_or_si128(lo, hi), _mm_setzero_si128());
	return _mm_movemask_epi8(equal) == 0xffff &&
		(sizeof(Value) == 64 || !memcmp(left + 64, right + 64, sizeof(Value) - 64));
#else
	return !memcmp(&a, &b, sizeof(Value));
#endif
}

inline bool billboardWorldIsIdentity()
{
	static const float identity[16] = {
		1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1
	};
	return sameBillboardBytes(g_trackedLogicalState.constants.world.values, identity);
}
}

bool MatchesTrackedBillboardView(const RenderMatrix4 &camera)
{
	return sameBillboardBytes(g_trackedLogicalState.constants.view.values, camera.values);
}

const LegacyPipelineState *LegacyBillboardPipeline::Current(const LegacyMaterialState &material) const
{
	const LegacyLogicalState &live = g_trackedLogicalState;
	if (!g_trackedPipelineStateValid || g_legacyStatePublicationFailed ||
		revision != g_pipelineRevision ||
		!billboardWorldIsIdentity() ||
		!sameBillboardBytes(live.constants.material, material))
		return 0;
	return &live.pipeline;
}
#endif

bool GetTrackedLegacyDepthBias(int *depthBias)
{
	if (depthBias == 0 || !g_trackedPipelineStateValid)
	{
		return false;
	}
	*depthBias = g_trackedLogicalState.pipeline.rasterizer.depthBias;
	return true;
}

bool TrackLegacyTransform(LegacyTransformSlot slot, const float *values)
{
	if (values == 0 || slot < LEGACY_TRANSFORM_WORLD ||
		slot >= LEGACY_TRANSFORM_COUNT)
	{
		return false;
	}
	RenderMatrix4 *target = 0;
	if (slot == LEGACY_TRANSFORM_WORLD)
	{
		target = &g_liveState.constants.world;
	}
	else if (slot == LEGACY_TRANSFORM_VIEW)
	{
		target = &g_liveState.constants.view;
	}
	else if (slot == LEGACY_TRANSFORM_PROJECTION)
	{
		target = &g_liveState.constants.projection;
	}
	else
	{
		target = &g_liveState.constants.textureTransforms[
			static_cast<unsigned int>(slot) - LEGACY_TRANSFORM_TEXTURE0];
	}
#ifdef _WIN64
	if (slot != LEGACY_TRANSFORM_WORLD)
	{
		g_shadowDirty = g_shadowBaseDirty = true;
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		if (g_meshConstantsCurrent && slot >= LEGACY_TRANSFORM_TEXTURE0 && MapperStreamEnabled())
			g_meshDirtyTextures |= 1U << (slot - LEGACY_TRANSFORM_TEXTURE0);
		else
			g_meshConstantsCurrent = false;
#endif
		// Billboard geometry was packed with the supplied camera. TryAcquire
		// checks that camera against the live view and publishes identity.
		// Projection and mapper transforms, in contrast, are captured as-is.
		if (slot != LEGACY_TRANSFORM_VIEW &&
			(g_billboards[0].constantsCurrent || g_billboards[1].constantsCurrent) &&
			memcmp(target->values, values, sizeof(target->values)))
			g_billboards[0].constantsCurrent = g_billboards[1].constantsCurrent = false;
	}
#endif
	for (unsigned int index = 0; index < 16; ++index)
	{
		target->values[index] = values[index];
	}
	return true;
}

bool GetTrackedLegacyTransform(LegacyTransformSlot slot,
	RenderMatrix4 *transform)
{
	if (transform == 0 || slot < LEGACY_TRANSFORM_WORLD ||
		slot >= LEGACY_TRANSFORM_COUNT)
	{
		return false;
	}
	if (slot == LEGACY_TRANSFORM_WORLD)
	{
		*transform = g_trackedLogicalState.constants.world;
	}
	else if (slot == LEGACY_TRANSFORM_VIEW)
	{
		*transform = g_trackedLogicalState.constants.view;
	}
	else if (slot == LEGACY_TRANSFORM_PROJECTION)
	{
		*transform = g_trackedLogicalState.constants.projection;
	}
	else
	{
		*transform = g_trackedLogicalState.constants.textureTransforms[
			static_cast<unsigned int>(slot) - LEGACY_TRANSFORM_TEXTURE0];
	}
	return true;
}

bool TrackLegacyVertexShaderConstants(unsigned int startRegister,
	const float *values, unsigned int registerCount)
{
	if (values == 0 || registerCount == 0 ||
		startRegister >= LEGACY_VERTEX_CONSTANT_COUNT ||
		registerCount > LEGACY_VERTEX_CONSTANT_COUNT - startRegister)
	{
		return false;
	}
	RenderFloat4 *registers = editTrackedConstants().vertexShaderConstants;
	for (unsigned int index = 0; index < registerCount; ++index)
	{
		RenderFloat4 &target = registers[startRegister + index];
		target.x = values[index * 4 + 0];
		target.y = values[index * 4 + 1];
		target.z = values[index * 4 + 2];
		target.w = values[index * 4 + 3];
	}
	return true;
}

bool TrackLegacyPixelShaderConstants(unsigned int startRegister,
	const float *values, unsigned int registerCount)
{
	if (values == 0 || registerCount == 0 ||
		startRegister >= LEGACY_PIXEL_CONSTANT_COUNT ||
		registerCount > LEGACY_PIXEL_CONSTANT_COUNT - startRegister)
	{
		return false;
	}
	RenderFloat4 *registers = editTrackedConstants().pixelShaderConstants;
	for (unsigned int index = 0; index < registerCount; ++index)
	{
		RenderFloat4 &target = registers[startRegister + index];
		target.x = values[index * 4 + 0];
		target.y = values[index * 4 + 1];
		target.z = values[index * 4 + 2];
		target.w = values[index * 4 + 3];
	}
	return true;
}

void TrackLegacyMaterial(const LegacyMaterialState &material)
{
#ifdef _WIN64
	g_shadowDirty = true;
	g_billboards[0].materialCurrent = g_billboards[1].materialCurrent = false;
#endif
	g_liveState.constants.material = material;
}

void TrackValidatedLegacyVertexMaterial(const LegacyVertexMaterialState &material)
{
	// An invalid tracker can still contain stale fields from a previous shader.
	// Seed only the pipeline. Constants and the publication latch survive.
	if (!g_trackedPipelineStateValid)
		SeedTrackedLegacyPipelineState();
	LegacyPipelineState &pipeline = editTrackedState().pipeline;
	pipeline.lightingEnable = material.lightingEnable;
	pipeline.ambientMaterialSource =
		material.ambientMaterialSource;
	pipeline.diffuseMaterialSource =
		material.diffuseMaterialSource;
	pipeline.emissiveMaterialSource =
		material.emissiveMaterialSource;
	for (unsigned int stage = 0;
		stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		if ((material.textureStageResetMask & (1U << stage)) != 0U)
		{
			LegacyTextureStageState &stageState =
				pipeline.textureStages[stage];
			// A material without a mapper resets coordinate generation only.
			// Combiners and samplers belong to shader/texture state and must
			// survive consecutive draws using the same cached ShaderClass.
			stageState.cameraSpacePosition = false;
			stageState.cameraSpaceNormal = false;
			stageState.cameraSpaceReflectionVector = false;
			stageState.textureTransformEnable = false;
			stageState.projectedCoordinates = false;
			stageState.textureTransformCount = 0;
			stageState.textureCoordinateIndex =
				material.textureCoordinateIndex[stage];
		}
	}
	TrackLegacyMaterial(material.material);
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
bool TryTrackOrdinaryMaterial(const LegacyVertexMaterialState &state)
{
	static_assert(LEGACY_TEXTURE_STAGE_COUNT == 8 && sizeof(RenderFloat4) == 16,
		"Material validation uses eight coordinate indices and four-float colors");
	constexpr unsigned int lastSource = static_cast<unsigned int>(RENDER_MATERIAL_SOURCE_COLOR2);
	if ((state.textureStageResetMask & ~255U) ||
		static_cast<unsigned int>(state.ambientMaterialSource) > lastSource ||
		static_cast<unsigned int>(state.diffuseMaterialSource) > lastSource ||
		static_cast<unsigned int>(state.emissiveMaterialSource) > lastSource)
		return false;
	// No FP evaluation on a miss. In particular, a denormal or signaling
	// NaN must reach the original ordered checks with unchanged MXCSR.
	const auto &m = state.material;
	unsigned int power;
	memcpy(&power, &m.specularPower, sizeof(power));
	power &= 0x7fffffffU;
	if ((power && power < 0x00800000U) || power >= 0x7f800000U) return false;
	using matrix_lanes::ExceptionalMatrixLanes;
	const auto first = _mm_or_si128(ExceptionalMatrixLanes(&m.diffuse.x),
		ExceptionalMatrixLanes(&m.ambient.x));
	const auto second = _mm_or_si128(ExceptionalMatrixLanes(&m.specular.x),
		ExceptionalMatrixLanes(&m.emissive.x));
	const auto uv = _mm_or_si128(
		_mm_loadu_si128(reinterpret_cast<const __m128i *>(state.textureCoordinateIndex)),
		_mm_loadu_si128(reinterpret_cast<const __m128i *>(state.textureCoordinateIndex + 4)));
	const auto invalid = _mm_andnot_si128(_mm_set1_epi32(7), uv);
	if (_mm_movemask_epi8(_mm_or_si128(first, second)) ||
		_mm_movemask_epi8(_mm_cmpeq_epi32(invalid, _mm_setzero_si128())) != 0xffff)
		return false;
	TrackValidatedLegacyVertexMaterial(state);
	return true;
}

bool TryTrackTextureCoordinate(unsigned int index, unsigned int coordinate,
	bool normal, bool position, bool reflection)
{
	if (!g_trackedPipelineStateValid || index >= LEGACY_TEXTURE_STAGE_COUNT ||
		coordinate >= LEGACY_TEXTURE_STAGE_COUNT) return false;
	// TrackLegacyTextureStage checks the resulting transform even when
	// only the UV source changed. Preserve its rejection without a write.
	const auto &current = g_trackedLogicalState.pipeline.textureStages[index];
	if (!IsLegacyProjectedTextureTransformValid(current.textureTransformCount,
		current.projectedCoordinates)) return false;
	auto &stage = editTrackedState().pipeline.textureStages[index];
	stage.textureCoordinateIndex = coordinate;
	stage.cameraSpaceNormal = normal;
	stage.cameraSpacePosition = position;
	stage.cameraSpaceReflectionVector = reflection;
	return true;
}

bool TryTrackTextureTransformMode(unsigned int index, unsigned int count, bool projected)
{
	if (!g_trackedPipelineStateValid || index >= LEGACY_TEXTURE_STAGE_COUNT ||
		!IsLegacyProjectedTextureTransformValid(count, projected)) return false;
	auto &stage = editTrackedState().pipeline.textureStages[index];
	stage.textureTransformCount = count;
	stage.textureTransformEnable = count != 0;
	stage.projectedCoordinates = projected;
	return true;
}
#endif

bool TrackLegacyLight(unsigned int index, const LegacyLightState &light)
{
	if (index >= LEGACY_LIGHT_COUNT)
	{
		return false;
	}
	invalidateLighting();
	g_liveState.constants.lights[index] = light;
	return true;
}

bool TrackLegacyTextureStage(unsigned int index,
	const LegacyTextureStageState &textureStage)
{
	if (index >= LEGACY_TEXTURE_STAGE_COUNT ||
		!IsLegacyProjectedTextureTransformValid(
			textureStage.textureTransformCount,
			textureStage.projectedCoordinates))
	{
		return false;
	}
	editTrackedState().pipeline.textureStages[index] = textureStage;
	return true;
}

bool GetTrackedLegacyTextureStage(unsigned int index,
	LegacyTextureStageState *textureStage)
{
	if (index >= LEGACY_TEXTURE_STAGE_COUNT || textureStage == 0)
	{
		return false;
	}
	*textureStage = g_trackedLogicalState.pipeline.textureStages[index];
	return true;
}

bool GetTrackedLegacyTextureStageIfValid(unsigned int index,
	LegacyTextureStageState *textureStage)
{
	if (index >= LEGACY_TEXTURE_STAGE_COUNT || textureStage == 0 ||
		!g_trackedPipelineStateValid)
	{
		return false;
	}
	*textureStage = g_trackedLogicalState.pipeline.textureStages[index];
	return true;
}

void Publish_Render_Texture_Stage(unsigned int stage,
	TextureBaseClass *texture)
{
	if (stage >= LEGACY_TEXTURE_STAGE_COUNT)
	{
		return;
	}
	g_publishedRenderTextures[stage] = texture;
	TrackLegacyTexturePresence(stage, texture != 0);
}

TextureBaseClass *Get_Published_Render_Texture_Stage(unsigned int stage)
{
	return stage < LEGACY_TEXTURE_STAGE_COUNT ?
		g_publishedRenderTextures[stage] : 0;
}

void Unpublish_Render_Texture(TextureBaseClass *texture)
{
	if (texture == 0)
	{
		return;
	}
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		if (g_publishedRenderTextures[stage] == texture)
		{
			Publish_Render_Texture_Stage(stage, 0);
		}
	}
}

void Record_Render_Texture_Use(TextureClass *texture)
{
	if (texture != 0)
	{
		++g_renderTextureUseCount;
	}
}

unsigned int Get_Render_Texture_Use_Count()
{
	return g_renderTextureUseCount;
}

bool TrackLegacyTexturePresence(unsigned int index, bool present)
{
	if (index >= LEGACY_TEXTURE_STAGE_COUNT)
	{
		return false;
	}
	const unsigned int bit = 1U << index;
	if (present)
	{
		editTrackedPresence() |= bit;
	}
	else
	{
		editTrackedPresence() &= ~bit;
	}
	return true;
}

void TrackLegacyFog(const LegacyFogConstants &fog)
{
	invalidateLighting();
	g_liveState.constants.fog = fog;
}

LegacyFogConstants GetTrackedLegacyFogOrDefault()
{
	return g_trackedPipelineStateValid ? g_trackedLogicalState.constants.fog : LegacyFogConstants();
}

bool TrackLegacyClipPlane(unsigned int index, const float *plane)
{
	if (plane == 0 || index >= LEGACY_CLIP_PLANE_COUNT)
	{
		return false;
	}
	RenderFloat4 &target = editTrackedConstants().clipPlanes[index];
	target.x = plane[0];
	target.y = plane[1];
	target.z = plane[2];
	target.w = plane[3];
	return true;
}

RenderFloat4 DecodeLegacyAmbientColor(unsigned int color)
{
	return RenderFloat4(
		static_cast<float>((color >> 16) & 0xffU) / 255.0f,
		static_cast<float>((color >> 8) & 0xffU) / 255.0f,
		static_cast<float>(color & 0xffU) / 255.0f,
		1.0f);
}

void TrackLegacyGlobalAmbient(const RenderFloat4 &ambient)
{
	invalidateLighting();
	g_liveState.constants.globalAmbient = ambient;
}

bool GetTrackedLegacyLogicalState(LegacyLogicalState *state)
{
	if (state == 0 || !g_trackedPipelineStateValid)
	{
		return false;
	}
	*state = g_trackedLogicalState;
	return true;
}

LegacyLogicalState CaptureTrackedLegacyLogicalState(bool &valid)
{
	valid = g_trackedPipelineStateValid;
	return g_trackedLogicalState;
}

void TrackValidatedLegacyLightEnvironment(const RenderFloat4 &ambient,
	const LegacyLightState *lights)
{
#ifdef _WIN64
	const LegacyFixedFunctionConstants &current = g_trackedLogicalState.constants;
	// Only compare when an outstanding identity could be preserved. Compare
	// every byte, including disabled lights, signed zero and NaN payloads.
	// Different padding can only cause an unnecessary invalidation.
	if (!g_shadowDirty &&
		memcmp(&ambient, &current.globalAmbient, sizeof(ambient)) == 0 &&
		memcmp(lights, current.lights, sizeof(current.lights)) == 0)
		return;
#endif
	invalidateLighting();
	LegacyFixedFunctionConstants &constants = g_liveState.constants;
	constants.globalAmbient = ambient;
	for (unsigned int i = 0; i < LEGACY_LIGHT_COUNT; ++i)
		constants.lights[i] = lights[i];
}

#ifdef _WIN64
const LegacyLogicalState *LegacyBillboardSnapshot::TryAcquire(const RenderMatrix4 &camera)
{
	const LegacyLogicalState &live = g_trackedLogicalState;
	if (g_activeBillboard || !g_trackedPipelineStateValid || g_legacyStatePublicationFailed ||
		g_pipelineRevision == ~0ULL || g_billboardIdentity == ~0ULL ||
		!billboardWorldIsIdentity() || !MatchesTrackedBillboardView(camera))
		return nullptr;

	for (BillboardSlot &slot : g_billboards)
	{
		if (!slot.constantsCurrent || slot.state.texturePresenceMask != live.texturePresenceMask)
			continue;
		if (!slot.materialCurrent)
		{
			if (!sameBillboardBytes(slot.state.constants.material, live.constants.material)) continue;
			slot.materialCurrent = true;
		}
		if (!slot.lightingCurrent)
		{
			// Include disabled slots, fog and the quantized global ambient.
			// A padding mismatch is a conservative cache miss.
			const size_t begin = offsetof(LegacyFixedFunctionConstants, lights);
			const size_t end = offsetof(LegacyFixedFunctionConstants, clipPlanes);
			if (memcmp(reinterpret_cast<const unsigned char *>(&slot.state.constants) + begin,
				reinterpret_cast<const unsigned char *>(&live.constants) + begin, end - begin))
				continue;
			slot.lightingCurrent = true;
		}
		if (slot.pipelineRevision != g_pipelineRevision)
		{
			// A shader transition can return to a prior pipeline. Compare every
			// field, including other stages and sampler policy, before reuse.
			if (slot.state.pipeline.shaderBits != live.pipeline.shaderBits ||
				memcmp(&slot.state.pipeline, &live.pipeline, sizeof(live.pipeline)))
				continue;
			slot.pipelineRevision = g_pipelineRevision;
			slot.shaderBase = g_billboardShaders.currentBase();
		}
		g_activeBillboard = &slot;
		acquired = true;
		return &slot.state;
	}
	static_assert(std::is_trivially_copyable<LegacyLogicalState>::value,
		"Billboard snapshots must preserve the complete draw state");
	BillboardSlot &slot = g_billboards[g_billboardIdentity % 2];
	memcpy(&slot.state, &live, sizeof(live));
	slot.state.constants.view.setIdentity();
	slot.pipelineRevision = g_pipelineRevision;
	slot.shaderBase = g_billboardShaders.currentBase();
	slot.identity = ++g_billboardIdentity;
	slot.constantsCurrent = slot.materialCurrent = slot.lightingCurrent = true;
	g_activeBillboard = &slot;
	acquired = true;
	return &slot.state;
}

LegacyBillboardSnapshot::~LegacyBillboardSnapshot()
{
	if (acquired)
		g_activeBillboard = nullptr;
}

unsigned long long LegacyBillboardSnapshot::Identity(const LegacyLogicalState &state)
{
	return g_activeBillboard && &state == &g_activeBillboard->state ?
		g_activeBillboard->identity : 0;
}

#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
bool MapperStreamEnabled()
{
	if (!performance::UseNativeDefaults()) return false;
	static const bool requested = performance::IsOne(performance::Option("RTS_MAPPER_STREAM")) &&
		performance::IsOne(performance::Option("RTS_COMMAND_STREAM")) &&
		performance::IsOne(performance::Option("RTS_OWNER_STREAM")) &&
		performance::IsOne(performance::Option("RTS_OWNER_VIEW"));
	return requested;
}

const LegacyLogicalState *LegacyMeshSnapshot::TryAcquire()
{
	// A nested draw gets the ordinary by-value fallback. Keep other leases
	// independent: a rigid flush can need its own original shadow proof.
	if (g_meshInUse || g_shadowInUse || g_activeBillboard || !g_trackedPipelineStateValid ||
		g_legacyStatePublicationFailed || g_pipelineRevision == ~0ULL)
		return nullptr;
	static_assert(std::is_trivially_copyable<LegacyLogicalState>::value,
		"Mesh admission must preserve all bytes compared by the queue");
	LegacyLogicalState &value = g_meshSnapshot;
	static unsigned long long pipelineRevision = 0;
	static unsigned long long lightingRevision = 0;
	const auto &live = g_trackedLogicalState;
	full = !g_meshConstantsCurrent;
	textures = full ? 0 : static_cast<unsigned char>(g_meshDirtyTextures);
	// Name the unchanged bytes of this snapshot, independent of the live
	// tracker's subsequent writes or reset. Texture transforms are part of
	// that proof, including identical writes. Never recycle a tag.
	if ((full || textures || pipelineRevision != g_pipelineRevision) && g_meshPacketBase != ~0ULL)
		++g_meshPacketBase;
	// Only a full refresh or stages 2..7 can edit the constants outside
	// the packet's inline patches. Both already advance the lease serial.
	// A nested reset invalidates the next acquire, never the held bytes.
	if (full || (textures & ~3U)) g_meshFactoredConstants = g_meshPacketBase;
	if (full)
	{
		memcpy(&value, &live, sizeof(value));
		g_meshConstantsCurrent = true;
	}
	else
	{
		if (pipelineRevision != g_pipelineRevision)
			memcpy(&value.pipeline, &live.pipeline, sizeof(value.pipeline));
		value.texturePresenceMask = live.texturePresenceMask;
		value.constants.world = live.constants.world;
		unsigned int dirty = textures;
		for (unsigned int stage = 0; dirty; ++stage, dirty >>= 1)
			if (dirty & 1U)
				memcpy(&value.constants.textureTransforms[stage], &live.constants.textureTransforms[stage],
					sizeof(RenderMatrix4));
		// Always refresh material and padding. Lighting writes or revision
		// exhaustion extend the copy through ambient, even after a rigid seal.
		const size_t begin = offsetof(LegacyFixedFunctionConstants, material);
		auto *dst = reinterpret_cast<unsigned char *>(&value.constants) + begin;
		const auto *src = reinterpret_cast<const unsigned char *>(&live.constants) + begin;
		if (lightingRevision == g_lightingRevision && g_lightingRevision != ~0ULL)
			memcpy(dst, src, offsetof(LegacyFixedFunctionConstants, lights) - begin);
		else
			memcpy(dst, src, offsetof(LegacyFixedFunctionConstants, clipPlanes) - begin);
	}
	g_meshDirtyTextures = 0;
	pipelineRevision = g_pipelineRevision;
	lightingRevision = g_lightingRevision;
	acquired = g_meshInUse = true;
	return &value;
}

unsigned long long LegacyMeshSnapshot::PacketBase(const LegacyLogicalState &state)
{
	return &state == &g_meshSnapshot && g_meshInUse && g_meshPacketBase != ~0ULL ? g_meshPacketBase : 0;
}

unsigned long long LegacyMeshSnapshot::FactoredConstants(const LegacyLogicalState &state)
{
	return PacketBase(state) ? g_meshFactoredConstants : 0;
}

LegacyMeshSnapshot::~LegacyMeshSnapshot()
{
	if (acquired) g_meshInUse = false;
}
#endif

static unsigned long long CleanShadowIdentity()
{
	if (g_shadowDirty || g_shadowInUse || !g_trackedPipelineStateValid ||
		g_legacyStatePublicationFailed || !g_shadowIdentity) return 0;
	return g_shadowIdentity;
}

LegacyShadowSnapshot::MeshLighting LegacyShadowSnapshot::PublishedMeshLighting()
{
	if (g_shadowInUse || g_activeBillboard || emitting ||
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		g_meshInUse ||
#endif
		!g_trackedPipelineStateValid || g_legacyStatePublicationFailed ||
		g_lightingRevision == ~0ULL || g_shadowIdentity == ~0ULL)
		return {};
	return {g_lightingRevision, g_shadowDirty ? 0 : g_shadowIdentity};
}

bool LegacyShadowSnapshot::RepeatMeshLighting(const MeshLighting &previous, bool allowDirty,
	MeshWorldStream *chain)
{
	const auto live = PublishedMeshLighting();
	if (!live.revision || previous.revision != live.revision) return false;
	if (!g_shadowDirty)
	{
		if (!live.clean || previous.clean != live.clean) return false;
		// PublishedMeshLighting checked the live tracker and all leases.
		// Only readiness polls and the WORLD write can intervene before
		// TryStreamLane. A failed poll abandons this stack-local proof.
		if (chain)
		{
			chain->lightIdentity = live.clean;
			chain->lightBase = g_shadowBaseIdentity;
			chain->lightMask = g_trackedLogicalState.texturePresenceMask;
			chain->lightWorld = &g_trackedLogicalState.constants.world;
		}
		return true;
	}
	if (!allowDirty) return false;
	// TrackValidatedLegacyLightEnvironment would rewrite the very same
	// bytes. Leave the shadow dirty and preserve its billboard invalidation.
	g_billboards[0].lightingCurrent = g_billboards[1].lightingCurrent = false;
	return true;
}

void MeshWorldStream::Publish(const float (&values)[16])
{
	// Exactly the WORLD arm of TrackLegacyTransform. The producer's affine
	// conversion is a disjoint, complete value. Non-world proofs stay valid.
	memcpy(g_liveState.constants.world.values, values, sizeof(values));
}

static const RenderMatrix4 *CleanLiveWorld(unsigned long long identity, unsigned long long base, unsigned int mask)
{
	if (!identity || CleanShadowIdentity() != identity || (base && base != g_shadowBaseIdentity) ||
		g_trackedLogicalState.texturePresenceMask != mask) return nullptr;
	// The immutable shadow may have a previous world, even on an exact
	// non-world match. World setters only write the live state.
	return &g_trackedLogicalState.constants.world;
}

const RenderMatrix4 *MeshWorldStream::LiveWorld(unsigned long long identity, unsigned long long base,
	unsigned int mask) const
{
	return CleanLiveWorld(identity, base, mask);
}

bool LegacyShadowSnapshot::CopyCleanWorld(unsigned long long identity, unsigned long long base, unsigned int textureMask,
	RenderMatrix4 &world)
{
	const auto *live = CleanLiveWorld(identity, base, textureMask);
	if (!live) return false;
	world = *live;
	return true;
}

const LegacyLogicalState *LegacyShadowSnapshot::TryAcquire()
{
	if (g_shadowInUse || !g_trackedPipelineStateValid || g_legacyStatePublicationFailed)
		return 0;
	if (g_shadowDirty)
	{
		// Never reset the serial, even across recovery. Exhaustion falls back
		// permanently to value capture rather than reusing an old identity.
		if (g_shadowIdentity == ~0ULL)
			return 0;
		// The packet comparison includes padding in the logical state.
		static_assert(std::is_trivially_copyable<LegacyLogicalState>::value,
			"Shadow snapshots must preserve the complete draw state");
		++g_shadowIdentity;
		if (g_shadowBaseDirty)
		{
			memcpy(&g_shadowSnapshot, &g_trackedLogicalState, sizeof(g_shadowSnapshot));
			g_shadowBaseIdentity = g_shadowIdentity;
			g_shadowBaseDirty = false;
		}
		else
		{
			g_shadowSnapshot.constants.world = g_trackedLogicalState.constants.world;
			const size_t begin = offsetof(LegacyFixedFunctionConstants, material);
			const size_t end = offsetof(LegacyFixedFunctionConstants, clipPlanes);
			memcpy(reinterpret_cast<unsigned char *>(&g_shadowSnapshot.constants) + begin,
				reinterpret_cast<const unsigned char *>(&g_trackedLogicalState.constants) + begin,
				end - begin);
		}
		g_shadowDirty = false;
	}
	else
		g_shadowSnapshot.constants.world = g_trackedLogicalState.constants.world;
	acquired = g_shadowInUse = true;
	return &g_shadowSnapshot;
}

LegacyShadowSnapshot::~LegacyShadowSnapshot()
{
	if (acquired)
		g_shadowInUse = false;
}

thread_local const LegacyShadowSnapshot::RigidEmission *LegacyShadowSnapshot::emitting = nullptr;

LegacyShadowSnapshot::RigidEmission::RigidEmission(const LegacyLogicalState &value, DrawProof source)
	: state(value), proof(source), previous(emitting)
{
	emitting = this;
}

LegacyShadowSnapshot::RigidEmission::~RigidEmission()
{
	emitting = previous;
}

LegacyShadowSnapshot::DrawProof LegacyShadowSnapshot::Proof(const LegacyLogicalState &state)
{
	if (&state == &g_shadowSnapshot && g_shadowInUse)
		return {g_shadowIdentity, g_shadowBaseIdentity};
	if (emitting && &state == &emitting->state)
		return emitting->proof;
	return {0, 0};
}

unsigned long long LegacyShadowSnapshot::NonWorldIdentity(const LegacyLogicalState &state)
{
	// Only the exact, immutable, currently acquired object can supply a proof.
	// A copied, sorted, instanced or independently supplied value cannot.
	return &state == &g_shadowSnapshot && g_shadowInUse ? g_shadowIdentity : 0;
}
#endif

bool IsLegacyTextureTransformCountValid(unsigned int count)
{
	return count <= 4U;
}

bool IsLegacyProjectedTextureTransformValid(unsigned int count,
	bool projected)
{
	if (!IsLegacyTextureTransformCountValid(count))
	{
		return false;
	}
	// Legacy projection is defined for COUNT2/COUNT3/COUNT4. COUNT1 has no
	// homogeneous divisor and D3DTTFF_PROJECTED must not be accepted with it.
	return !projected || count >= 2U;
}

float LegacyProjectedTextureDenominator(unsigned int count,
	const RenderFloat4 &coordinate)
{
	switch (count)
	{
	case 2: return coordinate.y;
	case 3: return coordinate.z;
	case 4: return coordinate.w;
	default: return 1.0f;
	}
}

bool BuildLegacyInverseTransposeNormalMatrix(const RenderMatrix4 &transform,
	float *normalMatrix)
{
	if (normalMatrix == 0)
	{
		return false;
	}
	for (unsigned int index = 0; index < 12; ++index)
	{
		normalMatrix[index] = 0.0f;
	}

	const float a00 = transform.values[0];
	const float a01 = transform.values[1];
	const float a02 = transform.values[2];
	const float a10 = transform.values[4];
	const float a11 = transform.values[5];
	const float a12 = transform.values[6];
	const float a20 = transform.values[8];
	const float a21 = transform.values[9];
	const float a22 = transform.values[10];
	const float c00 = a11 * a22 - a12 * a21;
	const float c01 = a02 * a21 - a01 * a22;
	const float c02 = a01 * a12 - a02 * a11;
	const float c10 = a12 * a20 - a10 * a22;
	const float c11 = a00 * a22 - a02 * a20;
	const float c12 = a02 * a10 - a00 * a12;
	const float c20 = a10 * a21 - a11 * a20;
	const float c21 = a01 * a20 - a00 * a21;
	const float c22 = a00 * a11 - a01 * a10;
	const float determinant = a00 * c00 + a01 * c10 + a02 * c20;
	if (fabs(determinant) <= 0.000001f)
	{
		return false;
	}

	const float reciprocalDeterminant = 1.0f / determinant;
	// The cofactors above are the entries of the ordinary inverse when laid
	// out by row.  The shader consumes row-vector mul(), so transpose that
	// inverse here to upload the inverse-transpose normal matrix.
	normalMatrix[0] = c00 * reciprocalDeterminant;
	normalMatrix[1] = c10 * reciprocalDeterminant;
	normalMatrix[2] = c20 * reciprocalDeterminant;
	normalMatrix[4] = c01 * reciprocalDeterminant;
	normalMatrix[5] = c11 * reciprocalDeterminant;
	normalMatrix[6] = c21 * reciprocalDeterminant;
	normalMatrix[8] = c02 * reciprocalDeterminant;
	normalMatrix[9] = c12 * reciprocalDeterminant;
	normalMatrix[10] = c22 * reciprocalDeterminant;
	return true;
}

RenderFloat4 TransformLegacyCameraNormal(const RenderMatrix4 &worldView,
	const RenderFloat4 &objectNormal, bool hasNormal, bool preTransformed,
	bool normalizeNormal)
{
	if (!hasNormal || preTransformed)
	{
		return RenderFloat4(0.0f, 0.0f, 1.0f, 0.0f);
	}

	float normalMatrix[12];
	if (!BuildLegacyInverseTransposeNormalMatrix(worldView, normalMatrix))
	{
		return RenderFloat4(0.0f, 0.0f, 1.0f, 0.0f);
	}

	float x = objectNormal.x * normalMatrix[0] +
		objectNormal.y * normalMatrix[4] +
		objectNormal.z * normalMatrix[8];
	float y = objectNormal.x * normalMatrix[1] +
		objectNormal.y * normalMatrix[5] +
		objectNormal.z * normalMatrix[9];
	float z = objectNormal.x * normalMatrix[2] +
		objectNormal.y * normalMatrix[6] +
		objectNormal.z * normalMatrix[10];
	if (normalizeNormal)
	{
		const float length = static_cast<float>(sqrt(
			x * x + y * y + z * z));
		if (length <= 0.000001f)
		{
			return RenderFloat4(0.0f, 0.0f, 1.0f, 0.0f);
		}
		x /= length;
		y /= length;
		z /= length;
	}
	return RenderFloat4(x, y, z, 0.0f);
}
}
}
