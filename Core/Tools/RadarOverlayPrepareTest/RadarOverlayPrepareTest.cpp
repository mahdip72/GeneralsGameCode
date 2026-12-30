#include "Lib/RadarOverlayKernel.h"
#include "Lib/RadarShroudUpdate.h"
#include "W3DDevice/Common/RadarOverlayPrepare.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

static int check(bool value, const char *testName, const char *expression)
{
	if (!value)
	{
		fprintf(stderr, "%s: %s\n", testName, expression);
		return 1;
	}
	return 0;
}

#define CHECK(testName, expression) \
	do { if (check((expression), testName, #expression) != 0) return 1; } while (0)

static unsigned bytesPerPixel(unsigned formatCode)
{
	return RadarOverlayBytesPerPixel(formatCode);
}

static unsigned rowBytes(unsigned width, unsigned formatCode, unsigned guard)
{
	return width * bytesPerPixel(formatCode) + guard * 2;
}

static unsigned storageSize(unsigned height, unsigned stride, unsigned guard)
{
	return guard + height * stride + guard;
}

static void initializeStorage(unsigned char *storage, unsigned count,
	unsigned char value)
{
	memset(storage, value, count);
}

static unsigned char *pixel(unsigned char *output, unsigned stride,
	unsigned bpp, unsigned x, unsigned y)
{
	return output + y * stride + x * bpp;
}

static const unsigned char *pixel(const unsigned char *output, unsigned stride,
	unsigned bpp, unsigned x, unsigned y)
{
	return output + y * stride + x * bpp;
}

static void writeExpected(unsigned char *output, unsigned stride, unsigned bpp,
	unsigned x, unsigned y, unsigned packedColor)
{
	unsigned byteIndex;
	unsigned char *destination = pixel(output, stride, bpp, x, y);
	for (byteIndex = 0; byteIndex < bpp; ++byteIndex)
	{
		destination[byteIndex] = static_cast<unsigned char>(
			(packedColor >> (byteIndex * 8)) & 0xFFu);
	}
}

static int checkBytes(const unsigned char *actual,
	const unsigned char *expected, unsigned count, const char *testName)
{
	unsigned index;
	for (index = 0; index < count; ++index)
	{
		if (actual[index] != expected[index])
		{
			fprintf(stderr, "%s: byte %u was %u, expected %u\n", testName,
				index, (unsigned)actual[index], (unsigned)expected[index]);
			return 1;
		}
	}
	return 0;
}

static int checkGuards(const unsigned char *storage, unsigned storageCount,
	const unsigned char *output, unsigned stride, unsigned bpp,
	unsigned width, unsigned height, unsigned char guardValue,
	const char *testName)
{
	unsigned index;
	for (index = 0; index < storageCount; ++index)
	{
		bool payload = false;
		unsigned y;
		for (y = 0; y < height; ++y)
		{
			const unsigned char *row = output + y * stride;
			const unsigned char *rowEnd = row + width * bpp;
			if (storage + index >= row && storage + index < rowEnd)
			{
				payload = true;
				break;
			}
		}
		if (!payload && storage[index] != guardValue)
		{
			fprintf(stderr, "%s: guard byte %u was %u\n", testName,
				index, (unsigned)storage[index]);
			return 1;
		}
	}
	return 0;
}

static RadarObjectOverlaySnapshot makeObjectSnapshot(
	const RadarObjectOverlayCommand *commands, unsigned commandCount,
	unsigned width, unsigned height, unsigned formatCode, unsigned char *output,
	unsigned stride)
{
	RadarObjectOverlaySnapshot snapshot;
	snapshot.width = width;
	snapshot.height = height;
	snapshot.bytesPerPixel = bytesPerPixel(formatCode);
	snapshot.formatCode = formatCode;
	snapshot.rowBytes = stride;
	snapshot.commandCount = commandCount;
	snapshot.commandCapacity = commandCount;
	snapshot.commands = commands;
	snapshot.output = output;
	return snapshot;
}

static RadarShroudOverlaySnapshot makeShroudSnapshot(
	const RadarShroudOverlayCommand *commands, unsigned commandCount,
	unsigned width, unsigned height, unsigned formatCode, unsigned char *output,
	unsigned stride)
{
	RadarShroudOverlaySnapshot snapshot;
	snapshot.width = width;
	snapshot.height = height;
	snapshot.bytesPerPixel = bytesPerPixel(formatCode);
	snapshot.formatCode = formatCode;
	snapshot.rowBytes = stride;
	snapshot.commandCount = commandCount;
	snapshot.commandCapacity = commandCount;
	snapshot.commands = commands;
	snapshot.output = output;
	return snapshot;
}

static int checkPixels(const unsigned char *actual, const unsigned char *expected,
	unsigned stride, unsigned bpp, unsigned width, unsigned height,
	const char *testName)
{
	unsigned x;
	unsigned y;
	for (y = 0; y < height; ++y)
	{
		for (x = 0; x < width; ++x)
		{
			if (checkBytes(pixel(actual, stride, bpp, x, y),
				pixel(expected, stride, bpp, x, y), bpp, testName) != 0)
			{
				return 1;
			}
		}
	}
	return 0;
}

static int testSupportedFormatsAndPacking()
{
	const char *testName = "testSupportedFormatsAndPacking";
	CHECK(testName, RadarOverlayBytesPerPixel(
		RADAR_OVERLAY_FORMAT_A8R8G8B8) == 4);
	CHECK(testName, RadarOverlayBytesPerPixel(
		RADAR_OVERLAY_FORMAT_A4R4G4B4) == 2);
	CHECK(testName, RadarOverlayBytesPerPixel(0) == 0);
	CHECK(testName, RadarOverlayBytesPerPixel(0xFFFFFFFFu) == 0);
	return 0;
}

static int testObjectRowsPreserveOrderClippingAndGuards(unsigned formatCode)
{
	const char *testName = "testObjectRowsPreserveOrderClippingAndGuards";
	const unsigned width = 4;
	const unsigned height = 4;
	const unsigned guard = 3;
	const unsigned bpp = bytesPerPixel(formatCode);
	const unsigned stride = rowBytes(width, formatCode, guard);
	const unsigned count = storageSize(height, stride, guard);
	const unsigned char guardValue = 0xE1;
	const unsigned firstColor = 0x11223344u;
	const unsigned secondColor = 0xAABBCCDDu;
	const unsigned clippedColor = 0x0F1E2D3Cu;
	const unsigned edgeColor = 0x55667788u;
	RadarObjectOverlayCommand commands[4];
	unsigned char serialStorage[128];
	unsigned char splitStorage[128];
	unsigned char expectedStorage[128];
	RadarObjectOverlaySnapshot serial;
	RadarObjectOverlaySnapshot split;
	unsigned char *serialOutput;
	unsigned char *splitOutput;
	unsigned char *expectedOutput;

	commands[0].x = 0;
	commands[0].y = 0;
	commands[0].packedColor = firstColor;
	commands[1].x = 1;
	commands[1].y = 0;
	commands[1].packedColor = secondColor;
	commands[2].x = -1;
	commands[2].y = 1;
	commands[2].packedColor = clippedColor;
	commands[3].x = 3;
	commands[3].y = 3;
	commands[3].packedColor = edgeColor;

	initializeStorage(serialStorage, sizeof(serialStorage), guardValue);
	initializeStorage(splitStorage, sizeof(splitStorage), guardValue);
	initializeStorage(expectedStorage, sizeof(expectedStorage), guardValue);
	serialOutput = serialStorage + guard;
	splitOutput = splitStorage + guard;
	expectedOutput = expectedStorage + guard;
	serial = makeObjectSnapshot(commands, 4, width, height, formatCode,
		serialOutput, stride);
	split = makeObjectSnapshot(commands, 4, width, height, formatCode,
		splitOutput, stride);

	/* Command 0: (0,0), (0,1), (1,1), (1,0). */
	writeExpected(expectedOutput, stride, bpp, 0, 0, firstColor);
	writeExpected(expectedOutput, stride, bpp, 0, 1, firstColor);
	writeExpected(expectedOutput, stride, bpp, 1, 1, firstColor);
	writeExpected(expectedOutput, stride, bpp, 1, 0, firstColor);
	/* Command 1 overwrites the two overlaps and writes two new pixels. */
	writeExpected(expectedOutput, stride, bpp, 1, 0, secondColor);
	writeExpected(expectedOutput, stride, bpp, 1, 1, secondColor);
	writeExpected(expectedOutput, stride, bpp, 2, 1, secondColor);
	writeExpected(expectedOutput, stride, bpp, 2, 0, secondColor);
	/* x == -1 still permits the x + 1 footprint points at column zero. */
	writeExpected(expectedOutput, stride, bpp, 0, 2, clippedColor);
	writeExpected(expectedOutput, stride, bpp, 0, 1, clippedColor);
	/* Only the first point of the bottom-right command is in bounds. */
	writeExpected(expectedOutput, stride, bpp, 3, 3, edgeColor);

	CHECK(testName, PackRadarObjectRows(serial, 0, height));
	CHECK(testName, checkPixels(serialOutput, expectedOutput, stride, bpp,
		width, height, testName) == 0);
	CHECK(testName, checkGuards(serialStorage, count, serialOutput, stride, bpp,
		width, height, guardValue, testName) == 0);
	CHECK(testName, PackRadarObjectRows(split, 0, height / 2));
	CHECK(testName, PackRadarObjectRows(split, height / 2, height));
	CHECK(testName, checkBytes(splitStorage, serialStorage, count, testName) == 0);
	CHECK(testName, checkGuards(splitStorage, count, splitOutput, stride, bpp,
		width, height, guardValue, testName) == 0);
	return 0;
}

static int testObjectExtremeCoordinatesDoNotOverflow()
{
	const char *testName = "testObjectExtremeCoordinatesDoNotOverflow";
	const unsigned width = 3;
	const unsigned height = 3;
	const unsigned bpp = 4;
	const unsigned stride = width * bpp + 4;
	unsigned char storage[64];
	RadarObjectOverlayCommand commands[4];
	RadarObjectOverlaySnapshot snapshot;
	unsigned char *output = storage + 2;
	unsigned x;
	unsigned y;

	commands[0].x = INT_MIN;
	commands[0].y = INT_MIN;
	commands[0].packedColor = 0x01020304u;
	commands[1].x = INT_MAX;
	commands[1].y = INT_MAX;
	commands[1].packedColor = 0x05060708u;
	commands[2].x = -1;
	commands[2].y = -1;
	commands[2].packedColor = 0xA1B2C3D4u;
	commands[3].x = INT_MAX;
	commands[3].y = 0;
	commands[3].packedColor = 0xF1F2F3F4u;
	initializeStorage(storage, sizeof(storage), 0xC7);
	snapshot = makeObjectSnapshot(commands, 4, width, height,
		RADAR_OVERLAY_FORMAT_A8R8G8B8, output, stride);
	CHECK(testName, PackRadarObjectRows(snapshot, 0, height));
	for (y = 0; y < height; ++y)
	{
		for (x = 0; x < width; ++x)
		{
			const unsigned char *actual = pixel(output, stride, bpp, x, y);
			if (x == 0 && y == 0)
			{
				const unsigned char expected[] = { 0xD4, 0xC3, 0xB2, 0xA1 };
				CHECK(testName, checkBytes(actual, expected, 4, testName) == 0);
			}
			else
			{
				unsigned byteIndex;
				for (byteIndex = 0; byteIndex < bpp; ++byteIndex)
					CHECK(testName, actual[byteIndex] == 0xC7);
			}
		}
	}
	return 0;
}

static int testShroudRowsAreInclusiveOrderedAndClipped(unsigned formatCode)
{
	const char *testName = "testShroudRowsAreInclusiveOrderedAndClipped";
	const unsigned width = 5;
	const unsigned height = 4;
	const unsigned guard = 2;
	const unsigned bpp = bytesPerPixel(formatCode);
	const unsigned stride = rowBytes(width, formatCode, guard);
	const unsigned count = storageSize(height, stride, guard);
	const unsigned char guardValue = 0xD2;
	const unsigned firstColor = 0x10203040u;
	const unsigned secondColor = 0xA0B0C0D0u;
	const unsigned clippedColor = 0x50607080u;
	RadarShroudOverlayCommand commands[4];
	unsigned char serialStorage[128];
	unsigned char splitStorage[128];
	unsigned char expectedStorage[128];
	RadarShroudOverlaySnapshot serial;
	RadarShroudOverlaySnapshot split;
	unsigned char *serialOutput;
	unsigned char *splitOutput;
	unsigned char *expectedOutput;

	commands[0].minX = 1;
	commands[0].minY = 1;
	commands[0].maxX = 3;
	commands[0].maxY = 2;
	commands[0].packedColor = firstColor;
	commands[1].minX = 2;
	commands[1].minY = 0;
	commands[1].maxX = 4;
	commands[1].maxY = 1;
	commands[1].packedColor = secondColor;
	commands[2].minX = -2;
	commands[2].minY = -1;
	commands[2].maxX = 1;
	commands[2].maxY = 0;
	commands[2].packedColor = clippedColor;
	commands[3].minX = 4;
	commands[3].minY = 3;
	commands[3].maxX = 2;
	commands[3].maxY = 3;
	commands[3].packedColor = 0xFFFFFFFFu;

	initializeStorage(serialStorage, sizeof(serialStorage), guardValue);
	initializeStorage(splitStorage, sizeof(splitStorage), guardValue);
	initializeStorage(expectedStorage, sizeof(expectedStorage), guardValue);
	serialOutput = serialStorage + guard;
	splitOutput = splitStorage + guard;
	expectedOutput = expectedStorage + guard;
	serial = makeShroudSnapshot(commands, 4, width, height, formatCode,
		serialOutput, stride);
	split = makeShroudSnapshot(commands, 4, width, height, formatCode,
		splitOutput, stride);

	/* Command 0 is inclusive; command 1 overwrites its row-1 overlap. */
	writeExpected(expectedOutput, stride, bpp, 1, 1, firstColor);
	writeExpected(expectedOutput, stride, bpp, 1, 2, firstColor);
	writeExpected(expectedOutput, stride, bpp, 2, 1, secondColor);
	writeExpected(expectedOutput, stride, bpp, 3, 1, secondColor);
	writeExpected(expectedOutput, stride, bpp, 2, 2, firstColor);
	writeExpected(expectedOutput, stride, bpp, 3, 2, firstColor);
	writeExpected(expectedOutput, stride, bpp, 4, 0, secondColor);
	writeExpected(expectedOutput, stride, bpp, 4, 1, secondColor);
	writeExpected(expectedOutput, stride, bpp, 2, 0, secondColor);
	writeExpected(expectedOutput, stride, bpp, 3, 0, secondColor);
	writeExpected(expectedOutput, stride, bpp, 0, 0, clippedColor);
	writeExpected(expectedOutput, stride, bpp, 1, 0, clippedColor);
	CHECK(testName, PackRadarShroudRows(serial, 0, height));
	CHECK(testName, checkPixels(serialOutput, expectedOutput, stride, bpp,
		width, height, testName) == 0);
	CHECK(testName, checkGuards(serialStorage, count, serialOutput, stride, bpp,
		width, height, guardValue, testName) == 0);
	CHECK(testName, PackRadarShroudRows(split, 0, 2));
	CHECK(testName, PackRadarShroudRows(split, 2, height));
	CHECK(testName, checkBytes(splitStorage, serialStorage, count, testName) == 0);
	CHECK(testName, checkGuards(splitStorage, count, splitOutput, stride, bpp,
		width, height, guardValue, testName) == 0);
	return 0;
}

static int testShroudExtremeAndEmptyCommands()
{
	const char *testName = "testShroudExtremeAndEmptyCommands";
	const unsigned width = 3;
	const unsigned height = 2;
	const unsigned bpp = 4;
	const unsigned stride = width * bpp + 2;
	unsigned char storage[32];
	RadarShroudOverlayCommand commands[2];
	RadarShroudOverlaySnapshot snapshot;
	unsigned char *output = storage + 1;
	unsigned x;
	unsigned y;

	commands[0].minX = INT_MIN;
	commands[0].minY = INT_MIN;
	commands[0].maxX = INT_MAX;
	commands[0].maxY = INT_MAX;
	commands[0].packedColor = 0x01020304u;
	commands[1].minX = INT_MAX;
	commands[1].minY = INT_MAX;
	commands[1].maxX = INT_MIN;
	commands[1].maxY = INT_MIN;
	commands[1].packedColor = 0xAABBCCDDu;
	initializeStorage(storage, sizeof(storage), 0xB6);
	snapshot = makeShroudSnapshot(commands, 2, width, height,
		RADAR_OVERLAY_FORMAT_A8R8G8B8, output, stride);
	CHECK(testName, PackRadarShroudRows(snapshot, 0, height));
	for (y = 0; y < height; ++y)
		for (x = 0; x < width; ++x)
		{
			const unsigned char *actual = pixel(output, stride, bpp, x, y);
			const unsigned char expected[] = { 0x04, 0x03, 0x02, 0x01 };
			CHECK(testName, checkBytes(actual, expected, bpp, testName) == 0);
		}
	return 0;
}

static void initializeObjectSnapshot(RadarObjectOverlaySnapshot *snapshot,
	unsigned char *output)
{
	memset(snapshot, 0, sizeof(*snapshot));
	snapshot->width = 2;
	snapshot->height = 2;
	snapshot->bytesPerPixel = 4;
	snapshot->formatCode = RADAR_OVERLAY_FORMAT_A8R8G8B8;
	snapshot->rowBytes = 8;
	snapshot->output = output;
}

static void initializeShroudSnapshot(RadarShroudOverlaySnapshot *snapshot,
	unsigned char *output)
{
	memset(snapshot, 0, sizeof(*snapshot));
	snapshot->width = 2;
	snapshot->height = 2;
	snapshot->bytesPerPixel = 4;
	snapshot->formatCode = RADAR_OVERLAY_FORMAT_A8R8G8B8;
	snapshot->rowBytes = 8;
	snapshot->output = output;
}

static int testInvalidSnapshotsDoNotWrite()
{
	const char *testName = "testInvalidSnapshotsDoNotWrite";
	unsigned char storage[32];
	unsigned char before[32];
	RadarObjectOverlayCommand objectCommand;
	RadarShroudOverlayCommand shroudCommand;
	RadarObjectOverlaySnapshot object;
	RadarShroudOverlaySnapshot shroud;

	objectCommand.x = 0;
	objectCommand.y = 0;
	objectCommand.packedColor = 0x11223344u;
	shroudCommand.minX = 0;
	shroudCommand.minY = 0;
	shroudCommand.maxX = 1;
	shroudCommand.maxY = 1;
	shroudCommand.packedColor = 0x55667788u;
	initializeStorage(storage, sizeof(storage), 0x9A);
	memcpy(before, storage, sizeof(storage));
	initializeObjectSnapshot(&object, storage);
	initializeShroudSnapshot(&shroud, storage);

	object.commands = &objectCommand;
	object.commandCount = 1;
	object.commandCapacity = 1;
	shroud.commands = &shroudCommand;
	shroud.commandCount = 1;
	shroud.commandCapacity = 1;
	CHECK(testName, PackRadarObjectRows(object, 0, 2));
	memcpy(storage, before, sizeof(storage));
	CHECK(testName, PackRadarShroudRows(shroud, 0, 2));
	memcpy(storage, before, sizeof(storage));

	object.width = 0;
	CHECK(testName, !PackRadarObjectRows(object, 0, 2));
	CHECK(testName, checkBytes(storage, before, sizeof(storage), testName) == 0);
	object.width = static_cast<unsigned>(INT_MAX) + 1u;
	CHECK(testName, !PackRadarObjectRows(object, 0, 2));
	CHECK(testName, checkBytes(storage, before, sizeof(storage), testName) == 0);
	object.width = 2;
	object.bytesPerPixel = 2;
	CHECK(testName, !PackRadarObjectRows(object, 0, 2));
	CHECK(testName, checkBytes(storage, before, sizeof(storage), testName) == 0);
	object.bytesPerPixel = 4;
	object.rowBytes = 7;
	CHECK(testName, !PackRadarObjectRows(object, 0, 2));
	CHECK(testName, checkBytes(storage, before, sizeof(storage), testName) == 0);
	object.rowBytes = 8;
	object.commands = 0;
	CHECK(testName, !PackRadarObjectRows(object, 0, 2));
	CHECK(testName, checkBytes(storage, before, sizeof(storage), testName) == 0);
	object.commands = &objectCommand;
	object.commandCount = 1;
	object.commandCapacity = 0;
	CHECK(testName, !PackRadarObjectRows(object, 0, 2));
	CHECK(testName, checkBytes(storage, before, sizeof(storage), testName) == 0);
	object.commandCapacity = 1;
	CHECK(testName, !PackRadarObjectRows(object, 2, 1));
	CHECK(testName, checkBytes(storage, before, sizeof(storage), testName) == 0);
	CHECK(testName, !PackRadarObjectRows(object, 0, 3));
	CHECK(testName, checkBytes(storage, before, sizeof(storage), testName) == 0);

	shroud.width = 0;
	CHECK(testName, !PackRadarShroudRows(shroud, 0, 2));
	CHECK(testName, checkBytes(storage, before, sizeof(storage), testName) == 0);
	shroud.width = 2;
	shroud.bytesPerPixel = 4;
	shroud.formatCode = RADAR_OVERLAY_FORMAT_UNKNOWN;
	CHECK(testName, !PackRadarShroudRows(shroud, 0, 2));
	CHECK(testName, checkBytes(storage, before, sizeof(storage), testName) == 0);
	shroud.formatCode = RADAR_OVERLAY_FORMAT_A8R8G8B8;
	shroud.commands = 0;
	shroud.commandCount = 1;
	CHECK(testName, !PackRadarShroudRows(shroud, 0, 2));
	CHECK(testName, checkBytes(storage, before, sizeof(storage), testName) == 0);
	shroud.commands = &shroudCommand;
	shroud.commandCapacity = 0;
	CHECK(testName, !PackRadarShroudRows(shroud, 0, 2));
	CHECK(testName, checkBytes(storage, before, sizeof(storage), testName) == 0);
	shroud.commandCapacity = 1;
	shroud.rowBytes = 7;
	CHECK(testName, !PackRadarShroudRows(shroud, 0, 2));
	CHECK(testName, checkBytes(storage, before, sizeof(storage), testName) == 0);
	shroud.rowBytes = 8;
	CHECK(testName, shroud.output != 0);
	shroud.output = 0;
	CHECK(testName, !PackRadarShroudRows(shroud, 0, 2));
	CHECK(testName, checkBytes(storage, before, sizeof(storage), testName) == 0);
	return 0;
}

static int testKernelsWriteOnlyAssignedRows()
{
	const char *testName = "testKernelsWriteOnlyAssignedRows";
	const unsigned width = 4;
	const unsigned height = 4;
	const unsigned stride = width * 4 + 3;
	unsigned char objectStorage[80];
	unsigned char shroudStorage[80];
	unsigned char before[80];
	RadarObjectOverlayCommand objectCommand;
	RadarShroudOverlayCommand shroudCommand;
	RadarObjectOverlaySnapshot object;
	RadarShroudOverlaySnapshot shroud;
	unsigned row;

	objectCommand.x = 0;
	objectCommand.y = 0;
	objectCommand.packedColor = 0x11223344u;
	shroudCommand.minX = 0;
	shroudCommand.minY = 0;
	shroudCommand.maxX = 3;
	shroudCommand.maxY = 3;
	shroudCommand.packedColor = 0x55667788u;
	initializeStorage(objectStorage, sizeof(objectStorage), 0x6A);
	initializeStorage(shroudStorage, sizeof(shroudStorage), 0x6A);
	initializeStorage(before, sizeof(before), 0x6A);
	object = makeObjectSnapshot(&objectCommand, 1, width, height,
		RADAR_OVERLAY_FORMAT_A8R8G8B8, objectStorage, stride);
	shroud = makeShroudSnapshot(&shroudCommand, 1, width, height,
		RADAR_OVERLAY_FORMAT_A8R8G8B8, shroudStorage, stride);

	CHECK(testName, PackRadarObjectRows(object, 1, 2));
	CHECK(testName, PackRadarShroudRows(shroud, 1, 2));
	for (row = 0; row < height; ++row)
	{
		if (row == 1)
			continue;
		CHECK(testName, checkBytes(objectStorage + row * stride,
			before + row * stride, stride, testName) == 0);
		CHECK(testName, checkBytes(shroudStorage + row * stride,
			before + row * stride, stride, testName) == 0);
	}
	return 0;
}

static int testEmptyCommandsPreserveExistingBytes()
{
	const char *testName = "testEmptyCommandsPreserveExistingBytes";
	unsigned char storage[32];
	unsigned char before[32];
	RadarObjectOverlaySnapshot object;
	RadarShroudOverlaySnapshot shroud;
	initializeStorage(storage, sizeof(storage), 0x4D);
	memcpy(before, storage, sizeof(storage));
	initializeObjectSnapshot(&object, storage);
	initializeShroudSnapshot(&shroud, storage);
	CHECK(testName, PackRadarObjectRows(object, 0, 0));
	CHECK(testName, PackRadarObjectRows(object, 0, 2));
	CHECK(testName, PackRadarShroudRows(shroud, 0, 0));
	CHECK(testName, PackRadarShroudRows(shroud, 0, 2));
	CHECK(testName, checkBytes(storage, before, sizeof(storage), testName) == 0);
	return 0;
}

struct OverlayPublicationProbe
{
	unsigned char pixels[64];
	int pitch;
	bool stable, failLock, failCommit;
	unsigned locks, reads, writes;
	void *Lock(int *stride)
	{
		++locks;
		*stride = pitch;
		return failLock ? 0 : pixels;
	}
	bool Has_Stable_Native_CPU_Content() const { return stable; }
	void Unlock_Read_Only() { ++reads; }
	bool Unlock_Native_Surface() { ++writes; return !failCommit; }
};

static int testCompleteOverlayPublication(unsigned format)
{
	const char *testName = "complete object overlay";
	const unsigned bpp = bytesPerPixel(format);
	const unsigned bytes = 16 * bpp;
	OverlayPublicationProbe surface;
	memset(&surface, 0, sizeof(surface));
	memset(surface.pixels, 0x99, sizeof(surface.pixels));
	surface.pitch = static_cast<int>(4 * bpp);
	surface.stable = true;
	RadarObjectOverlayBatch image;
	CHECK(testName, image.initialize(4, 4, format, 3));
	CHECK(testName, image.append(0, 0, 0x12345678u));
	CHECK(testName, image.append(1, 1, 0x99aabbccu));
	CHECK(testName, image.append(-1, 3, 0x778899aau));
	CHECK(testName, PackRadarObjectRows(image.snapshot(), 0, 4));
	unsigned char expected[64] = {0};
	for (unsigned i = 0; i < 4; ++i)
		writeExpected(expected, 4 * bpp, bpp, i % 2, i / 2, 0x12345678u);
	for (unsigned i = 0; i < 4; ++i)
		writeExpected(expected, 4 * bpp, bpp, 1 + i % 2, 1 + i / 2, 0x99aabbccu);
	writeExpected(expected, 4 * bpp, bpp, 0, 3, 0x778899aau);
	CHECK(testName, PublishRadarOverlayImage(surface, surface, image) == RADAR_OVERLAY_PUBLISHED);
	CHECK(testName, surface.writes == 1 && !memcmp(surface.pixels, expected, bytes));
	CHECK(testName, PublishRadarOverlayImage(surface, surface, image) == RADAR_OVERLAY_UNCHANGED);
	CHECK(testName, surface.writes == 1 && surface.reads == 1);
	// A pending or failed upload forces publication even on exact equality.
	surface.stable = false;
	CHECK(testName, PublishRadarOverlayImage(surface, surface, image) == RADAR_OVERLAY_PUBLISHED);
	CHECK(testName, surface.writes == 2);
	surface.stable = true;
	for (unsigned i = 0; i < bytes; ++i)
	{
		surface.pixels[i] ^= 1;
		CHECK(testName, PublishRadarOverlayImage(surface, surface, image) == RADAR_OVERLAY_PUBLISHED);
		CHECK(testName, surface.writes == 3 + i && !memcmp(surface.pixels, expected, bytes));
	}
	RadarObjectOverlayBatch empty;
	CHECK(testName, empty.initialize(4, 4, format, 0));
	const unsigned before = surface.writes;
	++surface.pitch;
	CHECK(testName, PublishRadarOverlayImage(surface, surface, empty) == RADAR_OVERLAY_FALLBACK);
	CHECK(testName, surface.writes == before && surface.reads == 2 && !memcmp(surface.pixels, expected, bytes));
	--surface.pitch;
	surface.failLock = true;
	CHECK(testName, PublishRadarOverlayImage(surface, surface, empty) == RADAR_OVERLAY_FAILED);
	CHECK(testName, surface.writes == before && surface.reads == 2);
	surface.failLock = false;
	surface.failCommit = true;
	CHECK(testName, PublishRadarOverlayImage(surface, surface, empty) == RADAR_OVERLAY_FAILED);
	CHECK(testName, surface.writes == before + 1 && surface.reads == 2);
	memset(expected, 0, bytes);
	CHECK(testName, !memcmp(surface.pixels, expected, bytes));
	surface.stable = false;
	surface.failCommit = false;
	CHECK(testName, PublishRadarOverlayImage(surface, surface, empty) == RADAR_OVERLAY_PUBLISHED);
	CHECK(testName, surface.writes == before + 2 && surface.locks == surface.writes + surface.reads + 1);
	return 0;
}

static int testObjectBatchStorageTracksCountAndCapacity()
{
	const char *testName = "testObjectBatchStorageTracksCountAndCapacity";
	RadarObjectOverlayBatch batch;
	RadarObjectOverlayCommand first;
	RadarObjectOverlayCommand second;
	const RadarObjectOverlaySnapshot *snapshot;

	first.x = 1;
	first.y = 2;
	first.packedColor = 0x11223344u;
	second.x = -1;
	second.y = 3;
	second.packedColor = 0xAABBCCDDu;

	CHECK(testName, batch.initialize(4, 4,
		RADAR_OVERLAY_FORMAT_A8R8G8B8, 2));
	CHECK(testName, batch.isAllocated());
	snapshot = &batch.snapshot();
	CHECK(testName, snapshot->width == 4);
	CHECK(testName, snapshot->height == 4);
	CHECK(testName, snapshot->bytesPerPixel == 4);
	CHECK(testName, snapshot->rowBytes == 16);
	CHECK(testName, snapshot->commandCount == 0);
	CHECK(testName, snapshot->commandCapacity == 2);
	CHECK(testName, snapshot->commands != 0);
	CHECK(testName, snapshot->output != 0);
	CHECK(testName, batch.append(first));
	CHECK(testName, batch.append(second));
	CHECK(testName, !batch.append(first));
	memset(batch.output(), 0xCC, 4 * 4 * 4);
	CHECK(testName, PackRadarObjectRows(batch.snapshot(), 0, 4));
	CHECK(testName, pixel(batch.output(), 16, 4, 1, 2)[0] == 0x44);
	snapshot = &batch.snapshot();
	CHECK(testName, snapshot->commandCount == 2);
	CHECK(testName, snapshot->commandCapacity == 2);
	CHECK(testName, snapshot->commands[0].x == first.x);
	CHECK(testName, snapshot->commands[1].packedColor == second.packedColor);
	batch.reset();
	CHECK(testName, !batch.isAllocated());
	CHECK(testName, batch.snapshot().commandCount == 0);
	CHECK(testName, batch.snapshot().commandCapacity == 0);
	CHECK(testName, batch.snapshot().commands == 0);
	CHECK(testName, batch.snapshot().output == 0);
	return 0;
}

static int testShroudBatchStorageAllowsEmptyBoundedOutput()
{
	const char *testName = "testShroudBatchStorageAllowsEmptyBoundedOutput";
	RadarShroudOverlayBatch batch;
	RadarShroudOverlayBatch serialBatch;
	RadarShroudOverlayCommand command;

	command.minX = 0;
	command.minY = 0;
	command.maxX = 1;
	command.maxY = 1;
	command.packedColor = 0x55667788u;
	CHECK(testName, batch.initialize(3, 2,
		RADAR_OVERLAY_FORMAT_A4R4G4B4, 0));
	CHECK(testName, batch.isAllocated());
	CHECK(testName, batch.snapshot().commandCount == 0);
	CHECK(testName, batch.snapshot().commandCapacity == 0);
	CHECK(testName, batch.snapshot().commands == 0);
	CHECK(testName, batch.snapshot().rowBytes == 6);
	CHECK(testName, !batch.append(command));
	CHECK(testName, serialBatch.initialize(3, 2,
		RADAR_OVERLAY_FORMAT_A4R4G4B4, 1));
	CHECK(testName, serialBatch.append(command));
	memset(serialBatch.output(), 0xB1, 12);
	CHECK(testName, PackRadarShroudRows(serialBatch.snapshot(), 0, 2));
	CHECK(testName, pixel(serialBatch.output(), 6, 2, 1, 1)[0] == 0x88);
	batch.reset();
	serialBatch.reset();
	CHECK(testName, !batch.isAllocated());
	return 0;
}

static int testShroudBatchAutomaticCapacityUsesRemainingBudget()
{
	const char *testName =
		"testShroudBatchAutomaticCapacityUsesRemainingBudget";
	const unsigned width = 64;
	const unsigned height = 64;
	const unsigned formatCode = RADAR_OVERLAY_FORMAT_A8R8G8B8;
	const unsigned outputBytes = width * height * 4;
	const unsigned expectedCapacity =
		(RadarShroudOverlayBatch::MAX_BYTES - outputBytes) /
		static_cast<unsigned>(sizeof(RadarShroudOverlayCommand));
	RadarShroudOverlayBatch batch;

	CHECK(testName, batch.initialize(width, height, formatCode));
	CHECK(testName, batch.isAllocated());
	CHECK(testName, batch.commandCapacity() == expectedCapacity);
	CHECK(testName, batch.snapshot().commandCapacity == expectedCapacity);
	CHECK(testName, expectedCapacity > 0);
	return 0;
}

static int testShroudBatchOverflowPreservesPrefixAndOrder()
{
	const char *testName = "testShroudBatchOverflowPreservesPrefixAndOrder";
	RadarShroudOverlayBatch batch;
	RadarShroudOverlayCommand first;
	RadarShroudOverlayCommand second;
	RadarShroudOverlayCommand overflow;

	first.minX = 0;
	first.minY = 0;
	first.maxX = 1;
	first.maxY = 1;
	first.packedColor = 0x10203040u;
	second.minX = 0;
	second.minY = 0;
	second.maxX = 1;
	second.maxY = 1;
	second.packedColor = 0xA0B0C0D0u;
	overflow.minX = 0;
	overflow.minY = 0;
	overflow.maxX = 1;
	overflow.maxY = 1;
	overflow.packedColor = 0x55667788u;

	CHECK(testName, batch.initialize(2, 2,
		RADAR_OVERLAY_FORMAT_A8R8G8B8, 2));
	CHECK(testName, batch.append(first));
	CHECK(testName, batch.append(second));
	CHECK(testName, batch.isFull());
	CHECK(testName, !batch.append(overflow));
	CHECK(testName, batch.commandCount() == 2);
	CHECK(testName, batch.snapshot().commands[0].packedColor ==
		first.packedColor);
	CHECK(testName, batch.snapshot().commands[1].packedColor ==
		second.packedColor);
	memset(batch.output(), 0, 16);
	CHECK(testName, PackRadarShroudRows(batch.snapshot(), 0, 2));
	CHECK(testName, pixel(batch.output(), 8, 4, 0, 0)[0] == 0xD0);
	CHECK(testName, pixel(batch.output(), 8, 4, 0, 0)[1] == 0xC0);
	CHECK(testName, pixel(batch.output(), 8, 4, 0, 0)[2] == 0xB0);
	CHECK(testName, pixel(batch.output(), 8, 4, 0, 0)[3] == 0xA0);
	batch.clearCommands();
	CHECK(testName, batch.commandCount() == 0);
	CHECK(testName, batch.commandCapacity() == 2);
	CHECK(testName, batch.isAllocated());
	CHECK(testName, batch.append(overflow));
	CHECK(testName, PackRadarShroudRows(batch.snapshot(), 0, 2));
	CHECK(testName, pixel(batch.output(), 8, 4, 0, 0)[0] == 0x88);
	return 0;
}

static int testOverlayBatchStorageRejectsCheckedOverflow()
{
	const char *testName = "testOverlayBatchStorageRejectsCheckedOverflow";
	RadarObjectOverlayBatch object;
	RadarShroudOverlayBatch shroud;

	CHECK(testName, !object.initialize(0, 4,
		RADAR_OVERLAY_FORMAT_A8R8G8B8, 1));
	CHECK(testName, !object.initialize(4, 4,
		RADAR_OVERLAY_FORMAT_UNKNOWN, 1));
	CHECK(testName, !object.initialize(0xFFFFFFFFu, 0xFFFFFFFFu,
		RADAR_OVERLAY_FORMAT_A8R8G8B8, 1));
	CHECK(testName, !object.initialize(4, 4,
		RADAR_OVERLAY_FORMAT_A8R8G8B8, 0xFFFFFFFFu));
	CHECK(testName, !shroud.initialize(4, 4,
		RADAR_OVERLAY_FORMAT_A4R4G4B4, 0xFFFFFFFFu));
	CHECK(testName, !object.isAllocated());
	CHECK(testName, !shroud.isAllocated());
	return 0;
}

static int testObjectBatchServiceSuccessAndSerialFallback()
{
	const char *testName =
		"testObjectBatchServiceSuccessAndSerialFallback";
	RadarObjectOverlayBatch batch;
	RadarTerrainPrepareService service;
	unsigned char expected[64];

	CHECK(testName, batch.initialize(4, 4,
		RADAR_OVERLAY_FORMAT_A8R8G8B8, 2));
	CHECK(testName, batch.append(0, 0, 0x10203040u));
	CHECK(testName, batch.append(2, 2, 0xA0B0C0D0u));
	memset(batch.output(), 0x91, sizeof(expected));
	memcpy(expected, batch.output(), sizeof(expected));
	CHECK(testName, PackRadarObjectRows(batch.snapshot(), 0, 4));
	memcpy(expected, batch.output(), sizeof(expected));

	memset(batch.output(), 0x91, sizeof(expected));
	CHECK(testName, service.initialize(2, 2));
	{
		RadarOverlayPrepareLease lease(service, 41);
		CHECK(testName, RunRadarObjectOverlayBatch(batch, lease));
		CHECK(testName, lease.isActive());
	}
	CHECK(testName, memcmp(batch.output(), expected, sizeof(expected)) == 0);
	CHECK(testName, !service.hasLease());
#if defined(RTS_BUILD_CORE_EXTRAS)
	CHECK(testName, service.pendingTaskCount() == 0);
#endif
	service.shutdown();

	memset(batch.output(), 0x91, sizeof(expected));
	{
		RadarOverlayPrepareLease lease(service, 42);
		CHECK(testName, RunRadarObjectOverlayBatch(batch, lease));
		CHECK(testName, !lease.isActive());
	}
	CHECK(testName, memcmp(batch.output(), expected, sizeof(expected)) == 0);
	CHECK(testName, !service.hasLease());
	return 0;
}

static int testShroudBatchServiceSuccessAndLeaseDenial()
{
	const char *testName =
		"testShroudBatchServiceSuccessAndLeaseDenial";
	RadarShroudOverlayBatch batch;
	RadarTerrainPrepareService service;
	unsigned char expected[64];

	CHECK(testName, batch.initialize(4, 4,
		RADAR_OVERLAY_FORMAT_A8R8G8B8, 2));
	CHECK(testName, batch.append(0, 0, 2, 2, 0x10203040u));
	CHECK(testName, batch.append(1, 1, 3, 3, 0xA0B0C0D0u));
	memset(batch.output(), 0x72, sizeof(expected));
	memcpy(expected, batch.output(), sizeof(expected));
	CHECK(testName, PackRadarShroudRows(batch.snapshot(), 0, 4));
	memcpy(expected, batch.output(), sizeof(expected));

	CHECK(testName, service.initialize(2, 2));
	memset(batch.output(), 0x72, sizeof(expected));
	{
		RadarOverlayPrepareLease lease(service, 51);
		CHECK(testName, RunRadarShroudOverlayBatch(batch, lease));
		CHECK(testName, lease.isActive());
	}
	CHECK(testName, memcmp(batch.output(), expected, sizeof(expected)) == 0);
	CHECK(testName, !service.hasLease());

	CHECK(testName, service.tryAcquire(61));
	memset(batch.output(), 0x72, sizeof(expected));
	{
		RadarOverlayPrepareLease lease(service, 62);
		CHECK(testName, RunRadarShroudOverlayBatch(batch, lease));
		CHECK(testName, !lease.isActive());
	}
	CHECK(testName, memcmp(batch.output(), expected, sizeof(expected)) == 0);
	CHECK(testName, service.hasLease());
	CHECK(testName, service.activeConsumer() == 61);
	service.release(61);
	CHECK(testName, !service.hasLease());
	service.shutdown();
	return 0;
}

#if defined(RTS_BUILD_CORE_EXTRAS)
enum RadarOverlayPrepareTaskRuntimeFaultEvent
{
	RADAR_OVERLAY_TASK_RUNTIME_FAIL_THREAD_RESERVE = 4,
	RADAR_OVERLAY_TASK_RUNTIME_FAIL_QUEUE_PUSH = 5
};

extern "C" void rts_task_runtime_set_test_allocation_fault(
	unsigned event, unsigned occurrence);

static int testOverlayBatchServiceFailureFallbacks()
{
	const char *testName = "testOverlayBatchServiceFailureFallbacks";
	RadarObjectOverlayBatch batch;
	RadarTerrainPrepareService service;
	unsigned char expected[64];

	CHECK(testName, batch.initialize(4, 4,
		RADAR_OVERLAY_FORMAT_A8R8G8B8, 1));
	CHECK(testName, batch.append(1, 1, 0xCAFEBABEu));
	memset(batch.output(), 0xA7, sizeof(expected));
	memcpy(expected, batch.output(), sizeof(expected));
	CHECK(testName, PackRadarObjectRows(batch.snapshot(), 0, 4));
	memcpy(expected, batch.output(), sizeof(expected));

	/* A failed first start retries one worker and remains byte-equivalent. */
	CHECK(testName, service.initialize(2, 2));
	rts_task_runtime_set_test_allocation_fault(
		RADAR_OVERLAY_TASK_RUNTIME_FAIL_THREAD_RESERVE, 1);
	memset(batch.output(), 0xA7, sizeof(expected));
	{
		RadarOverlayPrepareLease lease(service, 71);
		CHECK(testName, RunRadarObjectOverlayBatch(batch, lease));
	}
	rts_task_runtime_set_test_allocation_fault(0, 0);
	CHECK(testName, memcmp(batch.output(), expected, sizeof(expected)) == 0);
	CHECK(testName, !service.hasLease());
	CHECK(testName, service.pendingTaskCount() == 0);
	service.shutdown();

	/* A queue of one rejects both required row tasks; the helper serializes. */
	CHECK(testName, service.initialize(2, 1));
	memset(batch.output(), 0xA7, sizeof(expected));
	{
		RadarOverlayPrepareLease lease(service, 72);
		CHECK(testName, RunRadarObjectOverlayBatch(batch, lease));
	}
	CHECK(testName, memcmp(batch.output(), expected, sizeof(expected)) == 0);
	CHECK(testName, !service.hasLease());
	CHECK(testName, service.pendingTaskCount() == 0);
	service.shutdown();

	/* Force both task-allocation attempts to fail, then require serial output. */
	CHECK(testName, service.initialize(2, 2));
	rts_task_runtime_set_test_allocation_fault(
		RADAR_OVERLAY_TASK_RUNTIME_FAIL_QUEUE_PUSH, 2);
	rts_radar_terrain_prepare_set_test_fault(
		RADAR_TERRAIN_PREPARE_TEST_FAIL_TASK_ALLOCATION, 3);
	memset(batch.output(), 0xA7, sizeof(expected));
	{
		RadarOverlayPrepareLease lease(service, 73);
		CHECK(testName, RunRadarObjectOverlayBatch(batch, lease));
	}
	rts_task_runtime_set_test_allocation_fault(0, 0);
	rts_radar_terrain_prepare_set_test_fault(0, 0);
	CHECK(testName, memcmp(batch.output(), expected, sizeof(expected)) == 0);
	CHECK(testName, !service.hasLease());
	CHECK(testName, service.pendingTaskCount() == 0);
	service.shutdown();

	return 0;
}
#endif

static bool makeSourcePathNearOverlayTest(char *path, unsigned pathSize,
	const char *relativePath)
{
	const char *testFile = __FILE__;
	const char *slash = strrchr(testFile, '\\');
	const char *forwardSlash = strrchr(testFile, '/');
	unsigned directoryLength;
	unsigned relativeLength;

	if (forwardSlash != 0 && (slash == 0 || forwardSlash > slash))
	{
		slash = forwardSlash;
	}
	if (slash == 0)
	{
		return false;
	}
	directoryLength = static_cast<unsigned>(slash - testFile);
	relativeLength = static_cast<unsigned>(strlen(relativePath));
	if (directoryLength + 1 + relativeLength + 1 > pathSize)
	{
		return false;
	}
	memcpy(path, testFile, directoryLength);
	path[directoryLength] = '\\';
	memcpy(path + directoryLength + 1, relativePath, relativeLength + 1);
	return true;
}

static int auditOverlaySourceRange(const char *path, const char *startMarker,
	const char *endMarker, const char *const *forbidden,
	unsigned forbiddenCount, const char *testName)
{
	FILE *sourceFile = fopen(path, "rb");
	char source[65536];
	long sourceLength;
	char *start;
	char *end;
	unsigned index;

	CHECK(testName, sourceFile != 0);
	fseek(sourceFile, 0, SEEK_END);
	sourceLength = ftell(sourceFile);
	fseek(sourceFile, 0, SEEK_SET);
	CHECK(testName, sourceLength > 0 &&
		sourceLength < static_cast<long>(sizeof(source)));
	CHECK(testName, fread(source, 1, static_cast<size_t>(sourceLength),
		sourceFile) == static_cast<size_t>(sourceLength));
	fclose(sourceFile);
	source[sourceLength] = '\0';

	start = strstr(source, startMarker);
	CHECK(testName, start != 0);
	end = endMarker == 0 ? source + sourceLength : strstr(start, endMarker);
	CHECK(testName, end != 0);
	*end = '\0';
	for (index = 0; index < forbiddenCount; ++index)
	{
		if (strstr(start, forbidden[index]) != 0)
		{
			fprintf(stderr, "%s: forbidden source token '%s'\n", testName,
				forbidden[index]);
			return 1;
		}
	}
	return 0;
}

static int testOverlayWorkerSourceAudit()
{
	const char *testName = "testOverlayWorkerSourceAudit";
	const char *const forbidden[] = {
		"D3D", "DX8", "The", "Texture", "Surface", "new ", "delete ",
		"wait", "rand", "RNG", "replay", "save", "network"
	};
	char preparePath[1024];
	char kernelPath[1024];
	int result = 0;

	CHECK(testName, makeSourcePathNearOverlayTest(preparePath,
		sizeof(preparePath),
		"..\\..\\GameEngineDevice\\Source\\W3DDevice\\Common\\System\\RadarOverlayPrepare.cpp"));
	CHECK(testName, makeSourcePathNearOverlayTest(kernelPath,
		sizeof(kernelPath),
		"..\\..\\Libraries\\Source\\TaskRuntime\\RadarOverlayKernel.cpp"));
	result |= auditOverlaySourceRange(preparePath,
		"bool RadarObjectOverlayRowWork::executeRows",
		"RadarOverlayPrepareLease::RadarOverlayPrepareLease", forbidden,
		sizeof(forbidden) / sizeof(forbidden[0]), testName);
	result |= auditOverlaySourceRange(kernelPath,
		"static unsigned radarOverlayBytesPerPixelForFormat", 0, forbidden,
		sizeof(forbidden) / sizeof(forbidden[0]), testName);
	return result;
}

static int testOverlayOwnerFlowSourceAudit()
{
	const char *testName = "testOverlayOwnerFlowSourceAudit";
	const char *const required[] = {
		"ASSERT_GAME_THREAD(\"W3DRadar::updateObjectTexture radar preparation\")",
		"captureObjectOverlayList( m_objectList",
		"RunRadarObjectOverlayBatch( batch, lease )",
		"uploadPreparedRadarObjectOverlay( texture",
		"ASSERT_GAME_THREAD(\"W3DRadar::beginSetShroudLevel radar preparation\")",
		"captureRadarShroudOverlaySurface( surface, surfaceDesc",
		"RunRadarShroudOverlayBatch( m_shroudOverlayBatch",
		"uploadPreparedRadarShroudOverlay( m_shroudTexture",
		"m_shroudBatchPendingCommit = TRUE"
	};
	char radarPath[1024];
	static char source[262144];
	FILE *sourceFile;
	long sourceLength;
	unsigned index;

	CHECK(testName, makeSourcePathNearOverlayTest(radarPath,
		sizeof(radarPath),
		"..\\..\\GameEngineDevice\\Source\\W3DDevice\\Common\\System\\W3DRadar.cpp"));
	sourceFile = fopen(radarPath, "rb");
	CHECK(testName, sourceFile != 0);
	fseek(sourceFile, 0, SEEK_END);
	sourceLength = ftell(sourceFile);
	fseek(sourceFile, 0, SEEK_SET);
	CHECK(testName, sourceLength > 0 &&
		sourceLength < static_cast<long>(sizeof(source)));
	CHECK(testName, fread(source, 1, static_cast<size_t>(sourceLength),
		sourceFile) == static_cast<size_t>(sourceLength));
	fclose(sourceFile);
	source[sourceLength] = '\0';
	for (index = 0; index < sizeof(required) / sizeof(required[0]); ++index)
	{
		CHECK(testName, strstr(source, required[index]) != 0);
	}
	return 0;
}

#if defined(_WIN64)
namespace {
int testPreparedObjectRows(unsigned format)
{
	const char *test = "prepared radar row dispatch";
	struct Case
	{
		unsigned capacity, emitted;
		bool optIn;
		const char *dispatch;
	};
	const Case cases[] = {
		{ 0, 0, true, "empty" },
		{ 2048, 0, true, "empty" },
		{ 511, 511, true, "owner" },
		{ 512, 470, false, "lease" },
		{ 512, 470, true, "owner_modest" },
		{ 2048, 1, true, "owner_modest" },
		{ 2048, 1024, false, "lease" },
		{ 2048, 1024, true, "owner_modest" },
		{ 2048, 1025, true, "lease" }
	};
	RadarTerrainPrepareService &service = GetRadarTerrainPrepareService();
	CHECK(test, service.initialize(2, 2));
	for (const Case &item : cases)
	{
		RadarObjectOverlayBatch image;
		CHECK(test, image.initialize(16, 16, format, item.capacity));
		for (unsigned i = 0; i < item.emitted; ++i)
		{
			// Revisit pixels in order and cross the stripe and image edges.
			CHECK(test, image.append(static_cast<int>(i % 17) - 1,
				static_cast<int>((i / 17) % 17) - 1, 0x12340000u + i));
		}
		unsigned char expected[16 * 16 * 4] = {};
		RadarObjectOverlaySnapshot split = image.snapshot();
		split.output = expected;
		CHECK(test, PackRadarObjectRows(split, 0, 8));
		CHECK(test, PackRadarObjectRows(split, 8, 16));

		const bool eligible = item.capacity >= 512;
		const char *dispatch = nullptr;
		CHECK(test, PackPreparedRadarObjectRows(image, eligible, item.optIn, &dispatch));
		CHECK(test, dispatch && !strcmp(dispatch, item.dispatch));
		CHECK(test, !service.hasLease() && image.commandCount() == item.emitted);
		CHECK(test, !memcmp(image.output(), expected, split.rowBytes * split.height));

		// No diagnostics. A busy service must retain its existing lease even
		// when a larger batch falls back to packing the same commands locally.
		memset(image.output(), 0, split.rowBytes * split.height);
		CHECK(test, service.tryAcquire(59));
		CHECK(test, PackPreparedRadarObjectRows(image, eligible, item.optIn, nullptr));
		CHECK(test, service.hasLease() && service.activeConsumer() == 59);
		CHECK(test, !memcmp(image.output(), expected, split.rowBytes * split.height));
		if (!strcmp(item.dispatch, "lease"))
		{
			memset(image.output(), 0, split.rowBytes * split.height);
			CHECK(test, PackPreparedRadarObjectRows(image, eligible, item.optIn, &dispatch));
			CHECK(test, !strcmp(dispatch, "lease_fallback"));
			CHECK(test, service.activeConsumer() == 59);
			CHECK(test, !memcmp(image.output(), expected, split.rowBytes * split.height));
		}
		service.release(59);
	}
	service.shutdown();
	return 0;
}

struct QueueOwner {};
struct QueueTarget
{
	QueueOwner owner;
	unsigned calls, changes, reveals, maps;
	bool detached, fail, pending;
};
struct QueueSurface
{
	unsigned writes;
	void Draw_Pixel(unsigned x, unsigned y, unsigned pixel, unsigned step, void *data, int pitch)
	{
		memcpy(static_cast<unsigned char *>(data) + y * pitch + x * step, &pixel, step);
		++writes;
	}
};

typedef rts::RadarShroudWalk<QueueOwner, QueueSurface, QueueTarget> TestWalk;

void commitWalk(QueueSurface *, QueueTarget *target, unsigned changes, TestWalk::Origin origin)
{
	++target->calls;
	target->changes += changes;
	if (origin == TestWalk::Origin::Reveal) ++target->reveals;
	if (origin == TestWalk::Origin::Map) ++target->maps;
	target->detached = TestWalk::active(&target->owner) == nullptr;
	TestWalk::flush(&target->owner); // Reentrant observer during unlock.
	target->pending = target->fail;
}

int testShroudWalk(unsigned step)
{
	const char *test = "expiring radar cells";
	QueueTarget target = {}, other = {};
	QueueSurface surface = {};
	const int pitch = 35;
	unsigned char actual[pitch * 6], expected[pitch * 6];
	memset(actual, 0x7b, sizeof(actual));
	memcpy(expected, actual, sizeof(actual));
	{
		TestWalk disabled(nullptr);
		CHECK(test, !TestWalk::active(&target.owner));
		TestWalk empty(&target.owner);
		CHECK(test, TestWalk::active(&target.owner) == &empty);
		CHECK(test, !TestWalk::active(&other.owner));
		CHECK(test, !empty.adopt(nullptr, &target, actual, pitch, 12, step, commitWalk));
		CHECK(test, !empty.adopt(&surface, &target, actual, pitch, 12, 3, commitWalk));
		CHECK(test, !empty.adopt(&surface, &target, actual, -1, 12, step, commitWalk));
	}
	CHECK(test, !target.calls);
	{
		TestWalk walk(&target.owner);
		CHECK(test, walk.adopt(&surface, &target, actual, pitch, 12, step, commitWalk));
		CHECK(test, !walk.adopt(&surface, &target, actual, pitch, 12, step, commitWalk));
		CHECK(test, walk.owns(&target) && !walk.owns(&other) && walk.pixelFormat() == 12);
		const unsigned dark = 0xff00f000, dim = 0x7f007000;
		walk.write(0, 1, 5, 4, dark);
		walk.write(2, 2, 7, 5, dim);
		walk.write(3, 3, 3, 3, 0);
		for (int y = 0; y < 6; ++y)
			for (int x = 0; x < 8; ++x)
			{
				if (x == 3 && y == 3)
					memset(expected + y * pitch + x * step, 0, step);
				else if (x >= 2 && y >= 2)
					memcpy(expected + y * pitch + x * step, &dim, step);
				else if (x <= 5 && y >= 1 && y <= 4)
					memcpy(expected + y * pitch + x * step, &dark, step);
			}
		TestWalk::flush(&other.owner);
		CHECK(test, !target.calls && surface.writes == 49);
		CHECK(test, !memcmp(actual, expected, sizeof(actual)));
		target.fail = true;
		TestWalk::flush(&target.owner);
		CHECK(test, target.pending && target.detached && target.calls == 1 && target.changes == 3);
		CHECK(test, !TestWalk::active(&target.owner));
	}
	CHECK(test, target.calls == 1 && target.pending);
	target.fail = false;
	{
		TestWalk outer(&target.owner);
		CHECK(test, outer.adopt(&surface, &target, actual, pitch, 12, step, commitWalk));
		outer.write(3, 3, 3, 3, 0);
		TestWalk inner(&other.owner);
		CHECK(test, !target.pending && target.detached && target.calls == 2 && target.changes == 4);
		CHECK(test, !TestWalk::active(&target.owner) && TestWalk::active(&other.owner) == &inner);
	}
	CHECK(test, target.calls == 2 && !other.calls && !memcmp(actual, expected, sizeof(actual)));
	{
		TestWalk normal(&target.owner);
		CHECK(test, normal.adopt(&surface, &target, actual, pitch, 12, step, commitWalk));
		normal.write(3, 3, 3, 3, 0);
		CHECK(test, target.calls == 2);
	}
	CHECK(test, target.calls == 3 && target.changes == 5 && target.detached && !target.reveals);
	CHECK(test, !TestWalk::active(&target.owner) && !memcmp(actual, expected, sizeof(actual)));
	return 0;
}

int testRevealCircle(unsigned step)
{
	const char *test = "radar reveal circle";
	QueueTarget target = {};
	QueueSurface surface = {}, direct = {};
	const int pitch = 37;
	unsigned char actual[pitch * 5], expected[pitch * 5];
	memset(actual, 0x7b, sizeof(actual));
	memcpy(expected, actual, sizeof(actual));
	{
		TestWalk empty(&target.owner, TestWalk::Origin::Reveal);
		CHECK(test, !empty.adopt(nullptr, &target, actual, pitch, 12, step, commitWalk));
	}
	CHECK(test, !target.calls);
	{
		TestWalk expiry(&target.owner);
		CHECK(test, expiry.adopt(&surface, &target, actual, pitch, 12, step, commitWalk));
		expiry.write(2, 2, 2, 2, 0x7f007000);
		direct.Draw_Pixel(2, 2, 0x7f007000, step, expected, pitch);
		TestWalk reveal(&target.owner, TestWalk::Origin::Reveal);
		CHECK(test, target.calls == 1 && !target.reveals && target.detached);
		CHECK(test, reveal.adopt(&surface, &target, actual, pitch, 12, step, commitWalk));
		// Adjacent world cells can cover the same radar pixels.
		for (int y = 0; y < 4; ++y)
		{
			reveal.write(y, y, y + 3, y + 1, 0);
			for (int row = y; row <= y + 1; ++row)
				for (int x = y; x <= y + 3; ++x)
					direct.Draw_Pixel(x, row, 0, step, expected, pitch);
		}
		CHECK(test, target.calls == 1);
		TestWalk::flush(&target.owner); // Draw while the reveal is still in scope.
		CHECK(test, !TestWalk::active(&target.owner) && target.detached);
		CHECK(test, !memcmp(actual, expected, sizeof(actual)));
		CHECK(test, !reveal.adopt(&surface, &target, actual, pitch, 12, step, commitWalk));
	}
	CHECK(test, target.calls == 2 && target.reveals == 1 && target.changes == 5);
	CHECK(test, surface.writes == direct.writes && !memcmp(actual, expected, sizeof(actual)));
	return 0;
}

int testMapReveal(unsigned step, bool permanent)
{
	const char *test = "radar map reveal";
	QueueTarget target = {};
	QueueSurface surface = {}, direct = {};
	const int width = 156, height = 140, size = 128, pitch = size * 4 + 3;
	static unsigned char actual[pitch * size], expected[pitch * size];
	const unsigned fog = step == 2 ? 0x7000u : 0x7f000000u;
	const unsigned shroud = step == 2 ? 0xf000u : 0xff000000u;
	memset(actual, 0x7b, sizeof(actual));
	memcpy(expected, actual, sizeof(actual));
	{
		TestWalk unobserved(&target.owner, TestWalk::Origin::Map);
	}
	CHECK(test, !target.calls);
	{
		TestWalk map(&target.owner, TestWalk::Origin::Map);
		CHECK(test, map.adopt(&surface, &target, actual, pitch, 12, step, commitWalk));
		// More cells than pixels. The inclusive rectangles overlap, and a
		// temporary reveal removes each looker before adding the next one.
		for (int y = 0; y < height; ++y)
			for (int x = 0; x < width; ++x)
			{
				const int left = x * size / width, top = y * size / height;
				const int right = x + 1 == width ? size - 1 : (x + 1) * size / width;
				const int bottom = y + 1 == height ? size - 1 : (y + 1) * size / height;
				const unsigned restored = (x + y) % 2 ? fog : shroud;
				map.write(left, top, right, bottom, 0);
				if (!permanent) map.write(left, top, right, bottom, restored);
				for (int row = top; row <= bottom; ++row)
					for (int col = left; col <= right; ++col)
					{
						direct.Draw_Pixel(col, row, 0, step, expected, pitch);
						if (!permanent) direct.Draw_Pixel(col, row, restored, step, expected, pitch);
					}
			}
		CHECK(test, !target.calls);
	}
	CHECK(test, target.calls == 1 && target.maps == 1 && !target.reveals && target.detached);
	CHECK(test, target.changes == static_cast<unsigned>(width * height * (permanent ? 1 : 2)));
	CHECK(test, surface.writes == direct.writes && !memcmp(actual, expected, sizeof(actual)));
	{
		TestWalk interrupted(&target.owner, TestWalk::Origin::Map);
		CHECK(test, interrupted.adopt(&surface, &target, actual, pitch, 12, step, commitWalk));
		interrupted.write(0, 0, 0, 0, fog);
		TestWalk nested(&target.owner, TestWalk::Origin::Reveal);
		CHECK(test, target.calls == 2 && target.maps == 2 && target.detached);
		CHECK(test, !interrupted.adopt(&surface, &target, actual, pitch, 12, step, commitWalk));
		CHECK(test, nested.adopt(&surface, &target, actual, pitch, 12, step, commitWalk));
		nested.write(0, 0, 0, 0, 0);
		TestWalk::flush(&target.owner);
		CHECK(test, target.calls == 3 && target.reveals == 1 && target.detached);
	}
	CHECK(test, target.calls == 3 && !TestWalk::active(&target.owner));
	return 0;
}
}
#endif

int main()
{
	int result = 0;
#if defined(_WIN64)
	result |= testPreparedObjectRows(RADAR_OVERLAY_FORMAT_A8R8G8B8);
	result |= testPreparedObjectRows(RADAR_OVERLAY_FORMAT_A4R4G4B4);
	result |= testShroudWalk(2);
	result |= testShroudWalk(4);
	result |= testRevealCircle(2);
	result |= testRevealCircle(4);
	result |= testMapReveal(2, true);
	result |= testMapReveal(4, true);
	result |= testMapReveal(2, false);
	result |= testMapReveal(4, false);
#endif
	result |= testSupportedFormatsAndPacking();
	result |= testCompleteOverlayPublication(RADAR_OVERLAY_FORMAT_A8R8G8B8);
	result |= testCompleteOverlayPublication(RADAR_OVERLAY_FORMAT_A4R4G4B4);
	result |= testObjectRowsPreserveOrderClippingAndGuards(
		RADAR_OVERLAY_FORMAT_A8R8G8B8);
	result |= testObjectRowsPreserveOrderClippingAndGuards(
		RADAR_OVERLAY_FORMAT_A4R4G4B4);
	result |= testObjectExtremeCoordinatesDoNotOverflow();
	result |= testShroudRowsAreInclusiveOrderedAndClipped(
		RADAR_OVERLAY_FORMAT_A8R8G8B8);
	result |= testShroudRowsAreInclusiveOrderedAndClipped(
		RADAR_OVERLAY_FORMAT_A4R4G4B4);
	result |= testShroudExtremeAndEmptyCommands();
	result |= testInvalidSnapshotsDoNotWrite();
	result |= testEmptyCommandsPreserveExistingBytes();
	result |= testKernelsWriteOnlyAssignedRows();
	result |= testObjectBatchStorageTracksCountAndCapacity();
	result |= testShroudBatchStorageAllowsEmptyBoundedOutput();
	result |= testShroudBatchAutomaticCapacityUsesRemainingBudget();
	result |= testShroudBatchOverflowPreservesPrefixAndOrder();
	result |= testOverlayBatchStorageRejectsCheckedOverflow();
	result |= testObjectBatchServiceSuccessAndSerialFallback();
	result |= testShroudBatchServiceSuccessAndLeaseDenial();
#if defined(RTS_BUILD_CORE_EXTRAS)
	result |= testOverlayBatchServiceFailureFallbacks();
#endif
	result |= testOverlayWorkerSourceAudit();
	result |= testOverlayOwnerFlowSourceAudit();
	return result;
}
