/*
**	Command & Conquer Generals Zero Hour(tm)
**	Copyright 2026 TheSuperHackers
**
**	This program is free software: you can redistribute it and/or modify
**	it under the terms of the GNU General Public License as published by
**	the Free Software Foundation, either version 3 of the License, or
**	(at your option) any later version.
*/

#include "GameNetwork/NetCommandValidation.h"
#include "GameNetwork/NetCommandWrapperList.h"
#include "GameNetwork/NetPacket.h"
#include "GameNetwork/NetPacketStructs.h"
#include "GameNetwork/NetCommandRef.h"
#include "GameNetwork/GameSpy/ThreadUtils.h"
#include "Common/FrameRateLimit.h"
#include "Common/GameMemory.h"
#include "Common/GlobalData.h"
#include "Common/SkirmishAITestRunner.h"
#include "Lib/RenderedBattleBenchmarkOptions.h"
#include "Common/PerformanceReceiptRuntime.h"
#include "Common/SkirmishAILegacySaveTest.h"
#include "Common/SkirmishAIReplayEpoch.h"
#include "Common/PathfindQueueReplayEpoch.h"
#include "GameClient/GameText.h"
#include "GameLogic/AIPathfind.h"
#include "GameLogic/FogMemory.h"
#include "Lib/SimulationPhaseGraphOwnerAdapter.h"
#include "XferCrcSnapshotTest.h"
#include "GameLogic/SkirmishAIDecision.h"
#include "GameLogic/SkirmishAIDefense.h"
#include "GameLogic/SkirmishAIRecovery.h"
#include "GameLogic/SkirmishAIStrategy.h"
#include "GameLogic/SkirmishAITunnelRoute.h"
#include "GameLogic/SkirmishAILiveness.h"
#include "Stage5AlliedCoordinationTests.h"
#if defined(_WIN64)
#include "GameClient/NativeClientLane.h"
#if defined(_M_X64) && !defined(_M_ARM64EC)
#include "Common/SparseMatchFinder.h"
#include "GameLogic/LogicPack.h"
#include "../../GameEngine/Source/GameLogic/System/UpdateStream.h"
#endif
#include "GameLogic/ImmutableSpatialQueryRuntime.h"
#include "Lib/CollisionCandidateKernel.h"
#include "Lib/ImmutableSpatialQueryRuntime.h"
#include "Lib/PhysicsIntegrationKernel.h"
#endif

#include "GameLogic/GameLogic.h"
#include "GameLogic/Module/RailedTransportDockUpdate.h"
#include "WW3D2/textureloader.h"
#include "W3DDevice/GameClient/NativeLightPrefix.h"

#include <limits.h>
#include <limits>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <mmsystem.h>

#if defined(_WIN64)
#include "AudioDevice/AudioAssetSource.h"
#include "AudioDevice/NullAudioManager.h"
#include "Common/ArchiveFileSystem.h"
#include "Common/ArtArchiveReadAhead.h"
#include "Common/ArchiveReadTrace.h"
#if defined(_WIN64) && RTS_ZEROHOUR && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC) && \
	(defined(_CPPRTTI) || defined(__cpp_rtti))
#include "W3DDevice/GameClient/W3DFileSystem.h"
#include "Win32Device/Common/Win32BIGFile.h"
#include "Win32Device/Common/Win32BIGFileSystem.h"
#include "Win32Device/Common/Win32LocalFileSystem.h"
#include "Lib/NativePerformance.h"
#endif
#include "Common/MapReaderWriterInfo.h"
#include "W3DDevice/GameClient/WorldHeightMap.h"
#include "Common/AudioAffect.h"
#include "Common/AudioEventInfo.h"
#include "Common/AudioSettings.h"
#include "Common/FileSystem.h"
#include "Common/GameDefines.h"
#include "Common/LocalFileSystem.h"
#include "Common/RandomValue.h"
#include "XAudio2AudioDevice/XAudio2AudioManager.h"
#endif


class Win32Mouse;
HINSTANCE ApplicationHInstance = nullptr;
HWND ApplicationHWnd = nullptr;
Win32Mouse *TheWin32Mouse = nullptr;
DWORD TheMessageTime = 0;
const Char *g_strFile = "data\\Generals.str";
const Char *g_csfFile = "data\\%s\\Generals.csf";
const char *gAppPrefix = "";
#if !defined(RTS_DEBUG)
ICoord2D TheMousePos = { 0, 0 };
#endif

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
	return 0;
}


static Int s_failures = 0;

#define CHECK(expression) Check((expression), #expression, __LINE__)

static void Check(Bool result, const char *expression, Int line)
{
	if (!result)
	{
		printf("FAIL line %d: %s\n", line, expression);
		++s_failures;
	}
}

#if defined(_WIN64)
#if defined(_M_X64) && !defined(_M_ARM64EC)
static void TestClientLogicDefaults(const char *mode)
{
	// One process per configuration, since each owner reads options once.
	const bool native = strcmp(mode, "native") == 0;
	const bool tool = strcmp(mode, "tool") == 0;
	const bool disabled = strcmp(mode, "disabled") == 0;
	const bool overrideOn = strcmp(mode, "override") == 0;
	const bool off = strcmp(mode, "off") == 0;
	const bool invalid = strcmp(mode, "invalid") == 0;
	CHECK(native || tool || disabled || overrideOn || off || invalid);
	const char *setting = overrideOn ? "1" : off ? "0" : invalid ? "10" : "";
	const char *names[] = {
		"RTS_LOGIC_ROWS", "RTS_LOGIC_PACK", "RTS_UPDATE_STREAM",
		"RTS_SPATIAL_STREAM", "RTS_SPATIAL_PACK", "RTS_CLIENT_LANE", "RTS_ARCHIVE_RESIDUAL"
	};
	for (const char *name : names) CHECK(_putenv_s(name, setting) == 0);
	CHECK(_putenv_s("RTS_ZH_OPTIMIZATIONS", disabled || overrideOn ? "0" : "") == 0);
	CHECK(_putenv_s("RTS_PRODUCER_CPU_PHASE_DIR", "") == 0);
	CHECK(!rts::performance::UseNativeDefaults());
	if (!tool) rts::performance::SelectZeroHourDefaults();
	CHECK(rts::performance::UseNativeDefaults() == (native || off || invalid));
	const bool expected = native || overrideOn;
	CHECK(rts::UseLogicRows() == expected);
	CHECK((zh_logic::pack() != nullptr) == expected);
	CHECK((zh_update::stream() != nullptr) == expected);
	CHECK(rts::performance::Enabled("RTS_SPATIAL_STREAM") == expected);
	CHECK(rts::performance::Enabled("RTS_SPATIAL_PACK") == expected);
	const bool residual = rts::performance::Enabled("RTS_ARCHIVE_RESIDUAL");
	CHECK(residual == expected);
	CHECK(rts::art_read_ahead::useResidualArt(rts::performance::UseNativeDefaults(), false, residual) == native);
	// Client hinting keeps both the title and owner gates under explicit overrides.
	CHECK(!rts::client_lane::Enabled());
	GameThreadOwnership::AttachCurrentThread();
	CHECK(rts::client_lane::Enabled() == native);
	GameThreadOwnership::DetachCurrentThread();
}
#endif

#if defined(RTS_ZH_LIGHT_PREFIX)
static void TestNativeLightPrefix()
{
	using Environment = rts::render::SceneLightEnvironment;
	using Result = Environment::Result;
	struct Probe : Environment {
		bool sameOutput(const Probe &other) const
		{
			if (LightCount != other.LightCount || memcmp(&ObjectCenter, &other.ObjectCenter, sizeof(Vector3)) ||
				memcmp(&OutputAmbient, &other.OutputAmbient, sizeof(Vector3))) return false;
			for (int i = 0; i < LightCount; ++i) {
				const auto &a = OutputLights[i], &b = other.OutputLights[i];
				if (memcmp(&a.Direction, &b.Direction, sizeof(Vector3)) ||
					memcmp(&a.Diffuse, &b.Diffuse, sizeof(Vector3))) return false;
			}
			return true;
		}
	};
	struct CallbackLight : LightClass {
		CallbackLight() : LightClass(DIRECTIONAL) {}
		mutable int calls = 0;
		LightClass **next = nullptr;
		LightClass *replacement = nullptr;
		void Validate_Transform() const override { ++calls; if (next) *next = replacement; }
	};
	struct Hook : RenderHookClass {
		bool Pre_Render(RenderObjClass *, RenderInfoClass &) override { return true; }
		void Post_Render(RenderObjClass *, RenderInfoClass &) override {}
	};
	const unsigned saved = _mm_getcsr();
	LightClass *first = NEW_REF(LightClass, (LightClass::DIRECTIONAL));
	LightClass *second = NEW_REF(LightClass, (LightClass::DIRECTIONAL));
	LightClass *dark = NEW_REF(LightClass, (LightClass::DIRECTIONAL));
	LightClass *point = NEW_REF(LightClass, (LightClass::POINT));
	CallbackLight *callback = NEW_REF(CallbackLight, ());
	first->Set_Ambient(Vector3(0, 0.25f, 0));
	second->Set_Ambient(Vector3(0, 0, 0.25f));
	first->Set_Diffuse(Vector3(1, 0, 0));
	second->Set_Diffuse(Vector3(0, 1, 0));
	dark->Set_Diffuse(Vector3(0, 0, 0));
	point->Set_Ambient(Vector3(0, 0, 0));
	point->Set_Position(Vector3(0, 0, 4));
	LightClass *lights[] = { first, second, dark, first };
	Environment::Prefix prefix;
	Vector3 center(0, 0, 0), ambient(0.25f, 0, 0);
	Matrix3D camera(true);
	unsigned mode = _MM_MASK_MASK;
	auto compare = [&](Result expected, int count = 3) {
		Probe actual, reference;
		actual.Reset(center, ambient);
		reference.Reset(center, ambient);
		_mm_setcsr(mode);
		const Result result = actual.addPrefix(prefix, lights, count);
		const unsigned status = _mm_getcsr();
		_mm_setcsr(mode);
		for (int i = 0; i < count; ++i) reference.Add_Light(*lights[i]);
		CHECK(_mm_getcsr() == status);
		CHECK(result == expected);
		CHECK(actual.Get_Light_Count() == reference.Get_Light_Count());
		CHECK(!memcmp(&actual.Get_Equivalent_Ambient(), &reference.Get_Equivalent_Ambient(), sizeof(Vector3)));
		for (int i = 0; i < actual.Get_Light_Count() && i < reference.Get_Light_Count(); ++i) {
			CHECK(!actual.isPointLight(i));
			CHECK(!memcmp(&actual.Get_Light_Direction(i), &reference.Get_Light_Direction(i), sizeof(Vector3)));
			CHECK(!memcmp(&actual.Get_Light_Diffuse(i), &reference.Get_Light_Diffuse(i), sizeof(Vector3)));
		}
		actual.Add_Light(*point);
		reference.Add_Light(*point);
		const bool pointFirst = actual.Get_Light_Count() && reference.Get_Light_Count() &&
			actual.isPointLight(0) && reference.isPointLight(0);
		CHECK(pointFirst);
		if (pointFirst) {
			CHECK(!memcmp(&actual.getPointCenter(0), &reference.getPointCenter(0), sizeof(Vector3)));
			CHECK(!memcmp(&actual.getPointAmbient(0), &reference.getPointAmbient(0), sizeof(Vector3)));
			CHECK(!memcmp(&actual.getPointDiffuse(0), &reference.getPointDiffuse(0), sizeof(Vector3)));
			CHECK(actual.getPointIrad(0) == reference.getPointIrad(0));
			CHECK(actual.getPointOrad(0) == reference.getPointOrad(0));
		}
		actual.Pre_Render_Update(camera);
		reference.Pre_Render_Update(camera);
		CHECK(actual.sameOutput(reference));
	};
	compare(Result::Evaluated);
	center.Set(4, 0, 4);
	camera.Rotate_X(1.0f, 0.0f);
	compare(Result::Hit); // New center and camera, same directional prefix.
	Vector3 signedZero(0, 1, 0);
	const unsigned sign = 0x80000000u;
	memcpy(&signedZero.X, &sign, sizeof(sign));
	second->Set_Diffuse(signedZero);
	compare(Result::Evaluated); // Numerically equal, different diffuse bits.
	compare(Result::Hit);
	lights[0] = second;
	lights[1] = first;
	compare(Result::Evaluated); // Equal contributions stay in source order.
	compare(Result::Hit);
	ambient.X = 0.5f;
	compare(Result::Evaluated);
	first->Set_Ambient(Vector3(0.25f, 0, 0));
	compare(Result::Evaluated);
	first->Set_Transform(camera);
	compare(Result::Evaluated);
	dark->Set_Diffuse(Vector3(0.5f, 0, 0));
	compare(Result::Evaluated);
	compare(Result::Evaluated, 4);
	compare(Result::Hit, 4); // Inserting the live point light evicts the weakest.
	mode |= _MM_ROUND_DOWN;
	compare(Result::Evaluated, 4);
	mode |= _MM_EXCEPT_INEXACT;
	compare(Result::Evaluated, 4);
	compare(Result::Hit, 4);
	mode = _MM_MASK_MASK;
	first->Set_Ambient(Vector3(1.0e-12f, 0, 0));
	compare(Result::Evaluated);
	compare(Result::Evaluated); // Adding the tiny ambient raises inexact each time.

	Environment env;
	env.Reset(center, ambient);
	CHECK(env.addPrefix(prefix, lights, 0) == Result::Declined);
	CHECK(env.addPrefix(prefix, lights, Environment::MAX_LIGHTS + 1) == Result::Declined);
	env.Set_Fill_Intensity(0.25f);
	CHECK(env.addPrefix(prefix, lights, 3) == Result::Declined);
	env.Set_Fill_Intensity(0);
	first->Set_Container(second);
	CHECK(env.addPrefix(prefix, lights, 3) == Result::Declined);
	first->Set_Container(nullptr);
	first->Set_Render_Hook(new Hook);
	CHECK(env.addPrefix(prefix, lights, 3) == Result::Declined);
	first->Set_Render_Hook(nullptr);
	_mm_setcsr(_MM_MASK_MASK & ~_MM_MASK_INVALID);
	const Result unmasked = env.addPrefix(prefix, lights, 3);
	_mm_setcsr(_MM_MASK_MASK);
	CHECK(unmasked == Result::Declined);
	lights[2] = point;
	CHECK(env.addPrefix(prefix, lights, 3) == Result::Declined);
	lights[1] = callback;
	lights[2] = dark;
	callback->next = &lights[2];
	callback->replacement = point;
	CHECK(env.addPrefix(prefix, lights, 3) == Result::Declined);
	CHECK(callback->calls == 0 && lights[2] == dark && !env.Get_Light_Count() && env.Get_Equivalent_Ambient() == ambient);
	for (int i = 0; i < 3; ++i) env.Add_Light(*lights[i]);
	CHECK(callback->calls == 1 && lights[2] == point && env.Get_Light_Count() == 3 && env.isPointLight(1));
	callback->Release_Ref();
	point->Release_Ref();
	dark->Release_Ref();
	second->Release_Ref();
	first->Release_Ref();
	_mm_setcsr(saved);
}
#endif

static void TestClientShroudSweep()
{
	using namespace rts::client_lane;
	struct Manager {
		bool updated = true;
		bool getUpdatedSinceLastReset() const { return updated; }
	} manager;
	struct Data {
		ObjectShroudStatus entries[MAX_PLAYER_COUNT] = {};
		bool ghost = true;
		bool getGhostObject() const { return ghost; }
	} original, replacement;
	struct ObjectStub {
		mutable Data *current;
		mutable Data *replaceOnRefresh = nullptr;
		bool alwaysVisible = false;
		mutable int calls = 0;
		const Data *friend_getConstPartitionData() const { return current; }
		ObjectShroudStatus getShroudedStatus(int index) const
		{
			calls = calls * 10 + index + 1;
			if (replaceOnRefresh) {
				current = replaceOnRefresh;
				replaceOnRefresh = nullptr;
			}
			return alwaysVisible || !current ? OBJECTSHROUD_CLEAR : current->entries[index];
		}
	} object{&original};
	ShroudCounts stats;
	const int remote[] = {1, 2, 3};
	auto read = [&](const Data *data, int index) {
		return CurrentShroud(data ? data->entries : nullptr, index, &manager);
	};
	original.entries[0] = OBJECTSHROUD_CLEAR;
	original.entries[1] = OBJECTSHROUD_PARTIAL_CLEAR;
	original.entries[2] = OBJECTSHROUD_FOGGED;
	original.entries[3] = OBJECTSHROUD_SHROUDED;
	CHECK(read(nullptr, 0) == OBJECTSHROUD_INVALID);
	CHECK(CurrentShroud<Manager>(original.entries, 0, nullptr) == OBJECTSHROUD_INVALID);
	CHECK(read(&original, -1) == OBJECTSHROUD_INVALID);
	CHECK(read(&original, MAX_PLAYER_COUNT) == OBJECTSHROUD_INVALID);
	CHECK(SweepShroud(object, 0, remote, 3, read, &stats) == OBJECTSHROUD_CLEAR);
	CHECK(!object.calls && stats.localClear == 1 && stats.remoteKnown == 3);
	// Overlays query just the current spectator. A non-clear result
	// still needs the template check even if a prior viewer saw CLEAR.
	const ObjectStub &viewer = object;
	CHECK(SweepShroud(viewer, 0, nullptr, 0, read, nullptr) == OBJECTSHROUD_CLEAR);
	CHECK(!object.calls);
	CHECK(SweepShroud(viewer, 1, nullptr, 0, read, nullptr) == OBJECTSHROUD_PARTIAL_CLEAR);
	CHECK(object.calls == 2);
	object.calls = 0;
	// A reset must revisit every player even if cache bytes still look valid.
	manager.updated = false;
	SweepShroud(object, 0, remote, 3, read, nullptr);
	CHECK(object.calls == 2341);
	object.calls = 0;
	SweepShroud(viewer, 0, nullptr, 0, read, nullptr);
	CHECK(object.calls == 1);
	manager.updated = true;
	// Refreshing player 1 swaps in a new partition, which must itself
	// refresh player 2. Its missing ghost does not truncate the old loop.
	original.entries[1] = OBJECTSHROUD_INVALID;
	replacement.entries[0] = OBJECTSHROUD_FOGGED;
	replacement.entries[2] = OBJECTSHROUD_INVALID_BUT_PREVIOUS_VALID;
	replacement.entries[3] = OBJECTSHROUD_CLEAR;
	replacement.ghost = false;
	object.replaceOnRefresh = &replacement;
	object.calls = 0;
	CHECK(SweepShroud(object, 0, remote, 3, read, &stats) == OBJECTSHROUD_FOGGED);
	CHECK(object.calls == 231 && stats.remoteRefresh == 2 && stats.remoteKnown == 4);
	object.calls = 0;
	object.alwaysVisible = true;
	CHECK(SweepShroud(object, 0, remote, 3, read, nullptr) == OBJECTSHROUD_CLEAR);
	CHECK(object.calls == 1);
	object.current = nullptr;
	object.calls = 0;
	CHECK(SweepShroud(object, 0, nullptr, 0, read, nullptr) == OBJECTSHROUD_CLEAR);
	CHECK(object.calls == 1);
}

static void TestNativeClientLane()
{
	using namespace rts::client_lane;
	TestClientShroudSweep();
	const bool title = rts::performance::UseNativeDefaults();
	const char *setting = std::getenv("RTS_CLIENT_LANE");
	CHECK(!GameThreadOwnership::IsAttached());
	rts::performance::UseNativeDefaults() = true;
	CHECK(!Enabled());
	GameThreadOwnership::AttachCurrentThread();
	rts::performance::UseNativeDefaults() = false;
	CHECK(!Enabled());
	rts::performance::UseNativeDefaults() = true;
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	CHECK(Enabled() == (!setting || !strcmp(setting, "1")));
	rts::performance::UseNativeDefaults() = false;
	CHECK(!Enabled());
#else
	CHECK(!Enabled());
#endif
	GameThreadOwnership::DetachCurrentThread();
	rts::performance::UseNativeDefaults() = title;

	struct Node
	{
		int tag;
		Node *next;
		Node *getNextDrawable() const { CHECK(tag > 0); return next; }
	};
	struct Hints
	{
		int linksSeen = 0, storageSeen = 0, targetsSeen = 0;
		void links(const Node &node, bool detailed)
		{
			CHECK(node.tag > 0);
			linksSeen = linksSeen * 10 + (detailed ? node.tag : -node.tag);
		}
		void storage(const Node &node) { CHECK(node.tag > 0); storageSeen = storageSeen * 10 + node.tag; }
		void targets(const Node &node) { CHECK(node.tag > 0); targetsSeen = targetsSeen * 10 + node.tag; }
	};
	Node e{5, nullptr}, d{4, &e}, c{3, &d}, b{2, &c}, a{1, &b}, inserted{6, &e};
	Hints outer, nested;
	int visited = 0;
	for (Node *draw = &a; draw; ) {
		Node *next = draw->getNextDrawable();
		Ahead(next, outer, true);
		visited = visited * 10 + draw->tag;
		if (draw == &a) {
			// A nested out-of-region visit warms only list fields.
			Ahead(next, nested, false);
			CHECK(nested.linksSeen == -4 && !nested.storageSeen && !nested.targetsSeen);
			// The callback expires the current item, removes both
			// lookahead nodes, and inserts another after the saved next.
			a.tag = c.tag = d.tag = 0;
			b.next = &inserted;
		} else if (draw == &b) {
			// The final target changes after its storage hint.
			e.tag = 7;
		}
		draw = next;
	}
	CHECK(visited == 1267);
	CHECK(outer.linksSeen == 4 && outer.storageSeen == 35 && outer.targetsSeen == 267);
}

static void TestResidualArt()
{
	using namespace rts::art_read_ahead;
	bool seen[Effects] = {};
	for (Pack pack : ResidualOrder)
	{
		CHECK(pack < Effects && !seen[pack]);
		if (pack < Effects) seen[pack] = true;
	}
	CHECK(ResidualPackCount == Effects && ResidualOrder[0] == Textures);
	const unsigned page = SpanPageBytes, length = 12 * page + 9;
	SpanMap ordinary, extra;
	ReadPlan base, tail;
	base.spans = &ordinary;
	tail.spans = &extra;
	base.hint(Combat, 2 * page, 1);
	const SpanMap original = ordinary;
	CHECK(!tail.prepareResidual(base, length, true, page, 1, MaxResidualBytes).bytes);
	ResidualArt hints;
	base.residual = &hints;
	hints.pack = Models;
	base.hint("abtest_ab.w3d", 4 * page - 1, 2); // two cold pages
	base.hint("nbtest_ab.w3d", 2 * page - 1, 2); // overlaps the original
	base.hint("ubtest_ab.w3d", page, 1);         // duplicate page
	base.hint("abshort_ab.w3d", length - 1, 2); // truncated member
	hints.hint("abtest_d.w3d", 0, 1);
	hints.hint("cbtest_ab.w3d", 0, 1);
	hints.hint("zhca_aitest.tga", 0, 1);
	hints.hint("abtest_ab.w3d", 0, page + 1);
	hints.hint("abtest_ab.w3d", ~0u, 1);
	hints.hint("abtest_ab.w3d", 0, 0);
	CHECK(hints.count == 4);
	CHECK(!base.prepareResidual(base, length, true, page, 1, MaxResidualBytes).bytes);
	CHECK(!tail.prepareResidual(base, length, true, MaxSpanBytes, 1, MaxResidualBytes).bytes);
	CHECK(!tail.prepareResidual(base, length, true, page, MaxSpanRuns, MaxResidualBytes).bytes);
	CHECK(!tail.prepareResidual(base, length, true, page, 1, 0).bytes);
	// Give the cheaper member priority, even when it occurs later in
	// the directory. Never strand half the other member in the plan.
	CHECK(tail.prepareResidual(base, length, true, MaxSpanBytes - 2 * page, 1, MaxResidualBytes).bytes == page);
	CHECK(extra.pages[1] && !extra.pages[2] && !extra.pages[3] && !extra.pages[4]);
	CHECK(tail.prepareResidual(base, length, true, page, MaxSpanRuns - 1, MaxResidualBytes).bytes == page);
	const SpanEstimate full = tail.prepareResidual(base, length, true, page, MaxSpanRuns - 2, 3 * page);
	CHECK(full.bytes == 3 * page && full.runs == 2 && full.requests == 2);
	CHECK(extra.pages[1] && !extra.pages[2] && extra.pages[3] && extra.pages[4]);
	CHECK(!memcmp(ordinary.pages, original.pages, sizeof(ordinary.pages)));
	unsigned completed = page;
	CHECK(tail.readRange(Initial, Initial, true, length, completed,
		[&] { return completed > page; }, [&](unsigned offset, unsigned bytes) {
			CHECK(offset == page && bytes == page);
			return bytes;
		}));
	CHECK(completed == 2 * page);
	completed = page;
	CHECK(!tail.readRange(Initial, Initial, true, length, completed,
		[] { return false; }, [](unsigned, unsigned bytes) { return bytes - 1; }));
	CHECK(completed == page);

	// Reuse the same scratch plan for a different pack. Filling the gap
	// between two runs releases a run for the short final page.
	hints = {};
	hints.pack = ExpansionTextures;
	base.hint("zhca_aitest.tga", 5 * page, 1);
	base.hint("zhca_nvtest.dds", 7 * page, 1);
	base.hint("zhca_uitest.tga", 6 * page, 1);
	base.hint("zhca_avtest.tga", length - 1, 1);
	base.hint("zhca_abtest.tga", page, 1);
	base.hint("zhca_aitest.w3d", page, 1);
	base.hint("nbtest_ab.w3d", page, 1);
	CHECK(hints.count == 4);
	const SpanEstimate icons = tail.prepareResidual(base, length, false, page, MaxSpanRuns - 2, 3 * page + 9);
	CHECK(icons.bytes == 3 * page + 9 && icons.runs == 2 && icons.requests == 2);
	CHECK(!extra.pages[1] && extra.pages[5] && extra.pages[6] && extra.pages[7] && extra.pages[12]);
	CHECK(!memcmp(ordinary.pages, original.pages, sizeof(ordinary.pages)));

	// A later hint makes an earlier pair affordable on the second pass.
	hints = {};
	hints.pack = Textures;
	base.hint("zhca_aitest.tga", 4 * page - 1, 2);
	base.hint("zhca_nvtest.dds", 4 * page, 1);
	CHECK(tail.prepareResidual(base, length, true, page, MaxSpanRuns - 1, 2 * page).bytes == 2 * page);
	CHECK(extra.pages[3] && extra.pages[4] && !extra.pages[5]);
}

static void TestReactionSpans()
{
	using namespace rts::art_read_ahead;
	CHECK(useReactionOrder(true, false, "1"));
	CHECK(!useReactionOrder(false, false, "1") && !useReactionOrder(true, true, "1"));
	CHECK(!useReactionOrder(true, false, nullptr) && !useReactionOrder(true, false, ""));
	CHECK(!useReactionOrder(true, false, "0") && !useReactionOrder(true, false, "10"));
	CHECK(reactionSound("aurban.wav") && reactionSound("awwind.wav") && reactionSound("building.wav"));
	CHECK(!reactionSound("amrain.wav") && !reactionSound("au.wav.bak") && !reactionSound(nullptr));
	CHECK(selectSpanVisits(false, false, 0, 0, 0, false, true) == SpanVisits);
	CHECK(selectSpanVisits(false, false, 0, 0, 0, true, true) == ReactionSpanVisits);
	unsigned ordinary = 0;
	for (const SpanVisit visit : ReactionSpanVisits)
	{
		if (visit.part == SpanPart::ReactionTail)
		{
			CHECK(visit.pack == Effects && ordinary < ActionSpanVisitCount &&
				ActionSpanVisits[ordinary].pack == Textures);
			continue;
		}
		if (ordinary >= ActionSpanVisitCount) { CHECK(false); return; }
		const SpanVisit prior = ActionSpanVisits[ordinary++];
		CHECK(visit.pack == prior.pack && visit.part == (prior.pack == Effects &&
			prior.part == SpanPart::AmbientPrefix ? SpanPart::EarlierAmbient : prior.part));
	}
	CHECK(ordinary == ActionSpanVisitCount);

	constexpr unsigned page = SpanPageBytes, lead = 3 * page;
	constexpr unsigned end = lead + 11 * MiB + page, other = end + MiB + page;
	const auto keepGoing = [] { return false; };
	SpanMap pages;
	ReadPlan plan;
	plan.spans = &pages;
	plan.hintSound("awwind.wav", lead, page, false, true);
	plan.prioritizeReactions = true;
	plan.hintSound("aurban.wav", 0, page, true, true);
	plan.hintSound("bhouse.wav", 0, 0, false, true);
	plan.hintSound("awbad.wav", MaxPackBytes - 1, 2, false, true);
	CHECK(pages.firstReaction == SpanMap::Capacity);
	// A building beyond the gap belongs to OtherEffects, never to the prefix.
	plan.hintSound("bhouse.wav", other, page, false, true);
	CHECK(pages.firstReaction == other / page);
	unsigned completed = 0;
	CHECK(plan.readRange(Initial, Initial, true, other + page, completed, keepGoing,
		[](unsigned, unsigned) { return 0u; }, SpanPart::ReactionTail));
	CHECK(!completed);

	// Overlapping, unsorted hints. Both runs start off the scratch boundary.
	plan.hintSound("vtruck.wav", other + 6 * MiB - 1, 2, false, true);
	plan.hintSound("gblast.wav", other, 10 * MiB + 17, false, true);
	plan.hintSound("bhouse.wav", lead + 10 * MiB, MiB + page, false, true);
	plan.hintSound("awwind.wav", lead + 8 * MiB, 2 * MiB, false, true);
	CHECK(pages.firstReaction == (lead + 8 * MiB) / page);
	plan.hintSound("aurban.wav", lead + 5 * MiB + page - 1, 3 * MiB, false, true);
	plan.hintSound("amrain.wav", lead, 6 * MiB, false, true);
	CHECK(pages.firstReaction == (lead + 5 * MiB) / page);
	const SpanMap base = pages;
	for (unsigned mode = 0; mode < 8; ++mode)
	{
		const bool burst = (mode & 1) != 0, shortened = (mode & 2) != 0, scattered = (mode & 4) != 0;
		pages = base;
		if (scattered) plan.hintSound("awlate.wav", other, page, false, true);
		const unsigned length = shortened ? lead + 6 * MiB + 17 : other + 10 * MiB + 17;
		const unsigned cut = lead + (burst ? 4 : 5) * MiB;
		const unsigned vehicle = other + (burst ? 4 : 5) * MiB;
		const SpanEstimate full = plan.estimateSpans(length, burst);
		CHECK(full.runs == (shortened ? 1u : 2u));
		unsigned expected[SpanMap::Capacity] = {}, original = 0;
		CHECK(plan.readRange(Initial, Initial, burst, length, original, keepGoing,
			[&](unsigned offset, unsigned bytes) {
				expected[offset / page] = bytes;
				return bytes;
			}));
		unsigned calls = 0;
		completed = 0;
		for (const SpanVisit visit : ReactionSpanVisits)
		{
			if (visit.pack != Effects) continue;
			const unsigned before = completed;
			CHECK(plan.readRange(Initial, Initial, burst, length, completed, keepGoing,
				[&](unsigned offset, unsigned bytes) {
					CHECK(expected[offset / page] == bytes);
					expected[offset / page] = 0;
					if (visit.part == SpanPart::ReactionTail && completed == before) CHECK(offset == cut);
					++calls;
					return bytes;
				}, visit.part));
			if (visit.part == SpanPart::ReactionTail)
				CHECK(completed - before == (shortened ? length - cut :
					end - cut + (scattered ? vehicle - other : 0)));
			if (visit.part == SpanPart::EarlierAmbient) CHECK(completed - before == cut - lead);
		}
		CHECK(completed == original && original == full.bytes && calls == full.requests);

		// One request left on entering the promoted visit. Later visits
		// must not restart the reader after the shared deadline expires.
		completed = calls = 0;
		for (const SpanVisit visit : ReactionSpanVisits)
			if (visit.pack == Effects && visit.part != SpanPart::VehicleTail)
				CHECK(plan.readRange(Initial, Initial, burst, length, completed,
					[&] { return !remainingMilliseconds(MaxMilliseconds - 1 + calls); },
					[&](unsigned offset, unsigned bytes) {
						CHECK(visit.part == SpanPart::ReactionTail && offset == cut);
						++calls;
						return bytes;
					}, visit.part));
		const unsigned limit = burst ? BurstBytes : ChunkBytes;
		CHECK(calls == 1 && completed == (length - cut < limit ? length - cut : limit));
	}
}

static void TestAmbienceSpans()
{
	using namespace rts::art_read_ahead;
	CHECK(useAmbienceOrder(true, false, false, "1"));
	CHECK(!useAmbienceOrder(false, false, false, "1") && !useAmbienceOrder(true, true, false, "1"));
	CHECK(!useAmbienceOrder(true, false, useReactionOrder(true, false, "1"), "1"));
	CHECK(!useAmbienceOrder(true, false, false, nullptr) && !useAmbienceOrder(true, false, false, ""));
	CHECK(!useAmbienceOrder(true, false, false, "0") && !useAmbienceOrder(true, false, false, "11"));
	CHECK(SpanMap::ambienceFamily("ajtest.wav") == SpanMap::Outdoor);
	CHECK(SpanMap::ambienceFamily("amtest.wav") == SpanMap::Outdoor);
	CHECK(SpanMap::ambienceFamily("autest.wav") == SpanMap::UrbanWeatherBuildings);
	CHECK(SpanMap::ambienceFamily("awtest.wav") == SpanMap::UrbanWeatherBuildings);
	CHECK(SpanMap::ambienceFamily("btest.wav") == SpanMap::UrbanWeatherBuildings);
	CHECK(!SpanMap::ambienceFamily("ajtest.wav.bak") && !SpanMap::ambienceFamily("a"));
	CHECK(!SpanMap::ambienceFamily("adtest.wav") && !SpanMap::ambienceFamily(nullptr));

	const auto keepGoing = [] { return false; };
	constexpr unsigned page = SpanPageBytes, lead = 3 * page;
	for (unsigned mode = 0; mode < 12; ++mode)
	{
		const bool burst = (mode & 1) != 0;
		const unsigned layout = mode / 2;
		const unsigned limit = burst ? BurstBytes : ChunkBytes;
		const unsigned end = lead + 13 * limit + page, other = end + 2 * page;
		const unsigned length = layout == 1 ? end - page + 17 : other + 3 * limit + 19;
		SpanMap pages;
		ReadPlan plan;
		plan.spans = &pages;
		plan.prioritizeAmbience = true;
		plan.hintSound("ajtest.wav", 0, page, true, true);
		plan.hintSound("amtest.wav", 0, 0, false, true);
		plan.hintSound("awtest.wav", MaxPackBytes - 1, 2, false, true);
		CHECK(!pages.pages[0] && !pages.pages[SpanMap::Capacity - 1]);

		// Unsorted hints crossing request boundaries. The broad ordinary
		// hint must preserve each earlier family mark on overlapping pages.
		if (layout < 4)
		{
			plan.hintSound("btest.wav", end - page, page, false, true);
			plan.hintSound("awtest.wav", lead + 11 * limit, 2 * limit, false, true);
			plan.hintSound("autest.wav", lead + 6 * limit, 5 * limit, false, true);
		}
		if (layout == 5) plan.hintSound("awtest.wav", lead + 3 * limit, page, false, true);
		if (layout != 2) plan.hintSound("ajtest.wav", lead + 3 * limit - 1, 2 * limit, false, true);
		plan.hintSound("adtest.wav", lead, end - lead, false, true);
		plan.hintSound("gtest.wav", other, 3 * limit + 19, false, true);
		plan.hintSound("vtest.wav", other + limit + 1, 1, false, true);
		if (layout == 3) plan.hintSound("amtest.wav", other, 1, false, true);

		const SpanEstimate full = plan.estimateSpans(length, burst);
		ReadPlan ordinary = plan;
		ordinary.prioritizeAmbience = false;
		unsigned completed = 0, original = 0, calls = 0;
		for (const SpanVisit visit : ActionSpanVisits)
		{
			if (visit.pack != Effects) continue;
			struct Request { unsigned offset, bytes; };
			Request expected[20] = {};
			unsigned count = 0, seen = 0;
			CHECK(ordinary.readRange(Initial, Initial, burst, length, original, keepGoing,
				[&](unsigned offset, unsigned bytes) {
					if (count < 20) expected[count++] = {offset, bytes};
					else CHECK(false);
					return bytes;
				}, visit.part));
			// Missing or overlapping families and scattered pages retain physical order.
			const bool mixed = layout < 2 && visit.part == SpanPart::AmbientPrefix;
			constexpr unsigned order[] = {2, 3, 8, 9, 10, 11, 12, 13, 0, 1, 4, 5, 6, 7};
			if (mixed) CHECK(count == 14);
			CHECK(plan.readRange(Initial, Initial, burst, length, completed, keepGoing,
				[&](unsigned offset, unsigned bytes) {
					const unsigned index = mixed && seen < 14 ? order[seen] : seen;
					CHECK(index < count && expected[index].offset == offset && expected[index].bytes == bytes);
					++seen;
					++calls;
					return bytes;
				}, visit.part));
			CHECK(seen == count && completed == original);
		}
		CHECK(completed == full.bytes && calls == full.requests);
		if (layout >= 2) continue;

		// Stop between neighborhoods, then simulate a failed first read
		// in the second one. Neither case may restart in a later range.
		for (unsigned fail = 0; fail < 2; ++fail)
		{
			unsigned checks = 0;
			calls = completed = 0;
			const bool ok = plan.readRange(Initial, Initial, burst, length, completed,
				[&] { return ++checks == 3 && !fail; },
				[&](unsigned, unsigned bytes) { return ++calls == 3 ? bytes - 1 : bytes; },
				SpanPart::AmbientPrefix);
			CHECK(ok == !fail && checks == 3 && calls == 2 + fail && completed == 2 * limit);
		}
	}
}

static void TestArtArchiveSpans()
{
	using namespace rts::art_read_ahead;
	bool seen[PackCount] = {};
	for (unsigned pack : SpanOrder)
	{
		CHECK(pack < PackCount && !seen[pack]);
		if (pack < PackCount) seen[pack] = true;
	}
	CHECK(SpanOrder[0] == TreeTextures && SpanOrder[1] == OpeningTracks);
	{
		CHECK(stockShell(true, false, "maps\\shellmapmd\\shellmapmd.map"));
		CHECK(!stockShell(false, false, "Maps\\ShellMapMD\\ShellMapMD.map"));
		CHECK(!stockShell(true, true, "Maps\\ShellMapMD\\ShellMapMD.map"));
		CHECK(!stockShell(true, false, "User\\Maps\\ShellMapMD\\ShellMapMD.map"));
		CHECK(!stockShell(true, false, nullptr));
		CHECK(!stockShell(true, false, "Maps\\ShellMapMD\\ShellMapMD.map", true));
		CHECK(stockShell(true, false, "Maps\\ShellMapMD\\ShellMapMD.map", false));
		CHECK(!shellArt(Models, "ntwall.dds") && !shellArt(ExpansionModels, "nbwall.w3d"));
		CHECK(!shellArt(Textures, "c") && !shellArt(Textures, nullptr));
		CHECK(shellArt(Models, "cbnhotel01.w3d") && shellArt(Models, "nbwall.w3d"));
		CHECK(shellArt(Textures, "ntmetal01.dds") && shellArt(Textures, "atwall_d.dds"));
		CHECK(ShellSpanVisits[2].pack == Textures && ShellSpanVisits[3].pack == Models);
		for (const auto &wanted : ActionSpanVisits)
		{
			unsigned count = 0;
			for (const auto &actual : ShellSpanVisits)
				if (actual.pack == wanted.pack && actual.part == wanted.part) ++count;
			CHECK(count == 1);
		}
		SpanMap shellPages;
		ReadPlan shell;
		shell.spans = &shellPages;
		shell.shellPack = Textures;
		shell.hint("cbnhotel01.dds", SpanPageBytes - 1, 3);
		shell.hint("ntwall.dds", 2 * SpanPageBytes, 1);
		shell.hint("nvtruck.dds", 3 * SpanPageBytes, 1);
		CHECK(shell.estimateSpans(4 * SpanPageBytes, true).bytes == 4 * SpanPageBytes);
		shell.shellPack = Effects;
		shell.hintSound("awwind.wav", 4 * SpanPageBytes, 1, false, true);
		shell.hintSound("amarsh.wav", 5 * SpanPageBytes, 1, false, true);
		shell.hintSound("vtruck.wav", 6 * SpanPageBytes, 1, false, true);
		CHECK(shellPages.pages[4] && !shellPages.pages[5] && shellPages.pages[6]);
		shell.coverSounds = true;
		shell.hintSound("amarsh.wav", 5 * SpanPageBytes, 1, false, true);
		shell.hintSound("itnkbaa.wav", 7 * SpanPageBytes, 1, true, true, true);
		shell.hintSound("itnkb", 8 * SpanPageBytes, 1, true, true, true);
		shell.hintSound("itnkbaa.wav", 9 * SpanPageBytes, 1, true, true, false);
		shell.hintSound("vtnkbaa.wav", 10 * SpanPageBytes, 1, true, true, true);
		CHECK(shellPages.pages[5] && shellPages.pages[7] && !shellPages.pages[8] &&
			!shellPages.pages[9] && !shellPages.pages[10]);
		SpanEstimate tail{64 * MiB, 16, 1};
		CHECK(!tail.fits(MaxSpanBytes, 0) && tail.fits(MaxSpanBytes, MaxSpanRuns - 1, true));
		CHECK(!tail.fits(MaxSpanBytes + 1, 0, true) && !tail.fits(0, MaxSpanRuns, true));
		CHECK(spanInitialBudget(9500, MaxShellSpanBytes - 1, 1, MaxShellSpanBytes, true, true));
		CHECK(!spanInitialBudget(9500, MaxShellSpanBytes - 1, 1, MaxShellSpanBytes, true));
		CHECK(!spanInitialBudget(10000, MaxSpanBytes, 1, MaxShellSpanBytes, true, true));
	}
	{
		StockPacks packs;
		for (unsigned i = 0; i < PackCount; ++i)
		{
			if (i == OpeningTracks) continue;
			CHECK(!packs.complete(false));
			packs.visit(static_cast<Pack>(i), true);
		}
		CHECK(packs.complete(false) && !packs.complete(true));
		packs.visit(PackCount, false);
		StockPacks unsupported = packs;
		unsupported.visit(OpeningTracks, false);
		CHECK(!unsupported.complete(true));
		packs.visit(OpeningTracks, true);
		CHECK(packs.complete(true));
		packs.visit(Models, true);
		CHECK(!packs.complete(false) && !packs.complete(true));
		for (unsigned mode = 0; mode < 64; ++mode)
			CHECK(preferStockSpans(mode & 1, mode & 2, mode & 4, mode & 8, mode & 16, mode & 32)
				== (mode == (1 + 2 + 32)));
		for (unsigned mode = 0; mode < 8; ++mode)
			CHECK(useResidualArt(mode & 1, mode & 2, mode & 4) == (mode == (1 + 4)));
	}
	// A bounded sparse read can stay at ordinary priority past the
	// short bulk opening, but cannot cross its own byte or time limits.
	CHECK(spanInitialBudget(InitialMilliseconds - 1, 0, BurstBytes, MaxSpanBytes, false));
	CHECK(!spanInitialBudget(InitialMilliseconds, 0, BurstBytes, MaxSpanBytes, false));
	CHECK(!spanInitialBudget(0, InitialBytes, 1, MaxSpanBytes, false));
	CHECK(spanInitialBudget(SpanInitialMilliseconds - 1, MaxSpanBytes - BurstBytes,
		BurstBytes, MaxSpanBytes, true));
	CHECK(!spanInitialBudget(SpanInitialMilliseconds, 0, 1, MaxSpanBytes, true));
	CHECK(!spanInitialBudget(~0ULL, 0, 1, MaxSpanBytes, true));
	CHECK(!spanInitialBudget(0, MiB - 1, 2, MiB, true));
	CHECK(!spanInitialBudget(0, MiB, 1, MiB, true));
	CHECK(!spanInitialBudget(0, ~0u, 1, MiB, true));
	CHECK(!spanInitialBudget(InitialMilliseconds, 0, MiB, MaxSpanBytes + 1, true));
	CHECK(!spanInitialBudget(InitialMilliseconds, 0, MiB, 0, true));

	// A cold estimate alone cannot enable the pilot. Forced order also
	// works without opening tracks or with a cached opening sample.
	CHECK(selectSpanVisits(false, false, 8000, MiB, MaxSpanBytes) == SpanVisits);
	CHECK(selectSpanVisits(true, false, 0, 0, MaxSpanBytes) == CombatSpanVisits);
	CHECK(selectSpanVisits(true, true, 1, MiB, MaxSpanBytes) == CombatSpanVisits);
	CHECK(selectSpanVisits(false, true, 1000, 16 * MiB, MaxSpanBytes) == SpanVisits);
	CHECK(selectSpanVisits(false, true, 1001, 16 * MiB, MaxSpanBytes) == CombatSpanVisits);
	CHECK(selectSpanVisits(false, true, 8000, MiB - 1, MaxSpanBytes) == SpanVisits);
	CHECK(selectSpanVisits(false, true, 8000, MiB, ~0u) == SpanVisits);
	CHECK(selectSpanVisits(false, true, ~0ULL, MiB, MaxSpanBytes) == SpanVisits);
	CHECK(selectSpanVisits(false, true, MaxMilliseconds, MiB, MaxSpanBytes) == SpanVisits);
	CHECK(selectSpanVisits(false, true, 8000, MaxSpanBytes, MiB) == SpanVisits);

	constexpr unsigned page = SpanPageBytes;
	SpanMap pages;
	ReadPlan plan;
	CHECK(!plan.estimateSpans(MaxPackBytes, true).bytes);
	plan.spans = &pages;
	plan.hintSound("ambient.wav", page - 1, 2, false, true, true);
	plan.hintSound("vabcdia.wav", page, 4, true, true, true);
	// Leave page two cold, including non-combat localized responses.
	plan.hintSound("vabcsea.wav", 2 * page, 1, true, true, true);
	plan.hint("nbfactory.dds", 2 * page, 1, true);
	plan.hint("pmprop.w3d", 3 * page, 1, true);
	plan.hint("ptpine.w3d", 4 * page, 1, true);
	plan.hint("uvcar_d1.dds", 5 * page, 1, true);
	plan.hint("airifle_run.w3d", 6 * page, 1, true);
	plan.hintSound("vabcfira.wav", 7 * page, 1, true, true, true);
	plan.hintOpeningTrack(8 * page, 1);
	plan.hintTreeTile("ptpine.tga", 9 * page, 1);
	plan.hint(Combat, MaxPackBytes - 1, 2);
	plan.hint(Combat, 0xfffffff0u, 64);
	plan.hint(Combat, 2 * page, 0);
	const unsigned length = 9 * page + 17;
	const SpanEstimate estimate = plan.estimateSpans(length, true);
	CHECK(estimate.bytes == 8 * page + 17 && estimate.runs == 2 && estimate.requests == 2);
	CHECK(plan.estimateSpans(MaxPackBytes, true).bytes == 9 * page);
	CHECK(!plan.estimateSpans(0, true).fits(0, 0) && !plan.estimateSpans(MaxPackBytes + 1, true).bytes);
	CHECK(estimate.fits(MaxSpanBytes - estimate.bytes, MaxSpanRuns - 2));
	CHECK(!estimate.fits(MaxSpanBytes - estimate.bytes + 1, 0));
	CHECK(!estimate.fits(0, MaxSpanRuns - 1) && !estimate.fits(~0u, ~0u));
	unsigned completed = 0, calls = 0;
	for (unsigned p = 0; p < PassCount; ++p)
	{
		CHECK(plan.readPass(static_cast<Pass>(p), length, completed, [] { return false; },
			[&](unsigned offset, unsigned amount) {
				CHECK(p == Initial && offset == (calls ? 3 * page : 0) && amount == (calls ? 6 * page + 17 : 2 * page));
				++calls;
				return amount;
			}));
	}
	CHECK(calls == estimate.requests && completed == estimate.bytes);

	SpanMap contiguous;
	plan.spans = &contiguous;
	const unsigned size = BurstBytes + ChunkBytes + page;
	plan.hint(Combat, 0, size);
	CHECK(plan.estimateSpans(size, true).requests == 2 && plan.estimateSpans(size, false).requests == 6);
	CHECK(plan.estimateSpans(size, false).runs == 1);
	completed = calls = 0;
	const auto shortSecond = [&](unsigned, unsigned bytes) { return ++calls == 2 ? bytes - 1 : bytes; };
	CHECK(plan.readRange(Initial, Initial, true, size, completed, [&] { return calls != 0; }, shortSecond));
	CHECK(calls == 1 && completed == BurstBytes);
	completed = calls = 0;
	CHECK(!plan.readRange(Initial, Initial, true, size, completed, [] { return false; }, shortSecond));
	CHECK(calls == 2 && completed == BurstBytes);

	SpanMap fragmented;
	plan.spans = &fragmented;
	for (unsigned i = 0; i <= MaxSpanRuns; ++i) plan.hint(Combat, i * 2 * page, 1);
	CHECK(!plan.estimateSpans(MaxPackBytes, true).fits(0, 0));
	CHECK(fragmented.resumePage(2 * MaxSpanRuns + 1) == 2 * MaxSpanRuns + 1);

	// An unsorted index with overlapping hints, a leading hole, combat
	// pages adjoining the ambient run and a discontinuous, partial tail.
	SpanMap effects;
	plan.spans = &effects;
	plan.hintSound("ambwind.wav", 3 * MiB, page, false, true, true);
	plan.hint(Combat, 7 * MiB, 4 * MiB + 17);
	plan.hintSound("ambrain.wav", page, 3 * MiB, false, true, true);
	plan.hint(Combat, 3 * MiB, 2 * MiB + page);
	plan.hintSound("ambbad.wav", MaxPackBytes - 1, 2, false, true, true);
	const unsigned extent = 11 * MiB + 17, count = 1 + extent / page;
	CHECK(effects.ambientEnd == 1 + 3 * MiB / page && effects.resumePage(count) == 7 * MiB / page);
	CHECK(effects.resumePage(2) == 2 && effects.resumePage(6 * MiB / page) == 6 * MiB / page);
	const unsigned expectedOrder[] = {TreeTextures, OpeningTracks, Effects, Models, Textures,
		ExpansionTextures, Effects, ExpansionEffects, Voices, ExpansionVoices, ExpansionModels};
	const unsigned combatOrder[] = {TreeTextures, OpeningTracks, Textures, ExpansionTextures,
		Voices, ExpansionVoices, Effects, Models, Effects, ExpansionEffects, ExpansionModels};
	static_assert(sizeof(expectedOrder) / sizeof(expectedOrder[0]) == SpanVisitCount, "Span visit count");
	static_assert(sizeof(combatOrder) / sizeof(combatOrder[0]) == SpanVisitCount, "Combat visit count");
	for (unsigned mode = 0; mode < 4; ++mode)
	{
		const bool burst = (mode & 1) != 0, combat = (mode & 2) != 0;
		const SpanVisit *visits = selectSpanVisits(combat, false, 0, 0, 0);
		const auto keepGoing = [] { return false; };
		const SpanEstimate full = plan.estimateSpans(extent, burst);
		unsigned offsets[10] = {}, amounts[10] = {}, reference = 0, original = 0;
		CHECK(full.runs == 2 && full.requests == (burst ? 4u : 10u));
		CHECK(plan.readRange(Initial, Initial, burst, extent, original, keepGoing,
			[&](unsigned offset, unsigned bytes) {
				if (reference >= 10) return 0u;
				offsets[reference] = offset;
				amounts[reference++] = bytes;
				return bytes;
			}));
		completed = calls = 0;
		const unsigned firstBytes = combat ? 4 * MiB + 17 : 5 * MiB;
		unsigned next = 0;
		if (combat) while (next < reference && offsets[next] < 7 * MiB) ++next;
		for (unsigned n = 0; n < SpanVisitCount; ++n)
		{
			const SpanVisit visit = visits[n];
			CHECK(visit.pack == (combat ? combatOrder[n] : expectedOrder[n]));
			if (n < SpanOpenerCount) CHECK(visit.pack == SpanVisits[n].pack);
			if (visit.pack != Effects) { CHECK(visit.part == SpanPart::Whole); continue; }
			CHECK(visit.part == (n == 6 ? SpanPart::LaterEffects : SpanPart::AmbientRun));
			if (calls)
			{
				CHECK(completed == firstBytes);
				CHECK(plan.readRange(Initial, Initial, burst, extent, completed, [] { return true; },
					[](unsigned, unsigned) { return 0u; }, visit.part));
				CHECK(completed == firstBytes);
			}
			CHECK(plan.readRange(Initial, Initial, burst, extent, completed, keepGoing,
				[&](unsigned offset, unsigned bytes) {
					CHECK(next < reference && offset == offsets[next] && bytes == amounts[next]);
					if (++next == reference) next = 0;
					++calls;
					return bytes;
				}, visit.part));
		}
		CHECK(calls == reference && calls == full.requests && completed == original && original == full.bytes);
	}
	// A truncated file has no second run. Visiting it first must read
	// nothing, leaving the leading partial page for the ambient visit.
	const unsigned truncated = page + 17;
	completed = 0;
	CHECK(plan.readRange(Initial, Initial, true, truncated, completed, [] { return false; },
		[](unsigned, unsigned) { return 0u; }, SpanPart::LaterEffects));
	CHECK(!completed);
	CHECK(plan.readRange(Initial, Initial, true, truncated, completed, [] { return false; },
		[&](unsigned offset, unsigned amount) {
			CHECK(offset == page && amount == 17);
			return amount;
		}, SpanPart::AmbientRun));
	CHECK(completed == 17);
	// A later ambient family or a filled gap must keep the pack together.
	plan.hintSound("ambbirds.wav", 8 * MiB, 1, false, true, true);
	CHECK(effects.resumePage(count) == count);
	plan.hint(Combat, 5 * MiB, 2 * MiB);
	CHECK(effects.resumePage(count) == count);

	// The optional action order wins over both earlier pilots, even with
	// no opening sample. Pack admission still uses SpanOrder.
	const SpanVisit *action = selectSpanVisits(false, false, 0, 0, 0, true);
	CHECK(action == ActionSpanVisits && selectSpanVisits(true, true, 0, 0, 0, true) == action);
	const unsigned actionOrder[] = {TreeTextures, OpeningTracks, Voices, ExpansionVoices,
		Effects, ExpansionEffects, Textures, ExpansionTextures, Effects, ExpansionEffects,
		Models, ExpansionModels, Effects, ExpansionEffects};
	static_assert(sizeof(actionOrder) / sizeof(actionOrder[0]) == ActionSpanVisitCount, "Action visit count");
	for (unsigned n = 0; n < ActionSpanVisitCount; ++n)
	{
		CHECK(action[n].pack == actionOrder[n]);
		if (action[n].pack != Effects && action[n].pack != ExpansionEffects)
			CHECK(action[n].part == SpanPart::Whole);
	}

	// A non-aligned run with overlapping, out-of-order vehicle hints.
	// Localized reactions and invalid hints must not move the split.
	SpanMap vehicles;
	plan.spans = &vehicles;
	const unsigned run = MiB + 3 * page;
	plan.hintSound("ambrain.wav", page, page, false, true);
	plan.hintSound("vabcwea.wav", run + 8 * MiB, 1, false, true);
	plan.hintSound("vabcloa.wav", run + 6 * MiB - 1, 2, false, true);
	plan.hintSound("vabcdia.wav", run, 1, true, true);
	plan.hintSound("vabcsta.wav", 0, 0, false, true);
	plan.hint(Combat, run, 9 * MiB + 17);
	for (unsigned mode = 0; mode < 4; ++mode)
	{
		const bool burst = (mode & 1) != 0, shortened = (mode & 2) != 0;
		const unsigned bytes = run + (shortened ? MiB : 9 * MiB) + 17;
		const unsigned tail = shortened ? bytes : run + (burst ? 4 : 5) * MiB;
		const unsigned limit = burst ? BurstBytes : ChunkBytes;
		const SpanEstimate full = plan.estimateSpans(bytes, burst);
		CHECK(full.runs == 2 && full.bytes == page + bytes - run);
		for (unsigned pack = Effects; pack <= ExpansionEffects; ++pack)
		{
			completed = calls = 0;
			for (const SpanVisit visit : ActionSpanVisits)
			{
				if (visit.pack != pack) continue;
				unsigned next = visit.part == SpanPart::VehicleTail ? tail :
					visit.part == SpanPart::OtherEffects ? run : page;
				const unsigned end = visit.part == SpanPart::VehicleTail ? bytes :
					visit.part == SpanPart::OtherEffects ? tail : 2 * page;
				CHECK(plan.readRange(Initial, Initial, burst, bytes, completed, [] { return false; },
					[&](unsigned offset, unsigned amount) {
						CHECK(offset == next && amount == (end - next < limit ? end - next : limit));
						next += amount;
						++calls;
						return amount;
					}, visit.part));
				CHECK(next == end);
			}
			CHECK(calls == full.requests && completed == full.bytes);
		}
		if (shortened) continue;
		// Expire after the first promoted request, including across visits.
		completed = calls = 0;
		for (const SpanVisit visit : ActionSpanVisits)
			if (visit.pack == Effects)
				CHECK(plan.readRange(Initial, Initial, burst, bytes, completed,
					[&] { return !remainingMilliseconds(MaxMilliseconds - 1 + calls); },
					[&](unsigned offset, unsigned amount) {
						CHECK(offset == tail && amount == limit);
						++calls;
						return amount;
					}, visit.part));
		CHECK(calls == 1 && completed == limit);
	}
}

#if RTS_ZEROHOUR
static void TestArchiveReadTrace()
{
	namespace trace = rts::archive_trace;
	CHECK(trace::isArchive("mods\\Audio.BIG") && !trace::isArchive("Audio.big.bak"));
	BY_HANDLE_FILE_INFORMATION info = {};
	info.dwVolumeSerialNumber = 19;
	info.nFileIndexHigh = 7;
	info.nFileIndexLow = 11;
	const auto id = trace::identity(info);
	CHECK(id.known && id.volume == 19 && id.index == (7ULL << 32) + 11);
	char text[5];
	CHECK(!trace::copyName(text, "a\nb") && !strcmp(text, "a?b"));
	CHECK(trace::copyName(text, "abcde") && !strcmp(text, "abcd"));

	// Exercise the trace without writing a report or
	// contaminating an explicitly enabled capture of the test executable.
	if (trace::enabled()) return;
	wchar_t path[MAX_PATH];
	const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
	CHECK(length && length < MAX_PATH);
	if (!length || length >= MAX_PATH) return;
	FILE *fp = _wfopen(path, L"rb");
	CHECK(fp != nullptr);
	if (!fp) return;
	auto &s = trace::storage();
	trace::mount(fp, _fileno(fp));
	trace::record(trace::now(), 55, 23, 23, 1, {}, fp, "Textures.big", "tile.dds");
	CHECK(ftell(fp) == 0 && s.memberCount == 1 && s.members[0].source.known);
	trace::unmount(fp);
	trace::record(trace::now(), 55, 23, 8, 1, {}, fp, "Textures.big", "tile.dds");
	CHECK(!s.members[1].source.known && s.members[1].actual == 8);
	fclose(fp);
	trace::record(trace::beginSpan(), 32, 64, 64, 1, id);
	CHECK(s.spanCount == 1 && s.spans[0].source.index == id.index && s.spans[0].offset == 32);
	s.frozen = true;
	trace::record(trace::beginSpan(), 96, 64, 0, 1, id);
	CHECK(s.spanCount == 1 && s.spansStarted == 2);
	s.frozen = false;
	s.memberCount = s.spanCount = 0;
	s.spansStarted = 0;
}
#endif

static void TestArtArchiveReadAhead()
{
	using namespace rts::art_read_ahead;
	CHECK(identify("W3D.big") == Models);
	CHECK(identify("TEXTURES.BIG") == Textures);
	CHECK(identify("w3dZH.big") == ExpansionModels);
	CHECK(identify("TexturesZH.big") == ExpansionTextures);
	CHECK(identify("ModTexturesZH.big") == PackCount);
	CHECK(identify("W3D.big.bak") == PackCount);
	CHECK(identify("Audio.big") == PackCount);
	CHECK(identify("audio.big", true) == Effects);
	CHECK(identify("AudioZH.big", true) == ExpansionEffects);
	CHECK(identify("AudioEnglish.big", true) == Voices);
	CHECK(identify("AudioEnglishZH.BIG", true) == ExpansionVoices);
	CHECK(identify("Audio.big.bak", true) == PackCount);
	CHECK(identify("Mods\\Audio.big", true) == PackCount);
	CHECK(identify("Speech.big", true) == PackCount);
	CHECK(identify("TerrainZH.big", true, true) == PackCount);
	CHECK(identify("TERRAINzh.big", true, true, true) == TreeTextures);
	CHECK(identify("Terrain.big", true, true, true) == PackCount);
	CHECK(identify("Mods\\TerrainZH.big", true, true, true) == PackCount);
	CHECK(identify("MusicZH.big", true) == PackCount);
	CHECK(identify("Music.big", true) == PackCount);
	CHECK(identify("MUSIC.big", true, true) == OpeningTracks);
	CHECK(identify("MusicZH.big", true, true) == PackCount);
	CHECK(identify("Mods\\Music.big", true, true) == PackCount);
	CHECK(identify("Speech.big", true, true) == PackCount);
	CHECK(!warmSoundPacks(false, true, 4ULL * WithSound));
	CHECK(!warmSoundPacks(true, false, 4ULL * WithSound));
	CHECK(!warmSoundPacks(true, true, 4ULL * WithSound - 1));
	CHECK(warmSoundPacks(true, true, 4ULL * WithSound));
	CHECK(canRead(MaxPackBytes, MaxSoundBytes - MaxPackBytes, MaxSoundBytes));
	CHECK(!canRead(1, MaxSoundBytes, MaxSoundBytes));
	CHECK(!canRead(1, MaxSoundBytes + 1, MaxSoundBytes));
	CHECK(identify("C:\\Game\\W3D.big") == PackCount);
	CHECK(identify("Mods/W3D.big") == PackCount);
	CHECK(identify("\\\\server\\game\\Textures.big") == PackCount);
	char path[] = "C:\\Game\\W3D.big";
	unsigned probes = 0;
	DWORD parent = FILE_ATTRIBUTE_DIRECTORY, leaf = FILE_ATTRIBUTE_NORMAL;
	const auto attributes = [&](const char *name) {
		++probes;
		return strcmp(name, "C:\\Game") == 0 ? parent : leaf;
	};
	CHECK(!localPath(path, DRIVE_REMOTE, attributes) && probes == 0);
	CHECK(localPath(path, DRIVE_FIXED, attributes) && probes == 2);
	parent |= FILE_ATTRIBUTE_REPARSE_POINT;
	CHECK(!localPath(path, DRIVE_FIXED, attributes) && probes == 3);
	CHECK(strcmp(path, "C:\\Game\\W3D.big") == 0);
	parent = FILE_ATTRIBUTE_DIRECTORY;
	leaf = FILE_ATTRIBUTE_OFFLINE;
	CHECK(!localPath(path, DRIVE_FIXED, attributes));
	CHECK(!localAttributes(FILE_ATTRIBUTE_RECALL_ON_OPEN));
	CHECK(!localAttributes(FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS));
	CHECK(!localAttributes(INVALID_FILE_ATTRIBUTES));
	CHECK(remainingMilliseconds(MaxMilliseconds - 1) == 1);
	CHECK(remainingMilliseconds(MaxMilliseconds) == 0);
	CHECK(remainingMilliseconds(0x100000001ULL) == 0);
	// An unsignalled handle simulates filesystem I/O that has not drained.
	HANDLE cancel = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	HANDLE drained = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	CHECK(cancel && drained);
	if (cancel && drained)
	{
		CHECK(!stopAndJoin(cancel, drained));
		CHECK(WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0);
		SetEvent(drained);
		CHECK(stopAndJoin(cancel, drained));
	}
	if (cancel) CloseHandle(cancel);
	if (drained) CloseHandle(drained);
	CHECK(!canStart(4ULL * MaxBytes - 1));
	CHECK(canStart(4ULL * MaxBytes));
	CHECK(!canRead(0, 0));
	CHECK(!canRead(0x100000001ULL, 0));
	CHECK(!canRead(MaxPackBytes + 1, 0));
	CHECK(canRead(MaxPackBytes, MaxBytes - MaxPackBytes));
	CHECK(!canRead(MaxPackBytes, MaxBytes - MaxPackBytes + 1));
	CHECK(!canRead(1, MaxBytes + 1));

	CHECK(!firstUseArt(nullptr) && !firstUseArt("") && !firstUseArt("u"));
	CHECK(firstUseArt("niunit_dta.w3d") && firstUseArt("airifle_die.w3d"));
	CHECK(firstUseArt("uvcar_d1.dds") && firstUseArt("scgameuserinterface_01.tga"));
	CHECK(!firstUseArt("nbfactory_d1.w3d") && !firstUseArt("uvcar.w3d"));
	CHECK(initialBudget(0, 0) && initialBudget(InitialMilliseconds - 1, InitialBytes - 1));
	CHECK(!initialBudget(InitialMilliseconds, 0) && !initialBudget(0, InitialBytes));
	CHECK(firstPack(PackCount) == PackCount && initialChunks(PackCount) == 0);
	CHECK(packAt(Initial, 0, true) == Effects && packAt(Initial, 1, true) == Models);
	bool opened[PackCount] = {};
	unsigned openingBytes = 0;
	for (unsigned i = 0; i < PackCount; ++i)
	{
		const unsigned pack = packAt(Initial, i, true);
		CHECK(pack < PackCount && !opened[pack]);
		if (pack >= PackCount) continue;
		opened[pack] = true;
		if (pack >= OpeningTracks)
		{
			CHECK(i + (pack == TreeTextures ? 2U : 1U) == PackCount);
			continue;
		}
		const auto archive = static_cast<Pack>(pack);
		const unsigned cap = initialChunks(archive);
		CHECK(cap > 0 && cap + 2 < ReadPlan::Capacity);
		ReadPlan shared;
		shared.hint(General, 0, ChunkBytes);
		shared.hint(pack < Effects ? ArtStart : Combat, ChunkBytes, MaxPackBytes - ChunkBytes);
		if (pack >= Effects) shared.splitSoundStart();
		shared.shareOpening(archive);
		CHECK(shared.passes[0] == General && shared.passes[1] == Initial &&
			shared.passes[cap] == Initial && shared.passes[cap + 1] != Initial);
		CHECK(shared.passes[cap + 1] == (pack < Effects ? ArtStart :
			cap >= SoundStartChunks ? Combat : SoundStart));
		bool visited[ReadPlan::Capacity] = {};
		unsigned observed = 0;
		const unsigned bytes = (cap + 2) * ChunkBytes + 17;
		for (unsigned p = 0; p < PassCount; ++p)
		{
			CHECK(shared.readPass(static_cast<Pass>(p), bytes, observed, [] { return false; },
				[&](unsigned offset, unsigned amount) {
					CHECK(offset < bytes && !visited[offset / ChunkBytes]);
					if (offset < bytes) visited[offset / ChunkBytes] = true;
					return amount;
				}));
			if (p == Initial)
			{
				CHECK(observed == cap * ChunkBytes);
				openingBytes += observed;
			}
		}
		CHECK(observed == bytes);
	}
	CHECK(openingBytes == InitialBytes);

	ReadPlan trees;
	trees.hintTreeTile(nullptr, 0, 1);
	trees.hintTreeTile("p", 0, 1);
	trees.hintTreeTile("ptstump.dds", 0, 1);
	trees.hintTreeTile("pprop.tga", 0, 1);
	trees.hintTreeTile("ptstump.tga.bak", 0, 1);
	CHECK(!trees.treeBudget() && !trees.openingCharge());
	trees.hintTreeTile("ptpine.tga", 1, 4 * ChunkBytes - 1);
	trees.hintTreeTile("ptstump.tga", ChunkBytes - 1, 2);
	CHECK(trees.treeBudget() && trees.openingCharge() == 4 * ChunkBytes);
	trees.hintTreeTile("ptpine.tga", 8 * ChunkBytes, 1);
	CHECK(!trees.treeBudget());

	ReadPlan tracks;
	tracks.hintOpeningTrack(ChunkBytes - 1, 6 * ChunkBytes);
	tracks.hintOpeningTrack(0, 0);
	tracks.hintOpeningTrack(MaxPackBytes - 7, 8);
	tracks.hintOpeningTrack(0xfffffff0U, 128);
	CHECK(tracks.openingCharge() == 0);
	tracks.hintOpeningTrack(ChunkBytes - 1, 5 * ChunkBytes + 1);
	tracks.hintOpeningTrack(2 * ChunkBytes, 24);
	tracks.hintOpeningTrack(9 * ChunkBytes - 1, 2);
	CHECK(tracks.openingCharge() == 8 * ChunkBytes);
	CHECK(canRead(tracks.openingCharge(), MaxSoundBytes - 8 * ChunkBytes, MaxSoundBytes));
	CHECK(!canRead(tracks.openingCharge(), MaxSoundBytes - 8 * ChunkBytes + 1, MaxSoundBytes));
	unsigned primed = 0;
	CHECK(tracks.readPass(Initial, 9 * ChunkBytes + 13, primed, [] { return false; },
		[](unsigned offset, unsigned size) {
			CHECK(offset < 6 * ChunkBytes || offset == 8 * ChunkBytes || offset == 9 * ChunkBytes);
			return size;
		}));
	CHECK(primed == 7 * ChunkBytes + 13);

	ReadPlan rush;
	rush.hint("avtruck_d1.w3d", ChunkBytes - 1, ArtStartChunks * ChunkBytes + 3, true);
	rush.hint("uvcar_d2.w3d", ChunkBytes, 8, true);
	rush.hint("uvcar.w3d", 0, ChunkBytes);
	rush.limitArtStart();
	CHECK(rush.passes[0] == ArtStart && rush.passes[ArtStartChunks - 1] == ArtStart);
	CHECK(rush.passes[ArtStartChunks] == Combat && rush.passes[ArtStartChunks + 1] == Combat);
	const unsigned extent = (ArtStartChunks + 2) * ChunkBytes + 13;
	unsigned actual = 0;
	for (unsigned p = 0; p < PassCount; ++p)
	{
		CHECK(rush.readPass(static_cast<Pass>(p), extent, actual, [] { return false; },
			[&](unsigned offset, unsigned size) {
				CHECK(offset == actual);
				return size;
			}));
		if (p == ArtStart) CHECK(actual == ArtStartChunks * ChunkBytes);
	}
	CHECK(actual == extent);
	ReadPlan plan;
	CHECK(classify("") == Remaining && classify("x") == Remaining && classify(nullptr) == Remaining);
	CHECK(classify("avvehicle_d1.w3d") == Combat && classify("niunit.w3d") == Combat);
	CHECK(classify("exblast.dds") == Combat && classify("utpanel.dds") == General);
	CHECK(classify("pmmarker.w3d") == General && classify("terrain.dds") == Remaining);
	plan.hint("uvhull.w3d", MaxPackBytes - 1, 2);
	plan.hint("avwing.w3d", 0xfffffff0U, 0x100U);
	plan.hint("avwing.w3d", 0, 0);
	CHECK(plan.passes[0] == Remaining && plan.passes[ReadPlan::Capacity-1] == Remaining);
	plan.hint("nbtower.w3d", ChunkBytes, 2 * ChunkBytes);
	plan.hint("aiunit.w3d", 3 * ChunkBytes - 1, 2);
	plan.hint("utwall.dds", 2 * ChunkBytes, 1);
	plan.hint("uvhull.w3d", MaxPackBytes-1, 1);
	CHECK(plan.passes[ReadPlan::Capacity-1] == Combat);
	const auto keepGoing = []() { return false; };
	unsigned completed = 0, calls = 0;
	const auto read = [&calls](unsigned offset, unsigned bytes) {
		const unsigned offsets[] = { 2 * ChunkBytes, 3 * ChunkBytes, ChunkBytes, 0, 4 * ChunkBytes };
		CHECK(calls < 5 && offset == offsets[calls]);
		CHECK(bytes == (calls == 4 ? 11 : ChunkBytes));
		++calls;
		return bytes;
	};
	for (unsigned i = 0; i < PassCount; ++i)
		CHECK(plan.readPass(static_cast<Pass>(i), 4 * ChunkBytes + 11, completed, keepGoing, read));
	CHECK(completed == 4 * ChunkBytes + 11 && calls == 5);
	completed = calls = 0;
	CHECK(plan.readPass(Combat, 4 * ChunkBytes, completed, [&completed]() { return completed != 0; }, read));
	CHECK(completed == ChunkBytes && calls == 1);
	completed = calls = 0;
	CHECK(!plan.readPass(Combat, 4 * ChunkBytes, completed, keepGoing, [&calls](unsigned, unsigned bytes) {
		return ++calls == 1 ? bytes : bytes - 1;
	}));
	CHECK(completed == ChunkBytes && calls == 2);
	CHECK(!plan.readPass(Combat, MaxBytes, completed, keepGoing, read));
	CHECK(!plan.readPass(PassCount, ChunkBytes, completed, keepGoing, read));
	CHECK(calls == 2 && completed == ChunkBytes);
	ReadPlan sounds;
	sounds.hintSound("vhumvee.wav", 2 * ChunkBytes - 1, 2, true);
	sounds.hintSound("gexplosion.wav", 2 * ChunkBytes, 100, false);
	sounds.hintSound("infantry.wav", 2 * ChunkBytes, 2, true);
	sounds.hintSound("ambient.wav", 0, 300, false);
	sounds.hintSound("", 0, 10, false);
	sounds.hintSound(nullptr, 0, 10, false);
	sounds.hintSound("vehicle.wav", MaxPackBytes - 1, 2, false);
	CHECK(sounds.passes[0] == Remaining && sounds.passes[1] == General);
	CHECK(sounds.passes[2] == Combat && sounds.passes[ReadPlan::Capacity - 1] == Remaining);
	unsigned soundBytes = 0;
	for (unsigned p = 0; p < PassCount; ++p)
	{
		CHECK(sounds.readPass(static_cast<Pass>(p), 3 * ChunkBytes, soundBytes,
			keepGoing, [p](unsigned offset, unsigned bytes) {
				CHECK(offset == (Remaining - p) * ChunkBytes && bytes == ChunkBytes);
				return bytes;
			}));
	}
	CHECK(soundBytes == 3 * ChunkBytes);

	ReadPlan early;
	early.hintSound("sfx.wav", 0, 4, false, true);
	early.hintSound("building.wav", ChunkBytes, 4, false, true);
	early.hintSound("iabcfea.wav", 2 * ChunkBytes, 4, true, true);
	early.hintSound("vabcdib.wav", 3 * ChunkBytes, 4, true, true);
	early.hintSound("iabcsea.wav", 4 * ChunkBytes, 4, true, true);
	early.hintSound("ambient.wav", 5 * ChunkBytes, 4, false, true);
	early.hintSound("ambience.wav", 6 * ChunkBytes, 4, true, true);
	early.hintSound("v", 7 * ChunkBytes, 4, true, true);
	early.hintSound(nullptr, 8 * ChunkBytes, 4, true, true);
	CHECK(early.passes[0] == Combat && early.passes[1] == Combat &&
		early.passes[2] == Combat && early.passes[3] == Combat);
	CHECK(early.passes[4] == General && early.passes[5] == General &&
		early.passes[6] == Remaining && early.passes[7] == General && early.passes[8] == Remaining);
	bool seen[PackCount] = {};
	for (unsigned i = 0; i < PackCount; ++i)
	{
		const unsigned item = packAt(Combat, i, true);
		CHECK(item < PackCount && !seen[item]);
		seen[item] = true;
		CHECK(packAt(Combat, i, false) == i && packAt(General, i, true) == i &&
			packAt(Remaining, i, true) == i);
	}
	CHECK(packAt(Combat, 0, true) == Effects && packAt(Combat, PackCount - Effects, true) == Models);

	CHECK(!useSharedOption(true, true, nullptr) && !useSharedOption(true, true, ""));
	CHECK(!useSharedOption(true, true, "0") && !useSharedOption(true, true, "10"));
	CHECK(!useSharedOption(true, true, "2") && !useSharedOption(true, true, "true"));
	CHECK(!useSharedOption(true, false, "1") && !useSharedOption(false, true, "1"));
	ReadPlan ambient;
	CHECK(!ambient.hasGeneral(MaxPackBytes));
	ambient.hintSound("ambient.wav", ChunkBytes, 1, false, true, true);
	CHECK(!ambient.hasGeneral(0) && !ambient.hasGeneral(ChunkBytes) && !ambient.hasGeneral(MaxPackBytes + 1));
	CHECK(ambient.hasGeneral(ChunkBytes + 1));
	ambient.hint(Combat, ChunkBytes, 1);
	CHECK(!ambient.hasGeneral(MaxPackBytes));
	const bool pilot = useSharedOption(true, true, "1");
	CHECK(pilot && packAt(General, PackCount, true, pilot) == PackCount);
	const unsigned expectedOrder[] = { Textures, Effects, ExpansionEffects, ExpansionTextures,
		Models, ExpansionModels, Voices, ExpansionVoices, OpeningTracks, TreeTextures };
	for (unsigned i = 0; i < PackCount; ++i)
	{
		CHECK(packAt(General, i, true, pilot) == expectedOrder[i]);
		for (unsigned p = 0; p < PassCount; ++p)
		{
			const Pass pass = static_cast<Pass>(p);
			if (pass != General) CHECK(packAt(pass, i, true, pilot) == packAt(pass, i, true));
		}
	}

	// Dense General pass with a short loading window. Use the real block
	// planner, including sparse packs, a missing effects pack and a short read.
	struct Sweep {
		unsigned bytes[PackCount] = {};
		unsigned attempts = 0, failures = 0;
	};
	const auto sweep = [](bool prioritize, unsigned cutoff, unsigned ambientChunks, bool shortRead) {
		const unsigned chunks[PackCount] = { 57, 30, 62, 24, ambientChunks, 2, 71, 32 };
		Sweep result;
		for (unsigned n = 0; n < PackCount && result.attempts < cutoff; ++n)
		{
			const unsigned pack = packAt(General, n, true, prioritize);
			if (pack >= OpeningTracks || !chunks[pack]) continue;
			ReadPlan file;
			const unsigned size = chunks[pack] * ChunkBytes;
			if (pack < Effects) file.hint("pmprop.dds", 0, size, true);
			else if (pack < Voices) file.hintSound("ambient.wav", 0, size, false, true, true);
			else file.hintSound("iabcsea.wav", 0, size, true, true, true);
			if (!file.readPass(General, size, result.bytes[pack],
				[&] { return result.attempts >= cutoff; },
				[&](unsigned offset, unsigned amount) {
					CHECK(offset == result.bytes[pack] && amount == ChunkBytes);
					++result.attempts;
					return shortRead && pack == Effects && offset == ChunkBytes ? amount - 1 : amount;
				})) ++result.failures;
		}
		return result;
	};
	const Sweep normal = sweep(false, 116, 62, false), earlyAmbient = sweep(pilot, 116, 62, false);
	CHECK(normal.attempts == 116 && !normal.bytes[Effects] && normal.bytes[ExpansionModels] == 29 * MiB);
	CHECK(earlyAmbient.attempts == 116 && earlyAmbient.bytes[Textures] == 30 * MiB &&
		earlyAmbient.bytes[Effects] == 62 * MiB && earlyAmbient.bytes[ExpansionEffects] == 2 * MiB &&
		earlyAmbient.bytes[ExpansionTextures] == 22 * MiB && !earlyAmbient.bytes[Models]);
	const Sweep full = sweep(false, ~0u, 62, false), reordered = sweep(pilot, ~0u, 62, false);
	CHECK(full.attempts == 340 && reordered.attempts == full.attempts && !full.failures && !reordered.failures);
	CHECK(!memcmp(full.bytes, reordered.bytes, sizeof(full.bytes)));
	const Sweep missing = sweep(pilot, ~0u, 0, false), failed = sweep(pilot, ~0u, 62, true);
	CHECK(!missing.failures && !missing.bytes[Effects] && missing.attempts == 278);
	CHECK(failed.failures == 1 && failed.bytes[Effects] == ChunkBytes && failed.attempts == 280);
	for (unsigned i = 0; i < PackCount; ++i)
		if (i != Effects) CHECK(missing.bytes[i] == full.bytes[i] && failed.bytes[i] == full.bytes[i]);

	CHECK(!isCombatSound("iabcfira.wav", true) && !isCombatSound("vabctoxb.wav", true));
	CHECK(isCombatSound("iabcfira.wav", true, true) && isCombatSound("vabctoxb.wav", true, true));
	CHECK(!isCombatSound("iabcfi", true, true) && !isCombatSound("gabctoxb.wav", true, true));
	CHECK(!isCombatSound("iabcsea.wav", true, true) && !isCombatSound(nullptr, true, true));
	CHECK(packAt(SoundStart, 0, true) == Effects && packAt(SoundStart, 1, true) == ExpansionVoices &&
		packAt(SoundStart, 2, true) == Voices && packAt(SoundStart, 3, true) == ExpansionEffects);
	ReadPlan opening;
	opening.hintSound("iabcsea.wav", 0, 5, true, true, true);
	opening.hintSound("iabcfira.wav", 2 * ChunkBytes - 1, 2, true, true, true);
	opening.hintSound("vabctoxb.wav", 2 * ChunkBytes, 1, true, true, true);
	opening.hintSound("iabcdia.wav", 3 * ChunkBytes, SoundStartChunks * ChunkBytes, true, true, true);
	opening.splitSoundStart();
	CHECK(opening.passes[0] == General && opening.passes[1] == SoundStart && opening.passes[2] == SoundStart);
	CHECK(opening.passes[SoundStartChunks] == SoundStart && opening.passes[SoundStartChunks + 1] == Combat);
	const unsigned length = (SoundStartChunks + 2) * ChunkBytes + 17;
	bool readOnce[SoundStartChunks + 3] = {};
	completed = 0;
	for (unsigned p = 0; p < PassCount; ++p)
	{
		CHECK(opening.readPass(static_cast<Pass>(p), length, completed, keepGoing,
			[&](unsigned offset, unsigned bytes) {
				CHECK(offset < length && !readOnce[offset / ChunkBytes]);
				if (offset < length) readOnce[offset / ChunkBytes] = true;
				return bytes;
			}));
		if (p == SoundStart) CHECK(completed == SoundStartChunks * ChunkBytes);
	}
	CHECK(completed == length);
	for (bool visited : readOnce) CHECK(visited);

	ReadPlan serial;
	completed = calls = 0;
	CHECK(serial.readPass(Remaining, ChunkBytes + 11, completed, keepGoing, [&calls](unsigned offset, unsigned bytes) {
		CHECK(offset == calls * ChunkBytes);
		++calls;
		return bytes;
	}));
	CHECK(completed == ChunkBytes + 11 && calls == 2);

	CHECK(canBurst(4ULL * (WithSound + BurstBytes)) && !canBurst(4ULL * (WithSound + BurstBytes) - 1));
	CHECK(initialBudget(InitialMilliseconds - 1, InitialBytes - BurstBytes, BurstBytes));
	CHECK(!initialBudget(InitialMilliseconds, 0, BurstBytes));
	CHECK(!initialBudget(0, InitialBytes - BurstBytes + 1, BurstBytes));
	CHECK(!initialBudget(0, ~0u, BurstBytes));
	CHECK(!visitCount(PassCount, true));
	const unsigned hotOrder[] = { Effects, Models, Textures, ExpansionEffects, ExpansionEffects, Voices,
		TreeTextures, OpeningTracks, Effects, ExpansionTextures, ExpansionVoices, ExpansionModels };
	CHECK(visitCount(Initial, true) == sizeof(hotOrder) / sizeof(hotOrder[0]));
	for (unsigned i = 0; i < sizeof(hotOrder) / sizeof(hotOrder[0]); ++i)
		CHECK(visitAt(Initial, i, true, false, true).pack == hotOrder[i]);

	// Coalesce adjacent priorities, but neither cross a hole nor read
	// past the final partial chunk. A cancellation stops the next request.
	ReadPlan grouped;
	grouped.hint(Initial, 0, MiB);
	grouped.hint(ArtStart, MiB, MiB);
	grouped.hint(Combat, 2 * MiB, 3 * MiB);
	grouped.hint(General, 5 * MiB, MiB);
	grouped.hint(Combat, 6 * MiB, MiB);
	grouped.hint(Combat, 8 * MiB, 4 * MiB);
	const unsigned partial = 11 * MiB + 17;
	completed = calls = 0;
	CHECK(grouped.readRange(Initial, Combat, true, partial, completed, keepGoing,
		[&](unsigned offset, unsigned amount) {
			const unsigned offsets[] = { 0, 4 * MiB, 6 * MiB, 8 * MiB };
			const unsigned sizes[] = { 4 * MiB, MiB, MiB, 3 * MiB + 17 };
			CHECK(calls < 4 && offset == offsets[calls] && amount == sizes[calls]);
			++calls;
			return amount;
		}));
	CHECK(calls == 4 && completed == 9 * MiB + 17);
	completed = calls = 0;
	const auto rejectSecond = [&](unsigned, unsigned amount) { return ++calls == 2 ? amount - 1 : amount; };
	CHECK(grouped.readRange(Initial, Combat, true, partial, completed, [&] { return calls != 0; }, rejectSecond));
	CHECK(calls == 1 && completed == BurstBytes);
	completed = calls = 0;
	CHECK(!grouped.readRange(Initial, Combat, true, partial, completed, keepGoing, rejectSecond));
	CHECK(calls == 2 && completed == BurstBytes);
	CHECK(!grouped.readRange(Combat, Initial, true, partial, completed, keepGoing, rejectSecond));
	CHECK(!grouped.readRange(Initial, Combat, true, MaxPackBytes + 1, completed, keepGoing, rejectSecond));
	completed = ~0u;
	CHECK(!grouped.readRange(Initial, Combat, true, partial, completed, keepGoing, rejectSecond));
	CHECK(calls == 2 && completed == ~0u);
	completed = calls = 0;
	CHECK(serial.readRange(Remaining, Remaining, true, MaxPackBytes, completed, keepGoing,
		[&](unsigned offset, unsigned amount) {
			CHECK(offset == completed && amount == BurstBytes);
			++calls;
			return amount;
		}));
	CHECK(completed == MaxPackBytes && calls == MaxPackBytes / BurstBytes);

	// Exercise the worker's complete visit table, including sparse packs
	// and both General ranges moved ahead of less urgent model reads.
	ReadPlan dense[PackCount];
	for (unsigned i = 0; i < PackCount; ++i)
	{
		dense[i].hint(Initial, 0, MiB);
		if (i >= OpeningTracks)
		{
			dense[i].hint(Initial, 7 * MiB, MiB);
			continue;
		}
		dense[i].hint(i < Effects ? ArtStart : SoundStart, MiB, MiB);
		dense[i].hint(Combat, 2 * MiB, 4 * MiB);
		dense[i].hint(General, 6 * MiB, 2 * MiB);
	}
	for (unsigned mode = 0; mode < 8; ++mode)
	{
		const bool openersFirst = useSharedOption(true, true, (mode & 4) ? "1" : "0");
		const bool burst = (mode & 2) != 0;
		const bool ambientFirst = (mode & 1) != 0;
		const unsigned fileBytes = 10 * MiB + 17;
		unsigned totals[PackCount] = {}, visited[PackCount] = {};
		calls = 0;
		for (unsigned p = 0; p < PassCount; ++p)
		{
			const Pass pass = static_cast<Pass>(p);
			const unsigned visits = visitCount(pass, burst);
			CHECK(visitAt(pass, visits, true, ambientFirst, burst, openersFirst).pack == PackCount);
			unsigned original = 0;
			for (unsigned n = 0; n < visits; ++n)
			{
				const PackVisit visit = visitAt(pass, n, true, ambientFirst, burst, openersFirst);
				const unsigned i = visit.pack;
				if (openersFirst && pass == Initial && n < 2)
				{
					CHECK(i == (n == 0 ? TreeTextures : OpeningTracks));
					CHECK(visit.first == Initial && visit.last == Initial);
				}
				else
				{
					PackVisit expected = visitAt(pass, original++, true, ambientFirst, burst);
					while (openersFirst && pass == Initial &&
						(expected.pack == TreeTextures || expected.pack == OpeningTracks))
						expected = visitAt(pass, original++, true, ambientFirst, burst);
					CHECK(i == expected.pack && visit.first == expected.first && visit.last == expected.last);
				}
				if (i >= PackCount) continue;
				CHECK(dense[i].readRange(visit.first, visit.last, burst, fileBytes, totals[i], keepGoing,
					[&](unsigned offset, unsigned amount) {
						CHECK(offset % MiB == 0 && amount > 0 && amount <= (burst ? BurstBytes : ChunkBytes));
						CHECK(offset < fileBytes && amount <= fileBytes - offset);
						for (unsigned at = offset; at < offset + amount; at += MiB)
						{
							const unsigned bit = 1u << (at / MiB);
							CHECK(!(visited[i] & bit));
							visited[i] |= bit;
						}
						++calls;
						return amount;
					}));
				if (openersFirst && pass == Initial && n == 1)
					CHECK(calls == 4 && totals[TreeTextures] == 2 * MiB && totals[OpeningTracks] == 2 * MiB);
			}
			if (burst && pass == Initial)
			{
				CHECK(totals[Effects] == 8 * MiB && totals[ExpansionEffects] == 8 * MiB);
				CHECK(totals[Models] == 6 * MiB && totals[Voices] == 6 * MiB);
			}
		}
		CHECK(calls == (burst ? 36u : 92u));
		for (unsigned i = 0; i < PackCount; ++i)
		{
			CHECK(totals[i] == (i >= OpeningTracks ? 2 * MiB : fileBytes));
			CHECK(visited[i] == (i >= OpeningTracks ? 0x81u : 0x7ffu));
		}
	}
}

static void TestTreeTileReads()
{
	// Minimal little-endian, 32-bit, bottom-up TGA with four distinct tiles.
	struct Stream : InputStream
	{
		unsigned char bytes[18 + 128 * 128 * 4] = {};
		int position = 0, extent = sizeof(bytes), calls = 0;
		Int read(void *dst, Int requested) override
		{
			++calls;
			const int size = requested < extent - position ? requested : extent - position;
			memcpy(dst, bytes + position, size);
			position += size;
			return size;
		}
	} stream;
	stream.bytes[2] = 2;
	stream.bytes[12] = stream.bytes[14] = 128;
	stream.bytes[16] = 32;
	stream.bytes[17] = 8;
	unsigned seed = 412;
	for (unsigned i = 18; i < sizeof(stream.bytes); ++i) {
		seed = seed * 1664525u + 1013904223u;
		stream.bytes[i] = static_cast<unsigned char>(seed >> 24);
	}
	TileData *reference[4] = {}, *fast[4] = {};
	CHECK(WorldHeightMap::readTiles(&stream, reference, 2));
	CHECK(stream.position == sizeof(stream.bytes) && stream.calls == 1 + 128 * 128);
	stream.position = stream.calls = 0;
	CHECK(WorldHeightMap::readTiles(&stream, fast, 2, true));
	CHECK(stream.position == sizeof(stream.bytes) && stream.calls == 1 + 128 * 2);
	for (int i = 0; i < 4; ++i) {
		CHECK(reference[i] && fast[i]);
		if (!reference[i] || !fast[i]) continue;
		for (int w = 64; w; w /= 2)
			CHECK(!memcmp(reference[i]->getRGBDataForWidth(w), fast[i]->getRGBDataForWidth(w), w*w*4));
	}
	const int cuts[] = {0, 17, 18, 18 + 255, 18 + 64 * 128 * 4 + 7, sizeof(stream.bytes) - 1};
	for (int extent : cuts) {
		stream.extent = extent;
		stream.position = 0;
		CHECK(!WorldHeightMap::readTiles(&stream, fast, 2, true));
		stream.position = 0;
		CHECK(!WorldHeightMap::readTiles(&stream, reference, 2));
	}
	stream.bytes[2] = 10;
	stream.bytes[18] = 0x81;
	for (int extent = 18; extent <= 22; ++extent) {
		stream.extent = extent;
		stream.position = 0;
		CHECK(!WorldHeightMap::readTiles(&stream, fast, 2, true));
	}
	for (int i = 0; i < 4; ++i) {
		REF_PTR_RELEASE(reference[i]);
		REF_PTR_RELEASE(fast[i]);
	}
}

#if defined(_WIN64) && RTS_ZEROHOUR && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC) && \
	(defined(_CPPRTTI) || defined(__cpp_rtti))
static void TestArtLookup()
{
	struct Candidate : GameFileClass {
		using GameFileClass::Can_Probe_Archive_First;
		// Supply paths directly to avoid reading the game's registry language.
		bool probe(const char *path) {
			strcpy_s(m_filePath, sizeof(m_filePath), path);
			m_fileExists = Candidate_Exists(true);
			return Is_Available();
		}
	};
	struct Loose : Win32LocalFileSystem {
		mutable unsigned probes = 0;
		unsigned opens = 0;
		Bool doesFileExist(const Char *) const override { ++probes; return TRUE; }
		File *openFile(const Char *, Int, size_t) override { ++opens; return nullptr; }
	} loose;
	struct Callback : Win32BIGFileSystem {
		mutable unsigned probes = 0;
		mutable FileInstance last = 99;
		Bool doesFileExist(const Char *, FileInstance instance) const override {
			++probes;
			last = instance;
			return TRUE;
		}
	} callback;
	struct Member : Win32BIGFile {
		Member() : Win32BIGFile("lookup.big", "") {}
		unsigned opens = 0;
		File *openFile(const Char *, Int) override { ++opens; return nullptr; }
	} original, replacement;

	FileSystem files;
	Win32LocalFileSystem local;
	Win32BIGFileSystem packs;
	auto *root = packs.friend_getArchivedDirectoryInfo("");
	CHECK(root != nullptr);
	if (!root) return;
	auto &models = root->m_directories["art"].m_directories["w3d"].m_files;
	const char *name = "rts_lookup_contract.w3d";
	models.emplace(AsciiString(name), &original);

	auto *oldFiles = TheFileSystem;
	auto *oldLocal = TheLocalFileSystem;
	auto *oldArchive = TheArchiveFileSystem;
	TheFileSystem = &files;
	TheLocalFileSystem = &local;
	TheArchiveFileSystem = &packs;
	CHECK(_putenv_s("RTS_ART_LOOKUP", "1") == 0);
	const bool title = rts::performance::UseNativeDefaults();
	rts::performance::UseNativeDefaults() = false;
	CHECK(!Candidate::Can_Probe_Archive_First());
	rts::performance::UseNativeDefaults() = true;
	CHECK(Candidate::Can_Probe_Archive_First());
	Candidate file;
	const char *path = W3D_DIR_PATH "rts_lookup_contract.w3d";
	CHECK(file.probe(path));

	// The existence answer cannot bind a later open to the old member.
	models.clear();
#if ENABLE_FILESYSTEM_EXISTENCE_CACHE
	CHECK(files.doesFileExist(path) && file.probe(path));
	Candidate missing;
	const char *absent = W3D_DIR_PATH "rts_lookup_absent.w3d";
	CHECK(!missing.probe(absent));
	models.emplace(AsciiString("rts_lookup_absent.w3d"), &original);
	CHECK(!files.doesFileExist(absent) && !missing.probe(absent));
	files.noteExternalFileReplacement(absent);
	CHECK(missing.probe(absent));
#endif
	models.emplace(AsciiString(name), &replacement);
	TheLocalFileSystem = &loose;
	CHECK(!Candidate::Can_Probe_Archive_First());
	CHECK(!file.Open() && loose.opens == 1 && !original.opens && replacement.opens == 1);

	TheLocalFileSystem = &local;
	TheArchiveFileSystem = &callback;
	CHECK(!Candidate::Can_Probe_Archive_First());
	TheLocalFileSystem = &loose;
	CHECK(file.probe("Data/english/Art/Textures/rts_lookup_localized.dds"));
	CHECK(loose.probes == 1 && !callback.probes);
	CHECK(files.doesFileExist(W3D_DIR_PATH "rts_lookup_instance.w3d", 1));
	CHECK(loose.probes == 2 && callback.probes == 1 && callback.last == 0);
	rts::performance::UseNativeDefaults() = title;
	TheFileSystem = oldFiles;
	TheLocalFileSystem = oldLocal;
	TheArchiveFileSystem = oldArchive;
}
#endif

static void TestResolutionArchivePolicy()
{
#if defined(_WIN64) && RTS_ZEROHOUR && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC) && \
	(defined(_CPPRTTI) || defined(__cpp_rtti))
	TestArtLookup();
#endif
	CHECK(!ArchiveFileSystem::isArchiveEligibleForResolution(
		"340_ControlBarPro-Fix2160ZH.big", 1920, 1080));
	CHECK(!ArchiveFileSystem::isArchiveEligibleForResolution(
		"H:\\Game\\340_ControlBarPro2160ZH.big", 1920, 1080));
	CHECK(!ArchiveFileSystem::isArchiveEligibleForResolution(
		"340_ControlBarPro-Fix2160ZH.big", 3839, 2160));
	CHECK(!ArchiveFileSystem::isArchiveEligibleForResolution(
		"340_ControlBarPro2160ZH.big", 3840, 2159));
	CHECK(ArchiveFileSystem::isArchiveEligibleForResolution(
		"340_ControlBarPro-Fix2160ZH.big", 3840, 2160));
	CHECK(ArchiveFileSystem::isArchiveEligibleForResolution(
		"H:/Game/340_controlbarpro2160zh.BIG", 3840, 2160));
	CHECK(ArchiveFileSystem::isArchiveEligibleForResolution(
		"340_ControlBarProZH.big", 1920, 1080));
	CHECK(ArchiveFileSystem::isArchiveEligibleForResolution(
		"EnglishZH.big", 1920, 1080));
	CHECK(ArchiveFileSystem::isArchiveEligibleForResolution(
		"Other340_ControlBarPro2160ZH.big", 1920, 1080));
}
#endif

class SkirmishAITestGameText : public GameTextInterface
{
public:
	virtual void init() {}
	virtual void reset() {}
	virtual void update() {}

	virtual UnicodeString fetch(const Char *, Bool *exists = nullptr)
	{
		if (exists)
			*exists = FALSE;
		return UnicodeString();
	}
	virtual UnicodeString fetch(AsciiString, Bool *exists = nullptr)
	{
		if (exists)
			*exists = FALSE;
		return UnicodeString();
	}
	virtual UnicodeString fetchFormat(const Char *, ...)
	{
		return UnicodeString();
	}
	virtual UnicodeString fetchOrSubstitute(const Char *, const WideChar *)
	{
		return UnicodeString();
	}
	virtual UnicodeString fetchOrSubstituteFormat(const Char *, const WideChar *, ...)
	{
		return UnicodeString();
	}
	virtual UnicodeString fetchOrSubstituteFormatVA(const Char *, const WideChar *, va_list)
	{
		return UnicodeString();
	}
	virtual AsciiStringVec& getStringsWithLabelPrefix(AsciiString)
	{
		return m_strings;
	}
	virtual void initMapStringFile(const AsciiString&) {}

private:
	AsciiStringVec m_strings;
};

#if defined(_WIN64)
class TerminalReceiptTestEnvironment
{
public:
	bool set(const char *name, const char *value)
	{
		Saved saved;
		saved.name = name;
		const DWORD length = GetEnvironmentVariableA(name, 0, 0);
		saved.present = length != 0;
		if (saved.present)
		{
			std::vector<char> buffer(length);
			GetEnvironmentVariableA(name, &buffer[0], length);
			saved.value = &buffer[0];
		}
		m_saved.push_back(saved);
		return SetEnvironmentVariableA(name, value) != 0;
	}
	~TerminalReceiptTestEnvironment()
	{
		for (std::size_t index = m_saved.size(); index != 0; --index)
		{
			const Saved &saved = m_saved[index - 1];
			SetEnvironmentVariableA(saved.name.c_str(),
				saved.present ? saved.value.c_str() : 0);
		}
	}
private:
	struct Saved { std::string name, value; bool present; };
	std::vector<Saved> m_saved;
};

static void TestPerformanceReceiptTerminalAdmissions()
{
	using namespace rts::performance;
	// Exercise the real runtime owner hook without game initialization or any
	// publication. These process-local fixture values are always restored.
	TerminalReceiptTestEnvironment environment;
	const char *values[][2] = {
		{ "RTS_PERFORMANCE_ROLE", "performance-report" },
		{ "RTS_PERFORMANCE_RUN_ID", "terminal-owner-test-no-publication" },
		{ "RTS_PERFORMANCE_RUN_NONCE", "11111111-1111-4111-8111-111111111111" },
		{ "RTS_PERFORMANCE_COHORT_NONCE", "22222222-2222-4222-8222-222222222222" },
		{ "RTS_PERFORMANCE_COHORT_CREATED_UTC", "2026-01-01T00:00:00Z" },
		{ "RTS_PERFORMANCE_RECEIPT_DIR", "terminal-owner-test-no-publication" },
		{ "RTS_PERFORMANCE_SOURCE_COMMIT", "0123456789abcdef0123456789abcdef01234567" },
		{ "RTS_PERFORMANCE_ARTIFACT_SET_SHA256", "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA" },
		{ "RTS_PERFORMANCE_RUNTIME_MANIFEST_SHA256", "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB" },
		{ "RTS_PERFORMANCE_RUNTIME_CLOSURE_SHA256", "CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC" },
		{ "RTS_PERFORMANCE_FIXTURE_ID", "terminal-owner-fixture" },
		{ "RTS_PERFORMANCE_RAW_LOG_PATH", "terminal-owner-test-no-publication/raw.log" },
		{ "RTS_PERFORMANCE_TIMING_PATH", "terminal-owner-test-no-publication/timing.csv" },
		{ "RTS_PERFORMANCE_VERIFIER_BOUNDARY", "test-only-no-publication" },
		{ "RTS_PERFORMANCE_REFERENCE_MODE", "throughput-binding" },
		{ "RTS_PERFORMANCE_WORKLOAD_QUALIFICATION", "observed-only" },
		{ "RTS_PERFORMANCE_FIXTURE_KIND", "fresh-ai-map" },
		{ "RTS_PERFORMANCE_FIXTURE_SHA256", 0 },
		{ "RTS_PERFORMANCE_PLAYER_COUNT", 0 },
		{ "RTS_PERFORMANCE_UNIT_COUNT", 0 },
		{ "RTS_PERFORMANCE_SEED", 0 }
	};
	for (unsigned index = 0; index != sizeof(values) / sizeof(values[0]); ++index)
		CHECK(environment.set(values[index][0], values[index][1]));

	for (unsigned scenario = 0; scenario != 4; ++scenario)
	{
		PerformanceReceiptRuntime runtime;
		const bool begun = runtime.begin("fresh-ai-map", "");
		CHECK(begun);
		if (!begun) return;
		KernelPerformanceLedger &ledger = KernelPerformanceLedger::instance();
		const KernelPerformanceBatch retained =
			ledger.beginBatch(KERNEL_PERFORMANCE_STATUS, 0, 2, 1);
		CHECK(retained.valid());
		for (unsigned stage = 0; stage != KERNEL_PERFORMANCE_STAGE_COUNT; ++stage)
		{
			const KernelPerformanceInterval interval = ledger.beginInterval(retained,
				static_cast<KernelPerformanceStage>(stage));
			CHECK(interval.valid() && ledger.endInterval(interval));
		}
		// Missing CRC, unclean termination and rejected frame zero must not
		// seal admission. Only the fourth scenario is an accepted terminal.
		runtime.captureTerminalResult(scenario == 2 ? 0 : 2, 0x89ABCDEFU,
			scenario != 0, scenario != 1);
		const bool accepted = scenario == 3;
		KernelPerformanceBatchIdentity identity;
		CHECK(ledger.describeBatch(retained, identity) && identity.frame == 2);
		const KernelPerformanceBatch next =
			ledger.beginBatch(KERNEL_PERFORMANCE_STATUS, 0, 3, 2);
		CHECK(next.valid() != accepted);
		if (next.valid()) CHECK(ledger.endBatch(next, KERNEL_PERFORMANCE_NOT_ADMITTED));
		if (accepted)
		{
			// A repeated terminal callback must not reopen or replace the run.
			runtime.captureTerminalResult(3, 0x11111111U, true, true);
			const KernelPerformanceBatch repeated =
				ledger.beginBatch(KERNEL_PERFORMANCE_STATUS, 0, 4, 3);
			CHECK(!repeated.valid());
			if (repeated.valid()) CHECK(ledger.endBatch(repeated, KERNEL_PERFORMANCE_NOT_ADMITTED));
		}
		CHECK(ledger.endBatch(retained, KERNEL_PERFORMANCE_COMMITTED));
		const KernelPerformanceSnapshot timing = ledger.freeze();
		CHECK(timing.complete && timing.errors == 0 && timing.streamCount == 1);
		CHECK(timing.streams[0].attemptedBatches == (accepted ? 1U : 2U));
		CHECK(timing.streams[0].committedBatches == 1);
		// No Runtime::finish call: no raw file or receipt is fabricated. The
		// pure lifecycle cases below independently cover completed-frame/drain.
		KernelPerformanceReferenceLedger::instance().freeze();
	}
}

static void TestPerformanceReceiptOwnerLifecycle()
{
	PerformanceReceiptOwnerLifecycle idle;
	CHECK(!idle.begun() && !idle.finalized() && !idle.terminalResultKnown());
	CHECK(!idle.observeCompletedFrame(1));
	CHECK(!idle.captureTerminalResult(1, 0x12345678U));
	CHECK(!idle.finish(0, 0));

	PerformanceReceiptOwnerLifecycle complete;
	CHECK(complete.begin());
	CHECK(complete.begun() && !complete.begin());
	CHECK(!complete.observeCompletedFrame(0));
	CHECK(complete.observeCompletedFrame(1));
	CHECK(!complete.observeCompletedFrame(1));
	CHECK(complete.observeCompletedFrame(2));
	// The fresh-match victory event is frame 2; its real owner CRC was
	// computed at frame 3 before that completed-frame callback runs.
	const unsigned victoryFrame = 2;
	const unsigned actualCrcFrame = victoryFrame + 1;
	CHECK(complete.captureTerminalResult(actualCrcFrame, 0x89ABCDEFU));
	CHECK(complete.terminalResultKnown());
	CHECK(complete.terminalFrame() == actualCrcFrame);
	CHECK(complete.terminalFrame() != victoryFrame);
	CHECK(complete.terminalCrc() == 0x89ABCDEFU);
	CHECK(!complete.captureTerminalResult(4, 0x11111111U));
	CHECK(complete.observeCompletedFrame(actualCrcFrame));
	CHECK(!complete.observeCompletedFrame(0));
	CHECK(!complete.observeCompletedFrame(1));
	CHECK(!complete.observeCompletedFrame(4));
	CHECK(complete.lastCompletedFrame() == actualCrcFrame);
	CHECK(complete.finish(0, 0));
	CHECK(complete.finalized());
	CHECK(!complete.finish(0, 0));
	CHECK(!complete.begin());
	CHECK(!complete.observeCompletedFrame(4));
	CHECK(complete.terminalFrame() == actualCrcFrame &&
		complete.terminalCrc() == 0x89ABCDEFU);

	PerformanceReceiptOwnerLifecycle missingCompletedTerminal;
	CHECK(missingCompletedTerminal.begin());
	CHECK(missingCompletedTerminal.observeCompletedFrame(1));
	CHECK(missingCompletedTerminal.captureTerminalResult(2, 7));
	CHECK(!missingCompletedTerminal.finish(0, 0));
	CHECK(missingCompletedTerminal.finalized());
	CHECK(!missingCompletedTerminal.observeCompletedFrame(2));
	CHECK(!missingCompletedTerminal.finish(0, 0));

	PerformanceReceiptOwnerLifecycle missingTerminal;
	CHECK(missingTerminal.begin());
	CHECK(missingTerminal.observeCompletedFrame(1));
	CHECK(!missingTerminal.finish(0, 0));
	CHECK(missingTerminal.finalized());

	PerformanceReceiptOwnerLifecycle workerStillActive;
	CHECK(workerStillActive.begin());
	CHECK(workerStillActive.observeCompletedFrame(1));
	CHECK(workerStillActive.captureTerminalResult(1, 7));
	CHECK(!workerStillActive.finish(1, 0));
	CHECK(workerStillActive.finalized());
	CHECK(!workerStillActive.finish(0, 0));

	PerformanceReceiptOwnerLifecycle ownerCallbackPending;
	CHECK(ownerCallbackPending.begin());
	CHECK(ownerCallbackPending.observeCompletedFrame(1));
	CHECK(ownerCallbackPending.captureTerminalResult(1, 7));
	CHECK(!ownerCallbackPending.finish(0, 1));
	CHECK(ownerCallbackPending.finalized());
	CHECK(!ownerCallbackPending.finish(0, 0));

	PerformanceReceiptOwnerLifecycle incompleteRange;
	CHECK(incompleteRange.begin());
	CHECK(incompleteRange.observeCompletedFrame(1));
	CHECK(incompleteRange.observeCompletedFrame(3));
	CHECK(!incompleteRange.captureTerminalResult(0, 7));
	CHECK(!incompleteRange.captureTerminalResult(2, 7));
	CHECK(incompleteRange.captureTerminalResult(3, 7));
	CHECK(!incompleteRange.finish(0, 0));
	CHECK(incompleteRange.finalized());
	TestPerformanceReceiptTerminalAdmissions();
}
#endif

#if defined(_WIN64)
struct StableHealCommitProbe
{
	StableHealCommitProbe()
		: count(0), lifecycleInvalidated(FALSE),
		  secondObservedAfterInvalidation(FALSE)
	{
		objects[0] = nullptr;
		objects[1] = nullptr;
	}

	Object *objects[2];
	UnsignedInt count;
	Bool lifecycleInvalidated;
	Bool secondObservedAfterInvalidation;
};

static void RecordStableHealCommit(Object *object, void *context)
{
	StableHealCommitProbe *probe = static_cast<StableHealCommitProbe *>(context);
	if (probe->count >= 2)
		return;
	probe->objects[probe->count++] = object;
	if (probe->count == 1)
	{
		InvalidateLiveImmutableSpatialLifecycle();
		probe->lifecycleInvalidated = TRUE;
	}
	else
	{
		probe->secondObservedAfterInvalidation = probe->lifecycleInvalidated;
	}
}
#endif

#if defined(_WIN64)
// Only the external environment is substituted here. AudioEventRTS, GameAudio,
// NullAudioManager and XAudio2AudioManager are the linked production sources.
// Deny all file access, including localized asset probes, without using an
// installed game, a shared temporary directory, or user-profile files.
class LogicalAudioLocalFileSystem final : public LocalFileSystem
{
public:
	void init() override {}
	void reset() override {}
	void update() override {}
	File *openFile(const Char *, Int, size_t) override { CHECK(FALSE); return nullptr; }
	Bool doesFileExist(const Char *) const override { return FALSE; }
	void getFileListInDirectory(const AsciiString &, const AsciiString &,
		const AsciiString &, FilenameList &, Bool) const override { CHECK(FALSE); }
	Bool getFileInfo(const AsciiString &, FileInfo *) const override { return FALSE; }
	Bool createDirectory(AsciiString) override { CHECK(FALSE); return FALSE; }
	AsciiString normalizePath(const AsciiString &path) const override { return path; }
};

class LogicalAudioArchiveFileSystem final : public ArchiveFileSystem
{
public:
	void init() override {}
	void reset() override {}
	void update() override {}
	void postProcessLoad() override {}
	ArchiveFile *openArchiveFile(const Char *) override { CHECK(FALSE); return nullptr; }
	void closeArchiveFile(const Char *) override {}
	void closeAllArchiveFiles() override {}
	File *openFile(const Char *, Int, FileInstance) override { CHECK(FALSE); return nullptr; }
	void closeAllFiles() override {}
	Bool doesFileExist(const Char *, FileInstance) const override { return FALSE; }
	Bool loadBigFilesFromDirectory(AsciiString, AsciiString, Bool) override
	{
		CHECK(FALSE);
		return FALSE;
	}
};

class LogicalAudioEnvironment
{
public:
	LogicalAudioEnvironment() :
		m_previousAudio(TheAudio), m_previousFileSystem(TheFileSystem),
		m_previousLocal(TheLocalFileSystem), m_previousArchive(TheArchiveFileSystem)
	{
		TheFileSystem = &m_fileSystem;
		TheLocalFileSystem = &m_local;
		TheArchiveFileSystem = &m_archive;
	}

	~LogicalAudioEnvironment()
	{
		TheAudio = m_previousAudio;
		TheFileSystem = m_previousFileSystem;
		TheLocalFileSystem = m_previousLocal;
		TheArchiveFileSystem = m_previousArchive;
	}

private:
	FileSystem m_fileSystem;
	LogicalAudioLocalFileSystem m_local;
	LogicalAudioArchiveFileSystem m_archive;
	AudioManager *m_previousAudio;
	FileSystem *m_previousFileSystem;
	LocalFileSystem *m_previousLocal;
	ArchiveFileSystem *m_previousArchive;
};

class LogicalAudioEngineBackend final : public IXAudio2AudioEngineBackend
{
public:
	HRESULT open(CriticalErrorCallback, void *) noexcept override { return S_OK; }
	HRESULT start() noexcept override { return S_OK; }
	HRESULT createPcmVoice(std::unique_ptr<IXAudio2PcmVoiceBackend> &) noexcept override
	{
		// Admission never services a request or creates a physical audio voice.
		CHECK(FALSE);
		return E_FAIL;
	}
	HRESULT stop() noexcept override { return S_OK; }
	HRESULT close() noexcept override { return S_OK; }
};

static AudioEventInfo *ConfigureLogicalAudioFixture(AudioManager &manager, Real minimumVolume,
	AudioType soundType)
{
	TheAudio = &manager;
	manager.AudioManager::reset();
	AudioSettings *settings = manager.friend_getAudioSettings();
	settings->m_audioRoot = "native-logical-audio-fixture";
	settings->m_soundsFolder = "sounds";
	settings->m_soundsExtension = "wav";
	settings->m_minVolume = minimumVolume;

	AudioEventInfo *info = manager.newAudioEventInfo("logical-audio-seed");
	info->m_audioName = "logical-audio-seed";
	info->m_soundType = soundType;
	if (soundType == AT_Music || soundType == AT_Streaming)
	{
		info->m_filename = "logical-audio-track";
	}
	info->m_type = ST_WORLD;
	info->m_control = AC_RANDOM;
	info->m_priority = AP_NORMAL;
	info->m_volume = 1.0f;
	info->m_minVolume = 0.0f;
	info->m_volumeShift = -0.25f;
	info->m_pitchShiftMin = 0.9f;
	info->m_pitchShiftMax = 1.1f;
	info->m_delayMin = 0;
	info->m_delayMax = 10;
	info->m_limit = 0;
	info->m_loopCount = 1;
	info->m_lowPassFreq = 1.0f;
	info->m_minDistance = 0.0f;
	info->m_maxDistance = 100.0f;
	info->m_sounds.push_back("main-a");
	info->m_sounds.push_back("main-b");
	info->m_sounds.push_back("main-c");
	info->m_attackSounds.push_back("attack-a");
	info->m_attackSounds.push_back("attack-b");
	info->m_decaySounds.push_back("decay-a");
	info->m_decaySounds.push_back("decay-b");
	return info;
}

static void ConfigureLogicalAudioEvent(AudioEventRTS &event,
	const AudioEventInfo *info, Bool logical)
{
	event.setAudioEventInfo(info);
	event.setIsLogicalAudio(logical);
	// Player filtering is a separate contract. This avoids requiring a game
	// world, but does not bypass native range, capacity or event-volume culling.
	event.setUninterruptible(TRUE);
	event.setNextPlayPortion(PP_Sound);
}

enum LogicalAudioSettingCase
{
	LogicalAudioSetting_Enabled,
	LogicalAudioSetting_SoundOff,
	LogicalAudioSetting_Sound3DOff,
	LogicalAudioSetting_MusicOff,
	LogicalAudioSetting_SpeechOff
};

static AudioAffect GetLogicalAudioDisabledAffect(LogicalAudioSettingCase setting)
{
	switch (setting)
	{
		case LogicalAudioSetting_SoundOff: return AudioAffect_Sound;
		case LogicalAudioSetting_Sound3DOff: return AudioAffect_Sound3D;
		case LogicalAudioSetting_MusicOff: return AudioAffect_Music;
		case LogicalAudioSetting_SpeechOff: return AudioAffect_Speech;
		default: return static_cast<AudioAffect>(0);
	}
}

static AudioType GetLogicalAudioSettingType(LogicalAudioSettingCase setting)
{
	return setting == LogicalAudioSetting_MusicOff ? AT_Music
		: setting == LogicalAudioSetting_SpeechOff ? AT_Streaming : AT_SoundEffect;
}

static Bool IsLogicalAudioSettingPositional(LogicalAudioSettingCase setting)
{
	return setting == LogicalAudioSetting_Enabled
		|| setting == LogicalAudioSetting_Sound3DOff;
}

static UnsignedInt NullLogicalAudioSeed(UnsignedInt seed, Bool logical, Int &playingIndex,
	LogicalAudioSettingCase setting, Bool settingEnabled)
{
	NullAudioManager manager;
	// The real common/Null path culls this AFTER filename/play-info generation.
	// This provides a device-free RNG oracle without initializing SoundManager
	// or changing any event methods, even when native rejects before queueing.
	const AudioType soundType = GetLogicalAudioSettingType(setting);
	AudioEventInfo *info = ConfigureLogicalAudioFixture(manager, 2.0f, soundType);
	Coord3D nearPosition = { 1.0f, 0.0f, 0.0f };
	AudioEventRTS event(info->m_audioName);
	if (IsLogicalAudioSettingPositional(setting))
	{
		event.setPosition(&nearPosition);
	}
	ConfigureLogicalAudioEvent(event, info, logical);
	const AudioAffect disabledAffect = GetLogicalAudioDisabledAffect(setting);
	if (disabledAffect != static_cast<AudioAffect>(0))
	{
		manager.setOn(settingEnabled, disabledAffect);
	}
	InitRandom(seed);
	const AudioHandle result = manager.addAudioEvent(&event);
	CHECK(result == (settingEnabled ? AHSV_Muted : AHSV_NoSound));
	playingIndex = event.getPlayingAudioIndex();
	if (soundType == AT_SoundEffect
		&& (settingEnabled || RETAIL_COMPATIBLE_CRC))
	{
		CHECK(playingIndex >= 0 && playingIndex < 3);
	}
	else
	{
		CHECK(playingIndex == -1);
	}
	return GetGameLogicRandomSeedCRC();
}

enum LogicalAudioAdmissionCase
{
	LogicalAudio_Near,
	LogicalAudio_Far,
	LogicalAudio_Capacity,
	LogicalAudio_Muted,
	LogicalAudio_Closed
};

static void CheckNativeLogicalAudioSeed(UnsignedInt seed, Bool logical,
	LogicalAudioAdmissionCase admission, UnsignedInt expectedCRC, Int expectedIndex)
{
	XAudio2AudioService service(std::make_unique<LogicalAudioEngineBackend>());
	AudioAssetCatalog assets;
	XAudio2AudioManager manager(&service, &assets);
	AudioEventInfo *info = ConfigureLogicalAudioFixture(manager, 0.01f, AT_SoundEffect);
	manager.setChannelLimitsForTest(1, 1, 1);
	manager.openDevice();
	CHECK(manager.isOpen());
	Coord3D position = { 1.0f, 0.0f, 0.0f };
	if (admission == LogicalAudio_Far)
	{
		position.x = 200.0f;
	}
	if (admission == LogicalAudio_Capacity)
	{
		AudioEventRTS occupyingEvent(info->m_audioName, &position);
		ConfigureLogicalAudioEvent(occupyingEvent, info, FALSE);
		CHECK(manager.addAudioEvent(&occupyingEvent) >= AHSV_FirstHandle);
		CHECK(manager.getPendingAudioRequestCount() == 1);
		CHECK(manager.getNumAvailable3DSamples() == 0);
	}
	if (admission == LogicalAudio_Muted)
	{
		manager.setAudioEventVolumeOverride(info->m_audioName, 0.0f);
	}
	if (admission == LogicalAudio_Closed)
	{
		manager.closeDevice();
		CHECK(!manager.isOpen());
	}

	AudioEventRTS event(info->m_audioName, &position);
	ConfigureLogicalAudioEvent(event, info, logical);
	InitRandom(seed); // The capacity occupant must not influence this comparison.
	const AudioHandle result = manager.addAudioEvent(&event);
	const UnsignedInt actualCRC = GetGameLogicRandomSeedCRC();
	if (actualCRC != expectedCRC)
	{
		printf("Logical audio seed mismatch: seed=%u logical=%d admission=%d null=%u native=%u\n",
			seed, logical, admission, expectedCRC, actualCRC);
	}
	CHECK(actualCRC == expectedCRC);
#if RETAIL_COMPATIBLE_CRC
	if (logical)
	{
		CHECK(event.getPlayingAudioIndex() == expectedIndex);
	}
#else
	(void)expectedIndex;
#endif
	if (admission == LogicalAudio_Near)
	{
		CHECK(result >= AHSV_FirstHandle);
	}
	else
	{
		CHECK(result == (admission == LogicalAudio_Far ? AHSV_NotForLocal
			: admission == LogicalAudio_Muted ? AHSV_Muted : AHSV_NoSound));
	}
	CHECK(manager.getPendingAudioRequestCount()
		== (admission == LogicalAudio_Near || admission == LogicalAudio_Capacity ? 1U : 0U));
	CHECK(manager.getActiveAudioCount() == 0);
}

static void CheckNativeLogicalAudioSettingSeed(UnsignedInt seed,
	LogicalAudioSettingCase setting, Bool settingEnabled, UnsignedInt expectedCRC,
	Int expectedIndex)
{
	XAudio2AudioService service(std::make_unique<LogicalAudioEngineBackend>());
	AudioAssetCatalog assets;
	XAudio2AudioManager manager(&service, &assets);
	const AudioType soundType = GetLogicalAudioSettingType(setting);
	AudioEventInfo *info = ConfigureLogicalAudioFixture(manager, 0.01f, soundType);
	manager.setChannelLimitsForTest(1, 1, 1);
	manager.openDevice();
	CHECK(manager.isOpen());
	Coord3D position = { 1.0f, 0.0f, 0.0f };
	AudioEventRTS event(info->m_audioName);
	if (IsLogicalAudioSettingPositional(setting))
	{
		event.setPosition(&position);
	}
	ConfigureLogicalAudioEvent(event, info, TRUE);
	const AudioAffect disabledAffect = GetLogicalAudioDisabledAffect(setting);
	CHECK(disabledAffect != static_cast<AudioAffect>(0));
	manager.setOn(settingEnabled, disabledAffect);
	InitRandom(seed);
	const AudioHandle result = manager.addAudioEvent(&event);
	const UnsignedInt actualCRC = GetGameLogicRandomSeedCRC();
	if (actualCRC != expectedCRC)
	{
		printf("Logical audio setting seed mismatch: seed=%u setting=%d null=%u native=%u\n",
			seed, setting, expectedCRC, actualCRC);
	}
	CHECK(actualCRC == expectedCRC);
#if RETAIL_COMPATIBLE_CRC
	CHECK(event.getPlayingAudioIndex() == expectedIndex);
#else
	(void)expectedIndex;
#endif
	if (settingEnabled)
	{
		CHECK(result >= AHSV_FirstHandle);
		CHECK(manager.getPendingAudioRequestCount() == 1);
	}
	else
	{
		CHECK(result == AHSV_NoSound);
		CHECK(manager.getPendingAudioRequestCount() == 0);
	}
	CHECK(manager.getActiveAudioCount() == 0);
}

static void TestNativeLogicalAudioSeed()
{
	LogicalAudioEnvironment environment;
	const UnsignedInt seeds[] = { 0x01234567U, 0x89abcdefU };
	for (Int seedIndex = 0; seedIndex < 2; ++seedIndex)
	{
		for (Int logical = 0; logical < 2; ++logical)
		{
			InitRandom(seeds[seedIndex]);
			const UnsignedInt initialCRC = GetGameLogicRandomSeedCRC();
			Int expectedIndex = -1;
			const UnsignedInt expectedCRC = NullLogicalAudioSeed(seeds[seedIndex], logical,
				expectedIndex, LogicalAudioSetting_Enabled, TRUE);
#if RETAIL_COMPATIBLE_CRC
			CHECK(logical ? expectedCRC != initialCRC : expectedCRC == initialCRC);
#else
			CHECK(expectedCRC == initialCRC);
#endif
			for (Int admission = LogicalAudio_Near; admission <= LogicalAudio_Closed; ++admission)
			{
				CheckNativeLogicalAudioSeed(seeds[seedIndex], logical,
					static_cast<LogicalAudioAdmissionCase>(admission), expectedCRC, expectedIndex);
			}
			if (logical)
			{
				for (Int setting = LogicalAudioSetting_SoundOff;
					setting <= LogicalAudioSetting_SpeechOff; ++setting)
				{
					const LogicalAudioSettingCase settingCase =
						static_cast<LogicalAudioSettingCase>(setting);
					Int expectedEnabledIndex = -1;
					Int expectedDisabledIndex = -1;
					const UnsignedInt expectedEnabledCRC = NullLogicalAudioSeed(
						seeds[seedIndex], TRUE, expectedEnabledIndex, settingCase, TRUE);
					const UnsignedInt expectedDisabledCRC = NullLogicalAudioSeed(
						seeds[seedIndex], TRUE, expectedDisabledIndex, settingCase, FALSE);
#if RETAIL_COMPATIBLE_CRC
					CHECK(expectedEnabledCRC != initialCRC);
					CHECK(expectedDisabledCRC != initialCRC);
#else
					CHECK(expectedEnabledCRC == initialCRC);
					CHECK(expectedDisabledCRC == initialCRC);
#endif
					CHECK(expectedDisabledCRC == expectedEnabledCRC);
					CheckNativeLogicalAudioSettingSeed(seeds[seedIndex], settingCase, TRUE,
						expectedEnabledCRC, expectedEnabledIndex);
					CheckNativeLogicalAudioSettingSeed(seeds[seedIndex], settingCase, FALSE,
						expectedDisabledCRC, expectedDisabledIndex);
				}
			}
		}
	}
}
#endif

static void TestTextureLoadQueuePublication()
{
	SynchronizedTextureLoadTaskListClass queue;
	TextureLoadTaskClass lowPending;
	TextureLoadTaskClass readyFirst;
	TextureLoadTaskClass readySecond;
	TextureLoadTaskClass highPending;

	queue.Push_Back(&lowPending);
	CHECK(readyFirst.Begin_Async_Prepare());
	readyFirst.Set_State(TextureLoadTaskClass::STATE_LOAD_MIPMAP);
	queue.Publish_Completed(&readyFirst);
	CHECK(readySecond.Begin_Async_Prepare());
	readySecond.Set_State(TextureLoadTaskClass::STATE_LOAD_COMPLETE);
	queue.Publish_Failed(&readySecond);
	highPending.Set_Priority(TextureLoadTaskClass::PRIORITY_HIGH);
	queue.Push_Front(&highPending);

	CHECK(readyFirst.Is_Async_Prepare_Complete());
	CHECK(readySecond.Is_Async_Prepare_Complete());
	CHECK(readySecond.Get_State() == TextureLoadTaskClass::STATE_LOAD_MIPMAP);
	CHECK(queue.Pop_Front() == &highPending);
	CHECK(queue.Pop_Front() == &readyFirst);
	CHECK(queue.Pop_Front() == &readySecond);
	CHECK(queue.Pop_Front() == &lowPending);
	CHECK(queue.Is_Empty());

	TextureLoadTaskClass promotedReady;
	TextureLoadTaskClass pendingAfterPromotion;
	queue.Push_Back(&pendingAfterPromotion);
	CHECK(promotedReady.Begin_Async_Prepare());
	promotedReady.Set_State(TextureLoadTaskClass::STATE_LOAD_MIPMAP);
	queue.Publish_Completed(&promotedReady);
	CHECK(queue.Promote_Prepare_Job(&promotedReady));
	CHECK(promotedReady.Get_Priority() == TextureLoadTaskClass::PRIORITY_HIGH);
	CHECK(queue.Pop_Front() == &promotedReady);
	CHECK(queue.Pop_Front() == &pendingAfterPromotion);

	TextureLoadTaskClass promotedBeforePublication;
	TextureLoadTaskClass lowReady;
	CHECK(lowReady.Begin_Async_Prepare());
	lowReady.Set_State(TextureLoadTaskClass::STATE_LOAD_MIPMAP);
	queue.Publish_Completed(&lowReady);
	promotedBeforePublication.Set_Priority(TextureLoadTaskClass::PRIORITY_HIGH);
	CHECK(promotedBeforePublication.Begin_Async_Prepare());
	promotedBeforePublication.Set_State(TextureLoadTaskClass::STATE_LOAD_MIPMAP);
	queue.Publish_Completed(&promotedBeforePublication);
	CHECK(queue.Pop_Front() == &promotedBeforePublication);
	CHECK(queue.Pop_Front() == &lowReady);

	TextureLoadTaskClass removableReady;
	CHECK(removableReady.Begin_Async_Prepare());
	removableReady.Set_State(TextureLoadTaskClass::STATE_LOAD_MIPMAP);
	queue.Publish_Completed(&removableReady);
	queue.Remove(&removableReady);
	CHECK(queue.Is_Empty());

	TextureLoadTaskClass backReady;
	CHECK(backReady.Begin_Async_Prepare());
	backReady.Set_State(TextureLoadTaskClass::STATE_LOAD_MIPMAP);
	queue.Publish_Completed(&backReady);
	CHECK(queue.Pop_Back() == &backReady);
	CHECK(queue.Is_Empty());
}

static void TestNetworkValidation()
{
	WrappedCommandMetadata metadata;
	metadata.playerID = 1;
	metadata.chunkNumber = 0;
	metadata.numChunks = 1;
	metadata.totalDataLength = 1024;
	metadata.dataLength = 128;
	metadata.dataOffset = 0;

	CHECK(IsValidWrappedCommandMetadata(metadata));

	metadata.numChunks = 0;
	CHECK(!IsValidWrappedCommandMetadata(metadata));

	metadata.numChunks = 1;
	metadata.totalDataLength = MAX_WRAPPED_COMMAND_SIZE + 1;
	CHECK(!IsValidWrappedCommandMetadata(metadata));

	CHECK(!IsValidNetworkPayloadLength(4096, 16, MAX_WRAPPED_COMMAND_SIZE));

	UnsignedInt chunkOffsets[2] = { 0, 4 };
	UnsignedInt chunkLengths[2] = { 4, 4 };
	CHECK(IsCompleteWrappedCommandLayout(chunkOffsets, chunkLengths, 2, 8));

	chunkOffsets[1] = 5;
	CHECK(!IsCompleteWrappedCommandLayout(chunkOffsets, chunkLengths, 2, 8));

	chunkOffsets[1] = 3;
	CHECK(!IsCompleteWrappedCommandLayout(chunkOffsets, chunkLengths, 2, 8));

	CHECK(CanTrackWrappedCommand(0, 0, 0, 128));
	CHECK(!CanTrackWrappedCommand(MAX_WRAPPED_COMMAND_NODES, 0, 0, 128));
	CHECK(!CanTrackWrappedCommand(0, MAX_WRAPPED_COMMAND_NODES_PER_PLAYER, 0, 128));
	CHECK(!CanTrackWrappedCommand(0, 0, MAX_WRAPPED_COMMAND_MEMORY, 128));
	CHECK(!CanTrackWrappedCommand(0, 0, MAX_WRAPPED_COMMAND_MEMORY + 1, 1));

	CHECK(!IsWrappedCommandExpired(1000, 1000));
	CHECK(IsWrappedCommandExpired(1000 + WRAPPED_COMMAND_IDLE_TIMEOUT, 1000));
	CHECK(IsWrappedCommandExpired(10, 10U - WRAPPED_COMMAND_IDLE_TIMEOUT));

	CHECK(IsValidExternalBuffer("x", 1, 1, 1024));
	CHECK(!IsValidExternalBuffer(nullptr, 1, 1, 1024));
	CHECK(!IsValidExternalBuffer("", 0, 1, 1024));
	CHECK(!IsValidExternalBuffer("x", 1025, 1, 1024));

	CHECK(IsValidRunAheadFrameRate(1));
	CHECK(!IsValidRunAheadFrameRate(0));

	UnsignedInt totalArguments = 0;
	size_t payloadBytes = 0;
	CHECK(TryAccumulateGameMessageArguments(ARGUMENTDATATYPE_INTEGER, 250, totalArguments, payloadBytes));
	CHECK(totalArguments == 250);
	CHECK(payloadBytes == 250 * sizeof(Int));
	CHECK(!TryAccumulateGameMessageArguments(ARGUMENTDATATYPE_INTEGER, 6, totalArguments, payloadBytes));
	CHECK(!TryAccumulateGameMessageArguments(ARGUMENTDATATYPE_UNKNOWN, 1, totalArguments, payloadBytes));
	CHECK(!TryAccumulateGameMessageArguments(ARGUMENTDATATYPE_INTEGER, 0, totalArguments, payloadBytes));
}

static void TestPacketRouterFallbackSelection()
{
	UnsignedInt fallback[MAX_SLOTS];
	for (UnsignedInt i = 0; i < MAX_SLOTS; ++i)
		fallback[i] = static_cast<UnsignedInt>(-1);

	fallback[0] = 1;
	fallback[1] = 3;
	fallback[2] = 6;
	CHECK(FindNextPacketRouterSlot(fallback, 1) == 3);
	CHECK(FindNextPacketRouterSlot(fallback, 3) == 6);
	CHECK(FindNextPacketRouterSlot(fallback, 6) == 1);
	CHECK(FindNextPacketRouterSlot(fallback, 4) == static_cast<UnsignedInt>(-1));

	fallback[1] = static_cast<UnsignedInt>(-1);
	fallback[2] = static_cast<UnsignedInt>(-1);
	CHECK(FindNextPacketRouterSlot(fallback, 1) == static_cast<UnsignedInt>(-1));

	CHECK(IsValidPacketRouterSlot(1));
	CHECK(!IsValidPacketRouterSlot(MAX_SLOTS));
	CHECK(!IsValidPacketRouterSlot(static_cast<UnsignedInt>(-1)));
}

static void TestGameCommandParsing()
{
	UnsignedByte truncatedDescriptors[sizeof(Int) + sizeof(UnsignedByte)] = { 0 };
	size_t size = 0;
	size += network::writePrimitive(truncatedDescriptors + size, (Int)GameMessage::MSG_SELECTED_GROUP_COMMAND);
	size += network::writePrimitive(truncatedDescriptors + size, (UnsignedByte)255);
	NetworkGameMessageLayout layout;
	CHECK(!TryParseNetworkGameMessageLayout(truncatedDescriptors, size, layout));

	UnsignedByte invalidCount[sizeof(Int) + 3 * sizeof(UnsignedByte)] = { 0 };
	size = 0;
	size += network::writePrimitive(invalidCount + size, (Int)GameMessage::MSG_SELECTED_GROUP_COMMAND);
	size += network::writePrimitive(invalidCount + size, (UnsignedByte)1);
	size += network::writePrimitive(invalidCount + size, (UnsignedByte)ARGUMENTDATATYPE_INTEGER);
	size += network::writePrimitive(invalidCount + size, (UnsignedByte)0);
	CHECK(!TryParseNetworkGameMessageLayout(invalidCount, size, layout));

	UnsignedByte truncatedPayload[sizeof(Int) + 3 * sizeof(UnsignedByte)] = { 0 };
	size = 0;
	size += network::writePrimitive(truncatedPayload + size, (Int)GameMessage::MSG_SELECTED_GROUP_COMMAND);
	size += network::writePrimitive(truncatedPayload + size, (UnsignedByte)1);
	size += network::writePrimitive(truncatedPayload + size, (UnsignedByte)ARGUMENTDATATYPE_INTEGER);
	size += network::writePrimitive(truncatedPayload + size, (UnsignedByte)1);
	CHECK(!TryParseNetworkGameMessageLayout(truncatedPayload, size, layout));

	UnsignedByte invalidMessageType[sizeof(Int) + sizeof(UnsignedByte)] = { 0 };
	size = 0;
	size += network::writePrimitive(invalidMessageType + size, (Int)GameMessage::MSG_INVALID);
	size += network::writePrimitive(invalidMessageType + size, (UnsignedByte)0);
	CHECK(!TryParseNetworkGameMessageLayout(invalidMessageType, size, layout));

	UnsignedByte valid[sizeof(Int) + 3 * sizeof(UnsignedByte) + sizeof(Int)] = { 0 };
	size = 0;
	size += network::writePrimitive(valid + size, (Int)GameMessage::MSG_SELECTED_GROUP_COMMAND);
	size += network::writePrimitive(valid + size, (UnsignedByte)1);
	size += network::writePrimitive(valid + size, (UnsignedByte)ARGUMENTDATATYPE_INTEGER);
	size += network::writePrimitive(valid + size, (UnsignedByte)1);
	size += network::writePrimitive(valid + size, (Int)42);
	CHECK(TryParseNetworkGameMessageLayout(valid, size, layout));
	CHECK(layout.messageType == GameMessage::MSG_SELECTED_GROUP_COMMAND);
	CHECK(layout.argumentTypeCount == 1);
	CHECK(layout.argumentTypes[0] == ARGUMENTDATATYPE_INTEGER);
	CHECK(layout.argumentCounts[0] == 1);
	CHECK(layout.payloadBytes == sizeof(Int));
}

class StackNetGameCommandMsg : public NetGameCommandMsg
{
public:
	virtual ~StackNetGameCommandMsg() {}
};

class StackNetCommandRef : public NetCommandRef
{
public:
	StackNetCommandRef(NetCommandMsg *msg) : NetCommandRef(msg) {}
	virtual ~StackNetCommandRef() {}
};

static void TestMalformedGameCommandDeserialization()
{
	UnsignedByte truncatedDescriptors[sizeof(Int) + sizeof(UnsignedByte)] = { 0 };
	size_t size = 0;
	size += network::writePrimitive(truncatedDescriptors + size, (Int)GameMessage::MSG_SELECTED_GROUP_COMMAND);
	size += network::writePrimitive(truncatedDescriptors + size, (UnsignedByte)255);

	StackNetGameCommandMsg msg;
	msg.setPlayerID(1);
	StackNetCommandRef ref(&msg);
	CHECK(NetPacketGameCommandData::readMessage(ref, NetPacketBuf(truncatedDescriptors, size)) == size);
	CHECK(msg.getPlayerID() == MAX_SLOTS);
	CHECK(msg.getGameMessageType() == GameMessage::MSG_INVALID);
}

static void TestWrappedCommandRequiresCompleteWireRecord()
{
	UnsignedByte data[sizeof(NetPacketGameCommandBase::CommandBase) + sizeof(Int) + sizeof(UnsignedByte) + 1] = { 0 };
	NetPacketGameCommandBase::CommandBase base;
	base.commandType.commandType = static_cast<UnsignedByte>(NETCOMMANDTYPE_GAMECOMMAND);
	base.frame.frame = 0;
	base.relay.relay = 0;
	base.playerId.playerId = 0;
	base.commandId.commandId = 1;

	size_t size = network::writeObject(data, base);
	size += network::writePrimitive(data + size, static_cast<Int>(GameMessage::MSG_SELECTED_GROUP_COMMAND));
	size += network::writePrimitive(data + size, static_cast<UnsignedByte>(0));

	NetCommandRef *valid = NetPacket::ConstructNetCommandMsgFromRawData(data, static_cast<UnsignedInt>(size));
	CHECK(valid != nullptr);
	if (valid != nullptr)
		deleteInstance(valid);

	NetCommandRef *truncated = NetPacket::ConstructNetCommandMsgFromRawData(data, static_cast<UnsignedInt>(size - 1));
	CHECK(truncated == nullptr);
	if (truncated != nullptr)
		deleteInstance(truncated);

	NetCommandRef *trailing = NetPacket::ConstructNetCommandMsgFromRawData(data, static_cast<UnsignedInt>(size + 1));
	CHECK(trailing == nullptr);
	if (trailing != nullptr)
		deleteInstance(trailing);

	network::writePrimitive(data + sizeof(NetPacketGameCommandBase::CommandBase),
		static_cast<Int>(GameMessage::MSG_INVALID));
	NetCommandRef *invalid = NetPacket::ConstructNetCommandMsgFromRawData(data, static_cast<UnsignedInt>(size));
	CHECK(invalid == nullptr);
	if (invalid != nullptr)
		deleteInstance(invalid);
}

static void TestWrappedCommandRejectsMalformedHeader()
{
	const UnsignedByte unexpectedField[] = { '?' };
	NetCommandRef *unexpected = NetPacket::ConstructNetCommandMsgFromRawData(
		unexpectedField, static_cast<UnsignedInt>(sizeof(unexpectedField)));
	CHECK(unexpected == nullptr);
	if (unexpected != nullptr)
		deleteInstance(unexpected);

	UnsignedByte unknownCommand[sizeof(NetPacketCommandTypeField) + sizeof(NetPacketDataField)] = { 0 };
	NetPacketCommandTypeField commandType;
	commandType.commandType = static_cast<UnsignedByte>(NETCOMMANDTYPE_UNKNOWN);
	NetPacketDataField dataHeader;
	size_t size = network::writeObject(unknownCommand, commandType);
	size += network::writeObject(unknownCommand + size, dataHeader);
	NetCommandRef *unknown = NetPacket::ConstructNetCommandMsgFromRawData(
		unknownCommand, static_cast<UnsignedInt>(size));
	CHECK(unknown == nullptr);
	if (unknown != nullptr)
		deleteInstance(unknown);
}

static NetWrapperCommandMsg *CreateWrapperMessage(UnsignedByte playerID, UnsignedShort commandID,
	UnsignedInt chunkNumber, UnsignedInt numChunks, UnsignedInt totalLength, UnsignedInt dataOffset)
{
	NetWrapperCommandMsg *msg = newInstance(NetWrapperCommandMsg)();
	msg->setPlayerID(playerID);
	msg->setWrappedCommandID(commandID);
	msg->setChunkNumber(chunkNumber);
	msg->setNumChunks(numChunks);
	msg->setTotalDataLength(totalLength);
	msg->setDataOffset(dataOffset);
	NetCommandDataChunk data(1);
	data.data()[0] = static_cast<UnsignedByte>(commandID);
	msg->setData(data);
	return msg;
}

static Bool ProcessWrapper(NetCommandWrapperList &list, NetWrapperCommandMsg *msg)
{
	NetCommandRef *ref = NEW_NETCOMMANDREF(msg);
	msg->detach();
	const Bool accepted = list.processWrapper(ref);
	deleteInstance(ref);
	return accepted;
}

static void TestWrapperLifecycle()
{
	NetCommandWrapperList *list = newInstance(NetCommandWrapperList)();
	CHECK(ProcessWrapper(*list, CreateWrapperMessage(1, 1, 0, 2, 3, 0)));
	CHECK(list->getNodeCount() == 1);
	const UnsignedInt firstAllocation = list->getAllocatedBytes();

	CHECK(ProcessWrapper(*list, CreateWrapperMessage(1, 1, 0, 2, 3, 0)));
	CHECK(list->getNodeCount() == 1);
	CHECK(list->getAllocatedBytes() == firstAllocation);

	CHECK(!ProcessWrapper(*list, CreateWrapperMessage(1, 1, 0, 2, 3, 1)));
	NetWrapperCommandMsg *conflictingData = CreateWrapperMessage(1, 1, 0, 2, 3, 0);
	NetCommandDataChunk replacementData(1);
	replacementData.data()[0] = 99;
	conflictingData->setData(replacementData);
	CHECK(!ProcessWrapper(*list, conflictingData));
	NetWrapperCommandMsg *conflictingLength = CreateWrapperMessage(1, 1, 0, 2, 3, 0);
	NetCommandDataChunk longerData(2);
	longerData.data()[0] = 1;
	longerData.data()[1] = 1;
	conflictingLength->setData(longerData);
	CHECK(!ProcessWrapper(*list, conflictingLength));
	CHECK(list->getNodeCount() == 1);
	CHECK(list->getAllocatedBytes() == firstAllocation);

	// Active transfer metadata is immutable, preventing allocation churn.
	CHECK(!ProcessWrapper(*list, CreateWrapperMessage(1, 1, 0, 3, 3, 0)));
	CHECK(list->getNodeCount() == 1);
	CHECK(list->getAllocatedBytes() == firstAllocation);

	// Once expired, the command ID can be reused with new metadata.
	list->purgeExpired(timeGetTime() + WRAPPED_COMMAND_IDLE_TIMEOUT);
	CHECK(list->getNodeCount() == 0);
	CHECK(ProcessWrapper(*list, CreateWrapperMessage(1, 1, 0, 3, 3, 0)));
	CHECK(list->getNodeCount() == 1);

	list->reset();
	for (UnsignedShort commandID = 0; commandID < MAX_WRAPPED_COMMAND_NODES_PER_PLAYER; ++commandID)
		CHECK(ProcessWrapper(*list, CreateWrapperMessage(2, commandID, 0, 2, 2, 0)));
	CHECK(!ProcessWrapper(*list,
		CreateWrapperMessage(2, MAX_WRAPPED_COMMAND_NODES_PER_PLAYER, 0, 2, 2, 0)));
	CHECK(list->getNodeCount() == MAX_WRAPPED_COMMAND_NODES_PER_PLAYER);
	list->removeForPlayer(2);
	CHECK(list->getNodeCount() == 0);
	CHECK(list->getAllocatedBytes() == 0);

	// A complete but malformed reconstructed command is discarded safely.
	CHECK(ProcessWrapper(*list, CreateWrapperMessage(3, 9, 0, 1, 1, 0)));
	NetCommandList *ready = list->getReadyCommands();
	CHECK(ready->length() == 0);
	CHECK(list->getNodeCount() == 0);
	deleteInstance(ready);
	deleteInstance(list);
}

static void TestStringConversionAndZeroLengthReads()
{
	CHECK(MultiByteToWideCharSingleLine("alpha\nbeta\r") == L"alpha beta ");
	CHECK(MultiByteToWideCharSingleLine(nullptr).empty());
	CHECK(WideCharStringToMultiByte(L"snowman \x2603") == "snowman \xE2\x98\x83");
	CHECK(WideCharStringToMultiByte(nullptr).empty());
	CHECK(network::readBytes(nullptr, 0, NetPacketBuf(nullptr, 0)) == 0);
}

static void TestNetworkReceiveBudget()
{
	CHECK(ShouldReceiveNetworkMessage(0, TRUE));
	CHECK(ShouldReceiveNetworkMessage(MAX_MESSAGES - 1, TRUE));
	CHECK(!ShouldReceiveNetworkMessage(MAX_MESSAGES, TRUE));
	CHECK(!ShouldReceiveNetworkMessage(0, FALSE));
}

static ULONGLONG FileTimeToTicks(const FILETIME &fileTime)
{
	ULARGE_INTEGER ticks;
	ticks.LowPart = fileTime.dwLowDateTime;
	ticks.HighPart = fileTime.dwHighDateTime;
	return ticks.QuadPart;
}

static void TestFrameRateLimitCpuUsage()
{
	FILETIME createTime;
	FILETIME exitTime;
	FILETIME kernelStart;
	FILETIME userStart;
	FILETIME kernelEnd;
	FILETIME userEnd;
	LARGE_INTEGER frequency;
	LARGE_INTEGER wallStart;
	LARGE_INTEGER wallEnd;

	if (!GetProcessTimes(GetCurrentProcess(), &createTime, &exitTime, &kernelStart, &userStart) ||
		!QueryPerformanceFrequency(&frequency) || !QueryPerformanceCounter(&wallStart))
	{
		CHECK(FALSE);
		return;
	}

	FrameRateLimit limiter;
	for (Int i = 0; i < 240; ++i)
		limiter.wait(480);

	if (!QueryPerformanceCounter(&wallEnd) ||
		!GetProcessTimes(GetCurrentProcess(), &createTime, &exitTime, &kernelEnd, &userEnd))
	{
		CHECK(FALSE);
		return;
	}

	const double wallSeconds = static_cast<double>(wallEnd.QuadPart - wallStart.QuadPart) / frequency.QuadPart;
	const Int64 cpuTicks =
		static_cast<Int64>(FileTimeToTicks(kernelEnd)) - static_cast<Int64>(FileTimeToTicks(kernelStart)) +
		static_cast<Int64>(FileTimeToTicks(userEnd)) - static_cast<Int64>(FileTimeToTicks(userStart));
	const double cpuSeconds = static_cast<double>(cpuTicks) / 10000000.0;
	const double cpuRatio = cpuSeconds / wallSeconds;
	printf("Frame limiter CPU ratio at 480 FPS: %.3f\n", cpuRatio);
	CHECK(wallSeconds >= 0.45);
	// Leave ample headroom for transient hosted-runner preemption while still
	// catching pathological stalls in the frame limiter.
	CHECK(wallSeconds < 1.50);
	CHECK(cpuRatio < 0.60);
}

static void TestFrameRateLimitWaitCalculation()
{
	CHECK(FrameRateLimit::calculateCoarseWaitTicks(1000, 200) == 800);
	CHECK(FrameRateLimit::calculateCoarseWaitTicks(200, 200) == 0);
	CHECK(FrameRateLimit::calculateCoarseWaitTicks(100, 200) == 0);
	CHECK(FrameRateLimit::calculateCoarseWaitTicks(-1, 200) == 0);
}

static void TestSkirmishAILivenessPolicies()
{
	CHECK(ShouldUseSkirmishAILivenessRecovery(false, false));
	CHECK(!ShouldUseSkirmishAILivenessRecovery(true, false));
	CHECK(ShouldUseSkirmishAILivenessRecovery(true, true));

	CHECK(GetPathQueueRetryDelay(true) == 0);
	CHECK(GetPathQueueRetryDelay(false) == 1);

	CHECK(IsSkirmishWaypointCandidateBetter(false, 0, false, 0.0f, 0, false, 0.0f));
	CHECK(IsSkirmishWaypointCandidateBetter(true, 0, false, 100.0f, 2, true, 400.0f));
	CHECK(!IsSkirmishWaypointCandidateBetter(true, 2, true, 400.0f, 0, false, 100.0f));
	CHECK(IsSkirmishWaypointCandidateBetter(true, 2, true, 400.0f, 2, true, 100.0f));
	CHECK(IsSkirmishWaypointCandidateBetter(true, 0, false, 100.0f, 1, false, 400.0f));
	CHECK(GetSkirmishWaypointFallbackPriority(false, false, 1) == 2);
	CHECK(GetSkirmishWaypointFallbackPriority(true, true, 1) == 1);
	CHECK(GetSkirmishWaypointFallbackPriority(true, true, 2) == 0);
	CHECK(GetSkirmishWaypointFallbackPriority(true, false, 0) == 0);

	CHECK(IsWorkOrderFactoryQueueValid(true, true, 1));
	CHECK(!IsWorkOrderFactoryQueueValid(false, true, 1));
	CHECK(!IsWorkOrderFactoryQueueValid(true, false, 1));
	CHECK(!IsWorkOrderFactoryQueueValid(true, true, 0));

	CHECK(IsUsableSupplyCenter(true, false));
	CHECK(!IsUsableSupplyCenter(false, false));
	CHECK(!IsUsableSupplyCenter(true, true));
}

static SkirmishAIRecoveryPolicyInput MakeSkirmishAIRecoveryPolicyInput()
{
	SkirmishAIRecoveryPolicyInput input;
	input.enabled = true;
	input.everCompleted = true;
	input.hasPrimaryCommandCenter = false;
	input.hasConstruction = false;
	input.hasBuilder = false;
	input.builderQueued = false;
	input.builderQueuePaid = false;
	input.hasBuilderFactory = true;
	input.noBuilderPath = false;
	input.builderAffordable = true;
	input.commandCenterAffordable = true;
	input.placementReady = true;
	input.commandCenterCost = 1200;
	input.builderCost = 400;
	input.protectedReserve = 300;
	return input;
}

static SkirmishStrategyMetrics MakeSkirmishStrategyMetrics()
{
	SkirmishStrategyMetrics metrics;
	metrics.economyHealth = 100;
	metrics.baseIntegrity = 100;
	metrics.armyReadiness = 100;
	metrics.immediateThreat = 0;
	metrics.attackConfidence = 100;
	metrics.enemyOpportunity = 100;
	metrics.alliedDistress = 0;
	metrics.availableCombatValue = 10000;
	metrics.hasStrategicTarget = true;
	metrics.assaultLostHalfForce = false;
	metrics.assaultObjectiveComplete = false;
	metrics.viableAssaultForceAssembled = false;
	return metrics;
}

static void TestSkirmishAIStrategyPolicies()
{
	SkirmishStrategyMetrics metrics = MakeSkirmishStrategyMetrics();
	CHECK(CalculateSkirmishFortifyPressure(metrics) == 0);
	CHECK(CalculateSkirmishAssaultReadiness(metrics) == 10000);

	metrics = MakeSkirmishStrategyMetrics();
	metrics.baseIntegrity = 0;
	CHECK(CalculateSkirmishFortifyPressure(metrics) == 3000);
	metrics = MakeSkirmishStrategyMetrics();
	metrics.economyHealth = 0;
	CHECK(CalculateSkirmishFortifyPressure(metrics) == 2500);
	metrics = MakeSkirmishStrategyMetrics();
	metrics.immediateThreat = 100;
	CHECK(CalculateSkirmishFortifyPressure(metrics) == 2000);
	metrics = MakeSkirmishStrategyMetrics();
	metrics.armyReadiness = 0;
	CHECK(CalculateSkirmishFortifyPressure(metrics) == 1500);
	metrics = MakeSkirmishStrategyMetrics();
	metrics.attackConfidence = 0;
	CHECK(CalculateSkirmishFortifyPressure(metrics) == 1000);
	metrics = MakeSkirmishStrategyMetrics();
	metrics.economyHealth = 200;
	metrics.baseIntegrity = -20;
	CHECK(CalculateSkirmishFortifyPressure(metrics) == 3000);

	metrics = MakeSkirmishStrategyMetrics();
	metrics.economyHealth = 0;
	CHECK(CalculateSkirmishAssaultReadiness(metrics) == 7500);
	metrics = MakeSkirmishStrategyMetrics();
	metrics.baseIntegrity = 0;
	CHECK(CalculateSkirmishAssaultReadiness(metrics) == 8000);
	metrics = MakeSkirmishStrategyMetrics();
	metrics.armyReadiness = 0;
	CHECK(CalculateSkirmishAssaultReadiness(metrics) == 7500);
	metrics = MakeSkirmishStrategyMetrics();
	metrics.attackConfidence = 0;
	CHECK(CalculateSkirmishAssaultReadiness(metrics) == 8500);
	metrics = MakeSkirmishStrategyMetrics();
	metrics.enemyOpportunity = 0;
	CHECK(CalculateSkirmishAssaultReadiness(metrics) == 8500);

	SkirmishStrategyState state;
	InitializeOldSaveSkirmishStrategyState(&state, 0);
	CHECK(state.currentMode == SKIRMISH_STRATEGY_BALANCED);
	CHECK(state.pendingMode == SKIRMISH_STRATEGY_NONE);
	CHECK(state.nextEvaluationFrame == 0);
	CHECK(state.strategicTargetID == INVALID_ID);
	CHECK(!state.strategicTargetObserved);
	CHECK(state.strategicTargetLastSeenFrame == 0);
	CHECK(HasSkirmishStrategyDurationElapsed(
		0, state.modeEntryFrame, 90 * LOGICFRAMES_PER_SECOND));
	InitializeSkirmishStrategyState(&state, 0);
	CHECK(!HasSkirmishStrategyDurationElapsed(
		0, state.modeEntryFrame, 90 * LOGICFRAMES_PER_SECOND));
	CHECK(IsSkirmishStrategyTargetObservationAvailable(
		true, 29 * LOGICFRAMES_PER_SECOND, 0));
	CHECK(!IsSkirmishStrategyTargetObservationAvailable(
		true, 30 * LOGICFRAMES_PER_SECOND, 0));
	CHECK(!IsSkirmishStrategyTargetObservationAvailable(false, 0, 0));
	CHECK(IsSkirmishStrategyTargetObservationAvailable(
		true, 5, UINT_MAX - 5));

	metrics = MakeSkirmishStrategyMetrics();
	metrics.baseIntegrity = 34;
	SkirmishStrategyDecision decision = EvaluateSkirmishStrategy(
		state, metrics, DIFFICULTY_HARD, 0);
	CHECK(decision.modeChanged);
	CHECK(decision.nextState.currentMode == SKIRMISH_STRATEGY_FORTIFY);
	CHECK(decision.reason == SKIRMISH_STRATEGY_REASON_FORTIFY_CRITICAL_BASE);
	metrics.baseIntegrity = 35;
	metrics.immediateThreat = 85;
	decision = EvaluateSkirmishStrategy(state, metrics, DIFFICULTY_HARD, 0);
	CHECK(decision.modeChanged);
	CHECK(decision.reason == SKIRMISH_STRATEGY_REASON_FORTIFY_SEVERE_THREAT);

	InitializeOldSaveSkirmishStrategyState(&state, 0);
	metrics = MakeSkirmishStrategyMetrics();
	metrics.baseIntegrity = 35;
	metrics.economyHealth = 0;
	metrics.armyReadiness = 0;
	metrics.attackConfidence = 0;
	CHECK(CalculateSkirmishFortifyPressure(metrics) == 6950);
	decision = EvaluateSkirmishStrategy(state, metrics, DIFFICULTY_HARD, 0);
	CHECK(decision.nextState.pendingMode == SKIRMISH_STRATEGY_FORTIFY);
	CHECK(!decision.modeChanged);
	state = decision.nextState;
	metrics = MakeSkirmishStrategyMetrics();
	metrics.immediateThreat = 60;
	decision = EvaluateSkirmishStrategy(
		state, metrics, DIFFICULTY_HARD, 5 * LOGICFRAMES_PER_SECOND);
	CHECK(decision.nextState.pendingMode == SKIRMISH_STRATEGY_NONE);
	CHECK(decision.reason == SKIRMISH_STRATEGY_REASON_PENDING_CLEARED);

	InitializeOldSaveSkirmishStrategyState(&state, 0);
	metrics = MakeSkirmishStrategyMetrics();
	metrics.economyHealth = 50;
	metrics.baseIntegrity = 65;
	metrics.armyReadiness = 60;
	metrics.attackConfidence = 100;
	metrics.enemyOpportunity = 100;
	metrics.immediateThreat = 59;
	CHECK(CalculateSkirmishAssaultReadiness(metrics) == 7050);
	decision = EvaluateSkirmishStrategy(state, metrics, DIFFICULTY_HARD, 0);
	CHECK(decision.nextState.pendingMode == SKIRMISH_STRATEGY_ASSAULT);
	state = decision.nextState;
	decision = EvaluateSkirmishStrategy(
		state, metrics, DIFFICULTY_HARD, 10 * LOGICFRAMES_PER_SECOND - 1);
	CHECK(!decision.modeChanged);
	state.nextEvaluationFrame = 10 * LOGICFRAMES_PER_SECOND;
	decision = EvaluateSkirmishStrategy(
		state, metrics, DIFFICULTY_HARD, 10 * LOGICFRAMES_PER_SECOND);
	CHECK(decision.modeChanged);
	CHECK(decision.nextState.currentMode == SKIRMISH_STRATEGY_ASSAULT);
	metrics.immediateThreat = 60;
	InitializeOldSaveSkirmishStrategyState(&state, 0);
	decision = EvaluateSkirmishStrategy(state, metrics, DIFFICULTY_HARD, 0);
	CHECK(decision.nextState.pendingMode != SKIRMISH_STRATEGY_ASSAULT);
	metrics.immediateThreat = 59;
	metrics.hasStrategicTarget = false;
	decision = EvaluateSkirmishStrategy(state, metrics, DIFFICULTY_HARD, 0);
	CHECK(decision.nextState.pendingMode != SKIRMISH_STRATEGY_ASSAULT);

	InitializeOldSaveSkirmishStrategyState(&state, 0);
	state.currentMode = SKIRMISH_STRATEGY_FORTIFY;
	state.modeEntryFrame = 0 - 120 * LOGICFRAMES_PER_SECOND;
	metrics = MakeSkirmishStrategyMetrics();
	metrics.enemyOpportunity = 0;
	decision = EvaluateSkirmishStrategy(state, metrics, DIFFICULTY_HARD, 0);
	CHECK(decision.nextState.pendingMode == SKIRMISH_STRATEGY_BALANCED);
	state = decision.nextState;
	decision = EvaluateSkirmishStrategy(
		state, metrics, DIFFICULTY_HARD, 10 * LOGICFRAMES_PER_SECOND);
	CHECK(decision.nextState.currentMode == SKIRMISH_STRATEGY_BALANCED);
	InitializeOldSaveSkirmishStrategyState(&state, 0);
	state.currentMode = SKIRMISH_STRATEGY_ASSAULT;
	state.strategicTargetID = (ObjectID)123;
	state.strategicTargetObserved = true;
	state.strategicTargetLastSeenFrame = 0;
	metrics = MakeSkirmishStrategyMetrics();
	metrics.assaultObjectiveComplete = true;
	decision = EvaluateSkirmishStrategy(state, metrics, DIFFICULTY_HARD, 0);
	CHECK(decision.modeChanged);
	CHECK(decision.nextState.currentMode == SKIRMISH_STRATEGY_BALANCED);
	CHECK(decision.nextState.strategicTargetID == INVALID_ID);
	CHECK(!decision.nextState.strategicTargetObserved);
	CHECK(decision.nextState.strategicTargetLastSeenFrame == 0);
	InitializeOldSaveSkirmishStrategyState(&state, 0);
	state.currentMode = SKIRMISH_STRATEGY_ASSAULT;
	state.modeEntryFrame = 0 - 90 * LOGICFRAMES_PER_SECOND;
	metrics = MakeSkirmishStrategyMetrics();
	metrics.assaultLostHalfForce = true;
	decision = EvaluateSkirmishStrategy(state, metrics, DIFFICULTY_HARD, 0);
	CHECK(decision.nextState.pendingMode == SKIRMISH_STRATEGY_BALANCED);

	InitializeSkirmishStrategyState(&state, 0);
	state.currentMode = SKIRMISH_STRATEGY_ASSAULT;
	state.strategicTargetID = (ObjectID)123;
	state.strategicTargetObserved = true;
	state.strategicTargetLastSeenFrame = 0;
	metrics = MakeSkirmishStrategyMetrics();
	metrics.hasStrategicTarget = false;
	decision = EvaluateSkirmishStrategy(state, metrics, DIFFICULTY_HARD, 0);
	CHECK(!decision.modeChanged);
	CHECK(decision.nextState.pendingMode == SKIRMISH_STRATEGY_BALANCED);
	CHECK(decision.reason == SKIRMISH_STRATEGY_REASON_PENDING_STARTED);
	state = decision.nextState;
	state.nextEvaluationFrame = 10 * LOGICFRAMES_PER_SECOND;
	decision = EvaluateSkirmishStrategy(
		state, metrics, DIFFICULTY_HARD, 10 * LOGICFRAMES_PER_SECOND);
	CHECK(!decision.modeChanged);
	CHECK(decision.reason == SKIRMISH_STRATEGY_REASON_MINIMUM_DURATION);
	state = decision.nextState;
	state.nextEvaluationFrame = 90 * LOGICFRAMES_PER_SECOND;
	decision = EvaluateSkirmishStrategy(
		state, metrics, DIFFICULTY_HARD, 90 * LOGICFRAMES_PER_SECOND);
	CHECK(decision.modeChanged);
	CHECK(decision.nextState.currentMode == SKIRMISH_STRATEGY_BALANCED);
	CHECK(decision.reason ==
		SKIRMISH_STRATEGY_REASON_BALANCED_ASSAULT_TARGET_UNAVAILABLE);
	CHECK(decision.nextState.strategicTargetID == INVALID_ID);
	CHECK(!decision.nextState.strategicTargetObserved);
	CHECK(decision.nextState.strategicTargetLastSeenFrame == 0);

	InitializeOldSaveSkirmishStrategyState(&state, 0);
	state.currentMode = SKIRMISH_STRATEGY_ASSAULT;
	state.strategicTargetID = (ObjectID)123;
	state.strategicTargetObserved = true;
	state.strategicTargetLastSeenFrame = 0;
	metrics = MakeSkirmishStrategyMetrics();
	metrics.hasStrategicTarget = false;
	decision = EvaluateSkirmishStrategy(state, metrics, DIFFICULTY_HARD, 0);
	CHECK(decision.nextState.pendingMode == SKIRMISH_STRATEGY_BALANCED);
	state = decision.nextState;
	metrics.hasStrategicTarget = true;
	state.nextEvaluationFrame = 5 * LOGICFRAMES_PER_SECOND;
	decision = EvaluateSkirmishStrategy(
		state, metrics, DIFFICULTY_HARD, 5 * LOGICFRAMES_PER_SECOND);
	CHECK(!decision.modeChanged);
	CHECK(decision.nextState.pendingMode == SKIRMISH_STRATEGY_NONE);
	CHECK(decision.reason == SKIRMISH_STRATEGY_REASON_PENDING_CLEARED);
	CHECK(decision.nextState.strategicTargetID == (ObjectID)123);
	CHECK(decision.nextState.strategicTargetObserved);
	CHECK(decision.nextState.strategicTargetLastSeenFrame == 0);

	// The new route signal is opt-in.  Legacy callers keep their Assault
	// decision, while a tactical caller uses the existing mode transition.
	InitializeOldSaveSkirmishStrategyState(&state, 0);
	state.currentMode = SKIRMISH_STRATEGY_ASSAULT;
	state.strategicTargetID = (ObjectID)123;
	state.strategicTargetObserved = true;
	metrics = MakeSkirmishStrategyMetrics();
	decision = EvaluateSkirmishStrategy(state, metrics, DIFFICULTY_HARD, 0, true);
	CHECK(!decision.modeChanged);
	CHECK(decision.nextState.currentMode == SKIRMISH_STRATEGY_ASSAULT);
	decision = EvaluateSkirmishStrategy(
		state, metrics, DIFFICULTY_HARD, 0, true, true, false);
	CHECK(decision.modeChanged);
	CHECK(decision.nextState.currentMode == SKIRMISH_STRATEGY_BALANCED);
	CHECK(decision.reason ==
		SKIRMISH_STRATEGY_REASON_BALANCED_TACTICAL_ROUTE_EXHAUSTED);
	CHECK(decision.nextState.strategicTargetID == INVALID_ID);
	state = decision.nextState;
	state.nextEvaluationFrame = 5 * LOGICFRAMES_PER_SECOND;
	decision = EvaluateSkirmishStrategy(state, metrics, DIFFICULTY_HARD,
		5 * LOGICFRAMES_PER_SECOND, true, true, false);
	CHECK(!decision.modeChanged);
	CHECK(decision.nextState.pendingMode != SKIRMISH_STRATEGY_ASSAULT);

	InitializeOldSaveSkirmishStrategyState(&state, 0);
	state.currentMode = SKIRMISH_STRATEGY_ASSAULT;
	decision = EvaluateSkirmishStrategy(
		state, metrics, DIFFICULTY_HARD, 0, true, true, true);
	CHECK(decision.modeChanged);
	CHECK(decision.nextState.currentMode == SKIRMISH_STRATEGY_FORTIFY);
	CHECK(decision.reason ==
		SKIRMISH_STRATEGY_REASON_FORTIFY_TACTICAL_ROUTE_EXHAUSTED);
	CHECK(decision.nextState.fortifyAttemptStatus ==
		SKIRMISH_STRATEGY_ATTEMPT_PENDING);
	CHECK(decision.nextState.superweaponAttemptStatus ==
		SKIRMISH_STRATEGY_ATTEMPT_NOT_STARTED);
	CHECK(decision.nextState.assaultAssemblyDeadlineActive);
	state = decision.nextState;
	state.nextEvaluationFrame = 120 * LOGICFRAMES_PER_SECOND;
	metrics.viableAssaultForceAssembled = true;
	decision = EvaluateSkirmishStrategy(state, metrics, DIFFICULTY_HARD,
		120 * LOGICFRAMES_PER_SECOND, true, true, true);
	CHECK(decision.modeChanged);
	CHECK(decision.nextState.currentMode == SKIRMISH_STRATEGY_BALANCED);
	CHECK(decision.reason == SKIRMISH_STRATEGY_REASON_BALANCED_FORTIFY_DEADLINE);
	CHECK(decision.nextState.superweaponAttemptStatus ==
		SKIRMISH_STRATEGY_ATTEMPT_FAILED);

	// Once the caller clears the blocked-route signal after a successful
	// superweapon strike, the normal Fortify-to-Assault confirmation can run.
	InitializeOldSaveSkirmishStrategyState(&state, 0);
	state.currentMode = SKIRMISH_STRATEGY_ASSAULT;
	metrics = MakeSkirmishStrategyMetrics();
	decision = EvaluateSkirmishStrategy(
		state, metrics, DIFFICULTY_NORMAL, 0, true, true, true);
	state = decision.nextState;
	state.superweaponAttemptStatus = SKIRMISH_STRATEGY_ATTEMPT_SUCCEEDED;
	state.nextEvaluationFrame = 120 * LOGICFRAMES_PER_SECOND;
	decision = EvaluateSkirmishStrategy(state, metrics, DIFFICULTY_NORMAL,
		120 * LOGICFRAMES_PER_SECOND, true, false, true);
	CHECK(!decision.modeChanged);
	CHECK(decision.nextState.pendingMode == SKIRMISH_STRATEGY_ASSAULT);
	state = decision.nextState;
	state.nextEvaluationFrame = 140 * LOGICFRAMES_PER_SECOND;
	decision = EvaluateSkirmishStrategy(state, metrics, DIFFICULTY_NORMAL,
		140 * LOGICFRAMES_PER_SECOND, true, false, true);
	CHECK(decision.modeChanged);
	CHECK(decision.nextState.currentMode == SKIRMISH_STRATEGY_ASSAULT);
	CHECK(decision.reason == SKIRMISH_STRATEGY_REASON_ASSAULT_SUPERWEAPON_FIRED);

	CHECK(!IsSkirmishStrategyFrameReached(UINT_MAX - 3, 5));
	CHECK(IsSkirmishStrategyFrameReached(5, 5));
	CHECK(HasSkirmishStrategyDurationElapsed(5, UINT_MAX - 5, 11));
}

static void CheckSkirmishAIRecoveryDecision(
	const SkirmishAIRecoveryPolicyInput &input,
	Bool expectedQueueBuilder, Bool expectedConstructCommandCenter,
	Bool expectedRecoveryImpossible, Bool expectedRetry, Int expectedReserveCost)
{
	const SkirmishAIRecoveryPolicyResult result = DecideSkirmishAIRecovery(input);
	CHECK(result.shouldQueueBuilder == expectedQueueBuilder);
	CHECK(result.shouldConstructCommandCenter == expectedConstructCommandCenter);
	CHECK(result.recoveryImpossible == expectedRecoveryImpossible);
	CHECK(result.shouldRetry == expectedRetry);
	CHECK(result.reserveCost == expectedReserveCost);
}

static void TestSkirmishAIRecoveryPolicies()
{
	SkirmishAIRecoveryPolicyInput input = MakeSkirmishAIRecoveryPolicyInput();
	CHECK(IsSkirmishAIRecoveryLastStandCombatCandidate(
		true, false, false, false, true));
	CHECK(!IsSkirmishAIRecoveryLastStandCombatCandidate(
		true, false, true, false, true));
	CHECK(!IsSkirmishAIRecoveryLastStandCombatCandidate(
		true, false, false, true, true));
	CHECK(!IsSkirmishAIRecoveryLastStandCombatCandidate(
		true, true, false, false, true));

	// Disabled recovery, an AI that never completed a command center, an
	// existing command center, and a command center scaffold must not impose
	// a recovery reserve on ordinary construction or production.
	input.enabled = false;
	CheckSkirmishAIRecoveryDecision(input, FALSE, FALSE, FALSE, FALSE, 0);
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.everCompleted = false;
	CheckSkirmishAIRecoveryDecision(input, FALSE, FALSE, FALSE, FALSE, 0);
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.hasPrimaryCommandCenter = true;
	CheckSkirmishAIRecoveryDecision(input, FALSE, FALSE, FALSE, FALSE, 0);
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.hasConstruction = true;
	CheckSkirmishAIRecoveryDecision(input, FALSE, FALSE, FALSE, FALSE, 0);

	// A completed command center that is now missing still needs recovery. If
	// a builder survives, the next legal action is the command center build.
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.hasBuilder = true;
	input.protectedReserve = 300;
	CheckSkirmishAIRecoveryDecision(input, FALSE, TRUE, FALSE, FALSE, 1200);

	// Builder-first recovery is allowed when only the builder is affordable;
	// the reserve still accounts for the later command center and builder cost.
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.commandCenterAffordable = false;
	input.protectedReserve = 0;
	CHECK(GetSkirmishAIRecoveryReserveCost(input) == 1600);
	CheckSkirmishAIRecoveryDecision(input, TRUE, FALSE, FALSE, FALSE, 1600);
	input.hasBuilder = true;
	CHECK(GetSkirmishAIRecoveryReserveCost(input) == 1200);

	// Lack of cash and a temporarily unavailable builder factory are retryable
	// states, not permanent recovery failure.
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.builderAffordable = false;
	input.protectedReserve = 0;
	CheckSkirmishAIRecoveryDecision(input, FALSE, FALSE, FALSE, TRUE, 1600);
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.hasBuilderFactory = false;
	input.protectedReserve = 0;
	CheckSkirmishAIRecoveryDecision(input, FALSE, FALSE, FALSE, TRUE, 1600);

	// A contained builder is not usable. During its bounded evacuation grace it
	// remains a recovery route; afterward a factory may queue a replacement, or
	// recovery becomes impossible when no other physical route survives.
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.noBuilderPath = IsSkirmishAIRecoveryBuilderPathUnavailable(
		false, true, false, true);
	input.protectedReserve = 0;
	CheckSkirmishAIRecoveryDecision(input, TRUE, FALSE, FALSE, FALSE, 1600);
	input.hasBuilderFactory = false;
	input.noBuilderPath = IsSkirmishAIRecoveryBuilderPathUnavailable(
		false, true, false, false);
	CheckSkirmishAIRecoveryDecision(input, FALSE, FALSE, FALSE, TRUE, 1600);
	CHECK(IsSkirmishAIRecoveryBuilderPathUnavailable(
		false, false, false, false));
	CHECK(!IsSkirmishAIRecoveryFactoryAdmissionInternallyProgressing(
		true, false, false, false));
	CHECK(IsSkirmishAIRecoveryFactoryAdmissionInternallyProgressing(
		true, false, false, true));
	CHECK(IsSkirmishAIRecoveryFactoryAdmissionInternallyProgressing(
		false, true, false, true));
	CHECK(IsSkirmishAIRecoveryFactoryAdmissionInternallyProgressing(
		false, false, true, true));
	CHECK(!IsSkirmishAIRecoveryFactoryAdmissionInternallyProgressing(
		false, true, false, false));
	CHECK(!IsSkirmishAIRecoveryFactoryAdmissionInternallyProgressing(
		false, false, true, false));
	CHECK(IsSkirmishAIRecoveryFactorySchedulingBounded(
		true, false, false, false));
	CHECK(IsSkirmishAIRecoveryFactorySchedulingBounded(
		false, true, false, false));
	CHECK(IsSkirmishAIRecoveryFactorySchedulingBounded(
		false, false, true, false));
	CHECK(!IsSkirmishAIRecoveryFactorySchedulingBounded(
		true, false, false, true));
	// A scheduler-blocked lower-ID CANMAKE_OK factory cannot outrank a healthy
	// higher-ID candidate merely because deterministic selection sees it first.
	CHECK(!IsSkirmishAIRecoveryFactoryBestCandidate(true, false));
	CHECK(IsSkirmishAIRecoveryFactoryBestCandidate(true, true));
	CHECK(!IsSkirmishAIRecoveryFactoryBestCandidate(false, true));
	CHECK(IsSkirmishAIRecoveryBuilderAdmissionActionable(true, true));
	CHECK(!IsSkirmishAIRecoveryBuilderAdmissionActionable(true, false));
	CHECK(!IsSkirmishAIRecoveryBuilderAdmissionActionable(false, true));
	CHECK(IsSkirmishAIRecoveryBuilderUpdateBounded(true, false));
	CHECK(!IsSkirmishAIRecoveryBuilderUpdateBounded(true, true));
	CHECK(!IsSkirmishAIRecoveryBuilderUpdateBounded(false, false));
	CHECK(IsSkirmishAIRecoveryAdmissionBounded(
		true, false, false, false));
	CHECK(IsSkirmishAIRecoveryAdmissionBounded(
		false, true, false, false));
	CHECK(IsSkirmishAIRecoveryAdmissionBounded(
		false, false, true, false));
	CHECK(IsSkirmishAIRecoveryAdmissionBounded(
		false, false, false, true));
	CHECK(!IsSkirmishAIRecoveryAdmissionBounded(
		false, false, false, false));
	CHECK(IsSkirmishAIRecoveryFactoryPotentialDuringGrace(
		true, false, false));
	CHECK(IsSkirmishAIRecoveryFactoryPotentialDuringGrace(
		true, true, false));
	CHECK(IsSkirmishAIRecoveryFactoryPotentialDuringGrace(
		false, true, true));
	CHECK(!IsSkirmishAIRecoveryFactoryPotentialDuringGrace(
		false, true, false));
	CHECK(!IsSkirmishAIRecoveryFactoryPotentialDuringGrace(
		false, false, true));
	CHECK(!ShouldLatchSkirmishAIRecoveryLastStand(true));
	CHECK(ShouldLatchSkirmishAIRecoveryLastStand(false));
	CHECK(ShouldPreserveSkirmishAIRecoveryTrackedObject(
		false, true, true, false));
	CHECK(ShouldPreserveSkirmishAIRecoveryTrackedObject(
		false, true, false, true));
	CHECK(!ShouldPreserveSkirmishAIRecoveryTrackedObject(
		true, true, true, false));
	CHECK(!ShouldPreserveSkirmishAIRecoveryTrackedObject(
		false, false, true, false));
	CHECK(!ShouldPreserveSkirmishAIRecoveryTrackedObject(
		false, true, false, false));
	CHECK(!IsSkirmishAIRecoveryPaidQueueBounded(
		false, true, false));
	CHECK(!IsSkirmishAIRecoveryPaidQueueBounded(
		true, true, true));
	CHECK(IsSkirmishAIRecoveryPaidQueueBounded(
		true, false, true));
	CHECK(IsSkirmishAIRecoveryPaidQueueBounded(
		true, true, false));
	CHECK(ShouldFailoverSkirmishAIRecoveryPaidQueue(
		true, false, false, true, false));
	CHECK(!ShouldFailoverSkirmishAIRecoveryPaidQueue(
		true, true, false, true, false));
	CHECK(!ShouldFailoverSkirmishAIRecoveryPaidQueue(
		true, false, true, true, false));
	CHECK(!ShouldFailoverSkirmishAIRecoveryPaidQueue(
		true, false, false, false, false));
	CHECK(!ShouldFailoverSkirmishAIRecoveryPaidQueue(
		true, false, false, true, true));
	CHECK(!ShouldFailoverSkirmishAIRecoveryPaidQueue(
		false, false, false, true, false));
	CHECK(ShouldSearchSkirmishAIRecoveryPaidQueueFailover(
		true, false, false, true, false));
	CHECK(!ShouldSearchSkirmishAIRecoveryPaidQueueFailover(
		true, true, false, true, false));
	CHECK(!ShouldSearchSkirmishAIRecoveryPaidQueueFailover(
		true, false, true, true, false));
	// Epoch 7 consumes the one bounded-queue failover only after an alternate
	// commits. Epoch 6 ignores the new persisted bound during playback.
	CHECK(!ShouldSearchSkirmishAIRecoveryPaidQueueFailover(
		true, false, false, true, true));
	CHECK(ShouldSearchSkirmishAIRecoveryPaidQueueFailover(
		true, false, false, false, true));
	CHECK(!GetSkirmishAIRecoveryBuilderFailoverConsumedAfterQueueAttempt(
		false, false));
	CHECK(GetSkirmishAIRecoveryBuilderFailoverConsumedAfterQueueAttempt(
		false, true));
	CHECK(GetSkirmishAIRecoveryBuilderFailoverConsumedAfterQueueAttempt(
		true, false));
	CHECK(ReconcileSkirmishAIRecoveryBuilderFailoverConsumed(
		true, true, false));
	const bool completedEpisodeConsumed =
		ReconcileSkirmishAIRecoveryBuilderFailoverConsumed(
			true, true, true);
	CHECK(!completedEpisodeConsumed);
	CHECK(!ReconcileSkirmishAIRecoveryBuilderFailoverConsumed(
		completedEpisodeConsumed, true, false));
	CHECK(!ReconcileSkirmishAIRecoveryBuilderFailoverConsumed(
		true, false, false));
	// A bounded paid entry that failed failover is not progress. If an exact
	// unusable native worker is blocking respawn, disposition must reach RESET;
	// other native states retain the existing retryable bounded-queue behavior.
	CHECK(!ShouldReturnFromSkirmishAIRecoveryBoundedQueueFailure(
		true, false, true));
	CHECK(ShouldReturnFromSkirmishAIRecoveryBoundedQueueFailure(
		true, false, false));
	CHECK(ShouldReturnFromSkirmishAIRecoveryBoundedQueueFailure(
		true, true, true));
	CHECK(!ShouldReturnFromSkirmishAIRecoveryBoundedQueueFailure(
		false, false, false));
	CHECK(IsSkirmishAIRecoveryFailoverAdmissionEligible(
		true, false, false, false, false, false, false));
	CHECK(IsSkirmishAIRecoveryFailoverAdmissionEligible(
		false, true, false, true, false, false, false));
	CHECK(!IsSkirmishAIRecoveryFailoverAdmissionEligible(
		false, true, false, false, false, false, false));
	CHECK(IsSkirmishAIRecoveryFailoverAdmissionEligible(
		false, false, true, true, true, true, true));
	CHECK(!IsSkirmishAIRecoveryFailoverAdmissionEligible(
		false, false, true, true, false, true, true));
	CHECK(!IsSkirmishAIRecoveryFailoverAdmissionEligible(
		false, false, true, true, true, false, true));
	CHECK(!IsSkirmishAIRecoveryFailoverAdmissionEligible(
		false, false, true, true, true, true, false));
	CHECK(!IsSkirmishAIRecoveryFailoverAdmissionEligible(
		false, false, true, false, true, true, true));
	// An unowned bounded queue cannot contribute a refund or free a max slot.
	// Its alternate must be independently affordable and immediately admissible.
	CHECK(IsSkirmishAIRecoveryNonCancellingFailoverAdmissionEligible(
		true, true, true));
	CHECK(!IsSkirmishAIRecoveryNonCancellingFailoverAdmissionEligible(
		false, true, true));
	CHECK(!IsSkirmishAIRecoveryNonCancellingFailoverAdmissionEligible(
		true, false, true));
	CHECK(!IsSkirmishAIRecoveryNonCancellingFailoverAdmissionEligible(
		true, true, false));
	CHECK(GetSkirmishAIRecoveryFailoverAdmissionRank(
		true, false, false) == 0);
	CHECK(GetSkirmishAIRecoveryFailoverAdmissionRank(
		false, true, false) == 1);
	CHECK(GetSkirmishAIRecoveryFailoverAdmissionRank(
		false, false, true) == 2);
	CHECK(ShouldClearSkirmishAIRecoveryFailoverBinding(
		true, true, true));
	CHECK(!ShouldClearSkirmishAIRecoveryFailoverBinding(
		false, true, true));
	CHECK(!ShouldClearSkirmishAIRecoveryFailoverBinding(
		true, false, true));
	CHECK(!ShouldClearSkirmishAIRecoveryFailoverBinding(
		true, true, false));
	CHECK(WouldSkirmishAIRecoveryCancellationFreeMax(1, 0));
	CHECK(!WouldSkirmishAIRecoveryCancellationFreeMax(1, 1));
	CHECK(!WouldSkirmishAIRecoveryCancellationFreeMax(2, 2));
	CHECK(WouldSkirmishAIRecoveryCancellationFreeMax(2, 1));
	CHECK(!WouldSkirmishAIRecoveryCancellationFreeMax(0, 0));
	CHECK(ShouldSelectSkirmishAIRecoveryPaidQueueProducer(
		false, false, false));
	CHECK(ShouldSelectSkirmishAIRecoveryPaidQueueProducer(
		true, false, true));
	CHECK(!ShouldSelectSkirmishAIRecoveryPaidQueueProducer(
		true, true, false));
	CHECK(!ShouldSelectSkirmishAIRecoveryPaidQueueProducer(
		true, false, false));
	CHECK(!ShouldSelectSkirmishAIRecoveryPaidQueueProducer(
		true, true, true));
	// A progressing ordinary compatible queue on B outranks bounded tracked A,
	// so recovery waits for B and cannot enter failover or pay an alternate.
	CHECK(ShouldSelectSkirmishAIRecoveryPaidQueueProducer(
		true, false, true));
	CHECK(!ShouldPreferTrackedSkirmishAIRecoveryPaidQueue(true, true));
	const bool progressingOrdinaryQueueBounded =
		IsSkirmishAIRecoveryPaidQueueBounded(true, true, true);
	CHECK(!progressingOrdinaryQueueBounded);
	CHECK(!ShouldSearchSkirmishAIRecoveryPaidQueueFailover(
		progressingOrdinaryQueueBounded, false, false, true, false));
	// When every compatible queue is bounded, exact tracked A wins over the
	// deterministic ordinary B fallback. Refunding A before paying C preserves
	// both cash and the number of paid compatible entries.
	CHECK(ShouldPreferTrackedSkirmishAIRecoveryPaidQueue(true, false));
	CHECK(!ShouldPreferTrackedSkirmishAIRecoveryPaidQueue(false, false));
	const int boundedPaidEntriesBeforeFailover = 2;
	const int trackedBuilderCost = 200;
	const int boundedCashBeforeFailover = 1000;
	const int boundedCashAfterRefund = AddSkirmishAIRecoveryCost(
		boundedCashBeforeFailover, trackedBuilderCost);
	const int boundedCashAfterAlternate =
		boundedCashAfterRefund - trackedBuilderCost;
	const int boundedPaidEntriesAfterFailover =
		boundedPaidEntriesBeforeFailover - 1 + 1;
	CHECK(boundedCashAfterAlternate == boundedCashBeforeFailover);
	CHECK(boundedPaidEntriesAfterFailover ==
		boundedPaidEntriesBeforeFailover);
	CHECK(ShouldClearSkirmishAIRecoveryExactFailoverBinding(
		true, true, true, true));
	CHECK(!ShouldClearSkirmishAIRecoveryExactFailoverBinding(
		false, true, true, true));
	// A completed equivalent center is authoritative over an older scaffold.
	// Within the same construction state, keep the lowest ObjectID so iteration
	// order cannot affect simulation state.
	CHECK(ShouldSelectSkirmishAIPrimaryCommandCenter(
		true, false, 3, true, 6));
	CHECK(!ShouldSelectSkirmishAIPrimaryCommandCenter(
		true, true, 6, false, 3));
	CHECK(ShouldSelectSkirmishAIPrimaryCommandCenter(
		true, true, 6, true, 3));
	CHECK(!ShouldSelectSkirmishAIPrimaryCommandCenter(
		true, false, 3, false, 6));
	CHECK(!ShouldSelectSkirmishAIPrimaryCommandCenter(
		true, true, 3, true, 3));
	const bool validContainedBuilderRoute =
		IsSkirmishAIRecoveryContainedBuilderRoute(
			true, true, true, true, true, true);
	CHECK(validContainedBuilderRoute);
	CHECK(!IsSkirmishAIRecoveryContainedBuilderRoute(
		true, false, true, true, true, true));
	CHECK(!IsSkirmishAIRecoveryContainedBuilderRoute(
		true, true, false, true, true, true));
	CHECK(!IsSkirmishAIRecoveryContainedBuilderRoute(
		true, true, true, false, true, true));
	CHECK(!IsSkirmishAIRecoveryContainedBuilderRoute(
		true, true, true, true, false, true));
	CHECK(!IsSkirmishAIRecoveryContainedBuilderRoute(
		true, true, true, true, true, false));
	CHECK(ShouldOrderSkirmishAIRecoveryBuilderExit(
		validContainedBuilderRoute, false));
	// Production state is deliberately absent from the exit policy. A tunnel
	// upgrade therefore cannot suppress recovery evacuation.
	CHECK(!ShouldOrderSkirmishAIRecoveryBuilderExit(
		validContainedBuilderRoute, true));
	CHECK(IsSkirmishAIRecoveryInsuranceBuilderCandidate(
		false, true, false));
	CHECK(!IsSkirmishAIRecoveryInsuranceBuilderCandidate(
		true, true, false));
	CHECK(!IsSkirmishAIRecoveryInsuranceBuilderCandidate(
		false, false, false));
	CHECK(!IsSkirmishAIRecoveryInsuranceBuilderCandidate(
		false, true, true));
	// A paid recovery worker is authoritative while the center is missing, so a
	// resource WorkOrder cannot pay a duplicate when its producer resumes. An
	// unpaid resource order remains an income route and the completed center
	// restores normal admission. Non-resource builders retain reserve gating.
	CHECK(ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		true, true, true, true, false, false, 200, true));
	CHECK(!ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		true, true, true, true, false, false, 200, false));
	CHECK(!ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		true, true, true, true, false, true, 200, true));
	const bool underConstructionCenterIsCompleted = false;
	CHECK(ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		true, true, true, true, false,
		underConstructionCenterIsCompleted, 200, true));
	const bool completedPrimaryCenter = true;
	CHECK(!ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		true, true, true, true, false,
		completedPrimaryCenter, 200, true));
	CHECK(ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		false, true, true, true, false, false, 200, false));
	CHECK(ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		false, true, true, true, false, false, 0, true));
	CHECK(!ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		true, false, true, true, false, false, 200, true));
	CHECK(!ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		true, true, false, true, false, false, 200, true));
	CHECK(!ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		true, true, true, false, false, false, 200, true));
	CHECK(!ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		true, true, true, true, true, false, 200, true));
	CHECK(!ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		false, true, true, true, false, false, 0, false));
	// Compose the low-cash GLA resource-worker route across ordinary admission,
	// recovery payment, completion routing, and later command-center admission.
	// The ordinary resource order remains visible, but the reserve rejects its
	// unowned purchase; recovery then pays exactly one worker and reuses it.
	const Int resourceWorkerCost = 400;
	const Int resourceCommandCenterCost = 1200;
	Int resourceRecoveryCash = resourceWorkerCost;
	CHECK(!ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		true, true, true, true, false, false,
		resourceWorkerCost + resourceCommandCenterCost, false));
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.commandCenterAffordable = false;
	input.protectedReserve = 0;
	CheckSkirmishAIRecoveryDecision(
		input, TRUE, FALSE, FALSE, FALSE,
		resourceWorkerCost + resourceCommandCenterCost);
	const SkirmishAIRecoveryQueueCommit resourceQueueCommit =
		GetSkirmishAIRecoveryQueueCommit(true, true);
	CHECK(resourceQueueCommit.bindReusableWorkOrder);
	CHECK(resourceQueueCommit.storeProductionIdentity);
	resourceRecoveryCash -= resourceWorkerCost;
	const SkirmishAIRecoveryResourceRoutingDecision liveResourceRouting =
		GetSkirmishAIRecoveryResourceRoutingDecision(
			ShouldUseSkirmishAIRecoveryResourceWorkerPreservation(
				FALSE, SKIRMISH_AI_REPLAY_EPOCH_LEGACY),
			true, true, true, resourceRecoveryCash, resourceCommandCenterCost);
	CHECK(liveResourceRouting.resourceGathererDuringCallback);
	CHECK(liveResourceRouting.resourceGathererAfterCallback);
	CHECK(!liveResourceRouting.startDirectResourceGatheringAfterCallback);
	const SkirmishAIRecoveryResourceRoutingDecision epoch8ResourceRouting =
		GetSkirmishAIRecoveryResourceRoutingDecision(
			ShouldUseSkirmishAIRecoveryResourceWorkerPreservation(
				TRUE, SKIRMISH_AI_REPLAY_EPOCH_RESOURCE_WORKER_PRESERVATION),
			true, true, true, resourceRecoveryCash, resourceCommandCenterCost);
	CHECK(epoch8ResourceRouting.resourceGathererDuringCallback);
	CHECK(epoch8ResourceRouting.resourceGathererAfterCallback);
	CHECK(!epoch8ResourceRouting.startDirectResourceGatheringAfterCallback);
	const SkirmishAIRecoveryResourceRoutingDecision epoch7ResourceRouting =
		GetSkirmishAIRecoveryResourceRoutingDecision(
			ShouldUseSkirmishAIRecoveryResourceWorkerPreservation(
				TRUE, SKIRMISH_AI_REPLAY_EPOCH_BOUNDED_FAILOVER),
			true, true, true, resourceRecoveryCash, resourceCommandCenterCost);
	CHECK(!epoch7ResourceRouting.resourceGathererDuringCallback);
	CHECK(epoch7ResourceRouting.resourceGathererAfterCallback);
	CHECK(!epoch7ResourceRouting.startDirectResourceGatheringAfterCallback);
	const SkirmishAIRecoveryResourceRoutingDecision nonResourceRouting =
		GetSkirmishAIRecoveryResourceRoutingDecision(
			true, true, false, false,
			resourceRecoveryCash, resourceCommandCenterCost);
	CHECK(!nonResourceRouting.resourceGathererDuringCallback);
	CHECK(!nonResourceRouting.resourceGathererAfterCallback);
	CHECK(!nonResourceRouting.startDirectResourceGatheringAfterCallback);
	const SkirmishAIRecoveryQueueCommit directResourceQueueCommit =
		GetSkirmishAIRecoveryQueueCommit(false, true);
	CHECK(!directResourceQueueCommit.bindReusableWorkOrder);
	CHECK(directResourceQueueCommit.storeProductionIdentity);
	const SkirmishAIRecoveryResourceRoutingDecision directResourceRouting =
		GetSkirmishAIRecoveryResourceRoutingDecision(
			ShouldUseSkirmishAIRecoveryResourceWorkerPreservation(
				TRUE, SKIRMISH_AI_REPLAY_EPOCH_RESOURCE_WORKER_PRESERVATION),
			false, false, true, resourceRecoveryCash, resourceCommandCenterCost);
	CHECK(!directResourceRouting.resourceGathererDuringCallback);
	CHECK(!directResourceRouting.resourceGathererAfterCallback);
	CHECK(directResourceRouting.startDirectResourceGatheringAfterCallback);
	const SkirmishAIRecoveryResourceRoutingDecision directNonResourceRouting =
		GetSkirmishAIRecoveryResourceRoutingDecision(
			true, false, false, false,
			resourceRecoveryCash, resourceCommandCenterCost);
	CHECK(!directNonResourceRouting.startDirectResourceGatheringAfterCallback);
	const SkirmishAIRecoveryResourceRoutingDecision epoch7DirectResourceRouting =
		GetSkirmishAIRecoveryResourceRoutingDecision(
			ShouldUseSkirmishAIRecoveryResourceWorkerPreservation(
				TRUE, SKIRMISH_AI_REPLAY_EPOCH_BOUNDED_FAILOVER),
			false, false, true, resourceRecoveryCash, resourceCommandCenterCost);
	CHECK(!epoch7DirectResourceRouting.startDirectResourceGatheringAfterCallback);
	CHECK(ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		true, true, true, true, false, false,
		resourceCommandCenterCost, true));
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.hasBuilder = true;
	input.commandCenterAffordable = false;
	input.protectedReserve = 0;
	CheckSkirmishAIRecoveryDecision(
		input, FALSE, FALSE, FALSE, TRUE, resourceCommandCenterCost);
	resourceRecoveryCash = resourceCommandCenterCost;
	const SkirmishAIRecoveryResourceRoutingDecision affordableResourceRouting =
		GetSkirmishAIRecoveryResourceRoutingDecision(
			true, true, true, true,
			resourceRecoveryCash, resourceCommandCenterCost);
	CHECK(!affordableResourceRouting.resourceGathererDuringCallback);
	CHECK(affordableResourceRouting.resourceGathererAfterCallback);
	CHECK(!affordableResourceRouting.startDirectResourceGatheringAfterCallback);
	const SkirmishAIRecoveryResourceRoutingDecision affordableDirectRouting =
		GetSkirmishAIRecoveryResourceRoutingDecision(
			true, false, false, true,
			resourceRecoveryCash, resourceCommandCenterCost);
	CHECK(!affordableDirectRouting.startDirectResourceGatheringAfterCallback);
	input.commandCenterAffordable = true;
	CheckSkirmishAIRecoveryDecision(
		input, FALSE, TRUE, FALSE, FALSE, resourceCommandCenterCost);
	// A primary native reconstruction owns its free-worker lifecycle. This
	// overrides both the resource-order exception and a cleared reserve after
	// exact paid-queue cancellation, while unrelated units remain unaffected.
	CHECK(ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		true, true, true, true, false, false, 0, false, true));
	// The same still-owned native lifecycle must continue suppressing this
	// resource WorkOrder on later queue updates, after the cancellation frame.
	CHECK(ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		true, true, true, true, false, false, 0, false, true));
	CHECK(ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		false, true, true, true, false, false, 0, false, true));
	CHECK(!ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		true, false, true, true, false, false, 0, false, true));
	CHECK(!ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		true, true, true, true, false, true, 0, false, true));
	// Recovery may reuse only default-team, non-reinforcement requests. A
	// resource request deterministically outranks an earlier eligible dozer
	// request, while candidates at the same rank retain queue order.
	CHECK(!IsSkirmishAIRecoveryReusableWorkOrder(
		true, true, true, false, false));
	CHECK(!IsSkirmishAIRecoveryReusableWorkOrder(
		true, true, true, true, true));
	CHECK(IsSkirmishAIRecoveryReusableWorkOrder(
		true, true, true, true, false));
	bool hasReusableOrder = false;
	bool selectedReusableOrderIsResource = false;
	const bool customTeamCandidate = IsSkirmishAIRecoveryReusableWorkOrder(
		true, true, true, false, false);
	if (ShouldSelectSkirmishAIRecoveryReusableWorkOrder(
			hasReusableOrder, selectedReusableOrderIsResource,
			customTeamCandidate, false)) {
		hasReusableOrder = true;
		selectedReusableOrderIsResource = false;
	}
	const bool reinforcementCandidate = IsSkirmishAIRecoveryReusableWorkOrder(
		true, true, true, true, true);
	if (ShouldSelectSkirmishAIRecoveryReusableWorkOrder(
			hasReusableOrder, selectedReusableOrderIsResource,
			reinforcementCandidate, true)) {
		hasReusableOrder = true;
		selectedReusableOrderIsResource = true;
	}
	CHECK(!hasReusableOrder); // The live path queues directly without an order.
	const bool defaultDozerCandidate = IsSkirmishAIRecoveryReusableWorkOrder(
		true, true, true, true, false);
	CHECK(ShouldSelectSkirmishAIRecoveryReusableWorkOrder(
		hasReusableOrder, selectedReusableOrderIsResource,
		defaultDozerCandidate, false));
	hasReusableOrder = true;
	selectedReusableOrderIsResource = false;
	const bool defaultResourceCandidate = IsSkirmishAIRecoveryReusableWorkOrder(
		true, true, true, true, false);
	CHECK(ShouldSelectSkirmishAIRecoveryReusableWorkOrder(
		hasReusableOrder, selectedReusableOrderIsResource,
		defaultResourceCandidate, true));
	selectedReusableOrderIsResource = true;
	CHECK(!ShouldSelectSkirmishAIRecoveryReusableWorkOrder(
		hasReusableOrder, selectedReusableOrderIsResource,
		defaultResourceCandidate, true));
	// Direct recovery production stores exact provenance without manufacturing
	// an orphanable WorkOrder. A reused order binds only after queue success;
	// all failed queues leave the existing order untouched.
	SkirmishAIRecoveryQueueCommit queueCommit =
		GetSkirmishAIRecoveryQueueCommit(false, true);
	CHECK(!queueCommit.bindReusableWorkOrder);
	CHECK(queueCommit.storeProductionIdentity);
	queueCommit = GetSkirmishAIRecoveryQueueCommit(false, false);
	CHECK(!queueCommit.bindReusableWorkOrder);
	CHECK(!queueCommit.storeProductionIdentity);
	queueCommit = GetSkirmishAIRecoveryQueueCommit(true, true);
	CHECK(queueCommit.bindReusableWorkOrder);
	CHECK(queueCommit.storeProductionIdentity);
	queueCommit = GetSkirmishAIRecoveryQueueCommit(true, false);
	CHECK(!queueCommit.bindReusableWorkOrder);
	CHECK(!queueCommit.storeProductionIdentity);
	CHECK(IsSkirmishAIRecoveryFactoryFinisherUsable(
		false, false, true, true, true, true, true, true));
	CHECK(!IsSkirmishAIRecoveryFactoryFinisherUsable(
		true, false, true, true, true, true, true, true));
	CHECK(!IsSkirmishAIRecoveryFactoryFinisherUsable(
		false, true, true, true, true, true, true, true));
	CHECK(!IsSkirmishAIRecoveryFactoryFinisherUsable(
		false, false, false, true, true, true, true, true));
	CHECK(!IsSkirmishAIRecoveryFactoryFinisherUsable(
		false, false, true, false, true, true, true, true));
	CHECK(!IsSkirmishAIRecoveryFactoryFinisherUsable(
		false, false, true, true, false, true, true, true));
	CHECK(!IsSkirmishAIRecoveryFactoryFinisherUsable(
		false, false, true, true, true, false, true, true));
	CHECK(!IsSkirmishAIRecoveryFactoryFinisherUsable(
		false, false, true, true, true, true, false, true));
	CHECK(!IsSkirmishAIRecoveryFactoryFinisherUsable(
		false, false, true, true, true, true, true, false));
	CHECK(IsSkirmishAIRecoveryHoleConstructionMatch(
		true, true, true, 41, 41));
	CHECK(!IsSkirmishAIRecoveryHoleConstructionMatch(
		false, true, true, 41, 41));
	CHECK(!IsSkirmishAIRecoveryHoleConstructionMatch(
		true, false, true, 41, 41));
	CHECK(!IsSkirmishAIRecoveryHoleConstructionMatch(
		true, true, false, 41, 41));
	CHECK(!IsSkirmishAIRecoveryHoleConstructionMatch(
		true, true, true, 40, 41));
	CHECK(ShouldRestoreSkirmishAIRecoveryScaffoldBuilder(true, false));
	CHECK(!ShouldRestoreSkirmishAIRecoveryScaffoldBuilder(false, false));
	CHECK(!ShouldRestoreSkirmishAIRecoveryScaffoldBuilder(true, true));
	const int placementOffsetCount = 37;
	CHECK(!HasSkirmishAIRecoveryScaffoldReplacementAttempt(
		0, placementOffsetCount));
	CHECK(!HasSkirmishAIRecoveryScaffoldReplacementAttempt(
		placementOffsetCount - 1, placementOffsetCount));
	CHECK(HasSkirmishAIRecoveryScaffoldReplacementAttempt(
		placementOffsetCount, placementOffsetCount));
	CHECK(MarkSkirmishAIRecoveryScaffoldReplacementAttempt(
		0, placementOffsetCount) == placementOffsetCount);
	CHECK(MarkSkirmishAIRecoveryScaffoldReplacementAttempt(
		8, placementOffsetCount) == placementOffsetCount + 8);
	CHECK(MarkSkirmishAIRecoveryScaffoldReplacementAttempt(
		8, placementOffsetCount) % placementOffsetCount == 8);
	CHECK(MarkSkirmishAIRecoveryScaffoldReplacementAttempt(
		placementOffsetCount + 8, placementOffsetCount) ==
		placementOffsetCount + 8);
	CHECK(MarkSkirmishAIRecoveryScaffoldReplacementAttempt(
		-1, placementOffsetCount) == placementOffsetCount);
	CHECK(!HasSkirmishAIRecoveryObservedReplacement(
		placementOffsetCount + 8, placementOffsetCount));
	CHECK(HasSkirmishAIRecoveryObservedReplacement(
		2 * placementOffsetCount, placementOffsetCount));
	CHECK(MarkSkirmishAIRecoveryObservedReplacement(
		placementOffsetCount + 8, placementOffsetCount) ==
		2 * placementOffsetCount + 8);
	// A vanished paid queue reopens the replacement route until a compatible
	// builder has actually emerged.  An observed replacement keeps the marker.
	CHECK(ReconcileSkirmishAIRecoveryReplacementAttempt(
		placementOffsetCount + 8, placementOffsetCount,
		true) == placementOffsetCount + 8);
	CHECK(ReconcileSkirmishAIRecoveryReplacementAttempt(
		placementOffsetCount + 8, placementOffsetCount,
		false) == 8);
	CHECK(ReconcileSkirmishAIRecoveryReplacementAttempt(
		2 * placementOffsetCount + 8, placementOffsetCount,
		false) == 2 * placementOffsetCount + 8);
	// A pre-existing compatible builder is not attributable production and is
	// deliberately absent from reconciliation.  Once the paid queue vanishes,
	// the unconfirmed marker clears and a healthy alternate factory is usable.
	const int vanishedQueueWithPreexistingBuilder =
		ReconcileSkirmishAIRecoveryReplacementAttempt(
			placementOffsetCount + 8, placementOffsetCount, false);
	CHECK(!HasSkirmishAIRecoveryScaffoldReplacementAttempt(
		vanishedQueueWithPreexistingBuilder, placementOffsetCount));
	const bool healthyAlternateFactoryPotential =
		!HasSkirmishAIRecoveryScaffoldReplacementAttempt(
			vanishedQueueWithPreexistingBuilder, placementOffsetCount) &&
		IsSkirmishAIRecoveryFactoryPotentialDuringGrace(true, false, false);
	CHECK(healthyAlternateFactoryPotential);
	CHECK(!IsSkirmishAIRecoveryBuilderPathUnavailable(
		false, false, false, healthyAlternateFactoryPotential));
	CHECK(AdvanceSkirmishAIRecoveryPlacementAttempt(
		0, placementOffsetCount) == 1);
	CHECK(AdvanceSkirmishAIRecoveryPlacementAttempt(
		placementOffsetCount - 1, placementOffsetCount) == 0);
	CHECK(AdvanceSkirmishAIRecoveryPlacementAttempt(
		placementOffsetCount, placementOffsetCount) ==
		placementOffsetCount + 1);
	CHECK(AdvanceSkirmishAIRecoveryPlacementAttempt(
		2 * placementOffsetCount - 1, placementOffsetCount) ==
		placementOffsetCount);
	CHECK(AdvanceSkirmishAIRecoveryPlacementAttempt(
		3 * placementOffsetCount - 1, placementOffsetCount) ==
		2 * placementOffsetCount);
	CHECK(AdvanceSkirmishAIRecoveryPlacementAttempt(
		-1, placementOffsetCount) == 1);
	CHECK(!ShouldSellSkirmishAIRecoveryScaffold(
		true, true, false, true, true));
	CHECK(ShouldSellSkirmishAIRecoveryScaffold(
		false, false, false, true, false));
	CHECK(!ShouldSellSkirmishAIRecoveryScaffold(
		true, false, true, true, true));
	// A possible factory remains retryable while cash or admission is
	// temporarily unavailable, until a paid replacement is actually attempted.
	CHECK(!ShouldSellSkirmishAIRecoveryScaffold(
		true, false, false, false, true));
	CHECK(ShouldSellSkirmishAIRecoveryScaffold(
		true, false, false, true, true));
	CHECK(ShouldSellSkirmishAIRecoveryScaffold(
		true, false, false, false, false));
	const bool stalledScaffoldWouldSell =
		ShouldSellSkirmishAIRecoveryScaffold(
			true, false, false, false, false);
	const unsigned int nativeRetryFrames = 2U * 30U;
	const unsigned int nativeWorkerRespawnFrames = 10U * 30U;
	CHECK(nativeRetryFrames < nativeWorkerRespawnFrames);
	CHECK(GetSkirmishAIRecoveryStalledScaffoldAction(
		false, true, true, true) ==
		SKIRMISH_AI_RECOVERY_SCAFFOLD_RECYCLE_NATIVE_WORKER);
	// Once advancing routes have returned, a present unusable exact worker must
	// reset even when the independent scaffold-relocation predicate says KEEP.
	CHECK(GetSkirmishAIRecoveryStalledScaffoldAction(
		false, true, true, false) ==
		SKIRMISH_AI_RECOVERY_SCAFFOLD_RESET_UNUSABLE_NATIVE_WORKER);
	const bool boundedFailoverFailureReturns =
		ShouldReturnFromSkirmishAIRecoveryBoundedQueueFailure(
			true, false, true);
	CHECK(!boundedFailoverFailureReturns &&
		GetSkirmishAIRecoveryStalledScaffoldAction(
			false, true, true, false) ==
		SKIRMISH_AI_RECOVERY_SCAFFOLD_RESET_UNUSABLE_NATIVE_WORKER);
	const bool bareFactoryDefersDisposition =
		ShouldDeferSkirmishAIRecoveryStalledDisposition(
			false, true, true, true);
	const bool replacementAttemptedWouldSell =
		ShouldSellSkirmishAIRecoveryScaffold(
			true, false, false, true, true);
	CHECK(!bareFactoryDefersDisposition && replacementAttemptedWouldSell &&
		GetSkirmishAIRecoveryStalledScaffoldAction(
			replacementAttemptedWouldSell, true, true, false) ==
		SKIRMISH_AI_RECOVERY_SCAFFOLD_RESET_UNUSABLE_NATIVE_WORKER);
	const SkirmishAIRecoveryStalledScaffoldAction unusableResetAction =
		GetSkirmishAIRecoveryStalledScaffoldAction(
			false, true, true, false);
	const bool liveForeignAssignedBuilder = true;
	// Exact cancellation is part of RESET itself, independent of the scaffold's
	// live foreign builder, so production cannot resume during the retry window.
	CHECK(liveForeignAssignedBuilder &&
		ShouldCancelSkirmishAIRecoveryPaidQueueForNativeWorkerReset(
			unusableResetAction, true, true));
	CHECK(!ShouldCancelSkirmishAIRecoveryPaidQueueForNativeWorkerReset(
		unusableResetAction, true, false)); // exact entry already vanished
	CHECK(!ShouldCancelSkirmishAIRecoveryPaidQueueForNativeWorkerReset(
		unusableResetAction, false, true)); // unrelated entry is never exact
	CHECK(!ShouldCancelSkirmishAIRecoveryPaidQueueForNativeWorkerReset(
		SKIRMISH_AI_RECOVERY_SCAFFOLD_KEEP, true, true));
	CHECK(ShouldDetachSkirmishAIRecoveryNativeWorkerWithoutDestroying(
		true, false)); // captured worker survives while the hole detaches
	CHECK(!ShouldDetachSkirmishAIRecoveryNativeWorkerWithoutDestroying(
		true, true));
	CHECK(!ShouldDetachSkirmishAIRecoveryNativeWorkerWithoutDestroying(
		false, false));
	const ThingTemplate *exactNativeVariant =
		reinterpret_cast<const ThingTemplate *>(1);
	const ThingTemplate *equivalentPrimaryVariant =
		reinterpret_cast<const ThingTemplate *>(2);
	CHECK(GetSkirmishAIRecoveryExactNativeRebuildTemplate(
		exactNativeVariant, equivalentPrimaryVariant) == exactNativeVariant);
	CHECK(ShouldClearSkirmishAIRecoveryHoleImposedUnselectable(
		true, true, false, false, false, false));
	CHECK(!ShouldClearSkirmishAIRecoveryHoleImposedUnselectable(
		false, true, false, false, false, false));
	CHECK(!ShouldClearSkirmishAIRecoveryHoleImposedUnselectable(
		true, false, false, false, false, false));
	CHECK(!ShouldClearSkirmishAIRecoveryHoleImposedUnselectable(
		true, true, true, false, false, false)); // container owns selection state
	CHECK(!ShouldClearSkirmishAIRecoveryHoleImposedUnselectable(
		true, true, false, true, false, false)); // masking owns selection state
	CHECK(!ShouldClearSkirmishAIRecoveryHoleImposedUnselectable(
		true, true, false, false, false, true)); // slaver/sold/scuttle owner
	CHECK(ShouldClearSkirmishAIRecoveryHoleImposedUnselectable(
		true, true, false, false, true, false)); // script-held alone owns no bit
	const ObjectID dockedWorkerID = static_cast<ObjectID>(91);
	const ObjectID unloadingWorkerID = static_cast<ObjectID>(93);
	const ObjectID unrelatedWorkerID = static_cast<ObjectID>(92);
	CHECK(IsExactRailedTransportDockOwnedObject(
		dockedWorkerID, INVALID_ID, dockedWorkerID));
	CHECK(IsExactRailedTransportDockOwnedObject(
		INVALID_ID, unloadingWorkerID, unloadingWorkerID));
	CHECK(!IsExactRailedTransportDockOwnedObject(
		dockedWorkerID, unloadingWorkerID,
		unrelatedWorkerID)); // unrelated ferry
	CHECK(!IsExactRailedTransportDockOwnedObject(
		INVALID_ID, INVALID_ID, dockedWorkerID));
	const int capturedNativeWorkerID = 73;
	const int invalidNativeWorkerID = -1;
	const bool capturedNativeWorkerDetached =
		ShouldDetachSkirmishAIRecoveryNativeWorkerWithoutDestroying(true, false);
	CHECK(GetSkirmishAIRecoveryNativeWorkerIDAfterOwnershipDetach(
		capturedNativeWorkerDetached, capturedNativeWorkerID,
		invalidNativeWorkerID) == invalidNativeWorkerID);
	const bool resumeGraceWouldOtherwiseReturn = true;
	CHECK(resumeGraceWouldOtherwiseReturn &&
		ShouldImmediatelyAbandonSkirmishAINativeLineageAfterCapture(
			capturedNativeWorkerDetached, true));
	const SkirmishAINativeCapturedWorkerTerminalTransition
		secondCapturedWorkerTransition =
			GetSkirmishAINativeCapturedWorkerTerminalTransition(
				capturedNativeWorkerDetached, true);
	CHECK(secondCapturedWorkerTransition.abandonImmediately);
	CHECK(secondCapturedWorkerTransition.preserveDetachedWorker);
	CHECK(secondCapturedWorkerTransition.removeHole);
	CHECK(secondCapturedWorkerTransition.removeScaffold);
	CHECK(secondCapturedWorkerTransition.clearRecycleMarker);
	CHECK(!secondCapturedWorkerTransition.spawnReplacementWorker);
	CHECK(!ShouldImmediatelyAbandonSkirmishAINativeLineageAfterCapture(
		capturedNativeWorkerDetached, false));
	CHECK(ClearSkirmishAIRecoveryNativeWorkerRecycleAttempt(
		3 * 9 + 2, 9) == 2);
	// The captured unit remains independently live while the hole observes an
	// invalid worker ID before either the assigned replacement or paid queue can
	// return progress. Both paths therefore preserve native respawn ownership and
	// cancel only the exact tracked paid duplicate.
	const bool capturedUnitSurvivesDetach = true;
	const bool assignedReplacementCanResume = true;
	const bool paidReplacementWasProgressing = true;
	CHECK(capturedUnitSurvivesDetach && assignedReplacementCanResume &&
		ShouldPreserveSkirmishAIRecoveryNativeWorkerLifecycle(
			true, false, false, false, false, false));
	CHECK(capturedUnitSurvivesDetach && paidReplacementWasProgressing &&
		ShouldCancelSkirmishAIRecoveryExactPaidQueueForNativeLifecycle(
			true, true, true, true));
	CHECK(GetSkirmishAIRecoveryNativeWorkerIDAfterOwnershipDetach(
		capturedNativeWorkerDetached, capturedNativeWorkerID,
		invalidNativeWorkerID) == invalidNativeWorkerID);
	// The first evaluation recycles the exact live hole worker.  On the next
	// earlier AI retry that worker is absent while the native respawn timer is
	// pending, so KEEP proves recovery will not restart the longer countdown.
	CHECK(GetSkirmishAIRecoveryStalledScaffoldAction(
		stalledScaffoldWouldSell, true, true, true) ==
		SKIRMISH_AI_RECOVERY_SCAFFOLD_RECYCLE_NATIVE_WORKER);
	CHECK(GetSkirmishAIRecoveryStalledScaffoldAction(
		stalledScaffoldWouldSell, true, false, false) ==
		SKIRMISH_AI_RECOVERY_SCAFFOLD_KEEP);
	// A captured, dead-present, non-dozer, or incompatible exact object cannot
	// start native respawn while its ID still resolves. Reset that exact object
	// once instead of masking the bounded disposition with KEEP forever.
	CHECK(GetSkirmishAIRecoveryStalledScaffoldAction(
		stalledScaffoldWouldSell, true, true, false) ==
		SKIRMISH_AI_RECOVERY_SCAFFOLD_RESET_UNUSABLE_NATIVE_WORKER);
	CHECK(GetSkirmishAIRecoveryStalledScaffoldAction(
		stalledScaffoldWouldSell, false, false, false) ==
		SKIRMISH_AI_RECOVERY_SCAFFOLD_SELL);
	UnsignedInt evacuationDeadline = GetSkirmishAIRecoveryEvacuationDeadline(
		100, 0, true, 60);
	CHECK(evacuationDeadline == 160);
	CHECK(GetSkirmishAIRecoveryEvacuationDeadline(
		120, evacuationDeadline, true, 60) == evacuationDeadline);
	CHECK(IsSkirmishAIRecoveryEvacuationGraceActive(
		159, evacuationDeadline, true));
	CHECK(!IsSkirmishAIRecoveryEvacuationGraceActive(
		160, evacuationDeadline, true));
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.hasBuilderFactory = false;
	input.noBuilderPath = IsSkirmishAIRecoveryBuilderPathUnavailable(
		false, IsSkirmishAIRecoveryEvacuationGraceActive(
			160, evacuationDeadline, true), false, false);
	input.protectedReserve = 750;
	CheckSkirmishAIRecoveryDecision(input, FALSE, FALSE, TRUE, FALSE, 0);
	CHECK(GetSkirmishAIRecoveryEvacuationDeadline(
		120, evacuationDeadline, false, 60) == 0);
	// Expiring a transient external or unreachable route releases its reserve
	// without latching recovery off.  A later internally progressing admission
	// becomes potential again on the next scan.
	UnsignedInt transientRouteDeadline =
		GetSkirmishAIRecoveryEvacuationDeadline(200, 0, true, 60);
	CHECK(IsSkirmishAIRecoveryFactoryPotentialDuringGrace(
		false, true, IsSkirmishAIRecoveryEvacuationGraceActive(
			259, transientRouteDeadline, true)));
	CHECK(!IsSkirmishAIRecoveryFactoryPotentialDuringGrace(
		false, true, IsSkirmishAIRecoveryEvacuationGraceActive(
			260, transientRouteDeadline, true)));
	CHECK(!ShouldLatchSkirmishAIRecoveryLastStand(true));
	CHECK(IsSkirmishAIRecoveryFactoryPotentialDuringGrace(
		true, false, false));
	CHECK(GetSkirmishAIRecoveryEvacuationDeadlineForVersion(3, 999) == 0);
	CHECK(GetSkirmishAIRecoveryEvacuationDeadlineForVersion(4, 999) == 999);
	SkirmishAIRecoveryProductionIdentity oldIdentity =
		GetSkirmishAIRecoveryProductionIdentityForVersion(
			4, 17, 23, 0, 0);
	CHECK(oldIdentity.factoryID == 0);
	CHECK(oldIdentity.productionID == 0);
	SkirmishAIRecoveryProductionIdentity savedIdentity =
		GetSkirmishAIRecoveryProductionIdentityForVersion(
			5, 17, 23, 0, 0);
	CHECK(savedIdentity.factoryID == 17);
	CHECK(savedIdentity.productionID == 23);
	CHECK(!GetSkirmishAIRecoveryProductionCancellationOwnershipForVersion(
		4, true));
	CHECK(!GetSkirmishAIRecoveryProductionCancellationOwnershipForVersion(
		5, true));
	CHECK(GetSkirmishAIRecoveryProductionCancellationOwnershipForVersion(
		6, true));
	CHECK(!GetSkirmishAIRecoveryProductionCancellationOwnershipForVersion(
		6, false));
	CHECK(!GetSkirmishAIRecoveryBuilderFailoverConsumedForVersion(6, true));
	CHECK(GetSkirmishAIRecoveryBuilderFailoverConsumedForVersion(7, true));
	CHECK(!GetSkirmishAIRecoveryBuilderFailoverConsumedForVersion(7, false));
	CHECK(IsSkirmishAIRecoveryProductionIdentityTracked(17, 23, 0, 0));
	CHECK(!IsSkirmishAIRecoveryProductionIdentityTracked(0, 23, 0, 0));
	CHECK(!IsSkirmishAIRecoveryProductionIdentityTracked(17, 0, 0, 0));
	CHECK(IsSkirmishAIRecoveryProductionIdentityMatch(
		17, 23, 17, 23, 0, 0));
	CHECK(!IsSkirmishAIRecoveryProductionIdentityMatch(
		17, 23, 18, 23, 0, 0));
	CHECK(!IsSkirmishAIRecoveryProductionIdentityMatch(
		17, 23, 17, 24, 0, 0));
	// A queued recovery identity shields earlier ordinary compatible output.
	CHECK(!ShouldAdoptSkirmishAIRecoveryProduction(true, true, true));
	CHECK(ShouldAdoptSkirmishAIRecoveryProduction(false, true, true));
	CHECK(!ShouldAdoptSkirmishAIRecoveryProduction(false, false, true));
	CHECK(!ShouldAdoptSkirmishAIRecoveryProduction(false, true, false));
	// A v4 load has no saved identity.  Load post-processing binds the
	// authoritative paid entry before the first production callback while the
	// replacement remains active and unobserved.
	CHECK(ShouldBindSkirmishAIRecoveryProductionIdentity(
		true, false, true, false,
		IsSkirmishAIRecoveryProductionIdentityTracked(
			oldIdentity.factoryID, oldIdentity.productionID, 0, 0),
		true, true, true));
	CHECK(!ShouldBindSkirmishAIRecoveryProductionIdentity(
		true, false, true, true, false, true, true, true));
	CHECK(!ShouldBindSkirmishAIRecoveryProductionIdentity(
		true, false, true, false, true, true, true, true));
	CHECK(!ShouldBindSkirmishAIRecoveryProductionIdentity(
		true, false, true, false, false, true, true, false));
	CHECK(!ShouldBindSkirmishAIRecoveryProductionIdentity(
		true, false, false, false, false, true, true, true));
	CHECK(!ShouldBindSkirmishAIRecoveryProductionIdentity(
		false, false, true, false, false, true, true, true));
	CHECK(!ShouldBindSkirmishAIRecoveryProductionIdentity(
		true, true, true, false, false, true, true, true));
	CHECK(!ShouldClearSkirmishAIRecoveryProductionIdentity(true, true));
	CHECK(ShouldClearSkirmishAIRecoveryProductionIdentity(false, true));
	CHECK(ShouldClearSkirmishAIRecoveryProductionIdentity(true, false));
	// loadPostProcess validates the migrated v5 identity against the loaded
	// production queue. A missing exact entry clears both identity and ownership.
	bool migratedV5Ownership =
		GetSkirmishAIRecoveryProductionCancellationOwnershipForVersion(
			5, false);
	if (ShouldClearSkirmishAIRecoveryProductionIdentity(true, false))
		migratedV5Ownership = false;
	CHECK(!migratedV5Ownership);
	// An ordinary compatible queue remains an authoritative paid route, but its
	// adopted identity never grants cancellation or refund authority.
	int ordinaryQueueEntries = 1;
	int ordinaryCash = 700;
	if (ShouldCancelSkirmishAIRecoveryExactPaidQueueForFailover(
			false, true, true)) {
		--ordinaryQueueEntries;
		ordinaryCash += 200;
	}
	if (ShouldCancelSkirmishAIRecoveryExactPaidQueueForNativeLifecycle(
			true, false, true, true)) {
		--ordinaryQueueEntries;
		ordinaryCash += 200;
	}
	CHECK(ordinaryQueueEntries == 1);
	CHECK(ordinaryCash == 700);
	CHECK(ShouldUseSkirmishAIRecoveryNonCancellingFailover(
		false, true, true));
	CHECK(ShouldUseSkirmishAIRecoveryUnownedQueueFailover(FALSE, 0));
	CHECK(!ShouldUseSkirmishAIRecoveryUnownedQueueFailover(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_RECOVERY_OWNERSHIP));
	CHECK(ShouldUseSkirmishAIRecoveryUnownedQueueFailover(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_NONCANCELLING_FAILOVER));
	CHECK(!ShouldUseSkirmishAIRecoveryNonCancellingFailover(
		true, true, true));
	CHECK(!ShouldUseSkirmishAIRecoveryNonCancellingFailover(
		false, false, true));
	CHECK(!ShouldUseSkirmishAIRecoveryNonCancellingFailover(
		false, true, false));
	// Disabled unowned A remains paid and bound. An independently affordable
	// healthy B adds one owned route without refunding A; tracking changes only
	// after B succeeds.
	int unownedAEntries = 1;
	int ownedBEntries = 0;
	int nonCancellingCash = 700;
	int trackedFactory = 17;
	bool trackedOwned =
		GetSkirmishAIRecoveryProductionCancellationOwnershipForVersion(5, true);
	CHECK(!trackedOwned);
	if (ShouldUseSkirmishAIRecoveryUnownedQueueFailover(FALSE, 0) &&
		ShouldUseSkirmishAIRecoveryNonCancellingFailover(
			trackedOwned, true, unownedAEntries == 1) &&
		IsSkirmishAIRecoveryNonCancellingFailoverAdmissionEligible(
			true, nonCancellingCash >= 200, true)) {
		++ownedBEntries;
		nonCancellingCash -= 200;
		trackedFactory = 18;
		trackedOwned = true;
	}
	bool unownedFailoverConsumed =
		GetSkirmishAIRecoveryBuilderFailoverConsumedAfterQueueAttempt(
			false, ownedBEntries == 1);
	CHECK(unownedAEntries == 1);
	CHECK(ownedBEntries == 1);
	CHECK(nonCancellingCash == 500);
	CHECK(trackedFactory == 18);
	CHECK(trackedOwned);
	CHECK(unownedFailoverConsumed);
	// Neither an unaffordable alternate nor a max-blocked alternate may debit,
	// cancel A, or switch identity.
	int blockedAEntries = 1;
	int blockedBEntries = 0;
	int blockedCash = 100;
	int blockedTrackedFactory = 17;
	if (IsSkirmishAIRecoveryNonCancellingFailoverAdmissionEligible(
			true, false, true) ||
		IsSkirmishAIRecoveryNonCancellingFailoverAdmissionEligible(
			false, true, true)) {
		--blockedAEntries;
		++blockedBEntries;
		blockedCash -= 200;
		blockedTrackedFactory = 18;
	}
	CHECK(blockedAEntries == 1);
	CHECK(blockedBEntries == 0);
	CHECK(blockedCash == 100);
	CHECK(blockedTrackedFactory == 17);
	// A temporarily disabled A that is progressing again never enters failover,
	// so recovery does not buy B as a duplicate.
	int temporaryAEntries = 1;
	int temporaryBEntries = 0;
	if (ShouldSearchSkirmishAIRecoveryPaidQueueFailover(
			false, false, false, true, false))
		++temporaryBEntries;
	CHECK(temporaryAEntries == 1);
	CHECK(temporaryBEntries == 0);
	// A queue created by this recovery instance retains exact cancellation and
	// refund authority; a same-cost failover leaves one paid route and net cash.
	int ownedQueueEntries = 1;
	int ownedCash = 700;
	if (ShouldCancelSkirmishAIRecoveryExactPaidQueueForFailover(
			true, true, true)) {
		--ownedQueueEntries;
		ownedCash += 200;
		++ownedQueueEntries;
		ownedCash -= 200;
	}
	bool ownedFailoverConsumed =
		GetSkirmishAIRecoveryBuilderFailoverConsumedAfterQueueAttempt(
			false, ownedQueueEntries == 1 && ownedCash == 700);
	CHECK(ownedQueueEntries == 1);
	CHECK(ownedCash == 700);
	CHECK(ownedFailoverConsumed);
	CHECK(!ShouldSearchSkirmishAIRecoveryPaidQueueFailover(
		true, false, false, true, ownedFailoverConsumed));
	CHECK(!ShouldCancelSkirmishAIRecoveryExactPaidQueueForFailover(
		true, false, true));
	CHECK(!ShouldCancelSkirmishAIRecoveryExactPaidQueueForFailover(
		true, true, false));
	// With two simultaneous native rebuild holes, each free worker remains
	// reserved for the hole that spawned it. A different worker ID and a dead
	// or foreign hole do not reserve the candidate.
	CHECK(IsSkirmishAIRecoveryReservedNativeWorker(true, 41, 41, 0));
	CHECK(!IsSkirmishAIRecoveryReservedNativeWorker(true, 41, 42, 0));
	CHECK(!IsSkirmishAIRecoveryReservedNativeWorker(false, 41, 41, 0));
	CHECK(!IsSkirmishAIRecoveryReservedNativeWorker(true, 0, 0, 0));
	// Worker A belongs to the primary hole. Replacement B may temporarily own
	// the scaffold; once B dies, the still-live compatible A must re-enter the
	// dedicated assigned-builder path rather than being treated as a respawn gap.
	CHECK(!ShouldUseSkirmishAIRecoveryNativeWorkerAsAssigned(
		true, true, true, true));
	CHECK(ShouldUseSkirmishAIRecoveryNativeWorkerAsAssigned(
		false, true, true, true));
	CHECK(!ShouldUseSkirmishAIRecoveryNativeWorkerAsAssigned(
		false, true, false, true));
	CHECK(!ShouldUseSkirmishAIRecoveryNativeWorkerAsAssigned(
		false, true, true, false));
	CHECK(!ShouldUseSkirmishAIRecoveryNativeWorkerAsAssigned(
		false, false, true, true));
	// A merely live assigned worker cannot mask the exact native worker. Each
	// operational and path condition must hold before the center binding wins.
	CHECK(IsSkirmishAIRecoveryAssignedBuilderOperational(
		true, false, false, true, true, true));
	CHECK(!IsSkirmishAIRecoveryAssignedBuilderOperational(
		true, true, false, true, true, true)); // contained
	CHECK(!IsSkirmishAIRecoveryAssignedBuilderOperational(
		true, false, true, true, true, true)); // unmanned
	CHECK(!IsSkirmishAIRecoveryAssignedBuilderOperational(
		true, false, false, false, false, true)); // no AI/DozerAI
	CHECK(!IsSkirmishAIRecoveryAssignedBuilderOperational(
		true, false, false, true, true, false)); // update cannot advance
	CHECK(!IsSkirmishAIRecoveryAssignedBuilderUsable(
		true, true, false)); // path blocked
	CHECK(!IsSkirmishAIRecoveryAssignedBuilderUsable(
		true, false, true)); // no valid build dock despite a pathable fallback
	// The legacy target-returning wrapper discards a failed dock search and can
	// leave its fallback working position path-reachable. Recovery uses the Bool
	// search result directly, so that fallback cannot claim native progress,
	// cancel an exact paid route, or suppress an ordinary compatible WorkOrder.
	const bool buildDockSearchSucceeded = false;
	const bool fallbackWorkingPositionPathReachable = true;
	const bool falsePositiveDockRoute =
		IsSkirmishAIRecoveryAssignedBuilderUsable(
			true, buildDockSearchSucceeded,
			fallbackWorkingPositionPathReachable);
	CHECK(!falsePositiveDockRoute);
	CHECK(!ShouldPreserveSkirmishAIRecoveryNativeWorkerLifecycle(
		true, true, true, true, true, falsePositiveDockRoute));
	CHECK(!ShouldCancelSkirmishAIRecoveryExactPaidQueueForNativeLifecycle(
		falsePositiveDockRoute, true, true, true));
	CHECK(!ShouldSuppressSkirmishAIRecoveryBuilderOrder(
		true, true, true, true, false, false, 0, false,
		falsePositiveDockRoute));
	CHECK(IsSkirmishAIRecoveryNativeWorkerActivelyBuilding(
		true, true, true, true, true));
	CHECK(!IsSkirmishAIRecoveryNativeWorkerActivelyBuilding(
		true, true, true, false, true)); // pending/moving, not building at dock
	CHECK(!IsSkirmishAIRecoveryNativeWorkerActivelyBuilding(
		true, true, true, true, false)); // wrong scaffold
	const bool liveUnusableAssigned =
		!IsSkirmishAIRecoveryAssignedBuilderUsable(true, true, false);
	CHECK(liveUnusableAssigned &&
		ShouldUseSkirmishAIRecoveryNativeWorkerAsAssigned(
			false, true, true, true)); // present native replaces it
	CHECK(liveUnusableAssigned &&
		ShouldPreserveSkirmishAIRecoveryNativeWorkerLifecycle(
			true, false, false, false, false, false)); // absent native retries
	const bool nativeWrongResumeTarget =
		!IsSkirmishAIRecoveryAssignedBuilderUsable(true, false, true);
	const bool nativePathBlocked =
		!IsSkirmishAIRecoveryAssignedBuilderUsable(true, true, false);
	CHECK(nativeWrongResumeTarget &&
		!ShouldPreserveSkirmishAIRecoveryNativeWorkerLifecycle(
			true, true, true, true, true, false));
	CHECK(nativePathBlocked &&
		!ShouldPreserveSkirmishAIRecoveryNativeWorkerLifecycle(
			true, true, true, true, true, false));
	CHECK(liveUnusableAssigned && nativePathBlocked &&
		!ShouldUseSkirmishAIRecoveryNativeWorkerAsAssigned(
			false, true, true, false));
	CHECK(GetSkirmishAIRecoveryStalledScaffoldAction(
		false, true, true, false) ==
		SKIRMISH_AI_RECOVERY_SCAFFOLD_RESET_UNUSABLE_NATIVE_WORKER);
	const int nativeRecycleMarker =
		MarkSkirmishAIRecoveryNativeWorkerRecycleAttempt(2, placementOffsetCount);
	CHECK(HasSkirmishAIRecoveryNativeWorkerRecycleAttempt(
		nativeRecycleMarker, placementOffsetCount));
	CHECK(GetSkirmishAIRecoveryStalledScaffoldAction(
		false, true, true, false, false) ==
		SKIRMISH_AI_RECOVERY_SCAFFOLD_RESET_UNUSABLE_NATIVE_WORKER);
	CHECK(GetSkirmishAIRecoveryStalledScaffoldAction(
		false, true, true, false, true) ==
		SKIRMISH_AI_RECOVERY_SCAFFOLD_ABANDON_NATIVE_LINEAGE);
	// The persisted recycle band survives placement advancement and replacement
	// observation, proving a respawned path-blocked worker cannot reset forever.
	CHECK(HasSkirmishAIRecoveryNativeWorkerRecycleAttempt(
		AdvanceSkirmishAIRecoveryPlacementAttempt(
			nativeRecycleMarker, placementOffsetCount), placementOffsetCount));
	CHECK(HasSkirmishAIRecoveryNativeWorkerRecycleAttempt(
		MarkSkirmishAIRecoveryObservedReplacement(
			nativeRecycleMarker, placementOffsetCount), placementOffsetCount));
	CHECK(ClearSkirmishAIRecoveryNativeWorkerRecycleAttempt(
		nativeRecycleMarker, placementOffsetCount) == 2);
	// External scaffold sale/capture or destruction can remove both members of
	// the native lineage without visiting its terminal teardown. The next
	// no-center scan clears only band 3, retaining the lower placement value so a
	// viable factory remains an ordinary recovery route instead of inheriting a
	// stale one-recycle terminal state.
	const int afterExternalNativeLineageLoss =
		ReconcileSkirmishAIRecoveryNativeWorkerRecycleAfterLineageScan(
			nativeRecycleMarker, placementOffsetCount, false, false);
	CHECK(afterExternalNativeLineageLoss == 2);
	CHECK(!HasSkirmishAIRecoveryNativeWorkerRecycleAttempt(
		afterExternalNativeLineageLoss, placementOffsetCount));
	// Bands 1 and 2 are existing placement/replacement observations, including
	// epoch-3-compatible snapshot state. A lineage scan must not modulo those
	// values merely because the current-epoch native scaffold is absent.
	CHECK(ReconcileSkirmishAIRecoveryNativeWorkerRecycleAfterLineageScan(
		placementOffsetCount + 2, placementOffsetCount, false, false) ==
		placementOffsetCount + 2);
	CHECK(ReconcileSkirmishAIRecoveryNativeWorkerRecycleAfterLineageScan(
		2 * placementOffsetCount + 2, placementOffsetCount, false, false) ==
		2 * placementOffsetCount + 2);
	CHECK(ReconcileSkirmishAIRecoveryNativeWorkerRecycleAfterLineageScan(
		3 * placementOffsetCount + 2, placementOffsetCount, false, false) == 2);
	// A live scaffold without a matching hole owns no recycle band. Clearing it
	// allows one paid factory replacement instead of indefinite native deferral.
	const int afterLiveScaffoldLosesNativeHole =
		ReconcileSkirmishAIRecoveryNativeWorkerRecycleAfterLineageScan(
			nativeRecycleMarker, placementOffsetCount, true, false);
	CHECK(afterLiveScaffoldLosesNativeHole == 2);
	CHECK(!HasSkirmishAIRecoveryNativeWorkerRecycleAttempt(
		afterLiveScaffoldLosesNativeHole, placementOffsetCount));
	CHECK(ReconcileSkirmishAIRecoveryNativeWorkerRecycleAfterLineageScan(
		nativeRecycleMarker, placementOffsetCount, false, true) ==
		nativeRecycleMarker);
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.protectedReserve = 0;
	CheckSkirmishAIRecoveryDecision(
		input, TRUE, FALSE, FALSE, FALSE, 1600);
	// Exact multi-cycle policy: transient grace, one persisted canonical recycle,
	// an absent-worker respawn gap, then deterministic lineage abandonment if the
	// respawned worker is still unusable. Clearing the band enables relocation.
	CHECK(GetSkirmishAIRecoveryStalledScaffoldAction(
		false, true, true, false,
		HasSkirmishAIRecoveryNativeWorkerRecycleAttempt(
			2, placementOffsetCount)) ==
		SKIRMISH_AI_RECOVERY_SCAFFOLD_RESET_UNUSABLE_NATIVE_WORKER);
	CHECK(GetSkirmishAIRecoveryStalledScaffoldAction(
		false, true, false, false, true) ==
		SKIRMISH_AI_RECOVERY_SCAFFOLD_KEEP);
	CHECK(GetSkirmishAIRecoveryStalledScaffoldAction(
		false, true, true, false,
		HasSkirmishAIRecoveryNativeWorkerRecycleAttempt(
			nativeRecycleMarker, placementOffsetCount)) ==
		SKIRMISH_AI_RECOVERY_SCAFFOLD_ABANDON_NATIVE_LINEAGE);
	// Only a missing exact worker or an existing usable owned compatible dozer
	// preserves current-epoch native ownership. An exact object that still
	// resolves cannot enter the hole's respawn process, so unusable variants
	// must fall through to generic recovery.
	CHECK(ShouldPreserveSkirmishAIRecoveryNativeWorkerLifecycle(
		true, false, false, false, false, false)); // absent: respawn gap
	CHECK(ShouldPreserveSkirmishAIRecoveryNativeWorkerLifecycle(
		true, true, true, true, true, true)); // usable exact native worker
	CHECK(!ShouldPreserveSkirmishAIRecoveryNativeWorkerLifecycle(
		true, true, false, true, true, true)); // captured or otherwise unowned
	CHECK(!ShouldPreserveSkirmishAIRecoveryNativeWorkerLifecycle(
		true, true, true, true, false, true)); // incompatible command set
	CHECK(!ShouldPreserveSkirmishAIRecoveryNativeWorkerLifecycle(
		true, true, true, false, true, true)); // non-dozer exact object
	CHECK(!ShouldPreserveSkirmishAIRecoveryNativeWorkerLifecycle(
		true, true, false, true, true, false)); // effectively dead but still present
	CHECK(!ShouldPreserveSkirmishAIRecoveryNativeWorkerLifecycle(
		false, false, false, false, false, false)); // unrelated/no native hole
	CHECK(!ShouldPreserveSkirmishAIRecoveryNativeWorkerLifecycle(
		true, true, true, true, true, false)); // contained
	CHECK(!ShouldPreserveSkirmishAIRecoveryNativeWorkerLifecycle(
		true, true, true, true, true, false)); // disabled/unmanned
	CHECK(!ShouldPreserveSkirmishAIRecoveryNativeWorkerLifecycle(
		true, true, true, true, true, false)); // missing DozerAI
	CHECK(!ShouldPreserveSkirmishAIRecoveryNativeWorkerLifecycle(
		true, true, true, true, true, false)); // update cannot advance
	// Epoch 3 preserves the original unconditional producer-linked native-hole
	// return. Live games and epoch 4 inspect the assigned/native worker instead.
	CHECK(ShouldPreserveSkirmishAIRecoveryNativeHoleLifecycle(
		false, true));
	CHECK(!ShouldPreserveSkirmishAIRecoveryNativeHoleLifecycle(
		true, true));
	CHECK(!ShouldPreserveSkirmishAIRecoveryNativeHoleLifecycle(
		false, false));
	// A native respawn cancels only a still-existing exact paid recovery entry.
	CHECK(ShouldCancelSkirmishAIRecoveryPaidQueueForNativeRespawn(
		true, false, true, true));
	CHECK(!ShouldCancelSkirmishAIRecoveryPaidQueueForNativeRespawn(
		true, true, true, true));
	CHECK(!ShouldCancelSkirmishAIRecoveryPaidQueueForNativeRespawn(
		true, false, false, true));
	CHECK(!ShouldCancelSkirmishAIRecoveryPaidQueueForNativeRespawn(
		true, false, true, false));
	CHECK(!ShouldCancelSkirmishAIRecoveryPaidQueueForNativeRespawn(
		false, false, true, true));
	// Current native ownership cancels its exact paid duplicate before any live
	// foreign assigned builder can return successfully from scaffold resume.
	const bool foreignAssignedBuilderLive = true;
	CHECK(foreignAssignedBuilderLive &&
		ShouldCancelSkirmishAIRecoveryExactPaidQueueForNativeLifecycle(
			true, true, true, true));
	CHECK(!ShouldCancelSkirmishAIRecoveryExactPaidQueueForNativeLifecycle(
		true, true, true, false));
	CHECK(!ShouldCancelSkirmishAIRecoveryExactPaidQueueForNativeLifecycle(
		true, true, false, true));
	CHECK(!ShouldCancelSkirmishAIRecoveryExactPaidQueueForNativeLifecycle(
		false, true, true, true));
	CHECK(!ShouldCancelSkirmishAIRecoveryExactPaidQueueForNativeLifecycle(
		true, false, true, true)); // ordinary compatible production is not owned
	evacuationDeadline = GetSkirmishAIRecoveryEvacuationDeadline(
		0xFFFFFFFEU, 0, true, 3);
	CHECK(evacuationDeadline == 1U);
	CHECK(IsSkirmishAIRecoveryEvacuationGraceActive(
		0xFFFFFFFFU, evacuationDeadline, true));
	CHECK(IsSkirmishAIRecoveryEvacuationGraceActive(
		0U, evacuationDeadline, true));
	CHECK(!IsSkirmishAIRecoveryEvacuationGraceActive(
		1U, evacuationDeadline, true));

	// With no builder route left, the completed-but-missing AI has reached a
	// genuine last stand. Retaining a construction reserve cannot help.
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.noBuilderPath = true;
	input.protectedReserve = 750;
	CheckSkirmishAIRecoveryDecision(input, FALSE, FALSE, TRUE, FALSE, 0);

	// Fund an existing unpaid builder request rather than letting the reserve
	// block its only recovery path. The runtime reuses that work order.
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.builderQueued = true;
	input.protectedReserve = 0;
	CheckSkirmishAIRecoveryDecision(input, TRUE, FALSE, FALSE, FALSE, 1600);
	// A pending unpaid request that cannot be funded yet remains retryable; it
	// must not be reported as a successful duplicate queue operation.
	input.builderAffordable = false;
	CheckSkirmishAIRecoveryDecision(input, FALSE, FALSE, FALSE, TRUE, 1600);
	// An unpaid request alone is not a surviving physical recovery route.
	input.hasBuilderFactory = false;
	input.noBuilderPath = true;
	CheckSkirmishAIRecoveryDecision(input, FALSE, FALSE, TRUE, FALSE, 0);
	// A paid queue must not reserve or charge the builder a second time.
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.builderQueuePaid = true;
	input.protectedReserve = 0;
	CheckSkirmishAIRecoveryDecision(input, FALSE, FALSE, FALSE, TRUE, 1200);
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.builderQueued = true;
	input.builderQueuePaid = true;
	input.protectedReserve = 0;
	CheckSkirmishAIRecoveryDecision(input, FALSE, FALSE, FALSE, TRUE, 1200);

	// A builder with insufficient funds or an obstructed placement keeps the
	// command center recovery pending for the bounded retry timer.
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.hasBuilder = true;
	input.commandCenterAffordable = false;
	CheckSkirmishAIRecoveryDecision(input, FALSE, FALSE, FALSE, TRUE, 1200);
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.hasBuilder = true;
	input.placementReady = false;
	CheckSkirmishAIRecoveryDecision(input, FALSE, FALSE, FALSE, TRUE, 1200);

	// Recovery cost arithmetic clamps invalid negative inputs and saturates
	// rather than wrapping when both required purchases exceed Int::max.
	CHECK(AddSkirmishAIRecoveryCost(-100, -200) == 0);
	CHECK(AddSkirmishAIRecoveryCost(-100, 5) == 5);
	CHECK(AddSkirmishAIRecoveryCost(INT_MAX, 1) == INT_MAX);
	CHECK(AddSkirmishAIRecoveryCost(INT_MAX, -1) == INT_MAX);
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.commandCenterCost = INT_MAX;
	input.builderCost = 100;
	input.protectedReserve = 0;
	CheckSkirmishAIRecoveryDecision(input, TRUE, FALSE, FALSE, FALSE, INT_MAX);
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.commandCenterCost = -10;
	input.builderCost = -20;
	input.protectedReserve = -30;
	CheckSkirmishAIRecoveryDecision(input, TRUE, FALSE, FALSE, FALSE, 0);
	input = MakeSkirmishAIRecoveryPolicyInput();
	input.protectedReserve = 2000;
	CheckSkirmishAIRecoveryDecision(input, TRUE, FALSE, FALSE, FALSE, 2000);

	// The recovery mode policy must follow the real engine enum values. This
	// catches drift from hard-coded mode integers while keeping unsupported
	// shell, replay, single-player, and none modes isolated.
	CHECK(!IsSkirmishAIRecoveryGameMode(GAME_SINGLE_PLAYER));
	CHECK(IsSkirmishAIRecoveryGameMode(GAME_LAN));
	CHECK(IsSkirmishAIRecoveryGameMode(GAME_SKIRMISH));
	CHECK(!IsSkirmishAIRecoveryGameMode(GAME_REPLAY));
	CHECK(!IsSkirmishAIRecoveryGameMode(GAME_SHELL));
	CHECK(IsSkirmishAIRecoveryGameMode(GAME_INTERNET));
	CHECK(!IsSkirmishAIRecoveryGameMode(GAME_NONE));
	CHECK(!IsSkirmishAIRecoveryGameMode(99));

	// Retry frame zero is the unset sentinel, even when the current frame is
	// large. Scheduled deadlines use unsigned wrap-safe comparisons and never
	// publish zero, including an exact wrap from UINT_MAX + 1.
	CHECK(IsSkirmishAIRecoveryRetryDue(0xF0000000U, 0U));
	CHECK(GetSkirmishAIRecoveryRetryFrame(0xF0000000U, 0U) == 0xF0000000U);
	CHECK(GetSkirmishAIRecoveryRetryFrame(0U, 0U) == 1U);
	CHECK(!IsSkirmishAIRecoveryRetryDue(99U, 100U));
	CHECK(IsSkirmishAIRecoveryRetryDue(100U, 100U));
	CHECK(IsSkirmishAIRecoveryRetryDue(101U, 100U));
	CHECK(!IsSkirmishAIRecoveryBoundedGraceExpired(100U, 0U));
	CHECK(!IsSkirmishAIRecoveryBoundedGraceExpired(99U, 100U));
	CHECK(IsSkirmishAIRecoveryBoundedGraceExpired(100U, 100U));
	CHECK(ShouldReleaseSkirmishAIRecoveryReserveForExpiredGrace(
		true, true));
	CHECK(!ShouldReleaseSkirmishAIRecoveryReserveForExpiredGrace(
		true, false));
	CHECK(!ShouldReleaseSkirmishAIRecoveryReserveForExpiredGrace(
		false, true));
	CHECK(ShouldClearSkirmishAIRecoveryDeadlineForProgressingRoute(
		true, false));
	CHECK(ShouldClearSkirmishAIRecoveryDeadlineForProgressingRoute(
		false, true));
	CHECK(!ShouldClearSkirmishAIRecoveryDeadlineForProgressingRoute(
		false, false));
	CHECK(ShouldDeferSkirmishAIRecoveryStalledDisposition(
		true, false, true, true)); // progressing paid queue always defers disposition
	CHECK(!ShouldDeferSkirmishAIRecoveryStalledDisposition(
		false, true, false, true)); // factory capability cannot mask native RESET
	CHECK(!ShouldDeferSkirmishAIRecoveryStalledDisposition(
		false, false, false, true));
	const bool queueFullAdvancingFactory =
		IsSkirmishAIRecoveryFactoryAdmissionInternallyProgressing(
			false, true, false, true);
	CHECK(ShouldDeferSkirmishAIRecoveryStalledDisposition(
		false, queueFullAdvancingFactory, false, false));
	const bool unfinishedFactoryWithFinisher =
		IsSkirmishAIRecoveryFactoryPotentialDuringGrace(true, true, false);
	CHECK(ShouldDeferSkirmishAIRecoveryStalledDisposition(
		false, unfinishedFactoryWithFinisher, false, false));
	// Model the live order: a paid replacement emerged, was observed, then became
	// geographically unusable while a healthy factory remained CANMAKE_OK. The
	// attempt marker closes the one-purchase queue gate, so bare factory potential
	// cannot defer the scaffold disposition forever.
	const int observedReplacementAttempt =
		MarkSkirmishAIRecoveryObservedReplacement(
			MarkSkirmishAIRecoveryScaffoldReplacementAttempt(
				0, placementOffsetCount), placementOffsetCount);
	const bool replacementBudgetSpent =
		HasSkirmishAIRecoveryScaffoldReplacementAttempt(
			observedReplacementAttempt, placementOffsetCount);
	const bool observedUnreachableReplacement =
		HasSkirmishAIRecoveryObservedReplacement(
			observedReplacementAttempt, placementOffsetCount);
	const bool replacementQueueGateOpen = !replacementBudgetSpent;
	CHECK(!replacementQueueGateOpen);
	CHECK(!ShouldDeferSkirmishAIRecoveryStalledDisposition(
		false, true, replacementBudgetSpent, false));
	const bool observedReplacementWouldSell =
		ShouldSellSkirmishAIRecoveryScaffold(
			true, false, false, replacementBudgetSpent, true);
	CHECK(observedUnreachableReplacement && observedReplacementWouldSell);
	CHECK(GetSkirmishAIRecoveryStalledScaffoldAction(
		observedReplacementWouldSell, false, false, false) ==
		SKIRMISH_AI_RECOVERY_SCAFFOLD_SELL);
	CHECK(ShouldClearSkirmishAIRecoveryDeadlineForProgressingRoute(
		false, IsSkirmishAIRecoveryFactoryAdmissionInternallyProgressing(
			false, true, false, true)));
	CHECK(!ShouldClearSkirmishAIRecoveryDeadlineForProgressingRoute(
		false, IsSkirmishAIRecoveryFactoryAdmissionInternallyProgressing(
			false, true, false, false)));
	CHECK(GetSkirmishAIRecoveryRetryFrame(100U, 5U) == 105U);
	CHECK(!IsSkirmishAIRecoveryRetryDue(0xFFFFFFFEU, 1U));
	CHECK(!IsSkirmishAIRecoveryRetryDue(0xFFFFFFFFU, 1U));
	CHECK(!IsSkirmishAIRecoveryRetryDue(0U, 1U));
	CHECK(IsSkirmishAIRecoveryRetryDue(1U, 1U));
	CHECK(IsSkirmishAIRecoveryBoundedGraceExpired(1U, 0xFFFFFFFEU));
	CHECK(GetSkirmishAIRecoveryRetryFrame(0xFFFFFFFEU, 3U) == 1U);
	CHECK(GetSkirmishAIRecoveryRetryFrame(0xFFFFFFFFU, 1U) == 1U);
}

static void TestSkirmishAIReplayEpoch()
{
	// The rendered and headless clients must agree before scoring enemy assets.
	for (int mode = 0; mode < 2; ++mode)
	{
		const bool ghost = mode == 0;
		const bool headless = !ghost;
		CHECK(ShouldHideFoggedObject(ghost, headless, false, true, false, false));
		CHECK(!ShouldHideFoggedObject(ghost, headless, false, true, true, false));
		CHECK(ShouldHideFoggedObject(ghost, headless, false, true, true, true));
		CHECK(!ShouldHideFoggedObject(ghost, headless, true, true, false, false));
		CHECK(ShouldHideFoggedObject(ghost, headless, true, false, true, false));
	}
	// Default-draw objects have no fog memory in either client.
	CHECK(!ShouldHideFoggedObject(false, false, false, true, false, false));

	UnicodeString unmarked = L"Aug 14 2026 21:00:00";
	CHECK(GetSkirmishAIReplayEpoch(unmarked) == SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
	CHECK(!ReplayVersionUsesSkirmishAILivenessRecovery(unmarked));

	// Live games always use the current and recovery paths. Replays retain the
	// behavior selected by their recording epoch; an unknown epoch is legacy.
	const Int replayEpochs[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
	const Bool expectedReplayCurrentBehavior[] =
		{ FALSE, FALSE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE };
	const Bool expectedReplayRecoveryBehavior[] =
		{ FALSE, FALSE, FALSE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE };
	const Bool expectedRecoveryCRCFields[] =
		{ FALSE, FALSE, FALSE, FALSE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE };
	const Bool expectedCancellationOwnership[] =
		{ FALSE, FALSE, FALSE, FALSE, FALSE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE };
	const Bool expectedUnownedQueueFailover[] =
		{ FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE };
	const Bool expectedBoundedFailover[] =
		{ FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE };
	const Bool expectedResourceWorkerPreservation[] =
		{ FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE };
	const Bool expectedStrategyBehavior[] =
		{ FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE };
	const Bool expectedProductionBehavior[] =
		{ FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE };
	const Bool expectedTacticalBehavior[] =
		{ FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, TRUE, TRUE, TRUE, TRUE, TRUE, TRUE };
	for (Int i = 0; i < (Int)ARRAY_SIZE(replayEpochs); ++i)
	{
		CHECK(ShouldUseSkirmishAICurrentBehavior(FALSE, replayEpochs[i]));
		CHECK(ShouldUseSkirmishAIRecoveryBehavior(FALSE, replayEpochs[i]));
		CHECK(ShouldUseSkirmishAIRecoveryNativeHoleOwnership(FALSE, replayEpochs[i]));
		CHECK(ShouldIncludeSkirmishAIRecoveryCRCFields(FALSE, replayEpochs[i]));
		CHECK(ShouldUseSkirmishAIRecoveryCancellationOwnership(
			FALSE, replayEpochs[i]));
		CHECK(ShouldIncludeSkirmishAIRecoveryCancellationOwnershipCRCField(
			FALSE, replayEpochs[i]));
		CHECK(ShouldUseSkirmishAIRecoveryUnownedQueueFailover(
			FALSE, replayEpochs[i]));
		CHECK(ShouldUseSkirmishAIRecoveryBoundedFailover(
			FALSE, replayEpochs[i]));
		CHECK(ShouldIncludeSkirmishAIRecoveryFailoverConsumedCRCField(
			FALSE, replayEpochs[i]));
		CHECK(ShouldUseSkirmishAIRecoveryResourceWorkerPreservation(
			FALSE, replayEpochs[i]));
		CHECK(ShouldUseSkirmishAIStrategyBehavior(FALSE, replayEpochs[i]));
		CHECK(ShouldIncludeSkirmishAIStrategyCRCFields(FALSE, replayEpochs[i]));
		CHECK(ShouldUseSkirmishAIProductionBehavior(FALSE, replayEpochs[i]));
		CHECK(ShouldIncludeSkirmishAIProductionCRCFields(FALSE, replayEpochs[i]));
		CHECK(ShouldUseSkirmishAITacticalBehavior(FALSE, replayEpochs[i]));
		CHECK(ShouldIncludeSkirmishAITacticalCRCFields(FALSE, replayEpochs[i]));
		CHECK(ShouldUseSkirmishAIInfrastructureBehavior(FALSE, replayEpochs[i]));
		CHECK(ShouldUseSkirmishAIAdaptiveGlobalRng(FALSE, replayEpochs[i]));
		CHECK(ShouldUseSkirmishAICounterRng(FALSE, replayEpochs[i]));
		CHECK(ShouldUseSkirmishAIAdaptiveGlobalRng(TRUE, replayEpochs[i]) ==
			(replayEpochs[i] == SKIRMISH_AI_REPLAY_EPOCH_ADAPTIVE_GLOBAL_RNG ||
				replayEpochs[i] == SKIRMISH_AI_REPLAY_EPOCH_COUNTER_RNG ||
				replayEpochs[i] == SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_GLOBAL_RNG ||
				replayEpochs[i] == SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_COUNTER_RNG));
		CHECK(ShouldUseSkirmishAIAlliedCoordinationBehavior(FALSE, replayEpochs[i]));
		CHECK(ShouldIncludeSkirmishAIAlliedCoordinationCRCFields(FALSE, replayEpochs[i]));
		CHECK(ShouldUseSkirmishAIAlliedCoordinationBehavior(TRUE, replayEpochs[i]) ==
			(replayEpochs[i] == SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_GLOBAL_RNG ||
			 replayEpochs[i] == SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_COUNTER_RNG));
		CHECK(ShouldIncludeSkirmishAIAlliedCoordinationCRCFields(TRUE, replayEpochs[i]) ==
			(replayEpochs[i] == SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_GLOBAL_RNG ||
			 replayEpochs[i] == SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_COUNTER_RNG));
		CHECK(ShouldUseSkirmishAICounterRng(TRUE, replayEpochs[i]) ==
			(replayEpochs[i] == SKIRMISH_AI_REPLAY_EPOCH_COUNTER_RNG ||
				replayEpochs[i] == SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_COUNTER_RNG));
		CHECK(ShouldUseSkirmishAICurrentBehavior(TRUE, replayEpochs[i])
			== expectedReplayCurrentBehavior[i]);
		CHECK(ShouldUseSkirmishAIRecoveryBehavior(TRUE, replayEpochs[i])
			== expectedReplayRecoveryBehavior[i]);
		CHECK(ShouldUseSkirmishAIRecoveryNativeHoleOwnership(TRUE, replayEpochs[i])
			== expectedRecoveryCRCFields[i]);
		CHECK(ShouldIncludeSkirmishAIRecoveryCRCFields(TRUE, replayEpochs[i])
			== expectedRecoveryCRCFields[i]);
		CHECK(ShouldUseSkirmishAIRecoveryCancellationOwnership(
			TRUE, replayEpochs[i]) == expectedCancellationOwnership[i]);
		CHECK(ShouldIncludeSkirmishAIRecoveryCancellationOwnershipCRCField(
			TRUE, replayEpochs[i]) == expectedCancellationOwnership[i]);
		CHECK(ShouldUseSkirmishAIRecoveryUnownedQueueFailover(
			TRUE, replayEpochs[i]) == expectedUnownedQueueFailover[i]);
		CHECK(ShouldUseSkirmishAIRecoveryBoundedFailover(
			TRUE, replayEpochs[i]) == expectedBoundedFailover[i]);
		CHECK(ShouldIncludeSkirmishAIRecoveryFailoverConsumedCRCField(
			TRUE, replayEpochs[i]) == expectedBoundedFailover[i]);
		CHECK(ShouldUseSkirmishAIRecoveryResourceWorkerPreservation(
			TRUE, replayEpochs[i]) == expectedResourceWorkerPreservation[i]);
		CHECK(ShouldUseSkirmishAIStrategyBehavior(TRUE, replayEpochs[i])
			== expectedStrategyBehavior[i]);
		CHECK(ShouldIncludeSkirmishAIStrategyCRCFields(TRUE, replayEpochs[i])
			== expectedStrategyBehavior[i]);
		CHECK(ShouldUseSkirmishAIProductionBehavior(TRUE, replayEpochs[i])
			== expectedProductionBehavior[i]);
		CHECK(ShouldIncludeSkirmishAIProductionCRCFields(TRUE, replayEpochs[i])
			== expectedProductionBehavior[i]);
		CHECK(ShouldUseSkirmishAITacticalBehavior(TRUE, replayEpochs[i])
			== expectedTacticalBehavior[i]);
		CHECK(ShouldIncludeSkirmishAITacticalCRCFields(TRUE, replayEpochs[i])
			== expectedTacticalBehavior[i]);
		CHECK(ShouldUseSkirmishAIInfrastructureBehavior(TRUE, replayEpochs[i])
			== (replayEpochs[i] == SKIRMISH_AI_REPLAY_EPOCH_INFRASTRUCTURE ||
				replayEpochs[i] == SKIRMISH_AI_REPLAY_EPOCH_ADAPTIVE_GLOBAL_RNG ||
				replayEpochs[i] == SKIRMISH_AI_REPLAY_EPOCH_COUNTER_RNG ||
				replayEpochs[i] == SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_GLOBAL_RNG ||
				replayEpochs[i] == SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_COUNTER_RNG));
	}

	UnicodeString livenessOnly = unmarked;
	MarkReplayVersionForSkirmishAILivenessRecovery(livenessOnly);
	CHECK(livenessOnly.compare(L"Aug 14 2026 21:00:00 [SkirmishAILiveness=1]") == 0);
	CHECK(GetSkirmishAIReplayEpoch(livenessOnly) == SKIRMISH_AI_REPLAY_EPOCH_PR6_LIVENESS);
	CHECK(ReplayVersionUsesSkirmishAILivenessRecovery(livenessOnly));
	CHECK(!ShouldUseSkirmishAICurrentBehavior(true, SKIRMISH_AI_REPLAY_EPOCH_PR6_LIVENESS));

	UnicodeString adaptiveGlobalRngEpoch = unmarked;
	MarkReplayVersionForSkirmishAIAdaptiveGlobalRngEpoch(adaptiveGlobalRngEpoch);
	CHECK(adaptiveGlobalRngEpoch.compare(L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=13]") == 0);
	CHECK(GetSkirmishAIReplayEpoch(adaptiveGlobalRngEpoch) == SKIRMISH_AI_REPLAY_EPOCH_ADAPTIVE_GLOBAL_RNG);
	CHECK(ReplayVersionUsesSkirmishAILivenessRecovery(adaptiveGlobalRngEpoch));
	CHECK(ShouldUseSkirmishAICurrentBehavior(true, SKIRMISH_AI_REPLAY_EPOCH_ADAPTIVE_GLOBAL_RNG));
	CHECK(!ShouldUseSkirmishAICounterRng(true, SKIRMISH_AI_REPLAY_EPOCH_ADAPTIVE_GLOBAL_RNG));

	UnicodeString currentEpoch = unmarked;
	MarkReplayVersionForSkirmishAICurrentEpoch(currentEpoch);
	CHECK(GetSkirmishAIReplayEpoch(currentEpoch) == GetSkirmishAIReplayRecordingEpoch());
	CHECK(ReplayVersionUsesSkirmishAILivenessRecovery(currentEpoch));
	CHECK(ShouldUseSkirmishAICurrentBehavior(TRUE, GetSkirmishAIReplayRecordingEpoch()));
	CHECK(ShouldUseSkirmishAICounterRng(TRUE, GetSkirmishAIReplayRecordingEpoch()) ==
		BuildSupportsSkirmishAICounterRngPlanning());
	UnicodeString repeatedCurrentEpoch = currentEpoch;
	MarkReplayVersionForSkirmishAICurrentEpoch(currentEpoch);
	CHECK(currentEpoch == repeatedCurrentEpoch);

	UnicodeString recordingWithoutCounterPlanning = unmarked;
	MarkReplayVersionForSkirmishAIRecordingCapability(
		recordingWithoutCounterPlanning, FALSE);
	CHECK(GetSkirmishAIReplayEpoch(recordingWithoutCounterPlanning) ==
		SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_GLOBAL_RNG);
	UnicodeString recordingWithCounterPlanning = unmarked;
	MarkReplayVersionForSkirmishAIRecordingCapability(
		recordingWithCounterPlanning, TRUE);
	CHECK(GetSkirmishAIReplayEpoch(recordingWithCounterPlanning) ==
		SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_COUNTER_RNG);

	UnicodeString architectureRecordingEpoch = unmarked;
	MarkReplayVersionForSkirmishAIRecordingEpoch(architectureRecordingEpoch);
#if defined(_WIN64)
	CHECK(BuildSupportsSkirmishAICounterRngPlanning());
	CHECK(GetSkirmishAIReplayEpoch(architectureRecordingEpoch) ==
		SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_COUNTER_RNG);
	CHECK(GetSkirmishAIReplayRecordingEpoch() ==
		SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_COUNTER_RNG);
#else
	CHECK(!BuildSupportsSkirmishAICounterRngPlanning());
	CHECK(GetSkirmishAIReplayEpoch(architectureRecordingEpoch) ==
		SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_GLOBAL_RNG);
	CHECK(GetSkirmishAIReplayRecordingEpoch() ==
		SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_GLOBAL_RNG);
#endif
	CHECK(GetSkirmishAIReplayRecordingEpoch() ==
		GetSkirmishAIReplayEpoch(architectureRecordingEpoch));
	// The recording header keeps the path marker first and the architecture's
	// AI marker last. Playback must restamp each released epoch exactly.
	for (Int supportsCounterRng = 0; supportsCounterRng < 2; ++supportsCounterRng)
	{
		UnicodeString recordingHeader = unmarked;
		MarkReplayVersionForPathfindQueueCurrentEpoch(recordingHeader);
		MarkReplayVersionForSkirmishAIRecordingCapability(
			recordingHeader, supportsCounterRng != 0);
		CHECK(GetPathfindQueueReplayEpoch(recordingHeader) ==
			PATHFIND_QUEUE_REPLAY_EPOCH_CURRENT);
		CHECK(GetSkirmishAIReplayEpoch(recordingHeader) ==
			(supportsCounterRng ? SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_COUNTER_RNG :
				SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_GLOBAL_RNG));
	}
	for (Int epoch = SKIRMISH_AI_REPLAY_EPOCH_CURRENT;
		epoch <= SKIRMISH_AI_REPLAY_EPOCH_LATEST; ++epoch)
	{
		UnicodeString compatibleHeader = unmarked;
		MarkReplayVersionForPathfindQueueCurrentEpoch(compatibleHeader);
		MarkReplayVersionForSkirmishAIPlaybackCompatibilityEpoch(
			compatibleHeader, epoch);
		CHECK(GetSkirmishAIReplayEpoch(compatibleHeader) == epoch);
		CHECK(ShouldUseSkirmishAIAlliedCoordinationBehavior(TRUE, epoch) ==
			(epoch == SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_GLOBAL_RNG ||
			 epoch == SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_COUNTER_RNG));
		CHECK(ShouldIncludeSkirmishAIAlliedCoordinationCRCFields(TRUE, epoch) ==
			(epoch == SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_GLOBAL_RNG ||
			 epoch == SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_COUNTER_RNG));
		CHECK(ShouldUseSkirmishAITacticalBehavior(TRUE, epoch) ==
			(epoch >= SKIRMISH_AI_REPLAY_EPOCH_TACTICAL_ADAPTATION));
		CHECK(ShouldUseSkirmishAIInfrastructureBehavior(TRUE, epoch) ==
			(epoch >= SKIRMISH_AI_REPLAY_EPOCH_INFRASTRUCTURE));
		CHECK(GetPathfindQueueReplayEpoch(compatibleHeader) ==
			PATHFIND_QUEUE_REPLAY_EPOCH_CURRENT);
		CHECK(ShouldUseSkirmishAIAdaptiveGlobalRng(TRUE, epoch) ==
			(epoch >= SKIRMISH_AI_REPLAY_EPOCH_ADAPTIVE_GLOBAL_RNG));
		CHECK(ShouldUseSkirmishAICounterRng(TRUE, epoch) ==
			(epoch == SKIRMISH_AI_REPLAY_EPOCH_COUNTER_RNG ||
			epoch == SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_COUNTER_RNG));
		UnicodeString repeatedHeader = compatibleHeader;
		MarkReplayVersionForSkirmishAIPlaybackCompatibilityEpoch(
			repeatedHeader, epoch);
		CHECK(repeatedHeader == compatibleHeader);
	}
	UnicodeString unknownCompatibilityHeader = unmarked;
	MarkReplayVersionForSkirmishAIPlaybackCompatibilityEpoch(
		unknownCompatibilityHeader, SKIRMISH_AI_REPLAY_EPOCH_LATEST + 1);
	CHECK(GetSkirmishAIReplayEpoch(unknownCompatibilityHeader) ==
		SKIRMISH_AI_REPLAY_EPOCH_LATEST);
	CHECK(!ShouldUseSkirmishAICurrentBehavior(TRUE, SKIRMISH_AI_REPLAY_EPOCH_PR6_LIVENESS));
	CHECK(!ShouldUseSkirmishAIRecoveryBehavior(TRUE, SKIRMISH_AI_REPLAY_EPOCH_PR6_LIVENESS));

	// Epoch 2 is already shipped behavior and must continue to select current
	// behavior without opting into the newer recovery behavior.
	UnicodeString preservedEpoch2 =
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=2]";
	CHECK(GetSkirmishAIReplayEpoch(preservedEpoch2) == SKIRMISH_AI_REPLAY_EPOCH_CURRENT);
	CHECK(ReplayVersionUsesSkirmishAILivenessRecovery(preservedEpoch2));
	CHECK(ShouldUseSkirmishAICurrentBehavior(TRUE, SKIRMISH_AI_REPLAY_EPOCH_CURRENT));
	CHECK(!ShouldUseSkirmishAIRecoveryBehavior(TRUE, SKIRMISH_AI_REPLAY_EPOCH_CURRENT));
	MarkReplayVersionForSkirmishAICurrentEpoch(preservedEpoch2);
	CHECK(preservedEpoch2.compare(L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=2]") == 0);
	UnicodeString compatibilityEpoch2 = unmarked;
	MarkReplayVersionForSkirmishAICurrentCompatibilityEpoch(compatibilityEpoch2);
	CHECK(compatibilityEpoch2.compare(L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=2]") == 0);
	CHECK(GetSkirmishAIReplayEpoch(compatibilityEpoch2) == SKIRMISH_AI_REPLAY_EPOCH_CURRENT);
	CHECK(ShouldUseSkirmishAICurrentBehavior(TRUE, SKIRMISH_AI_REPLAY_EPOCH_CURRENT));
	CHECK(!ShouldUseSkirmishAIRecoveryBehavior(TRUE, SKIRMISH_AI_REPLAY_EPOCH_CURRENT));
	MarkReplayVersionForSkirmishAICurrentCompatibilityEpoch(compatibilityEpoch2);
	CHECK(compatibilityEpoch2.compare(L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=2]") == 0);

	// Epoch 3 retains the recovery behavior and CRC layout used by existing
	// recordings. The explicit compatibility writer remains idempotent.
	UnicodeString recoveryEpoch3 = unmarked;
	MarkReplayVersionForSkirmishAIRecoveryEpoch(recoveryEpoch3);
	CHECK(recoveryEpoch3.compare(L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=3]") == 0);
	CHECK(GetSkirmishAIReplayEpoch(recoveryEpoch3) == SKIRMISH_AI_REPLAY_EPOCH_RECOVERY);
	CHECK(ReplayVersionUsesSkirmishAILivenessRecovery(recoveryEpoch3));
	CHECK(ShouldUseSkirmishAICurrentBehavior(TRUE, SKIRMISH_AI_REPLAY_EPOCH_RECOVERY));
	CHECK(ShouldUseSkirmishAIRecoveryBehavior(TRUE, SKIRMISH_AI_REPLAY_EPOCH_RECOVERY));
	CHECK(!ShouldIncludeSkirmishAIRecoveryCRCFields(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_RECOVERY));
	CHECK(!ShouldUseSkirmishAIRecoveryNativeHoleOwnership(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_RECOVERY));
	CHECK(ShouldPreserveSkirmishAIRecoveryNativeHoleLifecycle(
		ShouldUseSkirmishAIRecoveryNativeHoleOwnership(
			TRUE, SKIRMISH_AI_REPLAY_EPOCH_RECOVERY), true));
	MarkReplayVersionForSkirmishAIRecoveryEpoch(recoveryEpoch3);
	CHECK(recoveryEpoch3.compare(L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=3]") == 0);
	UnicodeString compatibilityEpoch3 = recoveryEpoch3;
	MarkReplayVersionForSkirmishAICurrentCompatibilityEpoch(compatibilityEpoch3);
	CHECK(compatibilityEpoch3.compare(L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=3]") == 0);

	// Epoch 4 retains its original decision rules and exact CRC extension:
	// deadline, factory ID, and production ID, without cancellation ownership.
	UnicodeString recoveryCRCEpoch = unmarked;
	MarkReplayVersionForSkirmishAIRecoveryCRCEpoch(recoveryCRCEpoch);
	CHECK(recoveryCRCEpoch.compare(L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=4]") == 0);
	CHECK(GetSkirmishAIReplayEpoch(recoveryCRCEpoch) ==
		SKIRMISH_AI_REPLAY_EPOCH_RECOVERY_CRC);
	CHECK(ReplayVersionUsesSkirmishAILivenessRecovery(recoveryCRCEpoch));
	CHECK(ShouldUseSkirmishAICurrentBehavior(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_RECOVERY_CRC));
	CHECK(ShouldUseSkirmishAIRecoveryBehavior(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_RECOVERY_CRC));
	CHECK(ShouldIncludeSkirmishAIRecoveryCRCFields(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_RECOVERY_CRC));
	CHECK(!ShouldUseSkirmishAIRecoveryCancellationOwnership(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_RECOVERY_CRC));
	CHECK(!ShouldIncludeSkirmishAIRecoveryCancellationOwnershipCRCField(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_RECOVERY_CRC));
	const bool epoch4StoredCancellationOwnership = false;
	const bool epoch4EffectiveCancellationOwnership =
		!ShouldUseSkirmishAIRecoveryCancellationOwnership(
			TRUE, SKIRMISH_AI_REPLAY_EPOCH_RECOVERY_CRC) ||
		epoch4StoredCancellationOwnership;
	CHECK(ShouldCancelSkirmishAIRecoveryExactPaidQueueForFailover(
		epoch4EffectiveCancellationOwnership, true, true));
	const bool epoch4EffectiveReplacementAttempted =
		ShouldUseSkirmishAIRecoveryCancellationOwnership(
			TRUE, SKIRMISH_AI_REPLAY_EPOCH_RECOVERY_CRC) && true;
	CHECK(ShouldDeferSkirmishAIRecoveryStalledDisposition(
		false, true, epoch4EffectiveReplacementAttempted, false));
	CHECK(ShouldUseSkirmishAIRecoveryNativeHoleOwnership(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_RECOVERY_CRC));
	CHECK(!ShouldPreserveSkirmishAIRecoveryNativeHoleLifecycle(
		ShouldUseSkirmishAIRecoveryNativeHoleOwnership(
			TRUE, SKIRMISH_AI_REPLAY_EPOCH_RECOVERY_CRC), true));
	MarkReplayVersionForSkirmishAIRecoveryCRCEpoch(recoveryCRCEpoch);
	CHECK(recoveryCRCEpoch.compare(L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=4]") == 0);

	// Epoch 5 opts into cancellation ownership in both decisions and CRC state,
	// but retains the original refusal to replace an unowned bounded queue.
	UnicodeString recoveryOwnershipEpoch = unmarked;
	MarkReplayVersionForSkirmishAIRecoveryOwnershipEpoch(recoveryOwnershipEpoch);
	CHECK(recoveryOwnershipEpoch.compare(
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=5]") == 0);
	CHECK(GetSkirmishAIReplayEpoch(recoveryOwnershipEpoch) ==
		SKIRMISH_AI_REPLAY_EPOCH_RECOVERY_OWNERSHIP);
	CHECK(ShouldUseSkirmishAIRecoveryCancellationOwnership(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_RECOVERY_OWNERSHIP));
	CHECK(ShouldIncludeSkirmishAIRecoveryCancellationOwnershipCRCField(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_RECOVERY_OWNERSHIP));
	CHECK(!ShouldCancelSkirmishAIRecoveryExactPaidQueueForFailover(
		false, true, true));
	CHECK(!ShouldUseSkirmishAIRecoveryUnownedQueueFailover(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_RECOVERY_OWNERSHIP));
	CHECK(!ShouldDeferSkirmishAIRecoveryStalledDisposition(
		false, true, true, false));
	MarkReplayVersionForSkirmishAIRecoveryOwnershipEpoch(
		recoveryOwnershipEpoch);
	CHECK(recoveryOwnershipEpoch.compare(
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=5]") == 0);

	// Epoch 6 keeps the epoch-5 CRC layout and enables only the independently
	// funded, non-cancelling unowned-queue failover.
	UnicodeString nonCancellingFailoverEpoch = unmarked;
	MarkReplayVersionForSkirmishAINonCancellingFailoverEpoch(
		nonCancellingFailoverEpoch);
	CHECK(nonCancellingFailoverEpoch.compare(
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=6]") == 0);
	CHECK(GetSkirmishAIReplayEpoch(nonCancellingFailoverEpoch) ==
		SKIRMISH_AI_REPLAY_EPOCH_NONCANCELLING_FAILOVER);
	CHECK(ShouldUseSkirmishAIRecoveryCancellationOwnership(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_NONCANCELLING_FAILOVER));
	CHECK(ShouldIncludeSkirmishAIRecoveryCancellationOwnershipCRCField(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_NONCANCELLING_FAILOVER));
	CHECK(ShouldUseSkirmishAIRecoveryUnownedQueueFailover(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_NONCANCELLING_FAILOVER));
	CHECK(!ShouldUseSkirmishAIRecoveryBoundedFailover(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_NONCANCELLING_FAILOVER));
	CHECK(!ShouldIncludeSkirmishAIRecoveryFailoverConsumedCRCField(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_NONCANCELLING_FAILOVER));
	CHECK(ShouldSearchSkirmishAIRecoveryPaidQueueFailover(
		true, false, false,
		ShouldUseSkirmishAIRecoveryBoundedFailover(
			TRUE, SKIRMISH_AI_REPLAY_EPOCH_NONCANCELLING_FAILOVER), true));
	MarkReplayVersionForSkirmishAINonCancellingFailoverEpoch(
		nonCancellingFailoverEpoch);
	CHECK(nonCancellingFailoverEpoch.compare(
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=6]") == 0);

	// Epoch 7 keeps its additional CRC field and decision gate, consuming one
	// successful paid-queue failover per recovery episode without opting into
	// resource-worker preservation.
	UnicodeString boundedFailoverEpoch = unmarked;
	MarkReplayVersionForSkirmishAIBoundedFailoverEpoch(boundedFailoverEpoch);
	CHECK(boundedFailoverEpoch.compare(
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=7]") == 0);
	CHECK(GetSkirmishAIReplayEpoch(boundedFailoverEpoch) ==
		SKIRMISH_AI_REPLAY_EPOCH_BOUNDED_FAILOVER);
	CHECK(ShouldUseSkirmishAIRecoveryBoundedFailover(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_BOUNDED_FAILOVER));
	CHECK(ShouldIncludeSkirmishAIRecoveryFailoverConsumedCRCField(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_BOUNDED_FAILOVER));
	CHECK(!ShouldUseSkirmishAIRecoveryResourceWorkerPreservation(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_BOUNDED_FAILOVER));
	CHECK(!ShouldSearchSkirmishAIRecoveryPaidQueueFailover(
		true, false, false,
		ShouldUseSkirmishAIRecoveryBoundedFailover(
			TRUE, SKIRMISH_AI_REPLAY_EPOCH_BOUNDED_FAILOVER), true));
	MarkReplayVersionForSkirmishAIBoundedFailoverEpoch(boundedFailoverEpoch);
	CHECK(boundedFailoverEpoch.compare(
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=7]") == 0);

	// Epoch 8 retains the complete epoch-7 CRC layout and enables only the
	// low-cash recovery resource-worker routing change.
	UnicodeString resourceWorkerPreservationEpoch = unmarked;
	MarkReplayVersionForSkirmishAIResourceWorkerPreservationEpoch(
		resourceWorkerPreservationEpoch);
	CHECK(resourceWorkerPreservationEpoch.compare(
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=8]") == 0);

	// Epoch 9 remains the strategy-controller compatibility epoch. Epoch 10
	// preserves Stage 3 production; released epochs 11/12 add tactical and
	// infrastructure behavior. New combined recordings use epochs 13/14.
	UnicodeString strategyControllerEpoch = unmarked;
	MarkReplayVersionForSkirmishAIStrategyControllerEpoch(strategyControllerEpoch);
	CHECK(strategyControllerEpoch.compare(
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=9]") == 0);
	CHECK(GetSkirmishAIReplayEpoch(strategyControllerEpoch) ==
		SKIRMISH_AI_REPLAY_EPOCH_STRATEGY_CONTROLLER);
	CHECK(ShouldUseSkirmishAICurrentBehavior(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_STRATEGY_CONTROLLER));
	CHECK(ShouldUseSkirmishAIRecoveryBehavior(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_STRATEGY_CONTROLLER));
	CHECK(ShouldUseSkirmishAIStrategyBehavior(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_STRATEGY_CONTROLLER));
	CHECK(ShouldIncludeSkirmishAIStrategyCRCFields(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_STRATEGY_CONTROLLER));
	MarkReplayVersionForSkirmishAIStrategyControllerEpoch(
		strategyControllerEpoch);
	CHECK(strategyControllerEpoch.compare(
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=9]") == 0);
	UnicodeString productionEpoch = unmarked;
	MarkReplayVersionForSkirmishAIProductionEpoch(productionEpoch);
	CHECK(productionEpoch.compare(
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=10]") == 0);
	CHECK(GetSkirmishAIReplayEpoch(productionEpoch) ==
		SKIRMISH_AI_REPLAY_EPOCH_PRODUCTION);
	CHECK(ShouldUseSkirmishAICurrentBehavior(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_PRODUCTION));
	CHECK(ShouldUseSkirmishAIRecoveryBehavior(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_PRODUCTION));
	CHECK(ShouldUseSkirmishAIStrategyBehavior(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_PRODUCTION));
	CHECK(ShouldIncludeSkirmishAIStrategyCRCFields(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_PRODUCTION));
	CHECK(ShouldUseSkirmishAIProductionBehavior(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_PRODUCTION));
	CHECK(ShouldIncludeSkirmishAIProductionCRCFields(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_PRODUCTION));
	CHECK(!ShouldUseSkirmishAITacticalBehavior(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_PRODUCTION));
	CHECK(!ShouldIncludeSkirmishAITacticalCRCFields(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_PRODUCTION));
	MarkReplayVersionForSkirmishAIProductionEpoch(productionEpoch);
	CHECK(productionEpoch.compare(
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=10]") == 0);

	UnicodeString tacticalAdaptationEpoch = unmarked;
	MarkReplayVersionForSkirmishAITacticalAdaptationEpoch(tacticalAdaptationEpoch);
	CHECK(tacticalAdaptationEpoch.compare(
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=11]") == 0);
	CHECK(!ShouldUseSkirmishAIInfrastructureBehavior(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_TACTICAL_ADAPTATION));
	UnicodeString infrastructureEpoch = unmarked;
	MarkReplayVersionForSkirmishAIInfrastructureEpoch(infrastructureEpoch);
	CHECK(infrastructureEpoch.compare(
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=12]") == 0);
	CHECK(GetSkirmishAIReplayEpoch(infrastructureEpoch) ==
		SKIRMISH_AI_REPLAY_EPOCH_INFRASTRUCTURE);
	CHECK(ShouldUseSkirmishAIInfrastructureBehavior(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_INFRASTRUCTURE));
	CHECK(ShouldUseSkirmishAITacticalBehavior(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_INFRASTRUCTURE));
	CHECK(ShouldUseSkirmishAIProductionBehavior(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_INFRASTRUCTURE));
	CHECK(GetSkirmishAIReplayEpoch(tacticalAdaptationEpoch) ==
		SKIRMISH_AI_REPLAY_EPOCH_TACTICAL_ADAPTATION);
	CHECK(ShouldUseSkirmishAICurrentBehavior(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_TACTICAL_ADAPTATION));
	CHECK(ShouldUseSkirmishAIRecoveryBehavior(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_TACTICAL_ADAPTATION));
	CHECK(ShouldUseSkirmishAIStrategyBehavior(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_TACTICAL_ADAPTATION));
	CHECK(ShouldUseSkirmishAIProductionBehavior(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_TACTICAL_ADAPTATION));
	CHECK(ShouldIncludeSkirmishAITacticalCRCFields(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_TACTICAL_ADAPTATION));
	MarkReplayVersionForSkirmishAITacticalAdaptationEpoch(tacticalAdaptationEpoch);
	CHECK(tacticalAdaptationEpoch.compare(
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=11]") == 0);
	CHECK(GetSkirmishAIReplayEpoch(resourceWorkerPreservationEpoch) ==
		SKIRMISH_AI_REPLAY_EPOCH_RESOURCE_WORKER_PRESERVATION);
	CHECK(ShouldUseSkirmishAIRecoveryBoundedFailover(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_RESOURCE_WORKER_PRESERVATION));
	CHECK(ShouldIncludeSkirmishAIRecoveryFailoverConsumedCRCField(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_RESOURCE_WORKER_PRESERVATION));
	CHECK(ShouldUseSkirmishAIRecoveryResourceWorkerPreservation(
		TRUE, SKIRMISH_AI_REPLAY_EPOCH_RESOURCE_WORKER_PRESERVATION));
	MarkReplayVersionForSkirmishAIResourceWorkerPreservationEpoch(
		resourceWorkerPreservationEpoch);
	CHECK(resourceWorkerPreservationEpoch.compare(
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=8]") == 0);

	UnicodeString unrelatedSuffix = L"Aug 14 2026 21:00:00 [SkirmishAILiveness=2]";
	CHECK(GetSkirmishAIReplayEpoch(unrelatedSuffix) == SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
	CHECK(!ReplayVersionUsesSkirmishAILivenessRecovery(unrelatedSuffix));
	UnicodeString alliedGlobal = L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=15]";
	CHECK(GetSkirmishAIReplayEpoch(alliedGlobal) == SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_GLOBAL_RNG);
	UnicodeString alliedCounter = L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=16]";
	CHECK(GetSkirmishAIReplayEpoch(alliedCounter) == SKIRMISH_AI_REPLAY_EPOCH_ALLIED_COORDINATION_COUNTER_RNG);
	UnicodeString mixedAlliedMarkers =
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=15] [SkirmishAIEpoch=16]";
	CHECK(GetSkirmishAIReplayEpoch(mixedAlliedMarkers) == SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
	UnicodeString duplicateAlliedGlobal =
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=15] [SkirmishAIEpoch=15]";
	CHECK(GetSkirmishAIReplayEpoch(duplicateAlliedGlobal) == SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
	UnicodeString duplicateAlliedCounter =
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=16] [SkirmishAIEpoch=16]";
	CHECK(GetSkirmishAIReplayEpoch(duplicateAlliedCounter) == SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
	UnicodeString futureEpoch = L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=17]";
	CHECK(GetSkirmishAIReplayEpoch(futureEpoch) == SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
	UnicodeString malformedEpoch = L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=x]";
	CHECK(GetSkirmishAIReplayEpoch(malformedEpoch) == SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
	UnicodeString mixedMarkers =
		L"Aug 14 2026 21:00:00 [SkirmishAILiveness=1] [SkirmishAIEpoch=3]";
	CHECK(GetSkirmishAIReplayEpoch(mixedMarkers) == SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
	UnicodeString mixedEpoch2Markers =
		L"Aug 14 2026 21:00:00 [SkirmishAILiveness=1] [SkirmishAIEpoch=2]";
	CHECK(GetSkirmishAIReplayEpoch(mixedEpoch2Markers) == SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
	UnicodeString mixedEpoch2And3 =
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=2] [SkirmishAIEpoch=3]";
	CHECK(GetSkirmishAIReplayEpoch(mixedEpoch2And3) == SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
	UnicodeString mixedEpoch3And4 =
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=3] [SkirmishAIEpoch=4]";
	CHECK(GetSkirmishAIReplayEpoch(mixedEpoch3And4) == SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
	UnicodeString malformedRecoveryEpoch =
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=03]";
	CHECK(GetSkirmishAIReplayEpoch(malformedRecoveryEpoch) == SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
	UnicodeString unterminatedRecoveryEpoch =
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=3";
	CHECK(GetSkirmishAIReplayEpoch(unterminatedRecoveryEpoch) == SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
	UnicodeString trailingRecoveryGarbage =
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=3] trailing";
	CHECK(GetSkirmishAIReplayEpoch(trailingRecoveryGarbage) == SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
	UnicodeString duplicateEpoch2Markers =
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=2] [SkirmishAIEpoch=2]";
	CHECK(GetSkirmishAIReplayEpoch(duplicateEpoch2Markers) == SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
	UnicodeString duplicateMarkers =
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=3] [SkirmishAIEpoch=3]";
	CHECK(GetSkirmishAIReplayEpoch(duplicateMarkers) == SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
	UnicodeString unknownThenCurrent =
		L"Aug 14 2026 21:00:00 [SkirmishAIEpoch=17] [SkirmishAIEpoch=14]";
	CHECK(GetSkirmishAIReplayEpoch(unknownThenCurrent) == SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
	UnicodeString malformedThenLiveness =
		L"Aug 14 2026 21:00:00 [SkirmishAILiveness=x] [SkirmishAILiveness=1]";
	CHECK(GetSkirmishAIReplayEpoch(malformedThenLiveness) == SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
	UnicodeString unknownWriterInput = futureEpoch;
	MarkReplayVersionForSkirmishAICurrentEpoch(unknownWriterInput);
	CHECK(unknownWriterInput.compare(futureEpoch) == 0);
	CHECK(!ShouldUseSkirmishAICurrentBehavior(TRUE, 17));
	CHECK(ShouldUseSkirmishAICounterRng(false, SKIRMISH_AI_REPLAY_EPOCH_LEGACY));
	UnicodeString compatibilityMalformed = malformedRecoveryEpoch;
	MarkReplayVersionForSkirmishAICurrentCompatibilityEpoch(compatibilityMalformed);
	CHECK(compatibilityMalformed == malformedRecoveryEpoch);
	UnicodeString compatibilityDuplicate = duplicateEpoch2Markers;
	MarkReplayVersionForSkirmishAICurrentCompatibilityEpoch(compatibilityDuplicate);
	CHECK(compatibilityDuplicate == duplicateEpoch2Markers);
	UnicodeString compatibilityMixed = mixedEpoch2And3;
	MarkReplayVersionForSkirmishAICurrentCompatibilityEpoch(compatibilityMixed);
	CHECK(compatibilityMixed == mixedEpoch2And3);
	UnicodeString compatibilityUnknown = futureEpoch;
	MarkReplayVersionForSkirmishAICurrentCompatibilityEpoch(compatibilityUnknown);
	CHECK(compatibilityUnknown == futureEpoch);
	CHECK(ShouldUseSkirmishAICurrentBehavior(TRUE, 9));
	CHECK(ShouldUseSkirmishAIRecoveryBehavior(TRUE, 9));
	CHECK(ShouldIncludeSkirmishAIRecoveryCRCFields(TRUE, 9));
	CHECK(ShouldUseSkirmishAIRecoveryNativeHoleOwnership(TRUE, 9));
	CHECK(ShouldUseSkirmishAIRecoveryResourceWorkerPreservation(TRUE, 9));
	CHECK(ShouldUseSkirmishAIStrategyBehavior(TRUE, 9));
	CHECK(ShouldIncludeSkirmishAIStrategyCRCFields(TRUE, 9));
	CHECK(!ShouldUseSkirmishAIStrategyBehavior(TRUE, 8));
	CHECK(!ShouldIncludeSkirmishAIStrategyCRCFields(TRUE, 8));
}

static void TestPathfindQueueReplayEpoch()
{
	UnicodeString unmarked = L"Aug 14 2026 21:00:00";
	CHECK(GetPathfindQueueReplayEpoch(unmarked) == PATHFIND_QUEUE_REPLAY_EPOCH_LEGACY);
	CHECK(!ReplayVersionUsesPathfindQueueCapacity(unmarked));

	UnicodeString marked = unmarked;
	MarkReplayVersionForPathfindQueueCurrentEpoch(marked);
	CHECK(GetPathfindQueueReplayEpoch(marked) == PATHFIND_QUEUE_REPLAY_EPOCH_CURRENT);
	CHECK(ReplayVersionUsesPathfindQueueCapacity(marked));
	CHECK(GetSkirmishAIReplayEpoch(marked) == SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
	CHECK(ShouldUsePathfindQueueCapacity(false, false));
	CHECK(!ShouldUsePathfindQueueCapacity(true, false));
	CHECK(ShouldUsePathfindQueueCapacity(true, true));
	CHECK(GetPathfindCellInfoCapacityForPolicy(false, false, false) == PATHFIND_CELL_INFO_LEGACY_CAPACITY);
	CHECK(GetPathfindCellInfoCapacityForPolicy(true, true, false) == PATHFIND_CELL_INFO_LEGACY_CAPACITY);
	CHECK(GetPathfindCellInfoCapacityForPolicy(true, true, true) == PATHFIND_CELL_INFO_CURRENT_CAPACITY);
	CHECK(GetPathfindCellInfoCapacityForPolicy(true, false, false) == PATHFIND_CELL_INFO_CURRENT_CAPACITY);

	UnicodeString pathCompatibility = unmarked;
	MarkReplayVersionForPathfindQueueCurrentEpoch(pathCompatibility);
	MarkReplayVersionForSkirmishAICurrentCompatibilityEpoch(pathCompatibility);
	CHECK(pathCompatibility.compare(
		L"Aug 14 2026 21:00:00 [PathfindQueueEpoch=1] [SkirmishAIEpoch=2]") == 0);
	CHECK(GetPathfindQueueReplayEpoch(pathCompatibility) == PATHFIND_QUEUE_REPLAY_EPOCH_CURRENT);
	CHECK(GetSkirmishAIReplayEpoch(pathCompatibility) == SKIRMISH_AI_REPLAY_EPOCH_CURRENT);
	MarkReplayVersionForPathfindQueueCurrentEpoch(pathCompatibility);
	MarkReplayVersionForSkirmishAICurrentCompatibilityEpoch(pathCompatibility);
	CHECK(pathCompatibility.compare(
		L"Aug 14 2026 21:00:00 [PathfindQueueEpoch=1] [SkirmishAIEpoch=2]") == 0);

	UnicodeString pathEpoch2 =
		L"Aug 14 2026 21:00:00 [PathfindQueueEpoch=1] [SkirmishAIEpoch=2]";
	CHECK(GetPathfindQueueReplayEpoch(pathEpoch2) == PATHFIND_QUEUE_REPLAY_EPOCH_CURRENT);
	CHECK(GetSkirmishAIReplayEpoch(pathEpoch2) == SKIRMISH_AI_REPLAY_EPOCH_CURRENT);
	CHECK(ShouldUseSkirmishAICurrentBehavior(TRUE, GetSkirmishAIReplayEpoch(pathEpoch2)));
	CHECK(!ShouldUseSkirmishAIRecoveryBehavior(TRUE, GetSkirmishAIReplayEpoch(pathEpoch2)));

	UnicodeString combined = unmarked;
	MarkReplayVersionForPathfindQueueCurrentEpoch(combined);
	MarkReplayVersionForSkirmishAICurrentEpoch(combined);
	CHECK(GetPathfindQueueReplayEpoch(combined) == PATHFIND_QUEUE_REPLAY_EPOCH_CURRENT);
	CHECK(GetSkirmishAIReplayEpoch(combined) == GetSkirmishAIReplayRecordingEpoch());
	CHECK(GetSkirmishAIReplayEpoch(combined) ==
		GetSkirmishAIReplayRecordingEpoch());
	CHECK(ShouldUseSkirmishAICurrentBehavior(TRUE, GetSkirmishAIReplayEpoch(combined)));
	CHECK(ShouldUseSkirmishAIRecoveryBehavior(TRUE, GetSkirmishAIReplayEpoch(combined)));
	CHECK(ShouldUseSkirmishAITacticalBehavior(TRUE, GetSkirmishAIReplayEpoch(combined)));
	MarkReplayVersionForPathfindQueueCurrentEpoch(combined);
	MarkReplayVersionForSkirmishAICurrentEpoch(combined);
	CHECK(GetSkirmishAIReplayEpoch(combined) == GetSkirmishAIReplayRecordingEpoch());

	UnicodeString pathAdaptiveGlobalRng = unmarked;
	MarkReplayVersionForPathfindQueueCurrentEpoch(pathAdaptiveGlobalRng);
	MarkReplayVersionForSkirmishAIAdaptiveGlobalRngEpoch(pathAdaptiveGlobalRng);
	CHECK(GetPathfindQueueReplayEpoch(pathAdaptiveGlobalRng) == PATHFIND_QUEUE_REPLAY_EPOCH_CURRENT);
	CHECK(GetSkirmishAIReplayEpoch(pathAdaptiveGlobalRng) ==
		SKIRMISH_AI_REPLAY_EPOCH_ADAPTIVE_GLOBAL_RNG);
	CHECK(!ShouldUseSkirmishAICounterRng(true,
		GetSkirmishAIReplayEpoch(pathAdaptiveGlobalRng)));

	UnicodeString pathLiveness = unmarked;
	MarkReplayVersionForPathfindQueueCurrentEpoch(pathLiveness);
	MarkReplayVersionForSkirmishAILivenessRecovery(pathLiveness);
	CHECK(GetPathfindQueueReplayEpoch(pathLiveness) == PATHFIND_QUEUE_REPLAY_EPOCH_CURRENT);
	CHECK(GetSkirmishAIReplayEpoch(pathLiveness) == SKIRMISH_AI_REPLAY_EPOCH_PR6_LIVENESS);

	UnicodeString duplicate = marked;
	duplicate.concat(GetPathfindQueueReplayMarker());
	CHECK(GetPathfindQueueReplayEpoch(duplicate) == PATHFIND_QUEUE_REPLAY_EPOCH_LEGACY);

	UnicodeString unknown = unmarked;
	unknown.concat(L" [PathfindQueueEpoch=2]");
	CHECK(GetPathfindQueueReplayEpoch(unknown) == PATHFIND_QUEUE_REPLAY_EPOCH_LEGACY);

	UnicodeString idempotent = marked;
	MarkReplayVersionForPathfindQueueCurrentEpoch(idempotent);
	CHECK(idempotent == marked);
}

static void TestSkirmishAICorrectnessPolicies()
{
	const Int currentPlanToken = 1;
	const Int previousPlanToken = 2;
	const Int *currentPlan = &currentPlanToken;
	const Int *previousPlan = &previousPlanToken;
	CHECK(GetSkirmishAutomaticConstructionPlan(currentPlan, previousPlan) == currentPlan);
	CHECK(GetSkirmishAutomaticConstructionPlan(static_cast<const Int *>(nullptr), previousPlan) == nullptr);

	CHECK(GetSupplyDefenseMemoryFrames(30) == 300);

	CHECK(ShouldPreferSkirmishRetaliation(true, true));
	CHECK(!ShouldPreferSkirmishRetaliation(false, true));
	CHECK(!ShouldPreferSkirmishRetaliation(true, false));

	CHECK(HasSkirmishRallyOffset(1.01f, 0.0f));
	CHECK(HasSkirmishRallyOffset(-1.01f, 0.0f));
	CHECK(HasSkirmishRallyOffset(0.0f, 1.01f));
	CHECK(HasSkirmishRallyOffset(0.0f, -1.01f));
	CHECK(!HasSkirmishRallyOffset(1.0f, -1.0f));
	CHECK(!HasSkirmishRallyOffset(-1.0f, 1.0f));
}

static void TestSkirmishAIProductionPolicies()
{
	SkirmishAICostRange costs = MakeSkirmishAICostRange();
	costs = AddSkirmishAIUnitCost(costs, 800, 2, 5);
	costs = AddSkirmishAIUnitCost(costs, 300, 1, 3);
	CHECK(costs.minimumCost == 1900);
	CHECK(costs.plannedCost == 4900);

	CHECK(GetSkirmishAIPriorityBandWidth(100, SKIRMISH_AI_DIFFICULTY_EASY) == 0);
	CHECK(GetSkirmishAIPriorityBandWidth(100, SKIRMISH_AI_DIFFICULTY_NORMAL) == 5);
	CHECK(GetSkirmishAIPriorityBandWidth(100, SKIRMISH_AI_DIFFICULTY_HARD) == 10);
	CHECK(GetSkirmishAIPriorityBandWidth(-5, SKIRMISH_AI_DIFFICULTY_NORMAL) == 1);
	CHECK(GetSkirmishAIPriorityBandWidth(-5, SKIRMISH_AI_DIFFICULTY_HARD) == 2);
	CHECK(IsSkirmishAIPriorityAdmitted(95, 100, SKIRMISH_AI_DIFFICULTY_NORMAL));
	CHECK(!IsSkirmishAIPriorityAdmitted(94, 100, SKIRMISH_AI_DIFFICULTY_NORMAL));
	CHECK(!IsSkirmishAIPriorityAdmitted(99, 100, SKIRMISH_AI_DIFFICULTY_EASY));
	CHECK(IsSkirmishAIPriorityAdmitted(
		(-2147483647 - 1), (-2147483647 - 1), SKIRMISH_AI_DIFFICULTY_HARD));
	CHECK(ShouldReplaceSkirmishAIHighestPriority(false, -99999, -99999));
	CHECK(ShouldReplaceSkirmishAIHighestPriority(false, (-2147483647 - 1), (-2147483647 - 1)));
	CHECK(!ShouldReplaceSkirmishAIHighestPriority(true, -100000, -99999));

	CHECK(GetSkirmishAIReserve(1200, 900) == 1200);
	CHECK(GetSkirmishAIReserve(1200, 1800) == 1800);
	CHECK(IsSkirmishAIAffordable(5000, 1900, 1200));
	CHECK(!IsSkirmishAIAffordable(3000, 1900, 1200));
	CHECK(ShouldRetrySkirmishAIReserve(false, true, false));
	CHECK(!ShouldRetrySkirmishAIReserve(true, true, false));
	CHECK(!ShouldRetrySkirmishAIReserve(false, false, false));
	CHECK(!ShouldRetrySkirmishAIReserve(false, true, true));
	CHECK(IsSkirmishAICriticalRebuildStartable(true, true, true, true, true));
	CHECK(!IsSkirmishAICriticalRebuildStartable(true, true, true, false, true));
	CHECK(!IsSkirmishAICriticalRebuildStartable(true, true, true, true, false));
	CHECK(ShouldSkirmishAIConsiderRebuild(true, false, false, false));
	CHECK(ShouldSkirmishAIConsiderRebuild(false, true, false, false));
	CHECK(ShouldSkirmishAIConsiderRebuild(false, false, true, true));
	CHECK(!ShouldSkirmishAIConsiderRebuild(false, false, true, false));
	CHECK(!ShouldSkirmishAIConsiderRebuild(false, false, false, true));

	CHECK(GetSkirmishAIProductionEntryWaitFrames(900, 25.0f, true, 4) == 675);
	CHECK(GetSkirmishAIProductionEntryWaitFrames(900, 25.0f, false, 4) == 900);
	CHECK(GetSkirmishAIProductionEntryWaitFrames(0, 25.0f, true, 4) == 0);
	CHECK(GetSkirmishAIProductionEntryWaitFrames(-1, 25.0f, true, 4) == 0);
	CHECK(GetSkirmishAIProductionEntryWaitFrames(900, -25.0f, true, 4) == 900);
	CHECK(GetSkirmishAIProductionEntryWaitFrames(900, 125.0f, true, 4) == 0);
	CHECK(GetSkirmishAIProductionEntryWaitFrames(900, 25.0f, false, 0) == 900);
	CHECK(GetSkirmishAIUnitsRemainingAfterProductionEntry(0, 4) == 0);
	CHECK(GetSkirmishAIUnitsRemainingAfterProductionEntry(4, 4) == 0);
	CHECK(GetSkirmishAIUnitsRemainingAfterProductionEntry(5, 4) == 1);
	CHECK(GetSkirmishAIUnitsRemainingAfterProductionEntry(5, 0) == 4);
	Int batchWorkOrderEntries = 0;
	Int requiredUnitsRemaining = 1;
	Int optionalUnitsRemaining = 3;
	while (requiredUnitsRemaining > 0) {
		requiredUnitsRemaining = GetSkirmishAIUnitsRemainingAfterProductionEntry(
			requiredUnitsRemaining, 4);
		batchWorkOrderEntries++;
	}
	while (optionalUnitsRemaining > 0) {
		optionalUnitsRemaining = GetSkirmishAIUnitsRemainingAfterProductionEntry(
			optionalUnitsRemaining, 4);
		batchWorkOrderEntries++;
	}
	CHECK(batchWorkOrderEntries == 2);
	Int projectedLoads[2] = { 100, 100 };
	Int compatibleFactories[2] = { 1, 1 };
	CHECK(GetSkirmishAILeastLoadedFactoryIndex(projectedLoads, compatibleFactories, 2) == 0);
	projectedLoads[0] = AddSkirmishAIFrameValue(projectedLoads[0], 300);
	CHECK(GetSkirmishAILeastLoadedFactoryIndex(projectedLoads, compatibleFactories, 2) == 1);
	compatibleFactories[1] = 0;
	CHECK(GetSkirmishAILeastLoadedFactoryIndex(projectedLoads, compatibleFactories, 2) == 0);
	CHECK(GetSkirmishAILeastLoadedFactoryIndex(projectedLoads, compatibleFactories, 0) == -1);

	CHECK(!IsSkirmishAIGroundRouteTarget(true, false, false, false));
	CHECK(!IsSkirmishAIGroundRouteTarget(false, true, false, false));
	CHECK(IsSkirmishAIGroundRouteTarget(false, false, true, false));
	CHECK(IsSkirmishAIGroundRouteTarget(false, false, false, true));

	CHECK(GetSkirmishAICounterFitScore(1000, 0, 0, 1000, 1000, 0, 0) == 300);
	CHECK(GetSkirmishAICounterFitScore(1000, 0, 0, 1000, 500, 0, 0) == 150);
	CHECK(GetSkirmishAICounterFitScore(1000, 1000, 0, 2000, 1000, 0, 0) == 75);
	CHECK(GetSkirmishAICounterFitScore(0, 0, 0, 1000, 1000, 1000, 1000) == 0);

	SkirmishAITeamScoreInput input;
	input.configuredPriority = 10;
	input.counterFitScore = 300;
	input.resources = 6000;
	input.minimumCost = 2000;
	input.plannedCost = 4000;
	input.reserve = 1000;
	input.factoryWaitFrames = 15 * 30;
	input.logicFramesPerSecond = 30;
	input.routeClass = SKIRMISH_AI_ROUTE_GROUND_REACHABLE;
	input.recentLossCount = 1;
	input.recentPathFailureCount = 1;

	input.difficulty = SKIRMISH_AI_DIFFICULTY_HARD;
	SkirmishAITeamScoreResult hard = ScoreSkirmishAITeam(input);
	CHECK(hard.economyScore == 100);
	CHECK(hard.factoryWaitScore == -125);
	CHECK(hard.routeScore == 50);
	CHECK(hard.lossScore == -75);
	CHECK(hard.pathFailureScore == -100);
	CHECK(hard.rawContextScore == 150);
	CHECK(hard.finalScore == 10150);

	input.difficulty = SKIRMISH_AI_DIFFICULTY_NORMAL;
	CHECK(ScoreSkirmishAITeam(input).finalScore == 10075);
	input.difficulty = SKIRMISH_AI_DIFFICULTY_EASY;
	CHECK(ScoreSkirmishAITeam(input).finalScore == 10037);
	input.resources = 4500;
	CHECK(ScoreSkirmishAITeam(input).economyScore == -150);
	input.resources = 2500;
	CHECK(ScoreSkirmishAITeam(input).economyScore == -350);

	input.counterFitScore = 3000;
	input.resources = 0;
	input.recentLossCount = 20;
	input.recentPathFailureCount = 20;
	input.factoryWaitFrames = 300 * 30;
	input.routeClass = SKIRMISH_AI_ROUTE_GROUND_UNREACHABLE;
	input.difficulty = SKIRMISH_AI_DIFFICULTY_HARD;
	CHECK(ScoreSkirmishAITeam(input).counterFitScore == 300);
	CHECK(ScoreSkirmishAITeam(input, true).counterFitScore == 500);
	CHECK(ScoreSkirmishAITeam(input).factoryWaitScore == -250);
	CHECK(ScoreSkirmishAITeam(input).lossScore == -225);
	CHECK(ScoreSkirmishAITeam(input).pathFailureScore == -300);
	CHECK(ScoreSkirmishAITeam(input).rawContextScore == -1000);
	CHECK(ScoreSkirmishAITeam(input, true).rawContextScore == -875);

	CHECK(GetSkirmishAIRouteScore(SKIRMISH_AI_ROUTE_GROUND_REACHABLE) == 50);
	CHECK(GetSkirmishAIRouteScore(SKIRMISH_AI_ROUTE_UNKNOWN) == 0);
	CHECK(GetSkirmishAIRouteScore(SKIRMISH_AI_ROUTE_MIXED_UNREACHABLE) == -125);
	CHECK(GetSkirmishAIRouteScore(SKIRMISH_AI_ROUTE_GROUND_UNREACHABLE) == -250);
	CHECK(IsSkirmishAITeamScoreTie(1200, 1200));
	CHECK(!IsSkirmishAITeamScoreTie(1200, 1199));
	CHECK(GetSkirmishAIFinalScore(2147483647, 1000, 100) ==
		(__int64)2147483647 * 1000 + 1000);
	CHECK(!IsSkirmishAITeamScoreTie(
		(__int64)2147483647 * 1000, (__int64)2147483646 * 1000));
	CHECK(GetSkirmishAITieSelectionIndex(1, 99) == 0);
	CHECK(GetSkirmishAITieSelectionIndex(3, 2) == 2);
}

static void TestSkirmishAIStage3Policies()
{
	// Stage 3 keeps a single aggregate reserve boundary for ordinary
	// production.  The max operation and the affordability check must remain
	// well-defined at the signed 32-bit limit.
	const Int maximumInt = 2147483647;
	CHECK(GetSkirmishAIAggregateReserve(1200, 900, 1000) == 1200);
	CHECK(GetSkirmishAIAggregateReserve(1200, 1800, 1000) == 1800);
	CHECK(GetSkirmishAIAggregateReserve(1200, 900, 2400) == 2400);
	CHECK(GetSkirmishAIAggregateReserve(-1, -2, -3) == 0);
	CHECK(GetSkirmishAIAggregateReserve(
		maximumInt, maximumInt, maximumInt) == maximumInt);
	CHECK(IsSkirmishAIAffordable(maximumInt, maximumInt, 0));
	CHECK(!IsSkirmishAIAffordable(maximumInt, maximumInt, 1));
	CHECK(!IsSkirmishAIAffordable(maximumInt, maximumInt, maximumInt));
	CHECK(IsSkirmishAIAffordable(0, -1, -1));
	CHECK(!IsSkirmishAIAffordable(-1, 0, 0));

	// Fortify and Assault deliberately amplify the same deterministic counter
	// fit signal; Balanced retains the unweighted score.
	CHECK(GetSkirmishAIProductionCounterFitScore(
		300, SKIRMISH_AI_PRODUCTION_BALANCED) == 300);
	CHECK(GetSkirmishAIProductionCounterFitScore(
		300, SKIRMISH_AI_PRODUCTION_FORTIFY) == 400);
	CHECK(GetSkirmishAIProductionCounterFitScore(
		300, SKIRMISH_AI_PRODUCTION_ASSAULT) == 500);
	CHECK(GetSkirmishAIProductionCounterFitScore(
		-20, SKIRMISH_AI_PRODUCTION_ASSAULT) == 0);
	CHECK(GetSkirmishAIProductionCounterFitScore(
		1000, SKIRMISH_AI_PRODUCTION_FORTIFY) == 400);
	SkirmishAITeamScoreInput weightedScoreInput;
	weightedScoreInput.configuredPriority = 1;
	weightedScoreInput.counterFitScore = 500;
	weightedScoreInput.resources = 0;
	weightedScoreInput.minimumCost = 0;
	weightedScoreInput.plannedCost = 0;
	weightedScoreInput.reserve = 0;
	weightedScoreInput.factoryWaitFrames = 0;
	weightedScoreInput.logicFramesPerSecond = LOGICFRAMES_PER_SECOND;
	weightedScoreInput.routeClass = SKIRMISH_AI_ROUTE_UNKNOWN;
	weightedScoreInput.recentLossCount = 0;
	weightedScoreInput.recentPathFailureCount = 0;
	weightedScoreInput.difficulty = SKIRMISH_AI_DIFFICULTY_HARD;
	CHECK(ScoreSkirmishAITeam(weightedScoreInput).counterFitScore == 300);
	CHECK(ScoreSkirmishAITeam(weightedScoreInput, true).counterFitScore == 500);

	// Offensive powers require a live hostile slot with at least one object.
	// This prevents the historical end-of-game fallback to a human ally.
	CHECK(IsSkirmishAIOffensiveTargetEligible(true, true, true));
	CHECK(!IsSkirmishAIOffensiveTargetEligible(false, true, true));
	CHECK(!IsSkirmishAIOffensiveTargetEligible(true, false, true));
	CHECK(!IsSkirmishAIOffensiveTargetEligible(true, true, false));
	CHECK(HasSkirmishAIOffensiveTargetObjects(false, true, false));
	CHECK(!HasSkirmishAIOffensiveTargetObjects(false, false, true));
	CHECK(HasSkirmishAIOffensiveTargetObjects(true, false, true));
	CHECK(!HasSkirmishAIOffensiveTargetObjects(true, true, false));
	CHECK(IsSkirmishAIOffensiveTargetObjectEligible(
		true, true, false, false, false, false, false, false,
		false, false, false, false, 1));
	CHECK(!IsSkirmishAIOffensiveTargetObjectEligible(
		true, true, true, false, false, false, false, false,
		false, false, false, false, 1000));
	CHECK(IsSkirmishAIOffensiveTargetObjectEligible(
		true, true, false, false, false, false, true, false,
		false, false, false, false, 1000));
	CHECK(IsSkirmishAIOffensiveTargetObjectEligible(
		true, true, false, false, false, false, false, true,
		false, false, false, false, 1000));
	CHECK(!IsSkirmishAIOffensiveTargetObjectEligible(
		true, true, false, false, false, false, false, false,
		true, false, false, false, 1000));
	CHECK(IsSkirmishAIOffensiveTargetObjectEligible(
		true, true, false, false, false, false, false, false,
		false, false, false, false, 0));

	// Aggregate demand scales with every usable center and counts only assigned,
	// available collectors. One pending collector suppresses duplicate work.
	CHECK(GetSkirmishAISupplyCollectorDemand(8, 3, false) == 5);
	CHECK(GetSkirmishAISupplyCollectorDemand(8, 8, false) == 0);
	CHECK(GetSkirmishAISupplyCollectorDemand(8, 3, true) == 0);
	CHECK(GetSkirmishAISupplyCollectorDemand(-1, -1, false) == 0);
	Int aggregateDeficit = AddSkirmishAISupplyCollectorDeficit(0, 4, 6);
	aggregateDeficit = AddSkirmishAISupplyCollectorDeficit(
		aggregateDeficit, 4, 0);
	CHECK(aggregateDeficit == 4);
	CHECK(IsSkirmishAIPendingCollectorEntry(true, false, 1, 1, false));
	CHECK(!IsSkirmishAIPendingCollectorEntry(false, true, 1, 1, false));
	CHECK(!IsSkirmishAIPendingCollectorEntry(true, true, 2, 2, false));
	CHECK(!IsSkirmishAIPendingCollectorEntry(true, false, 1, 2, false));
	CHECK(IsSkirmishAIPendingCollectorEntry(false, false, 0, 1, true));
	CHECK(!IsSkirmishAIPendingCollectorEntry(false, false, 0, 1, false));
	CHECK(IsSkirmishAIEligibleCollector(
		true, true, true, true, false, false, false, false, false,
		false, false, false, true));
	CHECK(!IsSkirmishAIEligibleCollector(
		true, true, true, true, false, false, false, false, false,
		false, false, true, true));
	CHECK(!IsSkirmishAIEligibleCollector(
		true, true, true, true, false, false, false, false, false,
		true, false, false, true));
	CHECK(ShouldRouteSkirmishAICollectorToCenter(true, 4, 3));
	CHECK(!ShouldRouteSkirmishAICollectorToCenter(true, 4, 4));
	CHECK(!ShouldRouteSkirmishAICollectorToCenter(false, 4, 0));

	// A satisfied OR block cannot create demand for one of its alternatives.
	CHECK(ShouldInspectSkirmishAIPrerequisiteAlternative(true, false));
	CHECK(!ShouldInspectSkirmishAIPrerequisiteAlternative(true, true));
	CHECK(!ShouldInspectSkirmishAIPrerequisiteAlternative(false, false));

	// Spending uses the current aggregate, and free recruitment is considered
	// from an otherwise valid candidate before paid affordability is relevant.
	CHECK(GetFreshSkirmishAIProductionReserve(1200, 1800, 1000) == 1800);
	CHECK(GetFreshSkirmishAIProductionReserve(1200, 900, 2400) == 2400);
	CHECK(!CanSkirmishAISpendWithAuthorization(2500, 1000, 2000, 800,
		SKIRMISH_AI_SPEND_AUTHORIZATION_NONE));
	CHECK(CanSkirmishAISpendWithAuthorization(2500, 1000, 2000, 800,
		SKIRMISH_AI_SPEND_AUTHORIZATION_BUILDER));
	CHECK(CanSkirmishAISpendWithAuthorization(2500, 1000, 2000, 800,
		SKIRMISH_AI_SPEND_AUTHORIZATION_COLLECTOR));
	CHECK(CanSkirmishAISpendWithAuthorization(2500, 1000, 2000, 800,
		SKIRMISH_AI_SPEND_AUTHORIZATION_PRIORITY_STRUCTURE));
	CHECK(!CanSkirmishAISpendWithAuthorization(1799, 1000, 2000, 800,
		SKIRMISH_AI_SPEND_AUTHORIZATION_COLLECTOR));
	CHECK(ShouldTrySkirmishAIRecruitBeforePaidTraining(0, 1, true, false));
	CHECK(ShouldTrySkirmishAIRecruitBeforePaidTraining(0, 1, true, true));
	CHECK(!ShouldTrySkirmishAIRecruitBeforePaidTraining(1, 1, true, false));
	CHECK(ShouldTrySkirmishAIRecruitBeforePaidTraining(0, 1, false, false));
	CHECK(ShouldSelectSkirmishAIReinforcementCandidate(true, false, false));
	CHECK(ShouldSelectSkirmishAIReinforcementCandidate(false, true, true));
	CHECK(!ShouldSelectSkirmishAIReinforcementCandidate(false, false, true));
	CHECK(!ShouldSelectSkirmishAIReinforcementCandidate(false, true, false));
	CHECK(IsSkirmishAIOperationalProducer(
		true, false, false, false, false, false, false, false, false, true));
	CHECK(!IsSkirmishAIOperationalProducer(
		true, false, false, false, false, false, false, true, false, true));
	CHECK(!IsSkirmishAIOperationalProducer(
		true, false, false, false, false, false, false, false, true, true));
	CHECK(IsSkirmishAICollectorProducerEligible(false, false));
	CHECK(IsSkirmishAICollectorProducerEligible(true, true));
	CHECK(!IsSkirmishAICollectorProducerEligible(true, false));
	CHECK(ShouldRetainSkirmishAIDepletedCollectorProduction(
		true, true, 0.25f));
	CHECK(!ShouldRetainSkirmishAIDepletedCollectorProduction(
		true, true, 0.0f));
	CHECK(!ShouldRetainSkirmishAIDepletedCollectorProduction(
		true, false, 0.75f));
	CHECK(IsSkirmishAIDepletedCollectorQueueMappingUnambiguous(3, 3, false));
	CHECK(!IsSkirmishAIDepletedCollectorQueueMappingUnambiguous(2, 3, false));
	CHECK(!IsSkirmishAIDepletedCollectorQueueMappingUnambiguous(3, 3, true));
	CHECK(GetSkirmishAIDepletedCollectorRetainedOrderQuantity(4, 3) == 3);
	CHECK(GetSkirmishAIDepletedCollectorRetainedOrderQuantity(2, 3) == 2);
	CHECK(GetSkirmishAIDepletedCollectorRetainedOrderQuantity(2, 0) == 0);

	// Structure admission preserves explicit script priority, then repairs
	// critical infrastructure and revenue before ordinary production and
	// fortification. A depleted supply point is therefore not a revenue
	// priority, while a prerequisite-only depot remains admissible separately.
	CHECK(GetSkirmishAIStructurePriority(
		true, false, false, false, false, false, false, false, false) == 1000);
	CHECK(GetSkirmishAIStructurePriority(
		false, true, false, false, false, false, false, false, false) == 900);
	CHECK(GetSkirmishAIStructurePriority(
		false, false, true, false, false, false, false, false, false) == 850);
	CHECK(GetSkirmishAIStructurePriority(
		false, false, false, true, false, false, false, false, false) == 800);
	CHECK(GetSkirmishAIStructurePriority(
		false, false, false, false, true, false, false, false, false) == 775);
	CHECK(GetSkirmishAIStructurePriority(
		false, false, false, false, false, true, false, false, false) == 700);
	CHECK(GetSkirmishAIStructurePriority(
		false, false, false, false, false, false, true, true, false) == 675);
	CHECK(GetSkirmishAIStructurePriority(
		false, false, false, false, false, false, true, false, false) == 550);
	CHECK(GetSkirmishAIStructurePriority(
		false, false, false, false, false, false, false, false, true) == 625);
	CHECK(IsSkirmishAIAlternateIncomeStructure(true, false, false, false));
	CHECK(IsSkirmishAIAlternateIncomeStructure(false, true, false, false));
	CHECK(IsSkirmishAIAlternateIncomeStructure(false, false, true, false));
	CHECK(IsSkirmishAIAlternateIncomeStructure(false, false, false, true));
	CHECK(!IsSkirmishAIAlternateIncomeStructure(false, false, false, false));
	// Model an exhausted supply map with a large cash balance. Stored money
	// cannot hide the missing recurring income; each restored source raises
	// health until a sustainable diversified economy is reached.
	CHECK(GetSkirmishAIRenewableIncomeTarget(SKIRMISH_AI_DIFFICULTY_HARD) == 8);
	CHECK(GetSkirmishAIRenewableIncomeTarget(SKIRMISH_AI_DIFFICULTY_NORMAL) == 6);
	CHECK(GetSkirmishAIRenewableEconomyHealth(100, 0, 8) == 25);
	CHECK(GetSkirmishAIRenewableEconomyHealth(100, 1, 8) == 34);
	CHECK(GetSkirmishAIRenewableEconomyHealth(100, 4, 8) == 62);
	CHECK(GetSkirmishAIRenewableEconomyHealth(100, 8, 8) == 100);
	// Destroyed power and a near-empty base trigger a replacement before
	// optional script builds; completed redundant power ends the emergency.
	CHECK(NeedsSkirmishAIPowerReserve(false, 0, 30, 0));
	CHECK(NeedsSkirmishAIPowerReserve(true, 0, 0, 0));
	CHECK(NeedsSkirmishAIPowerReserve(true, 120, 100, 1));
	CHECK(!NeedsSkirmishAIPowerReserve(true, 150, 100, 2));
	CHECK(GetSkirmishAIInfrastructurePriority(1000, true, false, false, false) == 1200);
	CHECK(GetSkirmishAIInfrastructurePriority(1000, false, true, true, true) == 1100);
	CHECK(GetSkirmishAIInfrastructurePriority(800, false, false, true, false) == 1080);
	CHECK(GetSkirmishAIInfrastructurePriority(800, false, false, false, true) == 1050);
	CHECK(GetSkirmishAIInfrastructurePriority(800, false, false, false, false) == 800);
	CHECK(ShouldReviveSkirmishAICoreBuild(false, false, true));
	CHECK(!ShouldReviveSkirmishAICoreBuild(true, false, true));
	CHECK(!ShouldReviveSkirmishAICoreBuild(false, false, false));
	CHECK(GetSkirmishAICoreRebuildDelaySeconds(30, true) == 3);
	CHECK(GetSkirmishAICoreRebuildDelaySeconds(30, false) == 30);
	CHECK(IsSkirmishAISupplyRevenueAvailable(
		true, true, false, true, false, 1));
	CHECK(!IsSkirmishAISupplyRevenueAvailable(
		false, true, false, true, false, 1));
	CHECK(!IsSkirmishAISupplyRevenueAvailable(
		true, false, false, true, false, 1));
	CHECK(!IsSkirmishAISupplyRevenueAvailable(
		true, true, true, true, false, 1));
	CHECK(!IsSkirmishAISupplyRevenueAvailable(
		true, true, false, false, false, 1));
	CHECK(!IsSkirmishAISupplyRevenueAvailable(
		true, true, false, true, true, 1));
	CHECK(!IsSkirmishAISupplyRevenueAvailable(
		true, true, false, true, false, 0));
	CHECK(!ShouldBuildSkirmishAIPrerequisiteSupplyCenter(true, false, false));
	CHECK(ShouldBuildSkirmishAIPrerequisiteSupplyCenter(false, false, false));
	CHECK(!ShouldBuildSkirmishAIPrerequisiteSupplyCenter(false, true, false));
	CHECK(!ShouldBuildSkirmishAIPrerequisiteSupplyCenter(false, false, true));
	CHECK(ShouldKeepSkirmishAISuperweaponConstructionPending(
		true, true, true, false, false, false, false, true, false));
	CHECK(ShouldKeepSkirmishAISuperweaponConstructionPending(
		true, true, true, false, false, false, false, false, true));
	CHECK(!ShouldKeepSkirmishAISuperweaponConstructionPending(
		true, true, true, false, false, false, true, true, false));
	CHECK(!ShouldKeepSkirmishAISuperweaponConstructionPending(
		true, false, true, false, false, false, false, true, false));
	CHECK(ShouldContinueSkirmishAIStrategyAfterRecovery(false, false));
	CHECK(ShouldContinueSkirmishAIStrategyAfterRecovery(false, true));
	CHECK(!ShouldContinueSkirmishAIStrategyAfterRecovery(true, false));
	CHECK(ShouldContinueSkirmishAIStrategyAfterRecovery(true, true));
	CHECK(DoesSkirmishAIDependentStructureSatisfyPrerequisiteDemand(
		true, true, false, false, false, false, false, false));
	CHECK(!DoesSkirmishAIDependentStructureSatisfyPrerequisiteDemand(
		true, true, true, false, false, false, false, false));
	CHECK(!DoesSkirmishAIDependentStructureSatisfyPrerequisiteDemand(
		true, true, false, true, false, false, false, false));
	CHECK(!DoesSkirmishAIDependentStructureSatisfyPrerequisiteDemand(
		true, true, false, false, true, false, false, false));
	CHECK(!DoesSkirmishAIDependentStructureSatisfyPrerequisiteDemand(
		true, true, false, false, false, true, false, false));
	CHECK(!DoesSkirmishAIDependentStructureSatisfyPrerequisiteDemand(
		true, true, false, false, false, false, true, false));
	CHECK(!DoesSkirmishAIDependentStructureSatisfyPrerequisiteDemand(
		true, true, false, false, false, false, false, true));

	// Outside current Stage 3 Fortify behavior, native script selection remains
	// unchanged. Inside it, strategic powers require a pending attempt and the
	// exact source chosen for that compatible power.
	CHECK(ShouldUseSkirmishAIStrategicPowerSource(
		false, true, true, false, false));
	CHECK(ShouldUseSkirmishAIStrategicPowerSource(
		true, false, true, false, false));
	CHECK(ShouldUseSkirmishAIStrategicPowerSource(
		true, true, false, false, false));
	CHECK(ShouldUseSkirmishAIStrategicPowerSource(
		true, true, true, true, true));
	CHECK(!ShouldUseSkirmishAIStrategicPowerSource(
		true, true, true, true, false));
	CHECK(!ShouldUseSkirmishAIStrategicPowerSource(
		true, true, true, false, true));
	CHECK(ShouldLockSkirmishAIStrategicPowerSource(true, false, true));
	CHECK(!ShouldLockSkirmishAIStrategicPowerSource(true, true, true));
	CHECK(!ShouldLockSkirmishAIStrategicPowerSource(false, false, true));
	CHECK(!ShouldLockSkirmishAIStrategicPowerSource(true, false, false));
	CHECK(!ShouldFailSkirmishAIStrategicPowerSourceLock(true, true, true));
	CHECK(ShouldFailSkirmishAIStrategicPowerSourceLock(true, true, false));
	CHECK(!ShouldFailSkirmishAIStrategicPowerSourceLock(true, false, false));
	CHECK(!ShouldFailSkirmishAIStrategicPowerSourceLock(false, true, false));
	// Version 10 lacks the exact power/source identity and therefore restores
	// unlocked. A valid lock rejects every later request independent of the
	// newly requested power. A paused, disabled, destroyed, or module-less
	// accepted source consumes the attempt as failed before the lock is cleared.
	CHECK(!GetSkirmishAIStrategicPowerSourceLockForVersion(10, true));
	CHECK(GetSkirmishAIStrategicPowerSourceLockForVersion(11, true));
	CHECK(!GetSkirmishAIStrategicPowerSourceLockForVersion(11, false));
	CHECK(ShouldRejectSkirmishAIStrategicPowerRequest(true, true));
	CHECK(!ShouldRejectSkirmishAIStrategicPowerRequest(true, false));
	CHECK(IsSkirmishAIStrategicPowerDispatchable(false, false));
	CHECK(!IsSkirmishAIStrategicPowerDispatchable(true, false));
	CHECK(!IsSkirmishAIStrategicPowerDispatchable(false, true));
	// The persisted TeamID cursor partitions equal-priority candidates into the
	// after-cursor pass and a wrapped pass, and advances only on success.
	CHECK(GetSkirmishAIReinforcementCursorForVersion(10, 17) == 0);
	CHECK(GetSkirmishAIReinforcementCursorForVersion(11, 17) == 17);
	CHECK(GetSkirmishAIReinforcementRoundRobinPass(18, 17) == 0);
	CHECK(GetSkirmishAIReinforcementRoundRobinPass(16, 17) == 1);
	CHECK(GetSkirmishAIReinforcementRoundRobinPass(17, 17) == 2);
	CHECK(AdvanceSkirmishAIRoundRobinCursor(17, 18, false) == 17);
	CHECK(AdvanceSkirmishAIRoundRobinCursor(17, 18, true) == 18);
	// An accepted delayed command retains its still-present lock. A synchronous
	// trigger has already cleared the lock, while a rejected call has no
	// acceptance acknowledgement and is cleared by the caller-side resolver.
	CHECK(ShouldRetainSkirmishAIStrategicPowerDispatchLock(true, true));
	CHECK(!ShouldRetainSkirmishAIStrategicPowerDispatchLock(true, false));
	CHECK(!ShouldRetainSkirmishAIStrategicPowerDispatchLock(false, true));

	// Entering Fortify opens one episode and one bounded assembly deadline.
	// The deadline is intentionally difficulty-specific.
	const GameDifficulty difficulties[] = {
		DIFFICULTY_EASY, DIFFICULTY_NORMAL, DIFFICULTY_HARD };
	const UnsignedInt deadlineSeconds[] = { 240, 180, 120 };
	Int difficultyIndex;
	for (difficultyIndex = 0; difficultyIndex < 3; ++difficultyIndex)
	{
		SkirmishStrategyState state;
		InitializeSkirmishStrategyState(&state, 0);
		SkirmishStrategyMetrics metrics = MakeSkirmishStrategyMetrics();
		metrics.baseIntegrity = 34;
		SkirmishStrategyDecision decision = EvaluateSkirmishStrategy(
			state, metrics, difficulties[difficultyIndex], 0, true);
		CHECK(decision.modeChanged);
		CHECK(decision.nextState.currentMode == SKIRMISH_STRATEGY_FORTIFY);
		CHECK(decision.nextState.fortifyAttemptStatus ==
			SKIRMISH_STRATEGY_ATTEMPT_PENDING);
		CHECK(decision.nextState.superweaponAttemptStatus ==
			SKIRMISH_STRATEGY_ATTEMPT_NOT_STARTED);
		CHECK(decision.nextState.assaultAssemblyDeadlineActive);
		CHECK(decision.nextState.assaultAssemblyDeadlineFrame ==
			deadlineSeconds[difficultyIndex] * LOGICFRAMES_PER_SECOND);
	}

	SkirmishStrategyState entryState;
	InitializeSkirmishStrategyState(&entryState, 0);
	SkirmishStrategyMetrics metrics = MakeSkirmishStrategyMetrics();
	metrics.baseIntegrity = 34;
	SkirmishStrategyDecision entry = EvaluateSkirmishStrategy(
		entryState, metrics, DIFFICULTY_HARD, 0, true);

	// At the hard deadline, a target and an assembled force immediately escape
	// Fortify into Assault. Both unresolved attempts become terminal for the
	// episode, and the deadline is cleared.
	SkirmishStrategyState deadlineState = entry.nextState;
	deadlineState.nextEvaluationFrame = 120 * LOGICFRAMES_PER_SECOND;
	metrics = MakeSkirmishStrategyMetrics();
	metrics.viableAssaultForceAssembled = true;
	SkirmishStrategyDecision deadlineAssault = EvaluateSkirmishStrategy(
		deadlineState, metrics, DIFFICULTY_HARD,
		120 * LOGICFRAMES_PER_SECOND, true);
	CHECK(deadlineAssault.modeChanged);
	CHECK(deadlineAssault.nextState.currentMode == SKIRMISH_STRATEGY_ASSAULT);
	CHECK(deadlineAssault.reason == SKIRMISH_STRATEGY_REASON_ASSAULT_FORTIFY_DEADLINE);
	CHECK(deadlineAssault.nextState.fortifyAttemptStatus ==
		SKIRMISH_STRATEGY_ATTEMPT_FAILED);
	CHECK(deadlineAssault.nextState.superweaponAttemptStatus ==
		SKIRMISH_STRATEGY_ATTEMPT_FAILED);
	CHECK(!deadlineAssault.nextState.assaultAssemblyDeadlineActive);
	CHECK(deadlineAssault.nextState.assaultAssemblyDeadlineFrame == 0);

	// With neither a viable force nor a target, the same deadline exits to
	// Balanced and still closes the pending attempts.
	SkirmishStrategyState balancedDeadlineState = entry.nextState;
	balancedDeadlineState.nextEvaluationFrame = 120 * LOGICFRAMES_PER_SECOND;
	metrics = MakeSkirmishStrategyMetrics();
	metrics.hasStrategicTarget = false;
	metrics.viableAssaultForceAssembled = false;
	SkirmishStrategyDecision deadlineBalanced = EvaluateSkirmishStrategy(
		balancedDeadlineState, metrics, DIFFICULTY_HARD,
		120 * LOGICFRAMES_PER_SECOND, true);
	CHECK(deadlineBalanced.modeChanged);
	CHECK(deadlineBalanced.nextState.currentMode == SKIRMISH_STRATEGY_BALANCED);
	CHECK(deadlineBalanced.reason == SKIRMISH_STRATEGY_REASON_BALANCED_FORTIFY_DEADLINE);
	CHECK(deadlineBalanced.nextState.fortifyAttemptStatus ==
		SKIRMISH_STRATEGY_ATTEMPT_FAILED);
	CHECK(deadlineBalanced.nextState.superweaponAttemptStatus ==
		SKIRMISH_STRATEGY_ATTEMPT_FAILED);
	CHECK(!deadlineBalanced.nextState.assaultAssemblyDeadlineActive);

	// Emergency Fortify triggers retain precedence only before the hard bound.
	// At the deadline a critical base still exits to Assault when a target and
	// usable force exist; severe threat without them exits to Balanced.
	SkirmishStrategyState criticalDeadlineState = entry.nextState;
	criticalDeadlineState.nextEvaluationFrame =
		120 * LOGICFRAMES_PER_SECOND;
	metrics = MakeSkirmishStrategyMetrics();
	metrics.baseIntegrity = 34;
	metrics.hasStrategicTarget = true;
	metrics.viableAssaultForceAssembled = true;
	SkirmishStrategyDecision criticalDeadline = EvaluateSkirmishStrategy(
		criticalDeadlineState, metrics, DIFFICULTY_HARD,
		120 * LOGICFRAMES_PER_SECOND, true);
	CHECK(criticalDeadline.modeChanged);
	CHECK(criticalDeadline.nextState.currentMode ==
		SKIRMISH_STRATEGY_ASSAULT);
	CHECK(criticalDeadline.reason ==
		SKIRMISH_STRATEGY_REASON_ASSAULT_FORTIFY_DEADLINE);

	SkirmishStrategyState threatDeadlineState = entry.nextState;
	threatDeadlineState.nextEvaluationFrame =
		120 * LOGICFRAMES_PER_SECOND;
	metrics = MakeSkirmishStrategyMetrics();
	metrics.immediateThreat = 85;
	metrics.hasStrategicTarget = false;
	metrics.viableAssaultForceAssembled = false;
	SkirmishStrategyDecision threatDeadline = EvaluateSkirmishStrategy(
		threatDeadlineState, metrics, DIFFICULTY_HARD,
		120 * LOGICFRAMES_PER_SECOND, true);
	CHECK(threatDeadline.modeChanged);
	CHECK(threatDeadline.nextState.currentMode ==
		SKIRMISH_STRATEGY_BALANCED);
	CHECK(threatDeadline.reason ==
		SKIRMISH_STRATEGY_REASON_BALANCED_FORTIFY_DEADLINE);

	// Re-entering a later Fortify episode resets the terminal attempt state and
	// receives a new bounded deadline; a previous failure cannot authorize a
	// second attempt inside the same episode.
	SkirmishStrategyState resetState = deadlineBalanced.nextState;
	resetState.currentMode = SKIRMISH_STRATEGY_BALANCED;
	resetState.modeEntryFrame = 0;
	resetState.nextEvaluationFrame = 0;
	metrics = MakeSkirmishStrategyMetrics();
	metrics.baseIntegrity = 34;
	SkirmishStrategyDecision reset = EvaluateSkirmishStrategy(
		resetState, metrics, DIFFICULTY_HARD, 0, true);
	CHECK(reset.nextState.currentMode == SKIRMISH_STRATEGY_FORTIFY);
	CHECK(reset.nextState.fortifyAttemptStatus ==
		SKIRMISH_STRATEGY_ATTEMPT_PENDING);
	CHECK(reset.nextState.superweaponAttemptStatus ==
		SKIRMISH_STRATEGY_ATTEMPT_NOT_STARTED);
	CHECK(reset.nextState.assaultAssemblyDeadlineActive);

	// A conventional force that assembles before the deadline succeeds in the
	// Fortify episode. The not-started superweapon attempt becomes terminal
	// without being retried after the mode change.
	SkirmishStrategyState successState;
	InitializeSkirmishStrategyState(&successState, 0);
	successState.currentMode = SKIRMISH_STRATEGY_FORTIFY;
	successState.modeEntryFrame = 0;
	successState.nextEvaluationFrame = 0;
	successState.fortifyAttemptStatus = SKIRMISH_STRATEGY_ATTEMPT_PENDING;
	successState.superweaponAttemptStatus = SKIRMISH_STRATEGY_ATTEMPT_NOT_STARTED;
	successState.assaultAssemblyDeadlineActive = true;
	successState.assaultAssemblyDeadlineFrame = 1000000;
	metrics = MakeSkirmishStrategyMetrics();
	metrics.viableAssaultForceAssembled = true;
	SkirmishStrategyDecision pendingAssault = EvaluateSkirmishStrategy(
		successState, metrics, DIFFICULTY_HARD, 0, true);
	CHECK(!pendingAssault.modeChanged);
	CHECK(pendingAssault.nextState.pendingMode == SKIRMISH_STRATEGY_ASSAULT);
	successState = pendingAssault.nextState;
	successState.nextEvaluationFrame = 120 * LOGICFRAMES_PER_SECOND;
	SkirmishStrategyDecision assembledAssault = EvaluateSkirmishStrategy(
		successState, metrics, DIFFICULTY_HARD,
		120 * LOGICFRAMES_PER_SECOND, true);
	CHECK(assembledAssault.modeChanged);
	CHECK(assembledAssault.nextState.currentMode == SKIRMISH_STRATEGY_ASSAULT);
	CHECK(assembledAssault.reason == SKIRMISH_STRATEGY_REASON_ASSAULT_FORCE_ASSEMBLED);
	CHECK(assembledAssault.nextState.fortifyAttemptStatus ==
		SKIRMISH_STRATEGY_ATTEMPT_SUCCEEDED);
	CHECK(assembledAssault.nextState.superweaponAttemptStatus ==
		SKIRMISH_STRATEGY_ATTEMPT_FAILED);
	CHECK(!assembledAssault.nextState.assaultAssemblyDeadlineActive);

	// A Fortify attempt that already expired stays failed even if the force
	// assembles while an Assault transition is still pending.
	SkirmishStrategyState failedAssemblyState = successState;
	failedAssemblyState.fortifyAttemptStatus =
		SKIRMISH_STRATEGY_ATTEMPT_FAILED;
	SkirmishStrategyDecision failedAssemblyAssault = EvaluateSkirmishStrategy(
		failedAssemblyState, metrics, DIFFICULTY_HARD,
		120 * LOGICFRAMES_PER_SECOND, true);
	CHECK(failedAssemblyAssault.modeChanged);
	CHECK(failedAssemblyAssault.nextState.currentMode ==
		SKIRMISH_STRATEGY_ASSAULT);
	CHECK(failedAssemblyAssault.nextState.fortifyAttemptStatus ==
		SKIRMISH_STRATEGY_ATTEMPT_FAILED);

	// A successful superweapon attempt is already terminal: it selects Assault
	// but must survive the episode transition without being rewritten as a
	// second attempt.
	SkirmishStrategyState firedState = successState;
	firedState.pendingMode = SKIRMISH_STRATEGY_NONE;
	firedState.pendingSinceFrame = 0;
	firedState.superweaponAttemptStatus = SKIRMISH_STRATEGY_ATTEMPT_SUCCEEDED;
	firedState.nextEvaluationFrame = 0;
	SkirmishStrategyDecision pendingFired = EvaluateSkirmishStrategy(
		firedState, metrics, DIFFICULTY_HARD, 0, true);
	CHECK(!pendingFired.modeChanged);
	CHECK(pendingFired.reason == SKIRMISH_STRATEGY_REASON_PENDING_STARTED);
	firedState = pendingFired.nextState;
	firedState.nextEvaluationFrame = 120 * LOGICFRAMES_PER_SECOND;
	SkirmishStrategyDecision firedAssault = EvaluateSkirmishStrategy(
		firedState, metrics, DIFFICULTY_HARD,
		120 * LOGICFRAMES_PER_SECOND, true);
	CHECK(firedAssault.modeChanged);
	CHECK(firedAssault.reason == SKIRMISH_STRATEGY_REASON_ASSAULT_SUPERWEAPON_FIRED);
	CHECK(firedAssault.nextState.fortifyAttemptStatus ==
		SKIRMISH_STRATEGY_ATTEMPT_FAILED);
	CHECK(firedAssault.nextState.superweaponAttemptStatus ==
		SKIRMISH_STRATEGY_ATTEMPT_SUCCEEDED);
}

static void TestSkirmishAIStage4DefensePolicies()
{
	double radial = 0.0;
	double lateral = 0.0;
	GetSkirmishAIDefensePlacementPhase(0, 200.0, &radial, &lateral);
	CHECK(radial == 0.0 && lateral == 0.0);
	GetSkirmishAIDefensePlacementPhase(1, 200.0, &radial, &lateral);
	CHECK(radial == 0.0 && lateral == 100.0);
	GetSkirmishAIDefensePlacementPhase(7, 200.0, &radial, &lateral);
	CHECK(radial == -105.0 && lateral == 100.0);
	GetSkirmishAIDefensePlacementPhase(8, 200.0, &radial, &lateral);
	CHECK(radial == 0.0 && lateral == 0.0);
	SkirmishAIDefenseAnchor anchors[SKIRMISH_AI_DEFENSE_ROUTE_COUNT];
	anchors[SKIRMISH_AI_DEFENSE_CENTER].x = 0;
	anchors[SKIRMISH_AI_DEFENSE_CENTER].y = 100;
	anchors[SKIRMISH_AI_DEFENSE_CENTER].available = true;
	anchors[SKIRMISH_AI_DEFENSE_FLANK].x = -100;
	anchors[SKIRMISH_AI_DEFENSE_FLANK].y = 0;
	anchors[SKIRMISH_AI_DEFENSE_FLANK].available = true;
	anchors[SKIRMISH_AI_DEFENSE_BACKDOOR].x = 100;
	anchors[SKIRMISH_AI_DEFENSE_BACKDOOR].y = 0;
	anchors[SKIRMISH_AI_DEFENSE_BACKDOOR].available = true;
	// At the base center all route anchors are equally distant. The result
	// must be independent of observation and container order.
	CHECK(ClassifySkirmishAIDefenseRoute(0, 0, anchors) ==
		SKIRMISH_AI_DEFENSE_CENTER);
	CHECK(ClassifySkirmishAIDefenseRoute(-70, 0, anchors) ==
		SKIRMISH_AI_DEFENSE_FLANK);
	anchors[SKIRMISH_AI_DEFENSE_CENTER].available = false;
	CHECK(ClassifySkirmishAIDefenseRoute(0, 0, anchors) ==
		SKIRMISH_AI_DEFENSE_FLANK);
	anchors[SKIRMISH_AI_DEFENSE_FLANK].available = false;
	anchors[SKIRMISH_AI_DEFENSE_BACKDOOR].available = false;
	CHECK(ClassifySkirmishAIDefenseRoute(0, 0, anchors) ==
		SKIRMISH_AI_DEFENSE_NO_ROUTE);

	SkirmishAIDefenseThreat threat;
	ClearSkirmishAIDefenseThreat(&threat);
	AddSkirmishAIDefenseObservation(&threat, SKIRMISH_AI_DEFENSE_CENTER,
		false, true, true, 1000);
	AddSkirmishAIDefenseObservation(&threat, SKIRMISH_AI_DEFENSE_CENTER,
		true, false, true, 1000);
	CHECK(SelectSkirmishAIDefenseRoute(&threat, 1) ==
		SKIRMISH_AI_DEFENSE_NO_ROUTE);
	CHECK(threat.visibleCount[SKIRMISH_AI_DEFENSE_CENTER] == 0);
	AddSkirmishAIDefenseObservation(&threat, SKIRMISH_AI_DEFENSE_CENTER,
		true, true, false, 300);
	AddSkirmishAIDefenseObservation(&threat, SKIRMISH_AI_DEFENSE_FLANK,
		true, true, true, 200);
	CHECK(SelectSkirmishAIDefenseRoute(&threat, 1) ==
		SKIRMISH_AI_DEFENSE_FLANK);
	CHECK(GetSkirmishAIDefenseRouteScore(&threat,
		SKIRMISH_AI_DEFENSE_FLANK) == 400);
	AddSkirmishAIDefenseObservation(&threat, SKIRMISH_AI_DEFENSE_CENTER,
		true, true, false, 100);
	CHECK(SelectSkirmishAIDefenseRoute(&threat, 1) ==
		SKIRMISH_AI_DEFENSE_CENTER);

	SkirmishAIDefenseBuildCounts counts;
	for (int route = 0; route < SKIRMISH_AI_DEFENSE_ROUTE_COUNT; ++route) {
		counts.owned[route] = 0;
		counts.queued[route] = 0;
	}
	CHECK(ShouldQueueSkirmishAIDefense(&threat, &counts,
		SKIRMISH_AI_DEFENSE_CENTER, 300, 1, 2));
	counts.queued[SKIRMISH_AI_DEFENSE_CENTER] = 1;
	CHECK(!ShouldQueueSkirmishAIDefense(&threat, &counts,
		SKIRMISH_AI_DEFENSE_CENTER, 300, 1, 2));
	CHECK(ShouldQueueSkirmishAIDefense(&threat, &counts,
		SKIRMISH_AI_DEFENSE_FLANK, 300, 1, 2));
	counts.owned[SKIRMISH_AI_DEFENSE_BACKDOOR] = 1;
	CHECK(!ShouldQueueSkirmishAIDefense(&threat, &counts,
		SKIRMISH_AI_DEFENSE_FLANK, 300, 1, 2));
	ClearSkirmishAIDefenseThreat(&threat);
	CHECK(!ShouldQueueSkirmishAIDefense(&threat, &counts,
		SKIRMISH_AI_DEFENSE_CENTER, 0, 2, 3));
	// A single low-value contact does not unlock a second site. Penetration or
	// a second contact raises the score to 200 and does.
	for (int resetRoute = 0; resetRoute < SKIRMISH_AI_DEFENSE_ROUTE_COUNT; ++resetRoute) {
		counts.owned[resetRoute] = 0;
		counts.queued[resetRoute] = 0;
	}
	AddSkirmishAIDefenseObservation(&threat, SKIRMISH_AI_DEFENSE_CENTER,
		true, true, false, 100);
	CHECK(GetSkirmishAIDefenseRouteScore(&threat,
		SKIRMISH_AI_DEFENSE_CENTER) == 100);
	CHECK(SelectSkirmishAIDefenseRoute(&threat, 101) ==
		SKIRMISH_AI_DEFENSE_NO_ROUTE);
	CHECK(!ShouldQueueSkirmishAIDefense(&threat, &counts,
		SKIRMISH_AI_DEFENSE_CENTER, 101, 2, 5));
	CHECK(ShouldQueueSkirmishAIDefense(&threat, &counts,
		SKIRMISH_AI_DEFENSE_CENTER, 100, 2, 5));
	counts.queued[SKIRMISH_AI_DEFENSE_CENTER] = 1;
	CHECK(ShouldQueueSkirmishAIDefense(&threat, &counts,
		SKIRMISH_AI_DEFENSE_CENTER, 100, 2, 5));
	CHECK(!ShouldQueueSkirmishAIDefense(&threat, &counts,
		SKIRMISH_AI_DEFENSE_CENTER, 101, 2, 5));
	AddSkirmishAIDefenseObservation(&threat, SKIRMISH_AI_DEFENSE_CENTER,
		true, true, false, 100);
	CHECK(GetSkirmishAIDefenseRouteScore(&threat,
		SKIRMISH_AI_DEFENSE_CENTER) == 200);
	CHECK(ShouldQueueSkirmishAIDefense(&threat, &counts,
		SKIRMISH_AI_DEFENSE_CENTER, 101, 2, 5));
	counts.queued[SKIRMISH_AI_DEFENSE_CENTER] = 2;
	CHECK(!ShouldQueueSkirmishAIDefense(&threat, &counts,
		SKIRMISH_AI_DEFENSE_CENTER, 101, 2, 5));
	CHECK(ShouldQueueSkirmishAIDefense(&threat, &counts,
		SKIRMISH_AI_DEFENSE_CENTER, 101, 3, 5));
	ClearSkirmishAIDefenseThreat(&threat);
	AddSkirmishAIDefenseObservation(&threat, SKIRMISH_AI_DEFENSE_CENTER,
		true, true, true, 100);
	CHECK(GetSkirmishAIDefenseRouteScore(&threat,
		SKIRMISH_AI_DEFENSE_CENTER) == 200);
	CHECK(!ShouldQueueSkirmishAIDefense(&threat, &counts,
		SKIRMISH_AI_DEFENSE_CENTER, 101, 2, 5));
	CHECK(ShouldQueueSkirmishAIDefense(&threat, &counts,
		SKIRMISH_AI_DEFENSE_CENTER, 101, 3, 5));
	ClearSkirmishAIDefenseThreat(&threat);

	int pathQueries = 0;
	CHECK(TryConsumeSkirmishAITacticalPathQuery(&pathQueries, 2));
	CHECK(TryConsumeSkirmishAITacticalPathQuery(&pathQueries, 2));
	CHECK(!TryConsumeSkirmishAITacticalPathQuery(&pathQueries, 2));
	CHECK(pathQueries == 2);
	CHECK(GetSkirmishAITacticalTeamProbeStartIndex(0, 3, 64) == 0);
	CHECK(GetSkirmishAITacticalTeamProbeStartIndex(1, 3, 64) == 1);
	CHECK(GetSkirmishAITacticalTeamProbeStartIndex(2, 3, 64) == 2);
	CHECK(GetSkirmishAITacticalTeamProbeStartIndex(3, 3, 64) == 0);
	CHECK(GetSkirmishAITacticalTeamProbeStartIndex(1, 65, 64) == 64);
	CHECK(GetSkirmishAITacticalTeamProbeStartIndex(2, 65, 64) == 1);
	CHECK(GetSkirmishAITacticalTeamProbeStartIndex(8, 512, 64) == 1);
	CHECK(GetSkirmishAITacticalTeamProbeStartIndex(3, 0, 64) == 0);
	CHECK(GetSkirmishAITacticalTeamProbeStartIndex(3, 3, 0) == 0);
	// Model the first two teams exhausting a shared path-query budget. Every
	// team must still lead a scan within a bounded number of 2-second ticks.
	for (unsigned int teamCount = 1; teamCount <= 512; ++teamCount) {
		bool visited[512] = { false };
		const unsigned int windowsPerSweep = (teamCount - 1) / 64 + 1;
		const unsigned int sweeps = teamCount < 64 ? teamCount : 64;
		for (unsigned int tick = 0; tick < windowsPerSweep * sweeps; ++tick) {
			const unsigned int first =
				GetSkirmishAITacticalTeamProbeStartIndex(tick, teamCount, 64);
			visited[first] = true;
			visited[(first + 1) % teamCount] = true;
		}
		for (unsigned int team = 0; team < teamCount; ++team)
			CHECK(visited[team]);
	}
	CHECK(DoSkirmishAIDefenseFootprintsOverlap(0.0, 0.0, 20.0,
		35.0, 0.0, 15.0));
	CHECK(!DoSkirmishAIDefenseFootprintsOverlap(0.0, 0.0, 20.0,
		35.1, 0.0, 15.0));
	CHECK(!DoSkirmishAIDefenseFootprintsOverlap(0.0, 0.0, -1.0,
		0.0, 0.0, 15.0));

	AddSkirmishAIDefenseObservation(&threat, SKIRMISH_AI_DEFENSE_CENTER,
		true, true, false, 300);
	AddSkirmishAIDefenseObservation(&threat, SKIRMISH_AI_DEFENSE_FLANK,
		true, true, false, 340);
	CHECK(DecideSkirmishAIDefensePatrolRoute(&threat,
		SKIRMISH_AI_DEFENSE_CENTER, true, true, 100, 50) ==
		SKIRMISH_AI_DEFENSE_CENTER);
	AddSkirmishAIDefenseObservation(&threat, SKIRMISH_AI_DEFENSE_FLANK,
		true, true, false, 20);
	CHECK(DecideSkirmishAIDefensePatrolRoute(&threat,
		SKIRMISH_AI_DEFENSE_CENTER, true, true, 100, 50) ==
		SKIRMISH_AI_DEFENSE_FLANK);
	CHECK(DecideSkirmishAIDefensePatrolRoute(&threat,
		SKIRMISH_AI_DEFENSE_CENTER, false, true, 100, 50) ==
		SKIRMISH_AI_DEFENSE_CENTER);
	CHECK(DecideSkirmishAIDefensePatrolRoute(&threat,
		SKIRMISH_AI_DEFENSE_CENTER, true, false, 100, 50) ==
		SKIRMISH_AI_DEFENSE_CENTER);
	anchors[SKIRMISH_AI_DEFENSE_CENTER].available = true;
	anchors[SKIRMISH_AI_DEFENSE_FLANK].available = true;
	anchors[SKIRMISH_AI_DEFENSE_BACKDOOR].available = true;
	CHECK(SelectQuietSkirmishAIDefenseRoute(anchors, 0, 0) ==
		SKIRMISH_AI_DEFENSE_CENTER);
	CHECK(SelectQuietSkirmishAIDefenseRoute(anchors, 1, 0) ==
		SKIRMISH_AI_DEFENSE_FLANK);
	CHECK(SelectQuietSkirmishAIDefenseRoute(anchors, 2, 0) ==
		SKIRMISH_AI_DEFENSE_BACKDOOR);
	CHECK(AdvanceQuietSkirmishAIDefenseRoute(anchors,
		SKIRMISH_AI_DEFENSE_CENTER, 0, 0) == SKIRMISH_AI_DEFENSE_FLANK);
	CHECK(ShouldHoldQuietSkirmishAIDefenseWaypoint(
		true, true, true, false, 600.0f * 600.0f, 85.0f));
	CHECK(!ShouldHoldQuietSkirmishAIDefenseWaypoint(
		true, true, true, false, 60.0f * 60.0f, 85.0f));
	CHECK(!ShouldHoldQuietSkirmishAIDefenseWaypoint(
		true, true, true, true, 600.0f * 600.0f, 85.0f));
	CHECK(!ShouldHoldQuietSkirmishAIDefenseWaypoint(
		false, true, true, false, 600.0f * 600.0f, 85.0f));
	CHECK(!ShouldHoldQuietSkirmishAIDefenseWaypoint(
		true, false, true, false, 600.0f * 600.0f, 85.0f));
	anchors[SKIRMISH_AI_DEFENSE_FLANK].available = false;
	CHECK(SelectQuietSkirmishAIDefenseRoute(anchors, 1, 0) ==
		SKIRMISH_AI_DEFENSE_BACKDOOR);
	CHECK(AdvanceQuietSkirmishAIDefenseRoute(anchors,
		SKIRMISH_AI_DEFENSE_CENTER, 0, 0) == SKIRMISH_AI_DEFENSE_BACKDOOR);
	CHECK(IsSkirmishAIDefenseLinePosition(300, 0, 300, 40));
	CHECK(!IsSkirmishAIDefenseLinePosition(900, 0, 300, 40));
	CHECK(!IsSkirmishAIDefenseLinePosition(300, 400, 300, 40));
	CHECK(!IsSkirmishAIDefenseLinePosition(100, 0, 300, 40));
	CHECK(ShouldSkirmishAIDefenderPursue(
		true, true, true, 300, 600, 500, 400));
	CHECK(!ShouldSkirmishAIDefenderPursue(
		false, true, true, 300, 600, 500, 400));
	CHECK(!ShouldSkirmishAIDefenderPursue(
		true, true, true, 451, 600, 500, 400));
	CHECK(!ShouldSkirmishAIDefenderPursue(
		true, true, true, 300, 600, 499, 400));
	CHECK(!ShouldRecallSkirmishAIDefender(
		true, true, true, true, true, 119, 120));
	CHECK(ShouldRecallSkirmishAIDefender(
		true, true, true, true, true, 120, 120));
	CHECK(ShouldRecallSkirmishAIDefender(
		true, false, true, true, true, 0, 120));
}

static void TestSkirmishAITunnelRoutePolicies()
{
	using namespace SkirmishAITunnelRoute;
	CHECK(IsCorridorBlocker(0.0f, 0.0f, 2000.0f, 0.0f,
		300.0f, 100.0f, 350.0f));
	CHECK(!IsCorridorBlocker(0.0f, 0.0f, 2000.0f, 0.0f,
		100.0f, 0.0f, 350.0f));
	CHECK(!IsCorridorBlocker(0.0f, 0.0f, 2000.0f, 0.0f,
		900.0f, 351.0f, 350.0f));
	CHECK(!IsCorridorBlocker(0.0f, 0.0f, 0.0f, 0.0f,
		0.0f, 0.0f, 350.0f));
	Real approachX = 0.0f;
	Real approachY = 0.0f;
	CHECK(GetApproachPoint(100.0f, 100.0f, 300.0f, 100.0f,
		40.0f, 20.0f, 0, &approachX, &approachY));
	CHECK(approachX == 160.0f && approachY == 100.0f);
	CHECK(GetApproachPoint(100.0f, 100.0f, 300.0f, 100.0f,
		40.0f, 20.0f, 1, &approachX, &approachY));
	CHECK(approachX == 100.0f && approachY == 160.0f);
	CHECK(!GetApproachPoint(100.0f, 100.0f, 300.0f, 100.0f,
		40.0f, 20.0f, 2, &approachX, &approachY));
	CHECK(GetApproachPoint(100.0f, 100.0f, 100.0f, 100.0f,
		40.0f, 20.0f, 0, &approachX, &approachY));
	CHECK(approachX == 160.0f && approachY == 100.0f);
	// A two-endpoint probe must eventually cover pairs that never coexist in
	// a contiguous four-endpoint window, with a stable wrap order.
	Bool seen[9][9] = { false };
	for (UnsignedInt cursor = 0; cursor < 36; ++cursor) {
		Int first = -1;
		Int second = -1;
		CHECK(SelectPairIndices(9, cursor, &first, &second));
		CHECK(first >= 0 && first < second && second < 9);
		CHECK(!seen[first][second]);
		seen[first][second] = true;
	}
	for (Int first = 0; first < 8; ++first)
		for (Int second = first + 1; second < 9; ++second)
			CHECK(seen[first][second]);
	Int wrappedFirst = -1;
	Int wrappedSecond = -1;
	CHECK(SelectPairIndices(9, 36, &wrappedFirst, &wrappedSecond));
	CHECK(wrappedFirst == 0 && wrappedSecond == 1);
	CHECK(!SelectPairIndices(1, 0, &wrappedFirst, &wrappedSecond));
	Bool largeSweepSeen[32][32] = { FALSE };
	for (UnsignedInt batch = 0; batch < 31; ++batch)
		for (UnsignedInt probe = 0; probe < 16; ++probe) {
			Int first = -1;
			Int second = -1;
			CHECK(SelectPairIndices(32, batch * 16 + probe, &first, &second));
			CHECK(first >= 0 && first < second && second < 32);
			CHECK(!largeSweepSeen[first][second]);
			largeSweepSeen[first][second] = TRUE;
		}
	for (Int largeFirst = 0; largeFirst < 31; ++largeFirst)
		for (Int largeSecond = largeFirst + 1; largeSecond < 32; ++largeSecond)
			CHECK(largeSweepSeen[largeFirst][largeSecond]);
	CHECK(SelectSiteIndex(0, 0) == -1);
	Bool visitedSites[5] = { FALSE, FALSE, FALSE, FALSE, FALSE };
	for (UnsignedInt siteCursor = 2; siteCursor < 7; ++siteCursor) {
		const Int siteIndex = SelectSiteIndex(5, siteCursor);
		CHECK(siteIndex >= 0 && siteIndex < 5);
		CHECK(!visitedSites[siteIndex]);
		visitedSites[siteIndex] = TRUE;
	}
	CHECK(SelectSiteIndex(5, 7) == SelectSiteIndex(5, 2));
	UnsignedInt endpointCursor = 29;
	UnsignedInt endpointRemaining = 32;
	Bool endpointSeen[32] = { FALSE };
	for (Int scan = 0; scan < 16; ++scan)
		for (Int endpointProbe = 0; endpointProbe < 2; ++endpointProbe) {
			const UnsignedInt index = endpointCursor % 32;
			CHECK(!endpointSeen[index]);
			endpointSeen[index] = TRUE;
			CHECK(AdvanceEndpointSweep(&endpointCursor, &endpointRemaining));
		}
	CHECK(endpointRemaining == 0);
	CHECK(!AdvanceEndpointSweep(&endpointCursor, &endpointRemaining));
	CHECK(!ShouldRestartEndpointSweep(0, 599, 600));
	CHECK(ShouldRestartEndpointSweep(0, 600, 600));
	CHECK(!ShouldRestartEndpointSweep(1, 600, 600));
	CHECK(!ShouldRestartEndpointSweep(0, 600, 0));
	CHECK(ShouldRestartEndpointSweep(0, 2, 0xFFFFFFFEU));
	// The same completed-sweep timer gates later pair retries, retaining the
	// cursor so a retry begins with the next pair instead of a fixed prefix.
	UnsignedInt pairCursorAfterSweep = 496;
	CHECK(!ShouldRestartEndpointSweep(0, 1799, 1800));
	CHECK(ShouldRestartEndpointSweep(0, 1800, 1800));
	CHECK(SelectPairIndices(32, pairCursorAfterSweep,
		&wrappedFirst, &wrappedSecond));
	CHECK(wrappedFirst == 0 && wrappedSecond == 1);
	for (Int endpointIndex = 0; endpointIndex < 32; ++endpointIndex)
		CHECK(endpointSeen[endpointIndex]);
	CHECK(BuilderWindowCount(17, 8) == 3);
	CHECK(BuilderWindowCount(8, 8) == 1);
	CHECK(BuilderWindowCount(0, 8) == 0);
	Bool visitedBuilders[17] = { FALSE };
	UnsignedInt builderCursor = 5;
	for (UnsignedInt window = 0; window < BuilderWindowCount(17, 8);
		++window, builderCursor += 8)
		for (UnsignedInt slot = 0; slot < 8; ++slot)
			visitedBuilders[(builderCursor + slot) % 17] = TRUE;
	for (Int builderIndex = 0; builderIndex < 17; ++builderIndex)
		CHECK(visitedBuilders[builderIndex]);
	CHECK(ShouldReplaceLostEndpoint(TRUE, static_cast<ObjectID>(42), FALSE));
	CHECK(!ShouldReplaceLostEndpoint(TRUE, static_cast<ObjectID>(42), TRUE));
	CHECK(!ShouldReplaceLostEndpoint(FALSE, static_cast<ObjectID>(42), FALSE));
	CHECK(!ShouldReplaceLostEndpoint(TRUE, INVALID_ID, FALSE));
	CHECK(!ShouldConsumeHomeRetry(1)); // A surviving forward exit is not a home retry.
	CHECK(ShouldConsumeHomeRetry(2));
	// All three forward candidates clear the known Patriot footprint, even
	// though its center lies inside the general 300-unit enemy safety radius.
	CHECK(IsForwardSiteClearOfBlocker(0.0f, 0.0f, 200.0f, 0.0f,
		47.0f, 0.0f, 12.0f, 30.0f, 25.0f, 10.0f));
	CHECK(IsForwardSiteClearOfBlocker(0.0f, 0.0f, 200.0f, 0.0f,
		47.0f, 50.0f, 12.0f, 30.0f, 25.0f, 10.0f));
	CHECK(IsForwardSiteClearOfBlocker(0.0f, 0.0f, 200.0f, 0.0f,
		47.0f, 100.0f, 12.0f, 30.0f, 25.0f, 10.0f));
	CHECK(!IsForwardSiteClearOfBlocker(0.0f, 0.0f, 200.0f, 0.0f,
		46.0f, 0.0f, 12.0f, 30.0f, 25.0f, 10.0f));
	CHECK(!IsForwardSiteClearOfBlocker(0.0f, 0.0f, 200.0f, 0.0f,
		160.0f, 0.0f, 12.0f, 30.0f, 25.0f, 10.0f));
	ObjectID generatedIDs[MAX_GENERATED_FORWARD_ENDPOINTS] = {
		INVALID_ID, INVALID_ID, INVALID_ID };
	ObjectID generatedTargets[MAX_GENERATED_FORWARD_ENDPOINTS] = {
		INVALID_ID, INVALID_ID, INVALID_ID };
	ObjectID exhaustedTargets[MAX_EXHAUSTED_FORWARD_TARGETS];
	for (Int i = 0; i < MAX_EXHAUSTED_FORWARD_TARGETS; ++i)
		exhaustedTargets[i] = INVALID_ID;
	const ObjectID targetA = static_cast<ObjectID>(701);
	const ObjectID targetB = static_cast<ObjectID>(702);
	const ObjectID targetC = static_cast<ObjectID>(703);
	const ObjectID targetD = static_cast<ObjectID>(704);
	CHECK(CanAttemptForwardEndpoint(FALSE, INVALID_ID, INVALID_ID,
		FALSE, targetA, generatedIDs, generatedTargets, FALSE, exhaustedTargets));
	CHECK(RecordGeneratedForwardEndpoint(generatedIDs, generatedTargets,
		static_cast<ObjectID>(801), targetA));
	CHECK(!CanAttemptForwardEndpoint(TRUE, targetA, static_cast<ObjectID>(801),
		TRUE, targetA, generatedIDs, generatedTargets, FALSE, exhaustedTargets));
	// The first completed exit permits one new target, even in a larger
	// stock tunnel network; returning to A cannot duplicate its live exit.
	CHECK(CanAttemptForwardEndpoint(TRUE, targetA, static_cast<ObjectID>(801),
		TRUE, targetB, generatedIDs, generatedTargets, FALSE, exhaustedTargets));
	CHECK(RecordGeneratedForwardEndpoint(generatedIDs, generatedTargets,
		static_cast<ObjectID>(802), targetB));
	CHECK(!CanAttemptForwardEndpoint(TRUE, targetB, static_cast<ObjectID>(802),
		TRUE, targetA, generatedIDs, generatedTargets, FALSE, exhaustedTargets));
	CHECK(CanAttemptForwardEndpoint(TRUE, targetB, static_cast<ObjectID>(802),
		TRUE, targetC, generatedIDs, generatedTargets, FALSE, exhaustedTargets));
	CHECK(RecordGeneratedForwardEndpoint(generatedIDs, generatedTargets,
		static_cast<ObjectID>(803), targetC));
	CHECK(!CanAttemptForwardEndpoint(TRUE, targetC, static_cast<ObjectID>(803),
		TRUE, targetD, generatedIDs, generatedTargets, FALSE, exhaustedTargets));
	CHECK(FindFreeGeneratedForwardEndpointSlot(generatedIDs) < 0);
	// Destroying B frees exactly one generated slot and target B can be
	// rebuilt, while the other live targets remain protected.
	generatedIDs[1] = INVALID_ID;
	generatedTargets[1] = INVALID_ID;
	CHECK(CanAttemptForwardEndpoint(TRUE, targetC, static_cast<ObjectID>(803),
		TRUE, targetB, generatedIDs, generatedTargets, FALSE, exhaustedTargets));
	CHECK(!CanAttemptForwardEndpoint(TRUE, targetC, static_cast<ObjectID>(803),
		TRUE, targetA, generatedIDs, generatedTargets, FALSE, exhaustedTargets));
	CHECK(CanAttemptForwardEndpoint(TRUE, targetC, static_cast<ObjectID>(803),
		FALSE, targetD, generatedIDs, generatedTargets, FALSE, exhaustedTargets));
	CHECK(!CanAttemptForwardEndpoint(TRUE, targetC, static_cast<ObjectID>(803),
		TRUE, targetC, generatedIDs, generatedTargets, FALSE, exhaustedTargets));
	CHECK(IsTrackedGeneratedForwardEndpoint(static_cast<ObjectID>(801),
		generatedIDs));
	CHECK(!IsTrackedGeneratedForwardEndpoint(static_cast<ObjectID>(802),
		generatedIDs));
	// If the latest exit disappears, an older tracked exit still qualifies
	// as the sole survivor that needs a replacement home tunnel.
	generatedIDs[2] = INVALID_ID;
	generatedTargets[2] = INVALID_ID;
	CHECK(IsTrackedGeneratedForwardEndpoint(static_cast<ObjectID>(801),
		generatedIDs));
	CHECK(!IsTrackedGeneratedForwardEndpoint(INVALID_ID, generatedIDs));
	// Two failed attempts on A do not consume B's own first attempt/retry,
	// and returning to A cannot restart the failed pair.
	generatedIDs[0] = INVALID_ID;
	generatedTargets[0] = INVALID_ID;
	RememberExhaustedForwardTarget(targetA, exhaustedTargets);
	CHECK(!CanAttemptForwardEndpoint(TRUE, targetA, INVALID_ID, FALSE,
		targetA, generatedIDs, generatedTargets, FALSE, exhaustedTargets));
	CHECK(CanAttemptForwardEndpoint(TRUE, targetA, INVALID_ID, FALSE,
		targetB, generatedIDs, generatedTargets, FALSE, exhaustedTargets));
	CHECK(CanAttemptForwardEndpoint(TRUE, targetB, INVALID_ID, FALSE,
		targetB, generatedIDs, generatedTargets, TRUE, exhaustedTargets));
	RememberExhaustedForwardTarget(targetB, exhaustedTargets);
	CHECK(!CanAttemptForwardEndpoint(TRUE, targetB, INVALID_ID, FALSE,
		targetB, generatedIDs, generatedTargets, FALSE, exhaustedTargets));
	CHECK(!CanAttemptForwardEndpoint(TRUE, targetB, INVALID_ID, FALSE,
		targetA, generatedIDs, generatedTargets, FALSE, exhaustedTargets));
	for (Int exhaustedIndex = 2; exhaustedIndex < MAX_EXHAUSTED_FORWARD_TARGETS; ++exhaustedIndex)
		RememberExhaustedForwardTarget(static_cast<ObjectID>(710 + exhaustedIndex),
			exhaustedTargets);
	CHECK(!CanAttemptForwardEndpoint(TRUE, targetB, INVALID_ID, FALSE,
		static_cast<ObjectID>(900), generatedIDs, generatedTargets,
		FALSE, exhaustedTargets));
	// A's completed exit must not consume B's first construction retry.
	Bool retryConsumed = TRUE;
	const Bool bRetry = IsForwardRetryForTarget(FALSE, targetA, targetB);
	CHECK(!bRetry);
	retryConsumed = bRetry;
	CHECK(ShouldOfferForwardRetry(TRUE, retryConsumed));
	CHECK(IsForwardRetryForTarget(TRUE, targetB, targetB));
	CHECK(!IsForwardRetryForTarget(TRUE, targetB, targetC));
	retryConsumed = IsForwardRetryForTarget(TRUE, targetB, targetB);
	CHECK(!ShouldOfferForwardRetry(TRUE, retryConsumed));
	CHECK(!ShouldOfferForwardRetry(FALSE, FALSE));
	ObjectID capacityWaitTarget = INVALID_ID;
	UnsignedInt capacityDeadline = 0;
	CHECK(DeferFullTunnelCapacity(targetA, 100, 45 * 30,
		&capacityWaitTarget, &capacityDeadline));
	CHECK(capacityDeadline == 1450);
	CHECK(DeferFullTunnelCapacity(targetA, 1449, 45 * 30,
		&capacityWaitTarget, &capacityDeadline));
	CHECK(!DeferFullTunnelCapacity(targetA, 1450, 45 * 30,
		&capacityWaitTarget, &capacityDeadline));
	CHECK(!DeferFullTunnelCapacity(targetA, 1451, 45 * 30,
		&capacityWaitTarget, &capacityDeadline));
	CHECK(!DeferFullTunnelCapacity(targetB, 1451, 45 * 30,
		&capacityWaitTarget, &capacityDeadline));
	CHECK(capacityWaitTarget == targetB && capacityDeadline == 1450);
	capacityWaitTarget = INVALID_ID; // Capacity became available.
	capacityDeadline = 0;
	CHECK(DeferFullTunnelCapacity(targetA, 1452, 45 * 30,
		&capacityWaitTarget, &capacityDeadline));
	// An assault group inside a tunnel remains live combat strength with its
	// observed target. Genuine force loss, target destruction, and emergency
	// base pressure must still end or interrupt that assault.
	SkirmishStrategyState transitStrategy;
	InitializeSkirmishStrategyState(&transitStrategy, 0);
	transitStrategy.currentMode = SKIRMISH_STRATEGY_ASSAULT;
	transitStrategy.strategicTargetID = targetA;
	transitStrategy.strategicTargetObserved = TRUE;
	transitStrategy.assaultEntryCombatValue = 1000;
	SkirmishStrategyMetrics transitMetrics = MakeSkirmishStrategyMetrics();
	transitMetrics.armyReadiness = 70;
	transitMetrics.availableCombatValue = 1000;
	SkirmishStrategyDecision transitDecision = EvaluateSkirmishStrategy(
		transitStrategy, transitMetrics, DIFFICULTY_HARD, 0, TRUE);
	CHECK(transitDecision.nextState.currentMode == SKIRMISH_STRATEGY_ASSAULT);
	CHECK(transitDecision.nextState.pendingMode == SKIRMISH_STRATEGY_NONE);
	transitMetrics.assaultLostHalfForce = TRUE;
	transitMetrics.availableCombatValue = 400;
	transitDecision = EvaluateSkirmishStrategy(
		transitStrategy, transitMetrics, DIFFICULTY_HARD, 0, TRUE);
	CHECK(transitDecision.nextState.pendingMode == SKIRMISH_STRATEGY_BALANCED);
	transitMetrics = MakeSkirmishStrategyMetrics();
	transitMetrics.assaultObjectiveComplete = TRUE;
	transitDecision = EvaluateSkirmishStrategy(
		transitStrategy, transitMetrics, DIFFICULTY_HARD, 0, TRUE);
	CHECK(transitDecision.nextState.currentMode == SKIRMISH_STRATEGY_BALANCED);
	transitMetrics = MakeSkirmishStrategyMetrics();
	transitMetrics.baseIntegrity = 30;
	transitDecision = EvaluateSkirmishStrategy(
		transitStrategy, transitMetrics, DIFFICULTY_HARD, 0, TRUE);
	CHECK(transitDecision.nextState.currentMode == SKIRMISH_STRATEGY_FORTIFY);
	transitMetrics = MakeSkirmishStrategyMetrics();
	transitMetrics.immediateThreat = 90;
	transitDecision = EvaluateSkirmishStrategy(
		transitStrategy, transitMetrics, DIFFICULTY_HARD, 0, TRUE);
	CHECK(transitDecision.nextState.currentMode == SKIRMISH_STRATEGY_FORTIFY);
	CHECK(CanReservePairQueries(128, 128, 256, 256, 512));
	CHECK(!CanReservePairQueries(128, 129, 256, 256, 512));
	CHECK(!CanReservePairQueries(128, 0, 385, 256, 512));
	CHECK(EndpointSideQueryAllowance(32) == 64);
	CHECK(LivePairQueryAllowance(32) == 128);
	CHECK(EndpointSideQueryAllowance(33) < 0);
	CHECK(LivePairQueryAllowance(-1) < 0);
	// Thirty-two endpoints need at most two side probes per member and
	// endpoint in a stable epoch, independent of the 496 pair combinations.
	Int cachedRoleQueries = 0;
	Int roleProbeAttempts = 1;
	for (Int role = 0; role < 32 * 2; ++role) {
		if (!CanReservePairQueries(EndpointSideQueryAllowance(32),
				cachedRoleQueries, 0, 256, 512)) {
			++roleProbeAttempts;
			cachedRoleQueries = 0;
		}
		CHECK(CanReservePairQueries(EndpointSideQueryAllowance(32),
			cachedRoleQueries, 0, 256, 512));
		cachedRoleQueries += EndpointSideQueryAllowance(32);
	}
	CHECK(roleProbeAttempts == 16);
	CHECK(!ProbeEpochExpired(1799, 0, 1800));
	CHECK(ProbeEpochExpired(1800, 0, 1800));
	CHECK(ProbeEpochExpired(2, 0xFFFFFFFEU, 4));
	CHECK(!ProbeEpochExpired(1, 0xFFFFFFFEU, 4));

	Endpoint endpoints[2];
	endpoints[0].objectID = static_cast<ObjectID>(10);
	endpoints[0].x = 100.0f;
	endpoints[0].y = 0.0f;
	endpoints[0].usable = TRUE;
	endpoints[0].groundApproachReachable = TRUE;
	endpoints[0].groundExitReachable = TRUE;
	endpoints[1].objectID = static_cast<ObjectID>(20);
	endpoints[1].x = 900.0f;
	endpoints[1].y = 0.0f;
	endpoints[1].usable = TRUE;
	endpoints[1].groundApproachReachable = TRUE;
	endpoints[1].groundExitReachable = TRUE;
	Plan plan;
	Int directedEntry = -1;
	Int directedExit = -1;
	CHECK(SelectDirectedPair(endpoints, 1000.0f, 0.0f, 10000.0,
		&directedEntry, &directedExit));
	CHECK(directedEntry == 0 && directedExit == 1);
	CHECK(!SelectDirectedPair(endpoints, 500.0f, 0.0f, 10000.0,
		&directedEntry, &directedExit));

	// The route helper is GLA-only, rejects air forces, and clears stale output
	// whenever the request is ineligible.
	CHECK(!SelectAssaultPlan(FALSE, TRUE, FALSE, TRUE, TRUE,
		0.0f, 0.0f, 1000.0f, 0.0f, 0.0, endpoints, 2, &plan));
	CHECK(!plan.found);
	CHECK(plan.entryTunnelID == INVALID_ID);
	CHECK(plan.exitTunnelID == INVALID_ID);
	CHECK(!SelectAssaultPlan(TRUE, TRUE, TRUE, TRUE, TRUE,
		0.0f, 0.0f, 1000.0f, 0.0f, 0.0, endpoints, 2, &plan));
	CHECK(!SelectAssaultPlan(TRUE, TRUE, FALSE, TRUE, FALSE,
		0.0f, 0.0f, 1000.0f, 0.0f, 0.0, endpoints, 2, &plan));

	// Entry and exit endpoints must both be usable and reachable by ground
	// movement. Neither side of the pair can stand in for the other check.
	endpoints[0].usable = FALSE;
	CHECK(!SelectAssaultPlan(TRUE, TRUE, FALSE, TRUE, TRUE,
		0.0f, 0.0f, 1000.0f, 0.0f, 0.0, endpoints, 2, &plan));
	endpoints[0].usable = TRUE;
	endpoints[1].usable = FALSE;
	CHECK(!SelectAssaultPlan(TRUE, TRUE, FALSE, TRUE, TRUE,
		0.0f, 0.0f, 1000.0f, 0.0f, 0.0, endpoints, 2, &plan));
	endpoints[1].usable = TRUE;
	endpoints[0].groundApproachReachable = FALSE;
	CHECK(!SelectAssaultPlan(TRUE, TRUE, FALSE, TRUE, TRUE,
		0.0f, 0.0f, 1000.0f, 0.0f, 0.0, endpoints, 2, &plan));
	endpoints[0].groundApproachReachable = TRUE;
	endpoints[1].groundExitReachable = FALSE;
	CHECK(!SelectAssaultPlan(TRUE, TRUE, FALSE, TRUE, TRUE,
		0.0f, 0.0f, 1000.0f, 0.0f, 0.0, endpoints, 2, &plan));
	endpoints[1].groundExitReachable = TRUE;

	// A valid plan uses distinct endpoints and exits closer to the target. A
	// minimum gain can rule out a technically-progressing but negligible exit.
	CHECK(SelectAssaultPlan(TRUE, TRUE, FALSE, TRUE, TRUE,
		0.0f, 0.0f, 1000.0f, 0.0f, 0.0, endpoints, 2, &plan));
	CHECK(plan.found);
	CHECK(plan.entryTunnelID == 10);
	CHECK(plan.exitTunnelID == 20);
	// Retain a reachable entry-to-exit bypass when the exit is geometrically
	// farther from the target than the assault's current position; this can
	// still route around a blocked corridor.
	CHECK(SelectAssaultPlan(TRUE, TRUE, FALSE, TRUE, TRUE,
		950.0f, 0.0f, 1000.0f, 0.0f, 0.0, endpoints, 2, &plan));
	CHECK(plan.entryTunnelID == 10);
	CHECK(plan.exitTunnelID == 20);
	CHECK(!SelectAssaultPlan(TRUE, TRUE, FALSE, TRUE, TRUE,
		0.0f, 0.0f, 1000.0f, 0.0f, 800000.0, endpoints, 2, &plan));
	endpoints[0].objectID = static_cast<ObjectID>(30);
	endpoints[1].objectID = static_cast<ObjectID>(30);
	CHECK(!SelectAssaultPlan(TRUE, TRUE, FALSE, TRUE, TRUE,
		0.0f, 0.0f, 1000.0f, 0.0f, 0.0, endpoints, 2, &plan));
	endpoints[0].objectID = static_cast<ObjectID>(10);
	endpoints[1].objectID = static_cast<ObjectID>(20);
	endpoints[0].x = 900.0f;
	endpoints[1].x = 100.0f;
	CHECK(SelectDirectedPair(endpoints, 1000.0f, 0.0f, 10000.0,
		&directedEntry, &directedExit));
	CHECK(directedEntry == 1 && directedExit == 0);
	CHECK(SelectAssaultPlan(TRUE, TRUE, FALSE, TRUE, TRUE,
		0.0f, 0.0f, 1000.0f, 0.0f, 0.0, endpoints, 2, &plan));
	CHECK(plan.entryTunnelID == 20);
	CHECK(plan.exitTunnelID == 10);
	endpoints[0].groundApproachReachable = FALSE;
	endpoints[1].groundExitReachable = FALSE;
	CHECK(SelectAssaultPlan(TRUE, TRUE, FALSE, TRUE, TRUE,
		0.0f, 0.0f, 1000.0f, 0.0f, 0.0, endpoints, 2, &plan));
	CHECK(plan.entryTunnelID == 20 && plan.exitTunnelID == 10);
	endpoints[0].groundApproachReachable = TRUE;
	endpoints[1].groundExitReachable = TRUE;

	// Equal geometric scores resolve by ObjectID, independent of enumeration
	// order, and no plan is returned when no exit path is viable.
	Endpoint tiedEndpoints[4];
	tiedEndpoints[0].objectID = static_cast<ObjectID>(40);
	tiedEndpoints[0].x = 100.0f;
	tiedEndpoints[0].y = 0.0f;
	tiedEndpoints[0].usable = TRUE;
	tiedEndpoints[0].groundApproachReachable = TRUE;
	tiedEndpoints[0].groundExitReachable = TRUE;
	tiedEndpoints[1].objectID = static_cast<ObjectID>(80);
	tiedEndpoints[1].x = 900.0f;
	tiedEndpoints[1].y = 0.0f;
	tiedEndpoints[1].usable = TRUE;
	tiedEndpoints[1].groundApproachReachable = TRUE;
	tiedEndpoints[1].groundExitReachable = TRUE;
	tiedEndpoints[2].objectID = static_cast<ObjectID>(30);
	tiedEndpoints[2].x = 100.0f;
	tiedEndpoints[2].y = 0.0f;
	tiedEndpoints[2].usable = TRUE;
	tiedEndpoints[2].groundApproachReachable = TRUE;
	tiedEndpoints[2].groundExitReachable = TRUE;
	tiedEndpoints[3].objectID = static_cast<ObjectID>(70);
	tiedEndpoints[3].x = 900.0f;
	tiedEndpoints[3].y = 0.0f;
	tiedEndpoints[3].usable = TRUE;
	tiedEndpoints[3].groundApproachReachable = TRUE;
	tiedEndpoints[3].groundExitReachable = TRUE;
	CHECK(SelectAssaultPlan(TRUE, TRUE, FALSE, TRUE, TRUE,
		0.0f, 0.0f, 1000.0f, 0.0f, 0.0,
		tiedEndpoints, 4, &plan));
	CHECK(plan.entryTunnelID == 30);
	CHECK(plan.exitTunnelID == 70);
	tiedEndpoints[1].groundExitReachable = FALSE;
	tiedEndpoints[3].groundExitReachable = FALSE;
	CHECK(!SelectAssaultPlan(TRUE, TRUE, FALSE, TRUE, TRUE,
		0.0f, 0.0f, 1000.0f, 0.0f, 0.0,
		tiedEndpoints, 4, &plan));
	CHECK(!plan.found);
}

static void TestSkirmishAITargetingPolicies()
{
	CHECK(IsSkirmishAIIntelEligible(true, true, false, false, false, false));
	CHECK(IsSkirmishAIIntelEligible(true, false, true, false, false, false));
	CHECK(!IsSkirmishAIIntelEligible(true, false, false, false, false, false));
	CHECK(IsSkirmishAIIntelEligible(false, true, false, false, false, false));
	CHECK(!IsSkirmishAIIntelEligible(false, false, true, false, false, false));
	CHECK(!IsSkirmishAIIntelEligible(false, true, false, true, false, false));
	CHECK(IsSkirmishAIIntelEligible(false, true, false, true, true, false));
	CHECK(!IsSkirmishAIIntelEligible(false, true, false, false, true, true));
	CHECK(!IsSkirmishAIKnownCrippled(false, false, false));
	CHECK(IsSkirmishAIKnownCrippled(true, false, false));
	CHECK(!IsSkirmishAIKnownCrippled(true, true, false));
	CHECK(!IsSkirmishAIKnownCrippled(true, false, true));

	CHECK(GetSkirmishAIKnownAssetScore(0, 1000) == 0);
	CHECK(GetSkirmishAIKnownAssetScore(500, 1000) == 150);
	CHECK(GetSkirmishAIKnownAssetScore(1000, 1000) == 300);
	CHECK(GetSkirmishAIKnownAssetScore(1000, 0) == 0);
	CHECK(GetSkirmishAIDistanceScore(100, 100, 500) == 0);
	CHECK(GetSkirmishAIDistanceScore(300, 100, 500) == -150);
	CHECK(GetSkirmishAIDistanceScore(500, 100, 500) == -300);
	CHECK(GetSkirmishAIDistanceScore(100, 100, 100) == 0);

	SkirmishAIEnemyScoreInput input;
	input.knownAssetScore = 225;
	input.targetingThisAI = true;
	input.routeClass = SKIRMISH_AI_TARGET_ROUTE_REACHABLE;
	input.alliedAIsTargeting = 2;
	input.distanceScore = -120;
	input.crippled = false;
	SkirmishAIEnemyScoreResult score = ScoreSkirmishAIEnemy(input);
	CHECK(score.knownAssetScore == 225);
	CHECK(score.retaliationScore == 250);
	CHECK(score.routeScore == 150);
	CHECK(score.allyTargetScore == -300);
	CHECK(score.distanceScore == -120);
	CHECK(score.crippledScore == 0);
	CHECK(score.totalScore == 205);
	input.alliedAIsTargeting = 10;
	input.routeClass = SKIRMISH_AI_TARGET_ROUTE_UNREACHABLE;
	input.crippled = true;
	score = ScoreSkirmishAIEnemy(input);
	CHECK(score.allyTargetScore == -450);
	CHECK(score.routeScore == -150);
	CHECK(score.crippledScore == -600);

	CHECK(ShouldReplaceSkirmishAITargetCandidate(false, 0, 7, 0, 2));
	CHECK(ShouldReplaceSkirmishAITargetCandidate(true, 101, 7, 100, 2));
	CHECK(ShouldReplaceSkirmishAITargetCandidate(true, 100, 2, 100, 7));
	CHECK(!ShouldReplaceSkirmishAITargetCandidate(true, 100, 7, 100, 2));
	CHECK(!ShouldSwitchSkirmishAITarget(true, true, 100, 299));
	CHECK(ShouldSwitchSkirmishAITarget(true, true, 100, 300));
	CHECK(ShouldSwitchSkirmishAITarget(false, true, 100, -1000));
	CHECK(!ShouldSwitchSkirmishAITarget(false, false, 100, 1000));
	CHECK(ShouldEvaluateSkirmishAITarget(false, 150, 150, true));
	CHECK(ShouldEvaluateSkirmishAITarget(true, 100, 150, true));
	CHECK(!ShouldEvaluateSkirmishAITarget(true, 150, 150, false));

	SkirmishAITargetSnapshotState oldState = GetSkirmishAITargetSnapshotState(1, 5, 900);
	CHECK(oldState.enemyPlayerIndex == -1);
	CHECK(oldState.nextEvaluationFrame == 0);
	SkirmishAITargetSnapshotState newState = GetSkirmishAITargetSnapshotState(2, 5, 900);
	CHECK(newState.enemyPlayerIndex == 5);
	CHECK(newState.nextEvaluationFrame == 900);
}

static void TestSkirmishAIFeedbackPolicies()
{
	const UnsignedInt decayFrames = 30 * 30;
	const UnsignedInt pathRateLimitFrames = 5 * 30;
	SkirmishAIFeedbackState state = MakeSkirmishAIFeedbackState();
	CHECK(state.recentLossCount == 0);
	CHECK(state.recentPathFailureCount == 0);
	CHECK(state.lastLossFrame == 0);
	CHECK(state.lastPathFailureFrame == 0);
	CHECK(state.nextDecayFrame == 0);
	CHECK(!state.hasPathFailureFrame);

	state = RecordSkirmishAILoss(state, 0, decayFrames);
	state = RecordSkirmishAILoss(state, 1, decayFrames);
	state = RecordSkirmishAILoss(state, 2, decayFrames);
	state = RecordSkirmishAILoss(state, 3, decayFrames);
	CHECK(state.recentLossCount == 3);
	CHECK(state.lastLossFrame == 3);
	CHECK(state.nextDecayFrame == decayFrames);

	state = RecordSkirmishAIPathFailure(state, 0, pathRateLimitFrames, decayFrames);
	CHECK(state.recentPathFailureCount == 1);
	state = RecordSkirmishAIPathFailure(state, pathRateLimitFrames - 1,
		pathRateLimitFrames, decayFrames);
	CHECK(state.recentPathFailureCount == 1);
	state = RecordSkirmishAIPathFailure(state, pathRateLimitFrames,
		pathRateLimitFrames, decayFrames);
	CHECK(state.recentPathFailureCount == 2);
	state = RecordSkirmishAIPathFailure(state, 2 * pathRateLimitFrames,
		pathRateLimitFrames, decayFrames);
	state = RecordSkirmishAIPathFailure(state, 3 * pathRateLimitFrames,
		pathRateLimitFrames, decayFrames);
	CHECK(state.recentPathFailureCount == 3);
	CHECK(state.lastPathFailureFrame == 3 * pathRateLimitFrames);

	SkirmishAIFeedbackState beforeDecay = DecaySkirmishAIFeedback(
		state, decayFrames - 1, decayFrames);
	CHECK(beforeDecay.recentLossCount == 3);
	CHECK(beforeDecay.recentPathFailureCount == 3);
	state = DecaySkirmishAIFeedback(state, decayFrames, decayFrames);
	CHECK(state.recentLossCount == 2);
	CHECK(state.recentPathFailureCount == 2);
	state = DecaySkirmishAIFeedback(state, 3 * decayFrames, decayFrames);
	CHECK(state.recentLossCount == 0);
	CHECK(state.recentPathFailureCount == 0);
	CHECK(state.nextDecayFrame == 0);

	state = MakeSkirmishAIFeedbackState();
	state = RecordSkirmishAILoss(state, 100, decayFrames);
	state = RecordSkirmishAIPathFailure(state, 100, pathRateLimitFrames, decayFrames);
	state = ApplySkirmishAITeamSuccess(state, 101, decayFrames);
	CHECK(state.recentLossCount == 0);
	CHECK(state.recentPathFailureCount == 0);
	CHECK(state.nextDecayFrame == 0);
	state = RecordSkirmishAIPathFailure(state, 101, pathRateLimitFrames, decayFrames);
	CHECK(state.recentPathFailureCount == 0);
	state = RecordSkirmishAIPathFailure(state, 100 + pathRateLimitFrames,
		pathRateLimitFrames, decayFrames);
	CHECK(state.recentPathFailureCount == 1);
	CHECK(state.nextDecayFrame == 100 + pathRateLimitFrames + decayFrames);

	state = MakeSkirmishAIFeedbackState();
	state = RecordSkirmishAIPathFailure(state, 0, pathRateLimitFrames, decayFrames);
	state = ApplySkirmishAITeamSuccess(state, 1, decayFrames);
	state = RecordSkirmishAIPathFailure(state, 1, pathRateLimitFrames, decayFrames);
	CHECK(state.recentPathFailureCount == 0);
	CHECK(state.hasPathFailureFrame);
	state = RecordSkirmishAIPathFailure(state, pathRateLimitFrames,
		pathRateLimitFrames, decayFrames);
	CHECK(state.recentPathFailureCount == 1);

	UnsignedInt wrapStartFrame = 0 - decayFrames;
	state = MakeSkirmishAIFeedbackState();
	state = RecordSkirmishAILoss(state, wrapStartFrame, decayFrames);
	CHECK(state.nextDecayFrame == 0);
	state = DecaySkirmishAIFeedback(state, (UnsignedInt)-1, decayFrames);
	CHECK(state.recentLossCount == 1);
	state = DecaySkirmishAIFeedback(state, 0, decayFrames);
	CHECK(state.recentLossCount == 0);
	CHECK(state.nextDecayFrame == 0);

	state = MakeSkirmishAIFeedbackState();
	state = RecordSkirmishAILoss(state, 50, decayFrames);
	state = RecordSkirmishAIPathFailure(state, 50,
		pathRateLimitFrames, decayFrames);
	SkirmishAIFeedbackState unchangedOwner =
		ResetSkirmishAIFeedbackForOwnerChange(state, false);
	CHECK(unchangedOwner.recentLossCount == 1);
	CHECK(unchangedOwner.recentPathFailureCount == 1);
	SkirmishAIFeedbackState changedOwner =
		ResetSkirmishAIFeedbackForOwnerChange(state, true);
	CHECK(changedOwner.recentLossCount == 0);
	CHECK(changedOwner.recentPathFailureCount == 0);
	CHECK(changedOwner.lastLossFrame == 0);
	CHECK(changedOwner.lastPathFailureFrame == 0);
	CHECK(changedOwner.nextDecayFrame == 0);
	CHECK(!changedOwner.hasPathFailureFrame);

	CHECK(ShouldRecordSkirmishAITeamLoss(true, true, true, false));
	CHECK(!ShouldRecordSkirmishAITeamLoss(false, true, true, false));
	CHECK(!ShouldRecordSkirmishAITeamLoss(true, false, true, false));
	CHECK(!ShouldRecordSkirmishAITeamLoss(true, true, false, false));
	CHECK(!ShouldRecordSkirmishAITeamLoss(true, true, true, true));
	CHECK(ShouldRecordSkirmishAIPathFailure(true, true, true, false, false, false, false));
	CHECK(ShouldRecordSkirmishAIPathFailure(true, true, false, true, false, false, false));
	CHECK(!ShouldRecordSkirmishAIPathFailure(false, true, true, false, false, false, false));
	CHECK(!ShouldRecordSkirmishAIPathFailure(true, false, true, false, false, false, false));
	CHECK(!ShouldRecordSkirmishAIPathFailure(true, true, false, false, false, false, false));
	CHECK(!ShouldRecordSkirmishAIPathFailure(true, true, true, false, true, false, false));
	CHECK(!ShouldRecordSkirmishAIPathFailure(true, true, true, false, false, true, false));
	CHECK(!ShouldRecordSkirmishAIPathFailure(true, true, true, false, false, false, true));

	SkirmishAIFeedbackState oldState = GetSkirmishAIFeedbackSnapshotState(
		1, 3, 2, 10, 20, 30, true);
	CHECK(oldState.recentLossCount == 0);
	CHECK(oldState.recentPathFailureCount == 0);
	CHECK(oldState.lastLossFrame == 0);
	CHECK(oldState.lastPathFailureFrame == 0);
	CHECK(oldState.nextDecayFrame == 0);
	CHECK(!oldState.hasPathFailureFrame);
	SkirmishAIFeedbackState newState = GetSkirmishAIFeedbackSnapshotState(
		2, 3, 2, 10, 20, 30, true);
	CHECK(newState.recentLossCount == 3);
	CHECK(newState.recentPathFailureCount == 2);
	CHECK(newState.lastLossFrame == 10);
	CHECK(newState.lastPathFailureFrame == 20);
	CHECK(newState.nextDecayFrame == 30);
	CHECK(newState.hasPathFailureFrame);
}

#if defined(_WIN32)
struct SkirmishAITestReplayCommitProbe
{
	Int callCount;
	Int sharingFailures;
	Bool persistentSharing;
	DWORD terminalError;
	Bool temporaryMissingDuringFailure;
	const char *substitutionPath;
};

static Bool SkirmishAITestReplayFileExists(const char *path)
{
	const DWORD attributes = GetFileAttributesA(path);
	return attributes != INVALID_FILE_ATTRIBUTES &&
		(attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static Bool WriteSkirmishAITestReplayFile(const char *path,
	const char *contents)
{
	if (path == nullptr || contents == nullptr)
		return FALSE;
	FILE *file = fopen(path, "wb");
	if (file == nullptr)
		return FALSE;
	const size_t length = strlen(contents);
	const Bool written = fwrite(contents, 1, length, file) == length;
	const int closeResult = fclose(file);
	return written && closeResult == 0;
}

static Bool SkirmishAITestReplayFileHasContents(const char *path,
	const char *expectedContents)
{
	if (path == nullptr || expectedContents == nullptr)
		return FALSE;
	const size_t expectedLength = strlen(expectedContents);
	char contents[128];
	if (expectedLength >= sizeof(contents))
		return FALSE;
	FILE *file = fopen(path, "rb");
	if (file == nullptr)
		return FALSE;
	const size_t readCount = fread(contents, 1, expectedLength, file);
	const Bool matches = readCount == expectedLength &&
		memcmp(contents, expectedContents, expectedLength) == 0 &&
		fgetc(file) == EOF;
	const int closeResult = fclose(file);
	return matches && closeResult == 0;
}

static Bool CommitSkirmishAITestReplayUsingProbe(const char *temporaryPath,
	const char *destinationPath, void *context)
{
	SkirmishAITestReplayCommitProbe *probe =
		static_cast<SkirmishAITestReplayCommitProbe *>(context);
	if (probe == nullptr)
	{
		SetLastError(ERROR_INVALID_PARAMETER);
		return FALSE;
	}
	++probe->callCount;
	if (probe->persistentSharing ||
		probe->callCount <= probe->sharingFailures)
	{
		if (!SkirmishAITestReplayFileExists(temporaryPath))
			probe->temporaryMissingDuringFailure = TRUE;
		SetLastError(ERROR_SHARING_VIOLATION);
		return FALSE;
	}
	if (probe->terminalError != ERROR_SUCCESS)
	{
		SetLastError(probe->terminalError);
		return FALSE;
	}
	if (!MoveFileExA(temporaryPath, destinationPath, MOVEFILE_WRITE_THROUGH))
		return FALSE;
	if (probe->substitutionPath != nullptr)
	{
		if (!MoveFileExA(destinationPath, probe->substitutionPath, MOVEFILE_WRITE_THROUGH) ||
			!WriteSkirmishAITestReplayFile(destinationPath, "replacement-bytes"))
			return FALSE;
	}
	return TRUE;
}

struct SkirmishAITestReplayFinalCloseProbe
{
	Int callCount;
	Bool fail;
};

static Bool CloseSkirmishAITestReplayUsingProbe(void *nativeHandle, void *context)
{
	SkirmishAITestReplayFinalCloseProbe *probe =
		static_cast<SkirmishAITestReplayFinalCloseProbe *>(context);
	if (probe == nullptr || nativeHandle == nullptr)
		return FALSE;
	++probe->callCount;
	const Bool closed = CloseHandle(static_cast<HANDLE>(nativeHandle)) ? TRUE : FALSE;
	return closed && !probe->fail;
}

#if defined(_WIN64)
struct SkirmishAITestReplayReopenProbe
{
	Int calls, failures;
	DWORD error;
	Bool expectSuccess;
};

static DWORD ProbeSkirmishAITestReplayReopen(void *context)
{
	SkirmishAITestReplayReopenProbe *probe =
		static_cast<SkirmishAITestReplayReopenProbe *>(context);
	return ++probe->calls <= probe->failures ? probe->error : ERROR_SUCCESS;
}
#endif

static void TestSkirmishAITestReplayRetentionCommitPolicy()
{
	char currentDirectory[SKIRMISH_AI_TEST_RECEIPT_PATH_LENGTH];
	const DWORD directoryLength = GetCurrentDirectoryA(
		static_cast<DWORD>(sizeof(currentDirectory)), currentDirectory);
	CHECK(directoryLength != 0 && directoryLength < sizeof(currentDirectory));
	if (directoryLength == 0 || directoryLength >= sizeof(currentDirectory))
		return;
	const unsigned long processId =
		static_cast<unsigned long>(GetCurrentProcessId());
	char sourcePath[SKIRMISH_AI_TEST_RECEIPT_PATH_LENGTH];
	char destinationPath[SKIRMISH_AI_TEST_RECEIPT_PATH_LENGTH];
	char temporaryPath[SKIRMISH_AI_TEST_RECEIPT_PATH_LENGTH];
	char substitutionPath[SKIRMISH_AI_TEST_RECEIPT_PATH_LENGTH];
	_snprintf(sourcePath, sizeof(sourcePath),
		"%s\\SkirmishAITestRetentionPolicy-%lu-source.rep",
		currentDirectory, processId);
	_snprintf(destinationPath, sizeof(destinationPath),
		"%s\\SkirmishAITestRetentionPolicy-%lu-retained.rep",
		currentDirectory, processId);
	_snprintf(temporaryPath, sizeof(temporaryPath),
		"%s\\SkirmishAITestRetentionPolicy-%lu-retained.rep.tmp",
		currentDirectory, processId);
	sourcePath[sizeof(sourcePath) - 1] = '\0';
	destinationPath[sizeof(destinationPath) - 1] = '\0';
	temporaryPath[sizeof(temporaryPath) - 1] = '\0';
	_snprintf(substitutionPath, sizeof(substitutionPath),
		"%s\\SkirmishAITestRetentionPolicy-%lu-substituted.rep",
		currentDirectory, processId);
	substitutionPath[sizeof(substitutionPath) - 1] = '\0';

	remove(sourcePath);
	remove(destinationPath);
	remove(temporaryPath);
	remove(substitutionPath);
	char digest[SKIRMISH_AI_TEST_RECEIPT_SHA256_LENGTH + 1];
	strcpy(digest, "unchanged");
	SkirmishAITestReplayCommitProbe sourceFailure =
		{ 0, 0, TRUE, ERROR_SUCCESS, FALSE, nullptr };
	CHECK(!SkirmishAITestDetail::RetainSkirmishAITestReplayAtomically(sourcePath,
		destinationPath, digest, CommitSkirmishAITestReplayUsingProbe,
		&sourceFailure));
	CHECK(sourceFailure.callCount == 0);
	CHECK(strcmp(digest, "unchanged") == 0);

	CHECK(WriteSkirmishAITestReplayFile(sourcePath, "replay-fixture"));
	SkirmishAITestReplayCommitProbe sharingThenSuccess =
		{ 0, 1, FALSE, ERROR_SUCCESS, FALSE, nullptr };
	strcpy(digest, "unchanged");
	CHECK(SkirmishAITestDetail::RetainSkirmishAITestReplayAtomically(sourcePath,
		destinationPath, digest, CommitSkirmishAITestReplayUsingProbe,
		&sharingThenSuccess));
	CHECK(sharingThenSuccess.callCount == 2);
	CHECK(strcmp(digest,
		"8742EBC99881266FF5BADEDD521E1CD24066EAD2E88A9D544C3C1F466AE534DA") == 0);
	CHECK(SkirmishAITestReplayFileHasContents(destinationPath,
		"replay-fixture"));
	CHECK(SkirmishAITestReplayFileExists(sourcePath));

	remove(sourcePath);
	remove(destinationPath);
	remove(temporaryPath);
	CHECK(WriteSkirmishAITestReplayFile(sourcePath, "replay-fixture"));
	SkirmishAITestReplayCommitProbe persistentSharing =
		{ 0, 0, TRUE, ERROR_SUCCESS, FALSE, nullptr };
	strcpy(digest, "unchanged");
	CHECK(!SkirmishAITestDetail::RetainSkirmishAITestReplayAtomically(sourcePath,
		destinationPath, digest, CommitSkirmishAITestReplayUsingProbe,
		&persistentSharing));
	CHECK(persistentSharing.callCount ==
		8);
	CHECK(!persistentSharing.temporaryMissingDuringFailure);
	CHECK(strcmp(digest, "unchanged") == 0);
	CHECK(SkirmishAITestReplayFileExists(sourcePath));
	CHECK(!SkirmishAITestReplayFileExists(destinationPath));
	CHECK(!SkirmishAITestReplayFileExists(temporaryPath));

	remove(sourcePath);
	remove(destinationPath);
	remove(temporaryPath);
	CHECK(WriteSkirmishAITestReplayFile(sourcePath, "replay-fixture"));
	SkirmishAITestReplayCommitProbe nonSharingFailure =
		{ 0, 0, FALSE, ERROR_ACCESS_DENIED, FALSE, nullptr };
	strcpy(digest, "unchanged");
	CHECK(!SkirmishAITestDetail::RetainSkirmishAITestReplayAtomically(sourcePath,
		destinationPath, digest, CommitSkirmishAITestReplayUsingProbe,
		&nonSharingFailure));
	CHECK(nonSharingFailure.callCount == 1);
	CHECK(strcmp(digest, "unchanged") == 0);
	CHECK(SkirmishAITestReplayFileExists(sourcePath));
	CHECK(!SkirmishAITestReplayFileExists(destinationPath));
	CHECK(!SkirmishAITestReplayFileExists(temporaryPath));

	remove(sourcePath);
	remove(destinationPath);
	remove(temporaryPath);
	CHECK(WriteSkirmishAITestReplayFile(sourcePath, "replay-fixture"));
	CHECK(WriteSkirmishAITestReplayFile(destinationPath,
		"destination-sentinel"));
	SkirmishAITestReplayCommitProbe existingDestination =
		{ 0, 0, FALSE, ERROR_SUCCESS, FALSE, nullptr };
	strcpy(digest, "unchanged");
	CHECK(!SkirmishAITestDetail::RetainSkirmishAITestReplayAtomically(sourcePath,
		destinationPath, digest, CommitSkirmishAITestReplayUsingProbe,
		&existingDestination));
	CHECK(existingDestination.callCount == 1);
	CHECK(strcmp(digest, "unchanged") == 0);
	CHECK(SkirmishAITestReplayFileHasContents(destinationPath,
		"destination-sentinel"));
	CHECK(SkirmishAITestReplayFileExists(sourcePath));
	CHECK(!SkirmishAITestReplayFileExists(temporaryPath));

	remove(sourcePath);
	remove(destinationPath);
	remove(temporaryPath);
	remove(substitutionPath);
	CHECK(WriteSkirmishAITestReplayFile(sourcePath, "replay-fixture"));
	SkirmishAITestReplayCommitProbe substitutedAfterCommit =
		{ 0, 0, FALSE, ERROR_SUCCESS, FALSE, substitutionPath };
	strcpy(digest, "unchanged");
	CHECK(!SkirmishAITestDetail::RetainSkirmishAITestReplayAtomically(sourcePath,
		destinationPath, digest, CommitSkirmishAITestReplayUsingProbe,
		&substitutedAfterCommit));
	CHECK(strcmp(digest, "unchanged") == 0);
	CHECK(SkirmishAITestReplayFileHasContents(destinationPath, "replacement-bytes"));
	CHECK(!SkirmishAITestReplayFileExists(substitutionPath));

	remove(sourcePath);
	remove(destinationPath);
	remove(temporaryPath);
	CHECK(WriteSkirmishAITestReplayFile(sourcePath, "replay-fixture"));
	SkirmishAITestReplayCommitProbe finalCloseCommit =
		{ 0, 0, FALSE, ERROR_SUCCESS, FALSE, nullptr };
	SkirmishAITestReplayFinalCloseProbe finalClose = { 0, TRUE };
	strcpy(digest, "unchanged");
	CHECK(!SkirmishAITestDetail::RetainSkirmishAITestReplayAtomically(sourcePath,
		destinationPath, digest, CommitSkirmishAITestReplayUsingProbe,
		&finalCloseCommit, CloseSkirmishAITestReplayUsingProbe, &finalClose));
	CHECK(finalCloseCommit.callCount == 1 && finalClose.callCount == 1);
	CHECK(strcmp(digest, "unchanged") == 0);
	CHECK(SkirmishAITestReplayFileExists(sourcePath));
	CHECK(!SkirmishAITestReplayFileExists(destinationPath));
	CHECK(!SkirmishAITestReplayFileExists(temporaryPath));

#if defined(_WIN64)
	SkirmishAITestReplayReopenProbe probes[] = {
		{ 0, 8, ERROR_SHARING_VIOLATION, FALSE },
		{ 0, 1, ERROR_ACCESS_DENIED, FALSE },
		{ 0, 1, ERROR_SHARING_VIOLATION, TRUE }
	};
	for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); ++i)
	{
		SkirmishAITestReplayCommitProbe commit = { 0, 0, FALSE, ERROR_SUCCESS, FALSE, nullptr };
		strcpy(digest, "unchanged");
		const Bool retained = SkirmishAITestDetail::RetainSkirmishAITestReplayAtomically(
			sourcePath, destinationPath, digest, CommitSkirmishAITestReplayUsingProbe,
			&commit, nullptr, nullptr, ProbeSkirmishAITestReplayReopen, &probes[i]);
		CHECK(commit.callCount == 1);
		CHECK(SkirmishAITestReplayFileExists(sourcePath));
		CHECK(!SkirmishAITestReplayFileExists(temporaryPath));
		if (probes[i].expectSuccess)
		{
			CHECK(retained);
			CHECK(probes[i].calls >= 2 && probes[i].calls <= 8);
			CHECK(strcmp(digest,
				"8742EBC99881266FF5BADEDD521E1CD24066EAD2E88A9D544C3C1F466AE534DA") == 0);
			CHECK(SkirmishAITestReplayFileHasContents(destinationPath, "replay-fixture"));
		}
		else
		{
			CHECK(!retained);
			CHECK(probes[i].calls == probes[i].failures);
			CHECK(strcmp(digest, "unchanged") == 0);
			CHECK(!SkirmishAITestReplayFileExists(destinationPath));
		}
	}
#endif
	remove(sourcePath);
	remove(destinationPath);
	remove(temporaryPath);
	remove(substitutionPath);
}
#endif

static void TestSkirmishAITestReceiptContract()
{
	SkirmishAITestPlan practicalPlan;
	BuildSkirmishAITestPlan(1731,
		SKIRMISH_AI_TEST_SCENARIO_PRACTICAL_1V7, &practicalPlan);
	CHECK(IsSkirmishAITestPracticalControllerScenario(
		SKIRMISH_AI_TEST_SCENARIO_PRACTICAL_1V7));
	CHECK(IsValidSkirmishAITestPracticalControllerPlan(practicalPlan));
	CHECK(practicalPlan.slots[0].state == SLOT_PLAYER &&
		practicalPlan.slots[0].playerTemplate != PLAYERTEMPLATE_OBSERVER &&
		practicalPlan.slots[0].isController);
	CHECK(practicalPlan.slots[1].color == 1 &&
		practicalPlan.slots[7].color == 7 &&
		practicalPlan.slots[1].teamNumber == 0 &&
		practicalPlan.slots[7].teamNumber == 1);
	SkirmishAITestPlan invalidPracticalPlan = practicalPlan;
	invalidPracticalPlan.slots[0].playerTemplate = PLAYERTEMPLATE_OBSERVER;
	CHECK(!IsValidSkirmishAITestPracticalControllerPlan(invalidPracticalPlan));

	SkirmishAITestReplayReceipt receipt = { 0 };
	receipt.seed = 1731;
	receipt.winnerTeam = 0;
	receipt.endFrame = 42000;
	receipt.replayEpoch = SKIRMISH_AI_REPLAY_EPOCH_CURRENT;
	strcpy(receipt.scenario, "4v3");
	strcpy(receipt.executableSha256,
		"0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF");
	strcpy(receipt.replaySha256,
		"8742EBC99881266FF5BADEDD521E1CD24066EAD2E88A9D544C3C1F466AE534DA");
	strcpy(receipt.runNonce, "00000001-00000002-00000003");
	strcpy(receipt.replayPath, "retained-replay.rep");
	CHECK(IsValidSkirmishAITestReplayReceipt(receipt,
		SKIRMISH_AI_REPLAY_EPOCH_CURRENT));
	receipt.replayEpoch = SKIRMISH_AI_REPLAY_EPOCH_LEGACY;
	CHECK(!IsValidSkirmishAITestReplayReceipt(receipt,
		SKIRMISH_AI_REPLAY_EPOCH_CURRENT));
	receipt.replayEpoch = SKIRMISH_AI_REPLAY_EPOCH_CURRENT;
	receipt.runNonce[0] = '!';
	CHECK(!IsValidSkirmishAITestReplayReceipt(receipt,
		SKIRMISH_AI_REPLAY_EPOCH_CURRENT));
	receipt.runNonce[0] = '0';
	strcpy(receipt.scenario, "practical-1v7");
	CHECK(IsValidSkirmishAITestReplayReceipt(receipt,
		SKIRMISH_AI_REPLAY_EPOCH_CURRENT));

	char currentDirectory[SKIRMISH_AI_TEST_RECEIPT_PATH_LENGTH];
	const DWORD directoryLength = GetCurrentDirectoryA(
		static_cast<DWORD>(sizeof(currentDirectory)), currentDirectory);
	CHECK(directoryLength != 0 && directoryLength < sizeof(currentDirectory));
	if (directoryLength == 0 || directoryLength >= sizeof(currentDirectory))
		return;
	char sourcePath[SKIRMISH_AI_TEST_RECEIPT_PATH_LENGTH];
	char destinationPath[SKIRMISH_AI_TEST_RECEIPT_PATH_LENGTH];
	_snprintf(sourcePath, sizeof(sourcePath), "%s\\SkirmishAITestReceipt-%lu.rep",
		currentDirectory, static_cast<unsigned long>(GetCurrentProcessId()));
	_snprintf(destinationPath, sizeof(destinationPath), "%s\\SkirmishAITestReceipt-%lu-retained.rep",
		currentDirectory, static_cast<unsigned long>(GetCurrentProcessId()));
	sourcePath[sizeof(sourcePath) - 1] = '\0';
	destinationPath[sizeof(destinationPath) - 1] = '\0';
	remove(sourcePath);
	remove(destinationPath);
	FILE *source = fopen(sourcePath, "wb");
	CHECK(source != nullptr);
	if (source == nullptr)
		return;
	const char *fixture = "replay-fixture";
	CHECK(fwrite(fixture, 1, strlen(fixture), source) == strlen(fixture));
	CHECK(fclose(source) == 0);
	char digest[SKIRMISH_AI_TEST_RECEIPT_SHA256_LENGTH + 1] = "unchanged";
	const Bool retained = RetainSkirmishAITestReplayAtomically(sourcePath, destinationPath, digest);
	CHECK(retained);
	if (retained)
	{
		CHECK(strcmp(digest,
			"8742EBC99881266FF5BADEDD521E1CD24066EAD2E88A9D544C3C1F466AE534DA") == 0);
		CHECK(!RetainSkirmishAITestReplayAtomically(sourcePath, destinationPath, digest));
	}
	else
		CHECK(strcmp(digest, "unchanged") == 0);
	remove(sourcePath);
	remove(destinationPath);
}

static void TestSkirmishAITestHardAI2v6Contract()
{
	SkirmishAITestPlan plan;
	BuildSkirmishAITestPlan(1733,
		SKIRMISH_AI_TEST_SCENARIO_HARD_AI_2V6, &plan);
	CHECK(plan.seed == 1733);
	CHECK(!plan.slots[0].isController);

	Int plannedAiCount = 0;
	Int plannedTeamCounts[2] = { 0, 0 };
	Int slotIndex;
	for (slotIndex = 0; slotIndex < SKIRMISH_AI_TEST_SLOT_COUNT; ++slotIndex)
	{
		const SkirmishAITestSlotPlan &slot = plan.slots[slotIndex];
		CHECK(slot.state == SLOT_BRUTAL_AI);
		CHECK(slot.playerTemplate == PLAYERTEMPLATE_RANDOM);
		CHECK(slot.color == slotIndex);
		CHECK(slot.startPosition == slotIndex);
		CHECK(slot.teamNumber == (slotIndex < 2 ? 0 : 1));
		CHECK(!slot.isController);
		if (slot.state == SLOT_BRUTAL_AI)
		{
			++plannedAiCount;
			if (slot.teamNumber >= 0 && slot.teamNumber < 2)
				++plannedTeamCounts[slot.teamNumber];
		}
	}
	CHECK(plannedAiCount == 8);
	CHECK(plannedTeamCounts[0] == 2 && plannedTeamCounts[1] == 6);

	// Exercise the actual GameInfo slot semantics: all eight slots are hard AI,
	// there is no human controller, and the local slot remains -1.
	GlobalData *previousGlobalData = TheWritableGlobalData;
	GameTextInterface *previousGameText = TheGameText;
	SkirmishAITestGameText testGameText;
	TheGameText = &testGameText;
	GlobalData *testGlobalData = new GlobalData;
	TheWritableGlobalData = testGlobalData;
	GameInfo *actualGameInfo = new GameInfo;
	GameSlot actualSlots[SKIRMISH_AI_TEST_SLOT_COUNT];
	for (slotIndex = 0; slotIndex < SKIRMISH_AI_TEST_SLOT_COUNT; ++slotIndex)
		actualGameInfo->setSlotPointer(slotIndex, &actualSlots[slotIndex]);
	actualGameInfo->enterGame();
	actualGameInfo->setLocalIP(0);
	for (slotIndex = 0; slotIndex < SKIRMISH_AI_TEST_SLOT_COUNT; ++slotIndex)
	{
		const SkirmishAITestSlotPlan &expected = plan.slots[slotIndex];
		GameSlot *actual = actualGameInfo->getSlot(slotIndex);
		actual->setState(expected.state);
		actual->setPlayerTemplate(expected.playerTemplate);
		actual->setColor(expected.color);
		actual->setStartPos(expected.startPosition);
		actual->setTeamNumber(expected.teamNumber);
	}
	CHECK(actualGameInfo->getNumPlayers() == 8);
	CHECK(actualGameInfo->getNumNonObserverPlayers() == 8);
	CHECK(actualGameInfo->getLocalSlotNum() == -1);

	Int actualAiCount = 0;
	Int actualTeamCounts[2] = { 0, 0 };
	for (slotIndex = 0; slotIndex < SKIRMISH_AI_TEST_SLOT_COUNT; ++slotIndex)
	{
		const GameSlot *actual = actualGameInfo->getConstSlot(slotIndex);
		CHECK(actual->isAI() && !actual->isHuman());
		if (actual->isAI())
		{
			++actualAiCount;
			if (actual->getTeamNumber() >= 0 && actual->getTeamNumber() < 2)
				++actualTeamCounts[actual->getTeamNumber()];
		}
	}
	CHECK(actualAiCount == 8);
	CHECK(actualTeamCounts[0] == 2 && actualTeamCounts[1] == 6);
	delete actualGameInfo;
	TheWritableGlobalData = testGlobalData;
	delete testGlobalData;
	TheWritableGlobalData = previousGlobalData;
	TheGameText = previousGameText;
}


static void TestRenderedBattleDiagnosticSearch()
{
	// Pure placement only: no terrain, occupancy or route validity is implied.
	CHECK(GetRenderedBattleDiagnosticSearchCount(0.0f, 0.0f, 4860.0f, 4690.0f) == 130);
	for (Int candidate = 0; candidate < 49; ++candidate)
	{
		Coord3D center;
		CHECK(GetRenderedBattleDiagnosticSearchCenter(0.0f, 0.0f, 4860.0f, 4690.0f, candidate, &center));
		CHECK(center.x == (0.0f + 4860.0f) * 0.5f + (candidate % 7 - 3) * 240.0f);
		CHECK(center.y == (0.0f + 4690.0f) * 0.5f + (candidate / 7 - 3) * 240.0f);
		CHECK(center.z == 0.0f);
	}
	for (Int grid = 0; grid < 81; ++grid)
	{
		Coord3D center;
		CHECK(GetRenderedBattleDiagnosticSearchCenter(0.0f, 0.0f, 4860.0f, 4690.0f, 49 + grid, &center));
		CHECK(center.x == 447.0f + (grid % 9) * 495.75f);
		CHECK(center.y == 410.0f + (grid / 9) * 483.75f);
		CHECK(center.x - 403.0f - 22.0f - 22.0f >= 0.0f && center.x + 403.0f + 22.0f + 22.0f <= 4860.0f);
		CHECK(center.y - 366.0f - 22.0f - 22.0f >= 0.0f && center.y + 366.0f + 22.0f + 22.0f <= 4690.0f);
		CHECK(center.z == 0.0f);
	}
	Coord3D center = { 1.0f, 2.0f, 3.0f };
	CHECK(GetRenderedBattleDiagnosticSearchCenter(100.0f, -200.0f, 4960.0f, 4490.0f, 49, &center));
	CHECK(center.x == 547.0f && center.y == 210.0f);
	CHECK(GetRenderedBattleDiagnosticSearchCenter(100.0f, -200.0f, 4960.0f, 4490.0f, 129, &center));
	CHECK(center.x == 4513.0f && center.y == 4080.0f);
	CHECK(GetRenderedBattleDiagnosticSearchCount(0.0f, 0.0f, 894.0f, 820.0f) == 130);
	for (Int candidate = 49; candidate < 130; ++candidate)
	{
		CHECK(GetRenderedBattleDiagnosticSearchCenter(0.0f, 0.0f, 894.0f, 820.0f, candidate, &center));
		CHECK(center.x == 447.0f && center.y == 410.0f);
	}
	CHECK(GetRenderedBattleDiagnosticSearchCount(0.0f, 0.0f, 893.5f, 820.0f) == 49);
	CHECK(GetRenderedBattleDiagnosticSearchCount(0.0f, 0.0f, 894.0f, 819.5f) == 49);
	CHECK(GetRenderedBattleDiagnosticSearchCount(0.0f, 0.0f, 0.0f, 0.0f) == 49);
	CHECK(GetRenderedBattleDiagnosticSearchCenter(0.0f, 0.0f, 893.5f, 820.0f, 48, &center));
	center.x = 1.0f; center.y = 2.0f; center.z = 3.0f;
	CHECK(!GetRenderedBattleDiagnosticSearchCenter(0.0f, 0.0f, 893.5f, 820.0f, 49, &center));
	CHECK(!GetRenderedBattleDiagnosticSearchCenter(0.0f, 0.0f, 4860.0f, 4690.0f, -1, &center));
	CHECK(!GetRenderedBattleDiagnosticSearchCenter(0.0f, 0.0f, 4860.0f, 4690.0f, 130, &center));
	CHECK(!GetRenderedBattleDiagnosticSearchCenter(0.0f, 0.0f, 4860.0f, 4690.0f, 0, nullptr));
	CHECK(GetRenderedBattleDiagnosticSearchCount(1.0f, 0.0f, 0.0f, 4690.0f) == 0);
	CHECK(!GetRenderedBattleDiagnosticSearchCenter(1.0f, 0.0f, 0.0f, 4690.0f, 0, &center));
	const Real invalid[] = { std::numeric_limits<Real>::quiet_NaN(),
		std::numeric_limits<Real>::infinity(), -std::numeric_limits<Real>::infinity() };
	for (Int index = 0; index < 3; ++index)
	{
		CHECK(GetRenderedBattleDiagnosticSearchCount(invalid[index], 0.0f, 4860.0f, 4690.0f) == 0);
		CHECK(GetRenderedBattleDiagnosticSearchCount(0.0f, invalid[index], 4860.0f, 4690.0f) == 0);
		CHECK(GetRenderedBattleDiagnosticSearchCount(0.0f, 0.0f, invalid[index], 4690.0f) == 0);
		CHECK(GetRenderedBattleDiagnosticSearchCount(0.0f, 0.0f, 4860.0f, invalid[index]) == 0);
		CHECK(!GetRenderedBattleDiagnosticSearchCenter(0.0f, 0.0f, invalid[index], 4690.0f, 49, &center));
	}
	CHECK(center.x == 1.0f && center.y == 2.0f && center.z == 3.0f);
}

static void TestRenderedBattleDiagnosticLocalPlacement()
{
	// Pure coordinates, ranking and planned geometry only, never map admission.
	CHECK(RENDERED_BATTLE_DIAGNOSTIC_PLACEMENT_SCHEMA_VERSION == 2);
	CHECK(RENDERED_BATTLE_DIAGNOSTIC_LOCAL_TRIAL_COUNT == 9);
	CHECK(RENDERED_BATTLE_DIAGNOSTIC_LOCAL_STEP == 22);
	CHECK(RENDERED_BATTLE_DIAGNOSTIC_LOCAL_ARENA_CAP == 8);
	const Int stencil[9][2] = { {0,0}, {22,0}, {-22,0}, {0,-22}, {0,22},
		{22,-22}, {22,22}, {-22,-22}, {-22,22} };
	for (Int slot = 0; slot < 8; ++slot)
		for (Int trial = 0; trial < 9; ++trial)
		{
			Coord3D local;
			CHECK(GetRenderedBattleDiagnosticLocalOffset(slot, trial, &local));
			CHECK(local.x == (slot < 4 ? -1 : 1) * stencil[trial][0]);
			CHECK(local.y == stencil[trial][1] && local.z == 0.0f);
		}
	Coord3D unchanged = {1.0f, 2.0f, 3.0f};
	CHECK(!GetRenderedBattleDiagnosticLocalOffset(-1, 0, &unchanged));
	CHECK(!GetRenderedBattleDiagnosticLocalOffset(8, 0, &unchanged));
	CHECK(!GetRenderedBattleDiagnosticLocalOffset(0, -1, &unchanged));
	CHECK(!GetRenderedBattleDiagnosticLocalOffset(0, 9, &unchanged));
	CHECK(!GetRenderedBattleDiagnosticLocalOffset(0, 0, nullptr));
	CHECK(unchanged.x == 1.0f && unchanged.y == 2.0f && unchanged.z == 3.0f);
	// Every grid point supports the full fixed formation + all nine offsets
	// and maximum footprint, including the exact-fit map without division by 0.
	for (Int grid = 0; grid < 81; ++grid)
	{
		Coord3D center, exact;
		CHECK(GetRenderedBattleDiagnosticSearchCenter(0.0f, 0.0f, 4860.0f, 4690.0f, 49 + grid, &center));
		CHECK(GetRenderedBattleDiagnosticSearchCenter(0.0f, 0.0f, 894.0f, 820.0f, 49 + grid, &exact));
		for (Int slot = 0; slot < 8; ++slot)
			for (Int unit = 0; unit < 32; ++unit)
				for (Int trial = 0; trial < 9; ++trial)
				{
					Coord3D base, local;
					CHECK(GetRenderedBattleDiagnosticOffset(slot, unit, &base));
					CHECK(GetRenderedBattleDiagnosticLocalOffset(slot, trial, &local));
					const Real x = base.x + local.x, y = base.y + local.y;
					CHECK(center.x + x - 22.0f >= 0.0f && center.x + x + 22.0f <= 4860.0f);
					CHECK(center.y + y - 22.0f >= 0.0f && center.y + y + 22.0f <= 4690.0f);
					CHECK(exact.x + x - 22.0f >= 0.0f && exact.x + x + 22.0f <= 894.0f);
					CHECK(exact.y + y - 22.0f >= 0.0f && exact.y + y + 22.0f <= 820.0f);
				}
	}
	Coord3D first = {0.0f, 0.0f, 0.0f}, second = {18.0f, 0.0f, 7.0f};
	CHECK(AreRenderedBattleDiagnosticPositionsSeparated(first, 10.0f, second, 5.0f));
	CHECK(AreRenderedBattleDiagnosticPositionsSeparated(second, 5.0f, first, 10.0f));
	second.x = 17.999f;
	CHECK(!AreRenderedBattleDiagnosticPositionsSeparated(first, 10.0f, second, 5.0f));
	CHECK(!AreRenderedBattleDiagnosticPositionsSeparated(second, 5.0f, first, 10.0f));
	second.x = 18.001f;
	CHECK(AreRenderedBattleDiagnosticPositionsSeparated(first, 10.0f, second, 5.0f));
	second.x = 9.0f; second.y = 12.0f;
	CHECK(AreRenderedBattleDiagnosticPositionsSeparated(first, 7.0f, second, 5.0f)); // 15 exact diagonal
	CHECK(!AreRenderedBattleDiagnosticPositionsSeparated(first, 7.001f, second, 5.0f));
	CHECK(!AreRenderedBattleDiagnosticPositionsSeparated(first, 1.0f, first, 1.0f));
	// Avoiding one world blocker is insufficient if a local trial overlaps a
	// different planned unit. This contract adds admission, never removes it.
	Coord3D prior = {44.0f, 0.0f, 0.0f}, displaced = {22.0f, 0.0f, 0.0f};
	CHECK(AreRenderedBattleDiagnosticPositionsSeparated(first, 10.0f, prior, 10.0f));
	CHECK(!AreRenderedBattleDiagnosticPositionsSeparated(displaced, 10.0f, prior, 10.0f));
	const Real invalidRadii[] = {0.0f, -1.0f, 21.001f, std::numeric_limits<Real>::quiet_NaN(),
		std::numeric_limits<Real>::infinity(), -std::numeric_limits<Real>::infinity()};
	for (Int index = 0; index < 6; ++index)
	{
		CHECK(!AreRenderedBattleDiagnosticPositionsSeparated(first, invalidRadii[index], prior, 1.0f));
		CHECK(!AreRenderedBattleDiagnosticPositionsSeparated(first, 1.0f, prior, invalidRadii[index]));
	}
	const Real invalidCoords[] = {std::numeric_limits<Real>::quiet_NaN(),
		std::numeric_limits<Real>::infinity(), -std::numeric_limits<Real>::infinity()};
	for (Int index = 0; index < 3; ++index)
		for (Int axis = 0; axis < 3; ++axis)
		{
			Coord3D invalid = prior;
			if (axis == 0) invalid.x = invalidCoords[index];
			if (axis == 1) invalid.y = invalidCoords[index];
			if (axis == 2) invalid.z = invalidCoords[index];
			CHECK(!AreRenderedBattleDiagnosticPositionsSeparated(first, 1.0f, invalid, 1.0f));
			CHECK(!AreRenderedBattleDiagnosticPositionsSeparated(invalid, 1.0f, first, 1.0f));
		}
	Int candidates[9], prefixes[9], count = 0;
	for (Int index = 0; index < 9; ++index) candidates[index] = prefixes[index] = -99;
	for (Int candidate = 9; candidate >= 0; --candidate)
		CHECK(RememberRenderedBattleDiagnosticArena(candidate, 100, candidates, prefixes, &count));
	CHECK(count == 8);
	for (Int index = 0; index < 8; ++index)
		CHECK(candidates[index] == index && prefixes[index] == 100); // earliest ties retained
	CHECK(RememberRenderedBattleDiagnosticArena(129, 255, candidates, prefixes, &count));
	CHECK(candidates[0] == 129 && prefixes[0] == 255 && candidates[7] == 6);
	CHECK(!RememberRenderedBattleDiagnosticArena(128, 99, candidates, prefixes, &count));
	CHECK(!RememberRenderedBattleDiagnosticArena(129, 254, candidates, prefixes, &count));
	CHECK(!RememberRenderedBattleDiagnosticArena(-1, 100, candidates, prefixes, &count));
	CHECK(!RememberRenderedBattleDiagnosticArena(130, 100, candidates, prefixes, &count));
	CHECK(!RememberRenderedBattleDiagnosticArena(10, -1, candidates, prefixes, &count));
	CHECK(!RememberRenderedBattleDiagnosticArena(10, 256, candidates, prefixes, &count));
	CHECK(!RememberRenderedBattleDiagnosticArena(10, 100, nullptr, prefixes, &count));
	CHECK(!RememberRenderedBattleDiagnosticArena(10, 100, candidates, nullptr, &count));
	CHECK(!RememberRenderedBattleDiagnosticArena(10, 100, candidates, prefixes, nullptr));
	count = -1;
	CHECK(!RememberRenderedBattleDiagnosticArena(10, 100, candidates, prefixes, &count));
	CHECK(count == -1);
	count = 9;
	CHECK(!RememberRenderedBattleDiagnosticArena(10, 100, candidates, prefixes, &count));
	CHECK(count == 9);
	CHECK(candidates[0] == 129 && prefixes[0] == 255 && candidates[7] == 6 && prefixes[7] == 100);
	CHECK(candidates[8] == -99 && prefixes[8] == -99);
}

static void TestRenderedBattleProfileObjectNames()
{
	using namespace rts::rendered_battle;
	const TestOptions savedOptions = ProcessTestOptions();
	const BenchmarkProfile profiles[] = {
		BENCHMARK_PROFILE_LEGACY_512,
		BENCHMARK_PROFILE_COMBINED_ARMS_256, BENCHMARK_PROFILE_COMBINED_ARMS_512,
		BENCHMARK_PROFILE_MECHANIZED_256, BENCHMARK_PROFILE_MECHANIZED_512,
		BENCHMARK_PROFILE_INFANTRY_LINE_256, BENCHMARK_PROFILE_INFANTRY_LINE_512
	};
	const Int profileUnits[] = { 64, 32, 64, 32, 64, 32, 64 };
	const char *expectedNames[3][4] = {
		{ "AmericaTankCrusader", "AmericaVehicleHumvee", "AmericaInfantryRanger", "AmericaInfantryMissileDefender" },
		{ "ChinaTankBattleMaster", "ChinaTankGattling", "ChinaInfantryRedguard", "ChinaInfantryTankHunter" },
		{ "GLATankScorpion", "GLAVehicleTechnical", "GLAInfantryRebel", "GLAInfantryTunnelDefender" }
	};
	for (UnsignedInt profileIndex = 0; profileIndex < ARRAY_SIZE(profiles); ++profileIndex)
	{
		ProcessTestOptions().benchmarkProfile = profiles[profileIndex];
		const Int units = profileUnits[profileIndex];
		for (Int slot = 0; slot < 8; ++slot)
		{
			const Int faction = slot % 4 == 3 ? 0 : slot % 4;
			for (Int unit = 0; unit < units; ++unit)
			{
				// Expected literal roster order is independent of the production selector.
				const Int type = profileIndex == 0 || profileIndex == 2 ?
					(unit < 32 ? unit % 4 : 2 + unit % 2) :
					(profileIndex == 1 ? (unit < 4 ? 0 : unit < 8 ? 1 : unit < 20 ? 2 : 3) :
					(profileIndex < 5 ? (unit < units / 2 ? 0 : 1) : (unit < units / 2 ? 2 : 3)));
				const char *actual = GetRenderedBattleDiagnosticObjectName(slot, unit, TRUE);
				CHECK(actual != nullptr);
				if (actual) CHECK(strcmp(actual, expectedNames[faction][type]) == 0);
			}
			// Diagnostic FALSE keeps its original four-template cycle in every profile.
			for (Int diagnosticUnit = 0; diagnosticUnit < 32; ++diagnosticUnit)
			{
				const char *actual = GetRenderedBattleDiagnosticObjectName(slot, diagnosticUnit, FALSE);
				CHECK(actual != nullptr);
				if (actual) CHECK(strcmp(actual, expectedNames[faction][diagnosticUnit % 4]) == 0);
			}
			CHECK(GetRenderedBattleDiagnosticObjectName(slot, -1, TRUE) == nullptr);
			CHECK(GetRenderedBattleDiagnosticObjectName(slot, units, TRUE) == nullptr);
			CHECK(GetRenderedBattleDiagnosticObjectName(slot, 64, TRUE) == nullptr);
			CHECK(GetRenderedBattleDiagnosticObjectName(slot, 32, FALSE) == nullptr);
		}
		CHECK(GetRenderedBattleDiagnosticObjectName(-1, 0, TRUE) == nullptr);
		CHECK(GetRenderedBattleDiagnosticObjectName(8, 0, TRUE) == nullptr);
		CHECK(GetRenderedBattleDiagnosticObjectName(-1, 0, FALSE) == nullptr);
		CHECK(GetRenderedBattleDiagnosticObjectName(8, 0, FALSE) == nullptr);
	}
	ProcessTestOptions() = savedOptions;
}

static void TestSkirmishAITestRunnerContract()
{
	TestRenderedBattleProfileObjectNames();
	TestRenderedBattleDiagnosticSearch();
	TestRenderedBattleDiagnosticLocalPlacement();

	// Dense benchmark uses the same original 32 mixed units plus 32 infantry.
	// Pure bounds/geometry tests do not qualify live terrain or actual FPS.
	const char *benchmarkArgs[] = { "game", "-win", "-runRenderedBattleBenchmark", "1729" };
	const char *benchmarkReason = nullptr;
	CHECK(ValidateRenderedBattleDiagnosticArguments(4, benchmarkArgs, TRUE, &benchmarkReason));
	CHECK(!ValidateRenderedBattleDiagnosticArguments(4, benchmarkArgs, FALSE, &benchmarkReason));
	CHECK(strcmp(benchmarkReason, "unsupported_title") == 0);
	const char *benchmarkInvalid[] = { "game", "-runRenderedBattleBenchmark", "0" };
	CHECK(!ValidateRenderedBattleDiagnosticArguments(3, benchmarkInvalid, TRUE, &benchmarkReason));
	const char *benchmarkMixed[] = { "game", "-runRenderedBattleBenchmark", "1729",
		"-runRenderedBattleDiagnostic", "1730" };
	CHECK(!ValidateRenderedBattleDiagnosticArguments(5, benchmarkMixed, TRUE, &benchmarkReason));
	CHECK(strcmp(benchmarkReason, "duplicate_option") == 0);
	const char *benchmarkConflicts[] = { "-noFPSLimit", "-headless", "-replay", "-noshaders", "-particleEdit" };
	for (UnsignedInt index = 0; index < ARRAY_SIZE(benchmarkConflicts); ++index)
	{
		const char *before[] = { "game", benchmarkConflicts[index], "-runRenderedBattleBenchmark", "1729" };
		const char *after[] = { "game", "-runRenderedBattleBenchmark", "1729", benchmarkConflicts[index] };
		CHECK(!ValidateRenderedBattleDiagnosticArguments(4, before, TRUE, &benchmarkReason));
		CHECK(!ValidateRenderedBattleDiagnosticArguments(4, after, TRUE, &benchmarkReason));
	}
	SkirmishAITestPlan benchmarkPlan;
	BuildSkirmishAITestPlan(1729, SKIRMISH_AI_TEST_SCENARIO_RENDERED_BATTLE_BENCHMARK, &benchmarkPlan);
	CHECK(strcmp(benchmarkPlan.mapName, "Maps\\Fortress Avalanche\\Fortress Avalanche.map") == 0);
	for (Int slot = 0; slot < 8; ++slot)
	{
		CHECK(benchmarkPlan.slots[slot].teamNumber == (slot < 4 ? 0 : 1));
		for (Int unit = 0; unit < 64; ++unit)
		{
			Coord3D dense, mirrored;
			CHECK(GetRenderedBattleDiagnosticOffset(slot, unit, &dense, TRUE));
			CHECK(GetRenderedBattleDiagnosticOffset((slot + 4) % 8, unit, &mirrored, TRUE));
			CHECK(dense.x == -mirrored.x && dense.y == mirrored.y);
			CHECK(dense.x >= -459.0f && dense.x <= 459.0f && dense.y >= -390.0f && dense.y <= 416.0f);
			if (unit < 32)
			{
				Coord3D original;
				CHECK(GetRenderedBattleDiagnosticOffset(slot, unit, &original));
				CHECK(original.x == (slot < 4 ? -1.0f : 1.0f) * (95.0f + (unit % 8) * 44.0f));
				CHECK(original.y == ((slot % 4) - 1.5f) * 200.0f + (unit / 8 - 1.5f) * 44.0f);
				CHECK(strcmp(GetRenderedBattleDiagnosticObjectName(slot, unit),
					GetRenderedBattleDiagnosticObjectName(slot, unit, TRUE)) == 0);
			}
			else CHECK(strcmp(GetRenderedBattleDiagnosticObjectName(slot, unit, TRUE),
				GetRenderedBattleDiagnosticObjectName(slot, 2 + unit % 2)) == 0);
			// Exhaust every nominal pair with conservative raw21 vehicle and
			// raw10 infantry radii, including all adjacent player-band pairs.
			const Real radius = unit < 32 && unit % 4 < 2 ? 21.0f : 10.0f;
			for (Int earlierSlot = 0; earlierSlot <= slot; ++earlierSlot)
				for (Int earlierUnit = 0; earlierUnit < 64; ++earlierUnit)
				{
					if (earlierSlot == slot && earlierUnit >= unit) break;
					Coord3D earlier;
					CHECK(GetRenderedBattleDiagnosticOffset(earlierSlot, earlierUnit, &earlier, TRUE));
					const Real earlierRadius = earlierUnit < 32 && earlierUnit % 4 < 2 ? 21.0f : 10.0f;
					CHECK(AreRenderedBattleDiagnosticPositionsSeparated(dense, radius, earlier, earlierRadius));
				}
		}
	}
	Coord3D unchanged = { 1.0f, 2.0f, 3.0f };
	CHECK(GetRenderedBattleDiagnosticObjectName(0, 64, TRUE) == nullptr);
	CHECK(!GetRenderedBattleDiagnosticOffset(0, 64, &unchanged, TRUE));
	CHECK(unchanged.x == 1.0f && unchanged.y == 2.0f && unchanged.z == 3.0f);
	CHECK(ValidateRenderedBattleBenchmarkNominalGeometry(21.0f, 10.0f));
	CHECK(!ValidateRenderedBattleBenchmarkNominalGeometry(21.001f, 10.0f));
	CHECK(!ValidateRenderedBattleBenchmarkNominalGeometry(21.0f, 21.001f));
	CHECK(!ValidateRenderedBattleBenchmarkNominalGeometry(21.0f, 13.0f)); // mixed34->37 exceeds sqrt1352
	CHECK(!ValidateRenderedBattleBenchmarkNominalGeometry(0.0f, 10.0f));
	CHECK(!ValidateRenderedBattleBenchmarkNominalGeometry(21.0f, 0.0f));

	// Reproduce the observed candidate55 trap: the extra infantry's only
	// live-valid trial conflicts with the earlier vehicle nominal position.
	// MRV reserves that infantry first and revises the unconstrained vehicle.
	Coord3D domainPositions[512 * 9] = {};
	Real domainRadii[512] = {};
	UnsignedInt domainMasks[512] = {};
	Int chosen[512], repeated[512];
	for (Int index = 0; index < 512; ++index) chosen[index] = repeated[index] = -7;
	domainPositions[0].x = 2580.5f; domainPositions[0].y = 434.0f;
	domainPositions[1].x = 2602.5f; domainPositions[1].y = 456.0f;
	domainPositions[9 + 8].x = 2576.5f; domainPositions[9 + 8].y = 430.0f;
	domainRadii[0] = 15.811f; domainRadii[1] = 10.0f;
	domainMasks[0] = 3u; domainMasks[1] = 1u << 8;
	CHECK(!AreRenderedBattleDiagnosticPositionsSeparated(domainPositions[0], domainRadii[0],
		domainPositions[17], domainRadii[1]));
	RenderedBattleBenchmarkPlacementStats placementStats, repeatedStats;
	CHECK(SolveRenderedBattleBenchmarkPlacement(2, domainPositions, domainRadii, domainMasks,
		1000, chosen, &placementStats) == RB_BENCHMARK_PLACEMENT_SOLVED);
	CHECK(chosen[0] == 1 && chosen[1] == 8 && chosen[2] == -7 && placementStats.maxAssigned == 2);
	CHECK(SolveRenderedBattleBenchmarkPlacement(2, domainPositions, domainRadii, domainMasks,
		1000, repeated, &repeatedStats) == RB_BENCHMARK_PLACEMENT_SOLVED);
	CHECK(repeated[0] == chosen[0] && repeated[1] == chosen[1]);
	CHECK(memcmp(&placementStats, &repeatedStats, sizeof(placementStats)) == 0);
	CHECK(domainMasks[0] == 3u && domainMasks[1] == (1u << 8)); // caller domains immutable

	// A two-choice tie needs actual backtracking, not just constrained-first
	// reordering: choosing A0 forces B1, which removes both C positions.
	memset(domainPositions, 0, sizeof(domainPositions));
	domainPositions[1].x = 100.0f; domainPositions[10].x = 200.0f;
	domainPositions[18].x = 200.0f; domainPositions[19].x = 201.0f;
	for (Int index = 0; index < 3; ++index) { domainRadii[index] = 1.0f; domainMasks[index] = 3u; }
	CHECK(SolveRenderedBattleBenchmarkPlacement(3, domainPositions, domainRadii, domainMasks,
		1000, chosen, &placementStats) == RB_BENCHMARK_PLACEMENT_SOLVED);
	CHECK(chosen[0] == 1 && chosen[1] == 0 && chosen[2] == 0 && placementStats.backtracks > 0);

	for (Int index = 0; index < 512; ++index) chosen[index] = -7;
	domainMasks[0] = domainMasks[1] = 1u; // coincident singletons: proven unsatisfiable
	CHECK(SolveRenderedBattleBenchmarkPlacement(2, domainPositions, domainRadii, domainMasks,
		1000, chosen, &placementStats) == RB_BENCHMARK_PLACEMENT_UNSATISFIABLE);
	CHECK(placementStats.emptyDomains == 0 && placementStats.pairComparisons > 0);
	CHECK(chosen[0] == -7 && chosen[1] == -7);
	domainMasks[0] = 0;
	CHECK(SolveRenderedBattleBenchmarkPlacement(2, domainPositions, domainRadii, domainMasks,
		0, chosen, &placementStats) == RB_BENCHMARK_PLACEMENT_EMPTY_DOMAIN);
	CHECK(placementStats.emptyDomains == 1 && placementStats.operations == 0);
	domainMasks[1] = 0;
	CHECK(SolveRenderedBattleBenchmarkPlacement(2, domainPositions, domainRadii, domainMasks,
		0, chosen, &placementStats) == RB_BENCHMARK_PLACEMENT_EMPTY_DOMAIN);
	CHECK(placementStats.emptyDomains == 2 && chosen[0] == -7 && chosen[1] == -7);
	domainMasks[0] = domainMasks[1] = 1u;
	for (Int budget = 0; budget < 5; ++budget)
	{
		CHECK(SolveRenderedBattleBenchmarkPlacement(2, domainPositions, domainRadii, domainMasks,
			budget, chosen, &placementStats) == RB_BENCHMARK_PLACEMENT_BUDGET_EXHAUSTED);
		CHECK(placementStats.operations == budget && chosen[0] == -7 && chosen[1] == -7);
	}
	CHECK(SolveRenderedBattleBenchmarkPlacement(513, domainPositions, domainRadii, domainMasks,
		1000, chosen, &placementStats) == RB_BENCHMARK_PLACEMENT_INVALID);
	domainMasks[0] = 512u;
	CHECK(SolveRenderedBattleBenchmarkPlacement(2, domainPositions, domainRadii, domainMasks,
		1000, chosen, &placementStats) == RB_BENCHMARK_PLACEMENT_INVALID);
	domainMasks[0] = 1u; domainRadii[0] = 21.001f;
	CHECK(SolveRenderedBattleBenchmarkPlacement(2, domainPositions, domainRadii, domainMasks,
		1000, chosen, &placementStats) == RB_BENCHMARK_PLACEMENT_INVALID);
	CHECK(chosen[0] == -7 && chosen[1] == -7);
	CHECK(SolveRenderedBattleBenchmarkPlacement(2, nullptr, domainRadii, domainMasks,
		1000, chosen, &placementStats) == RB_BENCHMARK_PLACEMENT_INVALID);

	// AABB skip is permitted at exact radius-plus-three equality, while the
	// adjacent lower representable coordinate still requires the exact gate.
	memset(domainPositions, 0, sizeof(domainPositions));
	domainRadii[0] = domainRadii[1] = 21.0f;
	domainMasks[0] = domainMasks[1] = 1u;
	domainPositions[9].x = 45.0f;
	CHECK(SolveRenderedBattleBenchmarkPlacement(2, domainPositions, domainRadii, domainMasks,
		1000, chosen, &placementStats) == RB_BENCHMARK_PLACEMENT_SOLVED);
	CHECK(chosen[0] == 0 && chosen[1] == 0 && placementStats.pairComparisons == 0);
	CHECK(AreRenderedBattleDiagnosticPositionsSeparated(domainPositions[0], 21.0f, domainPositions[9], 21.0f));
	domainPositions[9].x = 45.0f - 0.00001f;
	chosen[0] = chosen[1] = -7;
	CHECK(SolveRenderedBattleBenchmarkPlacement(2, domainPositions, domainRadii, domainMasks,
		1000, chosen, &placementStats) == RB_BENCHMARK_PLACEMENT_UNSATISFIABLE);
	CHECK(placementStats.pairComparisons > 0 && chosen[0] == -7 && chosen[1] == -7);

	// All 512 actual canonical indices, with the conservative nominal gate.
	// A solver may plan in any order but must return the original roster order.
	for (Int index = 0; index < 512; ++index)
	{
		const Int slot = index / 64, unit = index % 64;
		domainRadii[index] = unit < 32 && unit % 4 < 2 ? 21.0f : 10.0f;
		domainMasks[index] = 1u;
		CHECK(GetRenderedBattleDiagnosticOffset(slot, unit, &domainPositions[index * 9], TRUE));
	}
	CHECK(SolveRenderedBattleBenchmarkPlacement(512, domainPositions, domainRadii, domainMasks,
		RENDERED_BATTLE_BENCHMARK_ARENA_SEARCH_OPERATIONS, chosen, &placementStats) == RB_BENCHMARK_PLACEMENT_SOLVED);
	CHECK(placementStats.maxAssigned == 512 && placementStats.assignments == 512 &&
		placementStats.pairComparisons >= 0 && placementStats.pairComparisons < 130816 &&
		placementStats.operations >= 130816 + 512 + 512 + 2 &&
		placementStats.operations < RENDERED_BATTLE_BENCHMARK_ARENA_SEARCH_OPERATIONS);
	for (Int index = 0; index < 512; ++index)
	{
		CHECK(chosen[index] == 0);
		for (Int earlier = 0; earlier < index; ++earlier)
			CHECK(AreRenderedBattleDiagnosticPositionsSeparated(domainPositions[index * 9 + chosen[index]], domainRadii[index],
				domainPositions[earlier * 9 + chosen[earlier]], domainRadii[earlier]));
	}

	// Full nine-position domains also retain every safe nominal position.
	for (Int index = 0; index < 512; ++index)
	{
		domainMasks[index] = 511u;
		for (Int trial = 0; trial < 9; ++trial)
		{
			Coord3D local;
			CHECK(GetRenderedBattleDiagnosticOffset(index / 64, index % 64, &domainPositions[index * 9 + trial], TRUE));
			CHECK(GetRenderedBattleDiagnosticLocalOffset(index / 64, trial, &local));
			domainPositions[index * 9 + trial].x += local.x;
			domainPositions[index * 9 + trial].y += local.y;
		}
	}
	CHECK(SolveRenderedBattleBenchmarkPlacement(512, domainPositions, domainRadii, domainMasks,
		RENDERED_BATTLE_BENCHMARK_ARENA_SEARCH_OPERATIONS, chosen, &placementStats) == RB_BENCHMARK_PLACEMENT_SOLVED);
	CHECK(placementStats.maxAssigned == 512 && placementStats.operations <= RENDERED_BATTLE_BENCHMARK_ARENA_SEARCH_OPERATIONS);
	for (Int index = 0; index < 512; ++index) CHECK(chosen[index] == 0);
	const Int completedOperations = placementStats.operations;
	for (Int index = 0; index < 512; ++index) chosen[index] = -7;
	CHECK(SolveRenderedBattleBenchmarkPlacement(512, domainPositions, domainRadii, domainMasks,
		completedOperations - 1, chosen, &placementStats) == RB_BENCHMARK_PLACEMENT_BUDGET_EXHAUSTED);
	CHECK(placementStats.operations == completedOperations - 1);
	for (Int index = 0; index < 512; ++index) CHECK(chosen[index] == -7);

	CHECK(RENDERED_BATTLE_BENCHMARK_TOTAL_SEARCH_OPERATIONS == 16000000 &&
		RENDERED_BATTLE_BENCHMARK_ARENA_SEARCH_OPERATIONS == 4000000);

	CHECK(GetRenderedBattleDiagnosticSearchCount(0.0f, 0.0f, 1006.0f, 920.0f, TRUE) == 130);
	CHECK(GetRenderedBattleDiagnosticSearchCount(0.0f, 0.0f, 1005.0f, 920.0f, TRUE) == 49);
	CHECK(GetRenderedBattleDiagnosticSearchCount(0.0f, 0.0f, 1006.0f, 919.0f, TRUE) == 49);
	Coord3D exact;
	CHECK(GetRenderedBattleDiagnosticSearchCenter(0.0f, 0.0f, 1006.0f, 920.0f, 129, &exact, TRUE));
	CHECK(exact.x == 503.0f && exact.y == 460.0f);
	for (Int grid = 0; grid < 81; ++grid)
	{
		Coord3D fit;
		CHECK(GetRenderedBattleDiagnosticSearchCenter(0.0f, 0.0f, 1006.0f, 920.0f, 49 + grid, &fit, TRUE));
		CHECK(fit.x == 503.0f && fit.y == 460.0f);
		for (Int slot = 0; slot < 8; ++slot)
			for (Int unit = 0; unit < 64; ++unit)
				for (Int trial = 0; trial < 9; ++trial)
				{
					Coord3D nominal, local;
					CHECK(GetRenderedBattleDiagnosticOffset(slot, unit, &nominal, TRUE));
					CHECK(GetRenderedBattleDiagnosticLocalOffset(slot, trial, &local));
					const Real x = fit.x + nominal.x + local.x, y = fit.y + nominal.y + local.y;
					CHECK(x - 22.0f >= 0.0f && x + 22.0f <= 1006.0f);
					CHECK(y - 22.0f >= 0.0f && y + 22.0f <= 920.0f);
				}
	}
	Int denseCandidates[8] = { 0 }, densePrefixes[8] = { 0 }, denseCount = 0;
	CHECK(RememberRenderedBattleDiagnosticArena(0, 511, denseCandidates, densePrefixes, &denseCount, TRUE));
	CHECK(!RememberRenderedBattleDiagnosticArena(1, 512, denseCandidates, densePrefixes, &denseCount, TRUE));
	CHECK(denseCount == 1 && densePrefixes[0] == 511);

	// The placement permutation reserves every original unit before extras,
	// while retaining canonical slot64 storage and exact original slot32 order.
	Bool denseSeen[512] = { FALSE };
	for (Int rank = 0; rank < 512; ++rank)
	{
		Int slot = -1, unit = -1;
		CHECK(GetRenderedBattleDiagnosticPlacementUnit(rank, TRUE, &slot, &unit));
		CHECK(slot >= 0 && slot < 8 && unit >= 0 && unit < 64);
		const Int canonical = slot * 64 + unit;
		CHECK(!denseSeen[canonical]);
		denseSeen[canonical] = TRUE;
		if (rank < 256)
		{
			CHECK(slot == rank / 32 && unit == rank % 32);
			Int legacySlot = -1, legacyUnit = -1;
			CHECK(GetRenderedBattleDiagnosticPlacementUnit(rank, FALSE, &legacySlot, &legacyUnit));
			CHECK(legacySlot == slot && legacyUnit == unit);
		}
		else CHECK(unit >= 32);
	}
	for (Int canonical = 0; canonical < 512; ++canonical) CHECK(denseSeen[canonical]);
	Int unchangedSlot = 9, unchangedUnit = 99;
	CHECK(!GetRenderedBattleDiagnosticPlacementUnit(-1, TRUE, &unchangedSlot, &unchangedUnit));
	CHECK(!GetRenderedBattleDiagnosticPlacementUnit(512, TRUE, &unchangedSlot, &unchangedUnit));
	CHECK(!GetRenderedBattleDiagnosticPlacementUnit(256, FALSE, &unchangedSlot, &unchangedUnit));
	CHECK(!GetRenderedBattleDiagnosticPlacementUnit(0, TRUE, nullptr, &unchangedUnit));
	CHECK(!GetRenderedBattleDiagnosticPlacementUnit(0, TRUE, &unchangedSlot, nullptr));
	CHECK(unchangedSlot == 9 && unchangedUnit == 99);
	// Failed live v1 collided at canonical index472 (slot7 unit24), then
	// slot7 unit25. Both now reserve positions before the first extra infantry.
	Int orderedSlot = -1, orderedUnit = -1;
	CHECK(GetRenderedBattleDiagnosticPlacementUnit(248, TRUE, &orderedSlot, &orderedUnit));
	CHECK(orderedSlot == 7 && orderedUnit == 24 && orderedSlot * 64 + orderedUnit == 472);
	CHECK(GetRenderedBattleDiagnosticPlacementUnit(249, TRUE, &orderedSlot, &orderedUnit));
	CHECK(orderedSlot == 7 && orderedUnit == 25);
	CHECK(GetRenderedBattleDiagnosticPlacementUnit(256, TRUE, &orderedSlot, &orderedUnit));
	CHECK(orderedSlot == 0 && orderedUnit == 32);
	// Production fast-mode guard covers all engine compile-policy combinations.
	for (Int fast = 0; fast < 2; ++fast)
		for (Int replay = 0; replay < 2; ++replay)
		{
			CHECK(IsRenderedBattleBenchmarkFastModeActive(fast != 0, replay != 0, TRUE) == (fast != 0));
			CHECK(IsRenderedBattleBenchmarkFastModeActive(fast != 0, replay != 0, FALSE) == (fast != 0 && replay != 0));
		}

#if RTS_ZEROHOUR
	CommandLineData denseCommand;
	CHECK(!denseCommand.isRenderedBattleBenchmark());
	CHECK(denseCommand.requestRenderedBattleDiagnostic(1729, TRUE));
	CHECK(denseCommand.isRenderedBattleBenchmark() && denseCommand.hasRenderedBattleDiagnosticRequest());
	CHECK(!denseCommand.requestRenderedBattleDiagnostic(1730));
	CHECK(denseCommand.isRenderedBattleBenchmark() && denseCommand.getRenderedBattleDiagnosticSeed() == 1729);
#endif

	char report[8] = "";
	UnsignedInt reportUsed = 0;
	CHECK(AppendRenderedBattleDiagnosticReportRecord(report, sizeof(report), &reportUsed, "abc\n", 4));
	CHECK(reportUsed == 4 && strcmp(report, "abc\n") == 0);
	CHECK(!AppendRenderedBattleDiagnosticReportRecord(report, sizeof(report), &reportUsed, "defg", 4));
	CHECK(reportUsed == 4 && strcmp(report, "abc\n") == 0);
	CHECK(AppendRenderedBattleDiagnosticReportRecord(report, sizeof(report), &reportUsed, "def", 3));
	CHECK(reportUsed == 7 && report[7] == '\0' && strcmp(report, "abc\ndef") == 0);
	CHECK(!AppendRenderedBattleDiagnosticReportRecord(report, sizeof(report), &reportUsed, "x", 1));
	CHECK(!AppendRenderedBattleDiagnosticReportRecord(nullptr, sizeof(report), &reportUsed, "x", 1));
	CHECK(!AppendRenderedBattleDiagnosticReportRecord(report, sizeof(report), nullptr, "x", 1));
	CHECK(!AppendRenderedBattleDiagnosticReportRecord(report, sizeof(report), &reportUsed, nullptr, 1));
	CHECK(!AppendRenderedBattleDiagnosticReportRecord(report, 0, &reportUsed, "x", 1));
	CHECK(reportUsed == 7 && strcmp(report, "abc\ndef") == 0);
	// Explicit rendered combat diagnostic is default-off and not an AI/replay gate.
	CommandLineData diagnostic;
	CHECK(!diagnostic.hasRenderedBattleDiagnosticRequest());
	CHECK(diagnostic.getRenderedBattleDiagnosticSeed() == 0);
	CHECK(!diagnostic.requestRenderedBattleDiagnostic(0));
	CHECK(!diagnostic.requestRenderedBattleDiagnostic(-1));
	CHECK(!diagnostic.hasRenderedBattleDiagnosticRequest());
	CHECK(diagnostic.requestRenderedBattleDiagnostic(1729));
	CommandLineData diagnosticCopy = diagnostic;
	CHECK(diagnosticCopy.hasRenderedBattleDiagnosticRequest());
	CHECK(diagnosticCopy.getRenderedBattleDiagnosticSeed() == 1729);
	CHECK(!diagnostic.requestRenderedBattleDiagnostic(1730));
	CHECK(!diagnostic.requestSkirmishAITest(1730));
	CHECK(!diagnostic.requestSkirmishAITest4v2(1730));
	CHECK(!diagnostic.requestSkirmishAITestPractical1v7(1730));
	CHECK(!diagnostic.requestSkirmishAIRecoveryTest(1730, 0, 0));
#if defined(_WIN64)
	CHECK(!diagnostic.requestSkirmishAITestHardAI2v6(1730));
#endif
	CommandLineData practicalDiagnosticConflict;
	CHECK(practicalDiagnosticConflict.requestSkirmishAITestPractical1v7(1729));
	CHECK(!practicalDiagnosticConflict.requestRenderedBattleDiagnostic(1729));
	const char *reason = nullptr;
	const char *good[] = { "game", "-win", "-nologo", "-runRenderedBattleDiagnostic", "1729",
		"-simulationMode", "parallel", "-workerPolicy", "auto" };
	CHECK(ValidateRenderedBattleDiagnosticArguments(9, good, TRUE, &reason));
	const char *badSeed[] = { "game", "-runRenderedBattleDiagnostic", "bad" };
	const char *noSeed[] = { "game", "-runRenderedBattleDiagnostic" };
	CHECK(!ValidateRenderedBattleDiagnosticArguments(3, badSeed, TRUE, &reason));
	CHECK(!ValidateRenderedBattleDiagnosticArguments(2, noSeed, TRUE, &reason));
	const char *conflicting[] = { "-headless", "-noFPSLimit", "-replay", "-loadsave",
		"-runSkirmishAITestPractical1v7", "-runSkirmishAIRecoveryTest",
		"-runStage5PerformanceFixture" };
	for (UnsignedInt i = 0; i < sizeof(conflicting) / sizeof(conflicting[0]); ++i)
	{
		const char *before[] = { "game", conflicting[i], "-runRenderedBattleDiagnostic", "1729" };
		const char *after[] = { "game", "-runRenderedBattleDiagnostic", "1729", conflicting[i] };
		CHECK(!ValidateRenderedBattleDiagnosticArguments(4, before, TRUE, &reason));
		CHECK(!ValidateRenderedBattleDiagnosticArguments(4, after, TRUE, &reason));
	}
	SkirmishAITestPlan diagnosticPlan;
	BuildSkirmishAITestPlan(1729, SKIRMISH_AI_TEST_SCENARIO_RENDERED_BATTLE_DIAGNOSTIC, &diagnosticPlan);
	// Eight real stock starts are metadata evidence, not a live placement pass.
	CHECK(strcmp(diagnosticPlan.mapName, "Maps\\Fortress Avalanche\\Fortress Avalanche.map") == 0);
	SkirmishAITestPlan ordinaryDiagnosticControl;
	BuildSkirmishAITestPlan(1729, SKIRMISH_AI_TEST_SCENARIO_PRACTICAL_1V7, &ordinaryDiagnosticControl);
	CHECK(strcmp(ordinaryDiagnosticControl.mapName, "Maps\\Twilight Flame\\Twilight Flame.map") == 0);
	CHECK(diagnosticPlan.slots[0].state == SLOT_PLAYER && diagnosticPlan.slots[0].isController);
	for (Int slot = 0; slot < SKIRMISH_AI_TEST_SLOT_COUNT; ++slot)
	{
		CHECK(diagnosticPlan.slots[slot].teamNumber == (slot < 4 ? 0 : 1));
		CHECK(diagnosticPlan.slots[slot].startPosition == slot);
		if (slot) CHECK(diagnosticPlan.slots[slot].state == SLOT_BRUTAL_AI);
		CHECK(strcmp(GetRenderedBattleDiagnosticFactionName(slot),
			GetRenderedBattleDiagnosticFactionName((slot + 4) % 8)) == 0);
		for (Int unit = 0; unit < RENDERED_BATTLE_DIAGNOSTIC_UNITS_PER_PLAYER; ++unit)
		{
			CHECK(GetRenderedBattleDiagnosticObjectName(slot, unit) != nullptr);
			Coord3D position, mirror;
			CHECK(GetRenderedBattleDiagnosticOffset(slot, unit, &position));
			CHECK(GetRenderedBattleDiagnosticOffset((slot + 4) % 8, unit, &mirror));
			CHECK(position.x == -mirror.x && position.y == mirror.y);
			// Match the live diagnostic's envelope without claiming map validity.
			CHECK(position.z == 0.0f);
			CHECK(slot < 4 ? (position.x >= -403.0f && position.x <= -95.0f) :
				(position.x >= 95.0f && position.x <= 403.0f));
			CHECK(position.y >= -366.0f && position.y <= 366.0f);
			if (slot == 0 && unit == 0) CHECK(position.x == -95.0f && position.y == -366.0f);
			if (slot == 7 && unit == 31) CHECK(position.x == 403.0f && position.y == 366.0f);
		}
	}
	CHECK(GetRenderedBattleDiagnosticFactionName(8) == nullptr);
	CHECK(GetRenderedBattleDiagnosticObjectName(0, 32) == nullptr);
	// Exercise both mirrored fronts and all eight repetitions of each stock type.
	for (Int unit = 0; unit < RENDERED_BATTLE_DIAGNOSTIC_UNITS_PER_PLAYER; ++unit)
	{
		if (unit % 4 == 1)
		{
			CHECK(strcmp(GetRenderedBattleDiagnosticObjectName(1, unit), "ChinaTankGattling") == 0);
			CHECK(strcmp(GetRenderedBattleDiagnosticObjectName(5, unit), "ChinaTankGattling") == 0);
		}
		if (unit % 4 == 3)
		{
			CHECK(strcmp(GetRenderedBattleDiagnosticObjectName(2, unit), "GLAInfantryTunnelDefender") == 0);
			CHECK(strcmp(GetRenderedBattleDiagnosticObjectName(6, unit), "GLAInfantryTunnelDefender") == 0);
		}
	}
	SkirmishAITestLoadedState diagnosticLoaded = {
		diagnosticPlan.mapName, diagnosticPlan.mapName, diagnosticPlan.mapName, 0x1234u, 65536u, 1729 };
	CHECK(IsExpectedSkirmishAITestLoadedState(diagnosticPlan, 0x1234u, 65536u, &diagnosticLoaded));
	diagnosticLoaded.seed = 1730;
	CHECK(!IsExpectedSkirmishAITestLoadedState(diagnosticPlan, 0x1234u, 65536u, &diagnosticLoaded));

#if defined(_WIN64)
	TestPerformanceReceiptOwnerLifecycle();
#endif
	TestSkirmishAITestReceiptContract();
#if defined(_WIN32)
	TestSkirmishAITestReplayRetentionCommitPolicy();
#endif
	TestSkirmishAITestHardAI2v6Contract();
	CHECK(!rts::ShouldUseLiveSimulationPhaseGraph(false, false, 0, 3));
	CHECK(rts::ShouldUseLiveSimulationPhaseGraph(true, false, 0, 3));
	CHECK(!rts::ShouldUseLiveSimulationPhaseGraph(true, true, 2, 3));
	CHECK(rts::ShouldUseLiveSimulationPhaseGraph(true, true, 3, 3));
	CHECK(rts::IsLiveSimulationPhaseReleaseWorkerCount(1));
	CHECK(rts::IsLiveSimulationPhaseReleaseWorkerCount(2));
	CHECK(rts::IsLiveSimulationPhaseReleaseWorkerCount(4));
	CHECK(rts::IsLiveSimulationPhaseReleaseWorkerCount(8));
	CHECK(rts::IsLiveSimulationPhaseReleaseWorkerCount(16));
	CHECK(!rts::IsLiveSimulationPhaseReleaseWorkerCount(3));
	rts::LiveSimulationPhaseRuntimeMetrics phaseMetrics;
	phaseMetrics.attemptedFrames = 2;
	phaseMetrics.completedFrames = 2;
	phaseMetrics.stableSequenceFrames = 2;
	phaseMetrics.committedPhases = 10;
	phaseMetrics.lastFrame = 2;
	phaseMetrics.lastGeneration = 2;
	phaseMetrics.lastCommittedPhaseCount = 5;
	phaseMetrics.lastSequenceSignature = 12345;
	UnsignedInt performancePhaseOrdinal;
	for (performancePhaseOrdinal = 0;
		performancePhaseOrdinal < rts::LIVE_SIMULATION_PHASE_COUNT - 1;
		++performancePhaseOrdinal)
	{
		phaseMetrics.ownerPhaseTotalNanoseconds[performancePhaseOrdinal] = 20;
		phaseMetrics.ownerPhaseMaximumNanoseconds[performancePhaseOrdinal] = 10;
		phaseMetrics.ownerPhaseSampleCount[performancePhaseOrdinal] = 2;
	}
	phaseMetrics.frameSimulationTotalNanoseconds = 100;
	phaseMetrics.frameSimulationSampleCount = 2;
	phaseMetrics.serialIslandTotalNanoseconds = 40;
	phaseMetrics.serialIslandSampleCount = 2;
	CHECK(rts::HasStableLiveSimulationPhaseEvidence(phaseMetrics));
	CHECK(rts::LIVE_SIMULATION_PHASE_PERFORMANCE_SCHEMA_VERSION == 1);
	CHECK(phaseMetrics.serialIslandTotalNanoseconds <=
		phaseMetrics.frameSimulationTotalNanoseconds &&
		phaseMetrics.frameSimulationSampleCount ==
			phaseMetrics.serialIslandSampleCount &&
		phaseMetrics.ownerPhaseSampleCount[0] ==
			phaseMetrics.frameSimulationSampleCount &&
		phaseMetrics.ownerPhaseSampleCount[4] ==
			phaseMetrics.frameSimulationSampleCount);
	phaseMetrics.sequenceViolationFrames = 1;
	CHECK(!rts::HasStableLiveSimulationPhaseEvidence(phaseMetrics));

	DirectPathRuntimeMetrics baseline;
	DirectPathRuntimeMetrics current;
	DirectPathRuntimeMetrics frozen;
	memset(&baseline, 0, sizeof(baseline));
	memset(&current, 0, sizeof(current));
	memset(&frozen, 0, sizeof(frozen));
	baseline.resetEpoch = 20;
	current.resetEpoch = 20;
	current.eligibleRequests = 88;
	current.workerExecutedJobs = 88;
	current.authoritativeCommits = 88;
	current.authoritativeMultiWorkerCommits = 88;
	Bool hasFrozenActivity = FALSE;
	Bool awaitingInitialReset = TRUE;
	AccumulateSkirmishAITestDirectPathMetrics(&baseline, current, &frozen,
		&hasFrozenActivity, &awaitingInitialReset);
	CHECK(awaitingInitialReset && !hasFrozenActivity &&
		frozen.workerExecutedJobs == 0 && frozen.authoritativeCommits == 0 &&
		frozen.authoritativeMultiWorkerCommits == 0);
	memset(&current, 0, sizeof(current));
	current.resetEpoch = 21;
	current.eligibleRequests = 7;
	current.submittedJobs = 6;
	current.executedJobs = 6;
	current.workerExecutedJobs = 4;
	current.authoritativeCommits = 3;
	current.authoritativeMultiWorkerCommits = 2;
	current.timeoutCancellations = 1;
	current.peakActiveWorkers = 1;
	current.minimumCallbackCount = 9;
	current.maximumCallbackCount = 27;
	AccumulateSkirmishAITestDirectPathMetrics(&baseline, current, &frozen,
		&hasFrozenActivity, &awaitingInitialReset);
	CHECK(!awaitingInitialReset && hasFrozenActivity &&
		frozen.workerExecutedJobs == 4 &&
		frozen.authoritativeCommits == 3 &&
		frozen.authoritativeMultiWorkerCommits == 2 &&
		frozen.timeoutCancellations == 1);
	memset(&current, 0, sizeof(current));
	current.resetEpoch = 22;
	AccumulateSkirmishAITestDirectPathMetrics(&baseline, current, &frozen,
		&hasFrozenActivity, &awaitingInitialReset);
	CHECK(frozen.workerExecutedJobs == 4 && frozen.authoritativeCommits == 3 &&
		frozen.authoritativeMultiWorkerCommits == 2 &&
		frozen.timeoutCancellations == 1 &&
		frozen.minimumCallbackCount == 9 && frozen.maximumCallbackCount == 27);
	baseline = current;
	memset(&frozen, 0, sizeof(frozen));
	hasFrozenActivity = FALSE;
	awaitingInitialReset = TRUE;
	current.resetEpoch = 23;
	AccumulateSkirmishAITestDirectPathMetrics(&baseline, current, &frozen,
		&hasFrozenActivity, &awaitingInitialReset);
	CHECK(!awaitingInitialReset && !hasFrozenActivity &&
		baseline.resetEpoch == 23 &&
		frozen.authoritativeCommits == 0 &&
		frozen.authoritativeMultiWorkerCommits == 0 &&
		frozen.timeoutCancellations == 0);

	OrdinaryPathRuntimeMetrics ordinaryBaseline;
	OrdinaryPathRuntimeMetrics ordinaryCurrent;
	OrdinaryPathRuntimeMetrics ordinaryFrozen;
	memset(&ordinaryBaseline, 0, sizeof(ordinaryBaseline));
	memset(&ordinaryCurrent, 0, sizeof(ordinaryCurrent));
	memset(&ordinaryFrozen, 0, sizeof(ordinaryFrozen));
	ordinaryBaseline.resetEpoch = 30;
	ordinaryCurrent.resetEpoch = 30;
	ordinaryCurrent.workerExecutedRangeJobs = 91;
	ordinaryCurrent.authoritativeCommits = 90;
	Bool ordinaryAwaitingInitialReset = TRUE;
	AccumulateSkirmishAITestOrdinaryPathMetrics(&ordinaryBaseline,
		ordinaryCurrent, &ordinaryFrozen, &ordinaryAwaitingInitialReset);
	CHECK(ordinaryAwaitingInitialReset &&
		ordinaryFrozen.workerExecutedRangeJobs == 0 &&
		ordinaryFrozen.authoritativeCommits == 0);
	memset(&ordinaryCurrent, 0, sizeof(ordinaryCurrent));
	ordinaryCurrent.resetEpoch = 31;
	ordinaryCurrent.eligibleRequests = 8;
	ordinaryCurrent.submittedRequests = 6;
	ordinaryCurrent.submittedRangeJobs = 4;
	ordinaryCurrent.workerExecutedRequests = 6;
	ordinaryCurrent.workerExecutedRangeJobs = 4;
	ordinaryCurrent.physicalWorkerMask = 5;
	ordinaryCurrent.distinctPhysicalWorkers = 65;
	ordinaryCurrent.physicalWorkerMaskComplete = FALSE;
	ordinaryCurrent.authoritativeCommits = 3;
	ordinaryCurrent.authoritativeMultiWorkerCommits = 2;
	ordinaryCurrent.peakActiveWorkers = 2;
	ordinaryCurrent.maximumBatchRequests = 6;
	ordinaryCurrent.maximumRangeCount = 4;
	ordinaryCurrent.maximumGrainSize = 2;
	AccumulateSkirmishAITestOrdinaryPathMetrics(&ordinaryBaseline,
		ordinaryCurrent, &ordinaryFrozen, &ordinaryAwaitingInitialReset);
	CHECK(!ordinaryAwaitingInitialReset &&
		ordinaryFrozen.workerExecutedRangeJobs == 4 &&
		ordinaryFrozen.physicalWorkerMask == 5 &&
		ordinaryFrozen.distinctPhysicalWorkers == 65 &&
		!ordinaryFrozen.physicalWorkerMaskComplete &&
		ordinaryFrozen.authoritativeCommits == 3 &&
		ordinaryFrozen.authoritativeMultiWorkerCommits == 2);
	memset(&ordinaryCurrent, 0, sizeof(ordinaryCurrent));
	ordinaryCurrent.resetEpoch = 32;
	AccumulateSkirmishAITestOrdinaryPathMetrics(&ordinaryBaseline,
		ordinaryCurrent, &ordinaryFrozen, &ordinaryAwaitingInitialReset);
	CHECK(ordinaryFrozen.workerExecutedRangeJobs == 4 &&
		ordinaryFrozen.physicalWorkerMask == 5 &&
		ordinaryFrozen.authoritativeCommits == 3 &&
		ordinaryFrozen.maximumBatchRequests == 6);
	ordinaryBaseline = ordinaryCurrent;
	memset(&ordinaryFrozen, 0, sizeof(ordinaryFrozen));
	ordinaryAwaitingInitialReset = TRUE;
	ordinaryCurrent.resetEpoch = 33;
	AccumulateSkirmishAITestOrdinaryPathMetrics(&ordinaryBaseline,
		ordinaryCurrent, &ordinaryFrozen, &ordinaryAwaitingInitialReset);
	CHECK(!ordinaryAwaitingInitialReset &&
		ordinaryFrozen.workerExecutedRangeJobs == 0 &&
		ordinaryFrozen.physicalWorkerMask == 0 &&
		ordinaryFrozen.authoritativeCommits == 0);

#if defined(_WIN64)
	rts::CollisionCandidateRuntimeMetrics collisionBaseline;
	rts::CollisionCandidateRuntimeMetrics collisionCurrent;
	rts::CollisionCandidateRuntimeMetrics collisionFrozen;
	collisionBaseline.resetEpoch = 50;
	collisionBaseline.authoritativeCommits = 90;
	collisionCurrent = collisionBaseline;
	Bool collisionAwaitingInitialReset = TRUE;
	AccumulateSkirmishAITestCollisionMetrics(&collisionBaseline,
		collisionCurrent, &collisionFrozen, &collisionAwaitingInitialReset);
	CHECK(collisionAwaitingInitialReset && collisionFrozen.authoritativeCommits == 0);
	collisionCurrent = rts::CollisionCandidateRuntimeMetrics();
	collisionCurrent.resetEpoch = 51;
	collisionCurrent.authoritativeCommits = 3;
	collisionCurrent.committedCandidates = 12;
	collisionCurrent.submittedJobs = 4;
	collisionCurrent.completedJobs = 4;
	collisionCurrent.physicalWorkerJobs = 3;
	collisionCurrent.ownerHelpedJobs = 1;
	collisionCurrent.physicalWorkerMask = 5;
	collisionCurrent.distinctPhysicalWorkers = 65;
	collisionCurrent.physicalWorkerMaskComplete = false;
	AccumulateSkirmishAITestCollisionMetrics(&collisionBaseline,
		collisionCurrent, &collisionFrozen, &collisionAwaitingInitialReset);
	CHECK(!collisionAwaitingInitialReset && collisionFrozen.authoritativeCommits == 3 &&
		collisionFrozen.committedCandidates == 12 &&
		collisionFrozen.physicalWorkerJobs == 3 &&
		collisionFrozen.ownerHelpedJobs == 1 &&
		collisionFrozen.physicalWorkerMask == 5 &&
		collisionFrozen.distinctPhysicalWorkers == 65 &&
		!collisionFrozen.physicalWorkerMaskComplete);
	collisionCurrent = rts::CollisionCandidateRuntimeMetrics();
	collisionCurrent.resetEpoch = 52;
	AccumulateSkirmishAITestCollisionMetrics(&collisionBaseline,
		collisionCurrent, &collisionFrozen, &collisionAwaitingInitialReset);
	CHECK(collisionFrozen.authoritativeCommits == 3 &&
		collisionFrozen.committedCandidates == 12 &&
		collisionFrozen.physicalWorkerJobs == 3 &&
		collisionFrozen.ownerHelpedJobs == 1 &&
		collisionFrozen.physicalWorkerMask == 5);
	collisionBaseline = collisionCurrent;
	collisionFrozen = rts::CollisionCandidateRuntimeMetrics();
	collisionAwaitingInitialReset = TRUE;
	collisionCurrent.resetEpoch = 53;
	AccumulateSkirmishAITestCollisionMetrics(&collisionBaseline,
		collisionCurrent, &collisionFrozen, &collisionAwaitingInitialReset);
	CHECK(!collisionAwaitingInitialReset && collisionFrozen.authoritativeCommits == 0);
	collisionCurrent.authoritativeCommits = 2;
	collisionCurrent.committedCandidates = 7;
	AccumulateSkirmishAITestCollisionMetrics(&collisionBaseline,
		collisionCurrent, &collisionFrozen, &collisionAwaitingInitialReset);
	CHECK(collisionFrozen.authoritativeCommits == 2 &&
		collisionFrozen.committedCandidates == 7);

	rts::PhysicsIntegrationRuntimeMetrics physicsBaseline;
	rts::PhysicsIntegrationRuntimeMetrics physicsCurrent;
	rts::PhysicsIntegrationRuntimeMetrics physicsFrozen;
	physicsBaseline.resetEpoch = 60;
	physicsBaseline.acceptedBatches = 80;
	physicsCurrent = physicsBaseline;
	Bool physicsAwaitingInitialReset = TRUE;
	AccumulateSkirmishAITestPhysicsMetrics(&physicsBaseline,
		physicsCurrent, &physicsFrozen, &physicsAwaitingInitialReset);
	CHECK(physicsAwaitingInitialReset && physicsFrozen.acceptedBatches == 0);
	physicsCurrent = rts::PhysicsIntegrationRuntimeMetrics();
	physicsCurrent.resetEpoch = 62; // New-game and scheduler resets may coalesce.
	physicsCurrent.acceptedBatches = 5;
	physicsCurrent.acceptedPrefixes = 96;
	physicsCurrent.acceptedSubmittedJobs = 4;
	physicsCurrent.acceptedCompletedJobs = 4;
	AccumulateSkirmishAITestPhysicsMetrics(&physicsBaseline,
		physicsCurrent, &physicsFrozen, &physicsAwaitingInitialReset);
	CHECK(!physicsAwaitingInitialReset && physicsFrozen.acceptedBatches == 5 &&
		physicsFrozen.acceptedPrefixes == 96);
	physicsCurrent = rts::PhysicsIntegrationRuntimeMetrics();
	physicsCurrent.resetEpoch = 63;
	AccumulateSkirmishAITestPhysicsMetrics(&physicsBaseline,
		physicsCurrent, &physicsFrozen, &physicsAwaitingInitialReset);
	CHECK(physicsFrozen.acceptedBatches == 5 && physicsFrozen.acceptedPrefixes == 96);
	physicsBaseline = physicsCurrent;
	physicsFrozen = rts::PhysicsIntegrationRuntimeMetrics();
	physicsAwaitingInitialReset = TRUE;
	physicsCurrent.resetEpoch = 64;
	AccumulateSkirmishAITestPhysicsMetrics(&physicsBaseline,
		physicsCurrent, &physicsFrozen, &physicsAwaitingInitialReset);
	CHECK(!physicsAwaitingInitialReset && physicsFrozen.acceptedBatches == 0);
	physicsCurrent.shadowBatches = 2;
	physicsCurrent.shadowPrefixes = 48;
	physicsCurrent.shadowRanges = 4;
	physicsCurrent.shadowSubmittedJobs = 4;
	physicsCurrent.shadowCompletedJobs = 4;
	physicsCurrent.shadowMatches = 2;
	AccumulateSkirmishAITestPhysicsMetrics(&physicsBaseline,
		physicsCurrent, &physicsFrozen, &physicsAwaitingInitialReset);
	CHECK(physicsFrozen.acceptedBatches == 0 && physicsFrozen.shadowBatches == 2 &&
		physicsFrozen.shadowPrefixes == 48 && physicsFrozen.shadowMatches == 2);

	rts::ImmutableSpatialRuntimeMetrics spatialBaseline;
	rts::ImmutableSpatialRuntimeMetrics spatialCurrent;
	rts::ImmutableSpatialRuntimeMetrics spatialFrozen;
#if defined(_WIN64)
	const Bool physicsBatchAttempted = FALSE;
	const Bool earlierNormalMoverIsSpatialConsumer = FALSE;
	const Bool followingAutoHealIsSpatialConsumer = TRUE;
	CHECK(!ShouldCaptureLiveImmutableSpatialArena(FALSE,
		earlierNormalMoverIsSpatialConsumer));
	CHECK(!physicsBatchAttempted && ShouldCaptureLiveImmutableSpatialArena(FALSE,
		followingAutoHealIsSpatialConsumer));
	CHECK(!ShouldCaptureLiveImmutableSpatialArena(TRUE, TRUE));
	CHECK(!ShouldCaptureLiveImmutableSpatialArena(FALSE, FALSE));
	unsigned char firstHealToken = 0;
	unsigned char secondHealToken = 0;
	Object *stableHealObjects[2] = {
		reinterpret_cast<Object *>(&firstHealToken),
		reinterpret_cast<Object *>(&secondHealToken)
	};
	StableHealCommitProbe stableHealProbe;
	CommitLiveImmutableSpatialObjectSequence(stableHealObjects, 2,
		&RecordStableHealCommit, &stableHealProbe);
	CHECK(stableHealProbe.count == 2 &&
		stableHealProbe.secondObservedAfterInvalidation &&
		stableHealProbe.objects[0] == stableHealObjects[0] &&
		stableHealProbe.objects[1] == stableHealObjects[1]);
#endif
	spatialBaseline.resetEpoch = 70;
	spatialBaseline.capturedArenas = 90;
	spatialCurrent = spatialBaseline;
	Bool spatialAwaitingInitialReset = TRUE;
	AccumulateSkirmishAITestImmutableSpatialMetrics(&spatialBaseline,
		spatialCurrent, &spatialFrozen, &spatialAwaitingInitialReset);
	CHECK(spatialAwaitingInitialReset && spatialFrozen.capturedArenas == 0 &&
		spatialFrozen.healing.authoritativeQueries == 0);
	spatialCurrent = rts::ImmutableSpatialRuntimeMetrics();
	spatialCurrent.resetEpoch = 71;
	spatialCurrent.capturedArenas = 4;
	spatialCurrent.successfulCollections = 4;
	spatialCurrent.successfulCollectionQueries = 20;
	spatialCurrent.successfulCollectionRanges = 8;
	spatialCurrent.multiRangeCollections = 4;
	spatialCurrent.collectionSubmittedJobs = 16;
	spatialCurrent.collectionCompletedJobs = 16;
	spatialCurrent.collectionPhysicalWorkerJobs = 16;
	spatialCurrent.collectionPhysicalWorkerMask = 3;
	spatialCurrent.maximumCollectionQueries = 5;
	spatialCurrent.maximumCollectionRanges = 2;
	spatialCurrent.maximumCollectionDistinctPhysicalWorkers = 2;
	spatialCurrent.healing.authoritativeQueries = 3;
	spatialCurrent.healing.authoritativeCandidates = 8;
	spatialCurrent.healing.submittedJobs = 6;
	spatialCurrent.healing.completedJobs = 6;
	spatialCurrent.healing.physicalWorkerJobs = 6;
	spatialCurrent.pointDefenseLaser.authoritativeQueries = 2;
	spatialCurrent.pointDefenseLaser.authoritativeCandidates = 5;
	AccumulateSkirmishAITestImmutableSpatialMetrics(&spatialBaseline,
		spatialCurrent, &spatialFrozen, &spatialAwaitingInitialReset);
	CHECK(!spatialAwaitingInitialReset && spatialFrozen.capturedArenas == 4 &&
		spatialFrozen.successfulCollections == 4 &&
		spatialFrozen.successfulCollectionQueries == 20 &&
		spatialFrozen.successfulCollectionRanges == 8 &&
		spatialFrozen.multiRangeCollections == 4 &&
		spatialFrozen.collectionSubmittedJobs == 16 &&
		spatialFrozen.collectionCompletedJobs == 16 &&
		spatialFrozen.collectionPhysicalWorkerJobs == 16 &&
		spatialFrozen.collectionOwnerHelpedJobs == 0 &&
		spatialFrozen.collectionPhysicalWorkerMask == 3 &&
		spatialFrozen.maximumCollectionQueries == 5 &&
		spatialFrozen.maximumCollectionRanges == 2 &&
		spatialFrozen.maximumCollectionDistinctPhysicalWorkers == 2 &&
		spatialFrozen.healing.authoritativeQueries == 3 &&
		spatialFrozen.healing.authoritativeCandidates == 8 &&
		spatialFrozen.healing.physicalWorkerJobs == 6 &&
		spatialFrozen.pointDefenseLaser.authoritativeQueries == 2 &&
		spatialFrozen.pointDefenseLaser.authoritativeCandidates == 5);
	spatialCurrent = rts::ImmutableSpatialRuntimeMetrics();
	spatialCurrent.resetEpoch = 72;
	AccumulateSkirmishAITestImmutableSpatialMetrics(&spatialBaseline,
		spatialCurrent, &spatialFrozen, &spatialAwaitingInitialReset);
	CHECK(spatialFrozen.capturedArenas == 4 &&
		spatialFrozen.successfulCollections == 4 &&
		spatialFrozen.maximumCollectionRanges == 2 &&
		spatialFrozen.collectionPhysicalWorkerMask == 3 &&
		spatialFrozen.maximumCollectionDistinctPhysicalWorkers == 2 &&
		spatialFrozen.healing.authoritativeQueries == 3 &&
		spatialFrozen.pointDefenseLaser.authoritativeQueries == 2);
	spatialBaseline = spatialCurrent;
	spatialFrozen = rts::ImmutableSpatialRuntimeMetrics();
	spatialAwaitingInitialReset = TRUE;
	spatialCurrent.resetEpoch = 73;
	AccumulateSkirmishAITestImmutableSpatialMetrics(&spatialBaseline,
		spatialCurrent, &spatialFrozen, &spatialAwaitingInitialReset);
	CHECK(!spatialAwaitingInitialReset && spatialFrozen.healing.shadowQueries == 0);
	spatialCurrent.healing.shadowQueries = 2;
	spatialCurrent.healing.shadowMatches = 2;
	spatialCurrent.pointDefenseLaser.shadowQueries = 3;
	spatialCurrent.pointDefenseLaser.shadowMatches = 3;
	AccumulateSkirmishAITestImmutableSpatialMetrics(&spatialBaseline,
		spatialCurrent, &spatialFrozen, &spatialAwaitingInitialReset);
	CHECK(spatialFrozen.healing.shadowQueries == 2 &&
		spatialFrozen.healing.shadowMatches == 2 &&
		spatialFrozen.pointDefenseLaser.shadowQueries == 3 &&
		spatialFrozen.pointDefenseLaser.shadowMatches == 3);
#endif
}

static void TestSkirmishAILegacySaveCandidateSelection()
{
	CHECK(IsSkirmishAILegacySaveBuilderLive(TRUE, FALSE, FALSE, FALSE));
	CHECK(!IsSkirmishAILegacySaveBuilderLive(TRUE, FALSE, FALSE, TRUE));
	CHECK(!IsSkirmishAILegacySaveBuilderLive(TRUE, TRUE, FALSE, FALSE));
	CHECK(!IsSkirmishAILegacySaveBuilderLive(TRUE, FALSE, TRUE, FALSE));
	CHECK(!IsSkirmishAILegacySaveBuilderLive(FALSE, FALSE, FALSE, FALSE));

	SkirmishAILegacySaveCandidateInput candidate;
	candidate.isComputer = TRUE;
	candidate.isSkirmishAI = TRUE;
	candidate.hasPlayerTemplate = TRUE;
	candidate.hasCompletedPrimaryCenter = TRUE;
	candidate.hasOtherStructure = TRUE;
	candidate.hasBuildInfo = TRUE;
	candidate.hasScoreKeeper = TRUE;
	candidate.compatibleBuilderCount = 1;
	candidate.centerCost = 2000;
	candidate.cash = 5000;
	candidate.reserveAdmitted = TRUE;
	Int selectedPlayerIndex = -1;
	Bool hasSelection = FALSE;
	SkirmishAILegacySaveCandidateInput ineligible = candidate;
	ineligible.hasOtherStructure = FALSE;
	CHECK(!ShouldSelectSkirmishAILegacySaveCandidate(
		hasSelection, selectedPlayerIndex, 1, ineligible));
	CHECK(ShouldSelectSkirmishAILegacySaveCandidate(
		hasSelection, selectedPlayerIndex, 7, candidate));
	selectedPlayerIndex = 7;
	hasSelection = TRUE;
	CHECK(ShouldSelectSkirmishAILegacySaveCandidate(
		hasSelection, selectedPlayerIndex, 3, candidate));
	selectedPlayerIndex = 3;
	CHECK(!ShouldSelectSkirmishAILegacySaveCandidate(
		hasSelection, selectedPlayerIndex, 5, candidate));
	ineligible = candidate;
	ineligible.reserveAdmitted = FALSE;
	CHECK(!ShouldSelectSkirmishAILegacySaveCandidate(
		hasSelection, selectedPlayerIndex, 2, ineligible));
	ineligible = candidate;
	ineligible.cash = 1999;
	CHECK(!ShouldSelectSkirmishAILegacySaveCandidate(
		hasSelection, selectedPlayerIndex, 1, ineligible));
	CHECK(selectedPlayerIndex == 3);
}

static void TestSkirmishAITestRunnerContractContinuation()
{
	Int i;
	const char *recoveryCaseNames[] = {
		"surviving_builder",
		"factory_only",
		"no_path_laststand",
		"repeated_cc",
		"obstructed",
		"low_cash",
		"gla_hole",
		"save_load",
		"disabled_factory",
		"infrastructure_collapse"
	};
	const Int expectedRecoveryCases[] = {
		SKIRMISH_AI_RECOVERY_SURVIVING_BUILDER,
		SKIRMISH_AI_RECOVERY_FACTORY_ONLY,
		SKIRMISH_AI_RECOVERY_NO_PATH_LASTSTAND,
		SKIRMISH_AI_RECOVERY_REPEATED_COMMAND_CENTER,
		SKIRMISH_AI_RECOVERY_OBSTRUCTED,
		SKIRMISH_AI_RECOVERY_LOW_CASH,
		SKIRMISH_AI_RECOVERY_GLA_HOLE,
		SKIRMISH_AI_RECOVERY_SAVE_LOAD,
		SKIRMISH_AI_RECOVERY_DISABLED_FACTORY,
		SKIRMISH_AI_RECOVERY_INFRASTRUCTURE_COLLAPSE
	};
	for (i = 0; i < SKIRMISH_AI_RECOVERY_FIXTURE_CASE_COUNT; ++i)
	{
		Int fixtureCase = -1;
		CHECK(TryParseSkirmishAIRecoveryFixtureCase(recoveryCaseNames[i], &fixtureCase));
		CHECK(fixtureCase == expectedRecoveryCases[i]);
		CHECK(strcmp(GetSkirmishAIRecoveryFixtureCaseName(fixtureCase), recoveryCaseNames[i]) == 0);
	}
	CHECK(strcmp(GetSkirmishAIRecoveryFixtureCaseName(-1), "invalid") == 0);
	CHECK(strcmp(GetSkirmishAIRecoveryFixtureCaseName(SKIRMISH_AI_RECOVERY_FIXTURE_CASE_COUNT), "invalid") == 0);

	const char *recoveryFactionNames[] = {
		"FactionAmerica",
		"FactionAmericaSuperWeaponGeneral",
		"FactionAmericaLaserGeneral",
		"FactionAmericaAirForceGeneral",
		"FactionChina",
		"FactionChinaTankGeneral",
		"FactionChinaInfantryGeneral",
		"FactionChinaNukeGeneral",
		"FactionGLA",
		"FactionGLAToxinGeneral",
		"FactionGLADemolitionGeneral",
		"FactionGLAStealthGeneral"
	};
	const Int expectedRecoveryFactions[] = {
		0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11
	};
	for (i = 0; i < 12; ++i)
	{
		Int faction = -1;
		CHECK(TryParseSkirmishAIRecoveryFaction(recoveryFactionNames[i], &faction));
		CHECK(faction == expectedRecoveryFactions[i]);
		CHECK(strcmp(GetSkirmishAIRecoveryFactionName(faction), recoveryFactionNames[i]) == 0);
		CHECK(strcmp(GetSkirmishAIRecoveryFactionTemplateName(faction), recoveryFactionNames[i]) == 0);
	}
	CHECK(strcmp(GetSkirmishAIRecoveryFactionName(-1), "invalid") == 0);
	CHECK(strcmp(GetSkirmishAIRecoveryFactionName(SKIRMISH_AI_RECOVERY_FACTION_COUNT), "invalid") == 0);
	CHECK(strcmp(GetSkirmishAIRecoveryFactionTemplateName(SKIRMISH_AI_RECOVERY_FACTION_COUNT), "invalid") == 0);

	const char *invalidRecoveryCases[] = {
		nullptr,
		"",
		"unknown_case",
		"surviving_builder ",
		" surviving_builder",
		"surviving_builderx"
	};
	for (i = 0; i < 6; ++i)
	{
		Int fixtureCase = 1731;
		CHECK(!TryParseSkirmishAIRecoveryFixtureCase(invalidRecoveryCases[i], &fixtureCase));
		CHECK(fixtureCase == 1731);
	}
	CHECK(!TryParseSkirmishAIRecoveryFixtureCase("surviving_builder", nullptr));

	const char *invalidRecoveryFactions[] = {
		nullptr,
		"",
		"FactionUnknown",
		"FactionAmerica ",
		" FactionAmerica",
		"FactionAmericaX",
		"FactionAmericaTankCommand",
		"FactionAmericaSpecialForces",
		"FactionAmericaAirForce",
		"FactionChinaRedArmy",
		"FactionChinaSpecialWeapons",
		"FactionChinaSecretPolice",
		"FactionGLATerrorCell",
		"FactionGLABiowarCommand",
		"FactionGLAWarlordCommand"
	};
	for (i = 0; i < (Int)(sizeof(invalidRecoveryFactions) / sizeof(invalidRecoveryFactions[0])); ++i)
	{
		Int faction = 1732;
		CHECK(!TryParseSkirmishAIRecoveryFaction(invalidRecoveryFactions[i], &faction));
		CHECK(faction == 1732);
	}
	CHECK(!TryParseSkirmishAIRecoveryFaction("FactionAmerica", nullptr));
	CHECK(!IsSupportedSkirmishAIRecoveryFixtureCombination(
		SKIRMISH_AI_RECOVERY_FACTORY_ONLY, SKIRMISH_AI_RECOVERY_FACTION_AMERICA));
	CHECK(!IsSupportedSkirmishAIRecoveryFixtureCombination(
		SKIRMISH_AI_RECOVERY_GLA_HOLE, SKIRMISH_AI_RECOVERY_FACTION_CHINA));
	CHECK(IsSupportedSkirmishAIRecoveryFixtureCombination(
		SKIRMISH_AI_RECOVERY_FACTORY_ONLY, SKIRMISH_AI_RECOVERY_FACTION_GLA));
	CHECK(IsSupportedSkirmishAIRecoveryFixtureCombination(
		SKIRMISH_AI_RECOVERY_DISABLED_FACTORY, SKIRMISH_AI_RECOVERY_FACTION_GLA));
	CHECK(!IsSupportedSkirmishAIRecoveryFixtureCombination(
		SKIRMISH_AI_RECOVERY_DISABLED_FACTORY, SKIRMISH_AI_RECOVERY_FACTION_CHINA));
	CHECK(IsSupportedSkirmishAIRecoveryFixtureCombination(
		SKIRMISH_AI_RECOVERY_SAVE_LOAD, SKIRMISH_AI_RECOVERY_FACTION_AMERICA));
	CHECK(!IsSupportedSkirmishAIRecoveryFixtureCombination(
		-1, SKIRMISH_AI_RECOVERY_FACTION_AMERICA));
	CHECK(!IsSupportedSkirmishAIRecoveryFixtureCombination(
		SKIRMISH_AI_RECOVERY_FIXTURE_CASE_COUNT, SKIRMISH_AI_RECOVERY_FACTION_AMERICA));
	CHECK(!IsSupportedSkirmishAIRecoveryFixtureCombination(
		SKIRMISH_AI_RECOVERY_FACTORY_ONLY, -1));
	CHECK(!IsSupportedSkirmishAIRecoveryFixtureCombination(
		SKIRMISH_AI_RECOVERY_FACTORY_ONLY, SKIRMISH_AI_RECOVERY_FACTION_COUNT));
	for (i = SKIRMISH_AI_RECOVERY_FACTION_AMERICA;
		i < SKIRMISH_AI_RECOVERY_FACTION_GLA; ++i)
	{
		CHECK(!IsSupportedSkirmishAIRecoveryFixtureCombination(
			SKIRMISH_AI_RECOVERY_FACTORY_ONLY, i));
		CHECK(!IsSupportedSkirmishAIRecoveryFixtureCombination(
			SKIRMISH_AI_RECOVERY_DISABLED_FACTORY, i));
		CHECK(!IsSupportedSkirmishAIRecoveryFixtureCombination(
			SKIRMISH_AI_RECOVERY_GLA_HOLE, i));
	}
	for (i = SKIRMISH_AI_RECOVERY_FACTION_GLA;
		i < SKIRMISH_AI_RECOVERY_FACTION_COUNT; ++i)
	{
		CHECK(IsSupportedSkirmishAIRecoveryFixtureCombination(
			SKIRMISH_AI_RECOVERY_FACTORY_ONLY, i));
		CHECK(IsSupportedSkirmishAIRecoveryFixtureCombination(
			SKIRMISH_AI_RECOVERY_DISABLED_FACTORY, i));
		CHECK(IsSupportedSkirmishAIRecoveryFixtureCombination(
			SKIRMISH_AI_RECOVERY_GLA_HOLE, i));
	}

	CommandLineData commandLineData;
	CHECK(!commandLineData.hasSkirmishAITestRequest());
	CHECK(commandLineData.getSkirmishAITestSeed() == 0);
	CHECK(!commandLineData.hasSkirmishAITest4v2Request());
	CHECK(commandLineData.getSkirmishAITest4v2Seed() == 0);
	CHECK(commandLineData.requestSkirmishAITest(1729));
	CHECK(commandLineData.hasSkirmishAITestRequest());
	CHECK(commandLineData.getSkirmishAITestSeed() == 1729);
	CHECK(!commandLineData.requestSkirmishAITest(1730));
	CHECK(!commandLineData.requestSkirmishAITest4v2(1730));
	CHECK(!commandLineData.requestSkirmishAITestPractical1v7(1730));
	CHECK(!commandLineData.requestSkirmishAIRecoveryTest(1730, 0, 0));

	CommandLineData commandLineData4v2;
	CHECK(commandLineData4v2.requestSkirmishAITest4v2(1730));
	CHECK(commandLineData4v2.hasSkirmishAITest4v2Request());
	CHECK(commandLineData4v2.getSkirmishAITest4v2Seed() == 1730);
	CHECK(!commandLineData4v2.requestSkirmishAITest4v2(1731));
	CHECK(!commandLineData4v2.requestSkirmishAITest(1731));
	CHECK(!commandLineData4v2.requestSkirmishAITestPractical1v7(1731));

	CommandLineData practicalCommandLineData;
	CHECK(!practicalCommandLineData.hasSkirmishAITestPractical1v7Request());
	CHECK(practicalCommandLineData.getSkirmishAITestPractical1v7Seed() == 0);
	CHECK(practicalCommandLineData.requestSkirmishAITestPractical1v7(1732));
	CHECK(practicalCommandLineData.hasSkirmishAITestPractical1v7Request());
	CHECK(practicalCommandLineData.getSkirmishAITestPractical1v7Seed() == 1732);
	CHECK(!practicalCommandLineData.requestSkirmishAITest(1733));
	CHECK(!practicalCommandLineData.requestSkirmishAITest4v2(1733));
	CHECK(!practicalCommandLineData.requestSkirmishAITestPractical1v7(1733));
	CHECK(!commandLineData4v2.requestSkirmishAIRecoveryTest(1731, 0, 0));

	CommandLineData commandLineDataRecovery;
	CHECK(!commandLineDataRecovery.hasSkirmishAIRecoveryTestRequest());
	CHECK(commandLineDataRecovery.getSkirmishAIRecoveryTestSeed() == 0);
	CHECK(commandLineDataRecovery.getSkirmishAIRecoveryFixtureCase() == 0);
	CHECK(commandLineDataRecovery.getSkirmishAIRecoveryFaction() == 0);
	CHECK(commandLineDataRecovery.requestSkirmishAIRecoveryTest(
		1733, SKIRMISH_AI_RECOVERY_REPEATED_COMMAND_CENTER,
		SKIRMISH_AI_RECOVERY_FACTION_GLA));
	CHECK(commandLineDataRecovery.hasSkirmishAIRecoveryTestRequest());
	CHECK(commandLineDataRecovery.getSkirmishAIRecoveryTestSeed() == 1733);
	CHECK(commandLineDataRecovery.getSkirmishAIRecoveryFixtureCase() ==
		SKIRMISH_AI_RECOVERY_REPEATED_COMMAND_CENTER);
	CHECK(commandLineDataRecovery.getSkirmishAIRecoveryFaction() ==
		SKIRMISH_AI_RECOVERY_FACTION_GLA);
	CHECK(!commandLineDataRecovery.hasSkirmishAITestRequest());
	CHECK(!commandLineDataRecovery.hasSkirmishAITest4v2Request());
	CHECK(!commandLineDataRecovery.requestSkirmishAIRecoveryTest(
		1734, SKIRMISH_AI_RECOVERY_LOW_CASH, SKIRMISH_AI_RECOVERY_FACTION_AMERICA));
	CHECK(!commandLineDataRecovery.requestSkirmishAITest(1734));
	CHECK(!commandLineDataRecovery.requestSkirmishAITest4v2(1734));
	CHECK(commandLineDataRecovery.getSkirmishAIRecoveryTestSeed() == 1733);
	CHECK(commandLineDataRecovery.getSkirmishAIRecoveryFixtureCase() ==
		SKIRMISH_AI_RECOVERY_REPEATED_COMMAND_CENTER);
	CHECK(commandLineDataRecovery.getSkirmishAIRecoveryFaction() ==
		SKIRMISH_AI_RECOVERY_FACTION_GLA);

	CHECK(!IsSkirmishAITestRunnerArmed());
	CHECK(!ShouldBypassFramePacingForSkirmishAITest(FALSE));
	CHECK(ShouldBypassFramePacingForSkirmishAITest(TRUE));
	Int seed = 0;
	CHECK(TryParseSkirmishAITestSeed("1729", &seed));
	CHECK(seed == 1729);
	CHECK(!TryParseSkirmishAITestSeed(nullptr, &seed));
	CHECK(!TryParseSkirmishAITestSeed("", &seed));
	CHECK(!TryParseSkirmishAITestSeed("0", &seed));
	CHECK(!TryParseSkirmishAITestSeed("-1", &seed));
	CHECK(!TryParseSkirmishAITestSeed("12x", &seed));
	CHECK(!TryParseSkirmishAITestSeed("2147483648", &seed));
	CHECK(!TryParseSkirmishAITestSeed("1", nullptr));
	const char *executableHash =
		"0123456789abcdef0123456789ABCDEF0123456789abcdef0123456789ABCDEF";
	CHECK(SetSkirmishAITestExecutableHashInput(executableHash));
	CHECK(!SetSkirmishAITestExecutableHashInput(nullptr));
	CHECK(!SetSkirmishAITestExecutableHashInput("0123456789abcdef"));
	CHECK(!SetSkirmishAITestExecutableHashInput(
		"G123456789abcdef0123456789ABCDEF0123456789abcdef0123456789ABCDEF"));
	CHECK(SetSkirmishAITestSimulationModeInput("serial"));
	CHECK(SetSkirmishAITestSimulationModeInput("parallel"));
	CHECK(SetSkirmishAITestSimulationModeInput("shadow"));
	CHECK(!SetSkirmishAITestSimulationModeInput(nullptr));
	CHECK(!SetSkirmishAITestSimulationModeInput("automatic"));
	SetSkirmishAITestFinalDigest(0x12345678U);

	SkirmishAITestPlan plan;
	BuildSkirmishAITestPlan(1729, &plan);
	CHECK(plan.seed == 1729);
	CHECK(strcmp(plan.mapName, "Maps\\Twilight Flame\\Twilight Flame.map") == 0);

	CHECK(plan.slots[0].state == SLOT_PLAYER);
	CHECK(plan.slots[0].playerTemplate == PLAYERTEMPLATE_OBSERVER);
	CHECK(plan.slots[0].color == -1);
	CHECK(plan.slots[0].startPosition == -1);
	CHECK(plan.slots[0].teamNumber == -1);

	for (i = 1; i < SKIRMISH_AI_TEST_SLOT_COUNT; ++i)
	{
		CHECK(plan.slots[i].state == SLOT_BRUTAL_AI);
		CHECK(plan.slots[i].playerTemplate == PLAYERTEMPLATE_RANDOM);
		CHECK(plan.slots[i].color == i - 1);
		CHECK(plan.slots[i].startPosition == i - 1);
		CHECK(plan.slots[i].teamNumber == (i <= 4 ? 0 : 1));
	}

	SkirmishAITestPlan plan4v2;
	BuildSkirmishAITestPlan(1730, SKIRMISH_AI_TEST_SCENARIO_4V2, &plan4v2);
	CHECK(plan4v2.seed == 1730);
	CHECK(strcmp(plan4v2.mapName, "Maps\\Twilight Flame\\Twilight Flame.map") == 0);
	CHECK(plan4v2.slots[0].state == SLOT_PLAYER);
	CHECK(plan4v2.slots[0].playerTemplate == PLAYERTEMPLATE_OBSERVER);
	for (Int slot4v2 = 1; slot4v2 <= 6; ++slot4v2)
	{
		CHECK(plan4v2.slots[slot4v2].state == SLOT_BRUTAL_AI);
		CHECK(plan4v2.slots[slot4v2].playerTemplate == PLAYERTEMPLATE_RANDOM);
		CHECK(plan4v2.slots[slot4v2].color == slot4v2 - 1);
		CHECK(plan4v2.slots[slot4v2].startPosition == slot4v2 - 1);
		CHECK(plan4v2.slots[slot4v2].teamNumber == (slot4v2 <= 4 ? 0 : 1));
	}
	CHECK(plan4v2.slots[7].state == SLOT_CLOSED);
	CHECK(plan4v2.slots[7].playerTemplate == -1);
	CHECK(plan4v2.slots[7].color == -1);
	CHECK(plan4v2.slots[7].startPosition == -1);
	CHECK(plan4v2.slots[7].teamNumber == -1);

	const UnsignedInt expectedMapCRC = 0x12345678U;
	const UnsignedInt expectedMapSize = 0x00123456U;
	SkirmishAITestLoadedState loadedState = {
		"maps\\twilight flame\\twilight flame.map",
		"MAPS\\TWILIGHT FLAME\\TWILIGHT FLAME.MAP",
		"Maps\\Twilight Flame\\Twilight Flame.map",
		expectedMapCRC,
		expectedMapSize,
		1729
	};
	CHECK(IsExpectedSkirmishAITestLoadedState(plan, expectedMapCRC, expectedMapSize, &loadedState));
	CHECK(!IsExpectedSkirmishAITestLoadedState(plan, expectedMapCRC, expectedMapSize, nullptr));
	loadedState.gameInfoMapName = "Maps\\Tournament Desert\\Tournament Desert.map";
	CHECK(!IsExpectedSkirmishAITestLoadedState(plan, expectedMapCRC, expectedMapSize, &loadedState));
	loadedState.gameInfoMapName = plan.mapName;
	loadedState.globalMapName = nullptr;
	CHECK(!IsExpectedSkirmishAITestLoadedState(plan, expectedMapCRC, expectedMapSize, &loadedState));
	loadedState.globalMapName = plan.mapName;
	loadedState.terrainMapName = "Maps\\Tournament Desert\\Tournament Desert.map";
	CHECK(!IsExpectedSkirmishAITestLoadedState(plan, expectedMapCRC, expectedMapSize, &loadedState));
	loadedState.terrainMapName = plan.mapName;
	loadedState.mapCRC ^= 1U;
	CHECK(!IsExpectedSkirmishAITestLoadedState(plan, expectedMapCRC, expectedMapSize, &loadedState));
	loadedState.mapCRC = expectedMapCRC;
	loadedState.mapSize++;
	CHECK(!IsExpectedSkirmishAITestLoadedState(plan, expectedMapCRC, expectedMapSize, &loadedState));
	loadedState.mapSize = expectedMapSize;
	loadedState.seed++;
	CHECK(!IsExpectedSkirmishAITestLoadedState(plan, expectedMapCRC, expectedMapSize, &loadedState));

	SkirmishAITestLoadedState loaded4v2 = {
		"maps\\twilight flame\\twilight flame.map",
		"MAPS\\TWILIGHT FLAME\\TWILIGHT FLAME.MAP",
		"Maps\\Twilight Flame\\Twilight Flame.map",
		expectedMapCRC,
		expectedMapSize,
		1730
	};
	CHECK(IsExpectedSkirmishAITestLoadedState(plan4v2, expectedMapCRC, expectedMapSize, &loaded4v2));
	loaded4v2.seed = 1729;
	CHECK(!IsExpectedSkirmishAITestLoadedState(plan4v2, expectedMapCRC, expectedMapSize, &loaded4v2));

	CHECK(EvaluateSkirmishAITestProgress(0, 0) == SKIRMISH_AI_TEST_RUNNING);
	CHECK(EvaluateSkirmishAITestProgress(0, 107999) == SKIRMISH_AI_TEST_RUNNING);
	CHECK(EvaluateSkirmishAITestProgress(0, 108000) == SKIRMISH_AI_TEST_RUNNING);
	CHECK(EvaluateSkirmishAITestProgress(0, 215999) == SKIRMISH_AI_TEST_RUNNING);
	CHECK(EvaluateSkirmishAITestProgress(42000, 42001) == SKIRMISH_AI_TEST_COMPLETE);
	CHECK(EvaluateSkirmishAITestProgress(0, 216000) == SKIRMISH_AI_TEST_TIMED_OUT);
	CHECK(!IsSkirmishAITestStartupTimedOut(299999));
	CHECK(IsSkirmishAITestStartupTimedOut(300000));
	CHECK(!IsSkirmishAITestProgressStalled(29999));
	CHECK(IsSkirmishAITestProgressStalled(30000));
	CHECK(!IsSkirmishAITestShutdownTimedOut(29999));
	CHECK(IsSkirmishAITestShutdownTimedOut(30000));

	CHECK(IsValidSkirmishAITestReplayResult(42000, 42001, FALSE, FALSE, 100, 200));
	CHECK(!IsValidSkirmishAITestReplayResult(0, 0, FALSE, FALSE, 100, 200));
	CHECK(!IsValidSkirmishAITestReplayResult(UINT_MAX, 0, FALSE, FALSE, 100, 200));
	CHECK(!IsValidSkirmishAITestReplayResult(42000, 42000, FALSE, FALSE, 100, 200));
	CHECK(!IsValidSkirmishAITestReplayResult(42000, 42002, FALSE, FALSE, 100, 200));
	CHECK(!IsValidSkirmishAITestReplayResult(42000, 42001, TRUE, FALSE, 100, 200));
	CHECK(!IsValidSkirmishAITestReplayResult(42000, 42001, FALSE, TRUE, 100, 200));
	CHECK(!IsValidSkirmishAITestReplayResult(42000, 42001, FALSE, FALSE, 0, 200));
	CHECK(!IsValidSkirmishAITestReplayResult(42000, 42001, FALSE, FALSE, 200, 199));
}

#if defined(_WIN64)
int RunHeadlessMetricStartupTitleTests();
int RunHeadlessSimulationStartupTitleTests(const char *simulation, const char *pipeline);
int RunPerformanceReceiptOwnerBridgeTitleTests();
int RunPerformanceReceiptProducerTitleTests();
int RunPerformanceReceiptFreshProducerTitleTests();
int RunPerformanceReceiptAttemptTitleTests();
int RunPerformanceReceiptBootstrapTitleTests();
int RunPerformanceReceiptPolicyTitleTests();
int RunPerformanceReceiptModeTitleTests();
int RunPerformanceReceiptWidePathTitleTests();
int RunPerformanceReceiptConsumeWidePathTitleTests();
int RunPerformanceReceiptReplayOwnerShapeTitleTests();
int RunPerformanceReceiptPracticalOwnerShapeTitleTests();
int RunPerformanceReceiptReplayCallerFenceTitleTests();
int RunPerformanceReceiptFreshCallerFenceTitleTests();
int RunPerformanceReceiptTraceFileTests(const wchar_t *freshRoot, bool reparseAliasOnly);
#endif

int main(int argc, char **argv)
{
#if defined(_WIN64)
	if (argc == 3 && strcmp(argv[1], "--client-logic-defaults") == 0)
	{
#if defined(_M_X64) && !defined(_M_ARM64EC)
		TestClientLogicDefaults(argv[2]);
		return s_failures ? 1 : 0;
#else
		return 77;
#endif
	}
	if (argc == 2 && strcmp(argv[1], "--client-lane") == 0)
	{
		TestNativeClientLane();
		return s_failures ? 1 : 0;
	}
	if (argc >= 2 && (strcmp(argv[1], "--performance-receipt-files") == 0 ||
		strcmp(argv[1], "--performance-receipt-file-aliases") == 0))
	{
		if (argc != 3)
		{
			fprintf(stderr, "PREREQUISITE: held-file selector requires one exact fresh scratch root.\n");
			return 2;
		}
		wchar_t root[MAX_PATH];
		unsigned index = 0;
		for (; argv[2][index] != '\0'; ++index)
		{
			const unsigned char byte = static_cast<unsigned char>(argv[2][index]);
			if (index >= MAX_PATH - 1 || byte > 0x7f)
			{
				fprintf(stderr, "PREREQUISITE: held-file scratch root must be bounded ASCII.\n");
				return 2;
			}
			root[index] = static_cast<wchar_t>(byte);
		}
		root[index] = L'\0';
		return RunPerformanceReceiptTraceFileTests(root,
			strcmp(argv[1], "--performance-receipt-file-aliases") == 0);
	}
	if (argc == 2 && strcmp(argv[1], "--headless-metric-startup") == 0)
		return RunHeadlessMetricStartupTitleTests();
	if (argc == 4 && strcmp(argv[1], "--headless-simulation-startup") == 0)
		return RunHeadlessSimulationStartupTitleTests(argv[2], argv[3]);
	if (argc == 2 && strcmp(argv[1], "--performance-receipt-owner-bridge") == 0)
		return RunPerformanceReceiptOwnerBridgeTitleTests();
	if (argc == 2 && strcmp(argv[1], "--performance-receipt-producer") == 0)
		return RunPerformanceReceiptProducerTitleTests();
	if (argc == 2 && strcmp(argv[1], "--performance-receipt-fresh-producer") == 0)
		return RunPerformanceReceiptFreshProducerTitleTests();
	if (argc == 2 && strcmp(argv[1], "--performance-receipt-attempt") == 0)
		return RunPerformanceReceiptAttemptTitleTests();
	if (argc == 2 && strcmp(argv[1], "--performance-receipt-bootstrap") == 0)
		return RunPerformanceReceiptBootstrapTitleTests();
	if (argc == 2 && strcmp(argv[1], "--performance-receipt-policy") == 0)
		return RunPerformanceReceiptPolicyTitleTests();
	if (argc == 2 && strcmp(argv[1], "--performance-receipt-mode") == 0)
		return RunPerformanceReceiptModeTitleTests();
	if (argc == 2 && strcmp(argv[1], "--performance-receipt-wide-path") == 0)
		return RunPerformanceReceiptWidePathTitleTests();
	if (argc == 2 && strcmp(argv[1], "--performance-receipt-consume-wide-path") == 0)
		return RunPerformanceReceiptConsumeWidePathTitleTests();
	if (argc == 2 && strcmp(argv[1], "--performance-receipt-replay-owner-shape") == 0)
		return RunPerformanceReceiptReplayOwnerShapeTitleTests();
	if (argc == 2 && strcmp(argv[1], "--performance-receipt-practical-owner-shape") == 0)
		return RunPerformanceReceiptPracticalOwnerShapeTitleTests();
	if (argc == 2 && strcmp(argv[1], "--performance-receipt-replay-caller-fence") == 0)
		return RunPerformanceReceiptReplayCallerFenceTitleTests();
	if (argc == 2 && strcmp(argv[1], "--performance-receipt-fresh-caller-fence") == 0)
		return RunPerformanceReceiptFreshCallerFenceTitleTests();
	if (argc == 2 && strcmp(argv[1], "--performance-receipt-lifecycle") == 0)
	{
		TestPerformanceReceiptOwnerLifecycle();
		return s_failures != 0 ? 1 : 0;
	}
#endif
	initMemoryManager();
#if defined(_WIN64)
	if (argc == 2 && strcmp(argv[1], "--light-prefix") == 0)
	{
#if defined(RTS_ZH_LIGHT_PREFIX)
		TestNativeLightPrefix();
		shutdownMemoryManager();
		return s_failures ? 1 : 0;
#else
		shutdownMemoryManager();
		return 77;
#endif
	}
#endif
	if (argc == 2 && strcmp(argv[1], "--xfer-crc-snapshot") == 0)
	{
		const int result = RunXferCrcSnapshotTests();
		shutdownMemoryManager();
		return result;
	}
#if defined(_WIN64)
	if (argc == 2 && strcmp(argv[1], "--resolution-archive-policy") == 0)
	{
#if RTS_ZEROHOUR
		TestArchiveReadTrace();
#endif
		TestArtArchiveReadAhead();
		TestArtArchiveSpans();
		TestReactionSpans();
		TestAmbienceSpans();
		TestResidualArt();
		TestTreeTileReads();
		TestResolutionArchivePolicy();
		shutdownMemoryManager();
		return s_failures != 0 ? 1 : 0;
	}
	if (argc == 2 && strcmp(argv[1], "--native-logical-audio") == 0)
	{
		printf("Running 36 production-linked, device-free logical audio cases.\n");
		fflush(stdout);
		TestNativeLogicalAudioSeed();
		if (s_failures != 0)
		{
			printf("%d native logical audio test(s) failed.\n", s_failures);
			shutdownMemoryManager();
			return 1;
		}
		printf("All native logical audio tests passed.\n");
		shutdownMemoryManager();
		return 0;
	}
#endif
	if (argc == 2 && strcmp(argv[1], "--texture-load-queue-contract") == 0)
	{
		TestTextureLoadQueuePublication();
		if (s_failures != 0)
		{
			printf("%d texture load queue contract test(s) failed.\n", s_failures);
			shutdownMemoryManager();
			return 1;
		}
		printf("All texture load queue contract tests passed.\n");
		shutdownMemoryManager();
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--skirmish-ai-runner-contract") == 0)
	{
		TestSkirmishAITestRunnerContract();
		TestSkirmishAITestRunnerContractContinuation();
		if (s_failures != 0)
		{
			printf("%d skirmish AI runner contract test(s) failed.\n", s_failures);
			shutdownMemoryManager();
			return 1;
		}
		printf("All skirmish AI runner contract tests passed.\n");
		shutdownMemoryManager();
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--skirmish-ai-legacy-save-selection") == 0)
	{
		TestSkirmishAILegacySaveCandidateSelection();
		if (s_failures != 0)
		{
			printf("%d skirmish AI legacy-save selection test(s) failed.\n", s_failures);
			shutdownMemoryManager();
			return 1;
		}
		printf("All skirmish AI legacy-save selection tests passed.\n");
		shutdownMemoryManager();
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--skirmish-ai-replay-epoch") == 0)
	{
		TestSkirmishAILivenessPolicies();
		TestSkirmishAIReplayEpoch();
		TestPathfindQueueReplayEpoch();
		if (s_failures != 0)
		{
			printf("%d skirmish AI replay epoch test(s) failed.\n", s_failures);
			shutdownMemoryManager();
			return 1;
		}
		printf("All skirmish AI replay epoch tests passed.\n");
		shutdownMemoryManager();
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--skirmish-ai-recovery") == 0)
	{
		TestSkirmishAIRecoveryPolicies();
		if (s_failures != 0)
		{
			printf("%d skirmish AI recovery policy test(s) failed.\n", s_failures);
			shutdownMemoryManager();
			return 1;
		}
		printf("All skirmish AI recovery policy tests passed.\n");
		shutdownMemoryManager();
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--skirmish-ai-strategy") == 0)
	{
		TestSkirmishAIStrategyPolicies();
		if (s_failures != 0)
		{
			printf("%d skirmish AI strategy policy test(s) failed.\n", s_failures);
			shutdownMemoryManager();
			return 1;
		}
		printf("All skirmish AI strategy policy tests passed.\n");
		shutdownMemoryManager();
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--skirmish-ai-stage3") == 0)
	{
		TestSkirmishAIReplayEpoch();
		TestSkirmishAIProductionPolicies();
		TestSkirmishAIStage3Policies();
		if (s_failures != 0)
		{
			printf("%d skirmish AI Stage 3 test(s) failed.\n", s_failures);
			shutdownMemoryManager();
			return 1;
		}
		printf("All skirmish AI Stage 3 tests passed.\n");
		shutdownMemoryManager();
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--skirmish-ai-stage5") == 0)
	{
		const int result = RunStage5AlliedCoordinationTests();
		shutdownMemoryManager();
		return result;
	}
	if (argc == 2 && strcmp(argv[1], "--skirmish-ai-stage4") == 0)
	{
		TestSkirmishAIReplayEpoch();
		TestSkirmishAIStage4DefensePolicies();
		TestSkirmishAITunnelRoutePolicies();
		if (s_failures != 0)
		{
			printf("%d skirmish AI Stage 4 test(s) failed.\n", s_failures);
			shutdownMemoryManager();
			return 1;
		}
		printf("All skirmish AI Stage 4 tests passed.\n");
		shutdownMemoryManager();
		return 0;
	}

	TestNetworkValidation();
	TestPacketRouterFallbackSelection();
	TestGameCommandParsing();
	TestMalformedGameCommandDeserialization();
	TestWrappedCommandRequiresCompleteWireRecord();
	TestWrappedCommandRejectsMalformedHeader();
	TestWrapperLifecycle();
	TestNetworkReceiveBudget();
	TestStringConversionAndZeroLengthReads();
	TestFrameRateLimitWaitCalculation();
	TestSkirmishAILivenessPolicies();
	TestSkirmishAIRecoveryPolicies();
	TestSkirmishAIStrategyPolicies();
	TestSkirmishAIReplayEpoch();
	TestPathfindQueueReplayEpoch();
	TestSkirmishAICorrectnessPolicies();
	TestSkirmishAIProductionPolicies();
	TestSkirmishAIStage3Policies();
	TestSkirmishAIStage4DefensePolicies();
	TestSkirmishAITunnelRoutePolicies();
	s_failures += RunStage5AlliedCoordinationTests();
	TestSkirmishAITargetingPolicies();
	TestSkirmishAIFeedbackPolicies();
	TestSkirmishAILegacySaveCandidateSelection();
	TestSkirmishAITestRunnerContract();
	TestSkirmishAITestRunnerContractContinuation();
	TestFrameRateLimitCpuUsage();

	if (s_failures != 0)
	{
		printf("%d runtime regression test(s) failed.\n", s_failures);
		shutdownMemoryManager();
		return 1;
	}

	printf("All runtime regression tests passed.\n");
	shutdownMemoryManager();
	return 0;
}
