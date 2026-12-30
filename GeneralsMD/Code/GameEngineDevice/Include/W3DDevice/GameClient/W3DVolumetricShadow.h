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

#pragma once

#include "WWMath/matrix4.h"
#include "W3DDevice/GameClient/W3DBufferManager.h"
#include "GameClient/Shadow.h"
#if defined(_WIN64)
#include "Renderer/ShadowSecondPassUploadReusePolicy.h"
#endif

///@todo Make the 100 below a 'better' number. Was 32, increased because of overcomplex models.
#define MAX_SHADOW_CASTER_MESHES	160	//number of meshes allowed in animated hierarchy (must be <256 since index is a byte).

class W3DShadowGeometry;	//forward reference
class W3DShadowGeometryManager;	//forward reference
struct ShadowVolumeUploadBatch;
namespace rts { struct ShadowPackStream; namespace render { class ShadowStripMask; } }
struct Geometry;	//forward reference
struct PolyNeighbor;	//forward reference
class W3DVolumetricShadow;	//forward reference
class Drawable;	//forward reference

// One authoritative slot per mesh/light. Keep the frequently visited
// state together, independent of the legacy page-upload proof below.
struct W3DVolumetricShadowRenderTask : public W3DBufferManager::W3DRenderTask
{
	W3DVolumetricShadow *m_parentShadow;
	Geometry *m_volume;
	W3DBufferManager::W3DVertexBufferSlot *m_vertexSlot;
	W3DBufferManager::W3DIndexBufferSlot *m_indexSlot;
	Vector3 m_lightHistory;
#if defined(_WIN64)
	unsigned int m_geometryRevision = 1;
#endif
	UnsignedByte m_meshIndex;
	UnsignedByte m_lightIndex;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	UnsignedShort m_streamVisit = 0; // A revocable slot hint, never a geometry pointer.
#endif
#if defined(_WIN64)
	bool m_hasUpload = false;
	rts::render::ShadowSecondPassUploadReuseRecord &uploadStorage() const;
#endif
};
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
static_assert(sizeof(W3DVolumetricShadowRenderTask) == 64, "One compact task per caster slot");
#endif

// ShadowManager -------------------------------------------------------------
class W3DVolumetricShadowManager
{

public:

	W3DVolumetricShadowManager();
	~W3DVolumetricShadowManager();
	Bool init();	///<initialize resources used by manager, must have valid D3D device.
	// shadow list management
	void reset();
	W3DVolumetricShadow* addShadow( RenderObjClass *robj, Shadow::ShadowTypeInfo *shadowInfo, Drawable *draw);	///< adds shadow caster to rendering system.
	void removeShadow(W3DVolumetricShadow *shadow);	///< removed shadow from rendering system and frees its resources.
	void removeAllShadows(); ///< Remove all shadows.
	/// queues up a dynamic shadow caster for rendering - only used internally by shadow system.
	void addDynamicShadowTask(W3DVolumetricShadowRenderTask *task, bool link = true)
	{
		if (link) task->m_nextTask = m_dynamicShadowVolumesToRender;
		m_dynamicShadowVolumesToRender = task;
	}
	void invalidateCachedLightPositions();	///<forces shadow volumes to update regardless of last lightposition
	void loadTerrainShadows();

	// rendering
	void renderShadows( Bool forceStencilFill );
	void ReleaseResources();
	Bool ReAcquireResources();

protected:

		// to render the stencil buffer polygon to the screen
		void renderStencilShadows();
		void retireStaticSlots();
		void retireActiveTasks();
		unsigned int m_activeTaskEpoch;

		W3DVolumetricShadow *m_shadowList;
		W3DVolumetricShadowRenderTask *m_dynamicShadowVolumesToRender;
		W3DShadowGeometryManager *m_W3DShadowGeometryManager;
};

extern W3DVolumetricShadowManager *TheW3DVolumetricShadowManager;

// W3DVolumetricShadow ---------------------------------------------------------------------
class W3DVolumetricShadow	: public Shadow
{
	friend class W3DVolumetricShadowManager;
	friend struct ShadowVolumeUploadBatch;
	friend struct W3DVolumetricShadowRenderTask;

	enum
	{
		SHADOW_DYNAMIC	=	0x1			//flag indicating a dynamic shadow caster (animated mesh).
	};

	public:

		W3DVolumetricShadow();
		~W3DVolumetricShadow();

	protected:

		virtual void release() override	{TheW3DVolumetricShadowManager->removeShadow(this);}	///<release shadow from manager

		#if defined(RTS_DEBUG)
		virtual void getRenderCost(RenderCost & rc) const override;
		#endif

		// tie in geometry and transformation for this shadow
		void SetGeometry( W3DShadowGeometry *geometry );
		void setShadowLengthScale(Real value) {m_shadowLengthScale = value;}
		void updateOptimalExtrusionPadding();	///<for immobile objects, figure out the length of extrusion needed to hit ground - expensive!
		void setOptimalExtrusionPadding(Real value)	{m_extraExtrusionPadding=value;}
		const W3DShadowGeometry *getGeometry() {return m_geometry;}

		void setRenderObject( RenderObjClass	*robj) {assert(m_robj==nullptr); m_robj=robj;}
 		void setRenderObjExtent ( Real extent) { m_robjExtent = extent; }

		// called once per frame, updates shadow volume when necessary
		void Update(ShadowVolumeUploadBatch *batch);
		void updateVolumes(Real zoffset, ShadowVolumeUploadBatch *batch);	///<update shadow volumes of all meshes in this model
		void updateMeshVolume(Int meshIndex, Int lightIndex, const Matrix3D *meshXform, const AABoxClass &meshBox, const Vector3 &lightPosWorld, float floorZ);///<update shadow volume of this mesh.
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG) && (defined(_M_X64) || defined(__x86_64__)) && !defined(CNC3) && !defined(ASSUME_NEAR_LIGHTSOURCE)
		void finishMeshVolume(Int meshIndex, Int lightIndex, const Matrix3D *meshXform,
			const AABoxClass &meshBox, const Vector3 &lightPosWorld, float floorZ, bool checkUnbuilt,
			bool projectionChanged);
#endif

		// rendering interface
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG) && (defined(_M_X64) || defined(__x86_64__))
		static unsigned int TryRenderStaticRun(W3DBufferManager::W3DVertexBuffer *&vb,
			W3DVolumetricShadowRenderTask *&first, bool &streaming);
#endif
		void RenderVolume(W3DVolumetricShadowRenderTask *task, Bool secondPass,
			ShadowVolumeUploadBatch *batch = 0);	///<renders a specific volume from the model hierarchy
		///render single mesh which could belong to a larger hierarchy (optimized for static meshes).
		void RenderMeshVolume(Int meshIndex, Int lightIndex, const Matrix3D *meshXform);
		///render single mesh which could belong to a larger hierarchy (optimized for animated meshes).
		void RenderDynamicMeshVolume(W3DVolumetricShadowRenderTask *task, Int meshIndex, Int lightIndex, const Matrix3D *meshXform, Bool secondPass,
			ShadowVolumeUploadBatch *batch = 0);
		void RenderMeshVolumeBounds(Int meshIndex, Int lightIndex, const Matrix3D *meshXform);	///<render bounding volume around shadow volume - for debug use.

		void setLightPosHistory(Int lightIndex, Int meshIndex, Vector3 &pos) {m_tasks[lightIndex][meshIndex].m_lightHistory=pos;}	///<updates the last position of light
		W3DVolumetricShadow *m_next;	/// for the shadow manager list

		// silhouette tools
		void buildSilhouette(Int meshIndex, Vector3 *lightPosWorld, const rts::render::ShadowStripMask *classified);
		void addSilhouetteEdge(Int meshIndex, PolyNeighbor *visible, PolyNeighbor *hidden );
		void addNeighborlessEdges(Int meshIndex, PolyNeighbor *us );
		void addSilhouetteIndices(Int meshIndex, Short edgeStart, Short edgeEnd );
		Bool allocateSilhouette(Int meshIndex, Int numVertices );  // allocate memory for sil
		void deleteSilhouette(Int meshIndex );  // resets and frees silhouette memory
		void resetSilhouette( Int meshIndex );  // reset silhouette to empty

		// shadow volume access
		void constructVolume( Vector3 *lightPos, Real shadowExtrudeDistance, Int volumeIndex, Int meshIndex );
		bool constructVolumeVB( Vector3 *lightPosObject,Real shadowExtrudeDistance, Int volumeIndex, Int meshIndex );
		Bool allocateShadowVolume( Int volumeIndex, Int meshIndex );  // allocate mem
		void resetShadowVolume( Int volumeIndex, Int meshIndex );  // reset shadow volume

		// this is our current geometry we will derive the shadow from
		W3DShadowGeometry *m_geometry;

		RenderObjClass	*m_robj;	///<render object belonging to model casting shadow

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
		rts::ShadowPackStream *m_shadowPack = nullptr;
#endif
		Real	m_shadowLengthScale;	///<scale factor used to reduce/clamp shadow length
 		Real	m_robjExtent;			///<maximum possible horizontal reach of shadow from center of object.
		Real	m_extraExtrusionPadding;	///<amount to extrude shadow beyond where it would normally stop (ground level below object).
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
		unsigned m_expectedShadowDraws = 0; // Reverse placement hint only.
#endif

		//
		// this geometry is our actual shadow volume data, we have an array
		// of them so we can have separate shadow volume for each light source
		// casting shadows
		//

		static Geometry m_tempShadowVolume;	//scratch buffer to use by all shadows during volume construction.
		W3DVolumetricShadowRenderTask m_tasks[MAX_SHADOW_LIGHTS][MAX_SHADOW_CASTER_MESHES];
		Int m_shadowVolumeCount[MAX_SHADOW_CASTER_MESHES];
		Matrix4x4 m_objectXformHistory[ MAX_SHADOW_LIGHTS ][MAX_SHADOW_CASTER_MESHES];

		// silhouette building space
		Short *m_silhouetteIndex[MAX_SHADOW_CASTER_MESHES];  // silhouette vertex index list, edges occur
									 // as disjoint pairs.  The actual size of this
									 // piece of memory must accommodate #vertices*2
		Short m_numSilhouetteIndices[MAX_SHADOW_CASTER_MESHES];  // total number of edge indices in the index
									   // array, these are pairs and therefore
									   // always a multiple of two
		Short m_maxSilhouetteEntries[MAX_SHADOW_CASTER_MESHES];  // how big the silhouette index can hold max

		Int	  m_numIndicesPerMesh[MAX_SHADOW_CASTER_MESHES];	///<silhouette indices from each mesh.
#if defined(_WIN64)
		// Retain the original per-task ownership and lifetime, including
		// callback recovery. Immutable draws need none of this storage.
		rts::render::ShadowSecondPassUploadReuseRecord m_uploads[MAX_SHADOW_LIGHTS][MAX_SHADOW_CASTER_MESHES];
#endif

};
