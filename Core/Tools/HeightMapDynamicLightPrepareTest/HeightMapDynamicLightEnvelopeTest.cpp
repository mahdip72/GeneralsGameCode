#include "../../GameEngineDevice/Source/W3DDevice/GameClient/HeightMapDynamicLightEnvelope.h"
#include <cstdio>
#include <cstring>
#include <ctime>

static unsigned seed = 0x6d2b79f5u;
static unsigned nextRandom()
{
	seed ^= seed << 13;
	seed ^= seed >> 17;
	seed ^= seed << 5;
	return seed;
}

static int mapped(int cell, int origin, int extent, int drawOrigin, int border)
{
	int value = cell - origin;
	if (value < 0) value += extent;
	if (value >= extent) value -= extent;
	return value + drawOrigin - border;
}

// Independent oracle: the inline current/previous test used by capture before
// the envelope change. Keep this expression separate from the shared helper.
static bool originalCellHit(const HeightMapDynamicLightBounds &light,
	int x, int y)
{
	return (light.minX <= x + 1 && light.maxX >= x &&
		light.minY <= y + 1 && light.maxY >= y) ||
		(light.prevMinX <= x + 1 && light.prevMaxX >= x &&
		light.prevMinY <= y + 1 && light.prevMaxY >= y);
}

static bool check(int width, int height, int xOrigin, int yOrigin,
	int xExtent, int yExtent, int drawX, int drawY, int border,
	const HeightMapDynamicLightBounds *lights, int lightCount)
{
	int xs[32], ys[32];
	for (int x = 0; x < width; ++x)
		xs[x] = mapped(x, xOrigin, xExtent, drawX, border);
	for (int y = 0; y < height; ++y)
		ys[y] = mapped(y, yOrigin, yExtent, drawY, border);
	HeightMapDynamicLightEnvelope result;
	const bool found = HeightMapFindDynamicLightEnvelope(xs, width, ys,
		height, lights, lightCount, result);
	int x0 = width, y0 = height, x1 = 0, y1 = 0;
	unsigned char full[32 * 32 * 4];
	unsigned char partial[32 * 32 * 4];
	memset(full, 0x5a, sizeof(full));
	memset(partial, 0x5a, sizeof(partial));
	for (int y = 0; y < height; ++y)
		for (int x = 0; x < width; ++x)
		{
			bool hit = false;
			for (int l = 0; l < lightCount; ++l)
			{
				const bool oracle = originalCellHit(lights[l], xs[x], ys[y]);
				if (oracle != HeightMapDynamicLightCellHit(lights[l],
					xs[x], ys[y]))
					return false;
				if (oracle)
					hit = true;
			}
			if (!hit) continue;
			if (x < x0) x0 = x;
			if (y < y0) y0 = y;
			if (x + 1 > x1) x1 = x + 1;
			if (y + 1 > y1) y1 = y + 1;
			for (int corner = 0; corner < 4; ++corner)
				full[(y * width + x) * 4 + corner] =
					static_cast<unsigned char>((x * 17 + y * 31 + corner) & 255);
		}
	if (found != (x1 > x0 && y1 > y0) ||
		(found && (result.x0 != x0 || result.y0 != y0 ||
			result.x1 != x1 || result.y1 != y1)))
		return false;
	if (found)
		for (int y = result.y0; y < result.y1; ++y)
			for (int x = result.x0; x < result.x1; ++x)
				for (int l = 0; l < lightCount; ++l)
					if (HeightMapDynamicLightCellHit(lights[l], xs[x], ys[y]))
					{
						for (int corner = 0; corner < 4; ++corner)
							partial[(y * width + x) * 4 + corner] =
								static_cast<unsigned char>((x * 17 + y * 31 + corner) & 255);
						break;
					}
	return memcmp(full, partial, sizeof(full)) == 0;
}

static HeightMapDynamicLightBounds rectangle(int x0, int y0, int x1, int y1,
	int px0, int py0, int px1, int py1)
{
	HeightMapDynamicLightBounds light =
		{x0, y0, x1, y1, px0, py0, px1, py1};
	return light;
}

static void benchmark(const char *name, const HeightMapDynamicLightBounds &light)
{
	int xs[32], ys[32];
	for (int n = 0; n < 32; ++n) xs[n] = ys[n] = n;
	volatile unsigned checksum = 0;
	const int repeats = 20000;
	clock_t start = clock();
	for (int repeat = 0; repeat < repeats; ++repeat)
		for (int y = 0; y < 32; ++y)
			for (int x = 0; x < 32; ++x)
				checksum += HeightMapDynamicLightCellHit(light, xs[x], ys[y]) ? 4 : 0;
	const double fullMs = 1000.0 * (clock() - start) / CLOCKS_PER_SEC;
	start = clock();
	HeightMapDynamicLightEnvelope envelope;
	for (int repeat = 0; repeat < repeats; ++repeat)
	{
		if (HeightMapFindDynamicLightEnvelope(xs, 32, ys, 32, &light, 1,
			envelope))
			for (int y = envelope.y0; y < envelope.y1; ++y)
				for (int x = envelope.x0; x < envelope.x1; ++x)
					checksum += HeightMapDynamicLightCellHit(light, xs[x], ys[y]) ? 4 : 0;
	}
	const double partialMs = 1000.0 * (clock() - start) / CLOCKS_PER_SEC;
	printf("%s: full %.2f ms, envelope+partial %.2f ms, area %d/%d, checksum %u\n",
		name, fullMs, partialMs,
		(envelope.x1 - envelope.x0) * (envelope.y1 - envelope.y0),
		32 * 32, checksum);
}

struct UploadVertex
{
	unsigned position[3], diffuse, uv[4];
};

static bool checkPublication(unsigned x, unsigned y, unsigned width, unsigned height)
{
	static UploadVertex expected[4096], actual[4096], staging[4098];
	static HeightMapDynamicLightVertex staged[4096];
	HeightMapDynamicLightUpload upload;
	const unsigned begin = (y * 32 + x) * 4;
	const unsigned end = ((y + height - 1) * 32 + x + width) * 4;
	if (!upload.plan(32, 4096, x, y, width, height) ||
		upload.firstVertex != begin || upload.vertexCount != end - begin)
		return false;
	memset(actual, 0x55, sizeof(actual));
	for (unsigned i = 0; i < 4096; ++i)
		actual[i].diffuse = 0xa4000000u + i;
	memcpy(expected, actual, sizeof(actual));
	unsigned next = 0;
	for (unsigned row = y; row < y + height; ++row)
		for (unsigned column = x; column < x + width; ++column)
			for (unsigned corner = 0; corner < 4; ++corner)
			{
				const unsigned offset = (row * 32 + column) * 4 + corner;
				staged[next].diffuse = 0x61000000u + next;
				staged[next].applyLighting = (offset / 4) % 3 != 1;
				if (staged[next].applyLighting)
					expected[offset].diffuse = staged[next].diffuse;
				++next;
			}
	// Simulate the exact prefilled PRESERVE span. Guard both neighboring
	// vertices and compare the complete tile, including masked cells and UVs.
	memset(staging, 0x39, sizeof(staging));
	memcpy(staging + 1, actual + begin, (end - begin) * sizeof(UploadVertex));
	upload.scatter(staging + 1, staged);
	if (staging[0].diffuse != 0x39393939u ||
		staging[1 + upload.vertexCount].diffuse != 0x39393939u)
		return false;
	memcpy(actual + begin, staging + 1, (end - begin) * sizeof(UploadVertex));
	return memcmp(actual, expected, sizeof(expected)) == 0;
}

static bool checkUploadSpans()
{
	HeightMapDynamicLightUpload upload;
	if (upload.plan(32, 4095, 0, 0, 1, 1) ||
		upload.plan(32, 4096, 0, 0, 0, 1) ||
		upload.plan(32, 4096, 31, 31, 2, 1) ||
		upload.plan(32, 4096, 1, 1, 1, ~0u) ||
		upload.plan(~0u, ~0u, 0, 0, 1, 1))
		return false;
	for (unsigned y = 0; y < 32; ++y)
		for (unsigned x = 0; x < 32; ++x)
			if (!checkPublication(x, y, 1 + (7 * x + y) % (32 - x),
				1 + (5 * y + x) % (32 - y)))
				return false;
	return checkPublication(0, 0, 32, 32) && checkPublication(3, 0, 1, 32) &&
		checkPublication(0, 31, 32, 1);
}

struct SampleWindow
{
	unsigned char heights[35][35];
	bool matches(const SampleWindow &other) const
	{
		return !memcmp(heights, other.heights, sizeof(heights));
	}
};

static bool checkDynamicPublication()
{
	HeightMapDynamicLightPublication<SampleWindow, 3> image;
	HeightMapDynamicLightSources<3> inputs;
	SampleWindow window;
	memset(&window, 0, sizeof(window));
	memset(&inputs, 0, sizeof(inputs));
	inputs.count = 2;
	inputs.bounds[0] = rectangle(1, 3, 5, 8, 11, 13, 15, 18);
	inputs.bounds[1] = rectangle(0, 1, 31, 31, 29, 28, 30, 31);
	inputs.lights[0].positionX = 1.0f;
	inputs.lights[1].enabled = 1;
	inputs.lights[1].midRange = 7.5;
	inputs.area.x1 = inputs.area.y1 = 32;
	image.generation = 0;
	if (image.matches(0, 9, window, inputs)) return false;
	image.remember(17, 9, window, inputs);
	if (!image.matches(17, 9, window, inputs) ||
		image.matches(18, 9, window, inputs) ||
		image.matches(17, 8, window, inputs)) return false;
	// Inactive capacity is not a dependency. All live bytes, including
	// previous bounds, signed zeros and double ranges, must still match.
	inputs.lights[2].enabled = 1;
	inputs.bounds[2].maxY = 999;
	if (!image.matches(17, 9, window, inputs)) return false;
	for (int field = 0; field < 3; ++field)
	{
		unsigned char *bytes = field == 0 ? reinterpret_cast<unsigned char *>(inputs.bounds) :
			field == 1 ? reinterpret_cast<unsigned char *>(inputs.lights) :
			reinterpret_cast<unsigned char *>(&inputs.area);
		const size_t size = field == 0 ? 2 * sizeof(inputs.bounds[0]) :
			field == 1 ? 2 * sizeof(inputs.lights[0]) : sizeof(inputs.area);
		for (size_t i = 0; i < size; ++i)
		{
			bytes[i] ^= 1;
			if (image.matches(17, 9, window, inputs)) return false;
			bytes[i] ^= 1;
		}
	}
	window.heights[34][34] = 7;
	if (image.matches(17, 9, window, inputs)) return false;
	window.heights[34][34] = 0;
	inputs.count = 1;
	if (image.matches(17, 9, window, inputs)) return false;
	inputs.count = 4;
	image.remember(18, 9, window, inputs);
	inputs.count = 2;
	return !image.matches(17, 9, window, inputs) && !image.matches(18, 9, window, inputs);
}

int main()
{
	if (!checkDynamicPublication())
	{
		fprintf(stderr, "terrain lighting retained stale inputs\n");
		return 6;
	}
	if (!checkUploadSpans())
	{
		fprintf(stderr, "terrain lighting publication differed from whole-tile scatter\n");
		return 5;
	}
	// Both inclusive boundaries, including the previous footprint, matter.
	const HeightMapDynamicLightBounds boundary = rectangle(11, 11, 11, 11,
		21, 21, 21, 21);
	if (!originalCellHit(boundary, 10, 10) ||
		!originalCellHit(boundary, 11, 11) ||
		!originalCellHit(boundary, 20, 20) ||
		!originalCellHit(boundary, 21, 21) ||
		originalCellHit(boundary, 9, 10) ||
		originalCellHit(boundary, 12, 11) ||
		originalCellHit(boundary, 19, 20) ||
		originalCellHit(boundary, 22, 21))
		return 3;
	// Separate X and Y broad-phase hits do not imply a tile hit. Also
	// exercise a single moving light with disjoint old/new axis hits.
	const HeightMapDynamicLightBounds disjointAxes[] = {
		rectangle(5, 90, 8, 95, 5, 90, 8, 95),
		rectangle(90, 5, 95, 8, 90, 5, 95, 8),
		rectangle(5, 90, 8, 95, 90, 5, 95, 8)
	};
	if (!check(32, 32, 0, 0, 63, 63, 0, 0, 0, disjointAxes, 2) ||
		!check(32, 32, 0, 0, 63, 63, 0, 0, 0, disjointAxes + 2, 1))
		return 4;
	HeightMapDynamicLightBounds cases[] = {
		boundary, // exact current and previous inclusive boundaries
		rectangle(10, 10, 14, 14, 10, 10, 14, 14), // normal
		rectangle(0, 0, 2, 2, 0, 0, 2, 2),       // edge
		rectangle(20, 20, 23, 23, 2, 2, 4, 4), // moving
		rectangle(12, 12, 12, 12, 3, 3, 8, 8), // shrinking
		rectangle(99, 99, 100, 100, 5, 5, 8, 8), // disabled old footprint
		// Exact-empty case: the caller retains its full-tile lock/Commit.
		rectangle(99, 99, 100, 100, 99, 99, 100, 100),
		rectangle(-10, -10, 100, 100, -10, -10, 100, 100) // all lit
	};
	for (unsigned n = 0; n < sizeof(cases) / sizeof(cases[0]); ++n)
		if (!check(32, 32, 0, 0, 63, 63, 0, 0, 0, cases + n, 1) ||
			!check(32, 32, 17, 25, 40, 40, 7, 3, 4, cases + n, 1) ||
			!check(7, 5, 3, 2, 7, 5, 2, 1, 3, cases + n, 1))
			return 1;
	for (int n = 0; n < 4000; ++n)
	{
		HeightMapDynamicLightBounds lights[3];
		for (int l = 0; l < 3; ++l)
		{
			const int x = static_cast<int>(nextRandom() % 64) - 16;
			const int y = static_cast<int>(nextRandom() % 64) - 16;
			const int px = static_cast<int>(nextRandom() % 64) - 16;
			const int py = static_cast<int>(nextRandom() % 64) - 16;
			lights[l] = rectangle(x, y, x + static_cast<int>(nextRandom() % 16),
				y + static_cast<int>(nextRandom() % 16), px, py,
				px + static_cast<int>(nextRandom() % 16),
				py + static_cast<int>(nextRandom() % 16));
		}
		if (!check(32, 32, static_cast<int>(nextRandom() % 32),
			static_cast<int>(nextRandom() % 32), 40, 40,
			static_cast<int>(nextRandom() % 9),
			static_cast<int>(nextRandom() % 9),
			static_cast<int>(nextRandom() % 5), lights, 3))
			return 2;
	}
	benchmark("sparse", cases[1]);
	benchmark("all-lit", cases[sizeof(cases) / sizeof(cases[0]) - 1]);
	puts("envelope mask and modeled diffuse bytes match");
	return 0;
}
