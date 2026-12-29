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

// FILE: W3DRadar.cpp /////////////////////////////////////////////////////////////////////////////
// Author: Colin Day, January 2002
// Desc:   W3D radar implementation, this has the necessary device dependent drawing
//				 necessary for the radar
///////////////////////////////////////////////////////////////////////////////////////////////////

// INCLUDES ///////////////////////////////////////////////////////////////////////////////////////
#include "Common/AudioEventRTS.h"
#include "Lib/NativePerformance.h"
#include "Common/Debug.h"
#include "Common/GlobalData.h"
#include "Common/GameThreadOwnership.h"
#include "Common/GameUtility.h"
#include "Common/Player.h"
#include "Common/PlayerList.h"

#include "GameLogic/TerrainLogic.h"
#include "GameLogic/GameLogic.h"
#include "GameLogic/Object.h"

#include "GameClient/Color.h"
#include "GameClient/ControlBar.h"
#include "GameClient/Display.h"
#include "GameClient/GameClient.h"
#include "GameClient/GameWindow.h"
#include "GameClient/Image.h"
#include "GameClient/Line2D.h"
#include "GameClient/TerrainVisual.h"
#include "GameClient/Water.h"
#include "W3DDevice/Common/RadarOverlayPrepare.h"
#include "Lib/RadarShroudUpdate.h"
#include "W3DDevice/Common/W3DRadar.h"
#include "W3DDevice/Common/RadarTerrainPrepare.h"
#include "W3DDevice/GameClient/HeightMap.h"
#include "W3DDevice/GameClient/W3DShroud.h"
#include "Renderer/RenderGameClient.h"
#include "Renderer/RenderTexturePublication.h"
#include "WW3D2/texture.h"
#include "WWMath/vector2i.h"

#include <limits.h>
#include <string.h>
#if defined(_WIN64)
#include <cstdio>
#include <cstdlib>
#include <windows.h>
#endif



// PRIVATE DATA ///////////////////////////////////////////////////////////////////////////////////
enum
{
	OVERLAY_REFRESH_RATE = 6,  ///< over updates once this many frames
	MIN_PARALLEL_OBJECT_COMMANDS = 512
};

#if defined(_WIN64)
namespace
{
bool useRadarSurface()
{
	static const bool enabled = [] {
		const char *flag = rts::performance::Option("RTS_RADAR_SURFACE");
		return flag && flag[0] == '1' && !flag[1];
	}();
	return enabled;
}

bool useRadarOwnerRows()
{
#if RTS_ZEROHOUR && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	static const bool enabled = rts::performance::UseNativeDefaults() &&
		rts::performance::IsOne(std::getenv("RTS_RADAR_ROWS"));
	return enabled;
#else
	return false;
#endif
}

// Producer-only intervals can be joined to the existing pipeline QPC events.
// Defer all file I/O until radar teardown. Record the original path too.
struct RadarSample
{
	long long begin, writeBegin, writeEnd, end;
	unsigned logic, client, commands, duringDraw;
	const char *path;
	const char *rowDispatch;
	unsigned commandCapacity;
};

// Map loading alone can issue tens of thousands of individual cell unlocks.
// Keep the capture bounded and make any truncation visible in the export.
RadarSample radarSamples[65536];
unsigned radarSampleCount;
unsigned radarSamplesDropped;

long long radarQpc()
{
	LARGE_INTEGER ticks;
	return QueryPerformanceCounter(&ticks) ? ticks.QuadPart : 0;
}

struct RadarTiming
{
	RadarSample *sample = nullptr;
	explicit RadarTiming(Bool duringDraw, bool directCell = false)
	{
		static const bool enabled = [] {
			const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
			return dir && *dir;
		}();
		if (!enabled || (directCell && !rts::performance::UseNativeDefaults()))
			return;
		if (radarSampleCount >= sizeof(radarSamples) / sizeof(radarSamples[0]))
		{
			++radarSamplesDropped;
			return;
		}
		sample = &radarSamples[radarSampleCount++];
		*sample = {radarQpc(), 0, 0, 0, 0, 0, 0, duringDraw ? 1u : 0u, "legacy", "none", 0};
		if (TheGameLogic) sample->logic = TheGameLogic->getFrame();
		if (TheGameClient) sample->client = TheGameClient->getFrame();
	}
	~RadarTiming() { if (sample) sample->end = radarQpc(); }
};

void writeRadarSamples()
{
	if (!radarSampleCount) return;
	const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
	if (!dir || !*dir) return;
	char path[1024];
	const int length = std::snprintf(path, sizeof(path), "%s\\producer-radar-%lu-%lld.csv",
		dir, GetCurrentProcessId(), radarSamples[0].begin);
	if (length > 0 && static_cast<size_t>(length) < sizeof(path))
	{
		if (FILE *file = std::fopen(path, "wx"))
		{
			std::fprintf(file, "logic,client,path,commands,begin_qpc,write_begin_qpc,write_end_qpc,end_qpc,during_draw,row_dispatch,command_capacity\n");
			for (unsigned i = 0; i < radarSampleCount; ++i)
			{
				const RadarSample &s = radarSamples[i];
				std::fprintf(file, "%u,%u,%s,%u,%lld,%lld,%lld,%lld,%u,%s,%u\n",
					s.logic, s.client, s.path, s.commands, s.begin, s.writeBegin, s.writeEnd, s.end,
					s.duringDraw, s.rowDispatch, s.commandCapacity);
			}
			if (radarSamplesDropped)
				std::fprintf(file, "0,0,overflow,%u,0,0,0,0,0,none,0\n", radarSamplesDropped);
			std::fclose(file);
		}
	}
	radarSampleCount = 0;
	radarSamplesDropped = 0;
}
}
#endif

//-------------------------------------------------------------------------------------------------
/** Is the point legal, that is, inside the resolution of the radar cells */
//-------------------------------------------------------------------------------------------------
inline Bool legalRadarPoint( Int px, Int py )
{

	if( px < 0 || py < 0 || px >= RADAR_CELL_WIDTH || py >= RADAR_CELL_HEIGHT )
		return FALSE;

	return TRUE;

}

//-------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
static WW3DFormat findFormat(const WW3DFormat formats[])
{
	for( Int i = 0; formats[ i ] != WW3D_FORMAT_UNKNOWN; i++ )
	{

		if (rts::render::IsGameTextureFormatSupported(formats[i]))
		{

			return formats[ i ];

		}

	}
	DEBUG_CRASH(("WW3DRadar: No appropriate texture format") );
	return WW3D_FORMAT_UNKNOWN;
}

//-------------------------------------------------------------------------------------------------
/** Find the texture format we're going to use for the radar.  The texture format must
	* be supported by the hardware.  The "more preferred" formats appear at the top of
	* the format tables in order from most preferred to least preferred */
//-------------------------------------------------------------------------------------------------
void W3DRadar::initializeTextureFormats()
{
	const WW3DFormat terrainFormats[] =
	{
		WW3D_FORMAT_R8G8B8,
		WW3D_FORMAT_X8R8G8B8,
		WW3D_FORMAT_R5G6B5,
		WW3D_FORMAT_X1R5G5B5,
		WW3D_FORMAT_UNKNOWN				// keep this one last
	};
	const WW3DFormat overlayFormats[] =
	{
		WW3D_FORMAT_A8R8G8B8,
		WW3D_FORMAT_A4R4G4B4,
		WW3D_FORMAT_UNKNOWN				// keep this one last
	};
	const WW3DFormat shroudFormats[] =
	{
		WW3D_FORMAT_A8R8G8B8,
		WW3D_FORMAT_A4R4G4B4,
		WW3D_FORMAT_UNKNOWN				// keep this one last
	};

	// find a format for the terrain texture
	m_terrainTextureFormat = findFormat(terrainFormats);

	// find a format for the overlay texture
	m_overlayTextureFormat = findFormat(overlayFormats);

	// find a format for the shroud texture
	m_shroudTextureFormat = findFormat(shroudFormats);

}

//-------------------------------------------------------------------------------------------------
/** Delete resources used specifically in this W3D radar implementation */
//-------------------------------------------------------------------------------------------------
void W3DRadar::deleteResources()
{
#if defined(_WIN64)
	rts::RadarShroudUpdate::flush(this);
#endif
	/* A batched shroud owns no lock across its worker/command phase.  Finish
	 * any caller-owned batch before releasing the texture it targets. */
	if( m_shroudBatchActive || m_shroudSurface != nullptr )
		endSetShroudLevel();
	/* Resource deletion invalidates even a deferred complete CPU image. */
	m_shroudOverlayBatch.reset();
	m_shroudBatchPendingCommit = FALSE;
	m_shroudBatchFolded = FALSE;

	//
	// delete terrain resources used
	//
	if( m_terrainTexture )
		m_terrainTexture->Release_Ref();
	m_terrainTexture = nullptr;

	deleteInstance(m_terrainImage);
	m_terrainImage = nullptr;

	//
	// delete overlay resources used
	//
	if( m_overlayTexture )
		m_overlayTexture->Release_Ref();
	m_overlayTexture = nullptr;

	deleteInstance(m_overlayImage);
	m_overlayImage = nullptr;

	//
	// delete shroud resources used
	//
	if( m_shroudTexture )
		m_shroudTexture->Release_Ref();
	m_shroudTexture = nullptr;

	deleteInstance(m_shroudImage);
	m_shroudImage = nullptr;

	DEBUG_ASSERTCRASH(m_shroudSurface == nullptr, ("W3DRadar::deleteResources: m_shroudSurface is expected null"));
	DEBUG_ASSERTCRASH(m_shroudSurfaceBits == nullptr, ("W3DRadar::deleteResources: m_shroudSurfaceBits is expected null"));

}

//-------------------------------------------------------------------------------------------------
/** Reconstruct the view box given the current camera settings */
//-------------------------------------------------------------------------------------------------
void W3DRadar::reconstructViewBox()
{
	m_reconstructViewBox = FALSE;

	Coord3D world[ 4 ];
	ICoord2D radar[ 4 ];
	Int i;

	// Get the 4 points of the view corners in the 3D world at the average Z height in the map
	//
	//  1-------2
	//   \     /
	//    4---3
	if( TheTacticalView->getScreenCornerWorldPointsAtZ(&world[0], &world[1], &world[2], &world[3], getTerrainAverageZ()) == PlaneClass::NO_INTERSECTION )
		return;

	// convert each of the 4 points in the world to radar cell positions
	for( i = 0; i < 4; i++ )
	{

		// first convert to radar cells
 		radar[ i ].x = world[ i ].x / (m_mapExtent.width() / RADAR_CELL_WIDTH);
 		radar[ i ].y = world[ i ].y / (m_mapExtent.height() / RADAR_CELL_HEIGHT);

		//
		// store these points in the view box array which contains a first position
		// of (0,0) and then offsets for each additional entry point
		//
		if( i == 0 )
		{

			m_viewBox[ i ].x = 0;
			m_viewBox[ i ].y = 0;

		}
		else
		{

			m_viewBox[ i ].x = radar[ i ].x - radar[ i - 1 ].x;
			m_viewBox[ i ].y = radar[ i ].y - radar[ i - 1 ].y;

		}

	}

}

//-------------------------------------------------------------------------------------------------
/** Convert radar position to actual pixel coord */
//-------------------------------------------------------------------------------------------------
void W3DRadar::radarToPixel( const ICoord2D *radar, ICoord2D *pixel,
														 Int radarUpperLeftX, Int radarUpperLeftY,
														 Int radarWidth, Int radarHeight )
{

	// sanity
	if( radar == nullptr || pixel == nullptr )
		return;

	pixel->x = (radar->x * radarWidth / RADAR_CELL_WIDTH) + radarUpperLeftX;
	// note the "inverted" y here to orient the way our world looks with +x=right and -y=down
	pixel->y = ((RADAR_CELL_HEIGHT - 1 - radar->y) * radarHeight / RADAR_CELL_HEIGHT) + radarUpperLeftY;

}


//-------------------------------------------------------------------------------------------------
/** Draw a hero icon at a position, given radar box upper left location and dimensions.  */
//-------------------------------------------------------------------------------------------------
void W3DRadar::drawHeroIcon( Int pixelX, Int pixelY, Int width, Int height, const Coord3D *pos )
{
	// get the hero icon image
	static const Image *image = (Image *)TheMappedImageCollection->findImageByName("HeroReticle");
	if (image != nullptr)
	{
		// convert world to radar coords
		ICoord2D ulRadar;
		ulRadar.x = pos->x / (m_mapExtent.width() / RADAR_CELL_WIDTH);
		ulRadar.y = pos->y / (m_mapExtent.height() / RADAR_CELL_HEIGHT);

		// convert radar to screen coords
		ICoord2D offsetScreen;
		radarToPixel( &ulRadar, &offsetScreen, pixelX, pixelY, width, height );

		// shift from an upper left to a center focus for the icon
		int iconWidth = image->getImageWidth();
		int iconHeight = image->getImageHeight();
		offsetScreen.x -= (iconWidth / 2) - 1;
		offsetScreen.y -= iconHeight / 2;

		// draw the icon
		TheDisplay->drawImage( image, offsetScreen.x , offsetScreen.y, offsetScreen.x + iconWidth, offsetScreen.y + iconHeight );
	}
}

//-------------------------------------------------------------------------------------------------
/** Draw a "box" into the texture passed in that represents the viewable area for
	* the tactical display into the game world */
//-------------------------------------------------------------------------------------------------
void W3DRadar::drawViewBox( Int pixelX, Int pixelY, Int width, Int height )
{
	ICoord2D ulScreen;
	ICoord2D ulRadar;
	Coord3D ulWorld;
	ICoord2D ulPixel;
	ICoord2D pixelStart, pixelEnd;
	ICoord2D clipStart, clipEnd;
	Real lineWidth = 1.0f;
	Color topColor = GameMakeColor( 225, 225, 0, 255 );
	Color bottomColor = GameMakeColor( 158, 158, 0, 255 );

	//
	// setup the clipping region ... note that this clipping region is not over just the
	// radar image area ... it's in the WHOLE window available for the radar
	//
	IRegion2D clipRegion;
	ICoord2D radarWindowSize, radarWindowScreenPos;
	m_radarWindow->winGetSize( &radarWindowSize.x, &radarWindowSize.y );
	m_radarWindow->winGetScreenPosition( &radarWindowScreenPos.x, &radarWindowScreenPos.y );
	clipRegion.lo.x = radarWindowScreenPos.x;
	clipRegion.lo.y = radarWindowScreenPos.y;
	clipRegion.hi.x = radarWindowScreenPos.x + radarWindowSize.x;
	clipRegion.hi.y = radarWindowScreenPos.y + radarWindowSize.y;

	// convert top left of screen into world position
	TheTacticalView->getOrigin( &ulScreen.x, &ulScreen.y );
	if( TheTacticalView->screenToWorldAtZ( &ulScreen, &ulWorld, getTerrainAverageZ() ) == PlaneClass::NO_INTERSECTION )
		return;

	// convert world to radar coords
 	ulRadar.x = ulWorld.x / (m_mapExtent.width() / RADAR_CELL_WIDTH);
 	ulRadar.y = ulWorld.y / (m_mapExtent.height() / RADAR_CELL_HEIGHT);

	//
	// convert radar point to actual pixel coords on the screen, shifted
	// into position on the radar for where the radar is drawn and the size of the
	// area that the radar is drawn in
	//
	radarToPixel( &ulRadar, &ulPixel, pixelX, pixelY, width, height );

	//
	// using our view box offset array, convert each of those radar cell offset points
	// into screen pixels and draw the box.  The view box array is setup with the
	// first index containing (0,0) (the point we just converted in theory), with cell
	// offsets to each of the other corners in the following order
	// (upper left, upper right, lower right, lower left)
	//
	ICoord2D radar;

	// top line
	pixelStart = ulPixel;
	radar.x = ulRadar.x + m_viewBox[ 1 ].x;
	radar.y = ulRadar.y + m_viewBox[ 1 ].y;
	radarToPixel( &radar, &pixelEnd, pixelX, pixelY, width, height );
	if( ClipLine2D( &pixelStart, &pixelEnd, &clipStart, &clipEnd, &clipRegion ) )
		TheDisplay->drawLine( clipStart.x, clipStart.y, clipEnd.x, clipEnd.y,
													lineWidth, topColor );

  // right line
	pixelStart = pixelEnd;
	radar.x += m_viewBox[ 2 ].x;
	radar.y += m_viewBox[ 2 ].y;
	radarToPixel( &radar, &pixelEnd, pixelX, pixelY, width, height );
	if( ClipLine2D( &pixelStart, &pixelEnd, &clipStart, &clipEnd, &clipRegion ) )
		TheDisplay->drawLine( clipStart.x, clipStart.y, clipEnd.x, clipEnd.y,
													lineWidth, topColor, bottomColor );

  // bottom line
	pixelStart = pixelEnd;
	radar.x += m_viewBox[ 3 ].x;
	radar.y += m_viewBox[ 3 ].y;
	radarToPixel( &radar, &pixelEnd, pixelX, pixelY, width, height );
	if( ClipLine2D( &pixelStart, &pixelEnd, &clipStart, &clipEnd, &clipRegion ) )
		TheDisplay->drawLine( clipStart.x, clipStart.y, clipEnd.x, clipEnd.y,
													lineWidth, bottomColor );

  // left line
	pixelStart = pixelEnd;
	pixelEnd = ulPixel;
	if( ClipLine2D( &pixelStart, &pixelEnd, &clipStart, &clipEnd, &clipRegion ) )
		TheDisplay->drawLine( clipStart.x, clipStart.y, clipEnd.x, clipEnd.y,
													lineWidth, bottomColor, topColor );

}

// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
void W3DRadar::drawSingleBeaconEvent( Int pixelX, Int pixelY, Int width, Int height, Int index )
{
	RadarEvent *event = &(m_event[index]);
	ICoord2D tri[ 3 ];
	ICoord2D start, end;
	Real angle, addAngle;
	Color startColor, endColor;
	Real lineWidth = 1.0f;
	UnsignedInt currentFrame = TheGameLogic->getFrame();
	UnsignedInt frameDiff;							// frames the event has been alive for
	Real maxEventSize = width / 10.0f;   // max size of the event marker
	Int minEventSize = 6;     // min size of the event marker
	Int eventSize;									 // current size of a marker to draw
	const Real TIME_FROM_FULL_SIZE_TO_SMALL_SIZE = LOGICFRAMES_PER_SECOND * 1.5;
	Real totalAnglesToSpin = 2.0f * PI;  ///< spin around this many angles going from big to small
	UnsignedByte r, g, b, a;

	// setup screen clipping region
	IRegion2D clipRegion;
	clipRegion.lo.x = pixelX;
	clipRegion.lo.y = pixelY;
	clipRegion.hi.x = pixelX + width;
	clipRegion.hi.y = pixelY + height;

	// get the difference in frame from the current frame to the frame we were created on
	frameDiff = currentFrame - event->createFrame;

	// compute the size of the event marker, it is largest when it starts and smallest at the end
	eventSize = REAL_TO_INT( maxEventSize * ( 1.0f - frameDiff / TIME_FROM_FULL_SIZE_TO_SMALL_SIZE) );

	// we never let the event size get too small
	if( eventSize < minEventSize )
		eventSize = minEventSize;

	// compute how much "angle" we will add to each point to make it rotate as it's getting small
	addAngle = -totalAnglesToSpin * (frameDiff / TIME_FROM_FULL_SIZE_TO_SMALL_SIZE);

	// create a triangle around the event
	angle = 0.0f - addAngle;
	tri[ 0 ].x = REAL_TO_INT( (DOUBLE_TO_REAL( Cos( angle ) ) * eventSize) + event->radarLoc.x );
	tri[ 0 ].y = REAL_TO_INT( (DOUBLE_TO_REAL( Sin( angle ) ) * eventSize) + event->radarLoc.y );

	angle = 2.0f * PI / 3.0f - addAngle;
	tri[ 1 ].x = REAL_TO_INT( (DOUBLE_TO_REAL( Cos( angle ) ) * eventSize) + event->radarLoc.x );
	tri[ 1 ].y = REAL_TO_INT( (DOUBLE_TO_REAL( Sin( angle ) ) * eventSize) + event->radarLoc.y );

	angle = -2.0f * PI / 3.0f - addAngle;
	tri[ 2 ].x = REAL_TO_INT( (DOUBLE_TO_REAL( Cos( angle ) ) * eventSize) + event->radarLoc.x );
	tri[ 2 ].y = REAL_TO_INT( (DOUBLE_TO_REAL( Sin( angle ) ) * eventSize) + event->radarLoc.y );

	// translate radar coords to screen coords
	radarToPixel( &tri[ 0 ], &tri[ 0 ], pixelX, pixelY, width, height );
	radarToPixel( &tri[ 1 ], &tri[ 1 ], pixelX, pixelY, width, height );
	radarToPixel( &tri[ 2 ], &tri[ 2 ], pixelX, pixelY, width, height );

	//
	// make the colors we're going to use, when we're at our smallest size we will start to
	// fade the alpha away to transparent so that at our lifetime frame we are completely gone
	//

	// color 1 ------------------
	r = event->color1.red;
	g = event->color1.green;
	b = event->color1.blue;
	a = event->color1.alpha;
	if( currentFrame > event->fadeFrame )
	{

		a = REAL_TO_UNSIGNEDBYTE( (Real)a * (1.0f - (Real)(currentFrame - event->fadeFrame) /
																								(Real)(event->dieFrame - event->fadeFrame) ) );

	}
	startColor = GameMakeColor( r, g, b, a );

	// color 2 ------------------
	r = event->color2.red;
	g = event->color2.green;
	b = event->color2.blue;
	a = event->color2.alpha;
	if( currentFrame > event->fadeFrame )
	{

		a = REAL_TO_UNSIGNEDBYTE( (Real)a * (1.0f - (Real)(currentFrame - event->fadeFrame) /
																								(Real)(event->dieFrame - event->fadeFrame) ) );

	}
	endColor = GameMakeColor( r, g, b, a );

	// draw the lines
	if( ClipLine2D( &tri[ 0 ], &tri[ 1 ], &start, &end, &clipRegion ) )
		TheDisplay->drawLine( start.x, start.y, end.x, end.y, lineWidth, startColor, endColor );
	if( ClipLine2D( &tri[ 1 ], &tri[ 2 ], &start, &end, &clipRegion ) )
		TheDisplay->drawLine( start.x, start.y, end.x, end.y, lineWidth, startColor, endColor );
	if( ClipLine2D( &tri[ 2 ], &tri[ 0 ], &start, &end, &clipRegion ) )
		TheDisplay->drawLine( start.x, start.y, end.x, end.y, lineWidth, startColor, endColor );
}

// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
void W3DRadar::drawSingleGenericEvent( Int pixelX, Int pixelY, Int width, Int height, Int index )
{
	RadarEvent *event = &(m_event[index]);
	ICoord2D tri[ 3 ];
	ICoord2D start, end;
	Real angle, addAngle;
	Color startColor, endColor;
	Real lineWidth = 1.0f;
	UnsignedInt currentFrame = TheGameLogic->getFrame();
	UnsignedInt frameDiff;							// frames the event has been alive for
	Real maxEventSize = width / 2.0f;   // max size of the event marker
	Int minEventSize = 6;     // min size of the event marker
	Int eventSize;									 // current size of a marker to draw
	const Real TIME_FROM_FULL_SIZE_TO_SMALL_SIZE = LOGICFRAMES_PER_SECOND * 1.5;
	Real totalAnglesToSpin = 2.0f * PI;  ///< spin around this many angles going from big to small
	UnsignedByte r, g, b, a;

	// setup screen clipping region
	IRegion2D clipRegion;
	clipRegion.lo.x = pixelX;
	clipRegion.lo.y = pixelY;
	clipRegion.hi.x = pixelX + width;
	clipRegion.hi.y = pixelY + height;

	// get the difference in frame from the current frame to the frame we were created on
	frameDiff = currentFrame - event->createFrame;

	// compute the size of the event marker, it is largest when it starts and smallest at the end
	eventSize = REAL_TO_INT( maxEventSize * ( 1.0f - frameDiff / TIME_FROM_FULL_SIZE_TO_SMALL_SIZE) );

	// we never let the event size get too small
	if( eventSize < minEventSize )
		eventSize = minEventSize;

	// compute how much "angle" we will add to each point to make it rotate as it's getting small
	addAngle = totalAnglesToSpin * (frameDiff / TIME_FROM_FULL_SIZE_TO_SMALL_SIZE);

	// create a triangle around the event
	angle = 0.0f - addAngle;
	tri[ 0 ].x = REAL_TO_INT( (DOUBLE_TO_REAL( Cos( angle ) ) * eventSize) + event->radarLoc.x );
	tri[ 0 ].y = REAL_TO_INT( (DOUBLE_TO_REAL( Sin( angle ) ) * eventSize) + event->radarLoc.y );

	angle = 2.0f * PI / 3.0f - addAngle;
	tri[ 1 ].x = REAL_TO_INT( (DOUBLE_TO_REAL( Cos( angle ) ) * eventSize) + event->radarLoc.x );
	tri[ 1 ].y = REAL_TO_INT( (DOUBLE_TO_REAL( Sin( angle ) ) * eventSize) + event->radarLoc.y );

	angle = -2.0f * PI / 3.0f - addAngle;
	tri[ 2 ].x = REAL_TO_INT( (DOUBLE_TO_REAL( Cos( angle ) ) * eventSize) + event->radarLoc.x );
	tri[ 2 ].y = REAL_TO_INT( (DOUBLE_TO_REAL( Sin( angle ) ) * eventSize) + event->radarLoc.y );

	// translate radar coords to screen coords
	radarToPixel( &tri[ 0 ], &tri[ 0 ], pixelX, pixelY, width, height );
	radarToPixel( &tri[ 1 ], &tri[ 1 ], pixelX, pixelY, width, height );
	radarToPixel( &tri[ 2 ], &tri[ 2 ], pixelX, pixelY, width, height );

	//
	// make the colors we're going to use, when we're at our smallest size we will start to
	// fade the alpha away to transparent so that at our lifetime frame we are completely gone
	//

	// color 1 ------------------
	r = event->color1.red;
	g = event->color1.green;
	b = event->color1.blue;
	a = event->color1.alpha;
	if( currentFrame > event->fadeFrame )
	{

		a = REAL_TO_UNSIGNEDBYTE( (Real)a * (1.0f - (Real)(currentFrame - event->fadeFrame) /
																								(Real)(event->dieFrame - event->fadeFrame) ) );

	}
	startColor = GameMakeColor( r, g, b, a );

	// color 2 ------------------
	r = event->color2.red;
	g = event->color2.green;
	b = event->color2.blue;
	a = event->color2.alpha;
	if( currentFrame > event->fadeFrame )
	{

		a = REAL_TO_UNSIGNEDBYTE( (Real)a * (1.0f - (Real)(currentFrame - event->fadeFrame) /
																								(Real)(event->dieFrame - event->fadeFrame) ) );

	}
	endColor = GameMakeColor( r, g, b, a );

	// draw the lines
	if( ClipLine2D( &tri[ 0 ], &tri[ 1 ], &start, &end, &clipRegion ) )
		TheDisplay->drawLine( start.x, start.y, end.x, end.y, lineWidth, startColor, endColor );
	if( ClipLine2D( &tri[ 1 ], &tri[ 2 ], &start, &end, &clipRegion ) )
		TheDisplay->drawLine( start.x, start.y, end.x, end.y, lineWidth, startColor, endColor );
	if( ClipLine2D( &tri[ 2 ], &tri[ 0 ], &start, &end, &clipRegion ) )
		TheDisplay->drawLine( start.x, start.y, end.x, end.y, lineWidth, startColor, endColor );
}

//-------------------------------------------------------------------------------------------------
/** Draw all the radar events */
//-------------------------------------------------------------------------------------------------
void W3DRadar::drawEvents( Int pixelX, Int pixelY, Int width, Int height )
{
	Int i;

	for( i = 0;  i < MAX_RADAR_EVENTS; i++ )
	{

		// only 'active' events actually have something to draw
		if( m_event[ i ].active == TRUE && m_event[ i ].type != RADAR_EVENT_FAKE )
		{

			// if we haven't played the sound for this event, do it now that we can see it
			if( m_event[ i ].soundPlayed == FALSE && m_event[i].type != RADAR_EVENT_BEACON_PULSE )
			{
				static AudioEventRTS eventSound("RadarEvent");
				TheAudio->addAudioEvent( &eventSound );

			}

			m_event[ i ].soundPlayed = TRUE;

			if ( m_event[ i ].type == RADAR_EVENT_BEACON_PULSE )
				drawSingleBeaconEvent( pixelX, pixelY, width, height, i );
			else
				drawSingleGenericEvent( pixelX, pixelY, width, height, i );

		}

	}

}


//-------------------------------------------------------------------------------------------------
/** Draw all the radar icons */
//-------------------------------------------------------------------------------------------------
void W3DRadar::drawIcons( Int pixelX, Int pixelY, Int width, Int height )
{
	Player *player = rts::getObservedOrLocalPlayer();
	for (RadarObject *heroObj = m_localObjectList; heroObj; heroObj = heroObj->friend_getNext())
	{
		const Object *obj = heroObj->friend_getObject();

		if (!obj->isHero())
			continue;

		if (!canRenderObject(heroObj, player))
			continue;

		drawHeroIcon(pixelX, pixelY, width, height, obj->getPosition());
	}
}

static Bool mapRadarOverlayFormat( WW3DFormat surfaceFormat,
	unsigned *kernelFormat )
{
	if( kernelFormat == nullptr )
		return FALSE;

	switch( surfaceFormat )
	{
	case WW3D_FORMAT_A8R8G8B8:
		*kernelFormat = RADAR_OVERLAY_FORMAT_A8R8G8B8;
		return TRUE;
	case WW3D_FORMAT_A4R4G4B4:
		*kernelFormat = RADAR_OVERLAY_FORMAT_A4R4G4B4;
		return TRUE;
	default:
		*kernelFormat = RADAR_OVERLAY_FORMAT_UNKNOWN;
		return FALSE;
	}
}

/* Surface locks and CopyRects update the legacy texture storage directly.
 * Tell the native renderer only after the complete owner-thread write is done so
 * it cannot sample a partially updated radar image. */
static void notifyRadarTextureChanged( TextureClass *texture )
{
	if( texture != nullptr )
		rts::render::NotifyTextureChanged(texture);
}

static Bool countRadarObjectOverlayList( const RadarObject *listHead,
	unsigned *count )
{
	if( count == nullptr )
		return FALSE;

	*count = 0;
	for( const RadarObject *rObj = listHead; rObj;
		rObj = rObj->friend_getNext() )
	{
		if( *count == UINT_MAX )
			return FALSE;
		++*count;
	}
	return TRUE;
}

static Bool captureRadarObjectOverlaySurface( SurfaceClass *surface,
	const SurfaceClass::SurfaceDescription &surfaceDesc,
	const RadarObjectOverlaySnapshot &snapshot )
{
	unsigned surfaceFormatCode;
	if( surface == nullptr || snapshot.output == nullptr ||
		snapshot.width == 0 || snapshot.height == 0 ||
		snapshot.rowBytes == 0 ||
		!mapRadarOverlayFormat( surfaceDesc.Format, &surfaceFormatCode ) ||
		surfaceFormatCode != snapshot.formatCode ||
		surfaceDesc.Width != snapshot.width ||
		surfaceDesc.Height != snapshot.height ||
		Get_Bytes_Per_Pixel( surfaceDesc.Format ) != snapshot.bytesPerPixel ||
		RadarOverlayBytesPerPixel( snapshot.formatCode ) !=
			snapshot.bytesPerPixel )
	{
		return FALSE;
	}

	int pitch = 0;
	void *bits = surface->Lock( &pitch );
	if( bits == nullptr )
		return FALSE;

	const unsigned unsignedPitch = pitch > 0 ?
		static_cast<unsigned>(pitch) : 0;
	const Bool pitchValid = pitch > 0 &&
		unsignedPitch >= snapshot.rowBytes &&
		(snapshot.height <= 1 ||
			unsignedPitch <= UINT_MAX / (snapshot.height - 1));

	if( pitchValid )
	{
		unsigned y;
		for( y = 0; y < snapshot.height; ++y )
		{
			unsigned char *destination = snapshot.output +
				y * snapshot.rowBytes;
			const unsigned char *source =
				static_cast<const unsigned char *>( bits ) + y * unsignedPitch;
			memcpy( destination, source, snapshot.rowBytes );
		}
	}

	/* A successful Lock is always paired with exactly one Unlock. */
	surface->Unlock();
	return pitchValid;
}

static Bool uploadPreparedRadarObjectOverlay( TextureClass *texture,
	const RadarObjectOverlaySnapshot &snapshot )
{
	if( texture == nullptr || snapshot.output == nullptr ||
		snapshot.width == 0 || snapshot.height == 0 ||
		snapshot.rowBytes == 0 )
	{
		return FALSE;
	}

	SurfaceClass *surface = texture->Get_Surface_Level();
	if( surface == nullptr )
		return FALSE;

	SurfaceClass::SurfaceDescription surfaceDesc;
	surface->Get_Description( surfaceDesc );
	unsigned surfaceFormatCode;
	Bool uploaded = FALSE;
	if( mapRadarOverlayFormat( surfaceDesc.Format, &surfaceFormatCode ) &&
		surfaceFormatCode == snapshot.formatCode &&
		surfaceDesc.Width == snapshot.width &&
		surfaceDesc.Height == snapshot.height &&
		Get_Bytes_Per_Pixel( surfaceDesc.Format ) == snapshot.bytesPerPixel &&
		RadarOverlayBytesPerPixel( snapshot.formatCode ) ==
			snapshot.bytesPerPixel )
	{
		int pitch = 0;
		void *bits = surface->Lock( &pitch );
		if( bits != nullptr )
		{
			const unsigned unsignedPitch = pitch > 0 ?
				static_cast<unsigned>(pitch) : 0;
			const Bool pitchValid = pitch > 0 &&
				unsignedPitch >= snapshot.rowBytes &&
				(snapshot.height <= 1 ||
					unsignedPitch <= UINT_MAX / (snapshot.height - 1));

			if( pitchValid )
			{
				unsigned y;
				for( y = 0; y < snapshot.height; ++y )
				{
					unsigned char *destination =
						static_cast<unsigned char *>( bits ) +
						y * unsignedPitch;
					const unsigned char *source = snapshot.output +
						y * snapshot.rowBytes;
					memcpy( destination, source, snapshot.rowBytes );
				}
				uploaded = TRUE;
			}

			/* Pair every non-null Lock result with exactly one Unlock. */
			surface->Unlock();
		}
	}

	REF_PTR_RELEASE( surface );
	if( uploaded )
		notifyRadarTextureChanged( texture );
	return uploaded;
}

static Bool captureRadarShroudOverlaySurface( SurfaceClass *surface,
	const SurfaceClass::SurfaceDescription &surfaceDesc,
	const RadarShroudOverlaySnapshot &snapshot )
{
	unsigned surfaceFormatCode;
	if( surface == nullptr || snapshot.output == nullptr ||
		snapshot.width == 0 || snapshot.height == 0 ||
		snapshot.rowBytes == 0 ||
		!mapRadarOverlayFormat( surfaceDesc.Format, &surfaceFormatCode ) ||
		surfaceFormatCode != snapshot.formatCode ||
		surfaceDesc.Width != snapshot.width ||
		surfaceDesc.Height != snapshot.height ||
		Get_Bytes_Per_Pixel( surfaceDesc.Format ) != snapshot.bytesPerPixel ||
		RadarOverlayBytesPerPixel( snapshot.formatCode ) !=
			snapshot.bytesPerPixel )
	{
		return FALSE;
	}

	int pitch = 0;
	void *bits = surface->Lock( &pitch );
	if( bits == nullptr )
		return FALSE;

	const unsigned unsignedPitch = pitch > 0 ?
		static_cast<unsigned>(pitch) : 0;
	const Bool pitchValid = pitch > 0 &&
		unsignedPitch >= snapshot.rowBytes &&
		(snapshot.height <= 1 ||
			unsignedPitch <= UINT_MAX / (snapshot.height - 1)) &&
		(snapshot.height <= 1 ||
			snapshot.rowBytes <= UINT_MAX / (snapshot.height - 1));

	if( pitchValid )
	{
		unsigned y;
		for( y = 0; y < snapshot.height; ++y )
		{
			unsigned char *destination = snapshot.output +
				y * snapshot.rowBytes;
			const unsigned char *source =
				static_cast<const unsigned char *>( bits ) +
				y * unsignedPitch;
			memcpy( destination, source, snapshot.rowBytes );
		}
	}

	/* A successful Lock is always paired with exactly one Unlock. */
	surface->Unlock();
	return pitchValid;
}

static Bool uploadRadarShroudOverlaySurface( SurfaceClass *surface,
	const RadarShroudOverlaySnapshot &snapshot )
{
	if( surface == nullptr || snapshot.output == nullptr ||
		snapshot.width == 0 || snapshot.height == 0 ||
		snapshot.rowBytes == 0 )
	{
		return FALSE;
	}

	SurfaceClass::SurfaceDescription surfaceDesc;
	surface->Get_Description( surfaceDesc );
	unsigned surfaceFormatCode;
	if( !mapRadarOverlayFormat( surfaceDesc.Format, &surfaceFormatCode ) ||
		surfaceFormatCode != snapshot.formatCode ||
		surfaceDesc.Width != snapshot.width ||
		surfaceDesc.Height != snapshot.height ||
		Get_Bytes_Per_Pixel( surfaceDesc.Format ) != snapshot.bytesPerPixel ||
		RadarOverlayBytesPerPixel( snapshot.formatCode ) !=
			snapshot.bytesPerPixel )
	{
		return FALSE;
	}

	int pitch = 0;
	void *bits = surface->Lock( &pitch );
	if( bits == nullptr )
		return FALSE;

	const unsigned unsignedPitch = pitch > 0 ?
		static_cast<unsigned>(pitch) : 0;
	const Bool pitchValid = pitch > 0 &&
		unsignedPitch >= snapshot.rowBytes &&
		(snapshot.height <= 1 ||
			unsignedPitch <= UINT_MAX / (snapshot.height - 1)) &&
		(snapshot.height <= 1 ||
			snapshot.rowBytes <= UINT_MAX / (snapshot.height - 1));
	if( pitchValid )
	{
		unsigned y;
		for( y = 0; y < snapshot.height; ++y )
		{
			unsigned char *destination =
				static_cast<unsigned char *>( bits ) + y * unsignedPitch;
			const unsigned char *source = snapshot.output +
				y * snapshot.rowBytes;
			memcpy( destination, source, snapshot.rowBytes );
		}
	}

	/* Pair every non-null Lock result with exactly one Unlock. */
	surface->Unlock();
	return pitchValid;
}

static Bool uploadPreparedRadarShroudOverlay( TextureClass *texture,
	const RadarShroudOverlaySnapshot &snapshot )
{
	if( texture == nullptr )
		return FALSE;

	SurfaceClass *surface = texture->Get_Surface_Level();
	if( surface == nullptr )
		return FALSE;

	const Bool uploaded = uploadRadarShroudOverlaySurface( surface, snapshot );
	REF_PTR_RELEASE( surface );
	if( uploaded )
		notifyRadarTextureChanged( texture );
	return uploaded;
}

static Bool replayRadarShroudOverlayCommands( TextureClass *texture,
	const RadarShroudOverlaySnapshot &snapshot )
{
	if( texture == nullptr || snapshot.commands == nullptr ||
		snapshot.commandCount == 0 )
	{
		return snapshot.commandCount == 0;
	}

	SurfaceClass *surface = texture->Get_Surface_Level();
	if( surface == nullptr )
		return FALSE;

	SurfaceClass::SurfaceDescription surfaceDesc;
	surface->Get_Description( surfaceDesc );
	unsigned surfaceFormatCode;
	const unsigned bytesPerPixel = Get_Bytes_Per_Pixel( surfaceDesc.Format );
	if( !mapRadarOverlayFormat( surfaceDesc.Format, &surfaceFormatCode ) ||
		surfaceFormatCode != snapshot.formatCode ||
		surfaceDesc.Width != snapshot.width ||
		surfaceDesc.Height != snapshot.height ||
		bytesPerPixel != snapshot.bytesPerPixel ||
		RadarOverlayBytesPerPixel( snapshot.formatCode ) != bytesPerPixel )
	{
		REF_PTR_RELEASE( surface );
		return FALSE;
	}

	int pitch = 0;
	void *bits = surface->Lock( &pitch );
	if( bits == nullptr )
	{
		REF_PTR_RELEASE( surface );
		return FALSE;
	}

	const unsigned unsignedPitch = pitch > 0 ?
		static_cast<unsigned>(pitch) : 0;
	const Bool pitchValid = pitch > 0 &&
		unsignedPitch >= snapshot.rowBytes &&
		(snapshot.height <= 1 ||
			unsignedPitch <= UINT_MAX / (snapshot.height - 1)) &&
		(snapshot.height <= 1 ||
			snapshot.rowBytes <= UINT_MAX / (snapshot.height - 1));
	if( pitchValid )
	{
		unsigned commandIndex;
		for( commandIndex = 0; commandIndex < snapshot.commandCount;
			++commandIndex )
		{
			const RadarShroudOverlayCommand &command =
				snapshot.commands[commandIndex];
			if( command.minX > command.maxX ||
				command.minY > command.maxY || command.maxX < 0 ||
				command.maxY < 0 || command.minX >=
					static_cast<Int>( snapshot.width ) ||
				command.minY >= static_cast<Int>( snapshot.height ) )
			{
				continue;
			}

			const unsigned xBegin = command.minX < 0 ? 0u :
				static_cast<unsigned>( command.minX );
			const unsigned yBegin = command.minY < 0 ? 0u :
				static_cast<unsigned>( command.minY );
			const unsigned xEnd = command.maxX >=
				static_cast<Int>( snapshot.width ) ? snapshot.width - 1 :
				static_cast<unsigned>( command.maxX );
			const unsigned yEnd = command.maxY >=
				static_cast<Int>( snapshot.height ) ? snapshot.height - 1 :
				static_cast<unsigned>( command.maxY );
			unsigned y;
			for( y = yBegin; y <= yEnd; ++y )
			{
				unsigned x;
				for( x = xBegin; x <= xEnd; ++x )
					surface->Draw_Pixel( static_cast<Int>( x ),
						static_cast<Int>( y ), command.packedColor,
						bytesPerPixel, bits, pitch );
			}
		}
	}

	surface->Unlock();
	REF_PTR_RELEASE( surface );
	if( pitchValid )
		notifyRadarTextureChanged( texture );
	return pitchValid;
}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
#if defined(_WIN64)
Bool W3DRadar::prepareObjectOverlay(SurfaceClass *surface, RadarObjectOverlayBatch &batch,
	const char **rowDispatch)
{
	SurfaceClass::SurfaceDescription desc;
	surface->Get_Description(desc);
	unsigned format, objects, locals;
	const unsigned char *pixels = nullptr;
	size_t pitch, bytes;
	if (desc.Width != RADAR_CELL_WIDTH || desc.Height != RADAR_CELL_HEIGHT ||
		!mapRadarOverlayFormat(desc.Format, &format) ||
		Get_Bytes_Per_Pixel(desc.Format) != RadarOverlayBytesPerPixel(format) ||
		!m_overlayTexture->Get_Native_Subresource_Data(0, 0, &pixels, &pitch, &bytes) ||
		pitch != desc.Width * RadarOverlayBytesPerPixel(format) || bytes != pitch * desc.Height ||
		!countRadarObjectOverlayList(m_objectList, &objects) ||
		!countRadarObjectOverlayList(m_localObjectList, &locals) ||
		locals > UINT_MAX - objects ||
		!batch.initialize(desc.Width, desc.Height, format, objects + locals))
		return FALSE;

	// The zeroed tight image replaces Clear. Always resolve visibility,
	// color, stealth and the observed player in the original list order.
	const bool parallel = objects + locals >= MIN_PARALLEL_OBJECT_COMMANDS;
	if ((parallel || m_objectList) && !captureObjectOverlayList(m_objectList,
			rts::getObservedOrLocalPlayer(), batch, desc.Format))
		return FALSE;
	if ((parallel || m_localObjectList) && !captureObjectOverlayList(m_localObjectList,
			rts::getObservedOrLocalPlayer(), batch, desc.Format))
		return FALSE;
	return PackPreparedRadarObjectRows(batch, parallel, useRadarOwnerRows(), rowDispatch);
}
#endif

void W3DRadar::updateObjectTexture(TextureClass *texture, Bool duringDraw)
{
	ASSERT_GAME_THREAD("W3DRadar::updateObjectTexture radar preparation");

#if defined(_WIN64)
	RadarTiming timing(duringDraw);
#else
	(void)duringDraw;
#endif
	SurfaceClass *surface = texture->Get_Surface_Level();
#if defined(_WIN64)
	if (!surface)
	{
		if (timing.sample) timing.sample->path = "unavailable";
		return;
	}
	// Explicit observer refreshes outside draw retain their original upload
	// and completion boundaries. Keep the producer draw boundary even when
	// an identical overlay needs no texture write or owner-thread drain.
	if (duringDraw && useRadarSurface() && texture == m_overlayTexture &&
		m_textureWidth == RADAR_CELL_WIDTH && m_textureHeight == RADAR_CELL_HEIGHT)
	{
		if (rts::render::FlushGameSortedTriangles() != rts::render::RENDER_RESULT_OK)
		{
			if (timing.sample) timing.sample->path = "barrier_failed";
			REF_PTR_RELEASE(surface);
			return;
		}
		if (timing.sample) timing.sample->path = "fallback";
		RadarObjectOverlayBatch image;
		if (prepareObjectOverlay(surface, image, timing.sample ? &timing.sample->rowDispatch : nullptr))
		{
			if (timing.sample)
			{
				timing.sample->commands = image.commandCount();
				timing.sample->commandCapacity = image.commandCapacity();
				timing.sample->writeBegin = radarQpc();
			}
			const RadarOverlayPublication result = PublishRadarOverlayImage(*texture, *surface, image);
			if (result != RADAR_OVERLAY_FALLBACK)
			{
				if (timing.sample)
				{
					timing.sample->writeEnd = radarQpc();
					timing.sample->path = result == RADAR_OVERLAY_PUBLISHED ? "publish" :
						result == RADAR_OVERLAY_UNCHANGED ? "equal" : "failed";
				}
				REF_PTR_RELEASE(surface);
				if (result == RADAR_OVERLAY_PUBLISHED) notifyRadarTextureChanged(texture);
				return;
			}
		}
	}
	if (timing.sample) timing.sample->writeBegin = radarQpc();
#endif
	// Legacy path. Record the clear separately from subsequent list uploads.
	surface->Clear();
#if defined(_WIN64)
	if (timing.sample) timing.sample->writeEnd = radarQpc();
#endif
	REF_PTR_RELEASE(surface);
	notifyRadarTextureChanged( texture );

	RadarObjectOverlayBatch batch;
	Bool prepared = FALSE;
	unsigned objectCount = 0;
	unsigned localObjectCount = 0;
	unsigned commandCapacity = 0;

	if( countRadarObjectOverlayList( m_objectList, &objectCount ) &&
		countRadarObjectOverlayList( m_localObjectList, &localObjectCount ) &&
		localObjectCount <= UINT_MAX - objectCount )
	{
		commandCapacity = objectCount + localObjectCount;
		if( commandCapacity == 0 )
			return;
		/* Below this point four direct pixels per node are cheaper than a
		 * complete surface upload plus worker admission and synchronization. */
		if( commandCapacity < MIN_PARALLEL_OBJECT_COMMANDS )
		{
			renderObjectList( m_objectList, texture );
			renderObjectList( m_localObjectList, texture );
			notifyRadarTextureChanged( texture );
			return;
		}
		surface = texture->Get_Surface_Level();
		if( surface != nullptr )
		{
			SurfaceClass::SurfaceDescription surfaceDesc;
			surface->Get_Description( surfaceDesc );
			unsigned formatCode = RADAR_OVERLAY_FORMAT_UNKNOWN;
			Bool captured = FALSE;

			if( surfaceDesc.Width == static_cast<unsigned>(m_textureWidth) &&
				surfaceDesc.Height == static_cast<unsigned>(m_textureHeight) &&
				mapRadarOverlayFormat( surfaceDesc.Format, &formatCode ) &&
				batch.initialize( static_cast<unsigned>(m_textureWidth),
					static_cast<unsigned>(m_textureHeight), formatCode,
					commandCapacity ) )
			{
				captured = captureRadarObjectOverlaySurface( surface,
					surfaceDesc, batch.snapshot() );
			}
			REF_PTR_RELEASE( surface );

			if( captured )
			{
				Player *player = rts::getObservedOrLocalPlayer();
				if( captureObjectOverlayList( m_objectList, player, batch,
						surfaceDesc.Format ) )
				{
					player = rts::getObservedOrLocalPlayer();
					if( captureObjectOverlayList( m_localObjectList, player,
						batch, surfaceDesc.Format ) )
					{
						if( batch.commandCount() == 0 )
							return;
						RadarTerrainPrepareService &prepareService =
							GetRadarTerrainPrepareService();
						RadarOverlayPrepareLease lease( prepareService, 2 );
						if( RunRadarObjectOverlayBatch( batch, lease ) &&
							uploadPreparedRadarObjectOverlay( texture,
							batch.snapshot() ) )
						{
							prepared = TRUE;
						}
					}
				}
			}
		}
	}

	if( prepared )
		return;

	// Keep the complete owner-only reference path after the one clear above.
	renderObjectList( m_objectList, texture );
	renderObjectList( m_localObjectList, texture );
	notifyRadarTextureChanged( texture );
}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
Bool W3DRadar::canRenderObject( const RadarObject *rObj, const Player *localPlayer )
{
	if (rObj->isTemporarilyHidden())
	{
		return false;
	}

	const Int playerIndex = localPlayer->getPlayerIndex();
	const Object *obj = rObj->friend_getObject();

	//
	// check for shrouded status
	// if object is fogged or shrouded, don't render it
	//
	if (obj->getShroudedStatus(playerIndex) > OBJECTSHROUD_PARTIAL_CLEAR)
	{
		return false;
	}

	//
	// objects with a local only unit priority will only appear on the radar if they
	// are controlled by the local player, or if the local player is an observer (cause
	// they are godlike and can see everything)
	//
	if (obj->getRadarPriority() == RADAR_PRIORITY_LOCAL_UNIT_ONLY &&
		obj->getControllingPlayer() != localPlayer &&
		localPlayer->isPlayerActive() )
	{
		return false;
	}

	//
	// ML-- What the heck is this? local-only and neutral-observer-viewed units are stealthy?? Since when?
	// Now it twinkles for any stealthed object, whether locally controlled or neutral-observer-viewed
	//
	if (TheControlBar->getCurrentlyViewedPlayerRelationship(obj->getTeam()) == ENEMIES &&
		obj->testStatus( OBJECT_STATUS_STEALTHED ) &&
		!obj->testStatus( OBJECT_STATUS_DETECTED ) &&
		!obj->testStatus( OBJECT_STATUS_DISGUISED ) )
	{
		return false;
	}

	return true;
}

Bool W3DRadar::captureObjectOverlayList( const RadarObject *listHead,
	const Player *localPlayer, RadarObjectOverlayBatch &batch,
	WW3DFormat surfaceFormat )
{
	if( listHead == nullptr )
		return TRUE;
	if( localPlayer == nullptr )
		return FALSE;

	for( const RadarObject *rObj = listHead; rObj;
		rObj = rObj->friend_getNext() )
	{
		if( !canRenderObject( rObj, localPlayer ) )
			continue;

		const Object *obj = rObj->friend_getObject();
		const Coord3D *pos = obj->getPosition();
		ICoord2D radarPoint;
		radarPoint.x = pos->x / (m_mapExtent.width() / RADAR_CELL_WIDTH);
		radarPoint.y = pos->y / (m_mapExtent.height() / RADAR_CELL_HEIGHT);

		Color argbColor = rObj->getColor();
		if( obj->testStatus( OBJECT_STATUS_STEALTHED ) )
		{
			UnsignedByte r, g, b, a;
			GameGetColorComponents( argbColor, &r, &g, &b, &a );

			const UnsignedInt framesForTransition = LOGICFRAMES_PER_SECOND;
			const UnsignedByte minAlpha = 32;

			Real alphaScale = INT_TO_REAL(
				TheGameLogic->getFrame() % framesForTransition ) /
				(framesForTransition / 2.0f);
			if( alphaScale > 0.0f )
				a = REAL_TO_UNSIGNEDBYTE(
					((alphaScale - 1.0f) * (255.0f - minAlpha)) + minAlpha );
			else
				a = REAL_TO_UNSIGNEDBYTE(
					(alphaScale * (255.0f - minAlpha)) + minAlpha );
			argbColor = GameMakeColor( r, g, b, a );
		}

		const unsigned int pixelColor =
			ARGB_Color_To_WW3D_Color( surfaceFormat, argbColor );
		if( !batch.append( radarPoint.x, radarPoint.y, pixelColor ) )
			return FALSE;
	}

	return TRUE;
}

//-------------------------------------------------------------------------------------------------
/** Render an object list into the texture passed in */
//-------------------------------------------------------------------------------------------------
void W3DRadar::renderObjectList( const RadarObject *listHead, TextureClass *texture )
{

	// sanity
	if( listHead == nullptr || texture == nullptr )
		return;

	// get surface for texture to render into
	SurfaceClass *surface = texture->Get_Surface_Level();

	// loop through all objects and draw
	ICoord2D radarPoint;

	Player *player = rts::getObservedOrLocalPlayer();

	SurfaceClass::SurfaceDescription surfaceDesc;
	surface->Get_Description(surfaceDesc);
	int pitch;
	void *pBits = surface->Lock(&pitch);
	const unsigned int bytesPerPixel = Get_Bytes_Per_Pixel(surfaceDesc.Format);

	for( const RadarObject *rObj = listHead; rObj; rObj = rObj->friend_getNext() )
	{
		if (!canRenderObject(rObj, player))
			continue;

		// get object position
		const Object *obj = rObj->friend_getObject();
		const Coord3D *pos = obj->getPosition();

		// compute object position as a radar blip
		radarPoint.x = pos->x / (m_mapExtent.width() / RADAR_CELL_WIDTH);
		radarPoint.y = pos->y / (m_mapExtent.height() / RADAR_CELL_HEIGHT);

		// get the color we're going to draw in
		Color argbColor = rObj->getColor();

		// adjust the alpha for stealth units so they "fade/blink" on the radar for the controller
		// if( obj->getRadarPriority() == RADAR_PRIORITY_LOCAL_UNIT_ONLY )
		// ML-- What the heck is this? local-only and neutral-observer-viewed units are stealthy?? Since when?
		// Now it twinkles for any stealthed object, whether locally controlled or neutral-observer-viewed
		if( obj->testStatus( OBJECT_STATUS_STEALTHED ) )
		{
			UnsignedByte r, g, b, a;
			GameGetColorComponents( argbColor, &r, &g, &b, &a );

			const UnsignedInt framesForTransition = LOGICFRAMES_PER_SECOND;
			const UnsignedByte minAlpha = 32;

			Real alphaScale = INT_TO_REAL(TheGameLogic->getFrame() % framesForTransition) / (framesForTransition / 2.0f);
			if( alphaScale > 0.0f )
				a = REAL_TO_UNSIGNEDBYTE( ((alphaScale - 1.0f) * (255.0f - minAlpha)) + minAlpha );
			else
				a = REAL_TO_UNSIGNEDBYTE( (alphaScale * (255.0f - minAlpha)) + minAlpha );
			argbColor = GameMakeColor( r, g, b, a );

		}

		const unsigned int pixelColor = ARGB_Color_To_WW3D_Color(surfaceDesc.Format, argbColor);

		// draw the blip, but make sure the points are legal
		if( legalRadarPoint( radarPoint.x, radarPoint.y ) )
			surface->Draw_Pixel( radarPoint.x, radarPoint.y, pixelColor, bytesPerPixel, pBits, pitch );

		radarPoint.y++;
		if( legalRadarPoint( radarPoint.x, radarPoint.y ) )
			surface->Draw_Pixel( radarPoint.x, radarPoint.y, pixelColor, bytesPerPixel, pBits, pitch );

		radarPoint.x++;
		if( legalRadarPoint( radarPoint.x, radarPoint.y ) )
			surface->Draw_Pixel( radarPoint.x, radarPoint.y, pixelColor, bytesPerPixel, pBits, pitch );

		radarPoint.y--;
		if( legalRadarPoint( radarPoint.x, radarPoint.y ) )
			surface->Draw_Pixel( radarPoint.x, radarPoint.y, pixelColor, bytesPerPixel, pBits, pitch );

	}

	surface->Unlock();
	REF_PTR_RELEASE(surface);

}

//-------------------------------------------------------------------------------------------------
/** Shade the color passed in using the height parameter to lighten and darken it.  Colors
	* will be interpolated using the value "height" across the range from loZ to hiZ.  The
	* midZ is the "middle" point, height values above it will be lightened, while
	* lower ones are darkened. */
//-------------------------------------------------------------------------------------------------
void W3DRadar::interpolateColorForHeight( RGBColor *color,
																					Real height,
																					Real hiZ,
																					Real midZ,
																					Real loZ )
{
	const Real howBright = 0.95f;  // bigger is brighter (0.0 to 1.0)
	const Real howDark   = 0.60f;  // bigger is darker (0.0 to 1.0)

	// sanity on map height (flat maps bomb)
	if (hiZ == midZ)
		hiZ = midZ+0.1f;
	if (midZ == loZ)
		loZ = midZ-0.1f;
	if (hiZ == loZ)
		hiZ = loZ+0.2f;

	Real t;
	RGBColor colorTarget;

	// if "over" the middle height, interpolate lighter
	if( height >= midZ )
	{

		// how far are we from the middleZ towards the hi Z
		t = (height - midZ) / (hiZ - midZ);

		// compute what our "lightest" color possible we want to use is
		colorTarget.red = color->red + (1.0f - color->red) * howBright;
		colorTarget.green = color->green + (1.0f - color->green) * howBright;
		colorTarget.blue = color->blue + (1.0f - color->blue) * howBright;

	}
	else  // interpolate darker
	{

		// how far are we from the middleZ towards the low Z
		t = (midZ - height) / (midZ - loZ);

		// compute what the "darkest" color possible we want to use is
		colorTarget.red = color->red + (0.0f - color->red) * howDark;
		colorTarget.green = color->green + (0.0f - color->green) * howDark;
		colorTarget.blue = color->blue + (0.0f - color->blue) * howDark;

	}

	// interpolate toward the target color
	color->red = color->red + (colorTarget.red - color->red) * t;
	color->green = color->green + (colorTarget.green - color->green) * t;
	color->blue = color->blue + (colorTarget.blue - color->blue) * t;

	// keep the color real
	if( color->red < 0.0f )
		color->red = 0.0f;
	if( color->red > 1.0f )
		color->red = 1.0f;
	if( color->green < 0.0f )
		color->green = 0.0f;
	if( color->green > 1.0f )
		color->green = 1.0f;
	if( color->blue < 0.0f )
		color->blue = 0.0f;
	if( color->blue > 1.0f )
		color->blue = 1.0f;

}

///////////////////////////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS /////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
W3DRadar::W3DRadar()
{

	m_terrainTextureFormat = WW3D_FORMAT_UNKNOWN;
	m_terrainImage = nullptr;
	m_terrainTexture = nullptr;

	m_overlayTextureFormat = WW3D_FORMAT_UNKNOWN;
	m_overlayImage = nullptr;
	m_overlayTexture = nullptr;

	m_shroudTextureFormat = WW3D_FORMAT_UNKNOWN;
	m_shroudImage = nullptr;
	m_shroudTexture = nullptr;
	m_shroudSurface = nullptr;
	m_shroudSurfaceBits = nullptr;
	m_shroudSurfacePitch = 0;
	m_shroudSurfaceFormat = WW3D_FORMAT_UNKNOWN;
	m_shroudSurfacePixelSize = 0;
	m_shroudBatchActive = FALSE;
	m_shroudBatchFallback = FALSE;
	m_shroudBatchFolded = FALSE;
	m_shroudBatchPendingCommit = FALSE;

	m_textureWidth = RADAR_CELL_WIDTH;
	m_textureHeight = RADAR_CELL_HEIGHT;

	m_reconstructViewBox = TRUE;

	for( Int i = 0; i < 4; i++ )
	{
		m_viewBox[ i ].zero();
	}

}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
W3DRadar::~W3DRadar()
{
#if defined(_WIN64)
	writeRadarSamples();
#endif

	// delete resources used for the W3D radar
	deleteResources();

}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
void W3DRadar::xfer( Xfer *xfer )
{
	Radar::xfer(xfer);
}

//-------------------------------------------------------------------------------------------------
/** Radar initialization */
//-------------------------------------------------------------------------------------------------
void W3DRadar::init()
{
	ICoord2D size;
	Region2D uv;

	// extending functionality
	Radar::init();

	// gather specific texture format information
	initializeTextureFormats();

	// allocate our terrain texture
	// poolify
	m_terrainTexture = MSGNEW("TextureClass") TextureClass( m_textureWidth, m_textureHeight,
																			 m_terrainTextureFormat, MIP_LEVELS_1 );
	DEBUG_ASSERTCRASH( m_terrainTexture, ("W3DRadar: Unable to allocate terrain texture") );

	// allocate our overlay texture
	m_overlayTexture = MSGNEW("TextureClass") TextureClass( m_textureWidth, m_textureHeight,
																			 m_overlayTextureFormat, MIP_LEVELS_1 );
	DEBUG_ASSERTCRASH( m_overlayTexture, ("W3DRadar: Unable to allocate overlay texture") );

	// set filter type for the overlay texture, try it and see if you like it, I don't ;)
//	m_overlayTexture->Set_Min_Filter( TextureFilterClass::FILTER_TYPE_NONE );
//	m_overlayTexture->Set_Mag_Filter( TextureFilterClass::FILTER_TYPE_NONE );

	// allocate our shroud texture
	m_shroudTexture = MSGNEW("TextureClass") TextureClass( m_textureWidth, m_textureHeight,
																			 m_shroudTextureFormat, MIP_LEVELS_1 );
	DEBUG_ASSERTCRASH( m_shroudTexture, ("W3DRadar: Unable to allocate shroud texture") );
	m_shroudTexture->Get_Filter().Set_Min_Filter( TextureFilterClass::FILTER_TYPE_DEFAULT );
	m_shroudTexture->Get_Filter().Set_Mag_Filter( TextureFilterClass::FILTER_TYPE_DEFAULT );

	//
	// create images used for rendering and set them up with the textures
	//

	//
	// the terrain image, note the UV coords change it from (0,0) in the upper left
	// to (0,0) in the lower left cause that's how we are initially oriented in the
	// world (positive X to the right and positive Y up)
	//
	m_terrainImage = newInstance(Image);
	uv.lo.x = 0.0f;
	uv.lo.y = 1.0f;
	uv.hi.x = 1.0f;
	uv.hi.y = 0.0f;
	m_terrainImage->setStatus( IMAGE_STATUS_RAW_TEXTURE );
	m_terrainImage->setRawTextureData( m_terrainTexture );
	m_terrainImage->setUV( &uv );
	m_terrainImage->setTextureWidth( m_textureWidth );
	m_terrainImage->setTextureHeight( m_textureHeight );
	size.x = m_textureWidth;
	size.y = m_textureHeight;
	m_terrainImage->setImageSize( &size );

	// the overlay image
	m_overlayImage = newInstance(Image);
	uv.lo.x = 0.0f;
	uv.lo.y = 1.0f;
	uv.hi.x = 1.0f;
	uv.hi.y = 0.0f;
	m_overlayImage->setStatus( IMAGE_STATUS_RAW_TEXTURE );
	m_overlayImage->setRawTextureData( m_overlayTexture );
	m_overlayImage->setUV( &uv );
	m_overlayImage->setTextureWidth( m_textureWidth );
	m_overlayImage->setTextureHeight( m_textureHeight );
	size.x = m_textureWidth;
	size.y = m_textureHeight;
	m_overlayImage->setImageSize( &size );

	// the shroud image
	m_shroudImage = newInstance(Image);
	uv.lo.x = 0.0f;
	uv.lo.y = 1.0f;
	uv.hi.x = 1.0f;
	uv.hi.y = 0.0f;
	m_shroudImage->setStatus( IMAGE_STATUS_RAW_TEXTURE );
	m_shroudImage->setRawTextureData( m_shroudTexture );
	m_shroudImage->setUV( &uv );
	m_shroudImage->setTextureWidth( m_textureWidth );
	m_shroudImage->setTextureHeight( m_textureHeight );
	size.x = m_textureWidth;
	size.y = m_textureHeight;
	m_shroudImage->setImageSize( &size );

}

//-------------------------------------------------------------------------------------------------
/** Reset the radar to the initial empty state ready for new data */
//-------------------------------------------------------------------------------------------------
void W3DRadar::reset()
{
#if defined(_WIN64)
	rts::RadarShroudUpdate::flush(this);
#endif
	if( m_shroudBatchActive || m_shroudSurface != nullptr )
		endSetShroudLevel();
	/* Reset clears the target texture below, so no deferred image may survive. */
	m_shroudOverlayBatch.reset();
	m_shroudBatchPendingCommit = FALSE;
	m_shroudBatchFolded = FALSE;

	// extending functionality, call base class
	Radar::reset();

	// clear our texture data, but do not delete the resources
	SurfaceClass *surface;

	surface = m_terrainTexture->Get_Surface_Level();
	if( surface )
	{
		surface->Clear();
		REF_PTR_RELEASE(surface);
		notifyRadarTextureChanged( m_terrainTexture );
	}

	surface = m_overlayTexture->Get_Surface_Level();
	if( surface )
	{
		surface->Clear();
		REF_PTR_RELEASE(surface);
		notifyRadarTextureChanged( m_overlayTexture );
	}

	// don't call Clear(); that wips to transparent. do this instead.
	//gs Dude, it's called CLEARshroud.  It needs to clear the shroud.
	clearShroud();

}

//-------------------------------------------------------------------------------------------------
/** Update */
//-------------------------------------------------------------------------------------------------
void W3DRadar::update()
{

	// extend base class
	Radar::update();

}

//-------------------------------------------------------------------------------------------------
/** Reset the radar for the new map data being given to it */
//-------------------------------------------------------------------------------------------------
void W3DRadar::newMap( TerrainLogic *terrain )
{

	//
	// extending functionality, call the base class ... this will cause a reset of the
	// system which will clear out our textures but not free them
	//
	Radar::newMap( terrain );

	// sanity
	if( terrain == nullptr )
		return;

	// build terrain texture
	buildTerrainTexture( terrain );

}

// Map the owner-visible surface enum explicitly.  The radar kernel has its
// own neutral format codes; relying on matching enum ordinals would make a
// future WW3DFormat insertion silently change the bytes written by workers.
static Bool mapRadarTerrainFormat( WW3DFormat surfaceFormat,
	unsigned *kernelFormat )
{
	if( kernelFormat == nullptr )
		return FALSE;

	switch( surfaceFormat )
	{
	case WW3D_FORMAT_R8G8B8:
		*kernelFormat = RADAR_TERRAIN_FORMAT_R8G8B8;
		return TRUE;
	case WW3D_FORMAT_X8R8G8B8:
		*kernelFormat = RADAR_TERRAIN_FORMAT_X8R8G8B8;
		return TRUE;
	case WW3D_FORMAT_R5G6B5:
		*kernelFormat = RADAR_TERRAIN_FORMAT_R5G6B5;
		return TRUE;
	case WW3D_FORMAT_X1R5G5B5:
		*kernelFormat = RADAR_TERRAIN_FORMAT_X1R5G5B5;
		return TRUE;
	default:
		*kernelFormat = RADAR_TERRAIN_FORMAT_UNKNOWN;
		return FALSE;
	}
}

// A staged upload is an owner-only operation.  Locking, pitch validation,
// copying, and unlocking are kept together so a rejected pitch cannot expose
// partially prepared rows or leave a successful lock held.
static Bool uploadPreparedRadarTerrain( SurfaceClass *surface,
	const RadarTerrainSnapshot &snapshot, const unsigned char *output )
{
	if( surface == nullptr || output == nullptr || snapshot.width == 0 ||
		snapshot.height == 0 || snapshot.rowBytes == 0 )
	{
		return FALSE;
	}

	int pitch = 0;
	void *bits = surface->Lock( &pitch );
	if( bits == nullptr )
		return FALSE;

	const unsigned unsignedPitch = pitch > 0 ? static_cast<unsigned>(pitch) : 0;
	const Bool pitchValid = pitch > 0 &&
		unsignedPitch >= snapshot.rowBytes &&
		(snapshot.height <= 1 ||
			unsignedPitch <= UINT_MAX / (snapshot.height - 1));

	if( pitchValid )
	{
		unsigned y;
		for( y = 0; y < snapshot.height; ++y )
		{
			unsigned char *destination = static_cast<unsigned char *>(bits) +
				y * unsignedPitch;
			const unsigned char *source = output + y * snapshot.rowBytes;
			memcpy( destination, source, snapshot.rowBytes );
		}
	}

	// Every non-null Lock result is paired with exactly one Unlock, including
	// invalid/negative pitches.  A rejected pitch falls through to legacy code.
	surface->Unlock();
	return pitchValid;
}

class RadarTerrainLeaseGuard
{
public:
	RadarTerrainLeaseGuard( RadarTerrainPrepareService &service,
		unsigned consumerId )
		: m_service( &service ), m_consumerId( consumerId ), m_active( FALSE )
	{
	}

	~RadarTerrainLeaseGuard()
	{
		release();
	}

	Bool acquire()
	{
		if( !m_active )
			m_active = m_service->tryAcquire( m_consumerId ) ? TRUE : FALSE;
		return m_active;
	}

	Bool isActive() const
	{
		return m_active;
	}

	void release()
	{
		if( m_active )
		{
			m_service->release( m_consumerId );
			m_active = FALSE;
		}
	}

private:
	RadarTerrainLeaseGuard( const RadarTerrainLeaseGuard & );
	RadarTerrainLeaseGuard &operator=( const RadarTerrainLeaseGuard & );

	RadarTerrainPrepareService *m_service;
	unsigned m_consumerId;
	Bool m_active;
};

// ------------------------------------------------------------------------------------------------
// Copy all live terrain/radar inputs needed by the neutral raster kernel.
// This remains on the owner thread; the resulting batch contains no engine
// pointers and is complete before any future worker task is admitted.
// ------------------------------------------------------------------------------------------------
Bool W3DRadar::captureTerrainBatch( TerrainLogic *terrain,
	RadarTerrainBatch *batch, const RGBColor &waterColor )
{
	if( terrain == nullptr || batch == nullptr )
		return FALSE;

	const RadarTerrainBatch &validatedBatch = *batch;
	if( !RadarTerrainBatchCapturePreflight( validatedBatch,
		static_cast<unsigned>(m_textureWidth),
		static_cast<unsigned>(m_textureHeight), m_xSample, m_ySample ) ||
		validatedBatch.snapshot().width != RADAR_CELL_WIDTH ||
		validatedBatch.snapshot().height != RADAR_CELL_HEIGHT )
	{
		return FALSE;
	}

	RadarTerrainSnapshot &snapshot = batch->mutableSnapshot();
	RadarTerrainCellInput *cells = batch->mutableCells();
	const unsigned width = snapshot.width;
	const unsigned height = snapshot.height;
	unsigned y;

	snapshot.terrainAverageZ = getTerrainAverageZ();
	snapshot.mapHighZ = m_mapExtent.hi.z;
	snapshot.mapLowZ = m_mapExtent.lo.z;
	snapshot.waterColor.red = waterColor.red;
	snapshot.waterColor.green = waterColor.green;
	snapshot.waterColor.blue = waterColor.blue;

	for( y = 0; y < height; ++y )
	{
		unsigned x;
		for( x = 0; x < width; ++x )
		{
			RadarTerrainCellInput &cell = cells[y * width + x];
			ICoord2D radarPoint;
			Coord3D worldPoint;
			Coord3D groundPoint;
			Bridge *bridge;
			Bool workingBridge = FALSE;

			/* Every field is initialized, including values unused by this branch. */
			memset( &cell, 0, sizeof( cell ) );

			radarPoint.x = x;
			radarPoint.y = y;
			if( !radarToWorld2D( &radarPoint, &worldPoint ) )
				return FALSE;

			cell.worldX = worldPoint.x;
			cell.worldY = worldPoint.y;

			/* Preserve the legacy center bridge lookup and body-state test first. */
			bridge = TheTerrainLogic->findBridgeAt( &worldPoint );
			if( bridge != nullptr )
			{
				Object *obj = TheGameLogic->findObjectByID(
					bridge->peekBridgeInfo()->bridgeObjectID );

				if( obj != nullptr )
				{
					BodyModuleInterface *body = obj->getBodyModule();
					if( body != nullptr && body->getDamageState() != BODY_RUBBLE )
						workingBridge = TRUE;
				}
			}
			cell.workingBridge = workingBridge ? 1 : 0;

			/* Bridge wins over water, just as in the legacy owner loop. */
			if( !workingBridge )
			{
				Real waterZ = 0.0f;
				if( terrain->isUnderwater( worldPoint.x, worldPoint.y, &waterZ ) )
				{
					cell.centerUnderwater = 1;
					cell.centerWaterSurfaceZ = waterZ;
				}
			}

			/* radarToWorld supplies ground z through TheTerrainLogic. */
			if( !radarToWorld( &radarPoint, &groundPoint ) )
				return FALSE;
			cell.groundZ = groundPoint.z;

			/* Preserve the neighbor overload and its terrain-z output. */
			{
				Real underwaterZ = 0.0f;
				if( terrain->isUnderwater( worldPoint.x, worldPoint.y,
					nullptr, &underwaterZ ) )
				{
					cell.neighborUnderwater = 1;
					cell.neighborWaterBottomZ = underwaterZ;
				}
			}

			/*
			 * The visual implementation normally writes all three values.  Start
			 * from the same zero value used by the height-map implementation when
			 * a visual has no backing map, and retain the resulting scalar color.
			 */
			{
				RGBColor terrainColor;
				terrainColor.red = 0.0f;
				terrainColor.green = 0.0f;
				terrainColor.blue = 0.0f;
				TheTerrainVisual->getTerrainColorAt( groundPoint.x, groundPoint.y,
					&terrainColor );
				cell.terrainColor.red = terrainColor.red;
				cell.terrainColor.green = terrainColor.green;
				cell.terrainColor.blue = terrainColor.blue;
			}

			if( workingBridge )
			{
				AsciiString bridgeTName = bridge->getBridgeTemplateName();
				TerrainRoadType *bridgeTemplate = TheTerrainRoads->findBridge( bridgeTName );

				DEBUG_ASSERTCRASH( bridgeTemplate,
					("W3DRadar::buildTerrainTexture - Can't find bridge template for '%s'",
					bridgeTName.str()) );

				if( bridgeTemplate != nullptr )
				{
					RGBColor bridgeColor = bridgeTemplate->getRadarColor();
					cell.bridgeColor.red = bridgeColor.red;
					cell.bridgeColor.green = bridgeColor.green;
					cell.bridgeColor.blue = bridgeColor.blue;
				}
				else
				{
					RGBColor white;
					white.setFromInt( 0xffffffff );
					cell.bridgeColor.red = white.red;
					cell.bridgeColor.green = white.green;
					cell.bridgeColor.blue = white.blue;
				}

				/* Keep the legacy left-to-right four-corner expression order. */
				cell.bridgeHeight = (bridge->peekBridgeInfo()->fromLeft.z +
					bridge->peekBridgeInfo()->fromRight.z +
					bridge->peekBridgeInfo()->toLeft.z +
					bridge->peekBridgeInfo()->toRight.z) / 4.0f;
			}
		}
	}

	batch->markComplete();
	return TRUE;
}

// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
void W3DRadar::buildTerrainTexture( TerrainLogic *terrain )
{
	SurfaceClass *surface;
	RGBColor waterColor;

	// we will want to reconstruct our new view box now
	m_reconstructViewBox = TRUE;

	// setup our water color
	waterColor.red = TheWaterTransparency->m_radarColor.red;
	waterColor.green = TheWaterTransparency->m_radarColor.green;
	waterColor.blue = TheWaterTransparency->m_radarColor.blue;

	// get the terrain surface to draw in
	surface = m_terrainTexture->Get_Surface_Level();
	DEBUG_ASSERTCRASH( surface, ("W3DRadar: Can't get surface for terrain texture") );

	// build the terrain
	RGBColor sampleColor;
	RGBColor color;
	Int i, j, samples;
	Int x, y;
	ICoord2D radarPoint;
	Coord3D worldPoint;
	Bridge *bridge;

	SurfaceClass::SurfaceDescription surfaceDesc;
	surface->Get_Description(surfaceDesc);

	/*
	 * Stage the complete owner snapshot before locking the renderer surface.  A
	 * failed allocation, capture, or kernel validation deliberately falls
	 * through to the unchanged allocation-free owner loop below.
	 */
	RadarTerrainBatch batch;
	ASSERT_GAME_THREAD("W3DRadar::buildTerrainTexture radar preparation");
	RadarTerrainPrepareService &prepareService =
		GetRadarTerrainPrepareService();
	RadarTerrainLeaseGuard radarLease( prepareService, 1 );
	unsigned formatCode = RADAR_TERRAIN_FORMAT_UNKNOWN;
	if( surfaceDesc.Width == static_cast<unsigned>(m_textureWidth) &&
		surfaceDesc.Height == static_cast<unsigned>(m_textureHeight) &&
		mapRadarTerrainFormat( surfaceDesc.Format, &formatCode ) &&
		batch.initialize( static_cast<unsigned>(m_textureWidth),
			static_cast<unsigned>(m_textureHeight), formatCode ) &&
		captureTerrainBatch( terrain, &batch, waterColor ) &&
		batch.isComplete() )
	{
		RadarTerrainSnapshot &preparedSnapshot = batch.mutableSnapshot();
		bool prepared = false;
		radarLease.acquire();
		if( radarLease.isActive() )
		{
			prepared = prepareService.runRows( &preparedSnapshot,
				batch.output(), 0, preparedSnapshot.height, 0 );
		}
		else
		{
			/* The service is intentionally serial until display lifecycle init. */
			prepared = ShadeRadarRows( preparedSnapshot, batch.output(), 0,
				preparedSnapshot.height );
		}

		if( !prepared )
		{
			/* Every post-capture failure uses the same pure serial oracle. */
			prepared = ShadeRadarRows( preparedSnapshot, batch.output(), 0,
				preparedSnapshot.height );
		}

		if( prepared )
		{
			if( uploadPreparedRadarTerrain( surface, preparedSnapshot,
				batch.output() ) )
			{
				notifyRadarTextureChanged( m_terrainTexture );
				REF_PTR_RELEASE(surface);
				return;
			}
		}
	}

	int pitch;
	void *pBits = surface->Lock(&pitch);
	const unsigned int bytesPerPixel = Get_Bytes_Per_Pixel(surfaceDesc.Format);

	for( y = 0; y < m_textureHeight; y++ )
	{

		for( x = 0; x < m_textureWidth; x++ )
		{

			// what point are we inspecting
			radarPoint.x = x;
			radarPoint.y = y;
			radarToWorld2D( &radarPoint, &worldPoint );

			// check to see if this point is part of a working bridge
			Bool workingBridge = FALSE;
			bridge = TheTerrainLogic->findBridgeAt( &worldPoint );
			if( bridge != nullptr )
			{
				Object *obj = TheGameLogic->findObjectByID( bridge->peekBridgeInfo()->bridgeObjectID );

				if( obj )
				{
					BodyModuleInterface *body = obj->getBodyModule();

					if( body->getDamageState() != BODY_RUBBLE )
						workingBridge = TRUE;

				}

			}

			// create a color based on the Z height of the map
			Real waterZ;
			if( workingBridge == FALSE && terrain->isUnderwater( worldPoint.x, worldPoint.y, &waterZ ) )
			{
				const Int waterSamplesAway = 1;		// how many "tiles" from the center tile we will sample away
																					// to average a color for the tile color

				sampleColor.red = sampleColor.green = sampleColor.blue = 0.0f;
				samples = 0;

				for( j = y - waterSamplesAway; j <= y + waterSamplesAway; j++ )
				{

					if( j >= 0 && j < m_textureHeight )
					{

						for( i = x - waterSamplesAway; i <= x + waterSamplesAway; i++ )
						{

							if( i >= 0 && i < m_textureWidth )
							{

								// the the world point we are concerned with
								radarPoint.x = i;
								radarPoint.y = j;
								radarToWorld2D( &radarPoint, &worldPoint );

								// get color for this Z and add to our sample color
								Real underwaterZ;
								if( terrain->isUnderwater( worldPoint.x, worldPoint.y, nullptr, &underwaterZ ) )
								{
									// this is our "color" for water
									color = waterColor;

									// interpolate the water color for height in the water table
									interpolateColorForHeight( &color, underwaterZ, waterZ,
																						 waterZ,
																						 m_mapExtent.lo.z );

									// add color to our samples
									sampleColor.red += color.red;
									sampleColor.green += color.green;
									sampleColor.blue += color.blue;
									samples++;

								}

							}

						}

					}

				}

				// prevent divide by zeros
				if( samples == 0 )
					samples = 1;

				// set the color to an average of the colors read
				color.red = sampleColor.red / (Real)samples;
				color.green = sampleColor.green / (Real)samples;
				color.blue = sampleColor.blue / (Real)samples;

			}
			else  // regular terrain ...
			{
				const Int samplesAway = 1;  // how many "tiles" from the center tile we will sample away
																		// to average a color for the tile color

				sampleColor.red = sampleColor.green = sampleColor.blue = 0.0f;
				samples = 0;

				for( j = y - samplesAway; j <= y + samplesAway; j++ )
				{

					if( j >= 0 && j < m_textureHeight )
					{

						for( i = x - samplesAway; i <= x + samplesAway; i++ )
						{

							if( i >= 0 && i < m_textureWidth )
							{

								// the the world point we are concerned with
								radarPoint.x = i;
								radarPoint.y = j;
								radarToWorld( &radarPoint, &worldPoint );

								// get the color we're going to use here
								if( workingBridge )
								{
									AsciiString bridgeTName = bridge->getBridgeTemplateName();
									TerrainRoadType *bridgeTemplate = TheTerrainRoads->findBridge( bridgeTName );

									// sanity
									DEBUG_ASSERTCRASH( bridgeTemplate, ("W3DRadar::buildTerrainTexture - Can't find bridge template for '%s'", bridgeTName.str()) );

									// use bridge color
									if ( bridgeTemplate )
										color = bridgeTemplate->getRadarColor();
									else
										color.setFromInt(0xffffffff);
									//
									// we won't use the height of the terrain at this sample point, we will
									// instead use the height for the entire bridge
									//
									Real bridgeHeight = (bridge->peekBridgeInfo()->fromLeft.z +
																			 bridge->peekBridgeInfo()->fromRight.z +
																			 bridge->peekBridgeInfo()->toLeft.z +
																			 bridge->peekBridgeInfo()->toRight.z) / 4.0f;

									// interpolate the color, but use the bridge height, not the terrain height
									interpolateColorForHeight( &color, bridgeHeight,
																						 getTerrainAverageZ(),
																						 m_mapExtent.hi.z, m_mapExtent.lo.z );

								}
								else
								{

									// get the color at this point
									TheTerrainVisual->getTerrainColorAt( worldPoint.x, worldPoint.y, &color );

									// interpolate the color for height
									interpolateColorForHeight( &color, worldPoint.z, getTerrainAverageZ(),
																						 m_mapExtent.hi.z, m_mapExtent.lo.z );

								}

								// add color to our samples
								sampleColor.red += color.red;
								sampleColor.green += color.green;
								sampleColor.blue += color.blue;
								samples++;

							}

						}

					}

				}

				// prevent divide by zeros
				if( samples == 0 )
					samples = 1;

				// set the color to an average of the colors read
				color.red = sampleColor.red / (Real)samples;
				color.green = sampleColor.green / (Real)samples;
				color.blue = sampleColor.blue / (Real)samples;

			}

			// draw the pixel for the terrain at this point, note that because of the orientation
			// of our world we draw it with positive y in the "up" direction
			const Color argbColor = GameMakeColor( color.red * 255, color.green * 255, color.blue * 255, 255 );
			const unsigned int pixelColor = ARGB_Color_To_WW3D_Color(surfaceDesc.Format, argbColor);
			surface->Draw_Pixel( x, y, pixelColor, bytesPerPixel, pBits, pitch );

		}

	}

	// all done with the surface
	surface->Unlock();
	REF_PTR_RELEASE(surface);
	notifyRadarTextureChanged( m_terrainTexture );

}

// ------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
void W3DRadar::clearShroud()
{
#if defined(_WIN64)
	rts::RadarShroudUpdate::flush(this);
#endif
#if ENABLE_CONFIGURABLE_SHROUD
	if (!TheGlobalData->m_shroudOn)
		return;
#endif
	if( !m_shroudBatchActive && m_shroudSurface == nullptr )
	{
		/* A clear supersedes any full CPU image retained after a transient
		 * upload failure; it must not be resurrected by the next batch. */
		m_shroudOverlayBatch.reset();
		m_shroudBatchPendingCommit = FALSE;
		m_shroudBatchFolded = FALSE;
	}

	SurfaceClass *surface = m_shroudTexture ? m_shroudTexture->Get_Surface_Level() : nullptr;
	if( !surface )
		return;

	// A pending native refresh can leave the texture temporarily unreadable.
	int pitch;
	void *pBits = surface->Lock(&pitch);
	if( !pBits )
	{
		REF_PTR_RELEASE(surface);
		return;
	}
	const unsigned int bytesPerPixel = surface->Get_Bytes_Per_Pixel();
	const Color color = GameMakeColor( 0, 0, 0, 0 );

	for( Int y = 0; y < m_textureHeight; y++ )
	{
		surface->Draw_H_Line(y, 0, m_textureWidth-1, color, bytesPerPixel, pBits, pitch);
	}

	surface->Unlock();
	REF_PTR_RELEASE(surface);
	notifyRadarTextureChanged( m_shroudTexture );
}

// ------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
void W3DRadar::setShroudLevel(Int shroudX, Int shroudY, CellShroudStatus setting)
{
	ASSERT_GAME_THREAD("W3DRadar::setShroudLevel radar preparation");
#if ENABLE_CONFIGURABLE_SHROUD
	if (!TheGlobalData->m_shroudOn)
		return;
#endif

	W3DShroud* shroud = TheTerrainRenderObject ? TheTerrainRenderObject->getShroud() : nullptr;
	if (!shroud)
		return;

	Int mapMinX = shroudX * shroud->getCellWidth();
	Int mapMinY = shroudY * shroud->getCellHeight();
	Int mapMaxX = (shroudX+1) * shroud->getCellWidth();
	Int mapMaxY = (shroudY+1) * shroud->getCellHeight();

	ICoord2D radarPoint;
	Coord3D worldPoint;

	worldPoint.x = mapMinX;
	worldPoint.y = mapMinY;
	worldToRadar( &worldPoint, &radarPoint );
	const Int radarMinX = radarPoint.x;
	const Int radarMinY = radarPoint.y;

	worldPoint.x = mapMaxX;
	worldPoint.y = mapMaxY;
	worldToRadar( &worldPoint, &radarPoint );
	const Int radarMaxX = radarPoint.x;
	const Int radarMaxY = radarPoint.y;

	// Int radarMinX = REAL_TO_INT_FLOOR(mapMinX / getXSample());
	// Int radarMinY = REAL_TO_INT_FLOOR(mapMinY / getYSample());
	// Int radarMaxX = REAL_TO_INT_CEIL(mapMaxX / getXSample());
	// Int radarMaxY = REAL_TO_INT_CEIL(mapMaxY / getYSample());

	/// @todo srj -- this really needs to smooth the display!

	//Logic is saying shroud.  We can add alpha levels here in client if needed.
	// W3DShroud is a 0-255 alpha byte.  Logic shroud is a double reference count.
	Int alpha;
	if( setting == CELLSHROUD_SHROUDED )
		alpha = 255;
	else if( setting == CELLSHROUD_FOGGED )
		alpha = 127;///< @todo placeholder to get feedback on logic work while graphic side being decided
	else
		alpha = 0;

	if( m_shroudBatchActive && !m_shroudBatchFallback )
	{
		if( m_shroudOverlayBatch.append( radarMinX, radarMinY, radarMaxX,
			radarMaxY, ARGB_Color_To_WW3D_Color(
				m_shroudSurfaceFormat,
				GameMakeColor( 0, 0, 0, alpha ) ) ) )
		{
			return;
		}

		/* Fold a full prefix into the owner CPU image without touching the renderer,
		 * then retain the same bounded storage for the next ordered chunk. */
		if( PackRadarShroudRows( m_shroudOverlayBatch.snapshot(), 0,
			m_shroudOverlayBatch.snapshot().height ) )
		{
			m_shroudBatchFolded = TRUE;
			m_shroudOverlayBatch.clearCommands();
			if( m_shroudOverlayBatch.append( radarMinX, radarMinY, radarMaxX,
				radarMaxY, ARGB_Color_To_WW3D_Color(
					m_shroudSurfaceFormat,
					GameMakeColor( 0, 0, 0, alpha ) ) ) )
			{
				return;
			}
		}

		/* A validated allocated batch should always fold and re-append.  Keep
		 * the retained prefix for diagnosis, and use the guarded owner path. */
		Bool prefixCommitted = TRUE;
		if( m_shroudBatchFolded )
		{
			prefixCommitted = uploadPreparedRadarShroudOverlay(
				m_shroudTexture, m_shroudOverlayBatch.snapshot() );
		}
		if( prefixCommitted && replayRadarShroudOverlayCommands(
			m_shroudTexture, m_shroudOverlayBatch.snapshot() ) )
		{
			m_shroudOverlayBatch.reset();
			m_shroudBatchFallback = TRUE;
		}
		else
		{
			DEBUG_CRASH(("W3DRadar: unable to fold or replay shroud batch"));
			return;
		}
	}
	if( !m_shroudBatchActive && m_shroudBatchPendingCommit )
	{
		/* The retained image is the only complete copy of a previously failed
		 * batch.  Merge this direct update into it and retry the whole image;
		 * never replace the history with only the newest rectangle. */
		const unsigned pendingColor = ARGB_Color_To_WW3D_Color(
			m_shroudSurfaceFormat, GameMakeColor( 0, 0, 0, alpha ) );
		if( m_shroudOverlayBatch.append( radarMinX, radarMinY, radarMaxX,
			radarMaxY, pendingColor ) &&
			PackRadarShroudRows( m_shroudOverlayBatch.snapshot(), 0,
				m_shroudOverlayBatch.snapshot().height ) )
		{
			m_shroudOverlayBatch.clearCommands();
			if( uploadPreparedRadarShroudOverlay( m_shroudTexture,
				m_shroudOverlayBatch.snapshot() ) )
			{
				m_shroudOverlayBatch.reset();
				m_shroudBatchPendingCommit = FALSE;
				m_shroudBatchFolded = FALSE;
			}
			return;
		}
		DEBUG_CRASH(("W3DRadar: unable to extend deferred shroud image"));
		return;
	}

	if (m_shroudSurface == nullptr)
	{
#if defined(_WIN64)
		rts::RadarShroudUpdate *walk = rts::RadarShroudUpdate::active(this);
		if (walk && (m_shroudBatchActive || m_shroudBatchPendingCommit ||
			!m_shroudTexture || (walk->holding() && !walk->owns(m_shroudTexture)) ||
			radarMinX < 0 || radarMinY < 0 ||
			radarMaxX >= RADAR_CELL_WIDTH || radarMaxY >= RADAR_CELL_HEIGHT ||
			radarMaxX < radarMinX || radarMaxY < radarMinY))
		{
			rts::RadarShroudUpdate::flush(this);
			walk = nullptr;
		}
		if (walk && walk->owns(m_shroudTexture))
		{
			const unsigned color = ARGB_Color_To_WW3D_Color(
				static_cast<WW3DFormat>(walk->pixelFormat()), GameMakeColor(0, 0, 0, alpha));
			walk->write(radarMinX, radarMinY, radarMaxX, radarMaxY, color);
			return;
		}
		if (walk && !m_shroudTexture->Has_Stable_Native_CPU_Content())
		{
			rts::RadarShroudUpdate::flush(this);
			walk = nullptr;
		}
#endif
		if( m_shroudTexture == nullptr )
			return;
		SurfaceClass* surface = m_shroudTexture->Get_Surface_Level();
		DEBUG_ASSERTCRASH( surface, ("W3DRadar: Can't get surface for Shroud texture") );
		if( surface == nullptr )
			return;
		SurfaceClass::SurfaceDescription surfaceDesc;
		surface->Get_Description(surfaceDesc);
		int pitch;
		void *pBits = surface->Lock(&pitch);
		if( pBits == nullptr )
		{
			REF_PTR_RELEASE(surface);
			return;
		}
		const unsigned int bytesPerPixel = Get_Bytes_Per_Pixel(surfaceDesc.Format);
		const Color argbColor = GameMakeColor( 0, 0, 0, alpha );
		const unsigned int pixelColor = ARGB_Color_To_WW3D_Color(surfaceDesc.Format, argbColor);

#if defined(_WIN64)
		if (walk && surfaceDesc.Width == RADAR_CELL_WIDTH &&
			surfaceDesc.Height == RADAR_CELL_HEIGHT &&
			(surfaceDesc.Format == WW3D_FORMAT_A8R8G8B8 || surfaceDesc.Format == WW3D_FORMAT_A4R4G4B4) &&
			pitch >= int(RADAR_CELL_WIDTH * bytesPerPixel) &&
			walk->adopt(surface, m_shroudTexture, pBits, pitch, surfaceDesc.Format, bytesPerPixel,
				[](SurfaceClass *held, TextureClass *target, unsigned commands,
					rts::RadarShroudUpdate::Origin origin) {
					RadarTiming timing(FALSE);
					if (timing.sample)
					{
						using Origin = rts::RadarShroudUpdate::Origin;
						timing.sample->path = origin == Origin::Map ? "map" :
							origin == Origin::Reveal ? "reveal" : "expired";
						timing.sample->commands = commands;
						timing.sample->writeBegin = radarQpc();
					}
					// Use the same native unlock and CPU refresh handling as a single cell.
					held->Unlock();
					if (timing.sample) timing.sample->writeEnd = radarQpc();
					notifyRadarTextureChanged(target);
					REF_PTR_RELEASE(held);
				}))
		{
			walk->write(radarMinX, radarMinY, radarMaxX, radarMaxY, pixelColor);
			return; // The walk now owns this locked surface reference.
		}
#endif
		for( Int y = radarMinY; y <= radarMaxY; ++y )
		{
			for( Int x = radarMinX; x <= radarMaxX; ++x )
			{
				surface->Draw_Pixel( x, y, pixelColor, bytesPerPixel, pBits, pitch );
			}
		}

#if defined(_WIN64)
		// Match the walk's timing boundary. Count unlock attempts, including
		// fallbacks, separately from successful backend refresh commands.
		RadarTiming timing(FALSE, true);
		if (timing.sample)
		{
			timing.sample->path = "cell";
			timing.sample->commands = 1;
			timing.sample->writeBegin = radarQpc();
		}
#endif
		surface->Unlock();
#if defined(_WIN64)
		if (timing.sample) timing.sample->writeEnd = radarQpc();
#endif
		REF_PTR_RELEASE(surface);
		notifyRadarTextureChanged( m_shroudTexture );
	}
	else
	{
		// This is cheap.
		DEBUG_ASSERTCRASH(m_shroudSurfaceBits != nullptr, ("W3DRadar::setShroudLevel: m_shroudSurfaceBits is not expected null"));
		DEBUG_ASSERTCRASH(m_shroudSurfaceFormat != WW3D_FORMAT_UNKNOWN, ("W3DRadar::setShroudLevel: m_shroudSurfaceFormat is not expected UNKNOWN"));
		DEBUG_ASSERTCRASH(m_shroudSurfacePixelSize != 0, ("W3DRadar::setShroudLevel: m_shroudSurfacePixelSize is not expected 0"));
		const Color argbColor = GameMakeColor( 0, 0, 0, alpha );
		const unsigned int pixelColor = ARGB_Color_To_WW3D_Color(m_shroudSurfaceFormat, argbColor);

		for( Int y = radarMinY; y <= radarMaxY; ++y )
		{
			for( Int x = radarMinX; x <= radarMaxX; ++x )
			{
				m_shroudSurface->Draw_Pixel( x, y, pixelColor, m_shroudSurfacePixelSize, m_shroudSurfaceBits, m_shroudSurfacePitch );
			}
		}
	}
}

void W3DRadar::beginSetShroudLevel()
{
#if defined(_WIN64)
	rts::RadarShroudUpdate::flush(this);
#endif
	ASSERT_GAME_THREAD("W3DRadar::beginSetShroudLevel radar preparation");
	DEBUG_ASSERTCRASH( m_shroudSurface == nullptr && !m_shroudBatchActive,
		("W3DRadar::beginSetShroudLevel: a shroud batch is already active") );
	if( m_shroudSurface != nullptr || m_shroudBatchActive )
		return;

	m_shroudBatchActive = TRUE;
	m_shroudBatchFallback = FALSE;
	if( m_shroudBatchPendingCommit && m_shroudOverlayBatch.isAllocated() )
	{
		/* A prior renderer commit failed after the complete ordered image was
		 * prepared.  Keep that image as this batch's base and merge new
		 * commands into it until an owner-thread upload succeeds. */
		m_shroudBatchFolded = TRUE;
		m_shroudOverlayBatch.clearCommands();
		return;
	}
	m_shroudBatchPendingCommit = FALSE;
	m_shroudBatchFolded = FALSE;
	m_shroudOverlayBatch.reset();
	m_shroudSurfaceBits = nullptr;
	m_shroudSurfacePitch = 0;
	m_shroudSurfaceFormat = WW3D_FORMAT_UNKNOWN;
	m_shroudSurfacePixelSize = 0;

	SurfaceClass *surface = m_shroudTexture != nullptr ?
		m_shroudTexture->Get_Surface_Level() : nullptr;
	if( surface == nullptr )
	{
		m_shroudBatchFallback = TRUE;
		return;
	}

	SurfaceClass::SurfaceDescription surfaceDesc;
	surface->Get_Description( surfaceDesc );
	unsigned formatCode = RADAR_OVERLAY_FORMAT_UNKNOWN;
	const Bool validSurface =
		surfaceDesc.Width == static_cast<unsigned>( m_textureWidth ) &&
		surfaceDesc.Height == static_cast<unsigned>( m_textureHeight ) &&
		mapRadarOverlayFormat( surfaceDesc.Format, &formatCode ) &&
		m_shroudOverlayBatch.initialize( static_cast<unsigned>( m_textureWidth ),
			static_cast<unsigned>( m_textureHeight ), formatCode );
	if( validSurface )
	{
		m_shroudSurfaceFormat = surfaceDesc.Format;
		m_shroudSurfacePixelSize = Get_Bytes_Per_Pixel( surfaceDesc.Format );
		if( captureRadarShroudOverlaySurface( surface, surfaceDesc,
			m_shroudOverlayBatch.snapshot() ) )
		{
			REF_PTR_RELEASE( surface );
			return;
		}
	}

	REF_PTR_RELEASE( surface );
	m_shroudOverlayBatch.reset();
	m_shroudBatchFallback = TRUE;

	/* Preserve the legacy one-lock batched path when CPU capture/allocation is
	 * unavailable.  No worker is admitted while this lock is held. */
	m_shroudSurface = m_shroudTexture != nullptr ?
		m_shroudTexture->Get_Surface_Level() : nullptr;
	if( m_shroudSurface != nullptr )
	{
		SurfaceClass::SurfaceDescription legacyDesc;
		m_shroudSurface->Get_Description( legacyDesc );
		m_shroudSurfaceBits = m_shroudSurface->Lock( &m_shroudSurfacePitch );
		if( m_shroudSurfaceBits != nullptr )
		{
			m_shroudSurfaceFormat = legacyDesc.Format;
			m_shroudSurfacePixelSize = Get_Bytes_Per_Pixel( legacyDesc.Format );
			return;
		}
		REF_PTR_RELEASE( m_shroudSurface );
	}
	m_shroudSurfaceBits = nullptr;
	m_shroudSurfacePitch = 0;
	m_shroudSurfaceFormat = WW3D_FORMAT_UNKNOWN;
	m_shroudSurfacePixelSize = 0;
}

void W3DRadar::endSetShroudLevel()
{
	ASSERT_GAME_THREAD("W3DRadar::endSetShroudLevel radar preparation");
	DEBUG_ASSERTCRASH( m_shroudSurface != nullptr || m_shroudBatchActive,
		("W3DRadar::endSetShroudLevel: no shroud batch is active") );

	Bool retainPendingCommit = FALSE;
	if( m_shroudBatchActive && !m_shroudBatchFallback &&
		m_shroudOverlayBatch.isAllocated() &&
		(m_shroudOverlayBatch.commandCount() != 0 || m_shroudBatchFolded) )
	{
		RadarTerrainPrepareService &prepareService =
			GetRadarTerrainPrepareService();
		RadarOverlayPrepareLease lease( prepareService, 3 );
		Bool outputReady = TRUE;
		if( m_shroudOverlayBatch.commandCount() != 0 )
		{
			outputReady = RunRadarShroudOverlayBatch( m_shroudOverlayBatch,
				lease ) ? TRUE : FALSE;
			if( !outputReady )
			{
				/* Runtime rejection/failure must remain a complete owner path,
				 * including batches whose earlier chunks are already folded. */
				outputReady = PackRadarShroudRows(
					m_shroudOverlayBatch.snapshot(), 0,
					m_shroudOverlayBatch.snapshot().height ) ? TRUE : FALSE;
			}
		}

		Bool committed = outputReady && uploadPreparedRadarShroudOverlay(
			m_shroudTexture, m_shroudOverlayBatch.snapshot() );
		if( !committed && !m_shroudBatchFolded )
		{
			committed = replayRadarShroudOverlayCommands( m_shroudTexture,
				m_shroudOverlayBatch.snapshot() );
		}
		if( !committed )
		{
			if( outputReady )
			{
				/* Do not discard a complete image on a transient renderer failure.
				 * The next begin/end cycle retries it before accepting loss. */
				m_shroudOverlayBatch.clearCommands();
				m_shroudBatchFolded = TRUE;
				m_shroudBatchPendingCommit = TRUE;
				retainPendingCommit = TRUE;
			}
			DEBUG_CRASH(("W3DRadar: shroud overlay commit deferred"));
		}
		else
		{
			m_shroudBatchPendingCommit = FALSE;
		}
		lease.release();
	}

	if (m_shroudSurfaceBits != nullptr)
	{
		m_shroudSurface->Unlock();
		notifyRadarTextureChanged( m_shroudTexture );
		m_shroudSurfaceBits = nullptr;
		m_shroudSurfacePitch = 0;
		m_shroudSurfaceFormat = WW3D_FORMAT_UNKNOWN;
		m_shroudSurfacePixelSize = 0;
	}
	REF_PTR_RELEASE(m_shroudSurface);
	if( !retainPendingCommit )
	{
		m_shroudOverlayBatch.reset();
		m_shroudBatchFolded = FALSE;
	}
	m_shroudBatchActive = FALSE;
	m_shroudBatchFallback = FALSE;
}

//-------------------------------------------------------------------------------------------------
/** Actually draw the radar at the screen coordinates provided
	* NOTE about how drawing works: The radar images are computed at samples across the
	* map and are built into a "square" texture area.  At the time of drawing and computing
	* radar<->world coords we consider the "ratio" of width to height of the map dimensions
	* so that when we draw we preserve the aspect ratio of the map and don't squish it in
	* any direction that would cause the map to be distorted.  Extra blank space is drawn
	* around the radar images to keep the whole radar area covered when the map displayed
	* is "long" or "tall" */
//-------------------------------------------------------------------------------------------------
void W3DRadar::draw( Int pixelX, Int pixelY, Int width, Int height )
{
#if defined(_WIN64)
	rts::RadarShroudUpdate::flush(this);
#endif
	// if the local player does not have a radar then we can't draw anything
	if( !rts::localPlayerHasRadar() )
		return;

	//
	// given a upper left corner at pixelX|Y and a width and height to draw into, figure out
	// where we should start and end the image so that the final drawn image has the
	// same ratio as the map and isn't stretched or distorted
	//
	ICoord2D ul, lr;
	findDrawPositions( pixelX, pixelY, width, height, &ul, &lr );

	Int scaledWidth = lr.x - ul.x;
	Int scaledHeight = lr.y - ul.y;

	// draw black border areas where we need map
	Color fillColor = GameMakeColor( 0, 0, 0, 255 );
	Color lineColor = GameMakeColor( 50, 50, 50, 255 );
	if( m_mapExtent.width()/width >= m_mapExtent.height()/height )
	{

		// draw horizontal bars at top and bottom
		TheDisplay->drawFillRect( pixelX, pixelY, width, ul.y - pixelY - 1, fillColor );
		TheDisplay->drawFillRect( pixelX, lr.y + 1, width, pixelY + height - lr.y - 1, fillColor);
		TheDisplay->drawLine(pixelX, ul.y, pixelX + width, ul.y, 1, lineColor);
		TheDisplay->drawLine(pixelX, lr.y + 1, pixelX + width, lr.y + 1, 1, lineColor);

	}
	else
	{

		// draw vertical bars to the left and right
		TheDisplay->drawFillRect( pixelX, pixelY, ul.x - pixelX - 1, height, fillColor );
		TheDisplay->drawFillRect( lr.x + 1, pixelY, width - (lr.x - pixelX) - 1, height, fillColor );
		TheDisplay->drawLine(ul.x, pixelY, ul.x, pixelY + height, 1, lineColor);
		TheDisplay->drawLine(lr.x + 1, pixelY, lr.x + 1, pixelY + height, 1, lineColor);

	}

	// draw the terrain texture
	TheDisplay->drawImage( m_terrainImage, ul.x, ul.y, lr.x, lr.y );

	// refresh the overlay texture once every so many frames
	if( TheGameClient->getFrame() % OVERLAY_REFRESH_RATE == 0 )
	{
		updateObjectTexture(m_overlayTexture, TRUE);
	}

	// draw the overlay image
 	TheDisplay->drawImage( m_overlayImage, ul.x, ul.y, lr.x, lr.y );

	// draw the shroud image
#if ENABLE_CONFIGURABLE_SHROUD
	if( TheGlobalData->m_shroudOn )
#else
	if (true)
#endif
	{
		TheDisplay->drawImage( m_shroudImage, ul.x, ul.y, lr.x, lr.y );
	}

	// draw any icons
	drawIcons( ul.x, ul.y, scaledWidth, scaledHeight );

	// draw any radar events
	drawEvents( ul.x, ul.y, scaledWidth, scaledHeight );

	if( m_reconstructViewBox )
	{
		reconstructViewBox();
	}

	// draw the view region on top of the radar reconstructing if necessary
	drawViewBox( ul.x, ul.y, scaledWidth, scaledHeight );

}

// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
void W3DRadar::refreshTerrain( TerrainLogic *terrain )
{

	// extend base class
	Radar::refreshTerrain( terrain );

	// rebuild the entire terrain texture
	buildTerrainTexture( terrain );

}

// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
void W3DRadar::refreshObjects()
{
	if constexpr (OVERLAY_REFRESH_RATE > 1)
	{
		if (m_overlayTexture != nullptr)
		{
			updateObjectTexture(m_overlayTexture);
		}
	}
}

// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
void W3DRadar::notifyViewChanged()
{
	m_reconstructViewBox = TRUE;
}


///The following is an "archive" of an attempt to foil the mapshroud hack... saved for later, since it is too close to release to try it


/*
 *
	void W3DRadar::renderObjectList( const RadarObject *listHead, TextureClass *texture )
{

	// sanity
	if( listHead == nullptr || texture == nullptr )
		return;

	// get surface for texture to render into
	SurfaceClass *surface = texture->Get_Surface_Level();

	// loop through all objects and draw
	ICoord2D radarPoint;

	Player *player = rts::getObservedOrLocalPlayer();
	const Int playerIndex = player->getPlayerIndex();

	UnsignedByte minAlpha = 8;

	int pitch;
	void *pBits = surface->Lock(&pitch);
	const unsigned int bytesPerPixel = surface->Get_Bytes_Per_Pixel();

	for( const RadarObject *rObj = listHead; rObj; rObj = rObj->friend_getNext() )
	{
    UnsignedByte h = (UnsignedByte)(rObj->isTemporarilyHidden());
    if ( h )
			continue;

    UnsignedByte a = 0;

		// get object
		const Object *obj = rObj->friend_getObject();
		UnsignedByte r = 1;   // all decoys

		// get the color we're going to draw in
		UnsignedInt c = 0xfe000000;// this is a decoy
    c |= (UnsignedInt)( obj->testStatus( OBJECT_STATUS_STEALTHED ) );//so is this

		// check for shrouded status
		UnsignedByte k =  (UnsignedByte)(obj->getShroudedStatus(playerIndex) > OBJECTSHROUD_PARTIAL_CLEAR);
    if ( k || a)
			continue;	//object is fogged or shrouded, don't render it.

 		//
 		// objects with a local only unit priority will only appear on the radar if they
 		// are controlled by the local player, or if the local player is an observer (cause
		// they are godlike and can see everything)
 		//
 		if( obj->getRadarPriority() == RADAR_PRIORITY_LOCAL_UNIT_ONLY &&
				obj->getControllingPlayer() != player &&
				player->isPlayerActive() )
 			continue;

    UnsignedByte g = c|a;
    UnsignedByte b = h|a;
		// get object position
		const Coord3D *pos = obj->getPosition();

		// compute object position as a radar blip
		radarPoint.x = pos->x / (m_mapExtent.width() / RADAR_CELL_WIDTH);
		radarPoint.y = pos->y / (m_mapExtent.height() / RADAR_CELL_HEIGHT);


		const UnsignedInt framesForTransition = LOGICFRAMES_PER_SECOND;



		// adjust the alpha for stealth units so they "fade/blink" on the radar for the controller
		// if( obj->getRadarPriority() == RADAR_PRIORITY_LOCAL_UNIT_ONLY )
		// ML-- What the heck is this? local-only and neutral-observier-viewed units are stealthy?? Since when?
		// Now it twinkles for any stealthed object, whether locally controlled or neutral-observier-viewed
    c = rObj->getColor();

		if( g & r )
		{
		  Real alphaScale = INT_TO_REAL(TheGameLogic->getFrame() % framesForTransition) / (framesForTransition * 0.5f);
      minAlpha <<= 2; // decoy

 			if ( ( obj->isLocallyControlled() == (Bool)a ) // another decoy, comparing the return of this non-inline with a local
        && !obj->testStatus( OBJECT_STATUS_DISGUISED )
        && !obj->testStatus( OBJECT_STATUS_DETECTED )
        && ++a != 0 // The trick is that this increment does not occur unless all three above conditions are true
        && minAlpha == 32  // tricksy hobbit decoy
        && c != 0 )        // ditto
      {
        g = (UnsignedByte)(rObj->getColor());
        continue;
      }

      a |= k | b;
			GameGetColorComponentsWithCheatSpy( c, &r, &g, &b, &a );//this function does not touch the low order bit in 'a'


			if( alphaScale > 0.0f )
				a = REAL_TO_UNSIGNEDBYTE( ((alphaScale - 1.0f) * (255.0f - minAlpha)) + minAlpha );
			else
				a = REAL_TO_UNSIGNEDBYTE( (alphaScale * (255.0f - minAlpha)) + minAlpha );
			c = GameMakeColor( r, g, b, a );

		}




		// draw the blip, but make sure the points are legal
		if( legalRadarPoint( radarPoint.x, radarPoint.y ) )
			surface->Draw_Pixel( radarPoint.x, radarPoint.y, c, bytesPerPixel, pBits, pitch );

		radarPoint.x++;
		if( legalRadarPoint( radarPoint.x, radarPoint.y ) )
			surface->Draw_Pixel( radarPoint.x, radarPoint.y, c, bytesPerPixel, pBits, pitch );

		radarPoint.y++;
		if( legalRadarPoint( radarPoint.x, radarPoint.y ) )
			surface->Draw_Pixel( radarPoint.x, radarPoint.y, c, bytesPerPixel, pBits, pitch );

		radarPoint.x--;
		if( legalRadarPoint( radarPoint.x, radarPoint.y ) )
			surface->Draw_Pixel( radarPoint.x, radarPoint.y, c, bytesPerPixel, pBits, pitch );




	}

	surface->Unlock();
	REF_PTR_RELEASE(surface);

}


 *
 */
