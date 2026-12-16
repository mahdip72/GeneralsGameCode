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
#include <string.h>
#if defined(_WIN64)
#include <cfloat>
#include <optional>
#include <typeinfo>
#endif
#include "rinfo.h"
#include "camera.h"
#include "Lib/FrameTimingDiagnostics.h"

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
// Both point renderers use the same committed vertex stream and static quad
// indices as the buffered path. The UP command copies only the used ranges
// into the sorting queue and does not retain either pointer.
static bool Submit_Native_Sorted_Quads(const void *vertices,
	unsigned int vertex_count, unsigned int stride, unsigned int fvf,
	const unsigned short *indices, unsigned int initialized_index_count,
	const rts::render::RenderMatrix4 *billboardView = nullptr)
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
	return rts::render::DrawGameSortedIndexedTrianglesUP(vertex_count / 2U,
		vertices, vertex_count, stride, fvf, indices,
		static_cast<size_t>(vertex_count) * stride,
		static_cast<size_t>(index_count) * sizeof(unsigned short), billboardView) ==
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

	REF_PTR_SET(PointLoc,locs);
	REF_PTR_SET(PointDiffuse,diffuse);
	REF_PTR_SET(APT,apt);
	REF_PTR_SET(PointSize,sizes);
	REF_PTR_SET(PointOrientation,orientations);
	REF_PTR_SET(PointFrame,frames);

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

bool PointGroupClass::Pack_Billboard_Quad_Chunk(unsigned char *vertices,
	const FVFInfoClass &fvfinfo, const Matrix4x4 &view,
	int first_vertex, int vertex_count) const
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
	const Vector2 *uv = _QuadVertexUVFrameTable[0];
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
// Compare the live owner state, not just the title's shader cache. Device
// recovery may have reset it during the view commands. A conservative
// byte mismatch (including any padding) simply takes the full setup path.
static bool Matches_Sorted_Billboard_State(
	const PointGroupClass::SortedBillboardRun &run, VertexMaterialClass *material)
{
	using namespace rts::render;
	if (!run.ready || !material || HasLegacyStatePublicationFailure() ||
		run.pipeline.rasterizer.frontCounterClockwise == ShaderClass::Is_Backface_Culling_Inverted() ||
		run.pipeline.lightingEnable != (!WW3D::Is_Coloring_Enabled() && material->Get_Lighting()) ||
		run.pipeline.ambientMaterialSource != static_cast<RenderMaterialSource>(material->Get_Ambient_Color_Source()) ||
		run.pipeline.diffuseMaterialSource != static_cast<RenderMaterialSource>(material->Get_Diffuse_Color_Source()) ||
		run.pipeline.emissiveMaterialSource != static_cast<RenderMaterialSource>(material->Get_Emissive_Color_Source())) {
		return false;
	}
	for (unsigned int i = 0; i < MeshBuilderClass::MAX_STAGES; ++i) {
		const LegacyTextureStageState &stage = run.pipeline.textureStages[i];
		if (material->Peek_Mapper(i) || stage.cameraSpacePosition ||
			stage.cameraSpaceNormal || stage.cameraSpaceReflectionVector ||
			stage.textureTransformEnable || stage.projectedCoordinates ||
			stage.textureTransformCount != 0U ||
			stage.textureCoordinateIndex != static_cast<unsigned int>(material->Get_UV_Source(i))) {
			return false;
		}
	}
	return MatchesTrackedLegacyBillboardState(run.pipeline,
		material->Get_Renderer_Material_State());
}
#endif

void PointGroupClass::Render(RenderInfoClass &rinfo
#if defined(_WIN64)
	, SortedBillboardRun *run
#endif
	)
{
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

	// Get the world and view matrices
	Matrix4x4 view;
	const bool fused_billboards = Can_Pack_Billboard_Quads(
		dynamic_fvf_type, sizeof(VertexFormatXYZNDUV2));
#if defined(_WIN64)
	// Keep GET_VIEW as the rigid flush and completion boundary. An initialized
	// file texture's base Apply publishes the effective stage and sampler but
	// does not inspect the view. Derived Apply implementations may do so.
	std::optional<rts::render::NativeGameRenderOwnerScope> billboardOwner;
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	if (run && run->ready && fused_billboards && PointDiffuse && Texture &&
		Texture->Is_Initialized() && !Texture->Is_Procedural() &&
		typeid(*Texture) == typeid(TextureClass))
		billboardOwner.emplace();
#endif
	rts::render::RenderMatrix4 capturedView;
	if (!rts::render::GetGameTransformChecked(rts::render::GAME_TRANSFORM_VIEW,
		&view, billboardOwner ? &capturedView : nullptr)) {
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

	Matrix4x4 identity(true);
#if defined(_WIN64)
	const bool runEligible = run && fused_billboards && PointDiffuse &&
		Texture && Texture->Is_Initialized() &&
		Shader.Get_Dst_Blend_Func() != ShaderClass::DSTBLEND_ZERO &&
		Shader.Get_Alpha_Test() == ShaderClass::ALPHATEST_DISABLE &&
		WW3D::Is_Sorting_Enabled() && rts::render::IsNativeGameRendererActive();
	const bool checkRun = runEligible && run->ready;
	const bool snapshotView = checkRun && billboardOwner && billboardOwner->Get() &&
		run->pipeline.shaderBits == Shader.Get_Bits() &&
		Matches_Sorted_Billboard_State(*run, PointMaterial);
	if (snapshotView) {
		// The ordinary restore command rejects nonfinite transforms, even
		// when VB admission fails. Check before skipping that command.
		for (float value : capturedView.values) {
			if (!(value >= -FLT_MAX && value <= FLT_MAX)) {
				run->ready = false;
				rts::render::RecordGameRenderFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT);
				return;
			}
		}
	} else {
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
	// A shader transition keeps the ordinary identity-view scope. Only
	// reuse the world and unmapped material when the *previous* pipeline
	// is still live. The new shader owns its combiners and must be applied.
	const bool changeShader = checkRun && !snapshotView &&
		run->pipeline.shaderBits != Shader.Get_Bits();
	bool allowTransition = false;
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	if (changeShader && Texture && Texture->Is_Initialized() &&
		!Texture->Is_Procedural() && typeid(*Texture) == typeid(TextureClass))
		allowTransition = true;
#endif
	const bool reuse = snapshotView || (checkRun && (!changeShader || allowTransition) &&
		Matches_Sorted_Billboard_State(*run, PointMaterial));
	if (run) run->ready = false; // A failed VB, lock or submission breaks the run.
	if (checkRun && !reuse)
		rts::render::SetGameTransform(rts::render::GAME_TRANSFORM_WORLD, identity);
	if (reuse) {
		if (changeShader)
			rts::render::SetGameShader(Shader);
		// Preserve the ordinary texture path on shader failure. A successful
		// transition still performs virtual Apply and reacquires the handle.
		if (changeShader && rts::render::HasLegacyStatePublicationFailure())
			rts::render::SetGameTexture(0, Texture);
		else
			Texture->Bind_Repeated_Billboard();
	} else
#endif
	{
		rts::render::SetGameMaterial(PointMaterial);
		rts::render::SetGameShader(Shader);
		rts::render::SetGameTexture(0, Texture);
	}
#if defined(_WIN64)
	const bool preparedRun = runEligible && !rts::render::HasLegacyStatePublicationFailure() &&
		rts::render::GetTrackedLegacyPipelineState(&run->pipeline);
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
			unsigned char *vb=(unsigned char*)Lock.Get_Formatted_Vertex_Array();
			if (!Lock.Is_Locked() || vb == nullptr) {
				break;
			}
			const FVFInfoClass& fvfinfo=PointVerts.FVF_Info();
			if (fused_billboards) {
				if (!Pack_Billboard_Quad_Chunk(vb, fvfinfo, view, current, delta)) {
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
		if (sort && PointMode == QUADS && rts::render::IsNativeGameRendererActive()) {
			if (!Submit_Native_Sorted_Quads(PointVerts.Get_Sorted_Vertex_Data(),
				static_cast<unsigned int>(delta), PointVerts.FVF_Info().Get_FVF_Size(),
				PointVerts.FVF_Info().Get_FVF(),
				SortingQuads ? SortingQuads->Get_Index_Data() : nullptr,
				SortingQuads ? SortingQuads->Get_Initialized_Index_Count() : 0U,
				snapshotView ? &capturedView : nullptr)) {
				break;
			}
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
	if (preparedRun && sort && current == vnum && rts::render::IsNativeGameRendererActive())
		run->ready = true;
	if (snapshotView) {
		rts::render::RenderMatrix4 liveView;
		if (rts::render::GetTrackedLegacyTransform(rts::render::LEGACY_TRANSFORM_VIEW,
			&liveView) && !memcmp(liveView.values, capturedView.values,
				sizeof(capturedView.values)))
			return;
		// A completion reset the tracker. Preserve the ordinary restore path.
		run->ready = false;
	}
#endif
	// restore the matrices
	rts::render::SetGameTransform(rts::render::GAME_TRANSFORM_VIEW, view);
}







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
