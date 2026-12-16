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

////////////////////////////////////////////////////////////////////////////////
//																																						//
//  (c) 2001-2003 Electronic Arts Inc.																				//
//																																						//
////////////////////////////////////////////////////////////////////////////////

// FILE: W3DMouse.cpp /////////////////////////////////////////////////////////////////////////////
// Author: Mark W.
// Desc:   W3D Mouse cursor implementations
///////////////////////////////////////////////////////////////////////////////////////////////////


#include <mmsystem.h>
#if defined(_WIN64)
#include <stdio.h>
#include "Lib/ValidationProfileRoot.h"
#include "Renderer/OffscreenBenchmark.h"
#endif

#include "Common/GameMemory.h"
#if defined(_WIN64)
#include "Common/FileSystem.h"
#endif
#include "Renderer/RenderGameClient.h"
#include "WW3D2/rendobj.h"
#include "WW3D2/hanim.h"
#include "WW3D2/camera.h"

#include "WW3D2/assetmgr.h"

#include "W3DDevice/Common/W3DConvert.h"
#include "W3DDevice/GameClient/W3DMouse.h"
#include "W3DDevice/GameClient/W3DDisplay.h"
#include "W3DDevice/GameClient/W3DAssetManager.h"
#include "W3DDevice/GameClient/W3DScene.h"
#include "GameClient/Display.h"
#include "GameClient/Image.h"
#include "GameClient/InGameUI.h"
#include "WWLib/mutex.h"
#include "WWLib/thread.h"


//Since there can't be more than 1 mouse, might as well keep these static.
static CriticalSectionClass mutex;
static Bool isThread;
static TextureClass *cursorTextures[Mouse::NUM_MOUSE_CURSORS][MAX_2D_CURSOR_ANIM_FRAMES];	///<Textures for each cursor type
static const Image *cursorImages[Mouse::NUM_MOUSE_CURSORS];			///<Images for use with the RM_POLYGON method.
static RenderObjClass *cursorModels[Mouse::NUM_MOUSE_CURSORS];	///< W3D models for each cursor type
static HAnimClass			*cursorAnims[Mouse::NUM_MOUSE_CURSORS];		///< W3D animations for each cursor type

#if defined(_WIN64)
// Mouse.ini can name a standalone texture without a matching MappedImage.
// Keep these owned resources separate from borrowed mapped images. Like the
// other cursor tables, access is confined to the mouse's lifetime and lock.
struct OffscreenCursorAsset
{
	TextureClass *texture;
	TextureClass *mappedTexture;
	Image *image;
	Bool unavailable;
};
static OffscreenCursorAsset offscreenAssets[Mouse::NUM_MOUSE_CURSORS];

static bool readyCursorTexture(TextureClass *texture)
{
	if (!texture) return false;
	if (!texture->Is_Initialized()) texture->Init();
	return Mouse::validOffscreenCursorTexture(texture->Is_Initialized(), texture->Is_Missing_Texture(),
		texture->Get_Width(), texture->Get_Height());
}

static const Image *offscreenCursorImage(Mouse::MouseCursor cursor, const CursorInfo &info)
{
	OffscreenCursorAsset &asset = offscreenAssets[cursor];
	const Image *mapped = cursorImages[cursor];
	if (mapped)
	{
		// A MappedImage describes a rectangle, not proof that its atlas loaded.
		if (mapped->getImageWidth() <= 0 || mapped->getImageHeight() <= 0)
			return nullptr;
		if (mapped->getStatus() & IMAGE_STATUS_RAW_TEXTURE)
			return readyCursorTexture((TextureClass *)mapped->getRawTextureData()) ? mapped : nullptr;
		if (!asset.mappedTexture)
		{
			WW3DAssetManager *manager = WW3DAssetManager::Get_Instance();
			if (!manager || mapped->getFilename().isEmpty()) return nullptr;
			// Match W3DDisplay::drawImage and retain the reference until freePolygonAssets.
			asset.mappedTexture = manager->Get_Texture(mapped->getFilename().str(), MIP_LEVELS_1);
		}
		return readyCursorTexture(asset.mappedTexture) ? mapped : nullptr;
	}

	if (asset.unavailable || !Mouse::supportsOffscreenCursorTexture(
		info.numFrames, info.numDirections, !info.textureName.isEmpty()))
		return nullptr;

	if (!asset.texture)
	{
		WW3DAssetManager *manager = WW3DAssetManager::Get_Instance();
		if (!manager || !TheFileSystem)
			return nullptr;

		// Some Windows cursors have only an ANI. Do not queue a missing
		// texture or present the renderer's placeholder as cursor geometry.
		AsciiString path;
		path.format("Art\\Textures\\%s.dds", info.textureName.str());
		if (!TheFileSystem->doesFileExist(path.str()))
		{
			path.format("Art\\Textures\\%s.tga", info.textureName.str());
			if (!TheFileSystem->doesFileExist(path.str()))
			{
				asset.unavailable = TRUE;
				return nullptr;
			}
		}

		// Same basename convention as loadD3DCursorTextures. The W3D loader
		// resolves compressed DDS content from the logical TGA filename.
		AsciiString name;
		name.format("%s.tga", info.textureName.str());
		asset.texture = manager->Get_Texture(name.str(), MIP_LEVELS_1,
			WW3D_FORMAT_UNKNOWN, true, TextureBaseClass::TEX_REGULAR, false);
	}

	TextureClass *texture = asset.texture;
	if (!readyCursorTexture(texture))
		return nullptr;

	if (!asset.image)
	{
		// drawImage borrows raw textures. Retain Get_Texture's reference
		// until freePolygonAssets, including across queued UI draws.
		asset.image = newInstance(Image);
		if (!asset.image)
			return nullptr;
		asset.image->setStatus(IMAGE_STATUS_RAW_TEXTURE);
		asset.image->setRawTextureData(texture);
		ICoord2D size;
		size.x = texture->Get_Width();
		size.y = texture->Get_Height();
		asset.image->setTextureWidth(size.x);
		asset.image->setTextureHeight(size.y);
		asset.image->setImageSize(&size);
	}
	return asset.image;
}
#endif

///Mouse polling/update thread function
static class MouseThreadClass : public ThreadClass
{

public:
	MouseThreadClass() : ThreadClass() {}

	virtual void Thread_Function() override;

} thread;

void MouseThreadClass::Thread_Function()
{

	//poll mouse and update position

	while (running)
	{
		isThread=TRUE;
		if (TheMouse)
			TheMouse->draw();
		isThread=FALSE;
		Switch_Thread();
	}
}

W3DMouse::W3DMouse() : m_offscreen(FALSE)
{
	// zero our event list
	for (Int i=0; i<NUM_MOUSE_CURSORS; i++)
	{
		for (Int j=0; j<MAX_2D_CURSOR_ANIM_FRAMES; j++)
		{
			cursorTextures[i][j]=nullptr;
			m_currentD3DSurface[j]=nullptr;
		}
		cursorModels[i]=nullptr;
		cursorAnims[i]=nullptr;
	}

	m_currentD3DCursor=NONE;
	m_currentW3DCursor=NONE;
	m_currentPolygonCursor=NONE;
	m_currentAnimFrame = 0;
	m_currentD3DFrame = 0;
	m_currentFrames = 0;
	m_currentFMS= 1.0f/1000.0f;

	m_camera = nullptr;
	m_drawing = FALSE;

}

#if defined(_WIN64)
// Optional producer-side diagnostic. Include loading draws and write once after
// the last draw. Frame completion is recorded separately by the render owner.
void W3DMouse::reportOffscreenCursorDraws() const
{
	char root[MAX_PATH], path[MAX_PATH];
	if (rts::validation::ReadProcessLocalProfileRoot(root, sizeof(root)) !=
		rts::validation::PROCESS_LOCAL_PROFILE_ROOT_VALID)
		return;
	const DWORD pid = GetCurrentProcessId();
	if (_snprintf_s(path, sizeof(path), _TRUNCATE, "%sRenderCursor-%lu.csv", root, pid) < 0)
		return;
	FILE *file = fopen(path, "wx");
	if (file)
	{
		fprintf(file, "pid,w3d_mouse_passes,visible_cursor_passes,polygon_draws,model_draws\n"
			"%lu,%lu,%lu,%lu,%lu\n", pid, m_cursorPasses.passes, m_cursorPasses.visible,
			m_cursorPasses.polygons, m_cursorPasses.models);
		fclose(file);
	}
}
#endif

W3DMouse::~W3DMouse()
{
	// Stop the refresh thread before releasing the surfaces and textures it can
	// observe.  This matters for D3D11 as the configured hardware-cursor mode is
	// normalized during initialization and can otherwise race teardown.
	if (!m_offscreen)
	{
		thread.Stop();
		if (m_currentRedrawMode == RM_DX8 && !rts::render::IsNativeGameRendererActive())
			rts::render::SetGameCursorVisible(false);
		Win32Mouse::setCursor(ARROW); //enable default windows cursor
	}
	else
	{
#if defined(_WIN64)
		reportOffscreenCursorDraws();
#endif
		// Drop borrowed image pointers while the mapped collection still exists.
		freePolygonAssets();
	}

	freeD3DAssets();
	freeW3DAssets();

}

void W3DMouse::initPolygonAssets()
{
	CriticalSectionClass::LockClass m(mutex);

	//don't allow the mouse thread to initialize
	//wait for main app to do initialization.
	if (isThread)
		return;

	if (m_offscreen && !TheMappedImageCollection)
		return;

	//Check if texture assets already loaded
	if (m_currentRedrawMode == RM_POLYGON && cursorImages[1] == nullptr)
	{
		for (Int i=0; i<NUM_MOUSE_CURSORS; i++)
		{
			m_currentPolygonCursor = m_currentCursor;
			if (!m_cursorInfo[i].imageName.isEmpty())
				cursorImages[i]=TheMappedImageCollection->findImageByName(m_cursorInfo[i].imageName);
		}
	}
}

void W3DMouse::freePolygonAssets()
{

	for (Int i=0; i<NUM_MOUSE_CURSORS; i++)
	{
		cursorImages[i]=nullptr;
#if defined(_WIN64)
		if (m_offscreen)
		{
			OffscreenCursorAsset &asset = offscreenAssets[i];
			if (asset.image)
				deleteInstance(asset.image);
			asset.image = nullptr;
			REF_PTR_RELEASE(asset.texture);
			REF_PTR_RELEASE(asset.mappedTexture);
			asset.unavailable = FALSE;
		}
#endif
	}
}

/**Release the textures required to display the selected cursor*/
Bool W3DMouse::releaseD3DCursorTextures(MouseCursor cursor)
{
	if (cursor == NONE || !cursorTextures[cursor][0])
		return TRUE;	//no texture for this cursor or texture never loaded

	for (Int i=0; i<MAX_2D_CURSOR_ANIM_FRAMES; i++)
	{
		REF_PTR_RELEASE(m_currentD3DSurface[i]);
		REF_PTR_RELEASE(cursorTextures[cursor][i]);
	}

	return TRUE;
}

/**Load the textures required to display the selected cursor*/
Bool W3DMouse::loadD3DCursorTextures(MouseCursor cursor)
{
	if (cursor == NONE || cursorTextures[cursor][0])
		return TRUE;	//no texture for this cursor or texture already loaded

	WW3DAssetManager *am=WW3DAssetManager::Get_Instance();
	Int animFrames=m_cursorInfo[cursor].numFrames;

	if (!animFrames)
		return FALSE;	//no animation frames defined.

	const char *baseName=m_cursorInfo[cursor].textureName.str();
	char FrameName[64];

	//Clamp to reasonable number
	if (animFrames > MAX_2D_CURSOR_ANIM_FRAMES)
		animFrames = MAX_2D_CURSOR_ANIM_FRAMES;

	m_currentFrames=0;

	if (animFrames == 1)
	{	//single animation frame without trailing numbers
		snprintf(FrameName, ARRAY_SIZE(FrameName), "%s.tga", baseName);
		cursorTextures[cursor][0]=	am->Get_Texture(FrameName);
		if (cursorTextures[cursor][0] != nullptr)
		{
			m_currentD3DSurface[0]=cursorTextures[cursor][0]->Get_Surface_Level();
			if (m_currentD3DSurface[0] != nullptr)
				m_currentFrames = 1;
		}
	}
	else
	for (Int i=0; i<animFrames; i++)
	{
		snprintf(FrameName, ARRAY_SIZE(FrameName), "%s%04d.tga", baseName, i);
		if ((cursorTextures[cursor][i]=am->Get_Texture(FrameName)) != nullptr)
		{
			m_currentD3DSurface[m_currentFrames]=cursorTextures[cursor][i]->Get_Surface_Level();
			if (m_currentD3DSurface[m_currentFrames] != nullptr)
			{
				m_currentFrames++;
			}
			else
			{
				REF_PTR_RELEASE(cursorTextures[cursor][i]);
			}
		}
	}
	return TRUE;
}

void W3DMouse::initD3DAssets()
{
	//Nothing to do here unless we want to preload all possible cursors which would
	//probably not be practical for memory reasons.

	CriticalSectionClass::LockClass m(mutex);

	//don't allow the mouse thread to initialize
	//wait for main app to do initialization.
	if (isThread)
		return;

	WW3DAssetManager *am=WW3DAssetManager::Get_Instance();

	//Check if texture assets already loaded
	if (m_currentRedrawMode == RM_DX8 && cursorTextures[1] == nullptr && am)
	{
		for (Int i=0; i<NUM_MOUSE_CURSORS; i++)
		{
			for (Int j=0; j < MAX_2D_CURSOR_ANIM_FRAMES; j++)
			{
				cursorTextures[i][j]=nullptr;//am->Get_Texture(m_cursorInfo[i].textureName.str());
			}
		}

		for (Int x = 0; x < MAX_2D_CURSOR_ANIM_FRAMES; x++)
			m_currentD3DSurface[x]=nullptr;
	}
}

void W3DMouse::freeD3DAssets()
{
	//free pointers to texture surfaces.
	Int i=0;
	for (; i<MAX_2D_CURSOR_ANIM_FRAMES; i++)
		REF_PTR_RELEASE(m_currentD3DSurface[i]);

	//free textures.
	for (i=0; i<NUM_MOUSE_CURSORS; i++)
	{
		for (Int j=0; j<MAX_2D_CURSOR_ANIM_FRAMES; j++)
			REF_PTR_RELEASE(cursorTextures[i][j]);
	}

}

void W3DMouse::initW3DAssets()
{
	CriticalSectionClass::LockClass m(mutex);

	//don't allow the mouse thread to initialize
	//wait for main app to do initialization.
	if (isThread)
		return;

	// A missing NORMAL model must not reload all models and allocate a camera every pass.
	if (m_offscreen && (m_camera || !W3DDisplay::m_assetManager))
		return;

	//Check if model assets already loaded
	if ((cursorModels[1] == nullptr && W3DDisplay::m_assetManager))
	{
		for (Int i=1; i<NUM_MOUSE_CURSORS; i++)
		{
			if (!m_cursorInfo[i].W3DModelName.isEmpty())
			{
				if (m_orthoCamera)
					cursorModels[i] = W3DDisplay::m_assetManager->Create_Render_Obj(m_cursorInfo[i].W3DModelName.str(), m_cursorInfo[i].W3DScale*m_orthoZoom, 0);
				else
					cursorModels[i] = W3DDisplay::m_assetManager->Create_Render_Obj(m_cursorInfo[i].W3DModelName.str(), m_cursorInfo[i].W3DScale, 0);
				if (cursorModels[i])
				{
					cursorModels[i]->Set_Position(Vector3(0.0f, 0.0f, -1.0f));
					//W3DDisplay::m_3DInterfaceScene->Add_Render_Object(cursorModels[i]);
				}
			}
		}
	}
	if ((cursorAnims[1] == nullptr && W3DDisplay::m_assetManager))
	{
		for (Int i=1; i<NUM_MOUSE_CURSORS; i++)
		{
			if (!m_cursorInfo[i].W3DAnimName.isEmpty())
			{
				DEBUG_ASSERTCRASH(cursorAnims[i] == nullptr, ("hmm, leak festival"));
				cursorAnims[i] = W3DDisplay::m_assetManager->Get_HAnim(m_cursorInfo[i].W3DAnimName.str());
				if (cursorAnims[i] && cursorModels[i])
				{
					cursorModels[i]->Set_Animation(cursorAnims[i], 0, (m_cursorInfo[i].loop) ? RenderObjClass::ANIM_MODE_LOOP : RenderObjClass::ANIM_MODE_ONCE);
				}
			}
		}
	}

	// create the camera
	m_camera = NEW_REF( CameraClass, () );
	m_camera->Set_Position( Vector3( 0, 1, 1 ) );
	Vector2 min = Vector2( -1, -1 );
	Vector2 max = Vector2( +1, +1 );
	m_camera->Set_View_Plane( min, max );
	m_camera->Set_Clip_Planes( 0.995f, 20.0f );
	if (m_orthoCamera)
		m_camera->Set_Projection_Type( CameraClass::ORTHO );
}

void W3DMouse::freeW3DAssets()
{

	for (Int i=0; i<NUM_MOUSE_CURSORS; i++)
	{
		if (W3DDisplay::m_3DInterfaceScene && cursorModels[i])
		{
			W3DDisplay::m_3DInterfaceScene->Remove_Render_Object(cursorModels[i]);
		}
		REF_PTR_RELEASE(cursorModels[i]);
		REF_PTR_RELEASE(cursorAnims[i]);
	}

	REF_PTR_RELEASE(m_camera);
}

//-------------------------------------------------------------------------------------------------
/** Initialize our device */
//-------------------------------------------------------------------------------------------------
void W3DMouse::init()
{

	//check if system already initialized and texture assets loaded.
	Win32Mouse::init();
	// The legacy INI can request RM_DX8, but D3D11 presents from a different
	// device and cannot display a cursor owned by the hidden legacy device.
	const RedrawMode configuredRedrawMode = m_currentRedrawMode;
	m_currentRedrawMode = resolveHardwareCursorMode(
		m_currentRedrawMode, !rts::render::IsNativeGameRendererActive(), m_offscreen);
	if (configuredRedrawMode != m_currentRedrawMode ||
		(m_offscreen && m_currentRedrawMode == RM_POLYGON))
	{
		freeD3DAssets();
		initPolygonAssets();
	}
	setCursor(ARROW);	//set default starting cursor image

	if (m_offscreen)
		return; // No hardware cursor polling or thread priority changes.

	WWASSERT(!thread.Is_Running());


	isThread=FALSE;
	if (m_currentRedrawMode == RM_DX8)
		thread.Execute();
	thread.Set_Priority(0);

}

//-------------------------------------------------------------------------------------------------
/** Reset */
//-------------------------------------------------------------------------------------------------
void W3DMouse::reset()
{

	// extend
	Win32Mouse::reset();

}

//-------------------------------------------------------------------------------------------------
/** Super basic simplistic cursor */
//-------------------------------------------------------------------------------------------------
void W3DMouse::setCursor( MouseCursor cursor )
{

	CriticalSectionClass::LockClass m(mutex);
	// A cursor may be requested before init() normalizes the parsed INI mode.
	if (m_offscreen)
		m_currentRedrawMode = resolveHardwareCursorMode(m_currentRedrawMode, FALSE, TRUE);
	else if (m_currentRedrawMode == RM_DX8 &&
		rts::render::IsNativeGameRendererActive())
	{
		// A mode change can be requested before the device transition has
		// completed.  Do not let that transient state call into the hidden DX8
		// cursor device; the polygon path is the visible fallback.
		m_currentRedrawMode = RM_POLYGON;
	}

	m_directionFrame=0;
	if (m_currentRedrawMode == RM_WINDOWS)
	{	//Windows default cursor needs to refreshed whenever we get a WM_SETCURSOR
		m_currentD3DCursor=NONE;
		m_currentW3DCursor=NONE;
		m_currentPolygonCursor=NONE;
		setCursorDirection(cursor);
		if (m_drawing)	//only allow cursor to change when drawing the cursor (once per frame) to fix flickering.
			Win32Mouse::setCursor(cursor);
		m_currentCursor = cursor;
		return;
	}

	// extend
	Mouse::setCursor( cursor );

	// if we're already on this cursor ignore the rest of code to stop cursor flickering.
	if( m_currentCursor == cursor && m_currentD3DCursor == cursor)
		return;

	//make sure Windows didn't reset our cursor
	if (m_currentRedrawMode == RM_DX8)
	{
		SetCursor(nullptr);	//Kill Windows Cursor

		Bool doImageChange=FALSE;

		if (rts::render::IsGameRendererInitialized())
		{
			rts::render::SetGameCursorVisible(false);
			if (cursor != m_currentD3DCursor)
			{	if (!isThread)
				{	releaseD3DCursorTextures(m_currentD3DCursor);
					//Since this type of cursor is updated from a non-D3D thread, we need
					//to preallocate all surfaces in main thread.
					loadD3DCursorTextures(cursor);
				}
			}
			if (m_currentD3DSurface[0])
				doImageChange=TRUE;
		}
		//For DX8 Cursors, we continually set the image on every call even when
		//it didn't change.  This is needed to prevent the cursor from flickering.
		if (doImageChange)
		{
			m_currentHotSpot = m_cursorInfo[cursor].hotSpotPosition;
			m_currentFMS = m_cursorInfo[cursor].fps/1000.0f;
			m_currentAnimFrame = 0;	//reset animation when cursor changes
			rts::render::SetGameCursorProperties(m_currentHotSpot.x,
				m_currentHotSpot.y,
				m_currentD3DSurface[(Int)m_currentAnimFrame]);
			rts::render::SetGameCursorVisible(true);
			m_currentD3DFrame=(Int)m_currentAnimFrame;
			m_currentD3DCursor = cursor;
			m_lastAnimTime=timeGetTime();
		}
	}
	else if (m_currentRedrawMode == RM_POLYGON)
	{
		if (!m_offscreen)
			SetCursor(nullptr);	//Kill Windows Cursor
		m_currentD3DCursor=NONE;
		m_currentW3DCursor=NONE;
		m_currentPolygonCursor = cursor;
		m_currentHotSpot = m_cursorInfo[cursor].hotSpotPosition;
	}
	else if (m_currentRedrawMode == RM_W3D)
	{
		if (!m_offscreen)
			SetCursor(nullptr);	//Kill Windows Cursor
		m_currentD3DCursor=NONE;
		m_currentPolygonCursor=NONE;
		if (cursor != m_currentW3DCursor)
		{
			// set the new model visible
			if (!cursorModels[1])
				initW3DAssets();

			if (m_offscreen ? (m_camera && W3DDisplay::m_3DInterfaceScene) : cursorModels[1] != nullptr)
			{
				if (cursorModels[m_currentW3DCursor])
				{
					W3DDisplay::m_3DInterfaceScene->Remove_Render_Object(cursorModels[m_currentW3DCursor]);
				}

				m_currentW3DCursor=cursor;

				if (cursorModels[m_currentW3DCursor])
				{
					W3DDisplay::m_3DInterfaceScene->Add_Render_Object(cursorModels[m_currentW3DCursor]);
					if (m_cursorInfo[m_currentW3DCursor].loop == FALSE && cursorAnims[m_currentW3DCursor])
					{
						cursorModels[m_currentW3DCursor]->Set_Animation(cursorAnims[m_currentW3DCursor], 0, RenderObjClass::ANIM_MODE_ONCE);
					}
				}
			}
		}
		else
		{
			m_currentW3DCursor=cursor;
		}
	}

	// save current cursor
	m_currentCursor = cursor;

}

extern HWND ApplicationHWnd;

void W3DMouse::draw()
{
	CriticalSectionClass::LockClass m(mutex);

	m_drawing = TRUE;

	//make sure the correct cursor image is selected
	setCursor(m_currentCursor);
#if defined(_WIN64)
	const Bool requested = m_offscreen && wantsOffscreenCursor(m_visible, m_currentCursor);
	const bool canDraw = requested && TheDisplay && WW3D::Is_Initted() && WW3D::Is_Rendering();
	OffscreenCursorPasses::Draw cursorDraw = OffscreenCursorPasses::NoDraw;
#endif

	if (m_currentRedrawMode == RM_DX8 &&
		!rts::render::IsNativeGameRendererActive() &&
		m_currentD3DCursor != NONE)
	{
		//called from update thread or rendering loop.  Tells D3D where
		//to draw the mouse cursor.
		if (rts::render::IsGameRendererInitialized())
		{
			rts::render::SetGameCursorVisible(true);

			if (TheDisplay && !TheDisplay->getWindowed())
			{	//if we're full-screen, need to manually move cursor image
				POINT ptCursor;

				GetCursorPos( &ptCursor );
				ScreenToClient( ApplicationHWnd, &ptCursor );
				 rts::render::SetGameCursorPosition(ptCursor.x, ptCursor.y);
			}
			//Check if animated cursor and new frame
			if (m_currentFrames > 1)
			{
				Int msTime=timeGetTime();
				m_currentAnimFrame += (msTime-m_lastAnimTime) * m_currentFMS;
				m_currentAnimFrame=fmod(m_currentAnimFrame,m_currentFrames);
				m_lastAnimTime=msTime;

				if ((Int)m_currentAnimFrame != m_currentD3DFrame)
				{
					m_currentD3DFrame=(Int)m_currentAnimFrame;
					rts::render::SetGameCursorProperties(m_currentHotSpot.x,
						m_currentHotSpot.y,
						m_currentD3DSurface[m_currentD3DFrame]);
				}
			}
		}
	}
	else if (m_currentRedrawMode == RM_POLYGON)
	{
		const Image *image;
#if defined(_WIN64)
		if (m_offscreen)
			image = canDraw && m_currentPolygonCursor == m_currentCursor
				? offscreenCursorImage(m_currentCursor, m_cursorInfo[m_currentCursor]) : nullptr;
		else
#endif
			image = cursorImages[m_currentPolygonCursor];
		if (image)
		{
			TheDisplay->drawImage(image,m_currMouse.pos.x-m_currentHotSpot.x,m_currMouse.pos.y-m_currentHotSpot.y,
				m_currMouse.pos.x+image->getImageWidth()-m_currentHotSpot.x, m_currMouse.pos.y+image->getImageHeight()-m_currentHotSpot.y);
#if defined(_WIN64)
			if (m_offscreen) cursorDraw = OffscreenCursorPasses::Polygon;
#endif
		}
	}
	else if (m_currentRedrawMode == RM_WINDOWS)
	{
	}
	else if (m_currentRedrawMode == RM_W3D)
	{
		if (W3DDisplay::m_3DInterfaceScene && m_camera && m_visible
#if defined(_WIN64)
			&& (!m_offscreen || (canDraw && m_currentW3DCursor == m_currentCursor))
#endif
			)
		{
			if (cursorModels[m_currentW3DCursor])
			{
				Real xPercent = (1.0f - (TheDisplay->getWidth() - m_currMouse.pos.x) / (Real)TheDisplay->getWidth());
				Real yPercent = ((TheDisplay->getHeight() - m_currMouse.pos.y) / (Real)TheDisplay->getHeight());

				Real x, y, z = -1.0f;

				if (m_orthoCamera)
				{
					x = xPercent*2 - 1;
					y = yPercent*2;
				}
				else
				{
					//W3D Screen coordinates are -1 to 1, so we need to do some conversion:
					Real logX, logY;
					PixelScreenToW3DLogicalScreen(m_currMouse.pos.x - 0, m_currMouse.pos.y - 0, &logX, &logY, TheDisplay->getWidth(), TheDisplay->getHeight());

					Vector3 rayStart;
					Vector3 rayEnd;
					rayStart = m_camera->Get_Position();							//get camera location
					m_camera->Un_Project(rayEnd,Vector2(logX,logY));	//get world space point
					rayEnd -= rayStart;																//vector camera to world space point
					rayEnd.Normalize();																//make unit vector
					rayEnd *= m_camera->Get_Depth();									//adjust length to reach far clip plane
					rayEnd += rayStart;																//get point on far clip plane along ray from camera.

					x = Vector3::Find_X_At_Z(z, rayStart, rayEnd);
					y = Vector3::Find_Y_At_Z(z, rayStart, rayEnd);
				}

				Matrix3D tm(1);
				tm.Set_Translation(Vector3(x, y, z));
				Coord2D offset = {0, 0};
				if (TheInGameUI && TheInGameUI->isScrolling())
				{
					offset = TheInGameUI->getScrollAmount();
					offset.normalize();
					Real theta = atan2(-offset.y, offset.x);
					theta -= (Real)M_PI/2;
					tm.Rotate_Z(theta);
				}
				cursorModels[m_currentW3DCursor]->Set_Transform(tm);

				const WW3DErrorType result = WW3D::Render(W3DDisplay::m_3DInterfaceScene, m_camera);
#if defined(_WIN64)
				// A successful scene render can still skip a detached or culled cursor.
				if (m_offscreen && result == WW3D_ERROR_OK &&
					cursorModels[m_currentW3DCursor]->Peek_Scene() == W3DDisplay::m_3DInterfaceScene &&
					cursorModels[m_currentW3DCursor]->Is_Really_Visible())
					cursorDraw = OffscreenCursorPasses::Model;
#else
				(void)result;
#endif
			}
		}
	}

	//@todo: In DX8 mode the mouse is drawn in another thread which isn't allowed
	//access to D3D so we can't do any drawing here.
	// draw the cursor text
	if (!isThread)
		drawCursorText();

	// draw tooltip text
	if (m_visible && !isThread)
		drawTooltip();

#if defined(_WIN64)
	if (m_offscreen && m_cursorPasses.record(requested, cursorDraw))
	{
		rts::render::MarkOffscreenBenchmarkFailed();
		fprintf(stderr, "GGC_OFFSCREEN_BENCHMARK_FAIL reason=cursor_draw cursor=%d mode=%d pass=%lu\n",
			(int)m_currentCursor, (int)m_currentRedrawMode, m_cursorPasses.passes);
	}
#endif
	m_drawing = FALSE;
}

void W3DMouse::setRedrawMode(RedrawMode mode)
{
	mode = resolveHardwareCursorMode(mode, !rts::render::IsNativeGameRendererActive(), m_offscreen);
	m_currentRedrawMode = resolveHardwareCursorMode(
		m_currentRedrawMode, !rts::render::IsNativeGameRendererActive(), m_offscreen);
	MouseCursor cursor = getMouseCursor();

	//Turn off the previous cursor mode
	setCursor(NONE);

	m_currentRedrawMode=mode;

	switch (mode)
	{
		case RM_WINDOWS:
		{	//Windows mouse doesn't need an update thread.
			if (!m_offscreen && thread.Is_Running())
				thread.Stop();
			freeD3DAssets();	//using Windows resources
			freeW3DAssets();
			freePolygonAssets();
			m_currentD3DCursor = NONE;
			m_currentW3DCursor = NONE;
			m_currentPolygonCursor = NONE;
		}
		break;

		case RM_W3D:
		{	//Model mouse updated only at render time so doesn't
			//require thread.
			if (!m_offscreen && thread.Is_Running())
				thread.Stop();
			freeD3DAssets();	//using packed Image data, not textures.
			freePolygonAssets();
			m_currentD3DCursor = NONE;
			m_currentPolygonCursor = NONE;
			initW3DAssets();
		}
		break;

		case RM_POLYGON:
		{	//Polygon mouse updated only at render time so doesn't
			//require thread.
			if (!m_offscreen && thread.Is_Running())
				thread.Stop();
			freeD3DAssets();	//using packed Image data, not textures.
			freeW3DAssets();
			m_currentD3DCursor = NONE;
			m_currentW3DCursor = NONE;
			m_currentPolygonCursor = NONE;
			initPolygonAssets();
		}
		break;

		case RM_DX8:
		{	//this cursor type is drawn by DX8 and can be refreshed
			//independent of rendering rate.  Uses another thread to do
			//position updates.
			initD3DAssets();	//make sure textures loaded.
			freeW3DAssets();
			freePolygonAssets();
			if (!thread.Is_Running())
				thread.Execute();
			m_currentW3DCursor = NONE;
			m_currentPolygonCursor = NONE;
			break;
		}
	}

	setCursor(NONE);
	setCursor(cursor);
}

void W3DMouse::setCursorDirection(MouseCursor cursor)
{
	Coord2D offset = {0, 0};
	//Check if we have a directional cursor that needs different images for each direction
	if (m_cursorInfo[cursor].numDirections > 1 && TheInGameUI && TheInGameUI->isScrolling())
	{
		offset = TheInGameUI->getScrollAmount();
		if (offset.x || offset.y)
		{
			offset.normalize();
			Real theta = atan2(offset.y, offset.x);
			theta = fmod(theta+M_PI*2,M_PI*2);
			Int numDirections=m_cursorInfo[m_currentCursor].numDirections;
			//Figure out which of our predrawn cursor orientations best matches the
			//actual cursor direction.  Frame 0 is assumed to point right and continue
			//clockwise.
			m_directionFrame=(Int)(theta/(2.0f*M_PI/(Real)numDirections)+0.5f);
			if (m_directionFrame >= numDirections)
				m_directionFrame = 0;
		}
		else
		{
			m_directionFrame=0;
		}
	}
	else
		m_directionFrame = 0;
}
