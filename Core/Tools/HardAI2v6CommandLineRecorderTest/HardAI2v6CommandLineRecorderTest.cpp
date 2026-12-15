/*
** Command & Conquer Generals(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
**
** Native x64 source-connected contract for true8AI2v6 command-line dispatch,
** GameMain scenario arming, and Recorder local-index compatibility.
**
** This target consumes extracted production source and bounded dependency
** doubles. It does not implement or alter the production paths.
*/

#if !defined(_WIN64)
#error This source-connected test is native-x64 only.
#endif
#if defined(RTS_DEBUG) || defined(DEBUG_LOGGING) || defined(DEBUG_CRC) || defined(DEBUG_CRASHING) || \
	defined(DEBUG_STACKTRACE) || defined(_ALLOW_DEBUG_CHEATS_IN_RELEASE)
#error This source-connected test must preserve native Release parser/table guards.
#endif

#include "Common/SkirmishAITestMapBinding.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#include "Lib/AnimatedMenuBenchmarkOptions.h"
#include "Lib/RenderedBattleBenchmarkOptions.h"
#include "Renderer/OffscreenBenchmark.h"
#include <winioctl.h>
#include <wchar.h>

// The real benchmark header includes Windows.h; keep the fixture's Bool constants.
#undef TRUE
#undef FALSE

typedef bool Bool;
typedef int Int;
typedef unsigned int UnsignedInt;
const Bool TRUE = true;
const Bool FALSE = false;

#define ARRAY_SIZE(value) (sizeof(value) / sizeof((value)[0]))
#define NEW new
#define strnicmp _strnicmp

namespace hard_ai_2v6_fixture
{

class CommandLine;
class GlobalData;

class CommandLine
{
public:
	static void parseCommandLineForStartup();
	static void parseCommandLineForEngineInit();
};

class AsciiString
{
public:
	AsciiString() : m_value() {}
	AsciiString(const char *value) : m_value(value == 0 ? "" : value) {}
	AsciiString(const std::string &value) : m_value(value) {}

	const char *str() const { return m_value.c_str(); }
	void clear() { m_value.clear(); }
	void set(const char *value) { m_value = value == 0 ? "" : value; }
	void format(const char *format, Int value)
	{
		char buffer[32];
		sprintf(buffer, format, value);
		m_value = buffer;
	}
	Bool endsWithNoCase(const char *suffix) const
	{
		const size_t suffixLength = strlen(suffix);
		if (m_value.size() < suffixLength)
			return FALSE;
		for (size_t i = 0; i < suffixLength; ++i)
		{
			char left = m_value[m_value.size() - suffixLength + i];
			char right = suffix[i];
			if (left >= 'A' && left <= 'Z') left = static_cast<char>(left - 'A' + 'a');
			if (right >= 'A' && right <= 'Z') right = static_cast<char>(right - 'A' + 'a');
			if (left != right) return FALSE;
		}
		return TRUE;
	}
	Bool operator==(const char *value) const { return m_value == (value == 0 ? "" : value); }

private:
	std::string m_value;
};

// The title header is extracted by CMake, so the request conflict rules under
// test are the actual CommandLineData methods, not a duplicated test model.
#include HARD_AI2V6_GLOBAL_DATA_COMMAND_LINE_DATA_INC

struct GlobalData
{
	GlobalData()
		: m_headless(FALSE), m_windowed(FALSE), m_xResolution(0), m_yResolution(0), m_playIntro(TRUE), m_playSizzle(TRUE),
		  m_shellMapOn(TRUE), m_useFpsLimit(TRUE), m_framesPerSecondLimit(30),
		  m_simulateReplayJobs(-1), m_simulateReplays(), m_commandLineData() {}

	CommandLineData m_commandLineData;
	Bool m_headless;
	Bool m_windowed;
	Int m_xResolution, m_yResolution;
	Bool m_playIntro;
	Bool m_playSizzle;
	Bool m_shellMapOn;
	Bool m_useFpsLimit;
	Int m_framesPerSecondLimit;
	Int m_simulateReplayJobs;
	std::vector<AsciiString> m_simulateReplays;
};

struct Scenario
{
	Scenario()
		: command(), multiInstanceCalls(0), skipPrimaryCalls(0), armCalls(0),
		  armedSeed(0), armedScenario(-1), rendererWindowed(TRUE) {}

	std::string command;
	unsigned multiInstanceCalls;
	unsigned skipPrimaryCalls;
	unsigned armCalls;
	Int armedSeed;
	Int armedScenario;
	Bool rendererWindowed;
};

static Scenario s_scenario;
static GlobalData s_globalData;
GlobalData *TheWritableGlobalData = &s_globalData;
// A cold start assigns the writable pointer. Both views must observe it.
GlobalData *&TheGlobalData = TheWritableGlobalData;

namespace rts
{
namespace render
{
using ::rts::render::IsOffscreenBenchmarkCaptureRequested;
using ::rts::render::IsOffscreenBenchmarkFlagSet;
using ::rts::render::IsOffscreenBenchmarkRequested;
using ::rts::render::IsValidOffscreenBenchmarkSelection;
Bool GameRenderer_IsWindowed = TRUE;
// The production renderer callback dispatches to this bounded native backend double.
enum RenderBackend { RENDER_BACKEND_DX8, RENDER_BACKEND_D3D11 };
static RenderBackend requestedBackend = RENDER_BACKEND_DX8;
static Bool ParseRenderBackend(const char *name, RenderBackend *backend)
{
	if (_stricmp(name, "d3d11") != 0) return FALSE;
	*backend = RENDER_BACKEND_D3D11;
	return TRUE;
}
static Bool IsRenderBackendSupported(RenderBackend backend) { return backend == RENDER_BACKEND_D3D11; }
static void SetRequestedRenderBackend(RenderBackend backend) { requestedBackend = backend; }
}

namespace fixture
{
struct Request
{
	Request() : requested(FALSE) {}
	Bool requested;
};

static Bool ParseCommandLine(Int, const char *const *, Bool, Request *request,
	const char **error)
{
	if (request != 0)
		request->requested = FALSE;
	if (error != 0)
		*error = 0;
	return TRUE;
}
}

namespace ai_fixture = ::rts::ai_fixture;
namespace animated_menu = ::rts::animated_menu;
namespace validation = ::rts::validation;
namespace rendered_battle = ::rts::rendered_battle;

class JobSystem
{
public:
	static void setStartupWorkerCount(unsigned) {}
	static Bool setStartupWorkerPolicy(const char *) { return TRUE; }
};

class ClientInstance
{
public:
	static void setMultiInstance(Bool) { ++s_scenario.multiInstanceCalls; }
	static void skipPrimaryInstance() { ++s_scenario.skipPrimaryCalls; }
};
}

static Bool ConfigureSkirmishAITestReviewedMap(
	const rts::ai_fixture::MapRequest &)
{
	return TRUE;
}

static Bool ConfigureStage5PerformanceFixture(const rts::fixture::Request &)
{
	return TRUE;
}

class RecorderClass
{
public:
	static const char *getReplayExtention() { return ".rep"; }
};

// This enum is extracted from the production runner header.  The test never
// restates its numeric values, including the old practical alias.
#include HARD_AI2V6_SCENARIO_ENUM_INC

void ArmSkirmishAITestRunner(Int seed, SkirmishAITestScenario scenario)
{
	++s_scenario.armCalls;
	s_scenario.armedSeed = seed;
	s_scenario.armedScenario = static_cast<Int>(scenario);
}

static const char *GetCommandLineA()
{
	return s_scenario.command.c_str();
}

struct CommandLineExit
{
	explicit CommandLineExit(Int value) : code(value) {}
	Int code;
};

struct UnexpectedCallback
{
	explicit UnexpectedCallback(const char *value) : name(value) {}
	const char *name;
};

#if RTS_ZEROHOUR
// External legacy-save request authority is a controlled dependency. The
// actual startup marker, reject helper and callback bodies are extracted.
static Bool s_legacySaveRequested = FALSE;
static Bool IsSkirmishAILegacySaveTestRequested() { return s_legacySaveRequested; }
static void ArmSkirmishAIRecoveryFixtureRunner(Int, Int, Int)
{
	throw UnexpectedCallback("ArmSkirmishAIRecoveryFixtureRunner");
}
#endif

static void CaptureExit(Int code)
{
	throw CommandLineExit(code);
}

// Match Common/Debug.h's native Release definitions for the extracted source.
#define DEBUG_ASSERTCRASH(condition, message) ((void)0)
#define DEBUG_LOG(message) ((void)0)
#define DEBUG_CRASH(message) ((void)0)

// The generated source includes every real table row.  Dependencies that are
// not part of this contract are generated as throwing stubs by CMake, so an
// accidental dispatch is a test failure rather than hidden behavior.
#define exit CaptureExit
#include HARD_AI2V6_COMMAND_LINE_SOURCE_INC
#undef exit

// The exact GameMain arming statement is extracted; all surrounding game
// lifecycle work is intentionally outside this focused contract.
static void RunActualGameMainArmingBranch()
{
	const Bool net3ValidationRequested = FALSE;
	Bool lockstepV2ValidationRequested = FALSE;
#include HARD_AI2V6_GAME_MAIN_ARM_SOURCE_INC
}

static unsigned s_failures = 0;

static void Check(Bool condition, const char *message)
{
	if (!condition)
	{
		fprintf(stderr, "FAIL: %s\n", message);
		++s_failures;
	}
}

static void Reset(const char *command)
{
#if RTS_ZEROHOUR
	s_skirmishAILegacySaveTestSeenAtStartup = FALSE;
	s_legacySaveRequested = FALSE;
#endif
	rts::animated_menu::ProcessOptions() = rts::animated_menu::Options();
	s_scenario = Scenario();
	s_scenario.command = command == 0 ? "game" : command;
	s_globalData = GlobalData();
	TheWritableGlobalData = &s_globalData;
	rts::render::GameRenderer_IsWindowed = TRUE;
	rts::render::requestedBackend = rts::render::RENDER_BACKEND_DX8;
}

static Bool RunPass(Bool startup, Int *exitCode)
{
	*exitCode = 0;
	try
	{
		if (startup)
			CommandLine::parseCommandLineForStartup();
		else
			CommandLine::parseCommandLineForEngineInit();
		return TRUE;
	}
	catch (const CommandLineExit &value)
	{
		*exitCode = value.code;
		return FALSE;
	}
}

static Bool RunFullCommandLine(Int *exitCode)
{
	if (!RunPass(TRUE, exitCode))
		return FALSE;
	return RunPass(FALSE, exitCode);
}

static void TestHardFlagCapturesExactlyOnce()
{
	Reset("game -runSkirmishAITestHardAI2v6 1733");
	Int exitCode = 0;
	Check(RunFullCommandLine(&exitCode), "hard flag startup/init succeeds");
	Check(exitCode == 0, "hard flag has no nonzero exit");
	Check(s_globalData.m_headless == TRUE && s_globalData.m_playIntro == FALSE &&
		s_globalData.m_playSizzle == FALSE && s_globalData.m_shellMapOn == FALSE &&
		s_globalData.m_useFpsLimit == FALSE &&
		rts::render::GameRenderer_IsWindowed == FALSE,
		"hard flag alone applies the complete headless startup controls");
	Check(s_globalData.m_commandLineData.hasSkirmishAITestHardAI2v6Request(),
		"hard flag sets the hard request");
	Check(s_globalData.m_commandLineData.getSkirmishAITestHardAI2v6Seed() == 1733,
		"hard flag preserves its seed");
	Check(s_scenario.multiInstanceCalls == 1 && s_scenario.skipPrimaryCalls == 1,
		"hard startup side effects run once");
	Check(RunPass(TRUE, &exitCode), "repeated startup is inert");
	Check(s_scenario.multiInstanceCalls == 1 && s_scenario.skipPrimaryCalls == 1,
		"startup does not dispatch twice");

	RunActualGameMainArmingBranch();
	Check(s_scenario.armCalls == 1 && s_scenario.armedSeed == 1733 &&
		s_scenario.armedScenario == static_cast<Int>(SKIRMISH_AI_TEST_SCENARIO_HARD_AI_2V6),
		"actual GameMain arms hard-ai-2v6");
}

static void TestInvalidHardSeedsAreFatal()
{
	const char *commands[] =
	{
		"game -runSkirmishAITestHardAI2v6",
		"game -runSkirmishAITestHardAI2v6 0",
		"game -runSkirmishAITestHardAI2v6 -1",
		"game -runSkirmishAITestHardAI2v6 bogus",
	};
	for (unsigned i = 0; i < ARRAY_SIZE(commands); ++i)
	{
		Reset(commands[i]);
		Int exitCode = 0;
		Check(!RunPass(TRUE, &exitCode) && exitCode == 2,
			"invalid hard seed is rejected before init");
		Check(!s_globalData.m_commandLineData.hasSkirmishAITestHardAI2v6Request(),
			"invalid hard seed never arms a request");
	}
}

static void TestHardAndExistingModesAreMutuallyExclusive()
{
	Reset("game -runSkirmishAITestHardAI2v6 1733 -runSkirmishAITestHardAI2v6 1734");
	Int duplicateExitCode = 0;
	Check(RunPass(TRUE, &duplicateExitCode), "duplicate hard startup remains accepted");
	Check(!RunPass(FALSE, &duplicateExitCode) && duplicateExitCode == 2,
		"duplicate hard flags fail as duplicate_option");

	const char *existing[] =
	{
		"-runSkirmishAITest 101",
		"-runSkirmishAITest4v2 102",
		"-runSkirmishAITestPractical1v7 103",
	};
	for (unsigned i = 0; i < ARRAY_SIZE(existing); ++i)
	{
		const char *orders[] = { existing[i], "-runSkirmishAITestHardAI2v6 1733" };
		for (unsigned order = 0; order < 2; ++order)
		{
			std::string command = "game ";
			if (order == 0)
				command += orders[0], command += " ", command += orders[1];
			else
				command += orders[1], command += " ", command += orders[0];
			Reset(command.c_str());
			Int exitCode = 0;
			Check(RunPass(TRUE, &exitCode), "mutual exclusion startup remains accepted");
			Check(!RunPass(FALSE, &exitCode) && exitCode == 2,
				"hard and existing scenario fail as duplicate_option");
		}
	}
}

static void TestExistingModesRemainInert()
{
	const char *commands[] =
	{
		"game -runSkirmishAITest 101",
		"game -runSkirmishAITest4v2 102",
		"game -runSkirmishAITestPractical1v7 103",
	};
	for (unsigned i = 0; i < ARRAY_SIZE(commands); ++i)
	{
		Reset(commands[i]);
		Int exitCode = 0;
		Check(RunFullCommandLine(&exitCode), "existing scenario remains accepted");
		Check(!s_globalData.m_commandLineData.hasSkirmishAITestHardAI2v6Request(),
			"existing scenario does not set hard request");
		RunActualGameMainArmingBranch();
		Check(s_scenario.armCalls == 1 &&
			s_scenario.armedScenario != static_cast<Int>(SKIRMISH_AI_TEST_SCENARIO_HARD_AI_2V6),
			"existing scenario does not arm hard-ai-2v6");
	}
}

static void TestRenderedBattleActualDispatch()
{
	Int exitCode = 0;
	Reset("game -win -nologo -workerPolicy auto -runRenderedBattleDiagnostic 1729");
#if RTS_ZEROHOUR
	Check(!s_globalData.m_commandLineData.hasRenderedBattleDiagnosticRequest(),
		"rendered request is default-off before dispatch");
	Check(RunPass(TRUE, &exitCode), "actual rendered startup dispatch succeeds");
	Check(!s_globalData.m_commandLineData.hasRenderedBattleDiagnosticRequest(),
		"rendered startup does not prematurely arm the request");
	Check(!s_globalData.m_headless && s_globalData.m_useFpsLimit &&
		s_globalData.m_framesPerSecondLimit == 30 && s_globalData.m_windowed &&
		!s_globalData.m_playIntro && !s_globalData.m_playSizzle && !s_globalData.m_shellMapOn,
		"actual rendered startup preserves normal pacing and suppresses intro only");
	Check(s_scenario.multiInstanceCalls == 0 && s_scenario.skipPrimaryCalls == 0,
		"rendered startup does not enter the headless instance path");
	Check(RunPass(FALSE, &exitCode), "actual rendered init dispatch succeeds");
	Check(s_globalData.m_commandLineData.hasRenderedBattleDiagnosticRequest() &&
		!s_globalData.m_commandLineData.isRenderedBattleBenchmark() &&
		s_globalData.m_commandLineData.getRenderedBattleDiagnosticSeed() == 1729,
		"actual rendered handler retains the exact positive seed");
	Check(RunPass(TRUE, &exitCode), "repeated rendered startup is inert");
	RunActualGameMainArmingBranch();
	Check(s_scenario.armCalls == 1 && s_scenario.armedSeed == 1729 &&
		s_scenario.armedScenario == static_cast<Int>(SKIRMISH_AI_TEST_SCENARIO_RENDERED_BATTLE_DIAGNOSTIC),
		"actual GameMain selects the independently named rendered scenario");
#else
	Check(!RunPass(TRUE, &exitCode) && exitCode == 2,
		"Generals rejects rendered diagnostic in actual startup dispatch");
	Reset("game -runRenderedBattleDiagnostic 1729");
	Check(!RunPass(FALSE, &exitCode) && exitCode == 2,
		"Generals rejects rendered diagnostic in actual init dispatch");
	Check(!s_globalData.m_headless && s_globalData.m_useFpsLimit &&
		s_globalData.m_playIntro && s_globalData.m_playSizzle && s_globalData.m_shellMapOn,
		"unsupported title rejection precedes startup mutations");
#endif
	const char *invalid[] = {
		"game -runRenderedBattleDiagnostic", "game -runRenderedBattleDiagnostic 0",
		"game -runRenderedBattleDiagnostic -1", "game -runRenderedBattleDiagnostic bogus",
		"game -runRenderedBattleDiagnostic 1729 -runRenderedBattleDiagnostic 1730" };
	for (unsigned i = 0; i < ARRAY_SIZE(invalid); ++i)
		for (unsigned pass = 0; pass < 2; ++pass)
		{
			Reset(invalid[i]);
			Check(!RunPass(pass == 0, &exitCode) && exitCode == 2,
				"invalid rendered request rejected by both real dispatch passes");
#if RTS_ZEROHOUR
			Check(!s_globalData.m_commandLineData.hasRenderedBattleDiagnosticRequest(),
				"invalid dispatch never arms rendered request");
#endif
			Check(!s_globalData.m_headless && s_globalData.m_useFpsLimit &&
				s_globalData.m_playIntro, "invalid dispatch leaves startup state untouched");
		}
	const char *mixed[] = { "-headless", "-noFPSLimit", "-replay old.rep",
		"-runSkirmishAITestHardAI2v6 1733", "-runSkirmishAITestPractical1v7 1733" };
	for (unsigned i = 0; i < ARRAY_SIZE(mixed); ++i)
		for (unsigned order = 0; order < 2; ++order)
			for (unsigned pass = 0; pass < 2; ++pass)
			{
				std::string command = "game ";
				command += order == 0 ? mixed[i] : "-runRenderedBattleDiagnostic 1729";
				command += " ";
				command += order == 0 ? "-runRenderedBattleDiagnostic 1729" : mixed[i];
				Reset(command.c_str());
				Check(!RunPass(pass == 0, &exitCode) && exitCode == 2,
					"mixed modes fail before handler side effects in both orders/passes");
				Check(!s_globalData.m_headless && s_globalData.m_useFpsLimit &&
					s_globalData.m_playIntro && s_scenario.armCalls == 0,
					"mixed-mode rejection retains ordinary startup defaults");
#if RTS_ZEROHOUR
				Check(!s_globalData.m_commandLineData.hasRenderedBattleDiagnosticRequest(),
					"mixed modes never arm rendered request");
#endif
			}
}

static void TestRenderedBattleBenchmarkActualDispatch()
{
	Int exitCode = 0;
	Reset("game -win -nologo -workerPolicy auto -runRenderedBattleBenchmark 1729");
#if RTS_ZEROHOUR
	Check(RunPass(TRUE, &exitCode), "actual dense benchmark startup dispatch succeeds");
	Check(!s_globalData.m_commandLineData.hasRenderedBattleDiagnosticRequest(),
		"benchmark startup does not prematurely arm the request");
	Check(s_globalData.m_useFpsLimit && s_globalData.m_framesPerSecondLimit == 30,
		"benchmark parsing preserves global pacing preferences");
	Check(RunPass(FALSE, &exitCode), "actual dense benchmark init dispatch succeeds");
	Check(s_globalData.m_commandLineData.isRenderedBattleBenchmark() &&
		s_globalData.m_commandLineData.getRenderedBattleDiagnosticSeed() == 1729,
		"shared production parser retains distinct benchmark intent and seed");
	RunActualGameMainArmingBranch();
	Check(s_scenario.armCalls == 1 && s_scenario.armedSeed == 1729 &&
		s_scenario.armedScenario == static_cast<Int>(SKIRMISH_AI_TEST_SCENARIO_RENDERED_BATTLE_BENCHMARK),
		"actual GameMain arms the distinct dense benchmark scenario");
#else
	Check(!RunPass(TRUE, &exitCode) && exitCode == 2,
		"Generals rejects dense benchmark before startup effects");
	Reset("game -runRenderedBattleBenchmark 1729");
	Check(!RunPass(FALSE, &exitCode) && exitCode == 2,
		"Generals rejects dense benchmark in actual init dispatch");
#endif
	const char *invalid[] = {
		"game -runRenderedBattleBenchmark", "game -runRenderedBattleBenchmark 0",
		"game -runRenderedBattleBenchmark -1", "game -runRenderedBattleBenchmark bogus",
		"game -runRenderedBattleBenchmark 1729 -runRenderedBattleBenchmark 1730",
		"game -runRenderedBattleBenchmark 1729 -runRenderedBattleDiagnostic 1730",
		"game -runRenderedBattleDiagnostic 1730 -runRenderedBattleBenchmark 1729" };
	for (unsigned index = 0; index < ARRAY_SIZE(invalid); ++index)
		for (unsigned pass = 0; pass < 2; ++pass)
		{
			Reset(invalid[index]);
			Check(!RunPass(pass == 0, &exitCode) && exitCode == 2,
				"invalid benchmark rejected by both actual dispatch passes");
			Check(s_globalData.m_useFpsLimit && s_globalData.m_playIntro && !s_globalData.m_headless,
				"invalid benchmark rejection precedes startup preference mutation");
		}
	const char *conflicts[] = { "-noFPSLimit", "-headless", "-replay old.rep",
		"-runSkirmishAITestHardAI2v6 1733", "-runSkirmishAITestPractical1v7 1733" };
	for (unsigned index = 0; index < ARRAY_SIZE(conflicts); ++index)
		for (unsigned order = 0; order < 2; ++order)
			for (unsigned pass = 0; pass < 2; ++pass)
			{
				std::string command = "game ";
				command += order == 0 ? conflicts[index] : "-runRenderedBattleBenchmark 1729";
				command += " ";
				command += order == 0 ? "-runRenderedBattleBenchmark 1729" : conflicts[index];
				Reset(command.c_str());
				Check(!RunPass(pass == 0, &exitCode) && exitCode == 2,
					"benchmark conflicts rejected in both orders and both actual passes");
				Check(s_globalData.m_useFpsLimit && s_globalData.m_playIntro && s_scenario.armCalls == 0,
					"benchmark conflict rejection leaves global defaults intact");
			}
}

static const char *const profileVariable = "RTS_STAGE5_VALIDATION_PROFILE_ROOT";
static const char *const menuCommand = "game -win -nologo -xres 1920 -yres 1080 -runAnimatedMenuBenchmark -renderer d3d11";

static void CheckRejectedBeforeGlobalData(const char *command, const char *message)
{
	for (int pass = 0; pass < 2; ++pass)
	{
		Int exitCode = 0;
		Reset(command);
		TheWritableGlobalData = NULL;
		Check(!RunPass(pass == 0, &exitCode) && exitCode == 2 && !TheGlobalData &&
			!rts::animated_menu::ProcessOptions().requested, message);
		delete TheWritableGlobalData;
		TheWritableGlobalData = &s_globalData;
	}
}

static void TestMenuProfileBoundary(const char *parent)
{
	Int exitCode = 0;
	SetEnvironmentVariableA(profileVariable, NULL);
	Reset("game -win -nologo -runAnimatedMenuBenchmarkExtra");
	TheWritableGlobalData = NULL;
	Check(RunFullCommandLine(&exitCode) && TheGlobalData && TheGlobalData->m_windowed &&
		!rts::animated_menu::ProcessOptions().requested,
		"ordinary startup with a similar option needs no isolated profile");
	delete TheWritableGlobalData;
	TheWritableGlobalData = &s_globalData;

	CheckRejectedBeforeGlobalData(menuCommand, "missing menu profile fails before GlobalData");
	Check(SetEnvironmentVariableA(profileVariable, "relative-profile") != 0, "set malformed profile");
	CheckRejectedBeforeGlobalData("\"game name.exe\" -win -nologo -renderer d3d11 -xres 1920 -yres 1080 -RUNANIMATEDMENUBENCHMARK",
		"malformed profile fails before GlobalData with a quoted executable and mixed-case flag");
	SetEnvironmentVariableA(profileVariable, NULL);

#if RTS_ZEROHOUR
	const char *battleCommand = "game -runRenderedBattleBenchmark 1729";
	const char *battleProfileVariable = "RTS_RENDERED_BATTLE_PROFILE";
	Check(SetEnvironmentVariableA(battleProfileVariable, "mechanized_512") != 0, "set named battle profile");
	CheckRejectedBeforeGlobalData(battleCommand, "named foreground battle missing root fails before GlobalData");
	Check(SetEnvironmentVariableA(profileVariable, "relative-profile") != 0, "set malformed battle root");
	CheckRejectedBeforeGlobalData(battleCommand, "named foreground battle malformed root fails before GlobalData");
	Check(SetEnvironmentVariableA(profileVariable, NULL) != 0, "clear malformed battle root");
	Check(SetEnvironmentVariableA(battleProfileVariable, NULL) != 0, "clear named battle profile");
#endif

	// Only create fresh children of the CTest binary directory. Never follow
	// or remove an alias inherited from a previous test.
	if (strlen(parent) + 64 >= MAX_PATH ||
		!rts::validation::IsProcessLocalProfileRootPathValid(parent, static_cast<DWORD>(strlen(parent))) ||
		!rts::rendered_battle::IsNonReparseDirectoryTree(parent))
	{
		Check(FALSE, "menu fixture requires a valid non-reparse test directory");
		return;
	}
	const std::string root = std::string(parent) + "/menu-" + std::to_string(GetCurrentProcessId());
	const std::string leaf = root + "/profile";
	const std::string alias = root + "-alias";
	const std::string redirected = alias + "/profile";
	const bool created = CreateDirectoryA(root.c_str(), NULL) != 0;
	Check(created, "create fresh menu fixture directory");
	if (!created) return;
	const bool haveLeaf = CreateDirectoryA(leaf.c_str(), NULL) != 0;
	Check(haveLeaf, "create menu fixture profile");
	if (haveLeaf)
	{
		Check(SetEnvironmentVariableA(profileVariable, leaf.c_str()) != 0, "set isolated menu profile");
#if RTS_ZEROHOUR
		Check(SetEnvironmentVariableA(battleProfileVariable, "unknown_profile") != 0, "set invalid battle profile name");
		CheckRejectedBeforeGlobalData(battleCommand, "invalid foreground battle profile name fails before GlobalData");
		Check(SetEnvironmentVariableA(battleProfileVariable, "mechanized_512") != 0, "set valid battle profile name");
		Reset(battleCommand);
		TheWritableGlobalData = NULL;
		Check(RunFullCommandLine(&exitCode) && TheGlobalData &&
			rts::rendered_battle::ProcessTestOptions().benchmarkRequested &&
			rts::rendered_battle::ProcessTestOptions().benchmarkProfile ==
				rts::rendered_battle::BENCHMARK_PROFILE_MECHANIZED_512,
			"valid named foreground battle passes both parser passes");
		delete TheWritableGlobalData;
		TheWritableGlobalData = &s_globalData;
		Check(SetEnvironmentVariableA(battleProfileVariable, NULL) != 0, "clear battle profile name");
		Reset(menuCommand);
		Check(RunPass(TRUE, &exitCode), "isolated menu startup succeeds");
		Check(SetEnvironmentVariableA(profileVariable, NULL) != 0, "remove menu profile after startup");
		Check(RunPass(TRUE, &exitCode), "repeated startup remains inert");
		Check(!RunPass(FALSE, &exitCode) && exitCode == 2 && s_globalData.m_playIntro,
			"engine pass rechecks profile before dispatching nologo");
		Check(SetEnvironmentVariableA(profileVariable, leaf.c_str()) != 0, "restore isolated menu profile");
		Reset(menuCommand);
		TheWritableGlobalData = NULL;
		Check(RunFullCommandLine(&exitCode) && TheGlobalData && rts::animated_menu::ProcessOptions().requested,
			"Zero Hour accepts the isolated menu benchmark through both parser passes");
		Check(TheGlobalData && rts::animated_menu::IsBenchmarkDisplay(
			rts::render::requestedBackend == rts::render::RENDER_BACKEND_D3D11,
			TheGlobalData->m_windowed, TheGlobalData->m_xResolution, TheGlobalData->m_yResolution),
			"both passes dispatch the requested menu display");
		Check(TheGlobalData && !TheGlobalData->m_headless && TheGlobalData->m_useFpsLimit &&
			!TheGlobalData->m_commandLineData.hasRenderedBattleDiagnosticRequest(),
			"menu benchmark keeps normal pacing preferences and does not arm a battle");
		delete TheWritableGlobalData;
		TheWritableGlobalData = &s_globalData;
#else
		CheckRejectedBeforeGlobalData(menuCommand, "Generals rejects even an isolated menu benchmark");
#endif
		Check(!rts::animated_menu::IsBenchmarkDisplay(false, true, 1920, 1080) &&
			!rts::animated_menu::IsBenchmarkDisplay(true, false, 1920, 1080) &&
			!rts::animated_menu::IsBenchmarkDisplay(true, true, 1280, 1080) &&
			!rts::animated_menu::IsBenchmarkDisplay(true, true, 1920, 720),
			"effective renderer, window mode and dimensions must all match");
		const char *invalidDisplays[] = {
			"-xres 1920 -yres 1080 -renderer d3d11",
			"-fullscreen -xres 1920 -yres 1080 -renderer d3d11",
			"-win -renderer d3d11",
			"-win -xres 1920 -renderer d3d11",
			"-win -yres 1080 -renderer d3d11",
			"-win -xres 1280 -yres 1080 -renderer d3d11",
			"-win -xres 1920 -yres 720 -renderer d3d11",
			"-win -xres 1920junk -yres 1080 -renderer d3d11",
			"-win -xres 1920 -yres 1080",
			"-win -xres 1920 -yres 1080 -renderer",
			"-win -xres 1920 -yres 1080 -renderer dx8",
			"-renderer -win -xres 1920 -yres 1080 -renderer d3d11"
		};
		for (unsigned i = 0; i < ARRAY_SIZE(invalidDisplays); ++i)
		{
			const std::string command = std::string("game -runAnimatedMenuBenchmark -nologo ") + invalidDisplays[i];
			CheckRejectedBeforeGlobalData(command.c_str(), invalidDisplays[i]);
		}
		Check(SetEnvironmentVariableA("GGC_BENCHMARK_OFFSCREEN", "1") != 0, "enable offscreen menu");
#if RTS_ZEROHOUR
		Reset(menuCommand);
		Check(RunFullCommandLine(&exitCode) && rts::animated_menu::ProcessOptions().requested,
			"documented offscreen menu remains valid with an isolated profile");
#else
		CheckRejectedBeforeGlobalData(menuCommand, "Generals rejects the isolated offscreen menu");
#endif
		Check(SetEnvironmentVariableA("GGC_BENCHMARK_OFFSCREEN", NULL) != 0, "clear offscreen menu");
		const char *conflicts[] = { "-fullscreen", "-win", "-xres 1920", "-yres 1080", "-renderer d3d11",
			"-xres 1280", "-yres 720", "-renderer dx8", "-headless", "-quickstart", "-installedNet3Validation",
			"-installedLockstepV2Validation", "-rendererCaptureFrame" };
		for (unsigned i = 0; i < ARRAY_SIZE(conflicts); ++i)
		{
			const std::string before = std::string("game ") + conflicts[i] + " " + (menuCommand + strlen("game "));
			const std::string after = std::string(menuCommand) + " " + conflicts[i];
			CheckRejectedBeforeGlobalData(before.c_str(),
				"preceding menu conflict fails before GlobalData with a valid profile");
			CheckRejectedBeforeGlobalData(after.c_str(),
				"following menu conflict fails before GlobalData with a valid profile");
		}

		const bool haveAlias = CreateDirectoryA(alias.c_str(), NULL) != 0;
		Check(haveAlias, "create fresh menu fixture junction directory");
		if (haveAlias)
		{
			const bool linked = CreateTestJunction(alias.c_str(), root.c_str());
			Check(linked, "create menu fixture junction");
			if (linked)
			{
				Check(SetEnvironmentVariableA(profileVariable, redirected.c_str()) != 0,
					"set menu profile with junction parent");
				char profile[MAX_PATH];
				Check(rts::validation::ReadProcessLocalProfileRoot(profile, sizeof(profile)) ==
					rts::validation::PROCESS_LOCAL_PROFILE_ROOT_VALID,
					"the redirected leaf alone passes historical profile validation");
				CheckRejectedBeforeGlobalData(menuCommand,
					"junction ancestor fails before GlobalData despite a valid leaf");
#if RTS_ZEROHOUR
				Check(SetEnvironmentVariableA(battleProfileVariable, "mechanized_512") != 0, "set junction battle profile");
				CheckRejectedBeforeGlobalData(battleCommand,
					"named foreground battle junction ancestor fails before GlobalData");
				Check(SetEnvironmentVariableA(battleProfileVariable, NULL) != 0, "clear junction battle profile");
#endif
			}
			Check(RemoveDirectoryA(alias.c_str()) != 0, "remove menu fixture alias");
		}
		SetEnvironmentVariableA(profileVariable, NULL);
		Check(RemoveDirectoryA(leaf.c_str()) != 0, "remove menu fixture profile");
	}
	Check(RemoveDirectoryA(root.c_str()) != 0, "remove menu fixture directory");
}

static void TestBenchmarkStartupGuards()
{
	// Debug logging can parse startup arguments before WinMain checks the environment.
	// No benchmark token is needed to trigger these malformed process settings.
	const struct { const char *name; const char *value; } invalid[] = {
		{ "GGC_BENCHMARK_OFFSCREEN", "typo" },
		{ "GGC_BENCHMARK_OFFSCREEN", "" },
		{ "GGC_BENCHMARK_OFFSCREEN_CAPTURE", "1" },
		{ "GGC_BENCHMARK_OFFSCREEN_CAPTURE_LOGIC", "1" },
		{ "GGC_BENCHMARK_OFFSCREEN_CAPTURE_FRAME", "425" }
	};
	for (unsigned i = 0; i < ARRAY_SIZE(invalid); ++i)
	{
		Check(SetEnvironmentVariableA(invalid[i].name, invalid[i].value) != 0, "set invalid selection");
		CheckRejectedBeforeGlobalData("game", "malformed selection reached GlobalData");
		Check(SetEnvironmentVariableA(invalid[i].name, NULL) != 0, "clear invalid selection");
	}

	Int exitCode = 0;
	Check(SetEnvironmentVariableA("GGC_BENCHMARK_OFFSCREEN", "1") != 0,
		"enable the process-local offscreen parser guard");
	CheckRejectedBeforeGlobalData(
		"game -win -nologo -runAnimatedMenuBenchmark -renderer d3d11 -xres 1920 -yres 1080",
		"otherwise valid offscreen menu requires a profile before GlobalData");
	for (int pass = 0; pass < 2; ++pass)
	{
		Reset("game -nologo -runSkirmishAITestHardAI2v6 1733");
		Check(!RunPass(pass == 0, &exitCode) && exitCode == 2 &&
			!s_globalData.m_headless && s_globalData.m_playIntro && !s_scenario.multiInstanceCalls,
			"offscreen mode rejects the AI fixture before dispatch");
		Reset("game -win -nologo -runRenderedBattleBenchmark 1729");
		Check(!RunPass(pass == 0, &exitCode) && exitCode == 2 && s_globalData.m_playIntro,
			"offscreen battle requires explicit D3D11 and dimensions before dispatch");
#if RTS_ZEROHOUR
		Check(!s_globalData.m_commandLineData.hasRenderedBattleDiagnosticRequest(),
			"invalid offscreen request leaves the battle disarmed");
#endif
	}
	Check(SetEnvironmentVariableA("GGC_BENCHMARK_OFFSCREEN", NULL) != 0,
		"clear the process-local offscreen parser guard");
}

static void TestZeroHourLegacySaveReplayGuards()
{
#if RTS_ZEROHOUR
	Int exitCode = 0;
	// Replay is registered only in the production startup table. Exercise each
	// legacy guard through that real dispatch, not an invented init-table row.
	for (unsigned guard = 0; guard < 2; ++guard)
	{
		Reset("game -replay old.rep");
		if (guard == 0) s_skirmishAILegacySaveTestSeenAtStartup = TRUE;
		else s_legacySaveRequested = TRUE;
		Check(!RunPass(TRUE, &exitCode) && exitCode == 2,
			"actual replay dispatch rejects either legacy-save guard");
		Check(s_globalData.m_simulateReplays.empty() && s_globalData.m_playIntro &&
			s_scenario.multiInstanceCalls == 0 && s_scenario.skipPrimaryCalls == 0,
			"legacy replay rejection precedes replay/startup side effects");
	}
	Reset("game -runSkirmishAITestHardAI2v6 1733");
	s_legacySaveRequested = TRUE;
	Check(!RunPass(FALSE, &exitCode) && exitCode == 2,
		"actual hard AI request rejects an existing legacy-save request");
	Check(!s_globalData.m_commandLineData.hasSkirmishAITestHardAI2v6Request(),
		"legacy conflict never arms a hard AI request");
	Reset("game -replay old.rep");
	Check(RunFullCommandLine(&exitCode) && s_globalData.m_simulateReplays.size() == 1,
		"ordinary replay remains accepted after fixture dependency reset");
#endif
}

// -------------------------------------------------------------------------
// Recorder source-connected field round trip.

struct ReplaySlot
{
	ReplaySlot() : ip(0), human(FALSE) {}
	Int getIP() const { return ip; }
	Int ip;
	Bool human;
};

struct ReplayGameInfo
{
	ReplayGameInfo() : localIP(0), localIPSet(FALSE), slots(), slotList() {}
	void setCRCInterval(Int) {}
	Int getLocalIP() const { return localIP; }
	Int getLocalSlotNum() const
	{
		for (Int i = 0; i < 8; ++i)
			if (slots[i].human && slots[i].ip == localIP)
				return i;
		return -1;
	}
	ReplaySlot *getSlot(Int index) { return &slots[index]; }
	const ReplaySlot *getConstSlot(Int index) const { return &slots[index]; }
	void setLocalIP(Int value) { localIP = value; localIPSet = TRUE; }
	void reset() { localIP = 0; localIPSet = FALSE; }
	void enterGame() {}
	void startGame(Int) {}
	Int localIP;
	Bool localIPSet;
	ReplaySlot slots[8];
	AsciiString slotList;
};

// The extracted legacy writer names its LAN object `GameInfo`; this alias is
// only the dependency fixture for that unchanged source block.
typedef ReplayGameInfo GameInfo;

struct ReplayHeader
{
	ReplayHeader() : forPlayback(FALSE), localPlayerIndex(-99), gameOptions() {}
	Bool forPlayback;
	Int localPlayerIndex;
	AsciiString gameOptions;
};

static ReplayGameInfo *TheSkirmishGameInfo = 0;
static ReplayGameInfo *TheGameSpyGame = 0;
static Bool TheNetwork = FALSE;
static const Int MAX_SLOTS = 8;
static const Int REPLAY_CRC_INTERVAL = 30;

struct LANFixture
{
	ReplayGameInfo *GetMyGame() { return 0; }
};
static LANFixture *TheLAN = 0;

struct ReplayFile
{
	ReplayFile() : fields() {}
	std::vector<std::string> fields;
};

static ReplayFile s_replayFile;

static AsciiString GameInfoToAsciiString(const ReplayGameInfo *game)
{
	return game->slotList;
}

static Bool writeNativeReplayAsciiString(ReplayFile *file, const char *value)
{
	file->fields.push_back(value == 0 ? "" : value);
	return TRUE;
}

class RecorderLocalIndexSlice
{
public:
	RecorderLocalIndexSlice() : m_file(&s_replayFile), m_gameInfo(), m_originalGameMode(0) {}

	void logGameStart(AsciiString) {}

	void writeSkirmishHeader()
	{
		Bool nativeHeaderWriteOk = TRUE;
#include HARD_AI2V6_RECORDER_WRITER_SOURCE_INC
	}

	Bool failReplayHeaderRead()
	{
		return FALSE;
	}

	Bool decodeAndApplyLocalIndex(const char *serialized, Int *decoded)
	{
		ReplayHeader header;
		AsciiString playerIndex(serialized);
#include HARD_AI2V6_RECORDER_READER_PARSE_SOURCE_INC
		*decoded = header.localPlayerIndex;
		return TRUE;
	}

	void applyLocalIndex(ReplayHeader &header)
	{
#include HARD_AI2V6_RECORDER_READER_APPLY_SOURCE_INC
	}

	ReplayFile *m_file;
	ReplayGameInfo m_gameInfo;
	Int m_originalGameMode;
};

static void TestRecorderLocalIndexRoundTrip()
{
	ReplayGameInfo hardInfo;
	for (Int i = 0; i < 8; ++i)
	{
		hardInfo.slots[i].human = FALSE;
		hardInfo.slots[i].ip = 0;
	}
	hardInfo.slotList = AsciiString(
		"M=00;MC=ABCD;MS=1234;SD=1733;C=30;S=CH,0,100,0,0:CH,1,100,1,0:CH,2,100,2,1:CH,3,100,3,1:CH,4,100,4,1:CH,5,100,5,1:CH,6,100,6,1:CH,7,100,7,1:;");
	TheSkirmishGameInfo = &hardInfo;
	TheNetwork = FALSE;
	s_replayFile.fields.clear();
	RecorderLocalIndexSlice hard;
	hard.writeSkirmishHeader();
	const Bool hardWriterFieldsPresent = s_replayFile.fields.size() >= 2;
	Check(hardWriterFieldsPresent &&
		s_replayFile.fields[0] ==
			"M=00;MC=ABCD;MS=1234;SD=1733;C=30;S=CH,0,100,0,0:CH,1,100,1,0:CH,2,100,2,1:CH,3,100,3,1:CH,4,100,4,1:CH,5,100,5,1:CH,6,100,6,1:CH,7,100,7,1:;" &&
		s_replayFile.fields[1] == "-1",
		"all-AI skirmish writes localIndex -1");
	Int decoded = -99;
	Check(hard.decodeAndApplyLocalIndex("-1", &decoded) && decoded == -1,
		"all-AI localIndex -1 is accepted by actual reader parser");
	ReplayHeader hardHeader;
	hardHeader.localPlayerIndex = decoded;
	hard.applyLocalIndex(hardHeader);
	Check(!hard.m_gameInfo.localIPSet && hard.m_gameInfo.getLocalSlotNum() == -1,
		"all-AI replay remains without a GameInfo local slot");

	ReplayGameInfo humanInfo;
	humanInfo.slots[0].human = TRUE;
	humanInfo.slots[0].ip = 0;
	humanInfo.slotList = AsciiString(
		"M=00;MC=ABCD;MS=1234;SD=1733;C=30;S=HObserver,0,0,TF,0,0,0,0,0:CH,1,100,1,0:CH,2,100,2,1:CH,3,100,3,1:CH,4,100,4,1:CH,5,100,5,1:CH,6,100,6,1:CH,7,100,7,1:;");
	for (Int i = 1; i < 8; ++i)
	{
		humanInfo.slots[i].human = FALSE;
		humanInfo.slots[i].ip = 0;
	}
	TheSkirmishGameInfo = &humanInfo;
	s_replayFile.fields.clear();
	RecorderLocalIndexSlice human;
	human.writeSkirmishHeader();
	const Bool humanWriterFieldsPresent = s_replayFile.fields.size() >= 2;
	Check(humanWriterFieldsPresent && s_replayFile.fields[1] == "0",
		"human slot zero retains localIndex zero");
	decoded = -99;
	Check(human.decodeAndApplyLocalIndex("0", &decoded) && decoded == 0,
		"human localIndex zero is accepted by actual reader parser");
	ReplayHeader humanHeader;
	humanHeader.localPlayerIndex = decoded;
	human.m_gameInfo = humanInfo;
	human.applyLocalIndex(humanHeader);
	Check(human.m_gameInfo.localIPSet && human.m_gameInfo.getLocalSlotNum() == 0,
		"human replay restores GameInfo local slot zero");
}

static void TestMalformedLocalIndexRemainsRejected()
{
	RecorderLocalIndexSlice recorder;
	const char *invalid[] = { "", "-2", "8", "0tail", "tail0" };
	for (unsigned i = 0; i < ARRAY_SIZE(invalid); ++i)
	{
		Int decoded = -99;
		Check(!recorder.decodeAndApplyLocalIndex(invalid[i], &decoded),
			"actual reader rejects malformed/out-of-range local index");
	}
}

} // namespace hard_ai_2v6_fixture

int main(int argc, char **argv)
{
	if (argc != 3 || strcmp(argv[1], "--hard-ai-2v6-cli-recorder") != 0) return 2;
	// Exercise ordinary parser behavior even when the parent process opts into
	// rendered-battle test modes. These removals affect only this test process.
	const char *testOptIns[] = {
		"GGC_BENCHMARK_OFFSCREEN",
		"GGC_BENCHMARK_OFFSCREEN_CAPTURE",
		"GGC_BENCHMARK_OFFSCREEN_CAPTURE_LOGIC",
		"GGC_BENCHMARK_OFFSCREEN_CAPTURE_FRAME",
		"RTS_STAGE5_VALIDATION_PROFILE_ROOT",
		"RTS_RENDERED_BATTLE_PROFILE",
		"RTS_RENDERED_BATTLE_BACKGROUND_STARTUP",
		"RTS_RENDERED_BATTLE_VISUAL_CAPTURE",
		"RTS_RENDER_VISUAL_CAPTURE_SAMPLES"
	};
	for (unsigned i = 0; i < ARRAY_SIZE(testOptIns); ++i)
	{
		SetEnvironmentVariableA(testOptIns[i], NULL);
		bool enabled = false;
		if (!::rts::rendered_battle::ReadTestOptIn(testOptIns[i], &enabled) || enabled)
		{
			fprintf(stderr, "FAIL: could not clear process-local test opt-in %s\n", testOptIns[i]);
			return 1;
		}
	}

	using namespace hard_ai_2v6_fixture;
	TestHardFlagCapturesExactlyOnce();
	TestInvalidHardSeedsAreFatal();
	TestHardAndExistingModesAreMutuallyExclusive();
	TestExistingModesRemainInert();
	TestRenderedBattleActualDispatch();
	TestRenderedBattleBenchmarkActualDispatch();
	TestMenuProfileBoundary(argv[2]);
	TestBenchmarkStartupGuards();
	TestZeroHourLegacySaveReplayGuards();
	TestRecorderLocalIndexRoundTrip();
	TestMalformedLocalIndexRemainsRejected();
	if (s_failures != 0)
	{
		fprintf(stderr, "%u hard-ai-2v6 integration assertion(s) failed.\n", s_failures);
		return 1;
	}
	printf("Hard-ai-2v6 command-line/recorder integration assertions passed.\n");
	return 0;
}
