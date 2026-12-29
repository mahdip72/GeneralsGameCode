#include "Lib/JobSystem.h"
#include "Lib/PipelineExecutionPolicy.h"
#include "Lib/ProjectedTerrainGridKernel.h"
#include "../TestSupport/LocalCapacityTestLane.h"
#include "W3DDevice/Common/ShadowDecalTransform.h"
#include "W3DDevice/Common/RadarTerrainPrepare.h"
#include "W3DDevice/Common/ProjectedShadowQueuePolicy.h"
#include "W3DDevice/Common/ProjectedDecalRows.h"
#include "WWMath/matrix3d.h"

#include <stdio.h>
#include <string.h>
#include <vector>

#if defined(RTS_BUILD_CORE_EXTRAS)
enum ProjectedTerrainGridJobSystemTestEvent
{
	PROJECTED_GRID_JOB_SYSTEM_TEST_FAIL_QUEUE_PUSH = 6
};
extern "C" void rts_job_system_set_test_fault(unsigned event,
	unsigned occurrence);
extern "C" void rts_radar_terrain_prepare_set_test_fault(
	unsigned fault, unsigned occurrence);
#endif

#define CHECK(condition) do { if (!(condition)) { \
	fprintf(stderr, "line %d: %s\n", __LINE__, #condition); return 1; \
} } while (0)

class ProjectedTerrainGridWork : public RadarPrepareRowWork
{
public:
	ProjectedTerrainGridWork(const ProjectedTerrainGridSnapshot &snapshot,
		ProjectedTerrainGridVertex *vertices, UnsignedShort *indices)
		: m_snapshot(snapshot), m_vertices(vertices), m_indices(indices)
	{
	}
	virtual unsigned minimumRowsPerTask() const
	{
		return ProjectedTerrainGridMinimumRowsPerTask(
			m_snapshot.cellWidth);
	}
	virtual bool executeRows(unsigned begin, unsigned end)
	{
		return PrepareProjectedTerrainGridRowsFromValidatedInput(
			m_snapshot, m_vertices, m_indices, begin, end);
	}
private:
	ProjectedTerrainGridWork(const ProjectedTerrainGridWork &);
	ProjectedTerrainGridWork &operator=(const ProjectedTerrainGridWork &);
	ProjectedTerrainGridSnapshot m_snapshot;
	ProjectedTerrainGridVertex *m_vertices;
	UnsignedShort *m_indices;
};

struct Fixture
{
	Fixture(unsigned requestedWidth, unsigned requestedHeight,
		unsigned requestedKind)
		: width(requestedWidth), height(requestedHeight), kind(requestedKind),
		  expectedVertices(requestedWidth * requestedHeight),
		  expectedIndices((requestedWidth - 1) * (requestedHeight - 1) * 6)
	{
		memset(&snapshot, 0, sizeof(snapshot));
	}

	unsigned width;
	unsigned height;
	unsigned kind;
	ProjectedTerrainGridScratch scratch;
	ProjectedTerrainGridSnapshot snapshot;
	std::vector<ProjectedTerrainGridVertex> expectedVertices;
	std::vector<UnsignedShort> expectedIndices;
};

/* The test fixture intentionally uses a non-square tile and alternating flips
 * so row partitioning and both legacy triangle windings are exercised. */
static int initializeFixture(Fixture *fixture)
{
	unsigned row;
	unsigned column;
	CHECK(fixture != 0);
	CHECK(fixture->scratch.ensure(fixture->width, fixture->height));
	memset(&fixture->snapshot, 0, sizeof(fixture->snapshot));
	fixture->snapshot.width = fixture->width;
	fixture->snapshot.height = fixture->height;
	fixture->snapshot.cellWidth = fixture->width - 1;
	fixture->snapshot.cellHeight = fixture->height - 1;
	fixture->snapshot.kind = fixture->kind;
	fixture->snapshot.firstMapX = 7;
	fixture->snapshot.firstMapY = 11;
	fixture->snapshot.coordinateBiasX = fixture->kind ==
		PROJECTED_TERRAIN_GRID_DECAL ? 3 : 0;
	fixture->snapshot.coordinateBiasY = fixture->kind ==
		PROJECTED_TERRAIN_GRID_DECAL ? 3 : 0;
	fixture->snapshot.mapXYFactor = 10.0f;
	fixture->snapshot.mapHeightScale = 0.5f;
	fixture->snapshot.clampToLayerHeight = fixture->kind ==
		PROJECTED_TERRAIN_GRID_DECAL ? 1 : 0;
	fixture->snapshot.layerHeight = 42.0f;
	fixture->snapshot.heightBias = 0.1f;
	fixture->snapshot.diffuse = 0xA1B2C3D4u;
	fixture->snapshot.uAxisX = 0.01f;
	fixture->snapshot.uAxisY = -0.02f;
	fixture->snapshot.vAxisX = 0.03f;
	fixture->snapshot.vAxisY = 0.04f;
	fixture->snapshot.objectX = 61.0f;
	fixture->snapshot.objectY = 95.0f;
	fixture->snapshot.uOffset = 0.25f;
	fixture->snapshot.vOffset = 0.75f;
	fixture->snapshot.heights = fixture->scratch.heights();
	fixture->snapshot.flips = fixture->scratch.flips();

	for (row = 0; row < fixture->height; ++row)
	{
		for (column = 0; column < fixture->width; ++column)
			fixture->scratch.heights()[row * fixture->width + column] =
				static_cast<Real>((row * 13 + column * 7) % 251);
	}
	for (row = 0; row < fixture->height - 1; ++row)
	{
		for (column = 0; column < fixture->width - 1; ++column)
			fixture->scratch.flips()[row * (fixture->width - 1) + column] =
				static_cast<UnsignedByte>((row + column) & 1);
	}
	return 0;
}

/* Independent owner-side oracle for the legacy vertex/index formulas.  The
 * production kernel is then checked against this before the scheduler path
 * is compared, so a split-row implementation cannot agree with itself while
 * drifting from the original winding, height, UV, or color contract. */
static int prepareReference(Fixture *fixture)
{
	unsigned row;
	unsigned column;
	CHECK(fixture != 0);
	for (row = 0; row < fixture->height; ++row)
	{
		for (column = 0; column < fixture->width; ++column)
		{
			const unsigned vertexIndex = row * fixture->width + column;
			const Int mapX = fixture->snapshot.firstMapX +
				static_cast<Int>(column) - fixture->snapshot.coordinateBiasX;
			const Int mapY = fixture->snapshot.firstMapY +
				static_cast<Int>(row) - fixture->snapshot.coordinateBiasY;
			const Real x = static_cast<Real>(mapX) *
				fixture->snapshot.mapXYFactor;
			const Real y = static_cast<Real>(mapY) *
				fixture->snapshot.mapXYFactor;
			const Real height = fixture->scratch.heights()[vertexIndex] *
				fixture->snapshot.mapHeightScale;
			ProjectedTerrainGridVertex &vertex =
				fixture->expectedVertices[vertexIndex];
			vertex.x = x;
			vertex.y = y;
			vertex.z = height;
			vertex.diffuse = 0;
			vertex.u = 0.0f;
			vertex.v = 0.0f;
			if (fixture->snapshot.kind == PROJECTED_TERRAIN_GRID_DECAL)
			{
				if (fixture->snapshot.clampToLayerHeight)
					vertex.z = height > fixture->snapshot.layerHeight ?
						height : fixture->snapshot.layerHeight;
				else
					vertex.z = height + fixture->snapshot.heightBias;
				vertex.diffuse = fixture->snapshot.diffuse;
				vertex.u = fixture->snapshot.uAxisX *
					(x - fixture->snapshot.objectX) +
					fixture->snapshot.uAxisY *
					(y - fixture->snapshot.objectY) +
					fixture->snapshot.uOffset;
				vertex.v = fixture->snapshot.vAxisX *
					(x - fixture->snapshot.objectX) +
					fixture->snapshot.vAxisY *
					(y - fixture->snapshot.objectY) +
					fixture->snapshot.vOffset;
			}
		}
	}
	for (row = 0; row < fixture->height - 1; ++row)
	{
		for (column = 0; column < fixture->width - 1; ++column)
		{
			const unsigned cellIndex = (row * (fixture->width - 1) +
				column) * 6;
			const unsigned vertex = row * fixture->width + column;
			const unsigned nextRow = vertex + fixture->width;
			UnsignedShort *indices = &fixture->expectedIndices[cellIndex];
			if (fixture->scratch.flips()[row * (fixture->width - 1) +
				column] != 0)
			{
				indices[0] = static_cast<UnsignedShort>(vertex + 1);
				indices[1] = static_cast<UnsignedShort>(nextRow);
				indices[2] = static_cast<UnsignedShort>(vertex);
				indices[3] = static_cast<UnsignedShort>(vertex + 1);
				indices[4] = static_cast<UnsignedShort>(nextRow + 1);
				indices[5] = static_cast<UnsignedShort>(nextRow);
			}
			else
			{
				indices[0] = static_cast<UnsignedShort>(vertex);
				indices[1] = static_cast<UnsignedShort>(nextRow + 1);
				indices[2] = static_cast<UnsignedShort>(nextRow);
				indices[3] = static_cast<UnsignedShort>(vertex);
				indices[4] = static_cast<UnsignedShort>(vertex + 1);
				indices[5] = static_cast<UnsignedShort>(nextRow + 1);
			}
		}
	}
	return 0;
}

static bool sameMatrixBytes(const Matrix3D &first, const Matrix3D &second)
{
	Int row;
	Int column;
	for (row = 0; row < 3; ++row)
	{
		for (column = 0; column < 4; ++column)
		{
			const Real firstValue = first[row][column];
			const Real secondValue = second[row][column];
			if (memcmp(&firstValue, &secondValue, sizeof(Real)) != 0)
				return false;
		}
	}
	return true;
}

static void setTreeShadowProjectionAxes(Fixture *fixture,
	const Matrix3D &transform, Real size)
{
	Vector3 uVector = transform.Get_X_Vector();
	Vector3 vVector;
	uVector.Z = 0.0f;
	/* A zero-angle tree decal starts from identity, whose X axis has exact
	 * length one; this is the same normalization result as queueDecal. */
	uVector *= 1.0f;
	vVector = uVector;
	vVector.Rotate_Z(-1.0f, 0.0f);
	uVector *= 1.0f / size;
	vVector *= 1.0f / size;
	fixture->snapshot.uAxisX = uVector.X;
	fixture->snapshot.uAxisY = uVector.Y;
	fixture->snapshot.vAxisX = vVector.X;
	fixture->snapshot.vAxisY = vVector.Y;
	fixture->snapshot.objectX = -21.5f;
	fixture->snapshot.objectY = 43.25f;
	fixture->snapshot.uOffset = 0.5f;
	fixture->snapshot.vOffset = 0.5f;
}

/* The tree buffer's shared, unbound shadow begins at positive zero and only
 * changes size/position. Compare its legacy Rotate_Z stream with the
 * production skip helper, then verify the resulting projected grid emits
 * byte-identical vertices and indices. Negative zero must still call through. */
static int prepareSerial(Fixture *fixture);

static int prepareTreeZeroAngleRegression()
{
	Fixture legacyFixture(9, 7, PROJECTED_TERRAIN_GRID_DECAL);
	Fixture optimizedFixture(9, 7, PROJECTED_TERRAIN_GRID_DECAL);
	const Real positiveZero = 0.0f;
	const Real negativeZero = -0.0f;
	const Real shadowSize = 37.25f;
	Matrix3D legacyTransform(1);
	Matrix3D optimizedTransform(1);
	Matrix3D negativeZeroTransform(1);
	Matrix3D negativeZeroLegacyTransform(1);

	CHECK(initializeFixture(&legacyFixture) == 0);
	CHECK(initializeFixture(&optimizedFixture) == 0);
	legacyFixture.snapshot.clampToLayerHeight = 0;
	optimizedFixture.snapshot.clampToLayerHeight = 0;
	legacyFixture.snapshot.layerHeight = 0.0f;
	optimizedFixture.snapshot.layerHeight = 0.0f;
	legacyFixture.snapshot.heightBias = 0.1f;
	optimizedFixture.snapshot.heightBias = 0.1f;
	legacyFixture.snapshot.diffuse = 0xffffffffu;
	optimizedFixture.snapshot.diffuse = 0xffffffffu;
	legacyTransform.Rotate_Z(positiveZero);
	CHECK(!ApplyShadowDecalLocalAngle(optimizedTransform, positiveZero));
	CHECK(sameMatrixBytes(legacyTransform, optimizedTransform));

	setTreeShadowProjectionAxes(&legacyFixture, legacyTransform, shadowSize);
	setTreeShadowProjectionAxes(&optimizedFixture, optimizedTransform, shadowSize);
	CHECK(prepareSerial(&legacyFixture) == 0);
	CHECK(prepareSerial(&optimizedFixture) == 0);
	CHECK(memcmp(legacyFixture.scratch.vertices(),
		optimizedFixture.scratch.vertices(),
		legacyFixture.expectedVertices.size() *
			sizeof(ProjectedTerrainGridVertex)) == 0);
	CHECK(memcmp(legacyFixture.scratch.indices(),
		optimizedFixture.scratch.indices(),
		legacyFixture.expectedIndices.size() * sizeof(UnsignedShort)) == 0);

	negativeZeroLegacyTransform.Rotate_Z(negativeZero);
	CHECK(ApplyShadowDecalLocalAngle(negativeZeroTransform, negativeZero));
	CHECK(sameMatrixBytes(negativeZeroLegacyTransform,
		negativeZeroTransform));
	return 0;
}

static int comparePrepared(Fixture *fixture);

static int prepareSerial(Fixture *fixture)
{
	CHECK(prepareReference(fixture) == 0);
	CHECK(PrepareProjectedTerrainGridRows(fixture->snapshot,
		&fixture->scratch.vertices()[0], &fixture->scratch.indices()[0],
		0, fixture->height));
	CHECK(ValidatePreparedProjectedTerrainGridOutput(fixture->snapshot,
		fixture->scratch.vertices(), fixture->scratch.indices()));
	CHECK(comparePrepared(fixture) == 0);
	return 0;
}

static int comparePrepared(Fixture *fixture)
{
	CHECK(memcmp(fixture->scratch.vertices(), &fixture->expectedVertices[0],
		fixture->expectedVertices.size() * sizeof(ProjectedTerrainGridVertex)) == 0);
	CHECK(memcmp(fixture->scratch.indices(), &fixture->expectedIndices[0],
		fixture->expectedIndices.size() * sizeof(UnsignedShort)) == 0);
	return 0;
}

static int prepareThroughService(Fixture *fixture,
	RadarTerrainPrepareService &service, unsigned consumer, bool *parallel)
{
	ProjectedTerrainGridWork work(fixture->snapshot,
		fixture->scratch.vertices(), fixture->scratch.indices());
	CHECK(ValidateProjectedTerrainGridInput(fixture->snapshot,
		fixture->scratch.vertices(), fixture->scratch.indices()));
	memset(fixture->scratch.vertices(), 0xA5,
		fixture->expectedVertices.size() * sizeof(ProjectedTerrainGridVertex));
	memset(fixture->scratch.indices(), 0xA5,
		fixture->expectedIndices.size() * sizeof(UnsignedShort));
	CHECK(service.tryAcquire(consumer));
	CHECK(service.runRows(work, 0, fixture->height, parallel));
	service.release(consumer);
	CHECK(rts::JobSystem::instance().outstandingJobCount() == 0);
	CHECK(!service.hasLease());
	CHECK(ValidatePreparedProjectedTerrainGridOutput(fixture->snapshot,
		fixture->scratch.vertices(), fixture->scratch.indices()));
	return comparePrepared(fixture);
}

static int checkExplicitWinding(Fixture *fixture)
{
	CHECK(fixture->expectedIndices.size() >= 12);
	/* Cell (0,0) is unflipped; cell (1,0) is flipped. */
	CHECK(fixture->expectedIndices[0] == 0);
	CHECK(fixture->expectedIndices[1] == fixture->width + 1);
	CHECK(fixture->expectedIndices[2] == fixture->width);
	CHECK(fixture->expectedIndices[6] == 2);
	CHECK(fixture->expectedIndices[7] == fixture->width + 1);
	CHECK(fixture->expectedIndices[8] == 1);
	return 0;
}

static int kernelParity(RadarTerrainPrepareService *service,
	bool *sawMultiRange)
{
	const unsigned kinds[] = {
		PROJECTED_TERRAIN_GRID_SHADOW, PROJECTED_TERRAIN_GRID_DECAL
	};
	unsigned kind;
	if (sawMultiRange != 0)
		*sawMultiRange = false;
	for (kind = 0; kind < sizeof(kinds) / sizeof(kinds[0]); ++kind)
	{
		Fixture fixture(65, 33, kinds[kind]);
		CHECK(initializeFixture(&fixture) == 0);
		CHECK(prepareSerial(&fixture) == 0);
		CHECK(checkExplicitWinding(&fixture) == 0);
		if (service != 0)
		{
			bool ranParallel = false;
			CHECK(prepareThroughService(&fixture, *service, 80 + kind,
				&ranParallel) == 0);
			if (sawMultiRange != 0 && ranParallel)
				*sawMultiRange = true;
		}
		else
		{
			memset(fixture.scratch.vertices(), 0xA5,
				fixture.expectedVertices.size() * sizeof(ProjectedTerrainGridVertex));
			memset(fixture.scratch.indices(), 0xA5,
				fixture.expectedIndices.size() * sizeof(UnsignedShort));
			CHECK(PrepareProjectedTerrainGridRows(fixture.snapshot,
				fixture.scratch.vertices(), fixture.scratch.indices(),
				0, fixture.height));
			CHECK(comparePrepared(&fixture) == 0);
		}

		/* Layer clamping and non-layer bias are distinct legacy branches. */
		if (kinds[kind] == PROJECTED_TERRAIN_GRID_DECAL)
		{
			fixture.snapshot.clampToLayerHeight = 0;
			CHECK(PrepareProjectedTerrainGridRows(fixture.snapshot,
				fixture.scratch.vertices(), fixture.scratch.indices(), 0,
				fixture.height));
			CHECK(fixture.scratch.vertices()[0].z ==
				fixture.scratch.heights()[0] * fixture.snapshot.mapHeightScale +
				fixture.snapshot.heightBias);
		}
	}
	return 0;
}

static int singleRangeServiceParity(RadarTerrainPrepareService &service,
	unsigned workerCount)
{
	const unsigned kinds[] = {
		PROJECTED_TERRAIN_GRID_SHADOW, PROJECTED_TERRAIN_GRID_DECAL
	};
	unsigned kind;
	CHECK(rts::UseParallelPipelines());
	CHECK(rts::JobSystem::chooseRangeCount(9,
		ProjectedTerrainGridMinimumRowsPerTask(64), workerCount) == 1);
	for (kind = 0; kind < sizeof(kinds) / sizeof(kinds[0]); ++kind)
	{
		Fixture fixture(65, 9, kinds[kind]);
		bool ranParallel = true;
		const rts::JobMetricCounter submittedBefore =
			rts::JobSystem::instance().metrics().submittedJobCount;
		CHECK(initializeFixture(&fixture) == 0);
		CHECK(prepareSerial(&fixture) == 0);
		CHECK(prepareThroughService(&fixture, service, 180 + kind,
			&ranParallel) == 0);
		CHECK(!ranParallel);
		CHECK(rts::JobSystem::instance().metrics().submittedJobCount ==
			submittedBefore + 1);
	}
	return 0;
}

static int invalidAndReuse()
{
	Fixture fixture(65, 33, PROJECTED_TERRAIN_GRID_DECAL);
	ProjectedTerrainGridSnapshot invalid;
	ProjectedTerrainGridVertex *savedVertices;
	CHECK(initializeFixture(&fixture) == 0);
	savedVertices = fixture.scratch.vertices();
	CHECK(fixture.scratch.ensure(65, 33));
	CHECK(savedVertices == fixture.scratch.vertices());
	CHECK(!fixture.scratch.ensure(65536, 65536));
	CHECK(!ValidateProjectedTerrainGridInput(fixture.snapshot,
		fixture.scratch.vertices(), 0));
	invalid = fixture.snapshot;
	invalid.kind = 99;
	CHECK(!ValidateProjectedTerrainGridInput(invalid,
		fixture.scratch.vertices(), fixture.scratch.indices()));
	invalid = fixture.snapshot;
	invalid.cellWidth = 0;
	CHECK(!ValidateProjectedTerrainGridInput(invalid,
		fixture.scratch.vertices(), fixture.scratch.indices()));
	CHECK(!ProjectedTerrainGridMayReachParallelThreshold(25.0f, 25.0f,
		10.0f));
	CHECK(!ProjectedTerrainGridMayReachParallelThreshold(100.0f, 100.0f,
		10.0f));
	CHECK(ProjectedTerrainGridMayReachParallelThreshold(110.0f, 110.0f,
		10.0f));
	CHECK(ProjectedTerrainGridMayReachParallelThreshold(1.0f, 1.0f,
		0.0f));
	CHECK(ValidateProjectedTerrainGridInput(fixture.snapshot,
		fixture.scratch.vertices(), fixture.scratch.indices()));
	CHECK(!PrepareProjectedTerrainGridRowsFromValidatedInput(
		fixture.snapshot, fixture.scratch.vertices(),
		fixture.scratch.indices(), 4, 4));
	CHECK(!PrepareProjectedTerrainGridRowsFromValidatedInput(
		fixture.snapshot, fixture.scratch.vertices(),
		fixture.scratch.indices(), 0, fixture.height + 1));
	return 0;
}

#if defined(RTS_HAS_PROJECTED_DECAL_ROWS)
struct DecalRoot
{
	DecalRoot() : parent(0) {}
	virtual ~DecalRoot() {}
	const DecalRoot *Get_Container() const { return parent; }
	const DecalRoot *parent;
};
struct DecalMesh : DecalRoot {};
struct DecalHierarchy : DecalRoot {};
struct DecalSubclass : DecalMesh {};

struct DecalMap
{
	int columns, rows, pitch;
	std::vector<UnsignedByte> heights, flips;
	DecalMap(int width, int height) : columns(width), rows(height),
		pitch((width + 7) / 8), heights(width * height), flips(pitch * height) {}
	bool getProjectedDecalTerrain(int left, int top, int width, int height,
		ProjectedDecalTerrain &terrain)
	{
		return terrain.select(left, top, width, height, &heights[0],
			static_cast<int>(heights.size()), columns, rows, &flips[0], pitch);
	}
};

// Finish each rectangle exactly on both map edges and both ring limits.
// The first four vertices/six indices stand in for already queued work.
static int checkProjectedDecalRows(int width, int height, int left)
{
	const int top = 1, border = 12;
	const int vertexCount = width * height;
	const int indexCount = (width - 1) * (height - 1) * 6;
	const int vc = ProjectedDecalUploadRange::VertexCapacity - vertexCount;
	const int ic = ProjectedDecalUploadRange::IndexCapacity - indexCount;
	DecalMap map(left + width, top + height);
	const Vector3 origin(-7.25f, 15.75f, 0.0f);
	const Vector3 uAxis(0.0173f, -0.0245f, 0.0f);
	const Vector3 vAxis(-0.0245f, -0.0173f, -0.0f);
	const Real scale = 10.0f, zScale = scale / 16.0f, bias = 0.01f * scale;
	for (int pass = 0; pass < 2; ++pass)
	{
		// Same source addresses with different live heights, flip bits and tint.
		for (size_t i = 0; i < map.heights.size(); ++i)
			map.heights[i] = static_cast<UnsignedByte>(i * 37 + pass * 91);
		for (size_t i = 0; i < map.flips.size(); ++i)
			map.flips[i] = static_cast<UnsignedByte>((i * 73 + 0x81) ^ (pass * 255));
		const unsigned color = pass ? 0x7FA01234u : 0xFFA05555u;
		const int base = pass ? vc : 4;
		ProjectedDecalUploadRange range;
		CHECK(range.append(vc - 4, 4, ic - 6, 6));
		std::vector<ProjectedTerrainGridVertex> actual(vertexCount + 5);
		std::vector<UnsignedShort> indices(indexCount + 7, 0xAAAA);
		memset(&actual[0], 0xA5, actual.size() * sizeof(actual[0]));
		std::vector<ProjectedTerrainGridVertex> expected = actual;
		std::vector<UnsignedShort> expectedIndices = indices;
		CHECK(rts::decal::Append(map, left, top, width, height, border,
			scale, zScale, bias, origin, uAxis, vAxis, 0.325f, 0.776f,
			color, base, vc, ic, range, &actual[0], &indices[0]));
		CHECK(range.firstVertex == vc - 4 && range.vertexCount == vertexCount + 4 &&
			range.firstIndex == ic - 6 && range.indexCount == indexCount + 6);
		for (int y = top; y < top + height; ++y)
		{
			for (int x = left; x < left + width; ++x)
			{
				const int i = (y - top) * width + x - left;
				const Vector3 p((x - border) * scale, (y - border) * scale,
					map.heights[y * map.columns + x] * zScale + bias);
				ProjectedTerrainGridVertex &out = expected[4 + i];
				out.x = p.X;
				out.y = p.Y;
				out.z = p.Z;
				out.diffuse = color;
				out.u = Vector3::Dot_Product(uAxis, p - origin) + 0.325f;
				out.v = Vector3::Dot_Product(vAxis, p - origin) + 0.776f;
				if (y == top + height - 1 || x == left + width - 1) continue;
				const bool flip = (map.flips[y * map.pitch + x / 8] & (1 << (x % 8))) != 0;
				const int first = base + i, next = first + width;
				const int normal[] = { first, next + 1, next, first, first + 1, next + 1 };
				const int reversed[] = { first + 1, next, first, first + 1, next + 1, next };
				const int cell = (y - top) * (width - 1) + x - left;
				for (int k = 0; k < 6; ++k)
					expectedIndices[6 + cell * 6 + k] =
						static_cast<UnsignedShort>(flip ? reversed[k] : normal[k]);
			}
		}
		CHECK(!memcmp(&expected[0], &actual[0], actual.size() * sizeof(actual[0])));
		CHECK(expectedIndices == indices);
	}
	return 0;
}

static int projectedDecalRows()
{
	// A mirrored unit decal is admitted for the detailed preflight even
	// though its small clipped grid can be handled in ordinary staging.
	CHECK(ProjectedTerrainGridMayReachParallelThreshold(25.0f, -25.0f, 10.0f));
	DecalMesh mesh;
	DecalHierarchy hierarchy;
	DecalSubclass subclass;
	CHECK((rts::decal::PlainRoot<DecalMesh, DecalHierarchy>(static_cast<DecalRoot *>(0))));
#if defined(_CPPRTTI) || defined(__cpp_rtti)
	CHECK((rts::decal::PlainRoot<DecalMesh, DecalHierarchy>(static_cast<DecalRoot *>(&mesh))));
	CHECK((rts::decal::PlainRoot<DecalMesh, DecalHierarchy>(static_cast<DecalRoot *>(&hierarchy))));
#endif
	mesh.parent = &hierarchy;
	CHECK((!rts::decal::PlainRoot<DecalMesh, DecalHierarchy>(static_cast<DecalRoot *>(&mesh))));
	CHECK((!rts::decal::PlainRoot<DecalMesh, DecalHierarchy>(static_cast<DecalRoot *>(&subclass))));
	for (int bit = 0; bit < 8; ++bit)
		for (int width = 2; width <= 17; ++width)
			CHECK(checkProjectedDecalRows(width, 2 + bit, bit) == 0);
	CHECK(checkProjectedDecalRows(104, 104, 23) == 0);

	DecalMap map(4, 4);
	ProjectedDecalTerrain terrain;
	CHECK(!map.getProjectedDecalTerrain(-1, 0, 4, 4, terrain));
	CHECK(!map.getProjectedDecalTerrain(0, 1, 4, 4, terrain));
	CHECK(!terrain.select(0, 0, 4, 4, 0, 16, 4, 4, &map.flips[0], 1));
	CHECK(!terrain.select(0, 0, 4, 4, &map.heights[0], 16, 4, 4, 0, 1));
	CHECK(!terrain.select(0, 0, 4, 4, &map.heights[0], 15, 4, 4, &map.flips[0], 1));
	CHECK(!terrain.select(0, 0, 4, 4, &map.heights[0], 16, 4, 4, &map.flips[0], 2));
	ProjectedDecalUploadRange range;
	ProjectedTerrainGridVertex vertices[16];
	UnsignedShort indices[54];
	memset(vertices, 0, sizeof(vertices));
	memset(indices, 0, sizeof(indices));
	const Vector3 zero(0.0f, 0.0f, 0.0f);
	for (int fault = 0; fault < 6; ++fault)
	{
		const int vc = fault == 0 ? 32753 : (fault == 1 ? -1 : 0);
		const int ic = fault == 2 ? 65482 : (fault == 3 ? -1 : 0);
		CHECK(!rts::decal::Append(map, fault == 5 ? 1 : 0, 0, 4, 4, 0, 10.0f, 0.625f, 0.1f,
			zero, zero, zero, 0.5f, 0.5f, 0xFFFFFFFFu, fault == 4 ? 32753 : 0,
			vc, ic, range, vertices, indices));
		CHECK(!range.vertexCount && !range.indexCount && !vertices[0].diffuse && !indices[1]);
	}
	// An unmasked exception must decline before modifying either the
	// staged prefix or the next free bytes. Restore MXCSR before CHECK.
	ProjectedDecalUploadRange prefix;
	CHECK(prefix.append(7, 4, 9, 6));
	vertices[0].diffuse = 0xA5644321u;
	indices[1] = 0x4321u;
	const unsigned savedMode = _mm_getcsr();
	_mm_setcsr(savedMode & ~(_MM_MASK_INVALID | _MM_EXCEPT_MASK));
	const bool wrote = rts::decal::Append(map, 0, 0, 3, 3, 0, 10.0f, 0.625f, 0.1f,
		zero, zero, zero, 0.5f, 0.5f, 0xFFFFFFFFu, 4, 11, 15, prefix, vertices, indices);
	_mm_setcsr(savedMode);
	CHECK(!wrote && prefix.firstVertex == 7 && prefix.firstIndex == 9 &&
		prefix.vertexCount == 4 && prefix.indexCount == 6);
	CHECK(vertices[0].diffuse == 0xA5644321u && indices[1] == 0x4321u &&
		!vertices[4].diffuse && !indices[7]);

	// The last dot-product term distinguishes these two signed-zero results.
	const Real positive = 0.0f, negative = -0.0f;
	const Vector3 uAxis(negative, negative, positive), vAxis(negative, negative, negative);
	CHECK(rts::decal::Append(map, 0, 0, 4, 4, 0, 10.0f, 0.625f, 0.1f,
		zero, uAxis, vAxis, negative, negative, 0xFFFFFFFFu, 0, 0, 0,
		range, vertices, indices));
	CHECK(!memcmp(&vertices[15].u, &positive, sizeof(Real)));
	CHECK(!memcmp(&vertices[15].v, &negative, sizeof(Real)));
	return 0;
}
#endif

struct TestDecalWriter
{
	int writes, firstVertex, firstIndex, vertexCount, indexCount, failAt;
	explicit TestDecalWriter(int fault = 0) : writes(0), firstVertex(0), firstIndex(0),
		vertexCount(0), indexCount(0), failAt(fault) {}
	bool vertices(int start, int count)
	{
		firstVertex = start;
		vertexCount = count;
		return ++writes != failAt;
	}
	bool indices(int start, int count)
	{
		firstIndex = start;
		indexCount = count;
		return ++writes != failAt;
	}
};

static int projectedDecalUploadRanges()
{
	ProjectedDecalUploadRange range;
	TestDecalWriter writer;
	CHECK(range.publish(writer) && !writer.writes);
	for (int i = 0; i < 512; ++i)
		CHECK(range.append(4 * i, 4, 42 + 6 * i, 6));
	CHECK(!range.append(2048, 4, 0, 6));
	CHECK(!range.append(0, 4, 3114, 6));
	CHECK(range.publish(writer) && writer.writes == 2);
	CHECK(writer.firstVertex == 0 && writer.firstIndex == 42 &&
		writer.vertexCount == 2048 && writer.indexCount == 3072);
	CHECK(!range.append(0, 4, 65530, 6));
	CHECK(!range.append(32765, 4, 0, 6));
	CHECK(!range.append(-1, 4, 0, 6));
	CHECK(!range.append(0, 4, 0, 5));
	CHECK(range.append(32764, 4, 0, 6));
	CHECK(range.publish(writer) && writer.firstVertex == 32764 && !writer.firstIndex);
	for (int fault = 1; fault <= 2; ++fault)
	{
		TestDecalWriter failed(fault);
		CHECK(range.append(0, 104 * 104, 0, 103 * 103 * 6));
		CHECK(!range.publish(failed) && failed.writes == fault);
		CHECK(range.publish(failed) && failed.writes == fault);
		CHECK(!range.indexCount && !range.vertexCount);
	}
	return 0;
}

static int projectedShadowQueueFallbackPolicy()
{
	CHECK(!ProjectedShadowQueueAttemptCompleted(
		PROJECTED_SHADOW_QUEUE_RETRY_SERIAL));
	CHECK(!ProjectedShadowQueueAttemptCompleted(0));
	CHECK(!ProjectedShadowQueueAttemptCompleted(2));
	CHECK(ProjectedShadowQueueAttemptCompleted(
		PROJECTED_SHADOW_QUEUE_COMPLETED));
	CHECK(!ProjectedShadowParallelAttemptHandled(-1));
	CHECK(ProjectedShadowParallelAttemptHandled(0));
	CHECK(ProjectedShadowParallelAttemptHandled(1));
	return 0;
}

static int projectedTerrainSingleRangePolicy()
{
	/* A 64-by-8-cell shallow patch reaches the 512-cell admission threshold,
	 * but its nine vertex rows still form only one useful grain-8 range. */
	CHECK(ProjectedTerrainGridMinimumRowsPerTask(64) == 8);
	CHECK(!ProjectedTerrainGridHasMultipleRowRanges(9, 64, 6));
	CHECK(ProjectedTerrainGridHasMultipleRowRanges(16, 64, 6));
	CHECK(!ProjectedTerrainGridHasMultipleRowRanges(16, 64, 1));
	CHECK(!ProjectedTerrainGridHasMultipleRowRanges(0, 64, 6));
	CHECK(ProjectedTerrainGridMinimumRowsPerTask(0) == 1);
	return 0;
}

#if defined(RTS_BUILD_CORE_EXTRAS)
static int faultFallback(RadarTerrainPrepareService &service)
{
	Fixture fixture(65, 33, PROJECTED_TERRAIN_GRID_DECAL);
	CHECK(initializeFixture(&fixture) == 0);
	CHECK(prepareSerial(&fixture) == 0);
	ProjectedTerrainGridWork workStorage(fixture.snapshot,
		fixture.scratch.vertices(), fixture.scratch.indices());
	CHECK(ValidateProjectedTerrainGridInput(fixture.snapshot,
		fixture.scratch.vertices(), fixture.scratch.indices()));
	memset(fixture.scratch.vertices(), 0xA5,
		fixture.expectedVertices.size() * sizeof(ProjectedTerrainGridVertex));
	memset(fixture.scratch.indices(), 0xA5,
		fixture.expectedIndices.size() * sizeof(UnsignedShort));
	CHECK(service.tryAcquire(91));
	rts_job_system_set_test_fault(PROJECTED_GRID_JOB_SYSTEM_TEST_FAIL_QUEUE_PUSH, 1);
	rts_radar_terrain_prepare_set_test_fault(
		RADAR_TERRAIN_PREPARE_TEST_FAIL_TASK_ALLOCATION, 1);
	CHECK(!service.runRows(workStorage, 0, fixture.height));
	rts_job_system_set_test_fault(0, 0);
	rts_radar_terrain_prepare_set_test_fault(0, 0);
	/* The owner must replace every partial byte with the complete reference. */
	CHECK(PrepareProjectedTerrainGridRows(fixture.snapshot,
		fixture.scratch.vertices(), fixture.scratch.indices(), 0,
		fixture.height));
	service.release(91);
	CHECK(!service.hasLease());
	CHECK(comparePrepared(&fixture) == 0);
	CHECK(rts::JobSystem::instance().outstandingJobCount() == 0);
	return 0;
}
#endif

static int serialPolicy()
{
	CHECK(rts::SetPipelineExecutionMode("serial"));
	CHECK(kernelParity(0, 0) == 0);
	CHECK(invalidAndReuse() == 0);
	CHECK(rts::JobSystem::instance().metrics().submittedJobCount == 0);
	puts("projected terrain grid serial policy uses no compute jobs");
	return 0;
}

int main(int argc, char **argv)
{
	bool localCapacity = false;
	bool serialPipelines = false;
	if (!rts_test::ParseTestCapacityLane(argc, argv, &localCapacity,
		&serialPipelines, "--serial"))
	{
		fprintf(stderr, "Usage: projected_terrain_grid_tests "
			"[--local-capacity|--external-qualification] [--serial]\n");
		return 2;
	}
	rts_test::PrintTestCapacityLane(localCapacity);
	CHECK(prepareTreeZeroAngleRegression() == 0);
	CHECK(projectedShadowQueueFallbackPolicy() == 0);
	CHECK(projectedDecalUploadRanges() == 0);
#if defined(RTS_HAS_PROJECTED_DECAL_ROWS)
	CHECK(projectedDecalRows() == 0);
#endif
	CHECK(projectedTerrainSingleRangePolicy() == 0);
	const unsigned workers[] = { 1, 2, 4, 8, 16, 0 };
	unsigned worker;
	rts::JobSystem &system = rts::JobSystem::instance();
	if (serialPipelines)
		return serialPolicy();

	for (worker = 0; worker < sizeof(workers) / sizeof(workers[0]); ++worker)
	{
		const unsigned effectiveWorkerCount =
			rts_test::ResolveActualWorkerCount(workers[worker], localCapacity);
		rts_test::PrintWorkerCountSubstitution("projected terrain grid",
			workers[worker], effectiveWorkerCount, localCapacity);
		rts::JobSystemConfig config = rts::JobSystem::startupConfig();
		config.workerCount = effectiveWorkerCount;
		config.queueCapacity = 128;
		config.scratchBytesPerWorker = 4096;
		config.pinWorkers = false;
		CHECK(system.start(config));
		RadarTerrainPrepareService service;
		bool sawMultiRange = false;
		CHECK(service.initialize(16, 128));
		CHECK(kernelParity(&service, &sawMultiRange) == 0);
		CHECK(singleRangeServiceParity(service, system.workerCount()) == 0);
		CHECK(invalidAndReuse() == 0);
#if defined(RTS_BUILD_CORE_EXTRAS)
		CHECK(faultFallback(service) == 0);
#endif
		{
			const rts::JobSystemMetrics metrics = system.metrics();
			const unsigned expectedRanges = rts::JobSystem::chooseRangeCount(
				33, 8, system.workerCount());
			printf("projected-grid workers=%u actual=%u ranges=%u multi-range=%u submitted=%u observed-active=%u fallback=%u\n",
				workers[worker], system.workerCount(),
				expectedRanges, sawMultiRange ? 1u : 0u,
				static_cast<unsigned>(metrics.submittedJobCount),
				metrics.maximumActiveWorkers,
				static_cast<unsigned>(metrics.serialFallbackCount));
			if (workers[worker] >= 4 && system.workerCount() > 2)
			{
				/* The completed byte oracle proves every submitted range ran;
				 * JobSystem tests own the separate simultaneous-worker proof. */
				CHECK(expectedRanges > 2);
				CHECK(sawMultiRange);
			}
		}
		service.shutdown();
		CHECK(system.outstandingJobCount() == 0);
		system.shutdown();
	}
	CHECK(invalidAndReuse() == 0);
	puts("projected terrain grid POD parity, winding, bounds and fallback checks passed");
	return 0;
}
