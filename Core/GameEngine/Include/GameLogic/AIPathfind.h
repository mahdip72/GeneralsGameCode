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

// AIPathfind.h
// AI pathfinding system
// Author: Michael S. Booth, October 2001

#pragma once

#include "Common/GameType.h"
#include "Common/GameMemory.h"
#include "Common/Snapshot.h"
//#include "GameLogic/Locomotor.h"	// no, do not include this, unless you like long recompiles
#include "GameLogic/LocomotorSet.h"
#include "GameLogic/GameLogic.h"
#include "GameLogic/PathfindOpenDirectory.h"
// This is a type layout choice, shared by every translation unit of the
// native title. Define RTS_ZH_COMPACT_ROUTE=0 project-wide for a control.
#if defined(_M_X64) && !defined(_M_ARM64EC) && RTS_ZEROHOUR && \
    (!defined(RTS_ZH_COMPACT_ROUTE) || RTS_ZH_COMPACT_ROUTE)
#include "GameLogic/PathfindCompactRoute.h"
#define RTS_HAVE_COMPACT_ROUTE
#endif
#if defined(_WIN64) && defined(_M_X64)
#include <xmmintrin.h>
#endif

class Bridge;
class AIUpdateInterface;
class Object;
class Weapon;
class PathfindZoneManager;
class PathfindCell;
class PathfindLineAdmissionCache;
class PathfindGroundWindow;

#if !defined(_MSC_VER) || _MSC_VER >= 1300
namespace rts { struct DirectPathCellFact; }
struct DirectPathQueueBatchContext;
struct DirectPathQueueBatchEntry;
struct OrdinaryPathQueueBatchContext;
struct OrdinaryPathQueueBatchEntry;
#endif

// Owner-side diagnostics only.  These counters are never serialized or added
// to CRC state and distinguish bounded direct-path work from global scheduler,
// AI-planning, and collision activity.
struct DirectPathRuntimeMetrics
{
	// Incremented whenever Pathfinder::reset starts a new diagnostics epoch.
	// A lifecycle consumer must freeze the last same-epoch sample rather than
	// replacing it with the zeroed counters from a later epoch.
	UnsignedInt resetEpoch;
	UnsignedInt eligibleRequests;
	UnsignedInt submittedJobs;
	UnsignedInt executedJobs;
	UnsignedInt workerExecutedJobs;
	UnsignedInt ownerHelpedJobs;
	UnsignedInt authoritativeCommits;
	UnsignedInt authoritativeMultiWorkerCommits;
	UnsignedInt staleRejections;
	UnsignedInt validationFailures;
	UnsignedInt serialFallbacks;
	UnsignedInt unsupportedAuthoritativeCommits;
	UnsignedInt shadowAuthoritativeCommits;
	UnsignedInt staleAuthoritativeCommits;
	UnsignedInt malformedAuthoritativeCommits;
	UnsignedInt shadowOnlyExecutions;
	UnsignedInt timeoutCancellations;
	UnsignedInt lateDrainExecutions;
	UnsignedInt peakActiveWorkers;
	UnsignedInt minimumCallbackCount;
	UnsignedInt maximumCallbackCount;
};

DirectPathRuntimeMetrics GetDirectPathRuntimeMetrics();
void ResetDirectPathRuntimeMetrics();

struct OrdinaryPathRuntimeMetrics
{
	UnsignedInt resetEpoch;
	UnsignedInt eligibleRequests;
	UnsignedInt submittedRequests;
	UnsignedInt submittedRangeJobs;
	UnsignedInt workerExecutedRequests;
	UnsignedInt workerExecutedRangeJobs;
	UnsignedInt ownerHelpedRangeJobs;
	UnsignedInt failedRangeJobs;
	// The mask is retained as a compact legacy diagnostic.  On hosts with more
	// than 32 workers, use distinctPhysicalWorkers and consult completeness.
	UnsignedInt physicalWorkerMask;
	// Maximum exact distinct-worker count observed in one ordinary-path batch.
	UnsignedInt distinctPhysicalWorkers;
	Bool physicalWorkerMaskComplete;
	UnsignedInt authoritativeCommits;
	UnsignedInt authoritativeMultiWorkerCommits;
	UnsignedInt staleRejections;
	UnsignedInt validationFailures;
	UnsignedInt serialFallbacks;
	UnsignedInt shadowComparisons;
	UnsignedInt shadowMismatches;
	UnsignedInt timeoutCancellations;
	UnsignedInt lateDrainExecutions;
	UnsignedInt peakActiveWorkers;
	UnsignedInt maximumBatchRequests;
	UnsignedInt maximumRangeCount;
	UnsignedInt maximumGrainSize;
};

OrdinaryPathRuntimeMetrics GetOrdinaryPathRuntimeMetrics();
void ResetOrdinaryPathRuntimeMetrics();

// How close is close enough when moving.

#define PATHFIND_CLOSE_ENOUGH 1.0f
#define PATH_MAX_PRIORITY 0x7FFFFFFF

#define INFANTRY_MOVES_THROUGH_INFANTRY

#if !RETAIL_COMPATIBLE_PATHFINDING
#undef RETAIL_COMPATIBLE_PATHFINDING_ALLOCATION
#endif

  typedef UnsignedShort zoneStorageType;


//----------------------------------------------------------------------------------------------------------

/**
 * PathNodes are used to create a final Path to return from the
 * pathfinder.  Note that these are not used during the A* search.
 */
class PathNode : public MemoryPoolObject
{
public:
	PathNode();

	Coord3D *getPosition() { return &m_pos; }			///< return position of this node
	const Coord3D *getPosition() const { return &m_pos; }			///< return position of this node
	void setPosition( const Coord3D *pos ) { m_pos = *pos; }	///< set the position of this path node

	const Coord3D *computeDirectionVector();			///< compute direction to next node

	PathNode *getNext() { return m_next; }				///< return next node in the path
	PathNode *getPrevious() { return m_prev; }		///< return previous node in the path
	const PathNode *getNext() const { return m_next; }				///< return next node in the path
	const PathNode *getPrevious() const { return m_prev; }		///< return previous node in the path

	PathfindLayerEnum getLayer() const { return m_layer; }				///< return layer of this node.
	void setLayer( PathfindLayerEnum layer ) { m_layer = layer; }	///< set the layer of this path node

	void setNextOptimized( PathNode *node );

	PathNode *getNextOptimized(Coord2D* dir = nullptr, Real* dist = nullptr)  	///< return next node in optimized path
	{
		if (dir)
			*dir = m_nextOptiDirNorm2D;
		if (dist)
			*dist = m_nextOptiDist2D;
		return m_nextOpti;
	}

	const PathNode *getNextOptimized(Coord2D* dir = nullptr, Real* dist = nullptr) const  	///< return next node in optimized path
	{
		if (dir)
			*dir = m_nextOptiDirNorm2D;
		if (dist)
			*dist = m_nextOptiDist2D;
		return m_nextOpti;
	}

	void setCanOptimize(Bool canOpt) { m_canOptimize = canOpt;}
	Bool getCanOptimize() const { return m_canOptimize;}

	/// given a list, prepend this node, return new list
	PathNode *prependToList( PathNode *list );

	/// given a list, append this node, return new list.  slow implementation.
	/// @todo optimize this
	PathNode *appendToList( PathNode *list );

	/// given a node, append to this node
	void append( PathNode *list );

public:
	mutable Int					m_id; // Used in Path::xfer() to save & recreate the path list.

private:
	MEMORY_POOL_GLUE_WITH_USERLOOKUP_CREATE( PathNode, "PathNodePool"  );		///< @todo Set real numbers for mem alloc

	PathNode*						m_nextOpti;													///< next node in the optimized path
	PathNode*						m_next;															///< next node in the path
	PathNode*						m_prev;															///< previous node in the path
	Coord3D							m_pos;															///< position of node in space
	PathfindLayerEnum		m_layer;														///< Layer for this section.
	Bool								m_canOptimize;											///< True if this cell can be optimized out.

	Real								m_nextOptiDist2D;										///< if nextOpti is nonnull, the dist to it.
	Coord2D							m_nextOptiDirNorm2D;								///< if nextOpti is nonnull, normalized dir vec towards it.

};

// this doesn't actually seem to be a particularly useful win,
// performance-wise, so I didn't enable it. (srj)
#define NO_CPOP_STARTS_FROM_PREV_SEG

struct ClosestPointOnPathInfo
{
	Real								distAlongPath;
	Coord3D							posOnPath;
	PathfindLayerEnum		layer;
};

/**
 * This class encapsulates a "path" returned by the Pathfinder.
 */
class Path : public MemoryPoolObject, public Snapshot
{
public:
	Path();

	PathNode *getFirstNode() { return m_path; }
	PathNode *getLastNode() { return m_pathTail; }

	void updateLastNode( const Coord3D *pos );

	void prependNode( const Coord3D *pos, PathfindLayerEnum layer );				///< Create a new node at the head of the path
	void appendNode( const Coord3D *pos, PathfindLayerEnum layer );				///< Create a new node at the end of the path
	void setBlockedByAlly(Bool blocked) {m_blockedByAlly = blocked;}
	Bool getBlockedByAlly() {return m_blockedByAlly;}
	void optimize( const Object *obj, LocomotorSurfaceTypeMask acceptableSurfaces, Bool blocked );			///< Optimize the path to discard redundant nodes

	void optimizeGroundPath( Bool crusher, Int diameter );			///< Optimize the ground path to discard redundant nodes

	/// Given a location, return nearest location on path, and along-path dist to end as function result
	void computePointOnPath( const Object *obj, const LocomotorSet& locomotorSet, const Coord3D& pos, ClosestPointOnPathInfo& out);

	/// Given a location, return nearest location on path, and along-path dist to end as function result
	void peekCachedPointOnPath( Coord3D& pos ) const {pos = m_cpopOut.posOnPath;}

	/// Given a flight path, compute the distance to goal (0 if we are past it) & return the goal pos.
	Real computeFlightDistToGoal( const Coord3D *pos, Coord3D& goalPos );

	/// Given a location, return closest location on path, and along-path dist to end as function result
	void markOptimized() {m_isOptimized = true;}

protected:
	// snapshot interface
	virtual void crc( Xfer *xfer ) override;
	virtual void xfer( Xfer *xfer ) override;
	virtual void loadPostProcess() override;

protected:
	enum {MAX_CPOP=20};			///< Max times we will return the cached cpop.
	MEMORY_POOL_GLUE_WITH_USERLOOKUP_CREATE( Path, "PathPool" );							///< @todo Set real numbers for mem alloc

	PathNode*		m_path;															///< The list of PathNode objects that define the path
	PathNode*		m_pathTail;
	Bool				m_isOptimized;											///< True if the path has been optimized
	Bool				m_blockedByAlly;										///< An ally needs to move off of this path.
	// caching info for computePointOnPath.
	Bool										m_cpopValid;
	Int											m_cpopCountdown;				///< We only return the same cpop MAX_CPOP times.  It is occasionally possible to get stuck.
	Coord3D									m_cpopIn;
	ClosestPointOnPathInfo	m_cpopOut;
	const PathNode*					m_cpopRecentStart;
};

//----------------------------------------------------------------------------------------------------------

// See GameType.h for
// enum {LAYER_INVALID = 0, LAYER_GROUND = 1, LAYER_TOP=2 };

// Fits in 4 bits for now
enum {MAX_WALL_PIECES = 128};

#ifdef RTS_HAVE_COMPACT_ROUTE
using PathfindRouteRecord = PathfindCompactRoute<PathfindCellInfo, PathfindCell, ICoord2D, ObjectID, INVALID_ID>;
#endif

class PathfindCellInfo
#ifdef RTS_HAVE_COMPACT_ROUTE
	: protected PathfindRouteRecord
#endif
{
	friend class PathfindCell;
	friend class PathfindCellList;
public:
#if RETAIL_COMPATIBLE_PATHFINDING
	static void forceCleanPathFindCellInfos();
#endif
	static void allocateCellInfos();
	static void releaseCellInfos();
	static Bool hasCellInfos() { return s_infoArray != nullptr; }
#if defined(_M_X64) && RTS_ZEROHOUR
	static unsigned diagnosticPoolOffset() { return static_cast<unsigned>(reinterpret_cast<size_t>(s_infoArray) & 63u); }
#endif
	static UnsignedInt countFreeCellInfos();

	static PathfindCellInfo * getACellInfo(PathfindCell *cell, const ICoord2D &pos);
	static void releaseACellInfo(PathfindCellInfo *theInfo);

protected:
	static PathfindCellInfo *takeFreeCellInfo();
	static PathfindCellInfo *claimCellInfo(PathfindCell *cell, const ICoord2D &pos);
	static PathfindCellInfo *s_infoArray;
	static PathfindCellInfo *s_firstFree;							///<
	static UnsignedInt s_freeCount;

#ifdef RTS_HAVE_COMPACT_ROUTE
	friend PathfindRouteRecord;
	static ObjectIDs *s_objectIDs;
#else
	PathfindCellInfo *previousOpen() const { return m_prevOpen; }
	PathfindCellInfo *pathParent() const { return m_pathParent; }
	void setPreviousOpen(PathfindCellInfo *info) { m_prevOpen = info; }
	void setPathParent(PathfindCellInfo *info) { m_pathParent = info; }
	const PathfindCellInfo &objectIDs() const { return *this; }
	PathfindCellInfo &editObjectIDs() { return *this; }

	PathfindCellInfo *m_nextOpen, *m_prevOpen;						///< for A* "open" list, shared by closed list

	PathfindCellInfo *m_pathParent;												///< "parent" cell from pathfinder
	PathfindCell *m_cell;															///< Cell this info belongs to currently.

	UnsignedShort m_totalCost, m_costSoFar;	///< cost estimates for A* search

	/// have to include cell's coordinates, since cells are often accessed via pointer only
	ICoord2D m_pos;

	ObjectID m_goalUnitID; ///< The objectID of the ground unit whose goal this is.
	ObjectID m_posUnitID;  ///< The objectID of the ground unit that is occupying this cell.
	ObjectID m_goalAircraftID; ///< The objectID of the aircraft whose goal this is.

	ObjectID m_obstacleID;	///< the object ID who overlaps this cell

	UnsignedInt m_isFree:1;
	UnsignedInt m_blockedByAlly:1;///< True if this cell is blocked by an allied unit.
	UnsignedInt m_obstacleIsFence:1;///< True if occupied by a fence.
	UnsignedInt m_obstacleIsTransparent:1;///< True if obstacle is transparent (undefined if obstacleid is invalid)
	/// @todo Do we need both mark values in this cell?  Can't store a single value and compare it?
	UnsignedInt m_open:1;													///< place for marking this cell as on the open list
	UnsignedInt m_closed:1;												///< place for marking this cell as on the closed list
#ifdef RTS_HAVE_PATH_BUCKETS
	// Ray relaxation changes m_totalCost before unlinking a live node.
	// Retain its insertion key in the remaining flag storage.
	UnsignedInt m_openBucketCost:16;
#if defined(RTS_TEST_PATH_BUCKETS) || (defined(_M_X64) && RTS_ZEROHOUR)
	// Fresh page inserts alone certify a unit step, encoded as 1..8.
	// Zero leaves the predecessor lookup and layer-turn rules live.
	UnsignedInt m_routeStep:4;
#endif
#endif
#endif // RTS_HAVE_COMPACT_ROUTE
};

// TheSuperHackers @info The PathfindCellList class acts as a new management class for the pathfindcell open and closed lists
class PathfindCellList
{
	friend class PathfindCell;

public:
	PathfindCellList() : m_head(nullptr), m_tail(nullptr) {}

#if RETAIL_COMPATIBLE_PATHFINDING
	void reset(PathfindCell* newHead = nullptr) {
		m_head = newHead;
#else
	void reset() {
		m_head = nullptr;
#endif
		m_tail = nullptr;
		m_directory.reset();
#ifdef RTS_HAVE_PATH_BUCKETS
		m_streamKey = StreamOff;
#if defined(RTS_TEST_PATH_BUCKETS) || (defined(_M_X64) && RTS_ZEROHOUR)
		// Forced map/pool resets can already have discarded the owners.
		m_journalLive = -1;
#endif
		endCloseHints();
#endif
	}

#ifdef RTS_HAVE_PATH_BUCKETS
	// After migration the bucket already owns a pointer to the first info
	// record. Keep its exact 16-bit key instead of following info -> cell ->
	// info on every head change. noKey represents a temporary empty queue.
	bool beginSearchStream()
	{
		if (!m_head || !m_directory.m_buckets)
			return false;
		m_streamKey = m_directory.firstKey();
		m_head = nullptr;
		return true;
	}

	PathfindCell *popStreamHead()
	{
		PathfindCellInfo *info = takeStreamHead();
		info->m_nextOpen = nullptr;
		return info->m_cell;
	}

private:
	// Both callers consume the same FIFO head. The ordinary pop clears
	// the link, while a frontier pop can replace it with the closed head.
	PathfindCellInfo *takeStreamHead()
	{
		DEBUG_ASSERTCRASH(m_streamKey < PathfindOpenDirectory::noKey, ("Empty search stream."));
		PathfindOpenDirectory::Bucket &bucket = m_directory.m_buckets[m_streamKey];
		PathfindCellInfo *info = bucket.first;
		DEBUG_ASSERTCRASH(info && info->m_open && !info->m_closed && !info->previousOpen() &&
			info->m_openBucketCost == m_streamKey, ("Invalid search stream head."));
		PathfindCell *cell = info->m_cell;
		prefetch(cell);
		if (info->pathParent())
			prefetchInfo(info->pathParent());
		bucket.first = info->m_nextOpen;
		if (bucket.first) {
			bucket.first->setPreviousOpen(nullptr);
		} else {
			bucket.last = nullptr;
			m_directory.vacate(m_streamKey);
			advanceStream();
		}
		info->m_open = false;
		return info;
	}

	// Both fixed insertion sorts place equal costs in FIFO order. The
	// non-streaming caller must also update its cell head on a new key.
	bool appendBucket(PathfindCellInfo *info)
	{
		const unsigned key = info->m_totalCost;
		PathfindOpenDirectory::Bucket &bucket = m_directory.m_buckets[key];
		info->m_openBucketCost = key;
		info->m_open = true;
		info->m_closed = false;
		info->m_nextOpen = nullptr;
		info->setPreviousOpen(bucket.last);
		return linkBucket(bucket, key, info);
	}

	// Both append paths have initialized the record, including its
	// predecessor. Publish it in the same FIFO and minimum-key order.
	bool linkBucket(PathfindOpenDirectory::Bucket &bucket, unsigned key, PathfindCellInfo *info)
	{
		const bool first = bucket.last == nullptr;
		if (bucket.last) {
			bucket.last->m_nextOpen = info;
		} else {
			m_directory.occupy(key);
			bucket.first = info;
			if (m_streamKey != StreamOff && key < m_streamKey)
				m_streamKey = key;
		}
		bucket.last = info;
		return first && m_streamKey == StreamOff;
	}

public:
#if defined(RTS_TEST_PATH_BUCKETS) || (defined(_M_X64) && RTS_ZEROHOUR)
	// The real append still reads the live tail after allocation. Hint
	// only the line containing its next link. The 16-bit bucket key is
	// unchanged by truncating the path cost before adding the heuristic.
	void prefetchRouteTail(unsigned total) const
	{
		if (m_streamKey < PathfindOpenDirectory::noKey) {
			const PathfindCellInfo *tail = m_directory.m_buckets[static_cast<unsigned short>(total)].last;
			if (tail)
				prefetch(tail);
		}
	}

	// Warm likely inputs while the current parent is still being expanded.
	// The minimum may change in a layer transition, a ray or an insert.
	// No prediction is retained. The next pop always uses the live key.
	template<class Hint>
	void prefetchNavHead(Hint hint) const
	{
		if (m_streamKey < PathfindOpenDirectory::noKey) {
			const PathfindCellInfo *next = m_directory.m_buckets[m_streamKey].first;
			prefetch(next->m_cell);
			if (next->pathParent())
				prefetchInfo(next->pathParent());
			hint(next->m_cell, next->m_pos);
		}
		// rememberClose warms the free head. A clear prefix commonly needs
		// two records. The parent links the unused pool in allocation order.
		PathfindCellInfo *head = PathfindCellInfo::s_firstFree;
		if (head && head->pathParent())
			prefetchInfo(head->pathParent());
	}

	void prefetchNavHead() const
	{
		prefetchNavHead([](PathfindCell *, const ICoord2D &) {});
	}

	// Read just the live FIFO head. Match getXIndex/getYIndex narrowing,
	// including on the boundary handoff to an ordinary layer expansion.
	PathfindCell *peekRouteHead(int &x, int &y) const
	{
		if (m_streamKey >= PathfindOpenDirectory::noKey)
			return nullptr;
		const PathfindCellInfo *info = m_directory.m_buckets[m_streamKey].first;
		x = static_cast<UnsignedShort>(info->m_pos.x);
		y = static_cast<UnsignedShort>(info->m_pos.y);
		return info->m_cell;
	}

	// Read the price and certified unit step from the very same FIFO
	// record. A zero step keeps the full predecessor calculation live.
	PathfindCell *peekDryHead(int &x, int &y, unsigned &cost, unsigned &incoming) const
	{
		if (m_streamKey >= PathfindOpenDirectory::noKey)
			return nullptr;
		const PathfindCellInfo *info = m_directory.m_buckets[m_streamKey].first;
		x = static_cast<UnsignedShort>(info->m_pos.x);
		y = static_cast<UnsignedShort>(info->m_pos.y);
		cost = info->m_costSoFar;
		incoming = info->pathParent() && info->m_routeStep <= 8 ? info->m_routeStep : 0;
		return info->m_cell;
	}

	// Only the current minimum's cost word is known to be published.
	// After a tie, the next FIFO record precedes every higher bucket.
	template<class Head>
	unsigned gatherRouteHeads(Head *heads, unsigned limit) const
	{
		if (m_streamKey >= PathfindOpenDirectory::noKey)
			return 0;
		auto bits = m_directory.m_index->costs[m_streamKey >> 6];
		unsigned count = 0;
		while (bits && count < limit) {
			const unsigned key = (m_streamKey & ~63u) + PathfindOpenDirectory::lowest(bits);
			const auto &bucket = m_directory.m_buckets[key];
			Head &h = heads[count];
			h.key = key;
			h.info = bucket.first;
			if (!h.info || h.info->m_isFree)
				break;
			h.parent = h.info->m_cell;
			h.x = static_cast<UnsignedShort>(h.info->m_pos.x);
			h.y = static_cast<UnsignedShort>(h.info->m_pos.y);
			++count;
			if (bucket.first != bucket.last)
				break;
			bits &= bits - 1;
		}
		return count;
	}

	// A free predecessor may be reclaimed by an earlier sibling. Do
	// not follow its old cell pointer, even for a speculative turn.
	template<class Head>
	bool readRoutePredecessor(Head &h) const
	{
		if (h.parent->m_info != h.info)
			return false;
		const auto *previous = h.info->pathParent();
		if (previous && previous->m_isFree)
			return false;
		h.previous = previous ? previous->m_cell : nullptr;
		return !previous || (h.previous && h.previous->m_info == previous);
	}

	template<class Head>
	bool matchesRouteHead(const Head &h) const
	{
		return m_streamKey == h.key && m_streamKey < PathfindOpenDirectory::noKey &&
			m_directory.m_buckets[m_streamKey].first == h.info &&
			h.info->m_cell == h.parent && h.parent->m_info == h.info;
	}

	// Only the full zero-origin summary has a common stride for every
	// column. Hint the next ring while processing this parent's inserts.
	// The queue can change underneath the prediction. No address is saved.
	template<class Cell>
	void prefetchRouteHead(Cell **map, const unsigned char *ground, int hiX, int stride) const
	{
		prefetchNavHead([&](PathfindCell *next, const ICoord2D &pos) {
			const int x = pos.x, y = pos.y;
			if (x <= 0 || y <= 0 || x >= hiX || y >= stride - 1 || &map[x][y] != next)
				return;
			const unsigned char *center = ground + x * stride + y;
			prefetch(center - stride);
			prefetch(center);
			prefetch(center + stride);
			prefetch(&map[x-1][y]);
			prefetch(&map[x+1][y]);
		});
	}

	// Only the minimum's word is known to be published. Adjacent words
	// can still contain stale bits, including across search boundaries.
	template<class Window>
	void prefetchRouteWindow(Window &window) const
	{
		if (m_streamKey >= PathfindOpenDirectory::noKey) {
			window.reset();
			return;
		}
		const PathfindCellInfo *next = m_directory.m_buckets[m_streamKey].first->m_nextOpen;
		if (next) {
			prefetch(next);
			++window.ties;
		}
		window.visit(m_streamKey, m_directory.m_index->costs[m_streamKey >> 6],
			m_directory.m_buckets + (m_streamKey & ~63u),
			[](const PathfindCellInfo *info) { prefetch(info); });
	}
#endif

#if defined(RTS_TEST_PATH_BUCKETS) || (defined(_M_X64) && RTS_ZEROHOUR)
	// Only an empty, allocated stream can become authoritative. Until
	// then the existing intrusive list remains the complete closed list.
	void beginCloseJournal()
	{
		if (m_hintCount == 0 && m_hints)
			m_journalLive = 0;
	}
#endif

	void endCloseHints()
	{
#if defined(RTS_TEST_PATH_BUCKETS) || (defined(_M_X64) && RTS_ZEROHOUR)
		if (m_journalLive >= 0)
			retireCloseJournal(false);
#endif
		m_hintCount = -1;
	}

	~PathfindCellList()
	{
#ifndef MEMORYPOOL_OVERRIDE_MALLOC
		std::free(m_hints);
#endif
	}

	void beginCloseHints()
	{
		endCloseHints();
#ifndef MEMORYPOOL_OVERRIDE_MALLOC
		if (!m_hints)
			m_hints = static_cast<CloseHint *>(std::malloc(sizeof(CloseHint) * HintCapacity));
		if (m_hints)
			m_hintCount = 0;
#endif
	}
#endif

	PathfindCell* getHead() const
	{
#ifdef RTS_HAVE_PATH_BUCKETS
		if (m_streamKey < PathfindOpenDirectory::noKey)
			return m_directory.m_buckets[m_streamKey].first->m_cell;
#if defined(RTS_TEST_PATH_BUCKETS) || (defined(_M_X64) && RTS_ZEROHOUR)
		// A whole-list observer must see both directions of every link.
		if (m_journalLive >= 0)
			retireCloseJournal(false);
#endif
#endif
		return m_head;
	}

	Bool empty() const
	{
#ifdef RTS_HAVE_PATH_BUCKETS
		if (m_streamKey < PathfindOpenDirectory::noKey)
			return false;
#if defined(RTS_TEST_PATH_BUCKETS) || (defined(_M_X64) && RTS_ZEROHOUR)
		if (m_journalLive > 0)
			return false;
#endif
#endif
		return m_head == nullptr;
	}

	Bool canReverseSort(PathfindCell& currentCell) const;

private:
	mutable PathfindCell* m_head;
	PathfindCell* m_tail;
	PathfindOpenDirectory m_directory;

#ifdef RTS_HAVE_PATH_BUCKETS
	// Record addresses in pop order. The live closed list runs backwards
	// through a subsequence of this stream because a ray may reopen a cell.
	// Before following a hint's links, the frontier drain validates both
	// addresses against the live head and cursor, including list membership.
	struct CloseHint { PathfindCell *cell; PathfindCellInfo *info; };
	enum { HintCapacity = 196608, LookAhead = 16 };
	CloseHint *m_hints = nullptr;
	int m_hintCount = -1;
#if defined(RTS_TEST_PATH_BUCKETS) || (defined(_M_X64) && RTS_ZEROHOUR)
	// -1 means hints only. Otherwise m_head holds the linked prefix and
	// the last close of each still-closed journal member is authoritative.
	mutable int m_journalLive = -1;
	void retireCloseJournal(bool drained) const;

	const CloseHint &journalEntry(int i) const
	{
		if (i >= LookAhead) {
			const CloseHint &ahead = m_hints[i - LookAhead];
			prefetch(ahead.cell);
			prefetchInfo(ahead.info);
		}
		return m_hints[i];
	}
#endif
	enum { StreamOff = PathfindOpenDirectory::noKey + 1 };
	unsigned m_streamKey = StreamOff;

	void advanceStream()
	{
		m_streamKey = m_directory.afterMinimum(m_streamKey);
		if (m_streamKey < PathfindOpenDirectory::noKey)
			prefetchInfo(m_directory.m_buckets[m_streamKey].first);
	}

	static void prefetch(const void *address)
	{
#if defined(RTS_TEST_PATH_BUCKETS)
		testPathPrefetch(address);
#elif defined(_M_X64)
		_mm_prefetch(static_cast<const char *>(address), _MM_HINT_T0);
#endif
	}

	static void prefetchInfo(PathfindCellInfo *info)
	{
		// The first link and the flags can occupy different cache lines.
		prefetch(info);
		prefetch(reinterpret_cast<const char *>(info) + sizeof(*info) - 1);
	}

	void rememberClose(PathfindCell *cell, PathfindCellInfo *info, PathfindCellInfo *nextFree)
	{
		if (m_hintCount < 0)
			return;
		if (nextFree)
			prefetchInfo(nextFree);
		// On unusually many reopens keep just the latest suffix.
		if (m_hintCount == HintCapacity)
			m_hintCount = 0;
		m_hints[m_hintCount++] = { cell, info };
	}

	void prefetchClosed()
	{
		while (m_hintCount > LookAhead) {
			if (m_hints[--m_hintCount].cell == m_head) {
				const CloseHint &future = m_hints[m_hintCount - LookAhead];
				prefetch(future.cell);
				prefetchInfo(future.info);
				break;
			}
		}
	}
#endif
};

/**
 * This represents one cell in the pathfinding grid.
 * These cells categorize the world into idealized cellular states,
 * and are also used for efficient A* pathfinding.
 * @todo Optimize memory usage of pathfind grid.
 */
class PathfindCell
{
public:

	enum CellType
	{
		CELL_CLEAR		= 0x00,									///< clear, unobstructed ground
		CELL_WATER		= 0x01,									///< water area
		CELL_CLIFF		= 0x02,									///< steep altitude change
		CELL_RUBBLE		= 0x03,									///< Cell is occupied by rubble.
		CELL_OBSTACLE	= 0x04,									///< Occupied by a structure
		CELL_BRIDGE_IMPASSABLE = 0x05,				///< Piece of a bridge that is impassable.
		CELL_IMPASSABLE = 0x06								///< Just plain impassable except for aircraft.
	};

	enum CellFlags
	{
		NO_UNITS		= 0x00,						///< No units in this cell.
		UNIT_GOAL		= 0x01,						///< A unit is heading to this cell.
		UNIT_PRESENT_MOVING	= 0x02,		///< A unit is moving through this cell.
		UNIT_PRESENT_FIXED	= 0x03,		///< A unit is stationary in this cell.
		UNIT_GOAL_OTHER_MOVING	= 0x05		///< A unit is moving through this cell, and another unit has this as it's goal.
	};

	/// reset the cell
	void reset();

	PathfindCell();
	~PathfindCell();

	Bool setTypeAsObstacle( Object *obstacle, Bool isFence, const ICoord2D &pos );				///< flag this cell as an obstacle, from the given one
	Bool removeObstacle( Object *obstacle );				///< unflag this cell as an obstacle, from the given one
	void setType( CellType type );	///< set the cell type
	CellType getType() const { return (CellType)m_type; }				///< get the cell type
	CellFlags getFlags() const { return (CellFlags)m_flags; }				///< get the cell type
	Bool isAircraftGoal() const {return m_aircraftGoal != 0;}

	Bool isObstaclePresent( ObjectID objID ) const;					///< return true if the given object ID is registered as an obstacle in this cell
#if RETAIL_COMPATIBLE_PATHFINDING_ALLOCATION
	// TheSuperHackers @info isObstructionInvalid() and clearObstruction() only used during retail compatible pathfinding failover cleanup
	Bool isObstructionInvalid() const { return m_obstacleID != INVALID_ID && m_info == nullptr && (m_type == CELL_OBSTACLE || m_type == CELL_IMPASSABLE); }
	void clearObstruction() { m_type = CELL_CLEAR; m_obstacleID = INVALID_ID; m_obstacleIsFence = false; m_obstacleIsTransparent = false; }
#endif

	inline Bool isObstacleTransparent() const;
	inline Bool isObstacleFence() const;

	/// Return estimated cost from given cell to reach goal cell
	UnsignedInt costToGoal( PathfindCell *goal );

	UnsignedInt costToHierGoal( PathfindCell *goal );

	UnsignedInt costSoFar( PathfindCell *parent );

#if RETAIL_COMPATIBLE_PATHFINDING
	// Forward insertion sort that is 100% retail compatible
	void forwardInsertionSortRetailCompatible(PathfindCellList& list);
#endif

	// Forward insertion sort, in ascending cost order
	void forwardInsertionSort(PathfindCellList& list, PathfindCell *after = nullptr);

	// Reverse insertion sort, in ascending cost order
	void reverseInsertionSort(PathfindCellList& list);

#ifdef RTS_HAVE_PATH_BUCKETS
	static bool beginOpenBuckets(PathfindCellList &list);
	static void finishOpenBuckets(PathfindCellList &list);
#if defined(RTS_TEST_PATH_BUCKETS) || (defined(_M_X64) && RTS_ZEROHOUR)
	static PathfindCell *popFrontier(PathfindCellList &open, PathfindCellList &closed,
		PathfindCell *goal, PathfindCellInfo *&previous);
	bool putOnFrontier(PathfindCellList &list);
	inline unsigned getRouteStep() const { return m_info && m_info->pathParent() && m_info->m_routeStep <= 8 ? m_info->m_routeStep : 0; }
	inline void rememberRouteStep(unsigned direction) { m_info->m_routeStep = direction + 1; }
	bool openFreshOnFrontier(PathfindCellList &list, const ICoord2D &pos,
		PathfindCell *parent, unsigned cost, unsigned remaining, int &cellCount);
#ifdef RTS_HAVE_COMPACT_ROUTE
	bool openDryOnFrontier(PathfindCellList &list, const ICoord2D &pos,
		PathfindCell *parent, unsigned cost, unsigned remaining, int &cellCount, unsigned direction);
#endif
#endif
#endif

	/// put self on "open" list in ascending cost order
	void putOnSortedOpenList(PathfindCellList &list);

	/// remove self from "open" list
	void removeFromOpenList( PathfindCellList &list );

	/// put self on "closed" list, return new list
	void putOnClosedList( PathfindCellList &list );

	/// remove self from "closed" list
	void removeFromClosedList( PathfindCellList &list );

	/// remove all cells from closed list.
	static Int releaseClosedList( PathfindCellList &list );

	/// remove all cells from closed list.
	static Int releaseOpenList( PathfindCellList &list );

	// Traverse a closed list starting from its owner's getHead(), which
	// restores the links of deferred frontier entries before returning.
	inline PathfindCell *getNextOpen() {return m_info->m_nextOpen?m_info->m_nextOpen->m_cell: nullptr;}
	inline PathfindCell *getPrevOpen() {return m_info->previousOpen()?m_info->previousOpen()->m_cell: nullptr;}

	inline UnsignedShort getXIndex() const {return m_info->m_pos.x;}
	inline UnsignedShort getYIndex() const {return m_info->m_pos.y;}

	inline Bool isBlockedByAlly() const;
	inline void setBlockedByAlly(Bool blocked);

	inline Bool getOpen() const {return m_info->m_open;}
	inline Bool getClosed() const {return m_info->m_closed;}
	inline UnsignedInt getCostSoFar() const {return m_info->m_costSoFar;}
	inline UnsignedInt getTotalCost() const {return m_info->m_totalCost;}

	inline UnsignedInt getTotalCostDifference(PathfindCell& other) const;

	inline void setCostSoFar(UnsignedInt cost) { if( m_info ) m_info->m_costSoFar = cost;}
	inline void setTotalCost(UnsignedInt cost) { if( m_info ) m_info->m_totalCost = cost;}

	void setParentCell(PathfindCell* parent);
	void clearParentCell();
	void setParentCellHierarchical(PathfindCell* parent);
	inline PathfindCell* getParentCell() const {return m_info ? m_info->pathParent() ? m_info->pathParent()->m_cell : nullptr : nullptr;}

	Bool startPathfind( PathfindCell *goalCell );
	Bool getPinched() const {return m_pinched;}
	void setPinched(Bool pinch) {m_pinched = pinch;	}

	Bool allocateInfo(const ICoord2D &pos);
	void releaseInfo();
	Bool hasInfo() const {return m_info!=nullptr;}
	zoneStorageType getZone() const {return m_zone;}
	void setZone(zoneStorageType zone) {m_zone = zone;}
	void setGoalUnit(ObjectID unit, const ICoord2D &pos );
	void setGoalAircraft(ObjectID unit, const ICoord2D &pos );
	void setPosUnit(ObjectID unit, const ICoord2D &pos );
	inline ObjectID getGoalUnit() const {ObjectID id = m_info?m_info->objectIDs().m_goalUnitID:INVALID_ID; return id;}
	inline ObjectID getGoalAircraft() const {ObjectID id = m_info?m_info->objectIDs().m_goalAircraftID:INVALID_ID; return id;}
	inline ObjectID getPosUnit() const {ObjectID id = m_info?m_info->objectIDs().m_posUnitID:INVALID_ID; return id;}

	inline ObjectID getObstacleID() const;

	void setLayer( PathfindLayerEnum layer ) { m_layer = layer; }	///< set the cell layer
	PathfindLayerEnum getLayer() const { return (PathfindLayerEnum)m_layer; }				///< get the cell layer

	void setConnectLayer( PathfindLayerEnum layer ) { m_connectsToLayer = layer; }	///< set the cell layer	connect id
	PathfindLayerEnum getConnectLayer() const { return (PathfindLayerEnum)m_connectsToLayer; }				///< get the cell layer connect id

private:
#if defined(RTS_TEST_PATH_BUCKETS) || (defined(_M_X64) && RTS_ZEROHOUR)
	friend class PathfindCellList;
#endif
	PathfindCellInfo *m_info;
	ObjectID m_obstacleID;	                  ///< the object ID who overlaps this cell
	UnsignedInt m_blockedByAlly : 1;          ///< True if this cell is blocked by an allied unit.
	UnsignedInt m_obstacleIsFence : 1;        ///< True if occupied by a fence.
	UnsignedInt m_obstacleIsTransparent : 1;  ///< True if obstacle is transparent (undefined if obstacleid is invalid)

	zoneStorageType m_zone : 14;              ///< Zone. Each zone is a set of adjacent terrain type.  If from & to in the same zone, you can successfully pathfind.  If not,
	                                          /// you still may be able to if you can cross multiple terrain types.
	UnsignedShort m_aircraftGoal : 1;         ///< This is an aircraft goal cell.
	UnsignedShort m_pinched : 1;              ///< This cell is surrounded by obstacle cells.
	UnsignedByte m_type : 4;                  ///< what type of cell terrain this is.
	UnsignedByte m_flags : 4;                 ///< what type of units are in or moving through this cell.
	UnsignedByte m_connectsToLayer : 4;       ///< This cell can pathfind onto this layer, if > LAYER_TOP.
	UnsignedByte m_layer : 4;                 ///< Layer of this cell.
};

typedef PathfindCell *PathfindCellP;


// how close a unit has to be in z to interact with the layer.
#define LAYER_Z_CLOSE_ENOUGH_F 10.0f
/**
 * This class represents a bridge in the map. This is effectively
 * a sub-rectangle of the big pathfind map.
 */
class PathfindLayer
{
public:
	PathfindLayer();
	~PathfindLayer();
public:
	void reset();
	Bool init(Bridge *theBridge, PathfindLayerEnum layer);
	void allocateCells(const IRegion2D *extent);
	void allocateCellsForWallLayer(const IRegion2D *extent, ObjectID *wallPieces, Int numPieces);
	void classifyCells();
	void classifyWallCells(ObjectID *wallPieces, Int numPieces);
	Bool setDestroyed(Bool destroyed);
	Bool isUnused(); // True if it doesn't contain a bridge.
	Bool isDestroyed() {return m_destroyed;} // True if it has been destroyed.
	PathfindCell *getCell(Int x, Int y);
	Int getZone() {return m_zone;}
	void setZone(Int zone) {m_zone = zone;}
	void applyZone(); // Propagates m_zone to all cells.
	void getStartCellIndex(ICoord2D *start) {*start = m_startCell;}
	void getEndCellIndex(ICoord2D *end) {*end = m_endCell;}

	ObjectID getBridgeID();
	Bool connectsZones(PathfindZoneManager *zm, const LocomotorSet& locomotorSet,Int zone1, Int zone2);
	Bool isPointOnWall(ObjectID *wallPieces, Int numPieces, const Coord3D *pt);

#if defined(RTS_DEBUG)
	void doDebugIcons() ;
#endif
protected:
	void classifyLayerMapCell( Int i, Int j , PathfindCell *cell, Bridge *theBridge);
	void classifyWallMapCell( Int i, Int j, PathfindCell *cell , ObjectID *wallPieces, Int numPieces);

private:
	PathfindCell *m_blockOfMapCells;		///< Pathfinding map - contains iconic representation of the map
	PathfindCell **m_layerCells;		///< Pathfinding map indexes - contains matrix indexing into the map.
	Int m_width;		// Number of cells in x
	Int m_height;		// Number of cells in y
	Int m_xOrigin;	// Index of first cell in x
	Int m_yOrigin;	// Index of first cell in y
	ICoord2D m_startCell; // pathfind cell indexes for center cell on the from side.
	ICoord2D m_endCell; // pathfind cell indexes for center cell on the to side.

	PathfindLayerEnum m_layer;
	Int m_zone;			// Whole bridge is in same zone.
	Bridge *m_bridge; // Corresponding bridge in TerrainLogic.
	Bool m_destroyed;


};


#define PATHFIND_CELL_SIZE		10
#define PATHFIND_CELL_SIZE_F	10.0f

enum
{
	PATHFIND_QUEUE_LEN = 512,
	PATHFIND_QUEUE_MEMBERSHIP_LEN = 1024,
	PATHFIND_QUEUE_MEMBERSHIP_EMPTY = -1
};

struct PathfindRequestMembershipEntry
{
	ObjectID objectID;
	Int queueSlot;
};

struct TCheckMovementInfo;

/**
 * This class is a helper class for zone manager.  It maintains information regarding the
 * LocomotorSurfaceTypeMask equivalencies within a ZONE_BLOCK_SIZE x ZONE_BLOCK_SIZE area of
 * cells.  This is used in hierarchical pathfinding to find the best coarse path at the
 * block level.
 */
class ZoneBlock
{
public:
	ZoneBlock();
	~ZoneBlock();  // not virtual, please don't override without making virtual.  jba.

	void blockCalculateZones(	PathfindCell **map, PathfindLayer layers[], const IRegion2D &bounds);	///< Does zone calculations.
	zoneStorageType getEffectiveZone(LocomotorSurfaceTypeMask acceptableSurfaces, Bool crusher, zoneStorageType zone) const;

	void clearMarkedPassable() {m_markedPassable = false;}
	Bool isPassable() {return m_markedPassable;}
	void setPassable(Bool pass) {m_markedPassable = pass;}

	Bool getInteractsWithBridge() const {return m_interactsWithBridge;}
	void setInteractsWithBridge(Bool interacts) {m_interactsWithBridge = interacts;}

protected:
	void allocateZones();
	void freeZones();

protected:
	ICoord2D		m_cellOrigin;

	zoneStorageType m_firstZone; // First zone in this block.
	UnsignedShort m_numZones;	 // Number of zones in this block.  If == 1, there is only one zone, and
														 // no zone equivalency arrays will be allocated.

	UnsignedShort m_zonesAllocated;
	zoneStorageType *m_groundCliffZones;
	zoneStorageType *m_groundWaterZones;
	zoneStorageType *m_groundRubbleZones;
	zoneStorageType *m_crusherZones;
	Bool					m_interactsWithBridge;
	Bool					m_markedPassable;
};
typedef ZoneBlock *ZoneBlockP;

/**
 * This class manages the zones in the map.  A zone is an area in the map that
 * is one contiguous type of terrain (clear, cliff, water, building).  If
 * a unit is in a zone, and wants to move to another location, the destination
 * zone has to be the same, or it can't get there.
 * There are equivalency tables for meta-zones.  For example, an amphibious craft can
 * travel through water and clear cells.
 */
class PathfindZoneManager
{
public:
	enum {INITIAL_ZONES = 256};
	enum {ZONE_BLOCK_SIZE = 10};	// Zones are calculated in blocks of 20x20.  This way, the raw zone numbers can be used to
	enum {UNINITIALIZED_ZONE = 0};
																// compute hierarchically between the 20x20 blocks of cells. jba.
	PathfindZoneManager();
	~PathfindZoneManager();

	void reset();

	Bool needToCalculateZones() const {return m_nextFrameToCalculateZones <= TheGameLogic->getFrame() ;} ///< Returns true if the zones need to be recalculated.
	void markZonesDirty() ; ///< Called when the zones need to be recalculated.
	void updateZonesForModify( PathfindCell **map,  PathfindLayer layers[], const IRegion2D &structureBounds, const IRegion2D &globalBounds ) ; ///< Called to recalculate an area when a structure has been removed.
	void calculateZones(	PathfindCell **map, PathfindLayer layers[], const IRegion2D &bounds);	///< Does zone calculations.
	zoneStorageType getEffectiveZone(LocomotorSurfaceTypeMask acceptableSurfaces, Bool crusher, zoneStorageType zone) const;
	zoneStorageType getEffectiveTerrainZone(zoneStorageType zone) const;

	void getExtent(ICoord2D &extent) const {extent = m_zoneBlockExtent;}

	/// return zone relative the the block zone that this cell resides in.
	zoneStorageType getBlockZone(LocomotorSurfaceTypeMask acceptableSurfaces, Bool crusher, Int cellX, Int cellY, PathfindCell **map) const;
	void allocateBlocks(const IRegion2D &globalBounds);

	void clearPassableFlags();
	Bool isPassable(Int cellX, Int cellY) const;
	Bool clipIsPassable(Int cellX, Int cellY) const;
	void setPassable(Int cellX, Int cellY, Bool passable);

	void setAllPassable();

	void setBridge(Int cellX, Int cellY, Bool bridge);
	Bool interactsWithBridge(Int cellX, Int cellY) const;

private:
	void allocateZones();
	void freeZones();
	void freeBlocks();

private:
	ZoneBlock			*m_blockOfZoneBlocks;			///< Zone blocks - Info for hierarchical pathfinding at a "blocky" level.
	ZoneBlock			**m_zoneBlocks;						///< Zone blocks as a matrix - contains matrix indexing into the map.
	ICoord2D			m_zoneBlockExtent;				///< Zone block extents. Not the same scale as the pathfind extents.

	UnsignedShort m_maxZone;								///< Max zone used.
	UnsignedInt		m_nextFrameToCalculateZones;		///< When should I recalculate, next?.
	UnsignedShort m_zonesAllocated;
	zoneStorageType *m_groundCliffZones;
	zoneStorageType *m_groundWaterZones;
	zoneStorageType *m_groundRubbleZones;
	zoneStorageType *m_terrainZones;
	zoneStorageType *m_crusherZones;
	zoneStorageType *m_hierarchicalZones;
};

/**
 * The pathfinding services interface provides access to the 3 expensive path find calls:
 * findPath, findClosestPath, and findAttackPath.
 * It is only available to units when their ai interface doPathfind method is called.
 * This allows the pathfinder to spread out the pathfinding over a number of frames
 * when a lot of units are trying to pathfind all at the same time.
 */
class PathfindServicesInterface {
public:
	virtual Path *findPath( Object *obj, const LocomotorSet& locomotorSet, const Coord3D *from,
		const Coord3D *to, Bool allowDirectPathOffload )=0;	///< Find a short, valid path between given locations
	/** Find a short, valid path to a location NEAR the to location.
		This succeeds when the destination is unreachable (like inside a building).
		If the destination is unreachable, it will adjust the to point.  */
	virtual Path *findClosestPath( Object *obj, const LocomotorSet& locomotorSet, const Coord3D *from,
		Coord3D *to, Bool blocked, Real pathCostMultiplier, Bool moveAllies )=0;

	/** Find a short, valid path to a location that obj can attack victim from.  */
	virtual Path *findAttackPath( const Object *obj, const LocomotorSet& locomotorSet, const Coord3D *from,
		const Object *victim, const Coord3D* victimPos, const Weapon *weapon )=0;

	/** Patch to the exiting path from the current position, either because we became blocked,
  or because we had to move off the path to avoid other units. */
	virtual Path *patchPath( const Object *obj, const LocomotorSet& locomotorSet,
		Path *originalPath, Bool blocked ) = 0;

	/** Find a short, valid path to a location that is away from the repulsors.  */
	virtual Path *findSafePath( const Object *obj, const LocomotorSet& locomotorSet,
		const Coord3D *from, const Coord3D* repulsorPos1, const Coord3D* repulsorPos2, Real repulsorRadius ) = 0;

};

/**
 * The Pathfinding engine itself.
 */
class Pathfinder : PathfindServicesInterface, public Snapshot
{
// The following routines are private, but available through the doPathfind callback to aiInterface. jba.
private:
	virtual Path *findPath( Object *obj, const LocomotorSet& locomotorSet, const Coord3D *from,
		const Coord3D *to, Bool allowDirectPathOffload) override;	///< Find a short, valid path between given locations
	/** Find a short, valid path to a location NEAR the to location.
		This succeeds when the destination is unreachable (like inside a building).
		If the destination is unreachable, it will adjust the to point.  */
	virtual Path *findClosestPath( Object *obj, const LocomotorSet& locomotorSet, const Coord3D *from,
		Coord3D *to, Bool blocked, Real pathCostMultiplier, Bool moveAllies ) override;

	/** Find a short, valid path to a location that obj can attack victim from.  */
	virtual Path *findAttackPath( const Object *obj, const LocomotorSet& locomotorSet, const Coord3D *from,
		const Object *victim, const Coord3D* victimPos, const Weapon *weapon ) override;

	/** Find a short, valid path to a location that is away from the repulsors.  */
	virtual Path *findSafePath( const Object *obj, const LocomotorSet& locomotorSet,
		const Coord3D *from, const Coord3D* repulsorPos1, const Coord3D* repulsorPos2, Real repulsorRadius ) override;

	/** Patch to the exiting path from the current position, either because we became blocked,
  or because we had to move off the path to avoid other units. */
	virtual Path *patchPath( const Object *obj, const LocomotorSet& locomotorSet,
		Path *originalPath, Bool blocked ) override;

public:
	Pathfinder();
	~Pathfinder() ;

	void reset();														///< Reset system in preparation for new map

	// --------------- inherited from Snapshot interface --------------
	virtual void crc( Xfer *xfer ) override;
	virtual void xfer( Xfer *xfer ) override;
	virtual void loadPostProcess() override;

	Bool clientSafeQuickDoesPathExist( const LocomotorSet& locomotorSet, const Coord3D *from, const Coord3D *to );  ///< Can we build any path at all between the locations	(terrain & buildings check - fast)
	Bool clientSafeQuickDoesPathExistForUI( const LocomotorSet& locomotorSet, const Coord3D *from, const Coord3D *to );  ///< Can we build any path at all between the locations	(terrain only - fast)
	Bool slowDoesPathExist( Object *obj, const Coord3D *from,
		const Coord3D *to, ObjectID ignoreObject=INVALID_ID );  ///< Can we build any path at all between the locations	(terrain, buildings & units check - slower)

	Bool queueForPath(ObjectID id);	 ///< The object wants to request a pathfind, so put it on the list to process.
	void processPathfindQueue(); ///< Process some or all of the queued pathfinds.
	void forceMapRecalculation();	///< Force pathfind map recomputation. If region is given, only that area is recomputed

	/** Returns an aircraft path to the goal.  */
	Path *getAircraftPath( const Object *obj, const Coord3D *to);
	Path *findGroundPath( const Coord3D *from, const Coord3D *to, Int pathRadius,
		Bool crusher);	///< Find a short, valid path of the desired width on the ground.

	void addObjectToPathfindMap( class Object *obj );				///< Classify the given object's cells in the map
	void removeObjectFromPathfindMap( class Object *obj );	///< De-classify the given object's cells in the map

	void removeUnitFromPathfindMap( Object *obj );	///< De-classify the given mobile unit's cells in the map
	void updateGoal( Object *obj, const Coord3D *newGoalPos, PathfindLayerEnum layer);		///< Update the given mobile unit's cells in the map
	void updateAircraftGoal( Object *obj, const Coord3D *newGoalPos);		///< Update the given aircraft unit's cells in the map
	void removeGoal( Object *obj);		///< Removes the given mobile unit's goal cells in the map
	void updatePos( Object *obj, const Coord3D *newPos);		///< Update the given mobile unit's cells in the map
	void removePos( Object *obj);		///< Removes the unit's position cells from the map

	Bool moveAllies(Object *obj, Path *path);

	// NOTE - The object MUST NOT MOVE between the call to createAWall... and removeWall...
	// or BAD THINGS will happen.  jba.
	void createAWallFromMyFootprint( Object *obj ) {internal_classifyObjectFootprint(obj, true);}  // Temporarily treat this object as an obstacle.
	void removeWallFromMyFootprint( Object *obj ){internal_classifyObjectFootprint(obj, false);}   // Undo createAWallFromMyFootprint.

	Path *getMoveAwayFromPath(Object *obj, Object *otherObj, Path *pathToAvoid, Object *otherObj2, Path *pathToAvoid2);

	void changeBridgeState( PathfindLayerEnum layer, Bool repaired );

	Bool findBrokenBridge(const LocomotorSet &locomotorSet, const Coord3D *from, const Coord3D *to, ObjectID *bridgeID);

	void newMap();

	PathfindCell *getCell( PathfindLayerEnum layer, Int x, Int y );							///< Return the cell at grid coords (x,y)
	PathfindCell *getCell( PathfindLayerEnum layer, const Coord3D *pos );				///< Given a position, return associated grid cell
	PathfindCell *getClippedCell( PathfindLayerEnum layer, const Coord3D *pos );				///< Given a position, return associated grid cell
	void clip(Coord3D *from, Coord3D *to);
	Bool worldToCell( const Coord3D *pos, ICoord2D *cell );	///< Given a world position, return grid cell coordinate

	const ICoord2D *getExtent() const {return &m_extent.hi;}

	void setIgnoreObstacleID( ObjectID objID );					///< if non-zero, the pathfinder will ignore the given obstacle

	Bool validMovementPosition( Bool isCrusher, LocomotorSurfaceTypeMask acceptableSurfaces, PathfindCell *toCell, PathfindCell *fromCell = nullptr );		///< Return true if given position is a valid movement location
	Bool validMovementPosition( Bool isCrusher, PathfindLayerEnum layer, const LocomotorSet& locomotorSet, Int x, Int y );					///< Return true if given position is a valid movement location
	Bool validMovementPosition( Bool isCrusher, PathfindLayerEnum layer, const LocomotorSet& locomotorSet, const Coord3D *pos );		///< Return true if given position is a valid movement location
	Bool validMovementTerrain( PathfindLayerEnum layer, const Locomotor* locomotor, const Coord3D *pos );		///< Return true if given position is a valid movement location

	Locomotor* chooseBestLocomotorForPosition(PathfindLayerEnum layer,  LocomotorSet* locomotorSet, const Coord3D* pos );

	Bool isViewBlockedByObstacle(const Object* obj, const Object* objOther);	///< Return true if the straight line between the given points contains any obstacle, and thus blocks vision

	Bool isAttackViewBlockedByObstacle(const Object* obj, const Coord3D& attackerPos,  const Object* victim, const Coord3D& victimPos);	///< Return true if the straight line between the given points contains any obstacle, and thus blocks vision

	Bool isLinePassable( const Object *obj, LocomotorSurfaceTypeMask acceptableSurfaces,
		PathfindLayerEnum layer, const Coord3D& startWorld, const Coord3D& endWorld,
		Bool blocked, Bool allowPinched );	///< Return true if the straight line between the given points is passable

	void moveAlliesAwayFromDestination( Object *obj,const Coord3D& destination);

	Bool isGroundPathPassable( Bool isCrusher, const Coord3D& startWorld, PathfindLayerEnum startLayer,
		const Coord3D& endWorld, Int pathDiameter);	///< Return true if the straight line between the given points is passable

	// for debugging
	const Coord3D *getDebugPathPosition();
	void setDebugPathPosition( const Coord3D *pos );
	Path *getDebugPath();
	void setDebugPath( Path *debugpath );

#if RETAIL_COMPATIBLE_PATHFINDING
	void forceCleanCells();
#endif
	void cleanOpenAndClosedLists();

	// Adjusts the destination to a spot near dest that is not occupied by other units.
	Bool adjustDestination(Object *obj, const LocomotorSet& locomotorSet,
		Coord3D *dest, const Coord3D *groupDest=nullptr);

	// Adjusts the destination to a spot near dest for landing that is not occupied by other units.
	Bool adjustToLandingDestination(Object *obj, Coord3D *dest);

	// Adjusts the destination to a spot that can attack target that is not occupied by other units.
	Bool adjustTargetDestination(const Object *obj, const Object *target, const Coord3D *targetPos,
		const Weapon *weapon, Coord3D *dest);

	// Adjusts destination to a spot near dest that is possible to path to.
	Bool adjustToPossibleDestination(Object *obj, const LocomotorSet& locomotorSet, Coord3D *dest);

	void snapPosition(Object *obj, Coord3D *pos); // Snaps the current position to it's grid location.
	void snapClosestGoalPosition(Object *obj, Coord3D *pos); // Snaps the current position to a good goal position.
	Bool goalPosition(Object *obj, Coord3D *pos); // Returns the goal position on the grid.

	PathfindLayerEnum addBridge(Bridge *theBridge); // Adds a bridge layer, and returns the layer id.

	void addWallPiece(Object *wallPiece); // Adds a wall piece.
	void removeWallPiece(Object *wallPiece);  // Removes a wall piece.
	Real getWallHeight() {return m_wallHeight;}
	Bool isPointOnWall(const Coord3D *pos);

	void updateLayer(Object *obj, PathfindLayerEnum layer); ///< Updates object's layer.

	static void classifyMapCell( Int x, Int y, PathfindCell *cell);					///< Classify the given map cell
	Int clearCellForDiameter( Bool crusher, Int cellX, Int cellY, PathfindLayerEnum layer, Int pathDiameter );		///< Return true if given position is a valid movement location

protected:
	virtual Path *internalFindPath( Object *obj, const LocomotorSet& locomotorSet, const Coord3D *from, const Coord3D *to);	///< Find a short, valid path between given locations
	Path *findHierarchicalPath( Bool isHuman, const LocomotorSet& locomotorSet, const Coord3D *from, const Coord3D *to, Bool crusher);
	Path *findClosestHierarchicalPath( Bool isHuman, const LocomotorSet& locomotorSet, const Coord3D *from, const Coord3D *to, Bool crusher);
	Path *internal_findHierarchicalPath( Bool isHuman, const LocomotorSurfaceTypeMask locomotorSurface, const Coord3D *from, const Coord3D *to, Bool crusher, Bool closestOK);
	void processHierarchicalCell( const ICoord2D &scanCell, const ICoord2D &deltaPathfindCell,
																PathfindCell *parentCell,
																PathfindCell *goalCell, zoneStorageType parentZone,
																zoneStorageType *examinedZones, Int &numExZones,
																Bool crusher, Int &cellCount);
	Bool checkForAdjust(Object *, const LocomotorSet& locomotorSet, Bool isHuman, Int cellX, Int cellY,
		PathfindLayerEnum layer, Int iRadius, Bool center,Coord3D *dest, const Coord3D *groupDest) ;
	Bool checkForLanding(Int cellX, Int cellY,
		PathfindLayerEnum layer, Int iRadius, Bool center,Coord3D *dest) ;
	Bool checkForTarget(const Object *obj, 	Int cellX, Int cellY, const Weapon *weapon,
																const Object *victim, const Coord3D *victimPos,
																Int iRadius, Bool center,Coord3D *dest) ;
	Bool checkForPossible(Bool isCrusher, Int fromZone,  Bool center, const LocomotorSet& locomotorSet,
		Int cellX, Int cellY, PathfindLayerEnum layer, Coord3D *dest, Bool startingInObstacle) ;
	void getRadiusAndCenter(const Object *obj, Int &iRadius, Bool &center);
	void adjustCoordToCell(Int cellX, Int cellY, Bool centerInCell, Coord3D &pos, PathfindLayerEnum layer);
	Bool checkDestination(const Object *obj, Int cellX, Int cellY, PathfindLayerEnum layer, Int iRadius, Bool centerInCell);
	Bool checkForMovement(const Object *obj, TCheckMovementInfo &info, Bool needMovingAlly = true);
#if defined(_WIN64)
	Bool checkGroundFootprint(const Object *obj, TCheckMovementInfo &info, unsigned char &entry, Bool needMovingAlly = true);
#endif
	Bool segmentIntersectsTallBuilding(const PathNode *curNode, PathNode *nextNode,
		ObjectID ignoreBuilding, Coord3D *insertPos1, Coord3D *insertPos2, Coord3D *insertPos3);	///< Return true if the straight line between the given points intersects a tall building.
	Bool circleClipsTallBuilding(const Coord3D *from, const Coord3D *to, Real radius, ObjectID ignoreBuilding, Coord3D *adjustTo);	///< Return true if the circle at the end of the line between the given points intersects a tall building.

	enum {NO_ATTACK=0};
	Int examineNeighboringCells(PathfindCell *parentCell, PathfindCell *goalCell,
										const LocomotorSet& locomotorSet, Bool isHumanPlayer,
										Bool centerInCell, Int radius, const ICoord2D &startCellNdx,
										const Object *obj, Int attackDistance,
										Bool skipDirectLine = FALSE, PathfindLineAdmissionCache *lineAdmissions = nullptr,
										PathfindGroundWindow *neighbors = nullptr
#if defined(_M_X64) && RTS_ZEROHOUR
										, unsigned rayPending = 0
#endif
										);

	Int checkPathCost(Object *obj, const LocomotorSet& locomotorSet, const Coord3D *from,
		const Coord3D *to);

	void tightenPath(Object *obj, const LocomotorSet& locomotorSet, Coord3D *from,
		const Coord3D *to);

	/**
		return 0 to continue iterating the line, nonzero to terminate the iteration.
		the nonzero result will be returned as the result of iterateCellsAlongLine().
		iterateCellsAlongLine will return zero if it completes.
	*/
	typedef Int (*CellAlongLineProc)(Pathfinder* pathfinder, PathfindCell* from, PathfindCell* to, Int to_x, Int to_y, void* userData);
	Int iterateCellsAlongLine(const Coord3D& startWorld, const Coord3D& endWorld,
		PathfindLayerEnum layer, CellAlongLineProc proc, void* userData);

	Int iterateCellsAlongLine(const ICoord2D &start, const ICoord2D &end,
		PathfindLayerEnum layer, CellAlongLineProc proc, void* userData);

	static Int linePassableCallback(Pathfinder* pathfinder, PathfindCell* from, PathfindCell* to, Int to_x, Int to_y, void* userData);
	static Int groundPathPassableCallback(Pathfinder* pathfinder, PathfindCell* from, PathfindCell* to, Int to_x, Int to_y, void* userData);
	static Int lineBlockedByObstacleCallback(Pathfinder* pathfinder, PathfindCell* from, PathfindCell* to, Int to_x, Int to_y, void* userData);
	static Int tightenPathCallback(Pathfinder* pathfinder, PathfindCell* from, PathfindCell* to, Int to_x, Int to_y, void* userData);
	static Int attackBlockedByObstacleCallback(Pathfinder* pathfinder, PathfindCell* from, PathfindCell* to, Int to_x, Int to_y, void* userData);
 	static Int examineCellsCallback(Pathfinder* pathfinder, PathfindCell* from, PathfindCell* to, Int to_x, Int to_y, void* userData);
 	static Int groundCellsCallback(Pathfinder* pathfinder, PathfindCell* from, PathfindCell* to, Int to_x, Int to_y, void* userData);
 	static Int moveAlliesDestinationCallback(Pathfinder* pathfinder, PathfindCell* from, PathfindCell* to, Int to_x, Int to_y, void* userData);

	static Int segmentIntersectsBuildingCallback(Pathfinder* pathfinder, PathfindCell* from, PathfindCell* to, Int to_x, Int to_y, void* userData);

	void classifyMap();					///< Classify all cells in grid as obstacles, etc
	void classifyObjectFootprint( Object *obj, Bool insert );	/** Classify the cells under the given object
																																If 'insert' is true, object is being added
																																If 'insert' is false, object is being removed */
	void internal_classifyObjectFootprint( Object *obj, Bool insert );	/** Classify the cells under the given object
																																If 'insert' is true, object is being added
																																If 'insert' is false, object is being removed */
	void classifyFence( Object *obj, Bool insert );	/** Classify the cells under the given fence object. */
	void classifyUnitFootprint( Object *obj, Bool insert, Bool remove, Bool update );	/** Classify the cells under the given object If 'insert' is true, object is being added */
	/// Convert world coordinate to array index
	void worldToGrid( const Coord3D *pos, ICoord2D *cellIndex );

	Bool evaluateCell(PathfindCell* newCell, PathfindCell *parentCell,
									const LocomotorSet& locomotorSet,
									 Bool centerInCell, Int radius,
									 const Object *obj, Int attackDistance);

	Path *buildActualPath( const Object *obj, LocomotorSurfaceTypeMask acceptableSurfaces,
		const Coord3D *fromPos, PathfindCell *goalCell, Bool center, Bool blocked );	///< Work backwards from goal cell to construct final path
	Path *buildGroundPath( Bool isCrusher,const Coord3D *fromPos, PathfindCell *goalCell,
		Bool center, Int pathDiameter );	///< Work backwards from goal cell to construct final path
	Path *buildHierarchicalPath( const Coord3D *fromPos, PathfindCell *goalCell);	///< Work backwards from goal cell to construct final path

	void  prependCells( Path *path, const Coord3D *fromPos,
																	PathfindCell *goalCell, Bool center ); ///< Add pathfind cells to a path.

	void debugShowSearch( Bool pathFound );				///< Show all cells touched in the last search
	static LocomotorSurfaceTypeMask validLocomotorSurfacesForCellType(PathfindCell::CellType t);

	void checkChangeLayers(PathfindCell *parentCell);

	bool checkCellOutsideExtents(ICoord2D& cell);

	Int findPathfindRequestMembership(ObjectID id) const;
	Int findPathfindRequestMembershipInsertSlot(ObjectID id) const;
	void erasePathfindRequestMembership(ObjectID id, Int queueSlot);
	void resetPathfindRequestTracking();
	void markNavigationChanged();
	#if !defined(_MSC_VER) || _MSC_VER >= 1300
	void captureDirectPathCellFact(Object *obj,
		const LocomotorSet& locomotorSet, Int requiredZone, Int radius,
		Bool centerInCell, Bool isHuman, Bool useCurrentHierarchyPassability,
		Int x, Int y, rts::DirectPathCellFact &fact);
	Bool captureDirectPathBatchEntry(Object *obj, AIUpdateInterface *ai,
		const Coord3D *from, const Coord3D *rawTo, Int queueOrder,
		DirectPathQueueBatchEntry &entry);
	Path *tryDirectPathBatchResult(Object *obj,
		const LocomotorSet& locomotorSet,
		const Coord3D *from, const Coord3D *rawTo, Bool isHuman,
		Bool &materializationBegan);
	Bool captureOrdinaryNavigationSnapshot(
		OrdinaryPathQueueBatchContext &context);
	Bool captureOrdinaryPathBatchEntry(Object *obj, AIUpdateInterface *ai,
		const Coord3D *from, const Coord3D *rawTo, Int queueOrder,
		OrdinaryPathQueueBatchEntry &entry,
		const OrdinaryPathQueueBatchContext &context);
	Path *tryOrdinaryPathBatchResult(Object *obj,
		const LocomotorSet& locomotorSet, const Coord3D *from,
		const Coord3D *rawTo, Bool isHuman, Bool hierarchyUnrestricted,
		Bool &materializationBegan);
	void completeOrdinaryPathShadowComparison(Object *obj,
		PathfindCell *serialGoalCell);
	#endif

#if defined(RTS_DEBUG)
	void doDebugIcons() ;
#endif

private:
	/// This uses WAY too much memory.  Should at least be array of pointers to cells w/ many fewer cells
	PathfindCell *m_blockOfMapCells;		///< Pathfinding map - contains iconic representation of the map
	PathfindCell **m_map;		///< Pathfinding map indexes - contains matrix indexing into the map.
	IRegion2D m_extent;														///< Grid extent limits
	IRegion2D m_logicalExtent;										///< Logical grid extent limits

	PathfindCellList m_openList;									///< Cells ready to be explored
	PathfindCellList m_closedList;								///< Cells already explored

	Bool m_isMapReady;														///< True if all cells of map have been classified
	Bool m_isTunneling;														///< True if path started in an obstacle

	Int m_frameToShowObstacles;										///< Time to redraw obstacles.  For debug output.

	Coord3D debugPathPos;													///< Used for visual debugging
	Path *debugPath;															///< Used for visual debugging

	ObjectID m_ignoreObstacleID;									///< Ignore the given obstacle

	PathfindZoneManager m_zoneManager;						///< Handles the pathfind zones.

	PathfindLayer m_layers[LAYER_LAST+1];

	ObjectID			m_wallPieces[MAX_WALL_PIECES];
	Int						m_numWallPieces;
	Real					m_wallHeight;

	Int						m_moveAlliesDepth;


	// Pathfind queue
	ObjectID			m_queuedPathfindRequests[PATHFIND_QUEUE_LEN];
	// Membership is only an index into the authoritative replay-ordered ring.
	PathfindRequestMembershipEntry m_pathfindRequestMembership[PATHFIND_QUEUE_MEMBERSHIP_LEN];
	Int						m_queuePRHead;
	Int						m_queuePRTail;
	Int						m_cumulativeCellsAllocated;
	UnsignedInt		m_navigationRevision;
	UnsignedInt		m_directPathRequestToken;
	UnsignedInt		m_ordinaryPathRequestToken;
	#if !defined(_MSC_VER) || _MSC_VER >= 1300
	DirectPathQueueBatchContext *m_directPathBatchContext;
	OrdinaryPathQueueBatchContext *m_ordinaryPathBatchContext;
	#endif

#if RTS_ZEROHOUR && RETAIL_COMPATIBLE_CRC
public:
	Bool					m_classifyFenceZeroInit;
#endif
};


inline void Pathfinder::setIgnoreObstacleID( ObjectID objID )
{
	m_ignoreObstacleID = objID;
}

inline void Pathfinder::worldToGrid( const Coord3D *pos, ICoord2D *cellIndex )
{
	cellIndex->x = REAL_TO_INT(pos->x/PATHFIND_CELL_SIZE);
	cellIndex->y = REAL_TO_INT(pos->y/PATHFIND_CELL_SIZE);
}

inline Bool Pathfinder::validMovementPosition( Bool isCrusher, PathfindLayerEnum layer, const LocomotorSet& locomotorSet, Int x, Int y )
{
	return validMovementPosition( isCrusher, locomotorSet.getValidSurfaces(), getCell( layer, x, y ) );
}

inline Bool Pathfinder::validMovementPosition( Bool isCrusher, PathfindLayerEnum layer, const LocomotorSet& locomotorSet, const Coord3D *pos )
{

	Int x = REAL_TO_INT(pos->x/PATHFIND_CELL_SIZE);
	Int y = REAL_TO_INT(pos->y/PATHFIND_CELL_SIZE);

	return validMovementPosition( isCrusher, layer, locomotorSet, x, y );
}

inline const Coord3D *Pathfinder::getDebugPathPosition()
{
	return &debugPathPos;
}

inline void Pathfinder::setDebugPathPosition( const Coord3D *pos )
{
	debugPathPos = *pos;
}

inline Path *Pathfinder::getDebugPath()
{
	return debugPath;
}

inline void Pathfinder::addObjectToPathfindMap( class Object *obj )
{
	classifyObjectFootprint( obj, true );
}

inline void Pathfinder::removeObjectFromPathfindMap( class Object *obj )
{
	classifyObjectFootprint( obj, false );
}

inline PathfindCell *Pathfinder::getCell( PathfindLayerEnum layer, Int x, Int y )
{
	if (x >= m_extent.lo.x && x <= m_extent.hi.x &&
		y >= m_extent.lo.y && y <= m_extent.hi.y)
	{
		PathfindCell *cell = nullptr;
		if (layer > LAYER_GROUND && layer <= LAYER_LAST)
		{
			cell = m_layers[layer].getCell(x, y);
			if (cell)
				return cell;
		}
		return &m_map[x][y];
	}
	else
	{
		return nullptr;
	}
}

inline PathfindCell *Pathfinder::getCell( PathfindLayerEnum layer, const Coord3D *pos )
{
	ICoord2D cell;
	Bool overflow = worldToCell( pos, &cell );
	if (overflow) return nullptr;
	return getCell( layer, cell.x, cell.y );
}

inline PathfindCell *Pathfinder::getClippedCell( PathfindLayerEnum layer, const Coord3D *pos)
{
	ICoord2D cell;
	worldToCell( pos, &cell );
	return getCell( layer, cell.x, cell.y );
}

inline Bool Pathfinder::worldToCell( const Coord3D *pos, ICoord2D *cell )
{
	cell->x = REAL_TO_INT_FLOOR(pos->x/PATHFIND_CELL_SIZE);
	cell->y = REAL_TO_INT_FLOOR(pos->y/PATHFIND_CELL_SIZE);
	Bool overflow = false;
	if (cell->x < m_extent.lo.x) {overflow = true; cell->x = m_extent.lo.x;}
	if (cell->y < m_extent.lo.y) {overflow = true; cell->y = m_extent.lo.y;}
	if (cell->x > m_extent.hi.x) {overflow = true; cell->x = m_extent.hi.x;}
	if (cell->y > m_extent.hi.y) {overflow = true; cell->y = m_extent.hi.y;}
	return overflow;
}

