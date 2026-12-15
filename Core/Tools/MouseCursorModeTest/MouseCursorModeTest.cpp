#include "Utility/CppMacros.h"
#include "GameClient/Mouse.h"

#include <stdio.h>

namespace
{
int check(bool condition, const char *testName, const char *expression)
{
	if (!condition)
	{
		fprintf(stderr, "%s: %s\n", testName, expression);
		return 1;
	}
	return 0;
}

#define CHECK(testName, expression) \
	do { if (check((expression), testName, #expression) != 0) return 1; } while (0)

int testInvisibleHardwareCursorFallback()
{
	CHECK("invisible hardware cursor fallback", Mouse::resolveHardwareCursorMode(Mouse::RM_DX8, FALSE) == Mouse::RM_POLYGON);
	CHECK("invisible windows cursor", Mouse::resolveHardwareCursorMode(Mouse::RM_WINDOWS, FALSE) == Mouse::RM_WINDOWS);
	CHECK("invisible W3D cursor", Mouse::resolveHardwareCursorMode(Mouse::RM_W3D, FALSE) == Mouse::RM_W3D);
	CHECK("invisible polygon cursor", Mouse::resolveHardwareCursorMode(Mouse::RM_POLYGON, FALSE) == Mouse::RM_POLYGON);
	return 0;
}

int testOffscreenCursorUsesRenderSurface()
{
	CHECK("hidden shell", !Mouse::wantsOffscreenCursor(FALSE, Mouse::ARROW));
	CHECK("loading", !Mouse::wantsOffscreenCursor(FALSE, Mouse::NORMAL));
	CHECK("disabled cursor", !Mouse::wantsOffscreenCursor(TRUE, Mouse::NONE));
	CHECK("negative cursor", !Mouse::wantsOffscreenCursor(TRUE, Mouse::INVALID_MOUSE_CURSOR));
	CHECK("upper cursor bound", !Mouse::wantsOffscreenCursor(TRUE, Mouse::NUM_MOUSE_CURSORS));
	CHECK("visible arrow", Mouse::wantsOffscreenCursor(TRUE, Mouse::ARROW));
	CHECK("visible normal", Mouse::wantsOffscreenCursor(TRUE, Mouse::NORMAL));
	CHECK("offscreen Windows", Mouse::resolveHardwareCursorMode(Mouse::RM_WINDOWS, FALSE, TRUE) == Mouse::RM_POLYGON);
	CHECK("offscreen initial Windows", Mouse::resolveHardwareCursorMode(Mouse::RM_WINDOWS, TRUE, TRUE) == Mouse::RM_POLYGON);
	CHECK("offscreen hardware", Mouse::resolveHardwareCursorMode(Mouse::RM_DX8, FALSE, TRUE) == Mouse::RM_POLYGON);
	CHECK("offscreen initial hardware", Mouse::resolveHardwareCursorMode(Mouse::RM_DX8, TRUE, TRUE) == Mouse::RM_POLYGON);
	CHECK("offscreen W3D", Mouse::resolveHardwareCursorMode(Mouse::RM_W3D, FALSE, TRUE) == Mouse::RM_W3D);
	CHECK("offscreen polygon", Mouse::resolveHardwareCursorMode(Mouse::RM_POLYGON, FALSE, TRUE) == Mouse::RM_POLYGON);
	return 0;
}

int testVisibleHardwareCursorPreservesConfiguredMode()
{
	CHECK("visible hardware cursor", Mouse::resolveHardwareCursorMode(Mouse::RM_DX8, TRUE) == Mouse::RM_DX8);
	CHECK("visible windows cursor", Mouse::resolveHardwareCursorMode(Mouse::RM_WINDOWS, TRUE) == Mouse::RM_WINDOWS);
	CHECK("visible W3D cursor", Mouse::resolveHardwareCursorMode(Mouse::RM_W3D, TRUE) == Mouse::RM_W3D);
	CHECK("visible polygon cursor", Mouse::resolveHardwareCursorMode(Mouse::RM_POLYGON, TRUE) == Mouse::RM_POLYGON);
	return 0;
}
}

int main()
{
	if (testOffscreenCursorUsesRenderSurface() != 0)
		return 1;
	if (testInvisibleHardwareCursorFallback() != 0)
		return 1;
	if (testVisibleHardwareCursorPreservesConfiguredMode() != 0)
		return 1;
	return 0;
}
