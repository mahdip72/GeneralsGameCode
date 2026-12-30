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


#include "PreRTS.h"	// This must go first in EVERY cpp file in the GameEngine

#include "Common/ArchiveFileSystem.h"
#include "Common/CommandLine.h"
#include "Common/CRCDebug.h"
#include "Common/LocalFileSystem.h"
#include "Common/Recorder.h"
#include "Common/SkirmishAITestRunner.h"
#include "Lib/SkirmishCadence.h"
#include "Common/Stage5PerformanceFixtureRunner.h"
#include "GameNetwork/InstalledNet3Validation.h"
#if defined(_WIN64)
#include "GameNetwork/InstalledLockstepV2Validation.h"
#endif
#if RTS_ZEROHOUR
#include "Common/SkirmishAILegacySaveTest.h"
#endif
#include "Common/version.h"
#include "GameClient/ClientInstance.h"
#include "GameClient/TerrainVisual.h" // for TERRAIN_LOD_MIN definition
#include "GameClient/GameText.h"
#include "GameNetwork/NetworkDefs.h"
#include "Lib/JobSystem.h"
#include "Lib/PipelineExecutionPolicy.h"
#include "Lib/SimulationExecutionPolicy.h"
#include "Lib/RenderedBattleBenchmarkOptions.h"
#include "Lib/AnimatedMenuBenchmarkOptions.h"
#include "Renderer/RenderGameClient.h"
#include "Renderer/RendererDevice.h"
#include "Renderer/OffscreenBenchmark.h"
#include "WWLib/trim.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>



Bool TheDebugIgnoreSyncErrors = FALSE;

#ifdef DEBUG_CRC
Int TheCRCFirstFrameToLog = -1;
UnsignedInt TheCRCLastFrameToLog = 0xffffffff;
Bool g_keepCRCSaves = FALSE;
Bool g_saveDebugCRCPerFrame = FALSE;
AsciiString g_saveDebugCRCPerFrameDir;
Bool g_crcModuleDataFromLogic = FALSE;
Bool g_crcModuleDataFromClient = FALSE;
Bool g_verifyClientCRC = FALSE; // verify that GameLogic CRC doesn't change from client
Bool g_clientDeepCRC = FALSE;
Bool g_logObjectCRCs = FALSE;
#endif

#if defined(RTS_DEBUG)
extern Bool g_useStringFile;
#endif

// Retval is number of cmd-line args eaten
typedef Int (*FuncPtr)( char *args[], int num );

static const UnsignedByte F_NOCASE = 1; // Case-insensitive

struct CommandLineParam
{
	const char *name;
	FuncPtr func;
};

static void ConvertShortMapPathToLongMapPath(AsciiString &mapName)
{
	AsciiString path = mapName;
	AsciiString token;
	AsciiString actualpath;

	if ((path.find('\\') == nullptr) && (path.find('/') == nullptr))
	{
		DEBUG_CRASH(("Invalid map name %s", mapName.str()));
		return;
	}
	path.nextToken(&token, "\\/");
	while (!token.endsWithNoCase(".map") && (!token.isEmpty()))
	{
		actualpath.concat(token);
		actualpath.concat('\\');
		path.nextToken(&token, "\\/");
	}

	if (!token.endsWithNoCase(".map"))
	{
		DEBUG_CRASH(("Invalid map name %s", mapName.str()));
	}
	// remove the .map from the end.
	token.truncateBy(4);

	actualpath.concat(token);
	actualpath.concat('\\');
	actualpath.concat(token);
	actualpath.concat(".map");

	mapName = actualpath;
}

//=============================================================================
//=============================================================================
Int parseNoLogOrCrash(char *args[], int)
{
	DEBUG_CRASH(("-NoLogOrCrash not supported in this build"));
	return 1;
}

//=============================================================================
//=============================================================================
Int parseWin(char *args[], int)
{
	TheWritableGlobalData->m_windowed = true;

	return 1;
}

//=============================================================================
//=============================================================================
Int parseRenderer(char *args[], int argc)
{
	if (argc > 1)
	{
		rts::render::RenderBackend backend = rts::render::RENDER_BACKEND_DX8;
		if (rts::render::ParseRenderBackend(args[1], &backend))
		{
			if (!rts::render::IsRenderBackendSupported(backend))
			{
				printf("Renderer '%s' is unavailable in this build; native x64 requires d3d11.\n",
					args[1]);
				exit(1);
			}
			rts::render::SetRequestedRenderBackend(backend);
		}
		else
		{
			DEBUG_CRASH(("Unknown renderer '%s'. Expected dx8 or d3d11.",
				args[1]));
		}
		return 2;
	}
	return 1;
}

// Request one installed-runtime TGA after the first completed rendered frame.
Int parseRendererCaptureFrame(char *args[], int)
{
	TheWritableGlobalData->m_rendererCaptureFrame = TRUE;
	return 1;
}

//=============================================================================
//=============================================================================
Int parseNoMusic(char *args[], int)
{
	TheWritableGlobalData->m_musicOn = false;

	return 1;
}


//=============================================================================
//=============================================================================
Int parseNoVideo(char *args[], int)
{
	TheWritableGlobalData->m_videoOn = false;

	return 1;
}

//=============================================================================
//=============================================================================
Int parseFPUPreserve(char *args[], int argc)
{
	if (argc > 1)
	{
		rts::render::GameRenderer_PreserveFPU = atoi(args[1]);
	}
	return 2;
}

//=============================================================================
//=============================================================================
Int parseUseWaveEditor(char *args[], int num)
{
	TheWritableGlobalData->m_usingWaterTrackEditor = TRUE;

	return 1;
}

//=============================================================================
//=============================================================================
Int parseFullViewport(char *args[], int num)
{
	TheWritableGlobalData->m_viewportHeightScale = 1.0f;

	return 1;
}

#if defined(RTS_DEBUG)

//=============================================================================
//=============================================================================
Int parseUseCSF(char *args[], int)
{
	g_useStringFile = FALSE;
	return 1;
}

//=============================================================================
//=============================================================================
Int parseNoInputDisable(char *args[], int)
{
	TheWritableGlobalData->m_disableScriptedInputDisabling = true;

	return 1;
}

//=============================================================================
//=============================================================================
Int parseNoFade(char *args[], int)
{
	TheWritableGlobalData->m_disableCameraFade = true;

	return 1;
}

//=============================================================================
//=============================================================================
Int parseNoMilCap(char *args[], int)
{
	TheWritableGlobalData->m_disableMilitaryCaption = true;

	return 1;
}
#endif // RTS_DEBUG

//=============================================================================
//=============================================================================
Int parseDebugCRCFromFrame(char *args[], int argc)
{
#ifdef DEBUG_CRC
	if (argc > 1)
	{
		TheCRCFirstFrameToLog = atoi(args[1]);
	}
#endif
	return 2;
}

//=============================================================================
//=============================================================================
Int parseDebugCRCUntilFrame(char *args[], int argc)
{
#ifdef DEBUG_CRC
	if (argc > 1)
	{
		TheCRCLastFrameToLog = atoi(args[1]);
	}
#endif
	return 2;
}

//=============================================================================
//=============================================================================
Int parseKeepCRCSave(char *args[], int argc)
{
#ifdef DEBUG_CRC
	g_keepCRCSaves = TRUE;
#endif
	return 1;
}

//=============================================================================
//=============================================================================
Int parseSaveDebugCRCPerFrame(char* args[], int argc)
{
#ifdef DEBUG_CRC
	if (argc > 1)
	{
		g_saveDebugCRCPerFrame = TRUE;
		g_saveDebugCRCPerFrameDir = args[1];
		if (TheCRCFirstFrameToLog == -1)
			TheCRCFirstFrameToLog = 0;
	}
#endif
	return 2;
}

//=============================================================================
//=============================================================================
Int parseCRCLogicModuleData(char *args[], int argc)
{
#ifdef DEBUG_CRC
	g_crcModuleDataFromLogic = TRUE;
#endif
	return 1;
}

//=============================================================================
//=============================================================================
Int parseCRCClientModuleData(char *args[], int argc)
{
#ifdef DEBUG_CRC
	g_crcModuleDataFromClient = TRUE;
#endif
	return 1;
}

//=============================================================================
//=============================================================================
Int parseClientDeepCRC(char *args[], int argc)
{
#ifdef DEBUG_CRC
	g_clientDeepCRC = TRUE;
#endif
	return 1;
}

//=============================================================================
//=============================================================================
Int parseVerifyClientCRC(char *args[], int argc)
{
#ifdef DEBUG_CRC
	g_verifyClientCRC = TRUE;
#endif
	return 1;
}

//=============================================================================
//=============================================================================
Int parseLogObjectCRCs(char *args[], int argc)
{
#ifdef DEBUG_CRC
	g_logObjectCRCs = TRUE;
#endif
	return 1;
}

//=============================================================================
//=============================================================================
Int parseNetCRCInterval(char *args[], int argc)
{
#if defined(DEBUG_CRC) && !RETAIL_COMPATIBLE_NETWORKING
	if (argc > 1)
	{
		NET_CRC_INTERVAL = atoi(args[1]);
	}
#endif
	return 2;
}

//=============================================================================
//=============================================================================
Int parseReplayCRCInterval(char *args[], int argc)
{
#ifdef DEBUG_CRC
	if (argc > 1)
	{
		REPLAY_CRC_INTERVAL = atoi(args[1]);
	}
#endif
	return 2;
}

//=============================================================================
//=============================================================================
Int parseNoDraw(char *args[], int argc)
{
#ifdef DEBUG_CRC
	TheWritableGlobalData->m_noDraw = TRUE;
#endif
	return 1;
}

#if defined(RTS_DEBUG)

//=============================================================================
//=============================================================================
Int parseLogToConsole(char *args[], int)
{
#ifdef ALLOW_DEBUG_UTILS
	DebugSetFlags(DebugGetFlags() | DEBUG_FLAG_LOG_TO_CONSOLE);
#endif
	return 1;
}

#endif // RTS_DEBUG

//=============================================================================
//=============================================================================
Int parseNoAudio(char *args[], int)
{
	TheWritableGlobalData->m_audioOn = false;
	TheWritableGlobalData->m_speechOn = false;
	TheWritableGlobalData->m_soundsOn = false;
	TheWritableGlobalData->m_musicOn = false;

	return 1;
}

//=============================================================================
//=============================================================================
Int parseNoWin(char *args[], int)
{
	TheWritableGlobalData->m_windowed = false;

	return 1;
}

Int parseFullVersion(char *args[], int num)
{
	if (TheVersion && num > 1)
	{
		TheVersion->setShowFullVersion(atoi(args[1]) != 0);
	}
	return 1;
}

Int parseNoShadows(char *args[], int)
{
	TheWritableGlobalData->m_useShadowVolumes = false;
	TheWritableGlobalData->m_useShadowDecals = false;

	return 1;
}

Int parseMapName(char *args[], int num)
{
	if (num == 2)
	{
		TheWritableGlobalData->m_mapName.set( args[ 1 ] );
		ConvertShortMapPathToLongMapPath(TheWritableGlobalData->m_mapName);
	}
	return 1;
}

Int parseHeadless(char *args[], int num)
{
	TheWritableGlobalData->m_headless = TRUE;
	TheWritableGlobalData->m_playIntro = FALSE;
	TheWritableGlobalData->m_playSizzle = FALSE;

	// TheSuperHackers @fix bobtista 03/02/2026 Set the renderer window mode to
	// false in headless mode so that ignoringAsserts() works correctly throughout
	// the entire process lifetime, including shutdown after TheGlobalData is gone.
	rts::render::GameRenderer_IsWindowed = false;

	return 1;
}

Int parseInstalledNet3Validation(char *args[], int num)
{
#if defined(_WIN64)
	if (num < 2 || args == nullptr || args[1] == nullptr ||
		!rts::ConfigureInstalledNet3Validation(args[1]))
	{
		printf("NET3_VALIDATION_PEER_FAIL reason=invalid_configuration\n");
		fflush(stdout);
		exit(2);
	}
	parseHeadless(args, num);
	TheWritableGlobalData->m_shellMapOn = FALSE;
	TheWritableGlobalData->m_useFpsLimit = FALSE;
	rts::ClientInstance::setMultiInstance(TRUE);
	rts::ClientInstance::skipPrimaryInstance();
	return 2;
#else
	printf("NET3_VALIDATION_PEER_FAIL reason=native_x64_required\n");
	fflush(stdout);
	exit(2);
#endif
}

Int parseInstalledLockstepV2Validation(char *args[], int num)
{
#if defined(_WIN64)
	if (num < 2 || args == nullptr || args[1] == nullptr ||
		!rts::ConfigureInstalledLockstepV2Qualification(args[1]))
	{
		printf("LOCKSTEP_V2_VALIDATION_FAIL reason=invalid_configuration\n");
		fflush(stdout);
		exit(2);
	}
	if (rts::IsInstalledLockstepV2NegativeProbeRequested())
	{
		if (!rts::RunInstalledLockstepV2NegativeProbe())
			exit(2);
		exit(0);
	}
	parseHeadless(args, num);
	TheWritableGlobalData->m_shellMapOn = FALSE;
	TheWritableGlobalData->m_useFpsLimit = FALSE;
	rts::ClientInstance::setMultiInstance(TRUE);
	rts::ClientInstance::skipPrimaryInstance();
	return 2;
#else
	printf("LOCKSTEP_V2_VALIDATION_FAIL reason=native_x64_required\n");
	fflush(stdout);
	exit(2);
#endif
}

Bool parseSkirmishAITestSeedArgument(char *args[], int num, Int *seed)
{
	if (num < 2 || !TryParseSkirmishAITestSeed(args[1], seed))
	{
		printf("SKIRMISH_AI_TEST_FAIL seed=0 reason=invalid_seed\n");
		fflush(stdout);
		exit(2);
	}
	return TRUE;
}

#if RTS_ZEROHOUR
// Startup parsing runs before the engine-init pass that records the ordinary
// skirmish requests. Keep only this narrow marker so replay conflicts are
// rejected regardless of argument order; the request itself is made during
// engine init after all normal request state is available.
static Bool s_skirmishAILegacySaveTestSeenAtStartup = FALSE;

static Bool isGenericSkirmishAILegacySaveBasename(const char *basename)
{
	if (basename == nullptr || basename[0] == '\0')
		return FALSE;

	for (const char *cursor = basename; *cursor != '\0'; ++cursor)
	{
		if (*cursor == '\\' || *cursor == '/' || *cursor == ':')
			return FALSE;
	}
	return TRUE;
}

static void rejectSkirmishAILegacySaveTest(const char *reason)
{
	printf("LEGACY_SAVE_TEST_FAIL reason=%s\n", reason);
	fflush(stdout);
	exit(2);
}

Int parseRunSkirmishAILegacySaveTestForStartup(char *args[], int num)
{
	if (s_skirmishAILegacySaveTestSeenAtStartup ||
		!TheGlobalData->m_simulateReplays.empty())
	{
		rejectSkirmishAILegacySaveTest("duplicate_or_replay_option");
	}
	if (num < 2 || !isGenericSkirmishAILegacySaveBasename(args[1]))
		rejectSkirmishAILegacySaveTest("invalid_basename");

	s_skirmishAILegacySaveTestSeenAtStartup = TRUE;
	parseHeadless(args, num);
	TheWritableGlobalData->m_shellMapOn = FALSE;
	TheWritableGlobalData->m_useFpsLimit = FALSE;
	rts::ClientInstance::setMultiInstance(TRUE);
	rts::ClientInstance::skipPrimaryInstance();
	return 2;
}
#endif

Int parseRunSkirmishAITestForStartup(char *args[], int num)
{
	Int seed = 0;
	parseSkirmishAITestSeedArgument(args, num, &seed);

	parseHeadless(args, num);
	TheWritableGlobalData->m_shellMapOn = FALSE;
	TheWritableGlobalData->m_useFpsLimit = FALSE;
	rts::ClientInstance::setMultiInstance(TRUE);
	rts::ClientInstance::skipPrimaryInstance();
	return 2;
}

#if RTS_ZEROHOUR
static void parseSkirmishAIAlliedArguments(char *args[], int num, Int *seed, Int *fixtureCase)
{
#if !defined(_WIN64)
	printf("SKIRMISH_AI_ALLIED_FIXTURE_FAIL seed=0 reason=native_x64_only\n");
	fflush(stdout);
	exit(2);
#endif
	if (num < 3 || !TryParseSkirmishAITestSeed(args[1], seed) ||
		!TryParseSkirmishAIAlliedFixtureCase(args[2], fixtureCase))
	{
		printf("SKIRMISH_AI_ALLIED_FIXTURE_FAIL seed=0 reason=invalid_arguments\n");
		fflush(stdout);
		exit(2);
	}
}

Int parseRunSkirmishAIAlliedTestForStartup(char *args[], int num)
{
	Int seed = 0, fixtureCase = 0;
	parseSkirmishAIAlliedArguments(args, num, &seed, &fixtureCase);
	parseHeadless(args, num);
	TheWritableGlobalData->m_shellMapOn = FALSE;
	TheWritableGlobalData->m_useFpsLimit = FALSE;
	rts::ClientInstance::setMultiInstance(TRUE);
	rts::ClientInstance::skipPrimaryInstance();
	return 3;
}

static void parseSkirmishAIRecoveryFixtureArguments(
	char *args[], int num, Int *seed, Int *fixtureCase, Int *faction)
{
	if (num < 4 || !TryParseSkirmishAITestSeed(args[1], seed) ||
		!TryParseSkirmishAIRecoveryFixtureCase(args[2], fixtureCase) ||
		!TryParseSkirmishAIRecoveryFaction(args[3], faction))
	{
		printf("SKIRMISH_AI_RECOVERY_FIXTURE_FAIL seed=0 reason=invalid_arguments\n");
		fflush(stdout);
		exit(2);
	}
	if (!IsSupportedSkirmishAIRecoveryFixtureCombination(*fixtureCase, *faction))
	{
		printf("SKIRMISH_AI_RECOVERY_FIXTURE_FAIL seed=%d reason=unsupported_case_faction\n",
			*seed);
		fflush(stdout);
		exit(2);
	}
}

Int parseRunSkirmishAIRecoveryTestForStartup(char *args[], int num)
{
	Int seed = 0;
	Int fixtureCase = 0;
	Int faction = 0;
	parseSkirmishAIRecoveryFixtureArguments(args, num, &seed, &fixtureCase, &faction);

	parseHeadless(args, num);
	TheWritableGlobalData->m_shellMapOn = FALSE;
	TheWritableGlobalData->m_useFpsLimit = FALSE;
	rts::ClientInstance::setMultiInstance(TRUE);
	rts::ClientInstance::skipPrimaryInstance();
	return 4;
}
#endif

Int parseRunSkirmishAITest4v2ForStartup(char *args[], int num)
{
	Int seed = 0;
	parseSkirmishAITestSeedArgument(args, num, &seed);

	parseHeadless(args, num);
	TheWritableGlobalData->m_shellMapOn = FALSE;
	TheWritableGlobalData->m_useFpsLimit = FALSE;
	rts::ClientInstance::setMultiInstance(TRUE);
	rts::ClientInstance::skipPrimaryInstance();
	return 2;
}

#if defined(_WIN64)
Int parseRunSkirmishAITestHardAI2v6ForStartup(char *args[], int num)
{
	Int seed = 0;
	parseSkirmishAITestSeedArgument(args, num, &seed);

	parseHeadless(args, num);
	TheWritableGlobalData->m_shellMapOn = FALSE;
	TheWritableGlobalData->m_useFpsLimit = FALSE;
	rts::ClientInstance::setMultiInstance(TRUE);
	rts::ClientInstance::skipPrimaryInstance();
	return 2;
}
#endif

Int parseRunSkirmishAITest(char *args[], int num)
{
	Bool hasRequest = TheGlobalData->m_commandLineData.hasSkirmishAITestRequest() ||
		TheGlobalData->m_commandLineData.hasSkirmishAITest4v2Request() ||
		TheGlobalData->m_commandLineData.hasSkirmishAITestPractical1v7Request();
#if defined(_WIN64)
	hasRequest = hasRequest ||
		TheGlobalData->m_commandLineData.hasSkirmishAITestHardAI2v6Request();
#endif
#if RTS_ZEROHOUR
	hasRequest = hasRequest ||
		TheGlobalData->m_commandLineData.hasSkirmishAIRecoveryTestRequest() ||
		IsSkirmishAILegacySaveTestRequested();
#endif
	if (hasRequest)
	{
		printf("SKIRMISH_AI_TEST_FAIL seed=0 reason=duplicate_option\n");
		fflush(stdout);
		exit(2);
	}

	Int seed = 0;
	parseSkirmishAITestSeedArgument(args, num, &seed);
	if (!TheWritableGlobalData->m_commandLineData.requestSkirmishAITest(seed))
	{
		printf("SKIRMISH_AI_TEST_FAIL seed=0 reason=duplicate_option\n");
		fflush(stdout);
		exit(2);
	}
	return 2;
}

Int parseRunSkirmishAITest4v2(char *args[], int num)
{
	Bool hasRequest = TheGlobalData->m_commandLineData.hasSkirmishAITestRequest() ||
		TheGlobalData->m_commandLineData.hasSkirmishAITest4v2Request() ||
		TheGlobalData->m_commandLineData.hasSkirmishAITestPractical1v7Request();
#if defined(_WIN64)
	hasRequest = hasRequest ||
		TheGlobalData->m_commandLineData.hasSkirmishAITestHardAI2v6Request();
#endif
#if RTS_ZEROHOUR
	hasRequest = hasRequest ||
		TheGlobalData->m_commandLineData.hasSkirmishAIRecoveryTestRequest() ||
		IsSkirmishAILegacySaveTestRequested();
#endif
	if (hasRequest)
	{
		printf("SKIRMISH_AI_TEST_FAIL seed=0 reason=duplicate_option\n");
		fflush(stdout);
		exit(2);
	}

	Int seed = 0;
	parseSkirmishAITestSeedArgument(args, num, &seed);
	if (!TheWritableGlobalData->m_commandLineData.requestSkirmishAITest4v2(seed))
	{
		printf("SKIRMISH_AI_TEST_FAIL seed=0 reason=duplicate_option\n");
		fflush(stdout);
		exit(2);
	}
	return 2;
}

// Whole-command validation checks the four typed values in both passes.
Int parseSkirmishAITestReviewedMap(char *[], int) { return 5; }
#if RTS_ZEROHOUR
Int parseRunSkirmishAIAlliedTest(char *args[], int num)
{
	Int seed = 0, fixtureCase = 0;
	parseSkirmishAIAlliedArguments(args, num, &seed, &fixtureCase);
	// Reserve the existing fresh-run request so all other runner modes reject
	// a mixed invocation regardless of argument order. EngineInit still arms
	// through the ordinary deferred startup contract.
	if (TheGlobalData->m_commandLineData.hasSkirmishAITestRequest() ||
		TheGlobalData->m_commandLineData.hasSkirmishAITest4v2Request() ||
		TheGlobalData->m_commandLineData.hasSkirmishAITestPractical1v7Request() ||
		TheGlobalData->m_commandLineData.hasSkirmishAIRecoveryTestRequest() ||
#if defined(_WIN64)
		TheGlobalData->m_commandLineData.hasSkirmishAITestHardAI2v6Request() ||
#endif
		IsSkirmishAILegacySaveTestRequested() || !TheGlobalData->m_simulateReplays.empty() ||
		!ConfigureSkirmishAIAlliedFixture(fixtureCase) ||
		!TheWritableGlobalData->m_commandLineData.requestSkirmishAITest(seed))
	{
		printf("SKIRMISH_AI_ALLIED_FIXTURE_FAIL seed=%d reason=conflicting_option\n", seed);
		fflush(stdout);
		exit(2);
	}
	return 3;
}

Int parseRunSkirmishAIRecoveryTest(char *args[], int num)
{
	if (TheGlobalData->m_commandLineData.hasSkirmishAITestRequest() ||
		TheGlobalData->m_commandLineData.hasSkirmishAITest4v2Request() ||
		TheGlobalData->m_commandLineData.hasSkirmishAITestPractical1v7Request() ||
		TheGlobalData->m_commandLineData.hasSkirmishAIRecoveryTestRequest() ||
	#if defined(_WIN64)
		TheGlobalData->m_commandLineData.hasSkirmishAITestHardAI2v6Request() ||
	#endif
		IsSkirmishAILegacySaveTestRequested())
	{
		printf("SKIRMISH_AI_RECOVERY_FIXTURE_FAIL seed=0 reason=duplicate_option\n");
		fflush(stdout);
		exit(2);
	}

	Int seed = 0;
	Int fixtureCase = 0;
	Int faction = 0;
	parseSkirmishAIRecoveryFixtureArguments(args, num, &seed, &fixtureCase, &faction);
	if (!TheWritableGlobalData->m_commandLineData.requestSkirmishAIRecoveryTest(
		seed, fixtureCase, faction))
	{
		printf("SKIRMISH_AI_RECOVERY_FIXTURE_FAIL seed=0 reason=duplicate_option\n");
		fflush(stdout);
		exit(2);
	}
	return 4;
}

Int parseRunSkirmishAILegacySaveTest(char *args[], int num)
{
	if (IsSkirmishAILegacySaveTestRequested() ||
		TheGlobalData->m_commandLineData.hasSkirmishAITestRequest() ||
		TheGlobalData->m_commandLineData.hasSkirmishAITest4v2Request() ||
		TheGlobalData->m_commandLineData.hasSkirmishAITestPractical1v7Request() ||
	#if defined(_WIN64)
		TheGlobalData->m_commandLineData.hasSkirmishAITestHardAI2v6Request() ||
	#endif
		TheGlobalData->m_commandLineData.hasSkirmishAIRecoveryTestRequest() ||
		!TheGlobalData->m_simulateReplays.empty())
	{
		rejectSkirmishAILegacySaveTest("duplicate_or_conflicting_option");
	}
	if (num < 2 || !isGenericSkirmishAILegacySaveBasename(args[1]))
		rejectSkirmishAILegacySaveTest("invalid_basename");

	RequestSkirmishAILegacySaveTest(args[1]);
	return 2;
}
#endif

Int parseReplay(char *args[], int num)
{
	if (num > 1)
	{
#if RTS_ZEROHOUR
		if (s_skirmishAILegacySaveTestSeenAtStartup ||
			IsSkirmishAILegacySaveTestRequested())
			rejectSkirmishAILegacySaveTest("conflicting_replay_option");
#endif
		AsciiString filename = args[1];
		if (!filename.endsWithNoCase(RecorderClass::getReplayExtention()))
		{
			printf("Invalid replay name \"%s\"\n", filename.str());
			exit(1);
		}
		TheWritableGlobalData->m_simulateReplays.push_back(filename);

		TheWritableGlobalData->m_playIntro = FALSE;
		TheWritableGlobalData->m_playSizzle = FALSE;
		TheWritableGlobalData->m_shellMapOn = FALSE;

		// Make replay playback possible while other clients (possible retail) are running
		rts::ClientInstance::setMultiInstance(TRUE);
		rts::ClientInstance::skipPrimaryInstance();

		return 2;
	}
	return 1;
}

Int parseJobs(char *args[], int num)
{
	if (num > 1)
	{
		TheWritableGlobalData->m_simulateReplayJobs = atoi(args[1]);
		if (TheGlobalData->m_simulateReplayJobs < SIMULATE_REPLAYS_SEQUENTIAL || TheGlobalData->m_simulateReplayJobs == 0)
		{
			printf("Invalid number of jobs: %d\n", TheGlobalData->m_simulateReplayJobs);
			exit(1);
		}
		return 2;
	}
	return 1;
}

Int parseWorkerCount(char *args[], int num)
{
	if (num > 1)
	{
		char *end = nullptr;
		errno = 0;
		const unsigned long workerCount = strtoul(args[1], &end, 10);
		if (args[1][0] == '-' || errno != 0 || end == args[1] || *end != '\0' ||
			workerCount == 0 || workerCount >= UINT_MAX)
		{
			printf("Invalid worker count: %s\n", args[1]);
			exit(1);
		}
		rts::JobSystem::setStartupWorkerCount(
			static_cast<unsigned>(workerCount));
		return 2;
	}
	return 1;
}

Int parseWorkerPolicy(char *args[], int num)
{
	if (num > 1)
	{
		if (!rts::JobSystem::setStartupWorkerPolicy(args[1]))
		{
			printf("Invalid worker policy: %s (expected auto or all)\n", args[1]);
			exit(1);
		}
		return 2;
	}
	return 1;
}

Int parsePipelineMode(char *args[], int num)
{
	if (num <= 1 || args == 0 || args[1] == 0)
	{
		printf("Missing pipeline mode (expected parallel or serial)\n");
		exit(1);
	}
	if (!rts::SetPipelineExecutionMode(args[1]))
	{
		printf("Invalid or locked pipeline mode: %s (expected parallel or serial at startup)\n", args[1]);
		exit(1);
	}
	return 2;
}

Int parseRunStage5PerformanceFixtureForStartup(char *args[], int num)
{
	// The whole-command-line preflight has already validated map, seed, budget,
	// explicit headless opt-in, and all incompatible execution lanes.
	parseHeadless(args, num);
	TheWritableGlobalData->m_shellMapOn = FALSE;
	TheWritableGlobalData->m_useFpsLimit = FALSE;
	rts::ClientInstance::setMultiInstance(TRUE);
	rts::ClientInstance::skipPrimaryInstance();
	return 4;
}

Int parseRunSkirmishAITestPractical1v7(char *args[], int num)
{
	if (TheGlobalData->m_commandLineData.hasSkirmishAITestRequest() ||
		TheGlobalData->m_commandLineData.hasSkirmishAITest4v2Request() ||
		TheGlobalData->m_commandLineData.hasSkirmishAITestPractical1v7Request() ||
	#if defined(_WIN64)
		TheGlobalData->m_commandLineData.hasSkirmishAITestHardAI2v6Request() ||
	#endif
	#if RTS_ZEROHOUR
		TheGlobalData->m_commandLineData.hasSkirmishAIRecoveryTestRequest() ||
		IsSkirmishAILegacySaveTestRequested()
	#else
		FALSE
	#endif
		)
	{
		printf("SKIRMISH_AI_TEST_FAIL seed=0 reason=duplicate_option\n");
		fflush(stdout);
		exit(2);
	}

	Int seed = 0;
	parseSkirmishAITestSeedArgument(args, num, &seed);
	if (!TheWritableGlobalData->m_commandLineData.
		requestSkirmishAITestPractical1v7(seed))
	{
		printf("SKIRMISH_AI_TEST_FAIL seed=0 reason=duplicate_option\n");
		fflush(stdout);
		exit(2);
	}
	return 2;
}

#if defined(_WIN64)
Int parseRunSkirmishAITestHardAI2v6(char *args[], int num)
{
	if (TheGlobalData->m_commandLineData.hasSkirmishAITestRequest() ||
		TheGlobalData->m_commandLineData.hasSkirmishAITest4v2Request() ||
		TheGlobalData->m_commandLineData.hasSkirmishAITestPractical1v7Request() ||
		TheGlobalData->m_commandLineData.hasSkirmishAITestHardAI2v6Request()
	#if RTS_ZEROHOUR
		|| TheGlobalData->m_commandLineData.hasSkirmishAIRecoveryTestRequest() ||
		IsSkirmishAILegacySaveTestRequested()
	#endif
		)
	{
		printf("SKIRMISH_AI_TEST_FAIL seed=0 reason=duplicate_option\n");
		fflush(stdout);
		exit(2);
	}

	Int seed = 0;
	parseSkirmishAITestSeedArgument(args, num, &seed);
	if (!TheWritableGlobalData->m_commandLineData.requestSkirmishAITestHardAI2v6(seed))
	{
		printf("SKIRMISH_AI_TEST_FAIL seed=0 reason=duplicate_option\n");
		fflush(stdout);
		exit(2);
	}
	return 2;
}
#endif

Int parseRunSkirmishAITestPractical1v7ForStartup(char *args[], int num)
{
	Int seed = 0;
	parseSkirmishAITestSeedArgument(args, num, &seed);

	// This is the operator-controlled practical lane. Keep rendering and input
	// active while bypassing the shell and intro sequence.
	TheWritableGlobalData->m_shellMapOn = FALSE;
	TheWritableGlobalData->m_playIntro = FALSE;
	TheWritableGlobalData->m_playSizzle = FALSE;
	return 2;
}

#if RTS_ZEROHOUR
Int parseRunAnimatedMenuBenchmark(char *args[], int num) { return 1; }

Int parseRunRenderedBattleDiagnosticForStartup(char *args[], int num)
{
	Int seed = 0;
	parseSkirmishAITestSeedArgument(args, num, &seed);
	TheWritableGlobalData->m_headless = FALSE;
	TheWritableGlobalData->m_shellMapOn = FALSE;
	TheWritableGlobalData->m_playIntro = FALSE;
	TheWritableGlobalData->m_playSizzle = FALSE;
	return 2;
}

Int parseRunRenderedBattleDiagnostic(char *args[], int num)
{
	Int seed = 0;
	parseSkirmishAITestSeedArgument(args, num, &seed);
	if (!TheWritableGlobalData->m_commandLineData.requestRenderedBattleDiagnostic(seed,
		stricmp(args[0], "-runRenderedBattleBenchmark") == 0))
	{
		printf("RENDERED_BATTLE_DIAGNOSTIC_FAIL reason=duplicate_option\n");
		fflush(stdout);
		exit(2);
	}
	return 2;
}
#endif

Int parseSimulationMode(char *args[], int num)
{
	if (num <= 1 || args == 0 || args[1] == 0)
	{
		printf("Missing simulation mode (expected serial, parallel, or shadow)\n");
		exit(1);
	}
	if (!rts::SetSimulationExecutionMode(args[1]))
	{
		printf("Invalid simulation mode: %s (expected serial, parallel, or shadow)\n",
			args[1]);
		exit(1);
	}
	const char *canonicalMode = "serial";
	if (rts::GetSimulationExecutionMode() == rts::SIMULATION_EXECUTION_PARALLEL)
		canonicalMode = "parallel";
	else if (rts::GetSimulationExecutionMode() == rts::SIMULATION_EXECUTION_SHADOW)
		canonicalMode = "shadow";
	if (!SetSkirmishAITestSimulationModeInput(canonicalMode))
	{
		printf("Unable to record simulation mode: %s\n", canonicalMode);
		exit(1);
	}
	return 2;
}

Int parseValidationExecutableSha256(char *args[], int num)
{
	if (num <= 1 || args == 0 || args[1] == 0)
	{
		printf("Missing validation executable SHA-256 (expected 64 hex digits)\n");
		exit(1);
	}
	const char *value = args[1];
	// Check the complete token length before indexing the fixed-width digest.
	// The command-line tokenizer guarantees a NUL-terminated argument, but a
	// malformed short token must not make the validation loop read past it.
	if (strlen(value) != 64)
	{
		printf("Invalid validation executable SHA-256: expected exactly 64 hex digits\n");
		exit(1);
	}
	unsigned index = 0;
	for (; index != 64; ++index)
	{
		const char c = value[index];
		const bool hex = (c >= '0' && c <= '9') ||
			(c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
		if (!hex) break;
	}
	if (index != 64 || !SetSkirmishAITestExecutableHashInput(value))
	{
		printf("Invalid validation executable SHA-256: expected exactly 64 hex digits\n");
		exit(1);
	}
	return 2;
}

Int parseXRes(char *args[], int num)
{
	if (num > 1)
	{
		TheWritableGlobalData->m_xResolution = atoi(args[1]);
		return 2;
	}
	return 1;
}

Int parseYRes(char *args[], int num)
{
	if (num > 1)
	{
		TheWritableGlobalData->m_yResolution = atoi(args[1]);
		return 2;
	}
	return 1;
}

#if defined(RTS_DEBUG)
//=============================================================================
//=============================================================================
Int parseLatencyAverage(char *args[], int num)
{
	if (num > 1)
	{
		TheWritableGlobalData->m_latencyAverage = atoi(args[1]);
	}
	return 2;
}

//=============================================================================
//=============================================================================
Int parseLatencyAmplitude(char *args[], int num)
{
	if (num > 1)
	{
		TheWritableGlobalData->m_latencyAmplitude = atoi(args[1]);
	}
	return 2;
}

//=============================================================================
//=============================================================================
Int parseLatencyPeriod(char *args[], int num)
{
	if (num > 1)
	{
		TheWritableGlobalData->m_latencyPeriod = atoi(args[1]);
	}
	return 2;
}

//=============================================================================
//=============================================================================
Int parseLatencyNoise(char *args[], int num)
{
	if (num > 1)
	{
		TheWritableGlobalData->m_latencyNoise = atoi(args[1]);
	}
	return 2;
}

//=============================================================================
//=============================================================================
Int parsePacketLoss(char *args[], int num)
{
	if (num > 1)
	{
		TheWritableGlobalData->m_packetLoss = atoi(args[1]);
	}
	return 2;
}

//=============================================================================
//=============================================================================
Int parseLowDetail(char *args[], int num)
{
	TheWritableGlobalData->m_terrainLOD = TERRAIN_LOD_MIN;

	return 1;
}

//=============================================================================
//=============================================================================
Int parseNoDynamicLOD(char *args[], int num)
{
	TheWritableGlobalData->m_enableDynamicLOD = FALSE;

	return 1;
}

//=============================================================================
//=============================================================================
Int parseNoStaticLOD(char *args[], int num)
{
	TheWritableGlobalData->m_enableStaticLOD = FALSE;

	return 1;
}

//=============================================================================
//=============================================================================
Int parseFPSLimit(char *args[], int num)
{
	if (num > 1)
	{
#if RTS_ZEROHOUR && defined(RTS_HAS_SKIRMISH_CADENCE)
		rts::skirmish_cadence::ExplicitSpeed() = true;
#endif
		TheWritableGlobalData->m_framesPerSecondLimit = atoi(args[1]);
	}
	return 2;
}

//=============================================================================
Int parseNoViewLimit(char *args[], int)
{
	TheWritableGlobalData->m_useCameraConstraints = FALSE;

	return 1;
}

Int parseWireframe(char *args[], int)
{
	TheWritableGlobalData->m_wireframe = TRUE;

	return 1;
}

Int parseShowCollision(char *args[], int)
{
	TheWritableGlobalData->m_showCollisionExtents = TRUE;

	return 1;
}

Int parseNoShowClientPhysics(char *args[], int)
{
	TheWritableGlobalData->m_showClientPhysics = FALSE;

	return 1;
}

Int parseShowTerrainNormals(char *args[], int)
{
	TheWritableGlobalData->m_showTerrainNormals = TRUE;

	return 1;
}

Int parseStateMachineDebug(char *args[], int)
{
	TheWritableGlobalData->m_stateMachineDebug = TRUE;

	return 1;
}

Int parseJabber(char *args[], int)
{
	TheWritableGlobalData->m_jabberOn = TRUE;

	return 1;
}

Int parseMunkee(char *args[], int)
{
	TheWritableGlobalData->m_munkeeOn = TRUE;

	return 1;
}
#endif // defined(RTS_DEBUG)

Int parseScriptDebug(char *args[], int)
{
	TheWritableGlobalData->m_scriptDebug = TRUE;
	TheWritableGlobalData->m_winCursors = TRUE;

	return 1;
}

Int parseParticleEdit(char *args[], int)
{
	TheWritableGlobalData->m_particleEdit = TRUE;
	TheWritableGlobalData->m_winCursors = TRUE;
	TheWritableGlobalData->m_windowed = TRUE;

	return 1;
}


Int parseBuildMapCache(char *args[], int)
{
	TheWritableGlobalData->m_buildMapCache = true;

	return 1;
}


#if defined(RTS_DEBUG) || defined(_ALLOW_DEBUG_CHEATS_IN_RELEASE)
Int parsePreload( char *args[], int num )
{
	TheWritableGlobalData->m_preloadAssets = TRUE;

	return 1;
}
#endif


#if defined(RTS_DEBUG)
Int parseDisplayDebug(char *args[], int)
{
	TheWritableGlobalData->m_displayDebug = TRUE;

	return 1;
}

Int parseFile(char *args[], int num)
{
	if (num > 1)
	{
		TheWritableGlobalData->m_initialFile = args[1];
		ConvertShortMapPathToLongMapPath(TheWritableGlobalData->m_initialFile);
	}
	return 2;
}


Int parsePreloadEverything( char *args[], int num )
{
	TheWritableGlobalData->m_preloadAssets = TRUE;
	TheWritableGlobalData->m_preloadEverything = TRUE;

	return 1;
}

Int parseLogAssets( char *args[], int num )
{
	FILE *logfile=fopen("PreloadedAssets.txt","w");
	if (logfile)	//clear the file
		fclose(logfile);
	TheWritableGlobalData->m_preloadReport = TRUE;

	return 1;
}

/// begin stuff for VTUNE
Int parseVTune ( char *args[], int num )
{
	TheWritableGlobalData->m_vTune = TRUE;

	return 1;
}
/// end stuff for VTUNE

#endif // defined(RTS_DEBUG)

Int parseLoadSave(char *args[], int num)
{
	if (num > 1)
	{
		TheWritableGlobalData->m_loadSaveGame = args[1];
		TheWritableGlobalData->m_shellMapOn = FALSE;
		TheWritableGlobalData->m_playIntro = FALSE;
		TheWritableGlobalData->m_playSizzle = FALSE;
	}
	return 2;
}

//=============================================================================
//=============================================================================

Int parseNoFX(char *args[], int)
{
	TheWritableGlobalData->m_useFX = FALSE;

	return 1;
}

#if defined(RTS_DEBUG) && ENABLE_CONFIGURABLE_SHROUD
Int parseNoShroud(char *args[], int)
{
	TheWritableGlobalData->m_shroudOn = FALSE;

	return 1;
}
#endif

Int parseForceBenchmark(char *args[], int)
{
	TheWritableGlobalData->m_forceBenchmark = TRUE;

	return 1;
}

Int parseNoMoveCamera(char *args[], int)
{
	TheWritableGlobalData->m_disableCameraMovement = true;

	return 1;
}

#if defined(RTS_DEBUG)
Int parseNoCinematic(char *args[], int)
{
	TheWritableGlobalData->m_disableCameraMovement = true;
	TheWritableGlobalData->m_disableMilitaryCaption = true;
	TheWritableGlobalData->m_disableCameraFade = true;
	TheWritableGlobalData->m_disableScriptedInputDisabling = true;

	return 1;
}
#endif

Int parseSync(char *args[], int)
{
	TheDebugIgnoreSyncErrors = true;

	return 1;
}

Int parseNoShellMap(char *args[], int)
{
	TheWritableGlobalData->m_shellMapOn = FALSE;

	return 1;
}

Int parseNoShaders(char *args[], int)
{
	TheWritableGlobalData->m_chipSetType = 1;	//force to a voodoo card which uses least amount of features.

	return 1;
}

Int parseNoLogo(char *args[], int)
{
	TheWritableGlobalData->m_playIntro = FALSE;
	TheWritableGlobalData->m_playSizzle = FALSE;

	return 1;
}

Int parseShellMap(char *args[], int num)
{
	if (num > 1)
	{
		TheWritableGlobalData->m_shellMapName = args[1];
	}
	return 2;
}

Int parseNoWindowAnimation(char *args[], int num)
{
	TheWritableGlobalData->m_animateWindows = FALSE;

	return 1;
}

Int parseWinCursors(char *args[], int num)
{
	TheWritableGlobalData->m_winCursors = TRUE;

	return 1;
}

Int parseQuickStart( char *args[], int num )
{
	parseNoLogo( args, num );
	parseNoShellMap( args, num );
	parseNoWindowAnimation( args, num );
	return 1;
}

Int parseConstantDebug( char *args[], int num )
{
	TheWritableGlobalData->m_constantDebugUpdate = TRUE;

	return 1;
}

#if defined(RTS_DEBUG)
Int parseExtraLogging( char *args[], int num )
{
	TheWritableGlobalData->m_extraLogging = TRUE;

	return 1;
}
#endif

//-allAdvice feature
/*
Int parseAllAdvice( char *args[], int num )
{
	TheWritableGlobalData->m_allAdvice = TRUE;

	return 1;
}
*/

Int parseShowTeamDot( char *args[], int num )
{
	TheWritableGlobalData->m_showTeamDot = TRUE;

	return 1;
}


#if defined(RTS_DEBUG)
Int parseSelectAll( char *args[], int num )
{
	TheWritableGlobalData->m_allowUnselectableSelection = TRUE;

	return 1;
}
#endif


Int parseSeed(char *args[], int num)
{
	if (num > 1)
	{
		TheWritableGlobalData->m_fixedSeed = atoi(args[1]);
	}
	return 2;
}

Int parseIncrAGPBuf(char *args[], int num)
{
	TheWritableGlobalData->m_incrementalAGPBuf = TRUE;

	return 1;
}

Int parseNetMinPlayers(char *args[], int num)
{
	if (num > 1)
	{
		TheWritableGlobalData->m_netMinPlayers = atoi(args[1]);
	}
	return 2;
}

Int parsePlayStats(char *args[], int num)
{
	if (num > 1)
	{
		TheWritableGlobalData->m_playStats  = atoi(args[1]);
	}
	return 2;
}

Int parseDemoLoadScreen(char *args[], int num)
{
	TheWritableGlobalData->m_loadScreenDemo = TRUE;

	return 1;
}

#if defined(RTS_DEBUG)
Int parseSaveStats(char *args[], int num)
{
	if (num > 1)
	{
		TheWritableGlobalData->m_saveStats = TRUE;
		TheWritableGlobalData->m_baseStatsDir = args[1];
	}
	return 2;
}
#endif

#if defined(RTS_DEBUG)
Int parseSaveAllStats(char *args[], int num)
{
	if (num > 1)
	{
		TheWritableGlobalData->m_saveStats = TRUE;
		TheWritableGlobalData->m_baseStatsDir = args[1];
		TheWritableGlobalData->m_saveAllStats = TRUE;
	}
	return 2;
}
#endif

#if defined(RTS_DEBUG)
Int parseLocalMOTD(char *args[], int num)
{
	if (num > 1)
	{
		TheWritableGlobalData->m_useLocalMOTD = TRUE;
		TheWritableGlobalData->m_MOTDPath = args[1];
	}
	return 2;
}
#endif

#if defined(RTS_DEBUG)
Int parseCameraDebug(char *args[], int num)
{
	TheWritableGlobalData->m_debugCamera = TRUE;

	return 1;
}
#endif

#if defined(RTS_DEBUG)
Int parseBenchmark(char *args[], int num)
{
	if (num > 1)
	{
		TheWritableGlobalData->m_benchmarkTimer = atoi(args[1]);
		TheWritableGlobalData->m_playStats  = atoi(args[1]);
	}
	return 2;
}
#endif

#if defined(RTS_DEBUG)
#ifdef DUMP_PERF_STATS
Int parseStats(char *args[], int num)
{
	if (num > 1)
	{
		TheWritableGlobalData->m_dumpStatsAtInterval = TRUE;
		TheWritableGlobalData->m_statsInterval  = atoi(args[1]);
	}
	return 2;
}
#endif
#endif

#ifdef DEBUG_CRASHING
Int parseIgnoreAsserts(char *args[], int num)
{
	if (num > 0)
	{
		TheWritableGlobalData->m_debugIgnoreAsserts = true;
	}
	return 1;
}
#endif

#ifdef DEBUG_STACKTRACE
Int parseIgnoreStackTrace(char *args[], int num)
{
	if (num > 0)
	{
		TheWritableGlobalData->m_debugIgnoreStackTrace = true;
	}
	return 1;
}
#endif

Int parseNoFPSLimit(char *args[], int num)
{
	TheWritableGlobalData->m_useFpsLimit = false;
#if RTS_ZEROHOUR && defined(RTS_HAS_SKIRMISH_CADENCE)
	rts::skirmish_cadence::ExplicitSpeed() = true;
#endif
	TheWritableGlobalData->m_framesPerSecondLimit = 30000;

	return 1;
}

Int parseDumpAssetUsage(char *args[], int num)
{
	TheWritableGlobalData->m_dumpAssetUsage = true;

	return 1;
}

Int parseJumpToFrame(char *args[], int num)
{
	if (num > 1)
	{
		parseNoFPSLimit(args, num);
		TheWritableGlobalData->m_noDraw = atoi(args[1]);
		return 2;
	}
	return 1;
}

Int parseUpdateImages(char *args[], int num)
{
	TheWritableGlobalData->m_shouldUpdateTGAToDDS = TRUE;

	return 1;
}

Int parseMod(char *args[], Int num)
{
	if (num > 1)
	{
		AsciiString modPath = args[1];
		if (strchr(modPath.str(), ':') || modPath.startsWith("/") || modPath.startsWith("\\"))
		{
			// full path passed in.  Don't append base path.
		}
		else
		{
			modPath.format("%s%s", TheGlobalData->getPath_UserData().str(), args[1]);
		}
		DEBUG_LOG(("Looking for mod '%s'", modPath.str()));

		if (!TheLocalFileSystem->doesFileExist(modPath.str()))
		{
			DEBUG_LOG(("Mod does not exist."));
			return 2; // no such file/dir.
		}

		// now check for dir-ness
		struct _stat statBuf;
		if (_stat(modPath.str(), &statBuf) != 0)
		{
			DEBUG_LOG(("Could not _stat() mod."));
			return 2; // could not stat the file/dir.
		}

		if (statBuf.st_mode & _S_IFDIR)
		{
			if (!modPath.endsWith("\\") && !modPath.endsWith("/"))
				modPath.concat('\\');
			DEBUG_LOG(("Mod dir is '%s'.", modPath.str()));
			TheWritableGlobalData->m_modDir = modPath;
		}
		else
		{
			DEBUG_LOG(("Mod file is '%s'.", modPath.str()));
			TheWritableGlobalData->m_modBIG = modPath;
		}

		return 2;
	}
	return 1;
}

#ifdef DEBUG_LOGGING
Int parseSetDebugLevel(char *args[], int num)
{
	if (num > 1)
	{
		AsciiString val = args[1];
		for (Int i=0; i<DEBUG_LEVEL_MAX; ++i)
		{
			if (val == TheDebugLevels[i])
			{
				DebugLevelMask |= 1<<i;
				break;
			}
		}
	}
	return 2;
}

Int parseClearDebugLevel(char *args[], int num)
{
	if (num > 1)
	{
		AsciiString val = args[1];
		for (Int i=0; i<DEBUG_LEVEL_MAX; ++i)
		{
			if (val == TheDebugLevels[i])
			{
				DebugLevelMask &= ~(1<<i);
				break;
			}
		}
	}
	return 2;
}
#endif

// Initial Params are parsed before Windows Creation.
// Note that except for TheGlobalData, no other global objects exist yet when these are parsed.
static CommandLineParam paramsForStartup[] =
{
	{ "-win", parseWin },
	{ "-fullscreen", parseNoWin },
	{ "-renderer", parseRenderer },
	{ "-rendererCaptureFrame", parseRendererCaptureFrame },

	// TheSuperHackers @feature helmutbuhler 11/04/2025
	// This runs the game without a window, graphics, input and audio. You can combine this with -replay
	{ "-headless", parseHeadless },
	{ "-runSkirmishAITest", parseRunSkirmishAITestForStartup },
	{ "-runStage5PerformanceFixture", parseRunStage5PerformanceFixtureForStartup },
	// Explicit test-only 4v2 variant; the existing option remains 4v3.
	{ "-runSkirmishAITest4v2", parseRunSkirmishAITest4v2ForStartup },
	{ "-skirmishAITestReviewedMap", parseSkirmishAITestReviewedMap },
	{ "-runSkirmishAITestPractical1v7",
		parseRunSkirmishAITestPractical1v7ForStartup },
#if defined(_WIN64)
	{ "-runSkirmishAITestHardAI2v6",
		parseRunSkirmishAITestHardAI2v6ForStartup },
#endif
	// Explicit full-engine Stage 1 recovery fixture; one case/faction per process.
#if RTS_ZEROHOUR
	{ "-runSkirmishAIRecoveryTest", parseRunSkirmishAIRecoveryTestForStartup },
	{ "-runSkirmishAIAlliedTest", parseRunSkirmishAIAlliedTestForStartup },
	{ "-runRenderedBattleDiagnostic", parseRunRenderedBattleDiagnosticForStartup },
	{ "-runRenderedBattleBenchmark", parseRunRenderedBattleDiagnosticForStartup },
	{ "-runAnimatedMenuBenchmark", parseRunAnimatedMenuBenchmark },
	// Explicit snapshot-only legacy-save probe; the argument is a leaf .sav name.
	{ "-runSkirmishAILegacySaveTest", parseRunSkirmishAILegacySaveTestForStartup },
#endif

	// TheSuperHackers @feature helmutbuhler 13/04/2025
	// Play back a replay. Pass the filename including .rep afterwards.
	// You can pass this multiple times to play back multiple replays.
	// You can also include wildcards. The file must be in the replay folder or in a subfolder.
	{ "-replay", parseReplay },

	// TheSuperHackers @feature helmutbuhler 23/05/2025
	// Simulate each replay in a separate process and use 1..N processes at the same time.
	// (If you have 4 cores, call it with -jobs 4)
	// If you do not call this, all replays will be simulated in sequence in the same process.
	{ "-jobs", parseJobs },

	// Configure the process-wide compute scheduler. These switches are kept
	// separate from -jobs, which controls replay child processes.
	{ "-workerCount", parseWorkerCount },
	{ "-workerPolicy", parseWorkerPolicy },
	{ "-pipelineMode", parsePipelineMode },
	{ "-simulationMode", parseSimulationMode },
	{ "-validationExecutableSha256", parseValidationExecutableSha256 },
	{ "-installedNet3Validation", parseInstalledNet3Validation },
	{ "-installedLockstepV2Validation", parseInstalledLockstepV2Validation },
};

// These Params are parsed during Engine Init before INI data is loaded
static CommandLineParam paramsForEngineInit[] =
{
	{ "-runSkirmishAITest", parseRunSkirmishAITest },
	{ "-runSkirmishAITest4v2", parseRunSkirmishAITest4v2 },
	{ "-skirmishAITestReviewedMap", parseSkirmishAITestReviewedMap },
	{ "-runSkirmishAITestPractical1v7",
		parseRunSkirmishAITestPractical1v7 },
#if defined(_WIN64)
	{ "-runSkirmishAITestHardAI2v6", parseRunSkirmishAITestHardAI2v6 },
#endif
#if RTS_ZEROHOUR
	{ "-runSkirmishAIRecoveryTest", parseRunSkirmishAIRecoveryTest },
	{ "-runSkirmishAIAlliedTest", parseRunSkirmishAIAlliedTest },
	{ "-runRenderedBattleDiagnostic", parseRunRenderedBattleDiagnostic },
	{ "-runRenderedBattleBenchmark", parseRunRenderedBattleDiagnostic },
	{ "-runAnimatedMenuBenchmark", parseRunAnimatedMenuBenchmark },
	{ "-runSkirmishAILegacySaveTest", parseRunSkirmishAILegacySaveTest },
#endif
	{ "-nologo", parseNoLogo }, // TheSuperHackers @tweak Is now available in Release builds.
	{ "-noshellmap", parseNoShellMap },
	{ "-noShellAnim", parseNoWindowAnimation }, // TheSuperHackers @tweak Is now available in Release builds.
	{ "-xres", parseXRes },
	{ "-yres", parseYRes },
	{ "-fullVersion", parseFullVersion },
	{ "-particleEdit", parseParticleEdit },
	{ "-scriptDebug", parseScriptDebug },
	{ "-playStats", parsePlayStats },
	{ "-mod", parseMod },
	{ "-noshaders", parseNoShaders },
	{ "-quickstart", parseQuickStart },
	{ "-useWaveEditor", parseUseWaveEditor },

	// TheSuperHackers @feature bobtista 22/07/2026 Load a save game file from the command line.
	{ "-loadsave", parseLoadSave },

	// TheSuperHackers @feature xezon 03/08/2025 Force full viewport for 'Control Bar Pro' Addons like GenTool did it.
	{ "-forcefullviewport", parseFullViewport },

#if defined(RTS_DEBUG)
	{ "-noaudio", parseNoAudio },
	{ "-map", parseMapName },
	{ "-nomusic", parseNoMusic },
	{ "-novideo", parseNoVideo },
	{ "-noLogOrCrash", parseNoLogOrCrash },
	{ "-FPUPreserve", parseFPUPreserve },
	{ "-benchmark", parseBenchmark },
#ifdef DUMP_PERF_STATS
	{ "-stats", parseStats },
#endif
	{ "-saveStats", parseSaveStats },
	{ "-localMOTD", parseLocalMOTD },
	{ "-UseCSF", parseUseCSF },
	{ "-NoInputDisable", parseNoInputDisable },
#endif
#ifdef DEBUG_CRC
	// TheSuperHackers @info helmutbuhler 04/09/2025
	// The following arguments are useful for CRC debugging.
	// Note that you need to have a debug or internal configuration build in order to use this.
	// Release configuration also works if RELEASE_DEBUG_LOGGING is defined in Debug.h
	// Also note that all players need to play in the same configuration, otherwise mismatch will
	// occur almost immediately.
	// Try this if you want to play the game and have useful debug information in case mismatch occurs:
	// -ignoreAsserts -DebugCRCFromFrame 0 -VerifyClientCRC -LogObjectCRCs -NetCRCInterval 1
	// After mismatch occurs, you can examine the logfile and also reproduce the crc from the replay with this (and diff that with the log):
	// -ignoreAsserts -DebugCRCFromFrame xxx -LogObjectCRCs -SaveDebugCRCPerFrame crc

	// After which frame to log crc logging. Call with 0 to log all frames and with -1 to log none (default).
	{ "-DebugCRCFromFrame", parseDebugCRCFromFrame },

	// Last frame to log
	{ "-DebugCRCUntilFrame", parseDebugCRCUntilFrame },

	// Save data involving CRC calculation to a binary file. (This isn't that useful.)
	{ "-KeepCRCSaves", parseKeepCRCSave },

	// TheSuperHackers @feature helmutbuhler 04/09/2025
	// Store CRC Debug Logging into a separate file for each frame.
	// Pass the foldername after this where those files are to be stored.
	// This is useful for replay analysis.
	// Note that the passed folder is deleted if it already exists for every started game.
	{ "-SaveDebugCRCPerFrame", parseSaveDebugCRCPerFrame },

	{ "-CRCLogicModuleData", parseCRCLogicModuleData },
	{ "-CRCClientModuleData", parseCRCClientModuleData },

	// Verify that Game Logic CRC doesn't change during client update.
	// Client update is only for visuals and not supposed to change the crc.
	// (This is implemented using CRCVerification class in GameEngine::update)
	{ "-VerifyClientCRC", parseVerifyClientCRC },

	// Write out binary crc data pre and post client update to "clientPre.crc" and "clientPost.crc"
	{ "-ClientDeepCRC", parseClientDeepCRC },

	// Log CRC of Objects and Weapons (See Object::crc and Weapon::crc)
	{ "-LogObjectCRCs", parseLogObjectCRCs },

	// Number of frames between each CRC check between all players in multiplayer games
	// (if not all crcs are equal, mismatch occurs).
	{ "-NetCRCInterval", parseNetCRCInterval },

	// Number of frames between each CRC that is written to replay files in singleplayer games.
	{ "-ReplayCRCInterval", parseReplayCRCInterval },
#endif
#if defined(RTS_DEBUG)
	{ "-saveAllStats", parseSaveAllStats },
	{ "-noDraw", parseNoDraw },
	{ "-nomilcap", parseNoMilCap },
	{ "-nofade", parseNoFade },
	{ "-nomovecamera", parseNoMoveCamera },
	{ "-nocinematic", parseNoCinematic },
	{ "-packetloss", parsePacketLoss },
	{ "-latAvg", parseLatencyAverage },
	{ "-latAmp", parseLatencyAmplitude },
	{ "-latPeriod", parseLatencyPeriod },
	{ "-latNoise", parseLatencyNoise },
	{ "-noViewLimit", parseNoViewLimit },
	{ "-lowDetail", parseLowDetail },
	{ "-noDynamicLOD", parseNoDynamicLOD },
	{ "-noStaticLOD", parseNoStaticLOD },
	{ "-fps", parseFPSLimit },
	{ "-wireframe", parseWireframe },
	{ "-showCollision", parseShowCollision },
	{ "-noShowClientPhysics", parseNoShowClientPhysics },
	{ "-showTerrainNormals", parseShowTerrainNormals },
	{ "-stateMachineDebug", parseStateMachineDebug },
	{ "-jabber", parseJabber },
	{ "-munkee", parseMunkee },
	{ "-displayDebug", parseDisplayDebug },
	{ "-file", parseFile },

//	{ "-preload", parsePreload },

	{ "-preloadEverything", parsePreloadEverything },
	{ "-logAssets", parseLogAssets },
	{ "-netMinPlayers", parseNetMinPlayers },
	{ "-DemoLoadScreen", parseDemoLoadScreen },
	{ "-cameraDebug", parseCameraDebug },
	{ "-logToCon", parseLogToConsole },
	{ "-vTune", parseVTune },
	{ "-selectTheUnselectable", parseSelectAll },
#if ENABLE_CONFIGURABLE_SHROUD
	{ "-noshroud", parseNoShroud },
#endif
	{ "-forceBenchmark", parseForceBenchmark },
	{ "-buildmapcache", parseBuildMapCache },
	{ "-noshadowvolumes", parseNoShadows },
	{ "-nofx", parseNoFX },
	{ "-ignoresync", parseSync },
	{ "-shellmap", parseShellMap },
	{ "-winCursors", parseWinCursors },
	{ "-constantDebug", parseConstantDebug },
	{ "-seed", parseSeed },
	{ "-noagpfix", parseIncrAGPBuf },
	{ "-noFPSLimit", parseNoFPSLimit },
	{ "-dumpAssetUsage", parseDumpAssetUsage },
	{ "-jumpToFrame", parseJumpToFrame },
	{ "-updateImages", parseUpdateImages },
	{ "-showTeamDot", parseShowTeamDot },
	{ "-extraLogging", parseExtraLogging },
#endif

#ifdef DEBUG_LOGGING
	{ "-setDebugLevel", parseSetDebugLevel },
	{ "-clearDebugLevel", parseClearDebugLevel },
#endif

#ifdef DEBUG_CRASHING
	{ "-ignoreAsserts", parseIgnoreAsserts },
#endif

#ifdef DEBUG_STACKTRACE
	{ "-ignoreStackTrace", parseIgnoreStackTrace },
#endif

	//-allAdvice feature
	//{ "-allAdvice", parseAllAdvice },

#if defined(RTS_DEBUG) || defined(_ALLOW_DEBUG_CHEATS_IN_RELEASE)
	{ "-preload", parsePreload },
#endif


};

char *nextParam(char *newSource, const char *seps)
{
	static char *source = nullptr;
	if (newSource)
	{
		source = newSource;
	}
	if (!source)
	{
		return nullptr;
	}

	// find first separator
	char *first = source;//strpbrk(source, seps);
	if (first)
	{
		// go past separator
		char *firstSep = strpbrk(first, seps);
		char firstChar[2] = {0,0};
		if (firstSep == first)
		{
			firstChar[0] = *first;
			while (*first == firstChar[0]) first++;
		}

		// find end
		char *end;
		if (firstChar[0])
			end = strpbrk(first, firstChar);
		else
			end = strpbrk(first, seps);

		// trim string & save next start pos
		if (end)
		{
			source = end+1;
			*end = 0;

			if (!*source)
				source = nullptr;
		}
		else
		{
			source = nullptr;
		}

		if (first && !*first)
			first = nullptr;
	}

	return first;
}

static bool hasIsolatedBenchmarkProfile()
{
	char profileRoot[MAX_PATH];
	return rts::validation::ReadProcessLocalProfileRoot(profileRoot, sizeof(profileRoot)) ==
		rts::validation::PROCESS_LOCAL_PROFILE_ROOT_VALID &&
		rts::rendered_battle::IsNonReparseDirectoryTree(profileRoot);
}

// Menu and offscreen benchmarks share a positive command-line grammar. The
// existing menu and battle validators still validate the selected mode and
// battle seed; this prevents unrelated startup options from reaching either
// parser pass or accidentally starting an interactive game.
static const char *validateBenchmarkArguments(int argc, char *const *argv, bool offscreen)
{
	int menus = 0, battles = 0, windows = 0, renderers = 0, widths = 0, heights = 0;
	int logos = 0, noAudio = 0, simulationModes = 0, workerPolicies = 0;
	for (int i = 1; i < argc; ++i)
	{
		const char *option = argv[i];
		if (_stricmp(option, "-runAnimatedMenuBenchmark") == 0) ++menus;
		else if (_stricmp(option, "-runRenderedBattleBenchmark") == 0)
		{
			++battles;
			if (++i >= argc) return "missing_battle_seed";
		}
		else if (_stricmp(option, "-win") == 0) ++windows;
		else if (_stricmp(option, "-nologo") == 0) ++logos;
		else if (_stricmp(option, "-noaudio") == 0) ++noAudio;
		else if (_stricmp(option, "-renderer") == 0)
		{
			++renderers;
			if (++i >= argc || _stricmp(argv[i], "d3d11") != 0) return "requires_d3d11";
		}
		else if (_stricmp(option, "-xres") == 0)
		{
			++widths;
			if (++i >= argc || strcmp(argv[i], "1920") != 0) return "requires_1920x1080";
		}
		else if (_stricmp(option, "-yres") == 0)
		{
			++heights;
			if (++i >= argc || strcmp(argv[i], "1080") != 0) return "requires_1920x1080";
		}
		else if (_stricmp(option, "-simulationMode") == 0)
		{
			++simulationModes;
			if (++i >= argc || (_stricmp(argv[i], "serial") != 0 &&
				_stricmp(argv[i], "parallel") != 0 && _stricmp(argv[i], "shadow") != 0))
				return "invalid_simulation_mode";
		}
		else if (_stricmp(option, "-workerPolicy") == 0)
		{
			++workerPolicies;
			if (++i >= argc || (_stricmp(argv[i], "auto") != 0 && _stricmp(argv[i], "all") != 0))
				return "invalid_worker_policy";
		}
		else return "invalid_cli_grammar";
	}
	if (menus + battles != 1) return "requires_one_benchmark";
	if (offscreen && rts::render::IsOffscreenBenchmarkFlagSet(L"GGC_BENCHMARK_OFFSCREEN_CAPTURE_LOGIC") &&
		(battles != 1 || !rts::render::IsOffscreenBenchmarkCaptureRequested()))
		return "logic_capture_requires_battle_and_capture";
	if (windows != 1 || renderers != 1 || widths != 1 || heights != 1)
		return "requires_explicit_1920x1080_d3d11_windowed";
	if (offscreen && logos != 1) return "requires_nologo";
	if (offscreen && noAudio && rts::render::IsOffscreenBenchmarkFlagSet(L"GGC_BENCHMARK_OFFSCREEN_MIX"))
		return "audio_mix_requires_audio";
	if (logos > 1 || noAudio > 1 || simulationModes > 1 || workerPolicies > 1)
		return "duplicate_option";

	// The old visual-sampling path requests readbacks and writes its own result
	// records. It is incompatible even with the separate offscreen diagnostic.
	char value[2];
	const char *visualOptions[] = { "RTS_RENDER_VISUAL_CAPTURE_SAMPLES", "RTS_RENDERED_BATTLE_VISUAL_CAPTURE" };
	for (unsigned int visualIndex = 0; visualIndex < sizeof(visualOptions) / sizeof(visualOptions[0]); ++visualIndex)
	{
		SetLastError(ERROR_SUCCESS);
		if (GetEnvironmentVariableA(visualOptions[visualIndex], value, sizeof(value)) != 0 ||
			GetLastError() != ERROR_ENVVAR_NOT_FOUND) return "visual_capture_conflict";
	}
	if (!hasIsolatedBenchmarkProfile())
		return "requires_valid_isolated_profile";
	return NULL;
}

// Debug initialization may reach startup before WinMain. Validate the same
// tokens we will dispatch before GlobalData can create a live profile directory.
// The caller owns cmdLine for as long as argv points into it.
static void prepareCommandLine(std::string &cmdLine, std::vector<char*> &argv)
{
	// Invalid or orphaned capture flags must fail even when the master flag
	// is absent and debug startup reaches this parser before WinMain.
	if (!rts::render::IsValidOffscreenBenchmarkSelection())
	{
		fprintf(stderr, "GGC_OFFSCREEN_BENCHMARK_FAIL reason=invalid_mode_selection\n");
		fflush(stderr);
		exit(2);
	}
	cmdLine = GetCommandLineA();
	char *token = nextParam(&cmdLine[0], "\" ");
	while (token != nullptr)
	{
		argv.push_back(strtrim(token));
		token = nextParam(nullptr, "\" ");
	}
	int argc = argv.size();
	const bool offscreen = rts::render::IsOffscreenBenchmarkRequested();
	if (offscreen)
	{
		const char *offscreenError = validateBenchmarkArguments(
			argc, argv.empty() ? NULL : &argv[0], true);
		if (offscreenError)
		{
			printf("GGC_OFFSCREEN_BENCHMARK_FAIL reason=%s\n", offscreenError);
			fflush(stdout);
			exit(2);
		}
	}
	const char *menuError = NULL;
	bool menuSupported = false;
#if RTS_ZEROHOUR && defined(_WIN64)
	menuSupported = true;
#endif
	const bool menuValid = rts::animated_menu::Configure(argc, argv.empty() ? NULL : &argv[0], menuSupported, &menuError);
	if (menuValid && rts::animated_menu::ProcessOptions().requested && !offscreen)
		menuError = validateBenchmarkArguments(argc, &argv[0], false);
	if (!menuValid || menuError)
	{
		rts::animated_menu::ProcessOptions().requested = false;
		printf("ANIMATED_MENU_BENCHMARK_FAIL reason=%s\n",
			menuError ? menuError : "invalid_arguments");
		fflush(stdout);
		exit(2);
	}

#if RTS_ZEROHOUR && defined(_WIN64)
	// A named foreground battle needs an isolated profile before GlobalData
	// can fall back to Documents. Its normal CLI does not require display flags.
	if (!TheGlobalData && !offscreen)
	{
		for (int i = 1; i < argc; ++i)
		{
			if (_stricmp(argv[i], "-runRenderedBattleBenchmark") != 0) continue;
			rts::rendered_battle::BenchmarkProfile profile;
			const char *profileError = NULL;
			if (!rts::rendered_battle::ReadBenchmarkProfileEnvironment(&profile))
				profileError = "invalid_rendered_battle_profile";
			else if (rts::rendered_battle::IsExplicitBenchmarkProfile(profile))
			{
				char root[MAX_PATH];
				if (rts::validation::ReadProcessLocalProfileRoot(root, sizeof(root)) !=
					rts::validation::PROCESS_LOCAL_PROFILE_ROOT_VALID)
					profileError = "test_requires_valid_process_local_profile";
				else if (!rts::rendered_battle::IsNonReparseDirectoryTree(root))
					profileError = "test_profile_reparse_ancestor";
			}
			if (profileError)
			{
				printf("RENDERED_BATTLE_TEST_OPTIONS_FAIL reason=%s\n", profileError);
				fflush(stdout);
				exit(2);
			}
			break;
		}
	}
#endif
}

static void parseCommandLine(const CommandLineParam* params, int numParams, std::vector<char*> &argv)
{
	int argc = argv.size();
#if RTS_ZEROHOUR
	// Validate mode conflicts before either parser pass can mutate startup
	// state or dispatch a fixture handler. Argument order cannot hide a replay.
	Int alliedRequests = 0;
	Bool alliedConflict = FALSE;
	for (Int option = 1; option < argc; ++option)
	{
		if (_stricmp(argv[option], "-runSkirmishAIAlliedTest") == 0)
			++alliedRequests;
		else if (_strnicmp(argv[option], "-runSkirmishAI", 14) == 0 ||
			_stricmp(argv[option], "-replay") == 0 ||
			_stricmp(argv[option], "-loadsave") == 0 ||
			_stricmp(argv[option], "-runStage5PerformanceFixture") == 0 ||
			_stricmp(argv[option], "-skirmishAITestReviewedMap") == 0 ||
			_stricmp(argv[option], "-runRenderedBattleDiagnostic") == 0 ||
			_stricmp(argv[option], "-runRenderedBattleBenchmark") == 0)
			alliedConflict = TRUE;
	}
	if (alliedRequests > 1 || (alliedRequests != 0 && alliedConflict))
	{
		printf("SKIRMISH_AI_ALLIED_FIXTURE_FAIL seed=0 reason=conflicting_option\n");
		fflush(stdout);
		exit(2);
	}
#endif
	const char *renderedBattleError = nullptr;
	Bool renderedBattleSupported = FALSE;
#if RTS_ZEROHOUR
	renderedBattleSupported = TRUE;
#endif
	if (!ValidateRenderedBattleDiagnosticArguments(argc, argv.empty() ? nullptr : &argv[0],
		renderedBattleSupported, &renderedBattleError))
	{
		printf("RENDERED_BATTLE_DIAGNOSTIC_FAIL reason=%s\n", renderedBattleError);
		fflush(stdout);
		exit(2);
	}
	if (params == paramsForStartup)
	{
		const char *testOptionsError = NULL;
		if (!rts::rendered_battle::ConfigureTestOptions(argc, argv.empty() ? NULL : &argv[0],
			renderedBattleSupported != FALSE, &testOptionsError, sizeof(void *) == 8))
		{
			printf("RENDERED_BATTLE_TEST_OPTIONS_FAIL reason=%s\n", testOptionsError);
			fflush(stdout);
			exit(2);
		}
		if (rts::rendered_battle::ProcessTestOptions().visualSamples)
		{
			printf("%s\n", rts::rendered_battle::VisualSamplesMarker());
			fflush(stdout);
			if (!rts::rendered_battle::WriteVisualSampleRecord("RENDER_VISUAL_CAPTURE_SAMPLES_ONLY numerical_eligible=0\n"))
			{
				printf("RENDER_VISUAL_CAPTURE_SAMPLES_FAIL reason=receipt_unavailable\n");
				fflush(stdout);
				exit(2);
			}
		}
		if (rts::rendered_battle::ProcessTestOptions().backgroundStartup)
		{
			printf("%s\n", rts::rendered_battle::BackgroundStartupMarker());
			fflush(stdout);
		}
		if (rts::rendered_battle::ProcessTestOptions().visualCaptureOnly)
		{
			printf("%s\n", rts::rendered_battle::VisualCaptureOnlyMarker());
			fflush(stdout);
		}
	}
	rts::ai_fixture::MapRequest reviewedMapRequest;
	const char *reviewedMapError = 0;
	bool reviewedMapSupported = false;
#if defined(_WIN64)
	reviewedMapSupported = true;
#endif
	if (!rts::ai_fixture::ParseMapRequest(argc, argv.empty() ? 0 : &argv[0],
		reviewedMapSupported, &reviewedMapRequest, &reviewedMapError))
	{
		printf("SKIRMISH_AI_TEST_FAIL seed=0 reason=%s\n", reviewedMapError ? reviewedMapError : "invalid_reviewed_map");
		fflush(stdout);
		exit(2);
	}
#if defined(_WIN64)
	if (params == paramsForStartup && reviewedMapRequest.requested &&
		!ConfigureSkirmishAITestReviewedMap(reviewedMapRequest))
	{
		printf("SKIRMISH_AI_TEST_FAIL seed=0 reason=duplicate_reviewed_map_configuration\n");
		fflush(stdout);
		exit(2);
	}
#endif
	// Reject mixed modes before an installed-validation handler can execute or
	// exit. This is intentionally independent of argument order and parser pass.
	rts::fixture::Request fixtureRequest;
	const char *fixtureError = nullptr;
	Bool nativeFixtureSupported = FALSE;
#if defined(_WIN64)
	nativeFixtureSupported = TRUE;
#endif
	if (!rts::fixture::ParseCommandLine(argc, argv.empty() ? nullptr : &argv[0],
		nativeFixtureSupported != FALSE, &fixtureRequest, &fixtureError))
	{
		printf("STAGE5_PERFORMANCE_FIXTURE_FAIL reason=%s\n", fixtureError ? fixtureError : "invalid_arguments");
		fflush(stdout);
		exit(2);
	}
#if defined(_WIN64)
	if (params == paramsForStartup && fixtureRequest.requested &&
		!ConfigureStage5PerformanceFixture(fixtureRequest))
	{
		printf("STAGE5_PERFORMANCE_FIXTURE_FAIL reason=duplicate_configuration\n");
		fflush(stdout);
		exit(2);
	}
#endif

	int arg = 1;

#ifdef DEBUG_LOGGING
	DEBUG_LOG(("Command-line args:"));
	int debugFlags = DebugGetFlags();
	DebugSetFlags(debugFlags & ~DEBUG_FLAG_PREPEND_TIME); // turn off timestamps
	for (arg=1; arg<argc; arg++)
	{
		DEBUG_LOG((" %s", argv[arg]));
	}
	DEBUG_LOG_RAW(("\n"));
	DebugSetFlags(debugFlags); // turn timestamps back on iff they were on before
	arg = 1;
#endif // DEBUG_LOGGING

	// To parse command-line parameters, we loop through a table holding arguments
	// and functions to handle them.  Comparisons can be case-(in)sensitive, and
	// can check the entire string (for testing the presence of a flag) or check
	// just the start (for a key=val argument).  The handling function can also
	// look at the next argument(s), to accommodate multi-arg parameters, e.g. "-p 1234".
	while (arg<argc)
	{
		// Look at arg #i
		Bool found = false;
		for (int param=0; !found && param<numParams; ++param)
		{
			int len = strlen(params[param].name);
			int len2 = strlen(argv[arg]);
			if (len2 != len)
				continue;
			if (strnicmp(argv[arg], params[param].name, len) == 0)
			{
				arg += params[param].func(&argv[0]+arg, argc-arg);
				found = true;
				break;
			}
		}
		if (!found)
		{
			arg++;
		}
	}
}

void createGlobalData()
{
	if (TheGlobalData == nullptr)
		TheWritableGlobalData = NEW GlobalData;
}

void CommandLine::parseCommandLineForStartup()
{
	if (TheGlobalData && TheGlobalData->m_commandLineData.m_hasParsedCommandLineForStartup)
		return;

	std::string cmdLine;
	std::vector<char*> argv;
	prepareCommandLine(cmdLine, argv);
	createGlobalData();
	TheWritableGlobalData->m_commandLineData.m_hasParsedCommandLineForStartup = true;

	parseCommandLine(paramsForStartup, ARRAY_SIZE(paramsForStartup), argv);
}

void CommandLine::parseCommandLineForEngineInit()
{
	std::string cmdLine;
	std::vector<char*> argv;
	prepareCommandLine(cmdLine, argv);
	createGlobalData();

	DEBUG_ASSERTCRASH(TheGlobalData->m_commandLineData.m_hasParsedCommandLineForStartup,
		("parseCommandLineForStartup is expected to be called before parseCommandLineForEngineInit\n"));
	DEBUG_ASSERTCRASH(!TheGlobalData->m_commandLineData.m_hasParsedCommandLineForEngineInit,
		("parseCommandLineForEngineInit is expected to be called once only\n"));
	TheWritableGlobalData->m_commandLineData.m_hasParsedCommandLineForEngineInit = true;

	parseCommandLine(paramsForEngineInit, ARRAY_SIZE(paramsForEngineInit), argv);
}
