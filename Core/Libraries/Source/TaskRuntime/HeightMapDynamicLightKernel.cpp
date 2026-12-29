#include "Lib/HeightMapDynamicLightKernel.h"
#include "Lib/NativePerformance.h"

#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(HEIGHTMAP_DYNAMIC_LIGHT_PARITY_BASELINE)
#define RTS_TILE_VALIDATION
#include <emmintrin.h>
#include <stdlib.h>
#endif

namespace
{

static bool checkedMultiply(unsigned left, unsigned right, unsigned *result)
{
	if (result == 0 || (right != 0 && left > UINT_MAX / right))
		return false;
	*result = left * right;
	return true;
}

static bool checkedAdd(unsigned left, unsigned right, unsigned *result)
{
	if (result == 0 || left > UINT_MAX - right)
		return false;
	*result = left + right;
	return true;
}

static bool finiteReal(Real value)
{
#if defined(_WIN64)
	// For binary32, sign-cleared bits are ordered by magnitude. Infinities
	// and all NaNs sort above 100000000.0f. Avoid six conversions per vertex.
	unsigned bits;
	memcpy(&bits, &value, sizeof(bits));
	return (bits & 0x7FFFFFFFu) <= 0x4CBEBC20u;
#else
	return value == value && fabs(static_cast<double>(value)) <= 100000000.0;
#endif
}

static bool finiteDouble(double value)
{
	return value == value && fabs(value) <= 100000000.0;
}

static bool finiteColor(Real value)
{
	return finiteReal(value) && value >= -16.0f && value <= 16.0f;
}

/* Match WWMath::Sqrt on the legacy Win32 lane.  The owner-side serial
 * implementation uses the x87 single-precision fsqrt path; using a double
 * sqrt here can move a value across the final RGB truncation boundary. */
static Real dynamicLightSqrt(Real value)
{
#if defined(_MSC_VER) && defined(_M_IX86)
	Real result;
	__asm {
		fld [value]
		fsqrt
		fstp [result]
	}
	return result;
#else
	return static_cast<Real>(sqrt(static_cast<double>(value)));
#endif
}

static bool checkedRange(const void *address, unsigned bytes,
	size_t *begin, size_t *end)
{
	const size_t maximum = static_cast<size_t>(-1);
	const size_t start = reinterpret_cast<size_t>(address);
	if (address == 0 || bytes == 0 || start > maximum - bytes)
		return false;
	*begin = start;
	*end = start + bytes;
	return true;
}

static bool alignedForReal(const void *address)
{
	return address != 0 &&
		reinterpret_cast<size_t>(address) % sizeof(Real) == 0;
}

static bool alignedForLight(const void *address)
{
	/* The shared Win32/VC6 ABI aligns this POD on the four-byte Real boundary;
	 * double members are valid at that alignment on the target x86 lane. */
	return address != 0 &&
		reinterpret_cast<size_t>(address) % sizeof(Real) == 0;
}

static bool rangesOverlap(size_t firstBegin, size_t firstEnd,
	size_t secondBegin, size_t secondEnd)
{
	return firstBegin < secondEnd && secondBegin < firstEnd;
}

static bool validLight(const HeightMapDynamicLightSceneLight &light)
{
	if (light.type != HEIGHTMAP_DYNAMIC_LIGHT_POINT &&
		light.type != HEIGHTMAP_DYNAMIC_LIGHT_DIRECTIONAL &&
		light.type != HEIGHTMAP_DYNAMIC_LIGHT_SPOT)
		return false;
	if (!finiteReal(light.positionX) || !finiteReal(light.positionY) ||
		!finiteReal(light.positionZ) || !finiteReal(light.directionX) ||
		!finiteReal(light.directionY) || !finiteReal(light.directionZ) ||
		!finiteColor(light.diffuseRed) || !finiteColor(light.diffuseGreen) ||
		!finiteColor(light.diffuseBlue) || !finiteColor(light.ambientRed) ||
		!finiteColor(light.ambientGreen) || !finiteColor(light.ambientBlue))
		return false;
	if (!finiteDouble(light.range) || !finiteDouble(light.midRange) ||
		light.range < 0.0 || light.midRange < 0.0)
		return false;
	if ((light.type == HEIGHTMAP_DYNAMIC_LIGHT_POINT ||
		light.type == HEIGHTMAP_DYNAMIC_LIGHT_SPOT) &&
		light.range > 0.0 && light.midRange >= 0.1 &&
		light.range <= light.midRange)
		return false;
	return true;
}

static bool validVertex(const HeightMapDynamicLightVertex &vertex)
{
	return finiteReal(vertex.x) && finiteReal(vertex.y) &&
		finiteReal(vertex.z) && vertex.applyLighting <= 1 &&
		finiteReal(vertex.normalX) &&
		finiteReal(vertex.normalY) && finiteReal(vertex.normalZ);
}

// The caller validates the input vertex first. Identical coordinates and
// normals inherit those bounds. Never compare diffuse, mask or padding here.
static bool sameVertexGeometry(const HeightMapDynamicLightVertex &input,
	const HeightMapDynamicLightVertex &output)
{
	const size_t normalOffset = offsetof(HeightMapDynamicLightVertex, normalX);
	const size_t normalBytes = offsetof(HeightMapDynamicLightVertex, normalZ) +
		sizeof(Real) - normalOffset;
	if (memcmp(&input, &output, offsetof(HeightMapDynamicLightVertex, diffuse)) == 0 &&
		memcmp(reinterpret_cast<const unsigned char *>(&input) + normalOffset,
			reinterpret_cast<const unsigned char *>(&output) + normalOffset,
			normalBytes) == 0)
		return true;

	// Preserve numeric equality for different encodings, including +/- zero.
	return validVertex(output) && output.x == input.x && output.y == input.y &&
		output.z == input.z && output.normalX == input.normalX &&
		output.normalY == input.normalY && output.normalZ == input.normalZ;
}

static bool validateLayoutAndLights(const HeightMapDynamicLightSnapshot &snapshot,
	const HeightMapDynamicLightVertex *output, unsigned yBegin,
	unsigned yEnd)
{
	unsigned cellCount;
	unsigned requiredVertices;
	unsigned inputBytes;
	unsigned outputBytes;
	unsigned lightBytes;
	unsigned requiredBatchBytes;
	size_t inputBegin;
	size_t inputEnd;
	size_t outputBegin;
	size_t outputEnd;
	size_t lightBegin;
	size_t lightEnd;
	size_t snapshotBegin;
	size_t snapshotEnd;
	unsigned column;

	if (snapshot.width == 0 || snapshot.height == 0 || yBegin > yEnd ||
		yEnd > snapshot.height || snapshot.lightCount >
			HEIGHTMAP_DYNAMIC_LIGHT_MAX_LIGHTS)
		return false;

	if (!checkedMultiply(snapshot.width, snapshot.height, &cellCount) ||
		!checkedMultiply(cellCount, HEIGHTMAP_DYNAMIC_LIGHT_VERTEX_COUNT,
			&requiredVertices) || snapshot.vertexCount != requiredVertices ||
		snapshot.vertices == 0 || output == 0 ||
		!checkedMultiply(snapshot.width,
		HEIGHTMAP_DYNAMIC_LIGHT_VERTEX_COUNT *
			static_cast<unsigned>(sizeof(HeightMapDynamicLightVertex)),
		&requiredVertices) || snapshot.inputStrideBytes < requiredVertices ||
		snapshot.outputStrideBytes < requiredVertices ||
		snapshot.inputStrideBytes % sizeof(HeightMapDynamicLightVertex) != 0 ||
		snapshot.outputStrideBytes % sizeof(HeightMapDynamicLightVertex) != 0 ||
		!checkedMultiply(snapshot.inputStrideBytes, snapshot.height,
			&inputBytes) || !checkedMultiply(snapshot.outputStrideBytes,
			snapshot.height, &outputBytes) || snapshot.outputCapacityBytes <
			outputBytes || !checkedMultiply(snapshot.lightCount,
			static_cast<unsigned>(sizeof(HeightMapDynamicLightSceneLight)),
			&lightBytes) || !checkedAdd(inputBytes, outputBytes,
			&requiredBatchBytes) || !checkedAdd(requiredBatchBytes, lightBytes,
			&requiredBatchBytes) || snapshot.batchBytes < requiredBatchBytes ||
		snapshot.batchBytes > HEIGHTMAP_DYNAMIC_LIGHT_MAX_BATCH_BYTES ||
		!checkedRange(&snapshot, static_cast<unsigned>(sizeof(snapshot)),
			&snapshotBegin, &snapshotEnd) ||
		!alignedForReal(snapshot.vertices) || !alignedForReal(output) ||
		!checkedRange(snapshot.vertices, inputBytes, &inputBegin, &inputEnd) ||
		!checkedRange(output, outputBytes, &outputBegin, &outputEnd))
		return false;

	if (rangesOverlap(inputBegin, inputEnd, outputBegin, outputEnd) ||
		rangesOverlap(snapshotBegin, snapshotEnd, inputBegin, inputEnd) ||
		rangesOverlap(snapshotBegin, snapshotEnd, outputBegin, outputEnd))
		return false;

	if (snapshot.lightCount != 0)
	{
		if (snapshot.lights == 0 || !alignedForLight(snapshot.lights) ||
			!checkedRange(snapshot.lights, lightBytes,
			&lightBegin, &lightEnd) ||
			rangesOverlap(inputBegin, inputEnd, lightBegin, lightEnd) ||
			rangesOverlap(outputBegin, outputEnd, lightBegin, lightEnd) ||
			rangesOverlap(snapshotBegin, snapshotEnd, lightBegin, lightEnd))
			return false;
		for (column = 0; column < snapshot.lightCount; ++column)
			if (!validLight(snapshot.lights[column]))
				return false;
	}
	return true;
}

#if defined(RTS_TILE_VALIDATION)
static bool useTileValidation()
{
	static const bool enabled = []() {
		const char *value = rts::performance::Option("RTS_TILE_INPUTS");
		return value && value[0] == '1' && !value[1];
	}();
	return enabled;
}

// Prove only the common byte-identical geometry case. A differing bit (even
// +/- zero), bad mask or unordered value goes through the scalar checks.
// Layout and overlap validation always precede these bounded row loads.
static bool validPackedRow(const unsigned char *input, const unsigned char *output, unsigned width)
{
	static_assert(sizeof(HeightMapDynamicLightVertex) == 32 &&
		offsetof(HeightMapDynamicLightVertex, diffuse) == 12 &&
		offsetof(HeightMapDynamicLightVertex, applyLighting) == 16 &&
		offsetof(HeightMapDynamicLightVertex, normalX) == 20, "Packed terrain light layout");
	const int magnitude = 0x7fffffff, maximum = 0x4cbebc20; // finiteReal
	const __m128i xyz = _mm_set_epi32(0, magnitude, magnitude, magnitude);
	const __m128i normal = _mm_set_epi32(magnitude, magnitude, magnitude, 255);
	const __m128i limit = _mm_set1_epi32(maximum);
	const __m128i normalLimit = _mm_set_epi32(maximum, maximum, maximum, 1);
	const __m128i alphaAndPosition = _mm_set_epi32(-16777216, -1, -1, -1);
	const __m128i maskAndNormal = _mm_set_epi32(-1, -1, -1, 255);
	__m128i invalid = _mm_setzero_si128();
	for (unsigned i = 0; i < width * HEIGHTMAP_DYNAMIC_LIGHT_VERTEX_COUNT; ++i)
	{
		__m128i a, b;
		memcpy(&a, input, 16);
		memcpy(&b, input + 16, 16);
		input += 32;
		invalid = _mm_or_si128(invalid, _mm_cmpgt_epi32(_mm_and_si128(a, xyz), limit));
		invalid = _mm_or_si128(invalid, _mm_cmpgt_epi32(_mm_and_si128(b, normal), normalLimit));
		if (output)
		{
			__m128i c, d;
			memcpy(&c, output, 16);
			memcpy(&d, output + 16, 16);
			output += 32;
			invalid = _mm_or_si128(invalid, _mm_and_si128(_mm_xor_si128(a, c), alphaAndPosition));
			invalid = _mm_or_si128(invalid, _mm_and_si128(_mm_xor_si128(b, d), maskAndNormal));
		}
	}
	return _mm_movemask_epi8(_mm_cmpeq_epi8(invalid, _mm_setzero_si128())) == 0xffff;
}
#endif

// Workers must validate the entire requested stripe before the first write.
static bool validateInput(const HeightMapDynamicLightSnapshot &snapshot,
	const HeightMapDynamicLightVertex *output, unsigned yBegin,
	unsigned yEnd)
{
	unsigned row;
	unsigned column;
	if (!validateLayoutAndLights(snapshot, output, yBegin, yEnd))
		return false;
#if defined(RTS_TILE_VALIDATION)
	const bool packed = useTileValidation();
#endif
	for (row = yBegin; row < yEnd; ++row)
	{
		const unsigned char *inputRow = reinterpret_cast<const unsigned char *>(
			snapshot.vertices) + row * snapshot.inputStrideBytes;
#if defined(RTS_TILE_VALIDATION)
		if (packed && validPackedRow(inputRow, 0, snapshot.width)) continue;
#endif
		for (column = 0; column < snapshot.width *
			HEIGHTMAP_DYNAMIC_LIGHT_VERTEX_COUNT; ++column)
		{
			const HeightMapDynamicLightVertex &vertex =
				reinterpret_cast<const HeightMapDynamicLightVertex *>(inputRow)[column];
			if (!validVertex(vertex))
				return false;
		}
	}
	return true;
}

static Real clampReal(Real value, Real low, Real high)
{
	if (value < low)
		return low;
	if (value > high)
		return high;
	return value;
}

static unsigned computeDiffuse(const HeightMapDynamicLightVertex &vertex,
	const HeightMapDynamicLightSceneLight *lights, unsigned lightCount,
	const double *farRangeSquared)
{
	if (!vertex.applyLighting)
		return vertex.diffuse;

	const Real oo255 = 1.0f / 255.0f;
	Real shadeR = static_cast<Real>((vertex.diffuse >> 16) & 0xFF) * oo255;
	Real shadeG = static_cast<Real>((vertex.diffuse >> 8) & 0xFF) * oo255;
	Real shadeB = static_cast<Real>(vertex.diffuse & 0xFF) * oo255;
	const unsigned alpha = (vertex.diffuse >> 24) & 0xFF;
	unsigned lightIndex;

	for (lightIndex = 0; lightIndex < lightCount; ++lightIndex)
	{
		const HeightMapDynamicLightSceneLight &light = lights[lightIndex];
		Real directionX;
		Real directionY;
		Real directionZ;
		Real factor = 1.0f;
		if (!light.enabled)
			continue;

		if (light.type == HEIGHTMAP_DYNAMIC_LIGHT_POINT ||
			light.type == HEIGHTMAP_DYNAMIC_LIGHT_SPOT)
		{
			directionX = vertex.x - light.positionX;
			directionY = vertex.y - light.positionY;
			directionZ = vertex.z - light.positionZ;
			const Real distanceSquared = directionX * directionX +
				directionY * directionY + directionZ * directionZ;
			/* A range at least one unit wide and a distance beyond twice
			 * that range are far from the sqrt-to-Real boundary.  The
			 * original range test must reject this light even after rounding.
			 * Keep every contributing light on the original arithmetic path. */
			if (farRangeSquared != 0 && farRangeSquared[lightIndex] > 0.0 &&
				static_cast<double>(distanceSquared) > farRangeSquared[lightIndex])
				continue;
			const Real distance = dynamicLightSqrt(distanceSquared);
			if (distance >= light.range || light.midRange < 0.1)
				continue;
			factor = static_cast<Real>(1.0 -
				(static_cast<double>(distance) - light.midRange) /
				(light.range - light.midRange));
			factor = clampReal(factor, 0.0f, 1.0f);
			/* The legacy divide-by-zero path produces NaN/undefined packed
			 * colors. Keep the worker finite and deterministic at coincidence;
			 * ambient contribution still follows the legacy factor order. */
			if (distance > 0.0f)
			{
				const Real inverseDistance = 1.0f / distance;
				directionX *= inverseDistance;
				directionY *= inverseDistance;
				directionZ *= inverseDistance;
			}
		}
		else
		{
			directionX = light.directionX;
			directionY = light.directionY;
			directionZ = light.directionZ;
		}

		{
			const Real lightRayX = -directionX;
			const Real lightRayY = -directionY;
			const Real lightRayZ = -directionZ;
			Real shade = lightRayX * vertex.normalX +
				lightRayY * vertex.normalY + lightRayZ * vertex.normalZ;
			shade *= factor;
			shade = clampReal(shade, 0.0f, 1.0f);
			shadeR += shade * light.diffuseRed;
			shadeG += shade * light.diffuseGreen;
			shadeB += shade * light.diffuseBlue;
			shadeR += factor * light.ambientRed;
			shadeG += factor * light.ambientGreen;
			shadeB += factor * light.ambientBlue;
		}
	}

	shadeR = clampReal(shadeR, 0.0f, 1.0f) * 255.0f;
	shadeG = clampReal(shadeG, 0.0f, 1.0f) * 255.0f;
	shadeB = clampReal(shadeB, 0.0f, 1.0f) * 255.0f;
	return (static_cast<unsigned>(shadeB) & 0xFFu) |
		((static_cast<unsigned>(shadeG) & 0xFFu) << 8) |
		((static_cast<unsigned>(shadeR) & 0xFFu) << 16) |
		(alpha << 24);
}

static Real nearestDistanceToAxis(Real point, Real minimum, Real maximum)
{
	if (point < minimum)
		return minimum - point;
	if (point > maximum)
		return point - maximum;
	return 0.0f;
}

} // namespace

bool ValidateHeightMapDynamicLightSceneLights(
	const HeightMapDynamicLightSceneLight *lights, unsigned lightCount)
{
	if (lightCount > HEIGHTMAP_DYNAMIC_LIGHT_MAX_LIGHTS ||
		(lightCount != 0 && lights == 0))
		return false;
	for (unsigned index = 0; index < lightCount; ++index)
		if (!validLight(lights[index]))
			return false;
	return true;
}

bool HeightMapDynamicLightMayContributeToVertexBounds(
	const HeightMapDynamicLightSceneLight &light,
	const HeightMapDynamicLightVertexBounds &vertexBounds)
{
	Real dx;
	Real dy;
	Real dz;
	Real distanceSquared;
	Real distance;

	/* Invalid input fails open. Production validates the full light list before
	 * selection and independently validates captured vertices before publish. */
	if (!validLight(light) || !finiteReal(vertexBounds.minX) ||
		!finiteReal(vertexBounds.minY) || !finiteReal(vertexBounds.minZ) ||
		!finiteReal(vertexBounds.maxX) || !finiteReal(vertexBounds.maxY) ||
		!finiteReal(vertexBounds.maxZ) ||
		vertexBounds.minX > vertexBounds.maxX ||
		vertexBounds.minY > vertexBounds.maxY ||
		vertexBounds.minZ > vertexBounds.maxZ)
		return true;
	if (light.type != HEIGHTMAP_DYNAMIC_LIGHT_POINT &&
		light.type != HEIGHTMAP_DYNAMIC_LIGHT_SPOT)
		return true;
	if (!light.enabled || light.range <= 0.0 || light.midRange < 0.1)
		return false;

	/* Each component is the minimum possible float displacement from the
	 * light to any captured vertex in that axis. Float multiply/add and sqrt
	 * then follow the same monotone arithmetic as computeDiffuse, so rejecting
	 * only when this lower-bound distance is outside the double range cannot
	 * discard a contributing vertex (including float-vs-double edge cases). */
	dx = nearestDistanceToAxis(light.positionX, vertexBounds.minX,
		vertexBounds.maxX);
	dy = nearestDistanceToAxis(light.positionY, vertexBounds.minY,
		vertexBounds.maxY);
	dz = nearestDistanceToAxis(light.positionZ, vertexBounds.minZ,
		vertexBounds.maxZ);
	distanceSquared = dx * dx + dy * dy + dz * dz;
	distance = dynamicLightSqrt(distanceSquared);
	return static_cast<double>(distance) < light.range;
}

bool PrepareHeightMapDynamicLightRows(
	const HeightMapDynamicLightSnapshot &snapshot,
	HeightMapDynamicLightVertex *output, unsigned yBegin, unsigned yEnd)
{
	unsigned row;
	if (!validateInput(snapshot, output, yBegin, yEnd))
		return false;
	if (yBegin == yEnd)
		/* RadarTerrainPrepareService uses an empty second stripe for one row. */
		return true;
#if !defined(HEIGHTMAP_DYNAMIC_LIGHT_PARITY_BASELINE)
	double farRangeSquared[HEIGHTMAP_DYNAMIC_LIGHT_MAX_LIGHTS];
	for (unsigned lightIndex = 0; lightIndex < snapshot.lightCount;
		++lightIndex)
	{
		const HeightMapDynamicLightSceneLight &light =
			snapshot.lights[lightIndex];
		farRangeSquared[lightIndex] = 0.0;
		if (light.enabled &&
			(light.type == HEIGHTMAP_DYNAMIC_LIGHT_POINT ||
				light.type == HEIGHTMAP_DYNAMIC_LIGHT_SPOT) &&
			light.range >= 1.0)
		{
			const double twiceRange = light.range * 2.0;
			farRangeSquared[lightIndex] = twiceRange * twiceRange;
		}
	}
#endif

	for (row = yBegin; row < yEnd; ++row)
	{
		const unsigned char *inputRow = reinterpret_cast<const unsigned char *>(
			snapshot.vertices) + row * snapshot.inputStrideBytes;
		unsigned char *outputRow = reinterpret_cast<unsigned char *>(output) +
			row * snapshot.outputStrideBytes;
		unsigned column;
		for (column = 0; column < snapshot.width *
			HEIGHTMAP_DYNAMIC_LIGHT_VERTEX_COUNT; ++column)
		{
			const HeightMapDynamicLightVertex &inputVertex =
				reinterpret_cast<const HeightMapDynamicLightVertex *>(inputRow)[column];
			HeightMapDynamicLightVertex &outputVertex =
				reinterpret_cast<HeightMapDynamicLightVertex *>(outputRow)[column];
			outputVertex = inputVertex;
			outputVertex.diffuse = computeDiffuse(inputVertex, snapshot.lights,
#if defined(HEIGHTMAP_DYNAMIC_LIGHT_PARITY_BASELINE)
				snapshot.lightCount, 0);
#else
				snapshot.lightCount, farRangeSquared);
#endif
		}
	}
	return true;
}

static bool validatePreparedHeightMapDynamicLightStructure(
	const HeightMapDynamicLightSnapshot &snapshot,
	const HeightMapDynamicLightVertex *output)
{
	unsigned row;
	unsigned column;
	// Check the input and its staged counterpart together in one pass.
	if (!validateLayoutAndLights(snapshot, output, 0, snapshot.height))
		return false;
#if defined(RTS_TILE_VALIDATION)
	const bool packed = useTileValidation();
#endif
	for (row = 0; row < snapshot.height; ++row)
	{
		const unsigned char *inputRow = reinterpret_cast<const unsigned char *>(
			snapshot.vertices) + row * snapshot.inputStrideBytes;
		const unsigned char *outputRow = reinterpret_cast<const unsigned char *>(
			output) + row * snapshot.outputStrideBytes;
#if defined(RTS_TILE_VALIDATION)
		if (packed && validPackedRow(inputRow, outputRow, snapshot.width)) continue;
#endif
		for (column = 0; column < snapshot.width *
			HEIGHTMAP_DYNAMIC_LIGHT_VERTEX_COUNT; ++column)
		{
			const HeightMapDynamicLightVertex &inputVertex =
				reinterpret_cast<const HeightMapDynamicLightVertex *>(inputRow)[column];
			const HeightMapDynamicLightVertex &vertex =
				reinterpret_cast<const HeightMapDynamicLightVertex *>(outputRow)[column];
			if (!validVertex(inputVertex) ||
				vertex.applyLighting != inputVertex.applyLighting ||
				!sameVertexGeometry(inputVertex, vertex) ||
				(vertex.diffuse & 0xFF000000u) !=
					(inputVertex.diffuse & 0xFF000000u))
				return false;
		}
	}
	return true;
}

bool ValidatePreparedHeightMapDynamicLightStructure(
	const HeightMapDynamicLightSnapshot &snapshot,
	const HeightMapDynamicLightVertex *output)
{
	return validatePreparedHeightMapDynamicLightStructure(snapshot, output);
}

bool ValidatePreparedHeightMapDynamicLightOutput(
	const HeightMapDynamicLightSnapshot &snapshot,
	const HeightMapDynamicLightVertex *output)
{
	unsigned row;
	unsigned column;
	if (!validatePreparedHeightMapDynamicLightStructure(snapshot, output))
		return false;
	for (row = 0; row < snapshot.height; ++row)
	{
		const unsigned char *inputRow = reinterpret_cast<const unsigned char *>(
			snapshot.vertices) + row * snapshot.inputStrideBytes;
		const unsigned char *outputRow = reinterpret_cast<const unsigned char *>(
			output) + row * snapshot.outputStrideBytes;
		for (column = 0; column < snapshot.width *
			HEIGHTMAP_DYNAMIC_LIGHT_VERTEX_COUNT; ++column)
		{
			const HeightMapDynamicLightVertex &inputVertex =
				reinterpret_cast<const HeightMapDynamicLightVertex *>(inputRow)[column];
			const HeightMapDynamicLightVertex &vertex =
				reinterpret_cast<const HeightMapDynamicLightVertex *>(outputRow)[column];
			if (vertex.diffuse != computeDiffuse(inputVertex, snapshot.lights,
				snapshot.lightCount, 0))
				return false;
		}
	}
	return true;
}
