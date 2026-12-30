/*
**	Command & Conquer Generals Zero Hour(tm)
**	Copyright 2025 Electronic Arts Inc.
**
**	This program is free software: you can redistribute it and/or modify
**	it under the terms of the GNU General Public License as published by
**	the Free Software Foundation, either version 3 of the License, or
**	(at your option) any later version.
**
**	This program is distributed in the hope that it will be useful,
**	but WITHOUT ANY WARRANTY; without even the implied warranty of
**	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
**	GNU General Public License for more details.
**
**	You should have received a copy of the GNU General Public License
**	along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

/***************************************************************************
 ***    C O N F I D E N T I A L  ---  W E S T W O O D  S T U D I O S     ***
 ***************************************************************************
 *                                                                         *
 *                 Project Name : G                                        *
 *                                                                         *
 *                     $Archive:: /VSS_Sync/ww3d2/pointgr.cpp             $*
 *                                                                         *
 *                    Org Author:: Greg Hjelstrom                                               *
 *                                                                                             *
 *                      $Author:: Kenny Mitchell                                               *
 *                                                                                             *
 *                     $Modtime:: 06/26/02 4:04p                                             $*
 *                                                                                             *
 *                    $Revision:: 38                                      $*
 *                                                                         *
 * 06/26/02 KM Matrix name change to avoid MAX conflicts                                       *
 *-------------------------------------------------------------------------*
 * Functions:                                                              *
 *   PointGroupClass::PointGroupClass -- PointGroupClass CTor.             *
 *   PointGroupClass::~PointGroupClass -- PointGroupClass DTor.            *
 *   PointGroupClass::operator = -- PointGroupClass assignment operator.   *
 *   PointGroupClass::Set_Arrays -- Set point location/color/enable arrays.*
 *   PointGroupClass::Set_Point_Size -- Set default point size.            *
 *   PointGroupClass::Get_Point_Size -- Get default point size.            *
 *   PointGroupClass::Set_Point_Color -- Set default point color.          *
 *   PointGroupClass::Get_Point_Color -- Get default point color.          *
 *   PointGroupClass::Set_Point_Alpha -- Set default point alpha.          *
 *   PointGroupClass::Get_Point_Alpha -- Get default point alpha.          *
 *   PointGroupClass::Set_Point_Orientation -- Set default point orientatio*
 *   PointGroupClass::Get_Point_Orientation -- Get default point orientatio*
 *   PointGroupClass::Set_Point_Frame -- Set default point frame.          *
 *   PointGroupClass::Get_Point_Frame -- Get default point frame.          *
 *   PointGroupClass::Set_Point_Mode -- Set point rendering method.        *
 *   PointGroupClass::Get_Point_Mode -- Get point rendering method.        *
 *   PointGroupClass::Set_Flag -- Set given flag to on or off.             *
 *   PointGroupClass::Get_Flag -- Get current value (on/off) of given flag.*
 *   PointGroupClass::Set_Texture -- Set texture used.                     *
 *   PointGroupClass::Get_Texture -- Get texture used.                     *
 *   PointGroupClass::Set_Shader -- Set shader used.                       *
 *   PointGroupClass::Get_Shader -- Get shader used.                       *
 *   PointGroupClass::Set_Billboard -- Set whether to billboard.           *
 *   PointGroupClass::Get_Billboard -- Get whether to billboard.           *
 *   PointGroupClass::Get_Discrete_Orientation_Count_Log2 -- what it says  *
 *   PointGroupClass::Set_Discrete_Orientation_Count_Log2 -- what it says. *
 *   PointGroupClass::Get_Frame_Row_Column_Count_Log2 -- what it says      *
 *   PointGroupClass::Set_Frame_Row_Column_Count_Log2 -- what it says.     *
 *   PointGroupClass::Get_Polygon_Count -- Get estimated polygon count.    *
 *   PointGroupClass::Render -- draw point group.                          *
 *   PointGroupClass::vInstance -- Create instance of class.               *
 *   PointGroupClass::sGetClassName -- Get name of class.                  *
 *   PointGroupClass::Update_Arrays -- Update all arrays used in rendering *
 *   PointGroupClass::Peek_Texture -- Peeks texture                        *
 * - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */
#include "pointgr.h"
#include "NativeQuadPack.h"
#include "vertmaterial.h"
#include "ww3d.h"
#include "WWMath/aabox.h"
#include "statistics.h"
#include "WWLib/simplevec.h"
#include "WW3D2/texture.h"
#include "WWLib/Vector.h"
#include "WWMath/vp.h"
#include "WWMath/matrix4.h"
#include "WW3D2/dx8vertexbuffer.h"
#include "WW3D2/dx8indexbuffer.h"
#include "Renderer/RenderGameClient.h"
#include "Renderer/LegacyColorPacking.h"
#include "Renderer/PointGroupColorPacking.h"
#include <stddef.h>
#include <string.h>
#if defined(_WIN64)
#include <cstring>
#include <cfloat>
#include <optional>
#include <typeinfo>
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
#include "nativew3d2.h"
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#define RTS_TYPED_POINT_OWNER
using ParticleCommandOwner = NativeW3D2;
#endif
#endif
#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#endif
#endif
#include "rinfo.h"
#include "camera.h"
#include "Lib/FrameTimingDiagnostics.h"
#ifdef RTS_TYPED_POINT_OWNER
#include "nativew3d2ready.h"
#include "Renderer/RenderTexturePublication.h"
#endif
#include "NativePointAhead.h"
#include "NativeEffectHold.h"

// Upgraded to DX8 2/2/01 HY

// static data members
Vector3 PointGroupClass::_TriVertexLocationOrientationTable[256][3];
Vector3 PointGroupClass::_QuadVertexLocationOrientationTable[256][4];
Vector2 *PointGroupClass::_TriVertexUVFrameTable[5] = { nullptr, nullptr, nullptr, nullptr, nullptr};
Vector2 *PointGroupClass::_QuadVertexUVFrameTable[5] = { nullptr, nullptr, nullptr, nullptr, nullptr};
VertexMaterialClass *PointGroupClass::PointMaterial=nullptr;

// Static arrays for intermediate calcs (never resized down, just up):
VectorClass<Vector3>		PointGroupClass::compressed_loc;		// point locations 'compressed' by APT
VectorClass<Vector4>		PointGroupClass::compressed_diffuse;	// point colors 'compressed' by APT
VectorClass<float>			PointGroupClass::compressed_size;		// point sizes 'compressed' by APT
VectorClass<unsigned char>	PointGroupClass::compressed_orient;	// point orientations 'compressed' by APT
VectorClass<unsigned char>	PointGroupClass::compressed_frame;		// point frames 'compressed' by APT
VectorClass<Vector3>		PointGroupClass::transformed_loc;		// transformed point locations

// This array has vertex locations for screenspace mode - calculated to cover exactly 1x1 and 2x2 pixels.
Vector3 PointGroupClass::_ScreenspaceVertexLocationSizeTable[2][3] =
{
	Vector3(0.5f, 0.0f, -1.0f),
	Vector3(1.0f, 1.0f, -1.0f),
	Vector3(0.0f, 1.0f, -1.0f),
	Vector3(1.0f, -0.5f, -1.0f),
	Vector3(2.7f, 2.0f, -1.0f),
	Vector3(-0.7f, 2.0f, -1.0f)
};

// useful for particles that aren't aligned with the screen.
static Vector3 GroundMultiplierX(1.0f, 0.0f, 0.0f);
static Vector3 GroundMultiplierY(0.0f, 1.0f, 0.0f);

// Some internal variables
VectorClass<Vector3>			VertexLoc;		// camera-space vertex locations
VectorClass<Vector2>			VertexUV;		// vertex texture coords

// Some DX 8 variables
#define MAX_VB_SIZE			2048
#define MAX_TRI_POINTS		MAX_VB_SIZE/3
#define MAX_TRI_IB_SIZE		3*MAX_TRI_POINTS
#define MAX_QUAD_POINTS		MAX_VB_SIZE/4
#define MAX_QUAD_IB_SIZE	6*MAX_QUAD_POINTS

DX8IndexBufferClass			*Tris, *Quads;						// Index buffers.
SortingIndexBufferClass		*SortingTris, *SortingQuads;	// Sorting index buffers.

#if defined(_WIN64)
// A single Render_Internal call owns this packet. Only the camera survives
// from GET_VIEW to the synchronous draw. The native pointer identifies the
// exact owner of the original pin and never certifies readiness.
struct PackedQuadCommand
{
	rts::render::GameSortedIndexedTrianglesUPData packet;

#ifdef RTS_TYPED_POINT_OWNER
	ParticleCommandOwner *native = nullptr;
	bool warm = false;
	// Each interval ends at its first possible callout. The view only
	// proves admission and affinity, never current backend readiness.
	const rts::render::ThreadedRenderOwnerView *continuation = nullptr;

	const rts::render::ThreadedRenderOwnerView *take()
	{
		const auto *current = continuation;
		continuation = nullptr;
		return current;
	}

	void identify(const rts::render::NativeGameRenderOwnerScope &pin)
	{
		auto *owner = pin.Get();
		// A distinct RTTI object across DLLs conservatively uses the facade.
		native = owner && &typeid(*owner) == &typeid(ParticleCommandOwner) ?
			static_cast<ParticleCommandOwner *>(owner) : nullptr;
		warm = warm && native && native->CanWarmBillboards();
		continuation = nullptr;
	}

	// The caller proves a bounded quad count and the pin's exact native
	// owner. The committed pointer and initialized index range are live.
	bool submit(const void *vertices, unsigned int count, const unsigned short *indices,
		unsigned int initialized)
	{
		using namespace rts::render;
		const auto *previous = take();
		const unsigned indexCount = (count / 4U) * 6U;
		if (!vertices || !indices || initialized < indexCount || initialized > MAX_QUAD_IB_SIZE) {
			RecordGameRenderFailure(RENDER_RESULT_INVALID_ARGUMENT);
			return false;
		}
		packet.vertices = vertices;
		packet.vertexBytes = static_cast<size_t>(count) * sizeof(VertexFormatXYZNDUV2);
		packet.indices = indices;
		packet.indexBytes = static_cast<size_t>(indexCount) * sizeof(unsigned short);
		const RenderResult result = native->SubmitWarmBillboard(count / 2U, count,
			sizeof(VertexFormatXYZNDUV2), dynamic_fvf_type, packet, previous);
		if (result != RENDER_RESULT_OK) native->RecordGameFailure(result);
		return result == RENDER_RESULT_OK;
	}

	// GET_VIEW identified the exact owner under this still-live pin. Skip
	// the generic stage/RTTI dispatch for stage zero only. Neither the
	// camera's admission nor the requested texture survives virtual Apply.
	template<class TextureType, class Published>
	bool tryTexture(rts::render::NativeGameRenderOwnerScope &pin, TextureType &texture,
		Published &&published)
	{
		using namespace rts::render;
		if (!native || native != pin.Get()) return false;
		typename TextureType::ScopedBillboardHint hint(&texture);
		const auto *previous = take();
		if (!(previous ? native->ReadyFromView(*previous) : native->IsReadyForPinnedRendering()))
		{
			native->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
			return true;
		}
		texture.Apply(0);
		GameRenderHandle handle = {};
		if (auto *sampled = published())
		{
			NativeW3DTextureHandle live;
			if (!sampled->Acquire_Native_Texture_Pinned(pin, &live) || !live.isValid())
			{
				native->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
				return true;
			}
			handle = {live.resource.index(), live.resource.generation()};
			if (!handle.index && !handle.generation)
			{
				native->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
				return true;
			}
		}
		const auto result = native->BindPinnedTexture(0, handle, true, warm ? &continuation : nullptr);
		if (result != RENDER_RESULT_OK) native->RecordGameFailure(result);
		return true;
	}

	// The title's SetGameShader copies the bits before calling Apply.
	// Keep both live admissions under the GET_VIEW pin. In particular,
	// setting cull inversion can flush work and invalidate the second call.
	// Only a different owner is a miss. A failure consumes the command.
	template<class ShaderState>
	bool tryShader(const rts::render::NativeGameRenderOwnerScope &pin, const ShaderState &shader)
	{
		using namespace rts::render;
		auto *owner = native;
		if (!owner || pin.Get() != owner) return false;
		const auto bits = shader.Get_Bits();
		const bool inverted = ShaderState::Is_Backface_Culling_Inverted();
		const auto accepted = [&](RenderResult result) {
			if (result == RENDER_RESULT_OK) return true;
			owner->RecordGameFailure(result);
			return false;
		};
		bool published = false;
		if (!owner->TryApplyWarmShader(bits, inverted, published, take()))
			published = owner->ParticleCommandOwner::IsInitialized() &&
				owner->ParticleCommandOwner::IsOperational() &&
				accepted(owner->ParticleCommandOwner::SetGameShaderCullInverted(inverted)) &&
				owner->IsReadyForPinnedRendering() &&
				accepted(owner->ParticleCommandOwner::ApplyGameShaderBits(bits));
		if (!published) {
			MarkLegacyStatePublicationFailure();
			return true;
		}
		ShaderState::CurrentShader = bits;
		ShaderState::ShaderDirty = false;
		return true;
	}
#endif

	bool ready(const rts::render::NativeGameRenderOwnerScope &pin) const
	{
		auto *owner = pin.Get();
#ifdef RTS_TYPED_POINT_OWNER
		if (native && owner == native) return continuation ?
			native->ReadyFromView(*continuation) : native->IsReadyForPinnedRendering();
#endif
		return owner && owner->IsReadyForRendering();
	}
};

// Both point renderers use the same committed vertex stream and static quad
// indices as the buffered path. The UP command copies only the used ranges
// into the sorting queue and does not retain either pointer.
static bool Submit_Native_Sorted_Quads(const void *vertices,
	unsigned int vertex_count, unsigned int stride, unsigned int fvf,
	const unsigned short *indices, unsigned int initialized_index_count,
	const rts::render::RenderMatrix4 *billboardView = nullptr,
	const rts::render::NativeGameRenderOwnerScope *pin = nullptr,
	bool stream = false, PackedQuadCommand *command = nullptr)
{
	const unsigned int index_count = (vertex_count / 4U) * 6U;
	if (vertices == nullptr || indices == nullptr || vertex_count == 0U ||
		vertex_count > MAX_VB_SIZE || vertex_count % 4U != 0U ||
		stride != sizeof(VertexFormatXYZNDUV2) || fvf != dynamic_fvf_type ||
		initialized_index_count < index_count ||
		initialized_index_count > MAX_QUAD_IB_SIZE) {
		rts::render::RecordGameRenderFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT);
		return false;
	}
	if (stream && billboardView && pin) {
		// The bounded, quad-aligned count above proves both byte products
		// and the 16-bit vertex range. Preserve the facade's live readiness
		// probe, failure notification and synchronous typed draw.
		using namespace rts::render;
		static_assert(MAX_VB_SIZE <= 65535 && MAX_VB_SIZE % 4 == 0, "invalid quad range");
#ifdef RTS_TYPED_POINT_OWNER
		// No second camera copy for this pin's concrete command. Recheck
		// readiness after commit, just as the typed facade does below.
		if (command && command->native && billboardView == &command->packet.billboardView &&
			command->native == pin->Get()) {
			return command->submit(vertices, vertex_count, indices, initialized_index_count);
		}
#else
		(void)command;
#endif
		GameSortedIndexedTrianglesUPData data = {vertices,
			static_cast<size_t>(vertex_count) * sizeof(VertexFormatXYZNDUV2), indices,
			static_cast<size_t>(index_count) * sizeof(unsigned short), *billboardView};
		IGameRenderClientNativeOwner *owner = pin->Get();
		const RenderResult result = owner && owner->IsReadyForRendering() ?
			owner->DrawGameSortedIndexedUP(vertex_count / 2U, vertex_count, stride, fvf,
				data, true) : RENDER_RESULT_INVALID_ARGUMENT;
		if (result != RENDER_RESULT_OK && owner) owner->RecordGameFailure(result);
		return result == RENDER_RESULT_OK;
	}
	return rts::render::DrawGameSortedIndexedTrianglesUP(vertex_count / 2U,
		vertices, vertex_count, stride, fvf, indices,
		static_cast<size_t>(vertex_count) * stride,
		static_cast<size_t>(index_count) * sizeof(unsigned short), billboardView, pin) ==
		rts::render::RENDER_RESULT_OK;
}
#endif

/**************************************************************************
 * PointGroupClass::PointGroupClass -- PointGroupClass CTor.              *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   11/17/1998 NH  : Created.                                            *
 *========================================================================*/
PointGroupClass::PointGroupClass() :
	PointLoc(nullptr),
	PointDiffuse(nullptr),
	APT(nullptr),
	PointSize(nullptr),
	PointOrientation(nullptr),
	PointFrame(nullptr),
	PointCount(0),
	FrameRowColumnCountLog2(0),
	Texture(nullptr),
	Flags(0),
	Shader(ShaderClass::_PresetAdditiveSpriteShader),
	PointMode(TRIS),
	DefaultPointSize(0.0f),
	DefaultPointColor(1.0f, 1.0f, 1.0f),
	DefaultPointAlpha(1.0f),
	DefaultPointOrientation(0),
	DefaultPointFrame(0),
	VPXMin(0.0f),
	VPYMin(0.0f),
	VPXMax(0.0f),
	VPYMax(0.0f)
{
}

/**************************************************************************
 * PointGroupClass::~PointGroupClass -- PointGroupClass DTor.             *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   11/17/1998 NH  : Created.                                            *
 *========================================================================*/
PointGroupClass::~PointGroupClass()
{
	if (PointLoc) {
		PointLoc->Release_Ref();
		PointLoc = nullptr;
	}
	if (PointDiffuse) {
		PointDiffuse->Release_Ref();
		PointDiffuse=nullptr;
	}
	if (APT) {
		APT->Release_Ref();
		APT = nullptr;
	}
	if (PointSize) {
		PointSize->Release_Ref();
		PointSize = nullptr;
	}
	if (PointOrientation) {
		PointOrientation->Release_Ref();
		PointOrientation = nullptr;
	}
	if (PointFrame) {
		PointFrame->Release_Ref();
		PointFrame = nullptr;
	}
	if (Texture) {
		REF_PTR_RELEASE(Texture);
		Texture = nullptr;
	}
}

/**************************************************************************
 * PointGroupClass::operator = -- PointGroupClass assignment operator.    *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   11/17/1998 NH  : Created.                                            *
 *========================================================================*/
PointGroupClass & PointGroupClass::operator = (const PointGroupClass & that)
{
	if (this != &that) {
		WWASSERT(0);	// If you hit this assert implement the function!
	}
	return *this;
}


/**************************************************************************
 * PointGroupClass::Set_Arrays -- Set point location/color/enable arrays. *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * NOTES:	colors, alphas, APT, sizes, orientations and frames are       *
 *          optional. active_point_count can also be used with a nullptr apt.*
 *          In this case active_point_count is ignored if it is -1        *
 *          (default value) and otherwise it indicates the first N active *
 *          points in the arrays.                                         *
 *          The view plane rectangle may optionally be passed as well -   *
 *				this is only used in SCREENSPACE mode.                        *
 *                                                                        *
 * HISTORY:                                                               *
 *   11/17/1998 NH  : Created.                                            *
 *   08/25/1999 NH  : Alphas added.                                       *
 *   06/28/2000 NH  : Orientations and frames added.                      *
 *   02/08/2001 HY  : Upgraded to DX8                                     *
 *========================================================================*/
void PointGroupClass::Set_Arrays(
	ShareBufferClass<Vector3> *locs,
	ShareBufferClass<Vector4> *diffuse,
	ShareBufferClass<unsigned int> *apt,
	ShareBufferClass<float> *sizes,
	ShareBufferClass<unsigned char> *orientations,
	ShareBufferClass<unsigned char> *frames,
	int active_point_count,
	float vpxmin,
	float vpymin,
	float vpxmax,
	float vpymax)
{
	// The point locations array is NOT optional!
	WWASSERT(locs);

	// Ensure lengths of all arrays are the same:
	WWASSERT(!diffuse || locs->Get_Count() == diffuse->Get_Count());
	WWASSERT(!apt || locs->Get_Count() == apt->Get_Count());
	WWASSERT(!sizes || locs->Get_Count() == sizes->Get_Count());
	WWASSERT(!orientations || locs->Get_Count() == orientations->Get_Count());
	WWASSERT(!frames || locs->Get_Count() == frames->Get_Count());

	// Consecutive emitters usually overwrite the same point arrays. Retain
	// their existing references while still updating the active range below.
	if (PointLoc != locs) REF_PTR_SET(PointLoc,locs);
	if (PointDiffuse != diffuse) REF_PTR_SET(PointDiffuse,diffuse);
	if (APT != apt) REF_PTR_SET(APT,apt);
	if (PointSize != sizes) REF_PTR_SET(PointSize,sizes);
	if (PointOrientation != orientations) REF_PTR_SET(PointOrientation,orientations);
	if (PointFrame != frames) REF_PTR_SET(PointFrame,frames);

	if (APT) {
		PointCount = active_point_count;
	} else {
		PointCount = (active_point_count >= 0) ? active_point_count : PointLoc->Get_Count();
	}

	// Store view plane rectangle (only used in SCREENSPACE mode)
	VPXMin = vpxmin;
	VPYMin = vpymin;
	VPXMax = vpxmax;
	VPYMax = vpymax;
}

/**************************************************************************
 * PointGroupClass::Set_Point_Size -- Set default point size.             *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS: This size is ignored if a size array is present.             *
 *                                                                        *
 * HISTORY:                                                               *
 *   11/17/1998 NH  : Created.                                            *
 *========================================================================*/
void PointGroupClass::Set_Point_Size(float size)
{
	DefaultPointSize = size;
}


/**************************************************************************
 * PointGroupClass::Get_Point_Size -- Get default point size.             *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS: This size is ignored if a size array is present.             *
 *                                                                        *
 * HISTORY:                                                               *
 *   11/17/1998 NH  : Created.                                            *
 *========================================================================*/
float PointGroupClass::Get_Point_Size()
{
	return DefaultPointSize;
}


/**************************************************************************
 * PointGroupClass::Set_Point_Color -- Set default point color.           *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS: This color is ignored if a color array is present.           *
 *                                                                        *
 * HISTORY:                                                               *
 *   04/20/1999 NH  : Created.                                            *
 *========================================================================*/
void PointGroupClass::Set_Point_Color(Vector3 color)
{
	DefaultPointColor = color;
}

/**************************************************************************
 * PointGroupClass::Get_Point_Color -- Get default point color.           *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS: This color is ignored if a color array is present.           *
 *                                                                        *
 * HISTORY:                                                               *
 *   04/20/1999 NH  : Created.                                            *
 *========================================================================*/
Vector3 PointGroupClass::Get_Point_Color()
{
	return DefaultPointColor;
}

/**************************************************************************
 * PointGroupClass::Set_Point_Alpha -- Set default point alpha.           *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS: This alpha is ignored if an alpha array is present.          *
 *                                                                        *
 * HISTORY:                                                               *
 *   08/25/1999 NH  : Created.                                            *
 *========================================================================*/
void PointGroupClass::Set_Point_Alpha(float alpha)
{
	DefaultPointAlpha = alpha;
}


/**************************************************************************
 * PointGroupClass::Get_Point_Alpha -- Get default point alpha.           *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS: This alpha is ignored if an alpha array is present.          *
 *                                                                        *
 * HISTORY:                                                               *
 *   08/25/1999 NH  : Created.                                            *
 *========================================================================*/
float PointGroupClass::Get_Point_Alpha()
{
	return DefaultPointAlpha;
}


/**************************************************************************
 * PointGroupClass::Set_Point_Orientation -- Set default point orientation*
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS: This is ignored if an orientation array is present.          *
 *                                                                        *
 * NOTE: No need to ensure value in valid range - it will be masked later.*
 *                                                                        *
 * HISTORY:                                                               *
 *   06/28/2000 NH  : Created.                                            *
 *========================================================================*/
void PointGroupClass::Set_Point_Orientation(unsigned char orientation)
{
	DefaultPointOrientation = orientation;
}


/**************************************************************************
 * PointGroupClass::Get_Point_Orientation -- Get default point orientation*
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS: This is ignored if an orientation array is present.          *
 *                                                                        *
 * HISTORY:                                                               *
 *   06/28/2000 NH  : Created.                                            *
 *========================================================================*/
unsigned char PointGroupClass::Get_Point_Orientation()
{
	return DefaultPointOrientation;
}


/**************************************************************************
 * PointGroupClass::Set_Point_Frame -- Set default point frame.           *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS: This frame is ignored if an frame array is present.          *
 *                                                                        *
 * NOTE: No need to ensure value in valid range - it will be masked later.*
 *                                                                        *
 * HISTORY:                                                               *
 *   06/28/2000 NH  : Created.                                            *
 *========================================================================*/
void PointGroupClass::Set_Point_Frame(unsigned char frame)
{
	DefaultPointFrame = frame;
}


/**************************************************************************
 * PointGroupClass::Get_Point_Frame -- Get default point frame.           *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS: This frame is ignored if an frame array is present.          *
 *                                                                        *
 * HISTORY:                                                               *
 *   06/28/2000 NH  : Created.                                            *
 *========================================================================*/
unsigned char PointGroupClass::Get_Point_Frame()
{
	return DefaultPointFrame;
}


/**************************************************************************
 * PointGroupClass::Set_Point_Mode -- Set point rendering method.         *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   11/17/1998 NH  : Created.                                            *
 *========================================================================*/
void PointGroupClass::Set_Point_Mode(PointModeEnum mode)
{
	PointMode = mode;
}


/**************************************************************************
 * PointGroupClass::Get_Point_Mode -- Get point rendering method.         *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   11/17/1998 NH  : Created.                                            *
 *========================================================================*/
PointGroupClass::PointModeEnum PointGroupClass::Get_Point_Mode()
{
	return PointMode;
}


/**************************************************************************
 * Set_Flag -- PointGroupClass::Set given flag to on or off.              *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   11/17/1998 NH  : Created.                                            *
 *========================================================================*/
void PointGroupClass::Set_Flag(FlagsType flag, bool onoff)
{
	if (onoff) Flags|=1<<flag;
	else
		Flags&=~(1<<flag);
}

/**************************************************************************
 * PointGroupClass::Get_Flag -- Get current value (on/off) of given flag. *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   11/17/1998 NH  : Created.                                            *
 *========================================================================*/
int PointGroupClass::Get_Flag(FlagsType flag)
{
	return (Flags>>flag) & 0x1;
}

/**************************************************************************
 * PointGroupClass::Set_Texture -- Set texture used.                      *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   11/17/1998 NH  : Created.                                            *
 *   02/08/2001 HY  : Upgraded to DX8                                     *
 *========================================================================*/
void PointGroupClass::Set_Texture(TextureClass* texture)
{
	REF_PTR_SET(Texture,texture);
}

#if defined(_WIN64)
void PointGroupClass::Set_Particle_Quads(TextureClass *texture, const ShaderClass *shader, bool billboard)
{
	if (Texture != texture)
		Set_Texture(texture);
	Set_Flag(TRANSFORM, true);
	if (shader)
		Set_Shader(*shader);
	Set_Point_Mode(QUADS);
	Set_Billboard(billboard);
	Set_Point_Frame(0);
}
#endif

/**************************************************************************
 * PointGroupClass::Get_Texture -- Get texture used.                      *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   11/17/1998 NH  : Created.                                            *
 *   02/08/2001 HY  : Upgraded to DX8                                     *
 *========================================================================*/
TextureClass * PointGroupClass::Get_Texture()
{
	if (Texture) Texture->Add_Ref();
	return Texture;
}


/***********************************************************************************************
 * PointGroupClass::Peek_Texture -- Peeks texture                                              *
 *                                                                                             *
 *                                                                                             *
 *                                                                                             *
 *                                                                                             *
 * INPUT:                                                                                      *
 *                                                                                             *
 * OUTPUT:                                                                                     *
 *                                                                                             *
 * WARNINGS:                                                                                   *
 *                                                                                             *
 * HISTORY:                                                                                    *
 *   4/12/2001  hy : Created.                                                                  *
 *=============================================================================================*/
TextureClass * PointGroupClass::Peek_Texture()
{
	return Texture;
}

/**************************************************************************
 * PointGroupClass::Set_Shader -- Set shader used.                        *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:	the primary gradient will be set to MODULATE/DISABLE in    *
 * 				the shader depending on whether a color or alpha array was *
 * 				passed in Set_Point_Arrays. also, texturing will be        *
 * 				enabled or disabled dependent on whether a non-null        *
 * 				texture was set.                                           *
 *					these will override the primary gradient/texturing         *
 *					settings in the given shader.                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   11/17/1998 NH  : Created.                                            *
 *   02/08/2001 HY  : Upgraded to DX8                                     *
 *========================================================================*/
void PointGroupClass::Set_Shader(ShaderClass shader)
{
	Shader = shader;
}


/**************************************************************************
 * PointGroupClass::Get_Shader -- Get shader used.                        *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   11/17/1998 NH  : Created.                                            *
 *   02/08/2001 HY  : Upgraded to DX8                                     *
 *========================================================================*/
ShaderClass PointGroupClass::Get_Shader()
{
	return Shader;
}

/**************************************************************************
 * PointGroupClass::Set_Billboard -- Set whether to Billboard.            *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   04/25/2002 JM  : Created.                                            *
 *========================================================================*/
void PointGroupClass::Set_Billboard(bool shouldBillboard)
{
	Billboard = shouldBillboard;
}

/**************************************************************************
 * PointGroupClass::Get_Billboard -- Get whether to Billboard.            *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   04/25/2002 JM  : Created.                                            *
 *========================================================================*/
bool PointGroupClass::Get_Billboard()
{
	return Billboard;
}

/**************************************************************************
 * PointGroupClass::Get_Frame_Row_Column_Count_Log2 -- what it says       *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   06/28/2000 NH  : Created.                                            *
 *   02/08/2001 HY  : Upgraded to DX8                                     *
 *========================================================================*/
unsigned char PointGroupClass::Get_Frame_Row_Column_Count_Log2()
{
	return FrameRowColumnCountLog2;
}


/**************************************************************************
 * PointGroupClass::Set_Frame_Row_Column_Count_Log2 -- what it says.      *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   06/28/2000 NH  : Created.                                            *
 *   02/08/2001 HY  : Upgraded to DX8                                     *
 *========================================================================*/
void PointGroupClass::Set_Frame_Row_Column_Count_Log2(unsigned char frccl2)
{
	FrameRowColumnCountLog2 = MIN(frccl2, 4);
}

/**************************************************************************
 * PointGroupClass::Get_Polygon_Count -- Get estimated polygon count.     *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   11/18/1998 NH  : Created.                                            *
 *   02/08/2001 HY  : Upgraded to DX8                                     *
 *========================================================================*/
int PointGroupClass::Get_Polygon_Count()
{
	switch (PointMode) {
		case TRIS:
		case SCREENSPACE:
			return PointCount;
			break;
		case QUADS:
			return PointCount * 2;
			break;
	}
	WWASSERT(0);
	return 0;
}

/**************************************************************************
 * PointGroupClass::Render -- draw point group.                           *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   12/10/1998 NH  : Created.                                            *
 *   02/08/2001 HY  : Upgraded to DX8                                     *
 *========================================================================*/
static SimpleVecClass<unsigned long> remap;
bool PointGroupClass::Can_Pack_Billboard_Quads(unsigned fvf, unsigned stride) const
{
#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11)
	return fvf == dynamic_fvf_type && stride == sizeof(VertexFormatXYZNDUV2) &&
		PointMode == QUADS && Billboard && (Flags & (1 << TRANSFORM)) &&
		PointCount > 0 && PointLoc && PointSize && PointOrientation &&
		!APT && !PointFrame && FrameRowColumnCountLog2 == 0 &&
		DefaultPointFrame == 0;
#else
	return false;
#endif
}

void PointGroupClass::Pack_Vertex_Chunk(unsigned char *vertices,
	const FVFInfoClass &fvfinfo, Vector4 *diffuse,
	int first_vertex, int vertex_count) const
{
	const int verticesperpoint = PointMode == QUADS ? 4 : 3;
	unsigned int packedColor = 0;
	int packedPointIndex = -1;
	const unsigned int defaultColor = diffuse ? 0 :
		rts::render::PackLegacyARGB(DefaultPointColor[0],
			DefaultPointColor[1], DefaultPointColor[2], DefaultPointAlpha);
	for (int i = first_vertex; i < first_vertex + vertex_count; ++i) {
		*(Vector3*)(vertices+fvfinfo.Get_Location_Offset())=VertexLoc[i];
		*(Vector3*)(vertices+fvfinfo.Get_Normal_Offset())=Vector3(0.0f,0.0f,1.0f);
		unsigned int diffuseColor = defaultColor;
		if (diffuse) {
			rts::render::PackPointGroupColorForVertex(diffuse,
				i, verticesperpoint, packedPointIndex, packedColor);
			diffuseColor = packedColor;
		}
		*(unsigned int*)(vertices+fvfinfo.Get_Diffuse_Offset()) = diffuseColor;
		*(Vector2*)(vertices+fvfinfo.Get_Tex_Offset(0))=VertexUV[i];
		*(Vector2*)(vertices+fvfinfo.Get_Tex_Offset(1))=Vector2(0.0f,0.0f);
		vertices+=fvfinfo.Get_FVF_Size();
	}
}

#if defined(_WIN64)
// Expand the four offsets once from the original orientation table. The
// fourth lane is the vertex's normal.x, not a homogeneous coordinate.
alignas(16) static Vector4 packedParticleOffsets[256][4];

static inline unsigned int Pack_Particle_Color(const Vector4 &color)
{
#if defined(_M_X64) || defined(__x86_64__)
	// BGRA in little-endian memory. MAXPS returns its second operand for
	// unordered inputs, matching ClampLegacyColorUnit's NaN policy. Exactly
	// as in LegacyColorByteFromUnit, promote before multiplying by 255.
	const __m128 channels = _mm_set_ps(color.W, color.X, color.Y, color.Z);
	const __m128 clamped = _mm_min_ps(_mm_max_ps(channels, _mm_setzero_ps()), _mm_set1_ps(1.0f));
	const __m128d scale = _mm_set1_pd(255.0);
	const __m128i bg = _mm_cvttpd_epi32(_mm_mul_pd(_mm_cvtps_pd(clamped), scale));
	const __m128i ra = _mm_cvttpd_epi32(_mm_mul_pd(
		_mm_cvtps_pd(_mm_movehl_ps(clamped, clamped)), scale));
	const __m128i words = _mm_packs_epi32(_mm_unpacklo_epi64(bg, ra), _mm_setzero_si128());
	return static_cast<unsigned int>(_mm_cvtsi128_si32(_mm_packus_epi16(words, _mm_setzero_si128())));
#else
	return rts::render::PackLegacyARGB(color.X, color.Y, color.Z, color.W);
#endif
}

#if defined(_M_X64) || defined(__x86_64__)
// Same synchronous GET_VIEW admission as GetGameTransformChecked. Keep
// renderer order for both the SIMD writer and the UP packet.
static bool Read_Packed_Quad_View(const rts::render::NativeGameRenderOwnerScope &pin,
	rts::render::RenderMatrix4 &view, PackedQuadCommand *command = nullptr)
{
	using namespace rts::render;
#ifdef RTS_TYPED_POINT_OWNER
	if (command && &view == &command->packet.billboardView) {
		command->identify(pin);
		if (auto *owner = command->native) {
			const RenderResult result = owner->ReadPinnedBillboardView(view,
				command->warm ? &command->continuation : nullptr);
			if (result != RENDER_RESULT_OK) owner->RecordGameFailure(result);
			return result == RENDER_RESULT_OK;
		}
	}
#else
	(void)command;
#endif
	auto *owner = pin.Get();
	const RenderResult result = owner && owner->IsReadyForRendering() ?
		owner->ReadGameTransform(static_cast<unsigned>(GAME_TRANSFORM_VIEW), view) : RENDER_RESULT_INVALID_ARGUMENT;
	if (result != RENDER_RESULT_OK && owner) owner->RecordGameFailure(result);
	return result == RENDER_RESULT_OK;
}
#endif

template<bool direct = false, bool contiguous = false, bool standard = false, class Offset = Vector4, class TexCoord = Vector2>
static void Pack_Particle_Quad_Vertices(unsigned char *vertices, int count,
	const Matrix4x4 &view, const Vector3 *locations, const Vector4 *diffuse,
	const float *sizes, const unsigned char *orientations,
	const Offset offsets[][4], const TexCoord *uv, const float *streamView = nullptr)
{
	// Retain the original view multiply and separate billboard offset.
	// The packed destination may be byte-aligned.
#if defined(_M_X64) || defined(__x86_64__)
	static_assert(sizeof(Vector4) == 16 && sizeof(VertexFormatXYZNDUV2) == 44 &&
		offsetof(VertexFormatXYZNDUV2, ny) == 16 && offsetof(VertexFormatXYZNDUV2, diffuse) == 24 &&
		offsetof(VertexFormatXYZNDUV2, u1) == 28, "Unexpected particle vertex layout");
	__m128 texture[4], columns[4];
	// Load one exact pair, including signed zero, without touching the
	// next corner. Both the live and worker tables have this layout.
	static_assert(sizeof(TexCoord) == 8 && offsetof(TexCoord, X) == 0 &&
		offsetof(TexCoord, Y) == 4, "unexpected particle UV layout");
	if constexpr (standard) {
		// Only the verified frame-zero table. Keep these as constants so
		// zero lanes disappear from the hot writer's shifts and merges.
		static_assert(direct && contiguous);
		texture[0] = _mm_setzero_ps();
		texture[1] = _mm_set_ps(0.f, 0.f, 1.f, 0.f);
		texture[2] = _mm_set_ps(0.f, 0.f, 1.f, 1.f);
		texture[3] = _mm_set_ps(0.f, 0.f, 0.f, 1.f);
	} else {
		for (int i = 0; i < 4; ++i) {
			texture[i] = _mm_setzero_ps();
			memcpy(&texture[i], uv + i, sizeof(TexCoord));
		}
	}
	if (direct)
		for (int i = 0; i < 4; ++i) columns[i] = _mm_loadu_ps(streamView + i * 4);
#endif
	for (int point = 0; point < count; ++point) {
#if defined(_M_X64) || defined(__x86_64__)
		const __m128i packedColor = direct ? rts::quad::PackColorLanes(diffuse[point]) :
			_mm_cvtsi32_si128(static_cast<int>(Pack_Particle_Color(diffuse[point])));
#else
		const unsigned int color = Pack_Particle_Color(diffuse[point]);
#endif
		const Offset *quad = offsets[orientations[point]];
		const float size = sizes[point];
#if defined(_M_X64) || defined(__x86_64__)
		__m128 center;
		if (direct || streamView) {
			// GET_VIEW already returned contiguous columns. Process the three
			// axes together in Matrix4x4::operator* order, then clear normal.x.
			const Vector3 &v = locations[point];
			const auto column = [&](int i) {
				return direct ? columns[i] : _mm_loadu_ps(streamView + 4 * i);
			};
			__m128 xyz = _mm_mul_ps(column(0), _mm_set1_ps(v.X));
			xyz = _mm_add_ps(xyz, _mm_mul_ps(column(1), _mm_set1_ps(v.Y)));
			xyz = _mm_add_ps(xyz, _mm_mul_ps(column(2), _mm_set1_ps(v.Z)));
			xyz = _mm_add_ps(xyz, column(3));
			center = _mm_and_ps(xyz, _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1)));
		} else {
			const Vector4 result = view * locations[point];
			center = _mm_set_ps(0.0f, result.Z, result.Y, result.X);
		}
		const __m128 scale = _mm_set_ps(0.0f, size, size, size);
		const __m128i attributes = _mm_unpacklo_epi64(_mm_set_epi32(0, 0, 0x3f800000, 0), packedColor);
		if constexpr (contiguous) {
			// The synchronous sorter consumes these bytes immediately. Write
			// each lane exactly once, even where a 44-byte vertex crosses a
			// 16-byte boundary. All arithmetic is identical to the writer below.
			static_assert(direct, "requires a pinned nearest-mode stream");
			const auto position = [&](int corner) {
				__m128 offset;
				memcpy(&offset, quad + corner, sizeof(offset));
				return _mm_add_ps(center, _mm_mul_ps(offset, scale));
			};
			const __m128 p0 = position(0), p1 = position(1), p2 = position(2), p3 = position(3);
			const auto store = [&](int index, __m128 lanes) {
				memcpy(vertices + 16 * index, &lanes, sizeof(lanes));
			};
			const __m128 a = _mm_castsi128_ps(attributes); // normal.yz, color, 0
			const __m128i t0 = _mm_castps_si128(texture[0]);
			const __m128i t2 = _mm_castps_si128(texture[2]);
			store(0, p0);
			store(1, _mm_castsi128_ps(_mm_or_si128(attributes, _mm_slli_si128(t0, 12))));
			store(2, _mm_castsi128_ps(_mm_or_si128(_mm_srli_si128(t0, 4),
				_mm_slli_si128(_mm_castps_si128(p1), 12)))); // v0, 0, 0, x1
			store(3, _mm_castsi128_ps(_mm_srli_si128(_mm_castps_si128(p1), 4)));
			store(4, _mm_shuffle_ps(a, texture[1], _MM_SHUFFLE(1,0,2,1)));
			store(5, _mm_movelh_ps(_mm_setzero_ps(), p2));
			store(6, _mm_shuffle_ps(p2, a, _MM_SHUFFLE(1,0,3,2)));
			store(7, _mm_castsi128_ps(_mm_or_si128(packedColor,
				_mm_slli_si128(t2, 4)))); // color, u2, v2, 0
			store(8, _mm_castsi128_ps(_mm_slli_si128(_mm_castps_si128(p3), 4)));
			store(9, _mm_castsi128_ps(_mm_or_si128(_mm_slli_si128(attributes, 4),
				_mm_srli_si128(_mm_castps_si128(p3), 12))));
			store(10, texture[3]);
			vertices += 4 * sizeof(VertexFormatXYZNDUV2);
			continue;
		}
		for (int corner = 0; corner < 4; ++corner) {
			__m128 offset;
			memcpy(&offset, quad + corner, sizeof(offset));
			const __m128 position = _mm_add_ps(center, _mm_mul_ps(offset, scale));
			// Three bounded stores. The UV pair overwrites only the unused
			// last lane of the normal.yz + packed color store.
			memcpy(vertices, &position, sizeof(position));
			memcpy(vertices + 16, &attributes, sizeof(attributes));
			memcpy(vertices + 28, texture + corner, sizeof(texture[corner]));
			vertices += sizeof(VertexFormatXYZNDUV2);
		}
#else
		const Vector4 result = view * locations[point];
		const Vector3 center(result.X, result.Y, result.Z);
		for (int corner = 0; corner < 4; ++corner) {
			const Vector4 &offset = quad[corner];
			const Vector3 position = center + Vector3(offset.X, offset.Y, offset.Z) * size;
			const VertexFormatXYZNDUV2 vertex = { position.X, position.Y, position.Z, 0.0f, 0.0f, 1.0f,
				color, uv[corner].X, uv[corner].Y, 0.0f, 0.0f };
			memcpy(vertices, &vertex, sizeof(vertex));
			vertices += sizeof(vertex);
		}
#endif
	}
}
#endif

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
// The only writers of the packed offset and UV tables are _Init and
// _Shutdown. Never accept a table snapshot across either boundary.
static unsigned long long pointTableSerial = 1;
static bool pointTablesReady = false;
static bool standardParticleUV = false;

static bool Standard_Particle_UV(const Vector2 *uv)
{
	// A signed zero also changes the committed bytes. Check the table the
	// title actually produced, after its scale and offset arithmetic.
	static constexpr float corners[] = {0.f, 0.f, 0.f, 1.f, 1.f, 1.f, 1.f, 0.f};
	static_assert(sizeof(corners) == 4 * sizeof(Vector2));
	return uv && std::memcmp(uv, corners, sizeof(corners)) == 0;
}

unsigned long long PointGroupClass::Particle_Table_Generation()
{
	return pointTablesReady ? pointTableSerial : 0;
}

bool PointGroupClass::Capture_Particle_Tables(rts::point::AheadPage &page)
{
	const auto generation = Particle_Table_Generation();
	if (!generation || !_QuadVertexUVFrameTable[0]) return false;
	if (page.tables == generation) return true;
	for (unsigned i = 0; i < 256; ++i)
		for (unsigned j = 0; j < 4; ++j) {
			const auto &v = packedParticleOffsets[i][j];
			page.offsets[i][j] = {v.X, v.Y, v.Z, v.W};
		}
	for (unsigned i = 0; i < 4; ++i) {
		const auto &t = _QuadVertexUVFrameTable[0][i];
		page.uv[i] = {t.X, t.Y};
	}
	page.tables = generation;
	return true;
}

bool rts::point::AheadPage::build(unsigned first, unsigned count)
{
	static_assert(sizeof(Offset) == 16 && sizeof(VertexFormatXYZNDUV2) * 4 == QuadBytes);
	if (!count || count > Block || first % Block || first >= used || count > used - first) return false;
	Vector3 positions[Block];
	Vector4 colors[Block];
	float sizes[Block];
	for (unsigned i = 0; i < count; ++i) {
		const auto &p = inputs[first + i];
		// Leave extreme coordinates and nonfinite values to the original
		// owner path. Never cast a speculative angle outside int range.
		const float scaled = p.angle * 255.0f / (2.0f * PI);
		if (!(scaled >= -2147483648.0f && scaled < 2147483648.0f &&
			fabsf(p.x) <= 1.0e15f && fabsf(p.y) <= 1.0e15f &&
			fabsf(p.z) <= 1.0e15f && fabsf(p.size) <= 1.0e15f)) return false;
		positions[i] = Vector3(p.x, p.y, p.z);
		colors[i] = Vector4(p.red, p.green, p.blue, p.alpha);
		sizes[i] = p.size;
		// The actual angle bytes from live compaction are checked on GAME.
		angles[first + i] = static_cast<unsigned char>(static_cast<int>(scaled));
	}
	Matrix4x4 unused(true);
	auto *out = vertices + first * QuadBytes;
	// Isolate just the quad arithmetic. The outer job restores the
	// worker's original MXCSR on success, failure and cancellation.
	_mm_setcsr(fp);
	Pack_Particle_Quad_Vertices<true>(out, count, unused, positions, colors,
		sizes, angles + first, offsets, uv, camera);
	sticky[first / Block] = _mm_getcsr() & _MM_EXCEPT_MASK;
	if (keysEnabled) BuildKeys(out, count, keys + first);
	return true;
}
#endif

bool PointGroupClass::Pack_Billboard_Quad_Chunk(unsigned char *vertices,
	const FVFInfoClass &fvfinfo, const Matrix4x4 &view,
	int first_vertex, int vertex_count, bool particleBatch, const float *streamView) const
{
	// Reject before writing; the caller must not publish a partially packed VB.
	if (!Can_Pack_Billboard_Quads(fvfinfo.Get_FVF(), fvfinfo.Get_FVF_Size()) ||
		!vertices || first_vertex < 0 || vertex_count < 0 ||
		first_vertex % 4 != 0 || vertex_count % 4 != 0 ||
		first_vertex / 4 > PointCount ||
		vertex_count / 4 > PointCount - first_vertex / 4) {
		return false;
	}
	const Vector3 *locations = PointLoc->Get_Array();
	const float *sizes = PointSize->Get_Array();
	const unsigned char *orientations = PointOrientation->Get_Array();
	const Vector4 *diffuse = PointDiffuse ? PointDiffuse->Get_Array() : nullptr;
	const unsigned int defaultColor = diffuse ? 0 :
		rts::render::PackLegacyARGB(DefaultPointColor[0],
			DefaultPointColor[1], DefaultPointColor[2], DefaultPointAlpha);
	// The native dynamic vertex type has a fixed stride. Check its complete
	// layout once before writing a chunk, then use constant offsets.
	const bool packed = fvfinfo.Get_Location_Offset() == offsetof(VertexFormatXYZNDUV2, x) &&
		fvfinfo.Get_Normal_Offset() == offsetof(VertexFormatXYZNDUV2, nx) &&
		fvfinfo.Get_Diffuse_Offset() == offsetof(VertexFormatXYZNDUV2, diffuse) &&
		fvfinfo.Get_Tex_Offset(0) == offsetof(VertexFormatXYZNDUV2, u1) &&
		fvfinfo.Get_Tex_Offset(1) == offsetof(VertexFormatXYZNDUV2, u2);
	const Vector2 *uv = _QuadVertexUVFrameTable[0];
#if defined(_WIN64)
	if (particleBatch && packed && diffuse) {
		const int start = first_vertex / 4;
		Pack_Particle_Quad_Vertices(vertices,
			vertex_count / 4, view, locations + start, diffuse + start, sizes + start,
			orientations + start, packedParticleOffsets, uv, streamView);
		return true;
	}
#endif
	for (int point = first_vertex / 4;
		point < first_vertex / 4 + vertex_count / 4; ++point) {
		// Match the generic path's Vector4 result and Vector3 float stores before
		// its table-offset multiply/add. No trig, fused matrix/offset expression,
		// or different corner order is introduced here.
		Vector4 result = view * locations[point];
		Vector3 center;
		center.X = result.X;
		center.Y = result.Y;
		center.Z = result.Z;
		const unsigned int color = diffuse ? rts::render::PackLegacyARGB(
			diffuse[point][0], diffuse[point][1], diffuse[point][2], diffuse[point][3]) :
			defaultColor;
		for (int corner = 0; corner < 4; ++corner) {
			const Vector3 position = center +
				_QuadVertexLocationOrientationTable[orientations[point]][corner] * sizes[point];
			if (packed) {
				const VertexFormatXYZNDUV2 vertex = {
					position.X, position.Y, position.Z, 0.0f, 0.0f, 1.0f,
					color, uv[corner].X, uv[corner].Y, 0.0f, 0.0f
				};
				memcpy(vertices, &vertex, sizeof(vertex));
				vertices += sizeof(vertex);
				continue;
			}
			*(Vector3*)(vertices+fvfinfo.Get_Location_Offset()) = position;
			*(Vector3*)(vertices+fvfinfo.Get_Normal_Offset()) = Vector3(0.0f,0.0f,1.0f);
			*(unsigned int*)(vertices+fvfinfo.Get_Diffuse_Offset()) = color;
			*(Vector2*)(vertices+fvfinfo.Get_Tex_Offset(0)) = uv[corner];
			*(Vector2*)(vertices+fvfinfo.Get_Tex_Offset(1)) = Vector2(0.0f,0.0f);
			vertices += fvfinfo.Get_FVF_Size();
		}
	}
	return true;
}

void PointGroupClass::Prepare_Vertex_Arrays(const Matrix4x4 &view,
	Vector3 *locations, float *sizes, unsigned char *orientations,
	unsigned char *frames, int &vertex_count, int &polygon_count)
{
	if (Get_Flag(TRANSFORM) && Billboard) {
		if (transformed_loc.Length() < PointCount) {
			transformed_loc.Resize(PointCount * 2);
		}
		for (int i=0; i<PointCount; i++) {
			Vector4 result=view*locations[i];
			transformed_loc[i].X=result.X;
			transformed_loc[i].Y=result.Y;
			transformed_loc[i].Z=result.Z;
		}
		locations = &transformed_loc[0];
	}
	Update_Arrays(locations, sizes, orientations, frames,
		PointCount, PointLoc->Get_Count(), vertex_count, polygon_count);
}

#if defined(_WIN64)
// Recovery can reset the pipeline during a view command. Only inspect a
// matching revision here, without issuing commands while reading it.
static bool Matches_Sorted_Billboard_State(
	const PointGroupClass::SortedBillboardRun &run, VertexMaterialClass *material)
{
	using namespace rts::render;
	if (!run.ready || !material)
		return false;
	const LegacyPipelineState *pipeline = run.pipeline.Current(material->Get_Renderer_Material_State());
	if (!pipeline ||
		pipeline->rasterizer.frontCounterClockwise == ShaderClass::Is_Backface_Culling_Inverted() ||
		pipeline->lightingEnable != (!WW3D::Is_Coloring_Enabled() && material->Get_Lighting()) ||
		pipeline->ambientMaterialSource != static_cast<RenderMaterialSource>(material->Get_Ambient_Color_Source()) ||
		pipeline->diffuseMaterialSource != static_cast<RenderMaterialSource>(material->Get_Diffuse_Color_Source()) ||
		pipeline->emissiveMaterialSource != static_cast<RenderMaterialSource>(material->Get_Emissive_Color_Source())) {
		return false;
	}
#if defined(RTS_ZEROHOUR) && RTS_ZEROHOUR && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	return rts::quad::MatchesBillboardStages(*material, pipeline->textureStages, material->Particle_UV_Sources());
#else
	for (unsigned int i = 0; i < MeshBuilderClass::MAX_STAGES; ++i) {
		const LegacyTextureStageState &stage = pipeline->textureStages[i];
		if (material->Peek_Mapper(i) || stage.cameraSpacePosition ||
			stage.cameraSpaceNormal || stage.cameraSpaceReflectionVector ||
			stage.textureTransformEnable || stage.projectedCoordinates ||
			stage.textureTransformCount != 0U ||
			stage.textureCoordinateIndex != static_cast<unsigned int>(material->Get_UV_Source(i))) {
			return false;
		}
	}
	return true;
#endif
}

#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
static unsigned long long Active_Particle_Frame(rts::render::IGameRenderClientNativeOwner *owner)
{
	if (!owner || typeid(*owner) != typeid(NativeW3D2)) return 0;
	NativeW3D2 *native = static_cast<NativeW3D2 *>(owner);
	if (!native->Resources().IsOwnerThread() || native->IsAttachedToBorrowedBackend() ||
		native->ActiveRenderTargetKind() != rts::render::GAME_RENDER_TARGET_BACK_BUFFER ||
		!native->Renderer().IsFrameOpen())
		return 0;
	return native->Renderer().CurrentThreadedFrameSequence();
}

// A tracker entry can predate a failed material command. Keep every value
// check made by the ordinary owner before suppressing a repeated publication.
static bool Valid_Particle_Material(VertexMaterialClass *material)
{
	using namespace rts::render;
	const auto finiteValue = [](float value) {
		return value >= -FLT_MAX && value <= FLT_MAX;
	};
	const auto finiteColor = [&](const RenderFloat4 &c) {
		return finiteValue(c.x) && finiteValue(c.y) && finiteValue(c.z) && finiteValue(c.w);
	};
	const LegacyMaterialState &state = material->Get_Renderer_Material_State();
	if (!finiteColor(state.diffuse) || !finiteColor(state.ambient) ||
		!finiteColor(state.specular) || !finiteColor(state.emissive) ||
		!finiteValue(state.specularPower) ||
		static_cast<unsigned>(material->Get_Ambient_Color_Source()) > RENDER_MATERIAL_SOURCE_COLOR2 ||
		static_cast<unsigned>(material->Get_Diffuse_Color_Source()) > RENDER_MATERIAL_SOURCE_COLOR2 ||
		static_cast<unsigned>(material->Get_Emissive_Color_Source()) > RENDER_MATERIAL_SOURCE_COLOR2)
		return false;
	for (unsigned int i = 0; i < MeshBuilderClass::MAX_STAGES; ++i)
		if (static_cast<unsigned>(material->Get_UV_Source(i)) >= LEGACY_TEXTURE_STAGE_COUNT)
			return false;
	return true;
}

bool ParticlePublicationLane::CanHintSampler(rts::render::IGameRenderClientNativeOwner *owner) const
{
	return quadStream && Active_Particle_Frame(owner) &&
		static_cast<NativeW3D2 *>(owner)->CanReuseParticlePublication() &&
		!rts::render::HasLegacyStatePublicationFailure();
}

bool ParticlePublicationLane::ReuseMaterial(rts::render::IGameRenderClientNativeOwner *owner,
	VertexMaterialClass *material) const
{
	if (!Active_Particle_Frame(owner) ||
		!static_cast<NativeW3D2 *>(owner)->CanReuseParticlePublication() ||
		!material || typeid(*material) != typeid(VertexMaterialClass))
		return false;
	PointGroupClass::SortedBillboardRun live;
	live.ready = live.pipeline.Capture();
	return Matches_Sorted_Billboard_State(live, material) && Valid_Particle_Material(material);
}

bool ParticlePublicationLane::ReuseShader(rts::render::IGameRenderClientNativeOwner *owner,
	unsigned bits, const rts::render::LegacyMaterialState &material) const
{
	if (!frame || shader.ShaderBits() != bits || frame != Active_Particle_Frame(owner) ||
		!static_cast<NativeW3D2 *>(owner)->CanReuseParticlePublication())
		return false;
	// A setter can preserve the decoded bits but replace a combiner. Only
	// accept the exact revision captured immediately after a shader Apply.
	const auto *live = shader.Current(material);
	return live && live->rasterizer.frontCounterClockwise != ShaderClass::Is_Backface_Culling_Inverted();
}

void ParticlePublicationLane::PublishShader(rts::render::IGameRenderClientNativeOwner *owner,
	unsigned bits)
{
	frame = Active_Particle_Frame(owner);
	if (frame && (!shader.Capture() || shader.ShaderBits() != bits))
		frame = 0;
}

// A streak normally leaves PRELIT_DIFFUSE and identity world in the
// tracker, but may have failed or pumped arbitrary commands. Re-establish
// those facts after GET_VIEW. Never infer shader state from the streak.
static bool Resume_After_Streak(PointGroupClass::SortedBillboardRun &run,
	rts::render::IGameRenderClientNativeOwner *owner, VertexMaterialClass *material,
	TextureClass *texture, const rts::render::RenderMatrix4 &view, unsigned long long frame)
{
	using namespace rts::render;
	if (!frame || frame != Active_Particle_Frame(owner) ||
		!material || typeid(*material) != typeid(VertexMaterialClass) ||
		!texture || typeid(*texture) != typeid(TextureClass) ||
		!texture->Is_Initialized() || texture->Is_Procedural())
		return false;
	if (!MatchesTrackedBillboardView(view))
		return false;

	for (float value : view.values)
		if (!(value >= -FLT_MAX && value <= FLT_MAX)) return false;
	if (!Valid_Particle_Material(material)) return false;

	PointGroupClass::SortedBillboardRun candidate;
	candidate.ready = candidate.pipeline.Capture();
	if (!Matches_Sorted_Billboard_State(candidate, material)) return false;
	run.pipeline = candidate.pipeline;
	run.ready = true;
	++run.resumeAttempts;
	return true;
}
#endif
#endif

#if defined(_WIN64)
template<bool particleBatch, bool compact>
void PointGroupClass::Render_Internal(RenderInfoClass &rinfo, SortedBillboardRun *run)
#else
void PointGroupClass::Render(RenderInfoClass &rinfo)
#endif
{
#if !defined(_WIN64)
	const bool particleBatch = false;
#endif
	/// @todo lorenzen asks: is particle culling in the shader perhaps faster than in DoParticles? Fix winding and find out...
	// NB: the winding for pointgroups is wrong, but we
	// are disabling culling for particles anyway
	Shader.Set_Cull_Mode(ShaderClass::CULL_MODE_DISABLE);

	// If no points, do nothing:
	if (PointCount == 0) {
#if defined(_WIN64)
		if (run) run->ready = false;
#endif
		return;
	}

	WWASSERT(PointLoc && PointLoc->Get_Array());

	// Process texture reductions:
//	if (Texture) Texture->Process_Reduction();

	// Pointers which point into existing buffers (member or static):
	Vector3 *current_loc = nullptr;
	Vector4 *current_diffuse = nullptr;
	float *current_size = nullptr;
	unsigned char *current_orient = nullptr;
	unsigned char *current_frame = nullptr;

	// If there is a color or alpha array enable gradient in shader - otherwise disable.
   float value_255 = 0.9961f;	//254 / 255
	bool default_white_opaque = (	DefaultPointColor.X > value_255 &&
											DefaultPointColor.Y > value_255 &&
											DefaultPointColor.Z > value_255 &&
											DefaultPointAlpha > value_255);

	// The reason we check for lack of texture here is that SR seems to render black triangles
	// rather than white triangles as would be expected) when there is no texture AND no gradient.
	if (particleBatch || PointDiffuse || !default_white_opaque || !Texture) {
		Shader.Set_Primary_Gradient(ShaderClass::GRADIENT_MODULATE);
	} else {
		Shader.Set_Primary_Gradient(ShaderClass::GRADIENT_DISABLE);
	}

	// If Texture is non-null enable texturing in shader - otherwise disable.
	if (particleBatch || Texture) {
		Shader.Set_Texturing(ShaderClass::TEXTURING_ENABLE);
	} else {
		Shader.Set_Texturing(ShaderClass::TEXTURING_DISABLE);
	}

	// If there is an active point table, use it to compress the point
	// locations/colors/alphas/sizes/orientations/frames.
	if (!particleBatch && APT) {
		// Resize compressed result arrays if needed (2x guardband to prevent
		// frequent reallocations):

		/// @todo lorenzen sez: precompute pointers to indexed array elements, below

		if (compressed_loc.Length() < PointCount) {
			compressed_loc.Resize(PointCount * 2);
		}
		VectorProcessorClass::CopyIndexed(&compressed_loc[0],
			PointLoc->Get_Array(), APT->Get_Array(), PointCount);
		current_loc = &compressed_loc[0];
		if (PointDiffuse) {
			if (compressed_diffuse.Length() < PointCount) {
				compressed_diffuse.Resize(PointCount * 2);
			}
			VectorProcessorClass::CopyIndexed(&compressed_diffuse[0],
				PointDiffuse->Get_Array(), APT->Get_Array(), PointCount);
			current_diffuse = &compressed_diffuse[0];
		}
		if (PointSize) {
			if (compressed_size.Length() < PointCount) {
				compressed_size.Resize(PointCount * 2);
			}
			VectorProcessorClass::CopyIndexed(&compressed_size[0],
				PointSize->Get_Array(), APT->Get_Array(), PointCount);
			current_size = &compressed_size[0];
		}
		if (PointOrientation) {
			if (compressed_orient.Length() < PointCount) {
				compressed_orient.Resize(PointCount * 2);
			}
			VectorProcessorClass::CopyIndexed(&compressed_orient[0],
				PointOrientation->Get_Array(), APT->Get_Array(), PointCount);
			current_orient = &compressed_orient[0];
		}
		if (PointFrame) {
			if (compressed_frame.Length() < PointCount) {
				compressed_frame.Resize(PointCount * 2);
			}
			VectorProcessorClass::CopyIndexed(&compressed_frame[0],
				PointFrame->Get_Array(), APT->Get_Array(), PointCount);
			current_frame = &compressed_frame[0];
		}
	} else if (!particleBatch) {
		current_loc = PointLoc->Get_Array();
		if (PointDiffuse) {
			current_diffuse = PointDiffuse->Get_Array();
		}
		if (PointSize) {
			current_size = PointSize->Get_Array();
		}
		if (PointOrientation) {
			current_orient = PointOrientation->Get_Array();
		}
		if (PointFrame) {
			current_frame = PointFrame->Get_Array();
		}
	}

	// Get the world and view matrices
	Matrix4x4 view;
	const bool fused_billboards = particleBatch || Can_Pack_Billboard_Quads(
		dynamic_fvf_type, sizeof(VertexFormatXYZNDUV2));
#if defined(_WIN64)
	// Keep GET_VIEW as the rigid flush and completion boundary. An initialized
	// file texture's base Apply publishes the effective stage and sampler but
	// does not inspect the view. Derived Apply implementations may do so.
	std::optional<rts::render::NativeGameRenderOwnerScope> billboardOwner;
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	const bool interrupted = !compact && particleBatch && run && run->afterStreak && !run->ready;
	if (run) run->afterStreak = false;
	// Compact entry has just checked the live group. Nothing through the
	// shader bit setters above can replace the texture or the arrays.
	if constexpr (compact)
		billboardOwner.emplace();
	else if (run && (run->ready || interrupted) && fused_billboards && PointDiffuse && Texture &&
		Texture->Is_Initialized() && !Texture->Is_Procedural() &&
		typeid(*Texture) == typeid(TextureClass))
		billboardOwner.emplace();
	const unsigned long long resumeFrame = interrupted && billboardOwner ?
		Active_Particle_Frame(billboardOwner->Get()) : 0;
	if (interrupted && !resumeFrame) billboardOwner.reset();
#endif
	PackedQuadCommand command;
	auto &capturedView = command.packet.billboardView;
#ifdef RTS_TYPED_POINT_OWNER
	command.warm = compact;
#endif
#if defined(_M_X64) || defined(__x86_64__)
	bool deferredView = compact || (particleBatch && run && run->quadPack && billboardOwner);
	if (deferredView) {
		if (!Read_Packed_Quad_View(*billboardOwner, capturedView,
			compact || (run->directBillboards && run->pointStream) ? &command : nullptr)) {
			run->ready = false;
			return;
		}
		if (run->rawViews) ++*run->rawViews;
	} else
#endif
	if (!rts::render::GetGameTransformChecked(rts::render::GAME_TRANSFORM_VIEW,
		&view, billboardOwner ? &capturedView : nullptr,
		billboardOwner ? &*billboardOwner : nullptr)) {
		if (run) run->ready = false;
		return;
	}
#else
	rts::render::GetGameTransform(rts::render::GAME_TRANSFORM_VIEW, &view);
#endif

	// Update the arrays with the offsets.
	int vnum, pnum;

	if (fused_billboards) {
		vnum = PointCount * 4;
		pnum = PointCount * 2;
	} else {
		Prepare_Vertex_Arrays(view, current_loc, current_size, current_orient,
			current_frame, vnum, pnum);
	}

	// the locations are now in view space
	// so set world and view matrices to identity and render

#if defined(_WIN64)
	// A warm snapshot issues neither identity command. The setter only
	// reads this matrix, including during a reentrant transition fallback.
	static const Matrix4x4 identity(true);
#else
	Matrix4x4 identity(true);
#endif
#if defined(_WIN64)
	// Keep every live readiness check. A callback can invalidate the
	// renderer even while the aggregate's lifetime remains pinned.
	const auto rendererActive = [&]() {
		if (!billboardOwner)
			return rts::render::IsNativeGameRendererActive();
		return command.ready(*billboardOwner);
	};
	const bool runEligible = run && fused_billboards && PointDiffuse &&
		Texture && Texture->Is_Initialized() &&
		Shader.Get_Dst_Blend_Func() != ShaderClass::DSTBLEND_ZERO &&
		Shader.Get_Alpha_Test() == ShaderClass::ALPHATEST_DISABLE &&
		WW3D::Is_Sorting_Enabled() && rendererActive();
	bool resumed = false;
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	if (interrupted && runEligible && billboardOwner)
		resumed = Resume_After_Streak(*run, billboardOwner->Get(), PointMaterial, Texture, capturedView, resumeFrame);
#endif
	const bool checkRun = runEligible && run->ready;
	// Resuming normally requires a fresh shader, even if the bits match.
	bool changeShader = checkRun && (resumed || run->pipeline.ShaderBits() != Shader.Get_Bits());
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	if (resumed && run->lane && run->lane->ReuseShader(billboardOwner->Get(), Shader.Get_Bits(),
		PointMaterial->Get_Renderer_Material_State())) {
		changeShader = false;
		++run->lane->pointShaderHits;
	}
#endif
	// The native shader publishes only culling and shader-owned fields. It
	// does not consume the view. Validate the previous pipeline before a
	// transition, then let the new shader publish all of its own combiners.
	bool snapshotView = resumed || (checkRun && billboardOwner && billboardOwner->Get() &&
		Matches_Sorted_Billboard_State(*run, PointMaterial));
	bool finiteSnapshot = false;
#if defined(_M_X64) || defined(__x86_64__)
	finiteSnapshot = snapshotView && deferredView && rts::quad::FiniteView(capturedView.values);
#endif
	if (snapshotView && !finiteSnapshot) {
#ifdef RTS_TYPED_POINT_OWNER
		// Scalar comparisons may trap and reenter the renderer.
		command.continuation = nullptr;
#endif
		// The ordinary restore command rejects nonfinite transforms, even
		// when VB admission fails. Check before skipping that command.
		for (float value : capturedView.values) {
			if (!(value >= -FLT_MAX && value <= FLT_MAX)) {
				if (changeShader) {
					// Preserve the full transition and its restore failure.
					snapshotView = false;
					break;
				}
				run->ready = false;
				rts::render::RecordGameRenderFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT);
				return;
			}
		}
	}
	if (!snapshotView)
	{
#ifdef RTS_TYPED_POINT_OWNER
		command.continuation = nullptr;
#endif
		billboardOwner.reset();
	}
	if (!checkRun)
#endif
		rts::render::SetGameTransform(rts::render::GAME_TRANSFORM_WORLD,
			identity);
#if defined(_WIN64)
	if (!snapshotView)
#endif
		rts::render::SetGameTransform(rts::render::GAME_TRANSFORM_VIEW, identity);

#if defined(_WIN64)
	// Mapped materials and nonstandard textures retain the full view scope.
	// Recheck after SET_VIEW, which can service another owner completion.
	bool allowTransition = false;
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	if (!snapshotView && changeShader && Texture && Texture->Is_Initialized() &&
		!Texture->Is_Procedural() && typeid(*Texture) == typeid(TextureClass))
		allowTransition = true;
#endif
	const bool reuse = snapshotView || (checkRun && (!changeShader || allowTransition) &&
		Matches_Sorted_Billboard_State(*run, PointMaterial));
	if (run) run->ready = false; // A failed VB, lock or submission breaks the run.
	if (checkRun && !reuse)
		rts::render::SetGameTransform(rts::render::GAME_TRANSFORM_WORLD, identity);
#ifdef RTS_TYPED_POINT_OWNER
	// Sample the same warm shader/texture interval in the control and pilot.
	// A calibration pair lets the report subtract one clock-read interval.
	auto *profile = snapshotView && command.native ? run->billboardCounters : nullptr;
	const bool sample = profile && profile->profileFusion && ++profile->stateCalls % 61U == 1U;
	const auto calibration = sample ? rts::frame_timing::Capture::clock() : 0;
	const auto start = sample ? rts::frame_timing::Capture::clock() : 0;
	// An unchanged shader issues no command. The first readiness check
	// may still use the view, but Apply must never inherit it.
	if (!run || !run->pointShader || (!changeShader && !run->directDispatch))
		command.continuation = nullptr;
#endif
	if (reuse) {
		if (changeShader) {
#ifdef RTS_TYPED_POINT_OWNER
			if (snapshotView && run->pointShader && command.tryShader(*billboardOwner, Shader)) {
				if (run->billboardCounters) ++run->billboardCounters->pinnedShaderAttempts;
			} else
#endif
				rts::render::SetGameShader(Shader);
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
			if (snapshotView && run->lane)
				run->lane->PublishShader(billboardOwner->Get(), Shader.Get_Bits());
#endif
		}
		// A readiness, view or shader callback can reset the particle
		// manager and remove the texture that admitted this run.
		if (!Texture) {
			billboardOwner.reset();
#if defined(_M_X64) || defined(__x86_64__)
			if (deferredView) rts::quad::UnpackView(capturedView.values, view);
#endif
			rts::render::SetGameTransform(rts::render::GAME_TRANSFORM_VIEW, view);
			return;
		}
		// Preserve the ordinary texture path on shader failure. A successful
		// transition still performs virtual Apply and reacquires the handle.
		if (changeShader && rts::render::HasLegacyStatePublicationFailure()) {
			if (snapshotView) {
				snapshotView = false;
				billboardOwner.reset();
				rts::render::SetGameTransform(rts::render::GAME_TRANSFORM_VIEW, identity);
			}
			rts::render::SetGameTexture(0, Texture);
		} else if (snapshotView && run->emitterBatch) {
			// Reuse the GET_VIEW pin. Apply still publishes the effective
			// texture and checks its current sampling authority.
#ifdef RTS_TYPED_POINT_OWNER
			// Apply and handle resolution may service arbitrary callbacks.
			// Only a subsequent clean bind starts a new interval.
			if (run->directDispatch && command.tryTexture(*billboardOwner, *Texture,
				[] { return rts::render::GetPublishedTextureStage(0); }))
			{
				if (run->billboardCounters) ++run->billboardCounters->directBinds;
			}
			else if (command.warm)
				Texture->Bind_Repeated_Billboard(*billboardOwner, &command.continuation);
			else
#endif
				Texture->Bind_Repeated_Billboard(*billboardOwner);
		} else
			Texture->Bind_Repeated_Billboard();
#ifdef RTS_TYPED_POINT_OWNER
		if (sample) {
			const auto end = rts::frame_timing::Capture::clock();
			if (calibration && start >= calibration && end >= start) {
				++profile->stateSamples;
				profile->stateTicks += end - start;
				profile->clockTicks += start - calibration;
			}
		}
#endif
	} else
#endif
	{
		rts::render::SetGameMaterial(PointMaterial);
		rts::render::SetGameShader(Shader);
		rts::render::SetGameTexture(0, Texture);
	}
#if defined(_WIN64)
	const bool preparedRun = runEligible && run->pipeline.Capture();
#endif

	// Enable sorting if the primitives are translucent and alpha testing is not enabled.
	// TheSuperHackers @bugfix stephanmeesters 30/06/2026 However, do not apply sorting to ground-aligned particles.
	// This improves performance and resolves rendering artifacts caused by clipping between ground-aligned particles and billboard particles.
	const bool sort = Billboard &&
	                  Shader.Get_Dst_Blend_Func() != ShaderClass::DSTBLEND_ZERO &&
	                  Shader.Get_Alpha_Test() == ShaderClass::ALPHATEST_DISABLE &&
	                  WW3D::Is_Sorting_Enabled();

	IndexBufferClass *indexbuffer;
	int	verticesperprimitive;/// lorenzen fixed
	int current;
	int delta;

	/// @todo lorenzen sez: if tri-based particles are not supported, elim this test
	if (PointMode == QUADS) {
		verticesperprimitive = 2;
		indexbuffer = sort ? static_cast <IndexBufferClass*> (SortingQuads) : static_cast <IndexBufferClass*> (Quads);
	} else {
		verticesperprimitive = 3;
		indexbuffer = sort ? static_cast <IndexBufferClass*> (SortingTris) : static_cast <IndexBufferClass*> (Tris);
	}

	const float *streamView = nullptr;
#if defined(_WIN64)
	if (particleBatch && snapshotView && sort && (compact || (run && run->stream)) &&
		PointMode == QUADS && vnum <= MAX_VB_SIZE)
		streamView = capturedView.values;
#endif
	current = 0;
	while (current<vnum)
	{
		delta=MIN(vnum-current,MAX_VB_SIZE);
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		// Only a pinned, one-chunk particle run can use the typed pool.
		// Re-read all inputs after GET_VIEW, shader publication and Apply.
		if (streamView && (compact || run->directBillboards) && delta % 4 == 0 && PointCount == delta / 4 &&
			PointDiffuse && PointDiffuse->Get_Array() &&
			Can_Pack_Billboard_Quads(dynamic_fvf_type, sizeof(VertexFormatXYZNDUV2)) &&
			rts::quad::NearestMode()) {
			auto *stats = run->billboardCounters;
			if (stats) ++stats->eligible;
			DynamicVBAccessClass::BillboardStream reservation(delta);
			if (auto *out = reservation.Data()) {
				if (stats) ++stats->reserved;
				// This is the original reservation, after all callback boundaries.
				// An unsuccessful probe writes nothing and retains the live packer.
				const bool prepared = !compact && run->ahead && run->ahead->copy(out, PointCount,
					streamView, Particle_Table_Generation(), PointLoc->Get_Array(),
					PointDiffuse->Get_Array(), PointSize->Get_Array(), PointOrientation->Get_Array());
				if (!prepared && (compact || run->pointStream)) {
					const auto writeQuads = [&] {
						Pack_Particle_Quad_Vertices<true, true>(reinterpret_cast<unsigned char *>(out),
							PointCount, view, PointLoc->Get_Array(), PointDiffuse->Get_Array(),
							PointSize->Get_Array(), PointOrientation->Get_Array(),
							packedParticleOffsets, _QuadVertexUVFrameTable[0], streamView);
					};
					if (!compact && run->held && !run->billboardRun)
						run->held->pack(out, PointCount, streamView, Particle_Table_Generation(),
							PointLoc->Get_Array(), PointDiffuse->Get_Array(), PointSize->Get_Array(),
							PointOrientation->Get_Array(), writeQuads);
					else if ((compact || run->microQuads) && standardParticleUV) {
						// Only cache the verified frame-zero compact writer. A
						// miss writes into this reservation exactly once, after Apply.
						const auto writeStandard = [&] {
							Pack_Particle_Quad_Vertices<true, true, true>(reinterpret_cast<unsigned char *>(out),
								PointCount, view, PointLoc->Get_Array(), PointDiffuse->Get_Array(),
								PointSize->Get_Array(), PointOrientation->Get_Array(),
								packedParticleOffsets, _QuadVertexUVFrameTable[0], streamView);
						};
						if (compact && run->held)
							run->held->pack(out, PointCount, streamView, Particle_Table_Generation(),
								PointLoc->Get_Array(), PointDiffuse->Get_Array(), PointSize->Get_Array(),
								PointOrientation->Get_Array(), writeStandard);
						else writeStandard();
						if (run->microQuads && run->pointCounters) {
							++run->pointCounters->microGroups;
							run->pointCounters->microPoints += PointCount;
						}
					} else writeQuads();
					if (run->pointCounters) {
						++run->pointCounters->groups;
						run->pointCounters->points += PointCount;
					}
				} else if (!prepared)
					Pack_Particle_Quad_Vertices<true>(reinterpret_cast<unsigned char *>(out),
						PointCount, view, PointLoc->Get_Array(), PointDiffuse->Get_Array(),
						PointSize->Get_Array(), PointOrientation->Get_Array(),
						packedParticleOffsets, _QuadVertexUVFrameTable[0], streamView);
				reservation.Commit();
				if (!rendererActive()) {
					rts::render::RecordGameRenderFailure(rts::render::RENDER_RESULT_FAILED);
					break;
				}
				const auto *committed = reservation.Committed_Data();
				std::optional<rts::point::KeyScope> keys;
				if (prepared && committed && run->ahead->page->keysEnabled)
					keys.emplace(committed, run->ahead->packed(), run->ahead->count,
						run->ahead->depths(), run->ahead->page->fp);
#ifdef RTS_TYPED_POINT_OWNER
				// streamView implies exactly one nonempty, bounded chunk. Read
				// the live index buffer only after the post-Commit owner probe.
				if (compact && command.native && command.native == billboardOwner->Get()) {
					if (!command.submit(committed, static_cast<unsigned>(delta),
						SortingQuads ? SortingQuads->Get_Index_Data() : nullptr,
						SortingQuads ? SortingQuads->Get_Initialized_Index_Count() : 0U))
						break;
					if (stats) {
						++stats->compactDraws;
						stats->compactPoints += delta / 4;
					}
				} else
#endif
				if (!Submit_Native_Sorted_Quads(committed,
					static_cast<unsigned int>(delta), sizeof(VertexFormatXYZNDUV2), dynamic_fvf_type,
					SortingQuads ? SortingQuads->Get_Index_Data() : nullptr,
					SortingQuads ? SortingQuads->Get_Initialized_Index_Count() : 0U,
					&capturedView, &*billboardOwner, true, &command))
					break;
				if (stats) {
					++stats->submitted;
					stats->quads += delta / 4;
					if (changeShader) {
						++stats->shaderChanges;
						if (preparedRun && run->pipeline.ReusedShaderPublication())
							++stats->shaderReturns;
					}
#ifdef RTS_TYPED_POINT_OWNER
					if (command.native) ++stats->typed;
#endif
				}
				++run->streamAccepted;
				current += delta;
				if constexpr (compact) break;
				continue;
			}
		}
#endif
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#ifdef RTS_TYPED_POINT_OWNER
		// A declined reservation leaves growth and release to the ordinary
		// allocator, which may call out even before a new lock is obtained.
		command.continuation = nullptr;
#endif
		if (deferredView) {
			rts::quad::UnpackView(capturedView.values, view);
			deferredView = false;
		}
#endif
		DynamicVBAccessClass PointVerts(
			sort ? rts::render::GAME_BUFFER_TYPE_DYNAMIC_SORTED :
			rts::render::GAME_BUFFER_TYPE_DYNAMIC_IMMEDIATE,
			dynamic_fvf_type, delta);
		if (!PointVerts.Is_Valid()) {
			break;
		}

		// Copy in the data to the VB
		{
			DynamicVBAccessClass::WriteLockClass Lock(&PointVerts);
			unsigned char *vb=(unsigned char*)Lock.Get_Formatted_Vertex_Array();
			if (!Lock.Is_Locked() || vb == nullptr) {
				break;
			}
			const FVFInfoClass& fvfinfo=PointVerts.FVF_Info();
			if (fused_billboards) {
				if (!Pack_Billboard_Quad_Chunk(vb, fvfinfo, view, current, delta, particleBatch && sort, streamView)) {
					break;
				}
			} else {
				Pack_Vertex_Chunk(vb, fvfinfo, current_diffuse, current, delta);
			}
			if (!Lock.Commit()) {
				break;
			}
		}

#if defined(_WIN64)
		if (sort && PointMode == QUADS && rendererActive()) {
			if (!Submit_Native_Sorted_Quads(PointVerts.Get_Sorted_Vertex_Data(),
				static_cast<unsigned int>(delta), PointVerts.FVF_Info().Get_FVF_Size(),
				PointVerts.FVF_Info().Get_FVF(),
				SortingQuads ? SortingQuads->Get_Index_Data() : nullptr,
				SortingQuads ? SortingQuads->Get_Initialized_Index_Count() : 0U,
				snapshotView ? &capturedView : nullptr,
				snapshotView ? &*billboardOwner : nullptr, streamView != nullptr)) {
				break;
			}
			if (streamView) ++run->streamAccepted;
			current += delta;
			continue;
		}
		if (snapshotView) {
			// Never submit view-space geometry through a buffered fallback
			// while the tracker still holds the camera.
			rts::render::RecordGameRenderFailure(rts::render::RENDER_RESULT_FAILED);
			break;
		}
#endif
		rts::render::SetGameIndexBuffer(indexbuffer, 0);
		if (!rts::render::SetGameVertexBuffer(PointVerts)) {
			break;
		}

		if ( sort )
		{
				rts::render::DrawGameSortedTriangles(
					0, delta / verticesperprimitive, 0, delta);
		}
		else
		{
			rts::render::DrawGameTriangles(0, delta / verticesperprimitive, 0,
				delta);
		}

		current+=delta;
	}

#if defined(_WIN64)
	if (preparedRun && sort && current == vnum && rendererActive())
		run->ready = true;
	if (snapshotView) {
		if (rts::render::MatchesTrackedBillboardView(capturedView))
			return;
		// A completion reset the tracker. Preserve the ordinary restore path.
		run->ready = false;
	}
#if defined(_M_X64) || defined(__x86_64__)
	if (deferredView) rts::quad::UnpackView(capturedView.values, view);
#endif
#endif
	// restore the matrices
	rts::render::SetGameTransform(rts::render::GAME_TRANSFORM_VIEW, view);
}

#if defined(_WIN64)
void PointGroupClass::Render(RenderInfoClass &rinfo, SortedBillboardRun *run)
{
	Render_Internal<false>(rinfo, run);
}

bool PointGroupClass::Try_Render_Particle_Emitter(RenderInfoClass &rinfo, SortedBillboardRun &run,
	const ParticleEmitter &emitter)
{
#ifdef RTS_TYPED_POINT_OWNER
	// Keep the ordinary setters whenever releasing the old binding can
	// destroy it and reenter the manager, or arrays need a reference change.
	if (!run.compactEmitters || !run.ready || run.afterStreak ||
		!run.stream || !run.emitterBatch || !run.directBillboards || !run.pointStream ||
		!run.quadPack || run.ahead || (run.held && !run.billboardRun) || emitter.count <= 0 ||
		emitter.count > (run.billboardRun ? MAX_QUAD_POINTS : 32) ||
		!emitter.shader || !emitter.texture || !emitter.texture->Is_Initialized() ||
		emitter.texture->Is_Procedural() || &typeid(*emitter.texture) != &typeid(TextureClass) ||
		!PointLoc || !PointDiffuse || !PointSize || !PointOrientation ||
		PointLoc != emitter.locations || PointDiffuse != emitter.colors ||
		PointSize != emitter.sizes || PointOrientation != emitter.orientations ||
		APT || PointFrame || FrameRowColumnCountLog2 || !Texture || Texture->Num_Refs() <= 1)
		return false;

	// Transfer the owned lookup reference, including on same-texture hits.
	// No release or pointer below this point may require a retry.
	Texture->Release_Ref();
	Texture = emitter.texture;
	Shader = *emitter.shader;
	Flags |= 1 << TRANSFORM;
	Billboard = true;
	PointMode = QUADS;
	DefaultPointFrame = 0;
	PointCount = emitter.count;
	VPXMin = VPYMin = VPXMax = VPYMax = 0.0f;
	if (run.billboardCounters) ++run.billboardCounters->compactBindings;
	Render_Internal<true, true>(rinfo, &run);
	return true;
#else
	(void)rinfo;
	(void)run;
	(void)emitter;
	return false;
#endif
}

#ifdef RTS_TYPED_POINT_OWNER
// The group already owns this binding, including a pending batch assembled
// from several emitters. This check never takes or transfers a lookup ref.
static bool Can_Render_Billboard_Run(const PointGroupClass::SortedBillboardRun &run,
	TextureClass *texture, int count)
{
	return run.billboardRun && run.ready && !run.afterStreak && run.stream && run.emitterBatch &&
		run.pointStream && run.directBillboards && run.quadPack && !run.ahead &&
		count > 0 && count <= MAX_QUAD_POINTS && texture && texture->Is_Initialized() &&
		!texture->Is_Procedural() && &typeid(*texture) == &typeid(TextureClass);
}
#endif

void PointGroupClass::Render_Particle_Batch(RenderInfoClass &rinfo, SortedBillboardRun &run,
	ShareBufferClass<Vector3> *locations, ShareBufferClass<Vector4> *colors,
	ShareBufferClass<float> *sizes, ShareBufferClass<unsigned char> *orientations, int count)
{
	// Keep the same references and residual state as Set_Arrays, including
	// the first batch after a generic emitter changed the active arrays.
	if (PointLoc == locations && PointDiffuse == colors && PointSize == sizes &&
		PointOrientation == orientations && !APT && !PointFrame && count >= 0) {
		PointCount = count;
		VPXMin = VPYMin = VPXMax = VPYMax = 0.0f;
	} else {
		Set_Arrays(locations, colors, nullptr, sizes, orientations, nullptr, count);
	}
	// Decide before GET_VIEW can pump a completion. Both instantiations
	// still revalidate the actual layout and live buffers before writing.
	if (count > 0 && count <= MAX_QUAD_POINTS && PointDiffuse && Texture &&
		Can_Pack_Billboard_Quads(dynamic_fvf_type, sizeof(VertexFormatXYZNDUV2))) {
#ifdef RTS_TYPED_POINT_OWNER
		if (run.billboardRun) {
			auto *stats = run.billboardCounters;
			if (stats) ++stats->runBatchProbes;
			if (PointCount == count && Can_Render_Billboard_Run(run, Texture, count)) {
				if (stats) {
					++stats->runBatches;
					stats->runBatchPoints += count;
				}
				// Like a single compact emitter, consume any post-admission
				// failure here. A second render could duplicate committed work.
				Render_Internal<true, true>(rinfo, &run);
				return;
			}
		}
#endif
		Render_Internal<true>(rinfo, &run);
	} else
		Render_Internal<false>(rinfo, &run);
}
#endif





/**************************************************************************
 * PointGroupClass::Update_Arrays -- Update all arrays used in rendering  *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   11/17/1998 NH  : Created.                                            *
 *========================================================================*/
void PointGroupClass::Update_Arrays(
	Vector3 *point_loc,
	float *point_size,
	unsigned char *point_orientation,
	unsigned char *point_frame,
	int active_points,
	int total_points,
	int &vnum,
	int &pnum)
{
	int verts_per_point = (PointMode == QUADS) ? 4 : 3;
	int polys_per_point = (PointMode == QUADS) ? 2 : 1;

	// total_vnum/pnum reflect the size of the point arrays passed to the
	// point group. These (instead of vnum/pnum, which reflect the number of
	// active points) are used for the resize logic - the idea is that these
	// numbers will vary less often than the active numbers.
	int total_vnum = verts_per_point * total_points;
	vnum = verts_per_point * active_points;
	pnum = polys_per_point * active_points;

	// Resize the arrays if they are too small. We only need to check the length of one array
	// since they always all have the same length.

	/// @todo lorenzen sez: precompute params below

	if (VertexLoc.Length() < total_vnum) {
		// Resize arrays (2x guardband to prevent frequent reallocations).
		VertexLoc.Resize(total_vnum * 2, nullptr);
		VertexUV.Resize(total_vnum * 2, nullptr);
	}

	int vert, i;

	/*
	** Generate the vertex locations from the point locations (note that both are in camera space).
	** Vertex locations depend on the point mode and the points' orientation and size
	*/

	// This defines the loop we run: the LSB indicates whether there is a size override array, the
	// next bit indicates whether there is an orientation override array, and the higher bits
	// indicate the point mode.
	enum LoopSelectionEnum {
		TRIS_NOSIZE_NOORIENT		= ((int)TRIS << 2) + 0,
		TRIS_SIZE_NOORIENT		= ((int)TRIS << 2) + 1,
		TRIS_NOSIZE_ORIENT		= ((int)TRIS << 2) + 2,
		TRIS_SIZE_ORIENT			= ((int)TRIS << 2) + 3,
		QUADS_NOSIZE_NOORIENT	= ((int)QUADS << 2) + 0,
		QUADS_SIZE_NOORIENT		= ((int)QUADS << 2) + 1,
		QUADS_NOSIZE_ORIENT		= ((int)QUADS << 2) + 2,
		QUADS_SIZE_ORIENT			= ((int)QUADS << 2) + 3,
		SCREEN_NOSIZE_NOORIENT	= ((int)SCREENSPACE << 2) + 0,
		SCREEN_SIZE_NOORIENT		= ((int)SCREENSPACE << 2) + 1,
		SCREEN_NOSIZE_ORIENT		= ((int)SCREENSPACE << 2) + 2,
		SCREEN_SIZE_ORIENT		= ((int)SCREENSPACE << 2) + 3,
	};
	LoopSelectionEnum loop_sel = (LoopSelectionEnum)(((int)PointMode << 2) +
		(point_orientation ? 2 : 0) + (point_size ? 1 : 0));

	vert = 0;
	Vector3 *vertex_loc = &VertexLoc[0];


	/// @todo lorenzen sez: this switch statement may be done more compactly another way... look into it

	switch (loop_sel) {

		case TRIS_NOSIZE_NOORIENT:
			{
				// Setup constant vertex offsets (since size and orientation are invariants)
				Vector3 scaled_offset[3];
				scaled_offset[0] = _TriVertexLocationOrientationTable[DefaultPointOrientation][0] * DefaultPointSize;
				scaled_offset[1] = _TriVertexLocationOrientationTable[DefaultPointOrientation][1] * DefaultPointSize;
				scaled_offset[2] = _TriVertexLocationOrientationTable[DefaultPointOrientation][2] * DefaultPointSize;

				// Add vertex offsets to point locations to get vertex locations
				for (i = 0; i < active_points; i++) {
					vertex_loc[vert + 0] = point_loc[i] + scaled_offset[0];
					vertex_loc[vert + 1] = point_loc[i] + scaled_offset[1];
					vertex_loc[vert + 2] = point_loc[i] + scaled_offset[2];
					vert += 3;
				}
			}
			break;

		case TRIS_SIZE_NOORIENT:
			{
				// Scale vertex offsets and add them to point locations to get vertex locations
				for (i = 0; i < active_points; i++) {
					vertex_loc[vert + 0] = point_loc[i] +
						_TriVertexLocationOrientationTable[DefaultPointOrientation][0] * point_size[i];
					vertex_loc[vert + 1] = point_loc[i] +
						_TriVertexLocationOrientationTable[DefaultPointOrientation][1] * point_size[i];
					vertex_loc[vert + 2] = point_loc[i] +
						_TriVertexLocationOrientationTable[DefaultPointOrientation][2] * point_size[i];
					vert += 3;
				}
			}
			break;

		case TRIS_NOSIZE_ORIENT:
			{
				// Scale vertex offsets and add them to point locations to get vertex locations
				for (i = 0; i < active_points; i++) {
					vertex_loc[vert + 0] = point_loc[i] +
						_TriVertexLocationOrientationTable[point_orientation[i]][0] * DefaultPointSize;
					vertex_loc[vert + 1] = point_loc[i] +
						_TriVertexLocationOrientationTable[point_orientation[i]][1] * DefaultPointSize;
					vertex_loc[vert + 2] = point_loc[i] +
						_TriVertexLocationOrientationTable[point_orientation[i]][2] * DefaultPointSize;
					vert += 3;
				}
			}
			break;

		case TRIS_SIZE_ORIENT:
			{
				// Scale vertex offsets and add them to point locations to get vertex locations
				for (i = 0; i < active_points; i++) {
					vertex_loc[vert + 0] = point_loc[i] +
						_TriVertexLocationOrientationTable[point_orientation[i]][0] * point_size[i];
					vertex_loc[vert + 1] = point_loc[i] +
						_TriVertexLocationOrientationTable[point_orientation[i]][1] * point_size[i];
					vertex_loc[vert + 2] = point_loc[i] +
						_TriVertexLocationOrientationTable[point_orientation[i]][2] * point_size[i];
					vert += 3;
				}
			}
			break;

		case QUADS_NOSIZE_NOORIENT:
			{
				// Setup constant vertex offsets (since size and orientation are invariants)
				Vector3 scaled_offset[4];
				scaled_offset[0] = _QuadVertexLocationOrientationTable[DefaultPointOrientation][0] * DefaultPointSize;
				scaled_offset[1] = _QuadVertexLocationOrientationTable[DefaultPointOrientation][1] * DefaultPointSize;
				scaled_offset[2] = _QuadVertexLocationOrientationTable[DefaultPointOrientation][2] * DefaultPointSize;
				scaled_offset[3] = _QuadVertexLocationOrientationTable[DefaultPointOrientation][3] * DefaultPointSize;

				// Add vertex offsets to point locations to get vertex locations
				for (i = 0; i < active_points; i++) {
					vertex_loc[vert + 0] = point_loc[i] + scaled_offset[0];
					vertex_loc[vert + 1] = point_loc[i] + scaled_offset[1];
					vertex_loc[vert + 2] = point_loc[i] + scaled_offset[2];
					vertex_loc[vert + 3] = point_loc[i] + scaled_offset[3];
					vert += 4;
				}
			}
			break;

		case QUADS_SIZE_NOORIENT:
			{
				// Scale vertex offsets and add them to point locations to get vertex locations
				for (i = 0; i < active_points; i++) {
					vertex_loc[vert + 0] = point_loc[i] +
						_QuadVertexLocationOrientationTable[DefaultPointOrientation][0] * point_size[i];
					vertex_loc[vert + 1] = point_loc[i] +
						_QuadVertexLocationOrientationTable[DefaultPointOrientation][1] * point_size[i];
					vertex_loc[vert + 2] = point_loc[i] +
						_QuadVertexLocationOrientationTable[DefaultPointOrientation][2] * point_size[i];
					vertex_loc[vert + 3] = point_loc[i] +
						_QuadVertexLocationOrientationTable[DefaultPointOrientation][3] * point_size[i];
					vert += 4;
				}
			}
			break;

		case QUADS_NOSIZE_ORIENT:
			{
				// Scale vertex offsets and add them to point locations to get vertex locations
				for (i = 0; i < active_points; i++) {
					vertex_loc[vert + 0] = point_loc[i] +
						_QuadVertexLocationOrientationTable[point_orientation[i]][0] * DefaultPointSize;
					vertex_loc[vert + 1] = point_loc[i] +
						_QuadVertexLocationOrientationTable[point_orientation[i]][1] * DefaultPointSize;
					vertex_loc[vert + 2] = point_loc[i] +
						_QuadVertexLocationOrientationTable[point_orientation[i]][2] * DefaultPointSize;
					vertex_loc[vert + 3] = point_loc[i] +
						_QuadVertexLocationOrientationTable[point_orientation[i]][3] * DefaultPointSize;
					vert += 4;
				}
			}
			break;

		case QUADS_SIZE_ORIENT:
			{
				Matrix4x4 view;
				Vector4 result;
				if (!Billboard) {
					rts::render::GetGameTransform(
						rts::render::GAME_TRANSFORM_VIEW, &view);
				}

				// Scale vertex offsets and add them to point locations to get vertex locations
				for (i = 0; i < active_points; i++) {
					if (!Billboard) {
						// If we're not billboarding, then the coordinate we have is in screen space.
						const float angle = (static_cast<float>(point_orientation[i]) / 255.0f) * WWMATH_TWO_PI;
						const float sinAngle = WWMath::Sin(angle);
						const float cosAngle = WWMath::Cos(angle);
						Matrix4x4 rotMat(
							cosAngle, sinAngle, 0.0f, 0.0f,
							-sinAngle, cosAngle, 0.0f, 0.0f,
							0.0f, 0.0f, 1.0f, 0.0f,
							0.0f, 0.0f, 0.0f, 1.0f);

						Vector4 orientedVecX = rotMat * GroundMultiplierX;
						Vector4 orientedVecY = rotMat * GroundMultiplierY;

						vertex_loc[vert + 0].X = point_loc[i].X +	(orientedVecX.X + orientedVecY.X) * point_size[i];
						vertex_loc[vert + 0].Y = point_loc[i].Y +	(orientedVecX.Y + orientedVecY.Y) * point_size[i];
						vertex_loc[vert + 0].Z = point_loc[i].Z;

						vertex_loc[vert + 1].X = point_loc[i].X +	(orientedVecX.X - orientedVecY.X) * point_size[i];
						vertex_loc[vert + 1].Y = point_loc[i].Y +	(orientedVecX.Y - orientedVecY.Y) * point_size[i];
						vertex_loc[vert + 1].Z = point_loc[i].Z;

						vertex_loc[vert + 2].X = point_loc[i].X +	-(orientedVecX.X + orientedVecY.X) * point_size[i];
						vertex_loc[vert + 2].Y = point_loc[i].Y +	-(orientedVecX.Y + orientedVecY.Y) * point_size[i];
						vertex_loc[vert + 2].Z = point_loc[i].Z;

						vertex_loc[vert + 3].X = point_loc[i].X +	(-orientedVecX.X + orientedVecY.X) * point_size[i];
						vertex_loc[vert + 3].Y = point_loc[i].Y +	(-orientedVecX.Y + orientedVecY.Y) * point_size[i];
						vertex_loc[vert + 3].Z = point_loc[i].Z;

						// now apply the view transform so that this data is in the format expected
						// upon the functions return.
						result = view*vertex_loc[vert + 0];
						vertex_loc[vert + 0].X = result.X;
						vertex_loc[vert + 0].Y = result.Y;
						vertex_loc[vert + 0].Z = result.Z;

						result = view*vertex_loc[vert + 1];
						vertex_loc[vert + 1].X = result.X;
						vertex_loc[vert + 1].Y = result.Y;
						vertex_loc[vert + 1].Z = result.Z;

						result = view*vertex_loc[vert + 2];
						vertex_loc[vert + 2].X = result.X;
						vertex_loc[vert + 2].Y = result.Y;
						vertex_loc[vert + 2].Z = result.Z;

						result = view*vertex_loc[vert + 3];
						vertex_loc[vert + 3].X = result.X;
						vertex_loc[vert + 3].Y = result.Y;
						vertex_loc[vert + 3].Z = result.Z;
					} else {

						vertex_loc[vert + 0] = point_loc[i] +
							_QuadVertexLocationOrientationTable[point_orientation[i]][0] * point_size[i];
						vertex_loc[vert + 1] = point_loc[i] +
							_QuadVertexLocationOrientationTable[point_orientation[i]][1] * point_size[i];
						vertex_loc[vert + 2] = point_loc[i] +
							_QuadVertexLocationOrientationTable[point_orientation[i]][2] * point_size[i];
						vertex_loc[vert + 3] = point_loc[i] +
							_QuadVertexLocationOrientationTable[point_orientation[i]][3] * point_size[i];
					}
					vert += 4;
				}
			}
			break;

		// Orientations are ignored for screensize pointgroups
		case SCREEN_NOSIZE_NOORIENT:
		case SCREEN_NOSIZE_ORIENT:
			{
				// Offsets need to be scaled to the current screen resolution

   			// First find x and y scale factors (sizes in pixels need to be
   			// normalized to 2D cam viewplane of -1,-1 to 1,1)
   			int xres, yres, bitdepth;
   			bool windowed;
   			WW3D::Get_Render_Target_Resolution(xres, yres, bitdepth, windowed);

   			float x_scale = (VPXMax - VPXMin) / xres;
   			float y_scale = (VPYMax - VPYMin) / yres;

				Vector3 scaled_locs[2][3];
				for (int i = 0; i < 2; i++) {
					for (int j = 0; j < 3; j++) {
						scaled_locs[i][j].X = _ScreenspaceVertexLocationSizeTable[i][j].X * x_scale;
						scaled_locs[i][j].Y = _ScreenspaceVertexLocationSizeTable[i][j].Y * y_scale;
						scaled_locs[i][j].Z = _ScreenspaceVertexLocationSizeTable[i][j].Z;
					}
				}

				// Add vertex offsets to point locations to get vertex locations
				int size_idx = (DefaultPointSize <= 1.0f) ? 0 : 1;
				for (i = 0; i < active_points; i++) {
					vertex_loc[vert + 0] = point_loc[i] + scaled_locs[size_idx][0];
					vertex_loc[vert + 1] = point_loc[i] + scaled_locs[size_idx][1];
					vertex_loc[vert + 2] = point_loc[i] + scaled_locs[size_idx][2];
					vert += 3;
				}
			}
			break;

		case SCREEN_SIZE_NOORIENT:
		case SCREEN_SIZE_ORIENT:
			{
				// Offsets need to be scaled to the current screen resolution

   			// First find x and y scale factors (sizes in pixels need to be
   			// normalized to 2D cam viewplane of -1,-1 to 1,1)
   			int xres, yres, bitdepth;
   			bool windowed;
   			WW3D::Get_Render_Target_Resolution(xres, yres, bitdepth, windowed);

   			float x_scale = (VPXMax - VPXMin) / xres;
   			float y_scale = (VPYMax - VPYMin) / yres;

				Vector3 scaled_locs[2][3];
				for (int i = 0; i < 2; i++) {
					for (int j = 0; j < 3; j++) {
						scaled_locs[i][j].X = _ScreenspaceVertexLocationSizeTable[i][j].X * x_scale;
						scaled_locs[i][j].Y = _ScreenspaceVertexLocationSizeTable[i][j].Y * y_scale;
						scaled_locs[i][j].Z = _ScreenspaceVertexLocationSizeTable[i][j].Z;
					}
				}

				// Add vertex offsets to point locations to get vertex locations
				for (i = 0; i < active_points; i++) {
					int size_idx = (point_size[i] <= 1.0f) ? 0 : 1;
					vertex_loc[vert + 0] = point_loc[i] + scaled_locs[size_idx][0];
					vertex_loc[vert + 1] = point_loc[i] + scaled_locs[size_idx][1];
					vertex_loc[vert + 2] = point_loc[i] + scaled_locs[size_idx][2];
					vert += 3;
				}
			}
			break;

		default:
			WWASSERT(0);
			break;

	}

	/*
	** Fill the UV vertex array
	*/

	unsigned int frame_mask = ~(0xFFFFFFFF << (FrameRowColumnCountLog2 + FrameRowColumnCountLog2));// To ensure frames in range
	if (point_frame) {

	/// @todo lorenzen sez: use pointer arithmetic below

		// Fill UV array according to frame override array:
		Vector2 *vertex_uv = &VertexUV[0];
		if (PointMode != QUADS) {
			// Modes with three vertices per point:
			Vector2 *uv_ptr = _TriVertexUVFrameTable[FrameRowColumnCountLog2];
			int vert = 0;
			for (int i = 0; i < active_points; i++) {
				int uv_idx = (point_frame[i] & frame_mask) * 3;
				vertex_uv[vert++] = uv_ptr[uv_idx + 0];
				vertex_uv[vert++] = uv_ptr[uv_idx + 1];
				vertex_uv[vert++] = uv_ptr[uv_idx + 2];
			}
		} else {
			// Modes with four vertices per point:
			Vector2 *uv_ptr = _QuadVertexUVFrameTable[FrameRowColumnCountLog2];
			int vert = 0;
			for (int i = 0; i < active_points; i++) {
				int uv_idx = (point_frame[i] & frame_mask) * 4;
				vertex_uv[vert++] = uv_ptr[uv_idx + 0];
				vertex_uv[vert++] = uv_ptr[uv_idx + 1];
				vertex_uv[vert++] = uv_ptr[uv_idx + 2];
				vertex_uv[vert++] = uv_ptr[uv_idx + 3];
			}
		}

	} else {
		/// @todo lorenzen sez: use pointer arithmetic below
		// Fill UV array according to frame state:
		Vector2 *vertex_uv = &VertexUV[0];
		if (PointMode != QUADS) {
			// Modes with three vertices per point:
			Vector2 *uv_ptr = _TriVertexUVFrameTable[FrameRowColumnCountLog2] + ((DefaultPointFrame & frame_mask) * 3);
			int vert = 0;
			for (int i = 0; i < active_points; i++) {
				vertex_uv[vert++] = uv_ptr[0];
				vertex_uv[vert++] = uv_ptr[1];
				vertex_uv[vert++] = uv_ptr[2];
			}
		} else {
			// Modes with four vertices per point:
			Vector2 *uv_ptr = _QuadVertexUVFrameTable[FrameRowColumnCountLog2] + ((DefaultPointFrame & frame_mask) * 4);
			int vert = 0;
			for (int i = 0; i < active_points; i++) {
				vertex_uv[vert++] = uv_ptr[0];
				vertex_uv[vert++] = uv_ptr[1];
				vertex_uv[vert++] = uv_ptr[2];
				vertex_uv[vert++] = uv_ptr[3];
			}
		}

	}

}


/**************************************************************************
 * PointGroupClass::_Init -- Create static data.                          *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   06/28/2000 NH  : Created.                                            *
 *========================================================================*/
bool PointGroupClass::_Init()
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	pointTablesReady = false;
	standardParticleUV = false;
	if (pointTableSerial) ++pointTableSerial;
#endif
	int i, j;

	/*
	** Fill vertex location orientation tables
	*/

	// Unrotated locations
	Vector3 tri_locs[3] = {
		Vector3(0.0f, -2.0f, 0.0f),
		Vector3(-1.732f, 1.0f, 0.0f),
		Vector3(1.732f, 1.0f, 0.0f)
	};
	Vector3 quad_locs[4] = {
		Vector3(-0.5f, 0.5f, 0.0f),
		Vector3(-0.5f, -0.5f, 0.0f),
		Vector3(0.5f, -0.5f, 0.0f),
		Vector3(0.5f, 0.5f, 0.0f)
	};

/// @todo lorenzen sez: unwrap loop and use pointer arithmetic (if this gets called a lot)

	float angle = 0.0f;	// In radians
	float angle_step = (WWMATH_PI * 2.0f) / 256.0f;	// In radians
	for (i = 0; i < 256; i++) {
		float c = WWMath::Fast_Cos(angle);
		float s = WWMath::Fast_Sin(angle);
		for (j = 0; j < 3; j++) {
			_TriVertexLocationOrientationTable[i][j].X = tri_locs[j].X * c - tri_locs[j].Y * s;
			_TriVertexLocationOrientationTable[i][j].Y = tri_locs[j].X * s + tri_locs[j].Y * c;
			_TriVertexLocationOrientationTable[i][j].Z = tri_locs[j].Z;
		}
		for (j = 0; j < 4; j++) {
			_QuadVertexLocationOrientationTable[i][j].X = quad_locs[j].X * c - quad_locs[j].Y * s;
			_QuadVertexLocationOrientationTable[i][j].Y = quad_locs[j].X * s + quad_locs[j].Y * c;
			_QuadVertexLocationOrientationTable[i][j].Z = quad_locs[j].Z;
#if defined(_WIN64)
			const Vector3 &offset = _QuadVertexLocationOrientationTable[i][j];
			packedParticleOffsets[i][j] = Vector4(offset.X, offset.Y, offset.Z, 0.0f);
#endif
		}
		angle += angle_step;
	}

	/*
	** Fill frame UV tables
	*/
	// Unscaled / untranslated UVs
	Vector2 tri_uvs[3] = {
		Vector2(0.5f, 0.0f),
		Vector2(0.0f, 0.866f),
		Vector2(1.0f, 0.866f)
	};
	Vector2 quad_uvs[4] = {
		Vector2(0.0f, 0.0f),
		Vector2(0.0f, 1.0f),
		Vector2(1.0f, 1.0f),
		Vector2(1.0f, 0.0f)
	};

	/// @todo lorenzen sez: umwrap and use pointers
	for (i = 0; i < 5; i++) {

		unsigned int rows = 1 << i;
		unsigned int count = rows * rows;

		Vector2 *tri_table = _TriVertexUVFrameTable[i] = W3DNEWARRAY Vector2[count * 3];
		Vector2 *quad_table = _QuadVertexUVFrameTable[i] = W3DNEWARRAY Vector2[count * 4];
		if (tri_table == nullptr || quad_table == nullptr)
		{
			_Shutdown();
			return false;
		}

		Vector2 corner(0.0f, 0.0f);
		float scale = 1.0f / (float)rows;

		int tri_idx = 0;
		int quad_idx = 0;
		for (unsigned int v = 0; v < rows; v++) {
			for (unsigned int u = 0; u < rows; u++) {

				tri_table[tri_idx++] = corner + (tri_uvs[0] * scale);
				tri_table[tri_idx++] = corner + (tri_uvs[1] * scale);
				tri_table[tri_idx++] = corner + (tri_uvs[2] * scale);

				quad_table[quad_idx++] = corner + (quad_uvs[0] * scale);
				quad_table[quad_idx++] = corner + (quad_uvs[1] * scale);
				quad_table[quad_idx++] = corner + (quad_uvs[2] * scale);
				quad_table[quad_idx++] = corner + (quad_uvs[3] * scale);

				corner.X += scale;
			}
			corner.Y += scale;
			corner.X = 0.0f;
		}
	}

	// Create the IBs
	Tris=NEW_REF(DX8IndexBufferClass,(MAX_TRI_IB_SIZE));
	if (Tris == nullptr || !Tris->Is_Valid())
	{
		_Shutdown();
		return false;
	}

	// Fill up the IBs
	{
		DX8IndexBufferClass::WriteLockClass locktris(Tris);
		unsigned short *ib=locktris.Get_Index_Array();
		if (!locktris.Is_Locked() || ib == nullptr)
		{
			_Shutdown();
			return false;
		}
		for (i=0; i<MAX_TRI_IB_SIZE; i++) ib[i]=(unsigned short) i;
		if (!locktris.Commit())
		{
			_Shutdown();
			return false;
		}
	}

	Quads=NEW_REF(DX8IndexBufferClass,(MAX_QUAD_IB_SIZE));
	if (Quads == nullptr || !Quads->Is_Valid())
	{
		_Shutdown();
		return false;
	}
	{
		unsigned short vert=0;
		DX8IndexBufferClass::WriteLockClass lockquads(Quads);
		unsigned short *ib=lockquads.Get_Index_Array();
		if (!lockquads.Is_Locked() || ib == nullptr)
		{
			_Shutdown();
			return false;
		}
		vert=0;
		for (i=0; i<MAX_QUAD_IB_SIZE; i+=6)
		{
/// @todo lorenzen sez: pointer arithmetic like "++ib=vert+1"

			ib[i]=vert;
			ib[i+1]=vert+1;
			ib[i+2]=vert+2;

			ib[i+3]=vert+2;
			ib[i+4]=vert+3;
			ib[i+5]=vert;
			vert+=4;
		}
		if (!lockquads.Commit())
		{
			_Shutdown();
			return false;
		}
	}

	SortingTris=NEW_REF(SortingIndexBufferClass,(MAX_TRI_IB_SIZE));
	SortingQuads=NEW_REF(SortingIndexBufferClass,(MAX_QUAD_IB_SIZE));
	if (SortingTris == nullptr || SortingQuads == nullptr)
	{
		_Shutdown();
		return false;
	}
	{
		SortingIndexBufferClass::WriteLockClass locktris(SortingTris);
		unsigned short *ib=locktris.Get_Index_Array();
		for (i=0; i<MAX_TRI_IB_SIZE; i++) ib[i]=(unsigned short) i;
	}

	{
		unsigned short vert=0;
		SortingIndexBufferClass::WriteLockClass lockquads(SortingQuads);
		unsigned short *ib=lockquads.Get_Index_Array();
		vert=0;
		for (i=0; i<MAX_QUAD_IB_SIZE; i+=6)
		{
			/// @todo lorenzen sez: pointers!
			ib[i]=vert;
			ib[i+1]=vert+1;
			ib[i+2]=vert+2;

			ib[i+3]=vert+2;
			ib[i+4]=vert+3;
			ib[i+5]=vert;
			vert+=4;
		}
	}

	PointMaterial=VertexMaterialClass::Get_Preset(VertexMaterialClass::PRELIT_DIFFUSE);
	if (PointMaterial == nullptr)
	{
		_Shutdown();
		return false;
	}
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	standardParticleUV = Standard_Particle_UV(_QuadVertexUVFrameTable[0]);
	pointTablesReady = true;
#endif
	return true;
}


/**************************************************************************
 * PointGroupClass::_Shutdown -- Destroy static data.                     *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:                                                              *
 *                                                                        *
 * HISTORY:                                                               *
 *   06/28/2000 NH  : Created.                                            *
 *========================================================================*/
void PointGroupClass::_Shutdown()
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	pointTablesReady = false;
	standardParticleUV = false;
#endif
	for (int i = 0; i < 5; i++) {
		delete [] _TriVertexUVFrameTable[i];
		delete [] _QuadVertexUVFrameTable[i];
		_TriVertexUVFrameTable[i] = nullptr;
		_QuadVertexUVFrameTable[i] = nullptr;
	}
	REF_PTR_RELEASE(PointMaterial);
	REF_PTR_RELEASE(SortingQuads);
	REF_PTR_RELEASE(SortingTris);
	REF_PTR_RELEASE(Quads);
	REF_PTR_RELEASE(Tris);
	transformed_loc.Clear();
	VertexLoc.Clear();
	VertexUV.Clear();
}






/**************************************************************************
 * PointGroupClass::RenderVolumeParticles -- draw a point group.sandwich  *
 *                                                                        *
 *	This is a specialized renderer. It will draw the particle repeatedly  *
 *  while attenuating opacity appropriately, and bumping the z-position.  *
 *  This is actually done by cloning the particle over and over at        *
 *  successively closer positions to the camera. Very Slow!               *
 *                                                                        *
 * INPUT:                                                                 *
 *                                                                        *
 * OUTPUT:                                                                *
 *                                                                        *
 * WARNINGS:      USE SPARINGLY, IT IS EXPENSIVE!!!!!                     *
 *                                                                        *
 * HISTORY:                                                               *
 *   12/03/2002	Mark Lorenzen		Created.                                  *
 *																		                                    *
 *========================================================================*/
#define DEFAULT_VOLUME_PARTICLE_DEPTH ( 1 )
#define MAX_VOLUME_PARTICLE_DEPTH ( 16 )
void PointGroupClass::RenderVolumeParticle(RenderInfoClass &rinfo, unsigned int depth )
{
	rts::frame_timing::Scope volumeParticleTiming(
		rts::frame_timing::RendererVolumeParticle);

	if ( depth <= DEFAULT_VOLUME_PARTICLE_DEPTH) //oops,wrong number
	{
		Render( rinfo );
		return;
	}

	if ( depth > MAX_VOLUME_PARTICLE_DEPTH )
		depth = MAX_VOLUME_PARTICLE_DEPTH; // sanity

	Shader.Set_Cull_Mode(ShaderClass::CULL_MODE_DISABLE);

	if (PointCount == 0)
		return;

	WWASSERT(PointLoc && PointLoc->Get_Array());

	// Pointers which point into existing buffers (member or static):
	Vector3 *current_loc = nullptr;
	Vector4 *current_diffuse = nullptr;
	float *current_size = nullptr;
	unsigned char *current_orient = nullptr;
	unsigned char *current_frame = nullptr;

	// If there is a color or alpha array enable gradient in shader - otherwise disable.
  float value_255 = 0.9961f;	//254 / 255
	bool default_white_opaque = (	DefaultPointColor.X > value_255 &&
											DefaultPointColor.Y > value_255 &&
											DefaultPointColor.Z > value_255 &&
											DefaultPointAlpha > value_255);

	// The reason we check for lack of texture here is that SR seems to render black triangles
	// rather than white triangles as would be expected) when there is no texture AND no gradient.
	if (PointDiffuse || !default_white_opaque || !Texture) {
		Shader.Set_Primary_Gradient(ShaderClass::GRADIENT_MODULATE);
	} else {
		Shader.Set_Primary_Gradient(ShaderClass::GRADIENT_DISABLE);
	}

	// If Texture is non-null enable texturing in shader - otherwise disable.
	if (Texture) {
		Shader.Set_Texturing(ShaderClass::TEXTURING_ENABLE);
	} else {
		Shader.Set_Texturing(ShaderClass::TEXTURING_DISABLE);
	}

		// Get the world and view matrices
		Matrix4x4 view;
		rts::render::GetGameTransform(rts::render::GAME_TRANSFORM_VIEW, &view);



	//// VOLUME_PARTICLE LOOP ///////////////
	for ( unsigned int t = 0; t < depth; ++t )
	{





		// If there is an active point table, use it to compress the point
		// locations/colors/alphas/sizes/orientations/frames.
		if (APT) {
			// Resize compressed result arrays if needed (2x guardband to prevent
			// frequent reallocations):

			/// @todo lorenzen sez: precompute pointers to indexed array elements, below

			if (compressed_loc.Length() < PointCount) {
				compressed_loc.Resize(PointCount * 2);
			}
			VectorProcessorClass::CopyIndexed(&compressed_loc[0],
				PointLoc->Get_Array(), APT->Get_Array(), PointCount);
			current_loc = &compressed_loc[0];
			if (PointDiffuse) {
				if (compressed_diffuse.Length() < PointCount) {
					compressed_diffuse.Resize(PointCount * 2);
				}
				VectorProcessorClass::CopyIndexed(&compressed_diffuse[0],
					PointDiffuse->Get_Array(), APT->Get_Array(), PointCount);
				current_diffuse = &compressed_diffuse[0];
			}
			if (PointSize) {
				if (compressed_size.Length() < PointCount) {
					compressed_size.Resize(PointCount * 2);
				}
				VectorProcessorClass::CopyIndexed(&compressed_size[0],
					PointSize->Get_Array(), APT->Get_Array(), PointCount);
				current_size = &compressed_size[0];
			}
			if (PointOrientation) {
				if (compressed_orient.Length() < PointCount) {
					compressed_orient.Resize(PointCount * 2);
				}
				VectorProcessorClass::CopyIndexed(&compressed_orient[0],
					PointOrientation->Get_Array(), APT->Get_Array(), PointCount);
				current_orient = &compressed_orient[0];
			}
			if (PointFrame) {
				if (compressed_frame.Length() < PointCount) {
					compressed_frame.Resize(PointCount * 2);
				}
				VectorProcessorClass::CopyIndexed(&compressed_frame[0],
					PointFrame->Get_Array(), APT->Get_Array(), PointCount);
				current_frame = &compressed_frame[0];
			}
		} else {
			current_loc = PointLoc->Get_Array();
			if (PointDiffuse) {
				current_diffuse = PointDiffuse->Get_Array();
			}
			if (PointSize) {
				current_size = PointSize->Get_Array();
			}
			if (PointOrientation) {
				current_orient = PointOrientation->Get_Array();
			}
			if (PointFrame) {
				current_frame = PointFrame->Get_Array();
			}
		}





		// Transform the point locations from worldspace to camera space if needed
		// (i.e. if they are not already in camera space):

		// need to interrupt this processing. If we are not billboarding, then we need the actual position
		// of the vertice to lay it down flat.
		if (Get_Flag(TRANSFORM) && Billboard) {
			rts::frame_timing::Scope volumeTransformTiming(
				rts::frame_timing::RendererVolumeParticleTransform);
			// Resize transformed location array if needed (2x guardband to prevent
			// frequent reallocations):
			if (transformed_loc.Length() < PointCount) {
				transformed_loc.Resize(PointCount * 2);
			}
			// Not using vector processor class because we are discarding w
			// Keep the CPU-side transform so the active renderer does not transform
			// 3 times per particle when we can do it once
			float recipDepth = 0.1f / (float)depth;

			float shiftInc = ( t *  *current_size * recipDepth );

			Vector3 volumeLayerShift;
			Vector3 cameraPosition = rinfo.Camera.Get_Position();

			for (int i=0; i<PointCount; i++)
			{
				/// @todo lorenzen sez: use pointer arithmetic here and a fast while loop
				Vector3 cameraToPointDelta;
				Vector3::Subtract( cameraPosition, current_loc[i], &cameraToPointDelta );
				cameraToPointDelta.Normalize();
				cameraToPointDelta.X *= shiftInc;
				cameraToPointDelta.Y *= shiftInc;
				cameraToPointDelta.Z *= shiftInc;

				Vector3 temp;
				temp.X = current_loc[i].X + cameraToPointDelta.X;
				temp.Y = current_loc[i].Y + cameraToPointDelta.Y;
				temp.Z = current_loc[i].Z + cameraToPointDelta.Z;

				Vector4 result= view * temp;
				transformed_loc[i].X=result.X;
				transformed_loc[i].Y=result.Y;
				transformed_loc[i].Z=result.Z;
			}
			current_loc = &transformed_loc[0];
		}

		// Update the arrays with the offsets.
		int vnum, pnum;

		//float attenuator = 1.0f - (1.0f/(float)depth);
		//current_diffuse->X *= attenuator;
		//current_diffuse->Y *= attenuator;
		//current_diffuse->Z *= attenuator;
		//current_diffuse->W *= attenuator;

		{
			rts::frame_timing::Scope volumeUpdateArraysTiming(
				rts::frame_timing::RendererVolumeParticleUpdateArrays);
			Update_Arrays(current_loc, current_size, current_orient, current_frame,
				PointCount, PointLoc->Get_Count(), vnum, pnum);
		}

		rts::frame_timing::Scope volumePackSubmitTiming(
			rts::frame_timing::RendererVolumeParticlePackSubmit);

		// the locations are now in view space
		// so set world and view matrices to identity and render

		Matrix4x4 identity(true);
		rts::render::SetGameTransform(rts::render::GAME_TRANSFORM_WORLD,
			identity);
		rts::render::SetGameTransform(rts::render::GAME_TRANSFORM_VIEW,
			identity);
		rts::render::SetGameMaterial(PointMaterial);
		rts::render::SetGameShader(Shader);
		rts::render::SetGameTexture(0, Texture);

		// Enable sorting if the primitives are translucent and alpha testing is not enabled.
		// TheSuperHackers @info Volumetric particles, both billboarded and ground-aligned, must have sorting enabled to
		// ensure accurate alpha-blending because these particles have stacked layers that don't face the camera straight on.
		const bool sort = (Shader.Get_Dst_Blend_Func() != ShaderClass::DSTBLEND_ZERO) && (Shader.Get_Alpha_Test() == ShaderClass::ALPHATEST_DISABLE) && (WW3D::Is_Sorting_Enabled());

		IndexBufferClass *indexbuffer;
		const int verticesperpoint = PointMode == QUADS ? 4 : 3;
		int	verticesperprimitive;/// lorenzen fixed
		int current;
		int delta;

		/// @todo lorenzen sez: if tri-based particles are not supported, elim this test
		if (PointMode == QUADS) {
			verticesperprimitive = 2;
			indexbuffer = sort ? static_cast <IndexBufferClass*> (SortingQuads) : static_cast <IndexBufferClass*> (Quads);
		} else {
			verticesperprimitive = 3;
			indexbuffer = sort ? static_cast <IndexBufferClass*> (SortingTris) : static_cast <IndexBufferClass*> (Tris);
		}


		float nudge = 0;

		current = 0;
		while (current<vnum)
		{
			delta=MIN(vnum-current,MAX_VB_SIZE);
			DynamicVBAccessClass PointVerts(
				sort ? rts::render::GAME_BUFFER_TYPE_DYNAMIC_SORTED :
				rts::render::GAME_BUFFER_TYPE_DYNAMIC_IMMEDIATE,
				dynamic_fvf_type, delta);
			if (!PointVerts.Is_Valid()) {
				break;
			}

			// Copy in the data to the VB
			{
				DynamicVBAccessClass::WriteLockClass Lock(&PointVerts);
				int i;
				unsigned char *vb=(unsigned char*)Lock.Get_Formatted_Vertex_Array();
				if (!Lock.Is_Locked() || vb == nullptr) {
					break;
				}
				const FVFInfoClass& fvfinfo = PointVerts.FVF_Info();
				unsigned int packedColor = 0;
				int packedPointIndex = -1;
				const unsigned int defaultColor = current_diffuse ? 0 :
					rts::render::PackLegacyARGB(DefaultPointColor[0],
						DefaultPointColor[1], DefaultPointColor[2], DefaultPointAlpha);


				for (i = current; i < current + delta; i++)
				{
					/// @todo lorenzen sez: use pointer arithmetic throughout this block
					/// @todo lorenzen sez: delare thes locals outside this loop
					/// @todo lorenzen sez: use a fast while loop
					// Copy Locations
					*(Vector3*)(vb+fvfinfo.Get_Location_Offset()) = VertexLoc[i];
					*(Vector3*)(vb+fvfinfo.Get_Normal_Offset()) = Vector3(0.0f,0.0f,1.0f);

					unsigned int diffuseColor = defaultColor;
					if (current_diffuse)
					{
						rts::render::PackPointGroupColorForVertex(current_diffuse,
							i, verticesperpoint, packedPointIndex, packedColor);
						diffuseColor = packedColor;
					}
					*(unsigned int*)(vb+fvfinfo.Get_Diffuse_Offset()) = diffuseColor;
					*(Vector2*)(vb+fvfinfo.Get_Tex_Offset(0))=VertexUV[i];
					*(Vector2*)(vb+fvfinfo.Get_Tex_Offset(1))=Vector2(0.0f,0.0f);
					vb+=fvfinfo.Get_FVF_Size();
				}
				if (!Lock.Commit()) {
					break;
				}
			}

#if defined(_WIN64)
			if (sort && PointMode == QUADS && rts::render::IsNativeGameRendererActive()) {
				if (!Submit_Native_Sorted_Quads(PointVerts.Get_Sorted_Vertex_Data(),
					static_cast<unsigned int>(delta), PointVerts.FVF_Info().Get_FVF_Size(),
					PointVerts.FVF_Info().Get_FVF(),
					SortingQuads ? SortingQuads->Get_Index_Data() : nullptr,
					SortingQuads ? SortingQuads->Get_Initialized_Index_Count() : 0U)) {
					break;
				}
				current += delta;
				continue;
			}
#endif
			rts::render::SetGameIndexBuffer(indexbuffer, 0);
			if (!rts::render::SetGameVertexBuffer(PointVerts)) {
				break;
			}

			/// @todo lorenzen sez: precompute these params, above


			if ( sort )
					rts::render::DrawGameSortedTriangles(
						0, delta / verticesperprimitive, 0, delta);
			else
				rts::render::DrawGameTriangles(0, delta / verticesperprimitive,
					0, delta);


			current+=delta;
		}



	}




	// restore the matrices
	rts::render::SetGameTransform(rts::render::GAME_TRANSFORM_VIEW, view);
}
